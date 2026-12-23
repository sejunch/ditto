/*
 * acpi.c: find and parse the ACPI tables.
 *
 * Ditto does not run an AML interpreter.  It reads the static tables it
 * needs (MADT for interrupt routing and CPUs, FADT for the PM timer, the
 * reset register and the CMOS century, HPET, MCFG) and finds the \_S5
 * package in the DSDT by a pattern scan, which is enough to power off on
 * QEMU and on most PCs.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/acpi.h>
#include <kernel/irq.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/time.h>
#include <kernel/wait.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/vmm.h>
#include <arch/io.h>
#include <lib/string.h>

struct acpi_info acpi;

struct rsdp {
    char sig[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt;
    /* revision >= 2 */
    uint32_t length;
    uint64_t xsdt;
    uint8_t ext_checksum;
    uint8_t reserved[3];
} __packed;

static const struct acpi_sdt *root;
static bool root_is_xsdt;

static bool checksum_ok(const void *p, size_t len)
{
    const uint8_t *b = p;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) sum += b[i];
    return sum == 0;
}

static const struct rsdp *scan_rsdp(paddr_t start, paddr_t end)
{
    /* The BIOS areas are reserved, not RAM, so map them first. */
    ioremap(start, end - start, PTE_CACHE_WB);
    for (paddr_t pa = start; pa + 20 <= end; pa += 16) {
        const struct rsdp *r = phys_to_virt(pa);
        if (memcmp(r->sig, "RSD PTR ", 8) == 0 && checksum_ok(r, 20))
            return r;
    }
    return NULL;
}

/* Tables can sit anywhere in physical memory, including above the RAM the
 * direct map covers, so each one is mapped through ioremap (write-back:
 * they are ordinary memory, just possibly not listed as RAM). */
static const struct acpi_sdt *map_table(paddr_t pa)
{
    if (!pa) return NULL;
    const struct acpi_sdt *h = ioremap(pa, sizeof *h, PTE_CACHE_WB);
    if (!h) return NULL;
    uint32_t len = h->length;
    if (len < sizeof *h || len > (16u << 20)) return NULL;
    h = ioremap(pa, len, PTE_CACHE_WB);
    if (h && !checksum_ok(h, len)) {
        pr_warn("acpi: bad checksum in %.4s table at %#lx\n", h->sig, pa);
        /* Real firmware occasionally gets this wrong; use it anyway. */
    }
    return h;
}

const struct acpi_sdt *acpi_find(const char sig[4], int n)
{
    if (!root) return NULL;
    size_t esz = root_is_xsdt ? 8 : 4;
    size_t count = (root->length - sizeof *root) / esz;
    const uint8_t *ents = (const uint8_t *)(root + 1);
    for (size_t i = 0; i < count; i++) {
        uint64_t pa = 0;
        memcpy(&pa, ents + i * esz, esz);
        const struct acpi_sdt *t = map_table(pa);
        if (t && memcmp(t->sig, sig, 4) == 0 && n-- == 0)
            return t;
    }
    return NULL;
}

/* ---- MADT ---- */

struct madt {
    struct acpi_sdt h;
    uint32_t lapic_addr;
    uint32_t flags;
} __packed;

enum { MADT_LAPIC = 0, MADT_IOAPIC = 1, MADT_ISO = 2, MADT_NMI = 4,
       MADT_LAPIC_OVERRIDE = 5, MADT_X2APIC = 9 };

static void parse_madt(const struct madt *m)
{
    acpi.lapic_addr = m->lapic_addr;
    acpi.has_8259 = m->flags & 1;
    const uint8_t *p = (const uint8_t *)(m + 1);
    const uint8_t *end = (const uint8_t *)m + m->h.length;
    while (p + 2 <= end && p[1] >= 2 && p + p[1] <= end) {
        switch (p[0]) {
        case MADT_LAPIC: {
            uint32_t flags;
            memcpy(&flags, p + 4, 4);
            /* bit 0 enabled, bit 1 online-capable */
            if ((flags & 3) && acpi.ncpus < 64)
                acpi.cpu_apic_ids[acpi.ncpus++] = p[3];
            break;
        }
        case MADT_IOAPIC:
            if (acpi.nioapics < ACPI_MAX_IOAPICS) {
                struct acpi_ioapic *io = &acpi.ioapics[acpi.nioapics++];
                uint32_t addr;
                io->id = p[2];
                memcpy(&addr, p + 4, 4);
                memcpy(&io->gsi_base, p + 8, 4);
                io->addr = addr;
            }
            break;
        case MADT_ISO:
            if (acpi.niso < ACPI_MAX_ISO) {
                struct acpi_iso *iso = &acpi.isos[acpi.niso++];
                uint16_t flags;
                iso->source = p[3];
                memcpy(&iso->gsi, p + 4, 4);
                memcpy(&flags, p + 8, 2);
                /* polarity: 0 bus default (high for ISA), 1 high, 3 low */
                iso->active_low = (flags & 3) == 3;
                /* trigger: 0 bus default (edge for ISA), 1 edge, 3 level */
                iso->level = ((flags >> 2) & 3) == 3;
            }
            break;
        case MADT_LAPIC_OVERRIDE: {
            uint64_t a;
            memcpy(&a, p + 4, 8);
            acpi.lapic_addr = a;
            break;
        }
        default:
            break;
        }
        p += p[1];
    }
}

uint32_t acpi_isa_gsi(uint8_t irq, bool *active_low, bool *level)
{
    for (int i = 0; i < acpi.niso; i++) {
        if (acpi.isos[i].source == irq) {
            if (active_low) *active_low = acpi.isos[i].active_low;
            if (level) *level = acpi.isos[i].level;
            return acpi.isos[i].gsi;
        }
    }
    if (active_low) *active_low = false;
    if (level) *level = false;
    return irq;
}

/* ---- FADT ---- */

static void parse_fadt(const struct acpi_sdt *f)
{
    const uint8_t *b = (const uint8_t *)f;
    uint32_t len = f->length;
    uint32_t u32;
#define FADT_U32(off) (len >= (off) + 4 ? (memcpy(&u32, b + (off), 4), u32) : 0)
    acpi.dsdt = FADT_U32(40);
    acpi.pm1a_cnt = (uint16_t)FADT_U32(64);
    acpi.pm1b_cnt = (uint16_t)FADT_U32(68);
    acpi.pm_tmr = (uint16_t)FADT_U32(76);
    acpi.sci_irq = len >= 48 ? (uint16_t)(b[46] | b[47] << 8) : 0;
    acpi.smi_cmd = FADT_U32(48);
    acpi.acpi_enable = len > 52 ? b[52] : 0;
    acpi.pm1a_evt = (uint16_t)FADT_U32(56);
    acpi.pm1b_evt = (uint16_t)FADT_U32(60);
    acpi.pm1_evt_len = len > 88 ? b[88] : 0;
    if (len > 108) acpi.century_reg = b[108];
    if (len >= 111) memcpy(&acpi.boot_flags, b + 109, 2);
    uint32_t flags = FADT_U32(112);
    acpi.pm_tmr_32bit = flags & (1u << 8);
    acpi.pwrbtn_fixed = !(flags & (1u << 4));      /* PWR_BUTTON clear: fixed feature */
    if (len >= 129 && (flags & (1u << 10))) {
        memcpy(&acpi.reset_reg, b + 116, sizeof acpi.reset_reg);
        acpi.reset_value = b[128];
        acpi.has_reset = true;
    }
    if (len >= 148) {
        uint64_t x;
        memcpy(&x, b + 140, 8);
        if (x) acpi.dsdt = x;
    }
#undef FADT_U32
}

/* ---- \_S5 ---- */

/* Find the SLP_TYPa/b values in the \_S5_ package of the DSDT.  The AML is
 * "_S5_" PackageOp PkgLength NumElements (BytePrefix? value)x2. */
static bool find_s5(uint16_t *typa, uint16_t *typb)
{
    const struct acpi_sdt *d = map_table(acpi.dsdt);
    if (!d) return false;
    const uint8_t *p = (const uint8_t *)(d + 1);
    const uint8_t *end = (const uint8_t *)d + d->length;
    for (; p + 8 < end; p++) {
        if (memcmp(p, "_S5_", 4) != 0) continue;
        /* NameOp (0x08) precedes the name, optionally with a root '\'. */
        if (!(p[-1] == 0x08 || (p[-1] == '\\' && p[-2] == 0x08))) continue;
        const uint8_t *q = p + 4;
        if (*q++ != 0x12) continue;                 /* PackageOp */
        q += ((*q & 0xC0) >> 6) + 1;                /* PkgLength */
        q++;                                        /* NumElements */
        uint16_t v[2];
        for (int i = 0; i < 2; i++) {
            if (q >= end) return false;
            if (*q == 0x0A) { q++; v[i] = *q++; }    /* BytePrefix */
            else if (*q == 0x00 || *q == 0x01) v[i] = *q++; /* Zero/One */
            else v[i] = *q++;
        }
        *typa = v[0];
        *typb = v[1];
        return true;
    }
    return false;
}

void acpi_poweroff(void)
{
    uint16_t a, b;
    if (acpi.pm1a_cnt && find_s5(&a, &b)) {
        outw(acpi.pm1a_cnt, (uint16_t)((a << 10) | (1 << 13)));
        if (acpi.pm1b_cnt)
            outw(acpi.pm1b_cnt, (uint16_t)((b << 10) | (1 << 13)));
    }
    /* Emulator fallbacks: QEMU (PIIX), Bochs, VirtualBox. */
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);
}

void acpi_reset(void)
{
    if (!acpi.has_reset) return;
    if (acpi.reset_reg.space == 1)
        outb((uint16_t)acpi.reset_reg.address, acpi.reset_value);
    else if (acpi.reset_reg.space == 0) {
        volatile uint8_t *r = ioremap(acpi.reset_reg.address, 1, PTE_CACHE_UC);
        if (r) *r = acpi.reset_value;
    }
}

/* ---- init ---- */

void acpi_init(void)
{
    const struct rsdp *r = NULL;
    /* A UEFI loader passes the address the firmware gave it: a UEFI PC
     * need not keep anything in the BIOS areas searched below. */
    const char *given = boot_cmdline_get("acpi_rsdp");
    if (given) {
        paddr_t pa = (paddr_t)strtoul(given, NULL, 0);
        const struct rsdp *g = pa ? ioremap(pa, 36, PTE_CACHE_WB) : NULL;
        if (g && memcmp(g->sig, "RSD PTR ", 8) == 0 && checksum_ok(g, 20))
            r = g;
        else
            pr_warn("acpi: acpi_rsdp=%s is not an RSDP; searching the BIOS areas\n", given);
    }
    /* EBDA segment pointer at 0x40E, then the BIOS area. */
    if (!r) {
        ioremap(0x400, 0x100, PTE_CACHE_WB);       /* BIOS data area */
        paddr_t ebda = (paddr_t)(*(volatile uint16_t *)phys_to_virt(0x40E)) << 4;
        if (ebda >= 0x80000 && ebda < 0xA0000)
            r = scan_rsdp(ebda, ebda + 1024);
    }
    if (!r)
        r = scan_rsdp(0xE0000, 0x100000);
    if (!r) {
        pr_warn("acpi: no RSDP found; assuming a single CPU and legacy PICs\n");
        acpi.has_8259 = true;
        return;
    }

    acpi.present = true;
    acpi.revision = r->revision;
    memcpy(acpi.oem, r->oem_id, 6);
    if (r->revision >= 2 && r->xsdt && checksum_ok(r, r->length)) {
        root = map_table(r->xsdt);
        root_is_xsdt = true;
    }
    if (!root) {
        root = map_table(r->rsdt);
        root_is_xsdt = false;
    }
    if (!root) {
        pr_warn("acpi: root table unreadable\n");
        acpi.present = false;
        acpi.has_8259 = true;
        return;
    }

    const struct madt *m = (const struct madt *)acpi_find("APIC", 0);
    if (m) parse_madt(m);
    else acpi.has_8259 = true;

    const struct acpi_sdt *f = acpi_find("FACP", 0);
    if (f) parse_fadt(f);

    const struct acpi_sdt *h = acpi_find("HPET", 0);
    if (h && h->length >= 56) {
        struct acpi_gas g;
        memcpy(&g, (const uint8_t *)h + 40, sizeof g);
        if (g.space == 0) acpi.hpet_addr = g.address;
    }

    const struct acpi_sdt *mc = acpi_find("MCFG", 0);
    if (mc && mc->length >= 44 + 16) {
        const uint8_t *e = (const uint8_t *)mc + 44;
        memcpy(&acpi.mcfg_base, e, 8);
        acpi.mcfg_bus_start = e[10];
        acpi.mcfg_bus_end = e[11];
    }

    printk("acpi: rev %u, oem \"%s\", %d cpu(s), %d ioapic(s), %d override(s)%s%s\n",
           acpi.revision, acpi.oem, acpi.ncpus, acpi.nioapics, acpi.niso,
           acpi.hpet_addr ? ", hpet" : "", acpi.pm_tmr ? ", pm timer" : "");
}

/* ---- the power button ---- */

#define PM1_PWRBTN (1u << 8)
#define PM1_SCI_EN 1u

volatile uint64_t acpi_button_presses;
static int button_action;                       /* 0 poweroff, 1 reboot, 2 ignore */
static volatile bool button_pending;
static struct wait_queue button_wq = WAIT_QUEUE_INIT(button_wq);

int acpi_button_action(void) { return button_action; }
void acpi_button_set_action(int a) { if (a >= 0 && a <= 2) button_action = a; }

static void sci_irq(void *ctx)
{
    (void)ctx;
    uint16_t st = inw(acpi.pm1a_evt);
    if (acpi.pm1b_evt) st |= inw(acpi.pm1b_evt);
    if (!(st & PM1_PWRBTN)) return;
    outw(acpi.pm1a_evt, PM1_PWRBTN);             /* write 1 to clear */
    if (acpi.pm1b_evt) outw(acpi.pm1b_evt, PM1_PWRBTN);
    acpi_button_presses++;
    button_pending = true;
    wake_up(&button_wq);
}

/* Out of the interrupt: ask init to shut down the way `init 0` / `init 6`
 * does (SIGUSR2 powers off, SIGTERM reboots), so programs end cleanly. */
static void button_thread(void *arg)
{
    (void)arg;
    for (;;) {
        wait_event(&button_wq, button_pending);
        button_pending = false;
        int a = button_action;
        printk("acpi: 전원 단추 (%s)\n", a == 0 ? "끄기" : a == 1 ? "다시 시작" : "무시");
        if (a == 2 || !init_task) continue;
        send_signal_group(init_task, a == 0 ? SIGUSR2 : SIGTERM, NULL);
    }
}

void acpi_button_init(void)
{
    if (!acpi.present || !acpi.pm1a_evt || acpi.pm1_evt_len < 4 || !acpi.pwrbtn_fixed || !acpi.sci_irq ||
        acpi.sci_irq > 15)
        return;
    /* ACPI mode: the firmware hands the events to us (SCI) instead of SMM. */
    if (acpi.pm1a_cnt && !(inw(acpi.pm1a_cnt) & PM1_SCI_EN) && acpi.smi_cmd && acpi.acpi_enable) {
        outb((uint16_t)acpi.smi_cmd, acpi.acpi_enable);
        for (int i = 0; i < 300 && !(inw(acpi.pm1a_cnt) & PM1_SCI_EN); i++) udelay(1000);
    }
    if (acpi.pm1a_cnt && !(inw(acpi.pm1a_cnt) & PM1_SCI_EN)) {
        printk("acpi: ACPI 모드로 바꾸지 못해 전원 단추를 받지 않습니다\n");
        return;
    }
    if (!kthread_run(button_thread, NULL, "acpi-button")) return;
    uint16_t en = (uint16_t)(acpi.pm1_evt_len / 2);
    outw(acpi.pm1a_evt, PM1_PWRBTN);             /* an old press */
    if (irq_request_isa((uint8_t)acpi.sci_irq, sci_irq, NULL, "acpi") < 0) {
        printk("acpi: SCI(IRQ %u)를 받지 못함\n", acpi.sci_irq);
        return;
    }
    outw((uint16_t)(acpi.pm1a_evt + en), (uint16_t)(inw((uint16_t)(acpi.pm1a_evt + en)) | PM1_PWRBTN));
    if (acpi.pm1b_evt)
        outw((uint16_t)(acpi.pm1b_evt + en), (uint16_t)(inw((uint16_t)(acpi.pm1b_evt + en)) | PM1_PWRBTN));
    printk("acpi: 전원 단추 준비됨 (SCI IRQ %u)\n", acpi.sci_irq);
}
