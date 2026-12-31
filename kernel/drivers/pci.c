/*
 * pci.c: finding PCI functions, their configuration space and BARs,
 * and their interrupts: shared INTx lines, MSI and MSI-X.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/io.h>
#include <arch/paging.h>
#include <arch/percpu.h>
#include <kernel/acpi.h>
#include <kernel/errno.h>
#include <kernel/irq.h>
#include <kernel/pci.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/vmm.h>
#include <lib/string.h>
#include <arch/cpu.h>

#include "../fs/proc/procfs.h"

#define CONFIG_ADDRESS 0xCF8
#define CONFIG_DATA    0xCFC

/* standard header */
#define CFG_COMMAND   0x04
#define CFG_STATUS    0x06
#define CFG_HEADER    0x0E
#define CFG_BAR0      0x10
#define CFG_SUBSYS    0x2C
#define CFG_ROM0      0x30          /* type 0 */
#define CFG_ROM1      0x38          /* type 1 (bridges) */
#define CFG_CAPS      0x34
#define CMD_IO        0x0001
#define CMD_MEM       0x0002
#define CMD_MASTER    0x0004
#define CMD_INTX_OFF  0x0400
#define STATUS_CAPS   0x0010

static spinlock_t cfg_lock = SPINLOCK_INIT("pci config");
static struct deck devices = DECK_INIT(devices);
static struct deck drivers = DECK_INIT(drivers);
static bool ecam_on;                /* MCFG present and it agreed with port I/O */

bool pci_ecam_available(void) { return ecam_on; }

/* ---- configuration space ---- */

static uint32_t cfg_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off)
{
    return 0x80000000u | (uint32_t)bus << 16 | (uint32_t)slot << 11 | (uint32_t)func << 8 | (off & 0xFC);
}

static uint32_t raw_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off)
{
    uint64_t f = spin_lock_irqsave(&cfg_lock);
    outl(CONFIG_ADDRESS, cfg_addr(bus, slot, func, off));
    uint32_t v = inl(CONFIG_DATA);
    spin_unlock_irqrestore(&cfg_lock, f);
    return v;
}

static void raw_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off, uint32_t v)
{
    uint64_t f = spin_lock_irqsave(&cfg_lock);
    outl(CONFIG_ADDRESS, cfg_addr(bus, slot, func, off));
    outl(CONFIG_DATA, v);
    spin_unlock_irqrestore(&cfg_lock, f);
}

/* The first 256 bytes always go through the ports, as before ECAM (the
 * drivers that worked then see no change); the rest through ECAM. */
static bool ext_ok(const struct pci_dev *d, uint16_t off, int size)
{
    return d->ecam && off >= 0x100 && off + size <= d->cfg_size;
}

uint32_t pci_read32(const struct pci_dev *d, uint16_t off)
{
    if (off < 0x100) return raw_read32(d->bus, d->slot, d->func, (uint8_t)off);
    if (!ext_ok(d, off & ~3, 4)) return 0xFFFFFFFF;
    return *(volatile uint32_t *)(d->ecam + (off & ~3));
}

uint16_t pci_read16(const struct pci_dev *d, uint16_t off) { return (uint16_t)(pci_read32(d, off) >> ((off & 2) * 8)); }
uint8_t pci_read8(const struct pci_dev *d, uint16_t off) { return (uint8_t)(pci_read32(d, off) >> ((off & 3) * 8)); }

void pci_write32(const struct pci_dev *d, uint16_t off, uint32_t v)
{
    if (off < 0x100) {
        raw_write32(d->bus, d->slot, d->func, (uint8_t)off, v);
    } else if (ext_ok(d, off & ~3, 4)) {
        *(volatile uint32_t *)(d->ecam + (off & ~3)) = v;
        (void)*(volatile uint32_t *)(d->ecam + (off & ~3));     /* not posted past here */
    }
}

void pci_write16(const struct pci_dev *d, uint16_t off, uint16_t v)
{
    if (off < 0x100) {
        uint64_t f = spin_lock_irqsave(&cfg_lock);
        outl(CONFIG_ADDRESS, cfg_addr(d->bus, d->slot, d->func, (uint8_t)off));
        outw((uint16_t)(CONFIG_DATA + (off & 2)), v);
        spin_unlock_irqrestore(&cfg_lock, f);
    } else if (ext_ok(d, off & ~1, 2)) {
        *(volatile uint16_t *)(d->ecam + (off & ~1)) = v;
        (void)*(volatile uint16_t *)(d->ecam + (off & ~1));
    }
}

void pci_write8(const struct pci_dev *d, uint16_t off, uint8_t v)
{
    if (off < 0x100) {
        uint64_t f = spin_lock_irqsave(&cfg_lock);
        outl(CONFIG_ADDRESS, cfg_addr(d->bus, d->slot, d->func, (uint8_t)off));
        outb((uint16_t)(CONFIG_DATA + (off & 3)), v);
        spin_unlock_irqrestore(&cfg_lock, f);
    } else if (ext_ok(d, off, 1)) {
        *(volatile uint8_t *)(d->ecam + off) = v;
        (void)*(volatile uint8_t *)(d->ecam + off);
    }
}

/* ---- capabilities ---- */

uint8_t pci_find_next_cap(const struct pci_dev *d, uint8_t pos, uint8_t id)
{
    uint8_t p;
    if (pos) {
        p = pci_read8(d, (uint16_t)(pos + 1));
    } else {
        if (!(pci_read16(d, CFG_STATUS) & STATUS_CAPS)) return 0;
        p = pci_read8(d, d->hdr_type == 2 ? 0x14 : CFG_CAPS);
    }
    /* at most 48 entries fit in 192 bytes: a loop beyond that is broken */
    for (int n = 0; n < 48 && p >= 0x40; n++) {
        p &= 0xFC;
        uint16_t h = pci_read16(d, p);
        if ((h & 0xFF) == 0xFF) break;
        if ((h & 0xFF) == id) return p;
        p = (uint8_t)(h >> 8);
    }
    return 0;
}

uint8_t pci_find_cap(const struct pci_dev *d, uint8_t id) { return pci_find_next_cap(d, 0, id); }

uint16_t pci_find_next_ext_cap(const struct pci_dev *d, uint16_t pos, uint16_t id)
{
    if (d->cfg_size <= 0x100) return 0;
    uint16_t p = 0x100;
    uint32_t h = pci_read32(d, p);
    if (pos) {
        p = pos;
        h = pci_read32(d, p);
        p = (uint16_t)(h >> 20);
        h = p >= 0x100 ? pci_read32(d, p) : 0;
    }
    /* each entry takes at least 8 bytes */
    for (int n = 0; n < (4096 - 256) / 8 && p >= 0x100; n++) {
        if (h == 0 || h == 0xFFFFFFFF) break;
        if ((h & 0xFFFF) == id) return p;
        p = (uint16_t)((h >> 20) & 0xFFC);
        if (p < 0x100) break;
        h = pci_read32(d, p);
    }
    return 0;
}

uint16_t pci_find_ext_cap(const struct pci_dev *d, uint16_t id) { return pci_find_next_ext_cap(d, 0, id); }

/* ---- command register ---- */

static void cmd_update(struct pci_dev *d, uint16_t clear, uint16_t set)
{
    uint16_t c = pci_read16(d, CFG_COMMAND);
    uint16_t n = (uint16_t)((c & ~clear) | set);
    if (n != c) pci_write16(d, CFG_COMMAND, n);
}

void pci_enable(struct pci_dev *d) { cmd_update(d, 0, CMD_IO | CMD_MEM | CMD_MASTER); }

void pci_set_decode(struct pci_dev *d, bool io, bool mem)
{
    cmd_update(d, CMD_IO | CMD_MEM, (uint16_t)((io ? CMD_IO : 0) | (mem ? CMD_MEM : 0)));
}

void pci_set_master(struct pci_dev *d, bool on) { cmd_update(d, CMD_MASTER, on ? CMD_MASTER : 0); }
void pci_set_intx(struct pci_dev *d, bool on) { cmd_update(d, CMD_INTX_OFF, on ? 0 : CMD_INTX_OFF); }

uint16_t pci_bar_io(const struct pci_dev *d, int bar)
{
    if (bar < 0 || bar > 5 || !(d->bar[bar] & 1)) return 0;
    return (uint16_t)(d->bar[bar] & ~3u);
}

/* ---- enumeration and BARs ---- */

/* The lowest set bit of the size mask is the size (as Linux's pci_size). */
static uint64_t mask_size(uint64_t mask) { return mask & (~mask + 1); }

/*
 * Size the BARs and the ROM: write all ones, read what sticks, put the
 * old value back.  Decoding is off meanwhile, so the device never answers
 * at the all-ones address (host bridges excepted: turning theirs off can
 * take RAM away, as Linux knows too).  Interrupts are off on this CPU so
 * nothing here prints into a framebuffer that has stopped decoding.
 */
static void size_bars(struct pci_dev *d)
{
    int nbars = d->hdr_type == 0 ? 6 : d->hdr_type == 1 ? 2 : 0;
    uint16_t rom = d->hdr_type == 0 ? CFG_ROM0 : d->hdr_type == 1 ? CFG_ROM1 : 0;
    bool host = d->class_code == 0x06 && d->subclass == 0x00;
    uint64_t f = irq_save();
    uint16_t cmd = pci_read16(d, CFG_COMMAND);
    if (!host && (cmd & (CMD_IO | CMD_MEM))) pci_write16(d, CFG_COMMAND, (uint16_t)(cmd & ~(CMD_IO | CMD_MEM)));
    for (int b = 0; b < nbars; b++) {
        uint16_t off = (uint16_t)(CFG_BAR0 + 4 * b);
        uint32_t lo = pci_read32(d, off);
        pci_write32(d, off, 0xFFFFFFFF);
        uint32_t szlo = pci_read32(d, off);
        pci_write32(d, off, lo);
        struct pci_res *r = &d->res[b];
        if (szlo == 0 || szlo == 0xFFFFFFFF) {
            /* nothing, or a broken device answering all ones */
            if (!(lo & 1) && ((lo >> 1) & 3) == 2) b++;
            continue;
        }
        if (lo & 1) {
            uint64_t mask = szlo & ~3u;
            if (!(mask >> 16)) mask |= 0xFFFF0000u;     /* 16-bit I/O decoders */
            r->flags = PCI_RES_IO;
            r->start = lo & ~3u;
            r->len = mask_size(mask | 0xFFFFFFFF00000000ull);
            continue;
        }
        r->flags = PCI_RES_MEM | ((lo & 8) ? PCI_RES_PREFETCH : 0);
        uint64_t start = lo & ~0xFu, mask = szlo & ~0xFu;
        if (((lo >> 1) & 3) == 2 && b + 1 < nbars) {
            uint16_t hoff = (uint16_t)(off + 4);
            uint32_t hi = pci_read32(d, hoff);
            pci_write32(d, hoff, 0xFFFFFFFF);
            uint32_t szhi = pci_read32(d, hoff);
            pci_write32(d, hoff, hi);
            start |= (uint64_t)hi << 32;
            mask |= (uint64_t)szhi << 32;
            r->flags |= PCI_RES_MEM64;
            b++;
        } else {
            mask |= 0xFFFFFFFF00000000ull;
        }
        r->start = start;
        r->len = mask_size(mask);
    }
    if (rom) {
        uint32_t lo = pci_read32(d, rom);
        pci_write32(d, rom, 0xFFFFF800u);       /* address bits, the enable bit clear */
        uint32_t sz = pci_read32(d, rom) & 0xFFFFF800u;
        pci_write32(d, rom, lo);
        if (sz && sz != 0xFFFFF800u) {
            d->res[PCI_ROM_RES].flags = PCI_RES_MEM | PCI_RES_ROM;
            d->res[PCI_ROM_RES].start = lo & 0xFFFFF800u;
            d->res[PCI_ROM_RES].len = mask_size(sz | 0xFFFFFFFF00000000ull);
        }
    }
    if (!host && (cmd & (CMD_IO | CMD_MEM))) pci_write16(d, CFG_COMMAND, cmd);
    irq_restore(f);
}

/* ECAM: one 4 KiB page per function at MCFG base + bus/slot/func. */
static void ecam_attach(struct pci_dev *d, uint32_t id)
{
    if (!ecam_on || d->bus < acpi.mcfg_bus_start || d->bus > acpi.mcfg_bus_end) return;
    paddr_t pa = acpi.mcfg_base + ((paddr_t)d->bus << 20 | (paddr_t)d->slot << 15 | (paddr_t)d->func << 12);
    volatile uint8_t *va = ioremap(pa, 4096, PTE_CACHE_UC);
    if (*(volatile uint32_t *)va != id) {
        /* a table that lies: never trust it again */
        printk("pci: ECAM at %#lx disagrees with port I/O at %02x:%02x.%x (%#x, not %#x); not using it\n",
               (unsigned long)acpi.mcfg_base, d->bus, d->slot, d->func, *(volatile uint32_t *)va, id);
        ecam_on = false;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &devices) {
            struct pci_dev *o = deck_entry(pos, struct pci_dev, node);
            o->ecam = NULL;
            o->cfg_size = 256;
        }
        return;
    }
    d->ecam = va;
    /* 4 KiB only for PCI Express functions (as Linux decides) */
    if (pci_find_cap(d, PCI_CAP_PCIE)) d->cfg_size = 4096;
}

static void add_function(uint8_t bus, uint8_t slot, uint8_t func)
{
    uint32_t id = raw_read32(bus, slot, func, 0);
    if ((id & 0xFFFF) == 0xFFFF) return;
    struct pci_dev *d = kzalloc(sizeof *d);
    if (!d) return;
    d->bus = bus;
    d->slot = slot;
    d->func = func;
    d->vendor = (uint16_t)id;
    d->device = (uint16_t)(id >> 16);
    d->cfg_size = 256;
    uint32_t cls = raw_read32(bus, slot, func, 0x08);
    d->revision = (uint8_t)cls;
    d->prog_if = (uint8_t)(cls >> 8);
    d->subclass = (uint8_t)(cls >> 16);
    d->class_code = (uint8_t)(cls >> 24);
    uint32_t irq = raw_read32(bus, slot, func, 0x3C);
    d->irq_line = (uint8_t)irq;
    d->irq_pin = (uint8_t)(irq >> 8);
    d->hdr_type = (uint8_t)(raw_read32(bus, slot, func, 0x0C) >> 16) & 0x7F;
    if (d->hdr_type == 0) {
        for (int b = 0; b < 6; b++) d->bar[b] = raw_read32(bus, slot, func, (uint8_t)(0x10 + 4 * b));
        uint32_t ss = raw_read32(bus, slot, func, CFG_SUBSYS);
        d->subvendor = (uint16_t)ss;
        d->subdevice = (uint16_t)(ss >> 16);
    }
    ecam_attach(d, id);
    size_bars(d);
    deck_node_init(&d->node);
    deck_push_back(&devices, &d->node);
}

void pci_init(void)
{
    int n = 0;
    ecam_on = acpi.mcfg_base != 0 && acpi.mcfg_bus_end >= acpi.mcfg_bus_start;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = raw_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            if ((id & 0xFFFF) == 0xFFFF) continue;
            uint8_t hdr = (uint8_t)(raw_read32((uint8_t)bus, (uint8_t)slot, 0, 0x0C) >> 16);
            int funcs = (hdr & 0x80) ? 8 : 1;
            for (int fn = 0; fn < funcs; fn++) {
                size_t before = deck_count(&devices);
                add_function((uint8_t)bus, (uint8_t)slot, (uint8_t)fn);
                n += (int)(deck_count(&devices) - before);
            }
        }
    }
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct pci_dev *d = deck_entry(pos, struct pci_dev, node);
        printk("pci: %02x:%02x.%x %04x:%04x %s%s%s%s\n", d->bus, d->slot, d->func, d->vendor, d->device,
               pci_class_name(d->class_code, d->subclass),
               d->cfg_size > 256 ? ", PCIe" : "",
               pci_find_cap(d, PCI_CAP_MSIX) ? ", MSI-X" : "",
               pci_find_cap(d, PCI_CAP_MSI) ? ", MSI" : "");
    }
    if (ecam_on)
        printk("pci: %d functions, ECAM at %#lx (buses %u-%u)\n", n, (unsigned long)acpi.mcfg_base,
               acpi.mcfg_bus_start, acpi.mcfg_bus_end);
    else
        printk("pci: %d functions, configuration by port I/O only\n", n);
}

struct pci_dev *pci_next(struct pci_dev *prev)
{
    struct deck_node *n = prev ? prev->node.next : devices.head.next;
    if (n == &devices.head) return NULL;
    return deck_entry(n, struct pci_dev, node);
}

struct pci_dev *pci_find_slot(uint8_t bus, uint8_t slot, uint8_t func)
{
    for (struct pci_dev *d = pci_next(NULL); d; d = pci_next(d))
        if (d->bus == bus && d->slot == slot && d->func == func) return d;
    return NULL;
}

const char *pci_class_name(uint8_t c, uint8_t s)
{
    switch (c) {
    case 0x01:
        switch (s) {
        case 0x00: return "SCSI storage";
        case 0x01: return "IDE storage";
        case 0x06: return "SATA storage";
        case 0x08: return "NVMe storage";
        default: return "storage";
        }
    case 0x02: return "network";
    case 0x03: return "display";
    case 0x04: return "multimedia";
    case 0x05: return "memory";
    case 0x06:
        switch (s) {
        case 0x00: return "host bridge";
        case 0x01: return "ISA bridge";
        case 0x04: return "PCI bridge";
        default: return "bridge";
        }
    case 0x07: return "communication";
    case 0x08: return "system";
    case 0x0C: return s == 0x03 ? "USB" : "serial bus";
    case 0x00: return s == 0x00 ? "unclassified" : "VGA-compatible (old)";
    default: return "other";
    }
}

/* ---- drivers ---- */

static bool matches(const struct pci_driver *drv, struct pci_dev *d)
{
    if (drv->match) return drv->match(drv, d);
    if (drv->by_class) {
        if (d->class_code != drv->class_code || d->subclass != drv->subclass) return false;
        return drv->prog_if == 0xFF || d->prog_if == drv->prog_if;
    }
    return d->vendor == drv->vendor && (drv->device == 0xFFFF || d->device == drv->device);
}

static void try_probe(struct pci_driver *drv, struct pci_dev *d)
{
    if (d->driver || !matches(drv, d)) return;
    d->driver = drv;
    int r = drv->probe(d);
    if (r) {
        printk("pci: %02x:%02x.%x: %s: probe failed (%d)\n", d->bus, d->slot, d->func, drv->name, r);
        d->driver = NULL;
    }
}

void pci_register_driver(struct pci_driver *drv)
{
    deck_node_init(&drv->node);
    deck_push_back(&drivers, &drv->node);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) try_probe(drv, deck_entry(pos, struct pci_dev, node));
}

void pci_unregister_driver(struct pci_driver *drv)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct pci_dev *d = deck_entry(pos, struct pci_dev, node);
        if (d->driver != drv) continue;
        if (drv->remove) drv->remove(d);
        d->driver = NULL;
        d->priv = NULL;
    }
    if (deck_node_linked(&drv->node)) deck_remove(&drivers, &drv->node);
}

/* ---- shared INTx lines ---- */

struct irq_user {
    pci_irq_fn fn;
    void *ctx;
    struct irq_user *next;
};

static spinlock_t line_lock = SPINLOCK_INIT("pci intx");
static struct irq_user *line_users[16];
static bool line_hooked[16];

static void line_dispatch(void *arg)
{
    uint8_t line = (uint8_t)(uintptr_t)arg;
    uint64_t f = spin_lock_irqsave(&line_lock);
    for (struct irq_user *u = line_users[line]; u; u = u->next)
        u->fn(u->ctx);              /* level-triggered: let everyone look */
    spin_unlock_irqrestore(&line_lock, f);
}

int pci_line_request(uint8_t line, pci_irq_fn fn, void *ctx, const char *name)
{
    if (line == 0 || line > 15 || line == 2) return -EINVAL;
    struct irq_user *u = kzalloc(sizeof *u);
    if (!u) return -ENOMEM;
    u->fn = fn;
    u->ctx = ctx;
    uint64_t f = spin_lock_irqsave(&line_lock);
    bool hook = !line_hooked[line];
    bool was_empty = !line_users[line];
    u->next = line_users[line];
    line_users[line] = u;
    line_hooked[line] = true;
    spin_unlock_irqrestore(&line_lock, f);
    if (hook) {
        int r = irq_request_isa(line, line_dispatch, (void *)(uintptr_t)line, name ? name : "pci");
        if (r < 0) {
            f = spin_lock_irqsave(&line_lock);
            line_users[line] = u->next;
            line_hooked[line] = false;
            spin_unlock_irqrestore(&line_lock, f);
            kfree(u);
            return r;
        }
    } else if (was_empty) {
        irq_mask_isa(line, false);  /* masked when its last user left */
    }
    return 0;
}

void pci_line_free(uint8_t line, pci_irq_fn fn, void *ctx)
{
    if (line == 0 || line > 15) return;
    struct irq_user *gone = NULL;
    uint64_t f = spin_lock_irqsave(&line_lock);
    for (struct irq_user **p = &line_users[line]; *p; p = &(*p)->next) {
        if ((*p)->fn == fn && (*p)->ctx == ctx) {
            gone = *p;
            *p = gone->next;
            break;
        }
    }
    bool empty = !line_users[line];
    spin_unlock_irqrestore(&line_lock, f);
    /* nobody left to quiet a level-triggered line: mask it */
    if (gone && empty) irq_mask_isa(line, true);
    kfree(gone);
}

void pci_line_mask(uint8_t line, bool masked)
{
    if (line == 0 || line > 15 || !line_hooked[line]) return;
    irq_mask_isa(line, masked);
}

int pci_request_irq(struct pci_dev *d, pci_irq_fn fn, void *ctx)
{
    if (!d->irq_pin) return -ENODEV;
    return pci_line_request(d->irq_line, fn, ctx, d->driver ? d->driver->name : "pci");
}

void pci_free_irq(struct pci_dev *d, pci_irq_fn fn, void *ctx)
{
    pci_line_free(d->irq_line, fn, ctx);
}

/* ---- MSI and MSI-X ---- */

#define MSI_MAX       32
#define MSI_CTRL      2
#define MSI_ENABLE    0x0001
#define MSI_64BIT     0x0080
#define MSI_MASKBIT   0x0100
#define MSIX_CTRL     2
#define MSIX_TABLE    4
#define MSIX_PBA      8
#define MSIX_ENABLE   0x8000
#define MSIX_FMASK    0x4000
#define MSIX_ENTRY_MASKED 1u
#define MSI_ADDR_BASE 0xFEE00000u

struct pci_intr {
    int kind, count;
    uint8_t cap;
    int vec[MSI_MAX];
    /* MSI-X */
    volatile uint32_t *table;
    volatile uint64_t *pba;
    int table_size;
    /* MSI */
    bool is64, maskable;
    int block;                      /* vectors allocated (a power of two) */
    uint32_t mask;
    bool masked[MSI_MAX];           /* as pci_intr_mask() left each message */
};

static spinlock_t intr_lock = SPINLOCK_INIT("pci msi");
static struct { struct pci_dev *dev; int n; } vec_owner[256];

static uint32_t msi_address(void) { return MSI_ADDR_BASE | cpus[0].apic_id << 12; }

static uint16_t msi_mask_reg(const struct pci_intr *in) { return (uint16_t)(in->cap + (in->is64 ? 0x10 : 0x0C)); }

int pci_msi_count(const struct pci_dev *d)
{
    uint8_t cap = pci_find_cap(d, PCI_CAP_MSI);
    return cap ? 1 << ((pci_read16(d, (uint16_t)(cap + MSI_CTRL)) >> 1) & 7) : 0;
}

int pci_msix_count(const struct pci_dev *d)
{
    uint8_t cap = pci_find_cap(d, PCI_CAP_MSIX);
    return cap ? (pci_read16(d, (uint16_t)(cap + MSIX_CTRL)) & 0x7FF) + 1 : 0;
}

/* Write the table entries (all masked but those with handlers). */
static void msix_program(struct pci_dev *d, struct pci_intr *in, const bool *unmasked)
{
    uint16_t c = (uint16_t)(in->cap + MSIX_CTRL);
    cmd_update(d, 0, CMD_MEM);      /* the table is in a memory BAR */
    pci_write16(d, c, (uint16_t)(pci_read16(d, c) | MSIX_ENABLE | MSIX_FMASK));
    for (int i = 0; i < in->table_size; i++) {
        volatile uint32_t *e = in->table + 4 * i;
        e[3] = e[3] | MSIX_ENTRY_MASKED;
        if (i < in->count) {
            e[0] = msi_address();
            e[1] = 0;
            e[2] = (uint32_t)in->vec[i];
        }
    }
    for (int i = 0; i < in->count; i++)
        if (unmasked && unmasked[i]) in->table[4 * i + 3] = in->table[4 * i + 3] & ~MSIX_ENTRY_MASKED;
    (void)in->table[3];             /* flush the posted writes */
    pci_write16(d, c, (uint16_t)((pci_read16(d, c) | MSIX_ENABLE) & ~MSIX_FMASK));
}

static void msi_program(struct pci_dev *d, struct pci_intr *in)
{
    uint16_t c = (uint16_t)(in->cap + MSI_CTRL);
    uint16_t ctrl = pci_read16(d, c);
    pci_write16(d, c, (uint16_t)(ctrl & ~MSI_ENABLE));
    pci_write32(d, (uint16_t)(in->cap + 4), msi_address());
    if (in->is64) {
        pci_write32(d, (uint16_t)(in->cap + 8), 0);
        pci_write16(d, (uint16_t)(in->cap + 0x0C), (uint16_t)in->vec[0]);
    } else {
        pci_write16(d, (uint16_t)(in->cap + 8), (uint16_t)in->vec[0]);
    }
    if (in->maskable) pci_write32(d, msi_mask_reg(in), in->mask);
    int mme = 0;
    while ((1 << mme) < in->block) mme++;
    ctrl = (uint16_t)((ctrl & ~0x70) | mme << 4 | MSI_ENABLE);
    pci_write16(d, c, ctrl);
}

static int msix_enable(struct pci_dev *d, int min, int max)
{
    uint8_t cap = pci_find_cap(d, PCI_CAP_MSIX);
    if (!cap) return -ENODEV;
    int tsize = (pci_read16(d, (uint16_t)(cap + MSIX_CTRL)) & 0x7FF) + 1;
    int n = max < tsize ? max : tsize;
    if (n < min) return -ENOSPC;
    uint32_t t = pci_read32(d, (uint16_t)(cap + MSIX_TABLE)), p = pci_read32(d, (uint16_t)(cap + MSIX_PBA));
    const struct pci_res *tr = &d->res[t & 7], *pr = &d->res[p & 7];
    uint64_t toff = t & ~7u, poff = p & ~7u, plen = (uint64_t)(tsize + 63) / 64 * 8;
    if ((t & 7) > 5 || (p & 7) > 5 || !(tr->flags & PCI_RES_MEM) || !(pr->flags & PCI_RES_MEM) ||
        !tr->start || !pr->start || toff + 16ull * tsize > tr->len || poff + plen > pr->len)
        return -ENODEV;             /* table outside its BAR, or the BAR unassigned */
    struct pci_intr *in = kzalloc(sizeof *in);
    if (!in) return -ENOMEM;
    in->kind = PCI_INTR_MSIX;
    in->cap = cap;
    in->count = n;
    in->table_size = tsize;
    for (int i = 0; i < n; i++) in->masked[i] = true;
    for (int i = 0; i < n; i++) {
        in->vec[i] = irq_alloc_vectors(1, "msi-x");
        if (in->vec[i] < 0) {
            int r = in->vec[i];
            while (i--) irq_free_vector(in->vec[i]);
            kfree(in);
            return r;
        }
    }
    in->table = ioremap(tr->start + toff, 16ull * tsize, PTE_CACHE_UC);
    in->pba = ioremap(pr->start + poff, plen, PTE_CACHE_UC);
    msix_program(d, in, NULL);
    pci_set_intx(d, false);
    d->intr = in;
    return n;
}

static int msi_enable(struct pci_dev *d, int min, int max)
{
    uint8_t cap = pci_find_cap(d, PCI_CAP_MSI);
    if (!cap) return -ENODEV;
    uint16_t ctrl = pci_read16(d, (uint16_t)(cap + MSI_CTRL));
    int most = 1 << ((ctrl >> 1) & 7);
    if (most > MSI_MAX) most = MSI_MAX;
    int n = max < most ? max : most;
    if (n < min) return -ENOSPC;
    int block = 1;
    while (block < n) block <<= 1;
    struct pci_intr *in = kzalloc(sizeof *in);
    if (!in) return -ENOMEM;
    int base = irq_alloc_vectors(block, "msi");
    if (base < 0) {
        kfree(in);
        return base;
    }
    in->kind = PCI_INTR_MSI;
    in->cap = cap;
    in->count = n;
    in->block = block;
    in->is64 = ctrl & MSI_64BIT;
    in->maskable = ctrl & MSI_MASKBIT;
    in->mask = in->maskable ? (block == 32 ? 0xFFFFFFFFu : (1u << block) - 1) : 0;
    for (int i = 0; i < n; i++) in->vec[i] = base + i;
    for (int i = 0; i < n; i++) in->masked[i] = true;
    msi_program(d, in);
    pci_set_intx(d, false);
    d->intr = in;
    return n;
}

int pci_intr_alloc(struct pci_dev *d, int min, int max, unsigned kinds)
{
    if (min < 1 || max < min) return -EINVAL;
    if (d->intr) return -EBUSY;
    if (max > MSI_MAX) max = MSI_MAX;
    if (min > max) return -ENOSPC;
    /* the message goes to CPU 0's APIC; one past 255 needs x2APIC remapping */
    bool msi_ok = cpus[0].apic_id <= 255;
    int r = -ENODEV;
    if (msi_ok && (kinds & PCI_INTR_MSIX) && (r = msix_enable(d, min, max)) > 0) goto done;
    if (msi_ok && (kinds & PCI_INTR_MSI) && (r = msi_enable(d, min, max)) > 0) goto done;
    if ((kinds & PCI_INTR_INTX) && d->irq_pin && min == 1) return 1;
    return r < 0 ? r : -ENODEV;
done:;
    uint64_t f = spin_lock_irqsave(&intr_lock);
    for (int i = 0; i < r; i++) {
        vec_owner[d->intr->vec[i]].dev = d;
        vec_owner[d->intr->vec[i]].n = i;
    }
    spin_unlock_irqrestore(&intr_lock, f);
    return r;
}

int pci_intr_kind(const struct pci_dev *d) { return d->intr ? d->intr->kind : PCI_INTR_INTX; }
int pci_intr_count(const struct pci_dev *d) { return d->intr ? d->intr->count : d->irq_pin ? 1 : 0; }

int pci_intr_vector(const struct pci_dev *d, int n)
{
    if (!d->intr || n < 0 || n >= d->intr->count) return -EINVAL;
    return d->intr->vec[n];
}

void pci_intr_mask(struct pci_dev *d, int n, bool masked)
{
    struct pci_intr *in = d->intr;
    if (!in || n < 0 || n >= in->count) return;
    uint64_t f = spin_lock_irqsave(&intr_lock);
    in->masked[n] = masked;
    if (in->kind == PCI_INTR_MSIX) {
        volatile uint32_t *e = in->table + 4 * n;
        e[3] = masked ? (e[3] | MSIX_ENTRY_MASKED) : (e[3] & ~MSIX_ENTRY_MASKED);
        (void)e[3];
    } else if (in->maskable) {
        if (masked) in->mask |= 1u << n;
        else in->mask &= ~(1u << n);
        pci_write32(d, msi_mask_reg(in), in->mask);
    }
    spin_unlock_irqrestore(&intr_lock, f);
}

bool pci_intr_pending(const struct pci_dev *d, int n)
{
    const struct pci_intr *in = d->intr;
    if (!in || n < 0 || n >= in->count) return false;
    if (in->kind == PCI_INTR_MSIX) return (in->pba[n / 64] >> (n % 64)) & 1;
    if (in->maskable) return (pci_read32(d, (uint16_t)(msi_mask_reg(in) + 4)) >> n) & 1;
    return false;
}

int pci_intr_set_handler(struct pci_dev *d, int n, irq_fn_t fn, void *ctx, const char *name)
{
    if (!d->intr || n < 0 || n >= d->intr->count) return -EINVAL;
    if (!fn) pci_intr_mask(d, n, true);
    irq_set_handler(d->intr->vec[n], fn, ctx, name);
    if (fn) pci_intr_mask(d, n, false);
    return 0;
}

void pci_intr_free(struct pci_dev *d)
{
    struct pci_intr *in = d->intr;
    if (!in) return;
    for (int i = 0; i < in->count; i++) pci_intr_mask(d, i, true);
    uint16_t c = (uint16_t)(in->cap + 2);
    if (in->kind == PCI_INTR_MSIX) pci_write16(d, c, (uint16_t)(pci_read16(d, c) & ~MSIX_ENABLE));
    else pci_write16(d, c, (uint16_t)(pci_read16(d, c) & ~MSI_ENABLE));
    uint64_t f = spin_lock_irqsave(&intr_lock);
    for (int i = 0; i < in->count; i++) vec_owner[in->vec[i]].dev = NULL;
    d->intr = NULL;
    spin_unlock_irqrestore(&intr_lock, f);
    if (in->kind == PCI_INTR_MSIX) {
        for (int i = 0; i < in->count; i++) irq_free_vector(in->vec[i]);
    } else {
        for (int i = 0; i < in->block; i++) irq_free_vector(in->vec[0] + i);
    }
    pci_set_intx(d, true);
    kfree(in);
}

struct pci_dev *pci_intr_owner(int vector, int *n)
{
    if (vector < 0 || vector > 255) return NULL;
    uint64_t f = spin_lock_irqsave(&intr_lock);
    struct pci_dev *d = vec_owner[vector].dev;
    if (d && n) *n = vec_owner[vector].n;
    spin_unlock_irqrestore(&intr_lock, f);
    return d;
}

/* ---- power, reset, saved state ---- */

#define PM_CAPS  2
#define PM_CTRL  4
#define PCIE_DEVCAP  4
#define PCIE_DEVCTL  8
#define PCIE_DEVSTA  0x0A
#define PCIE_LNKCTL  0x10
#define PCIE_DEVCTL2 0x28

int pci_power_state(const struct pci_dev *d)
{
    uint8_t pm = pci_find_cap(d, PCI_CAP_PM);
    return pm ? pci_read16(d, (uint16_t)(pm + PM_CTRL)) & 3 : 0;
}

int pci_set_power_state(struct pci_dev *d, int state)
{
    if (state < 0 || state > 3) return -EINVAL;
    uint8_t pm = pci_find_cap(d, PCI_CAP_PM);
    if (!pm) return state == 0 ? 0 : -EIO;
    uint16_t caps = pci_read16(d, (uint16_t)(pm + PM_CAPS));
    if ((state == 1 && !(caps & 0x200)) || (state == 2 && !(caps & 0x400))) return -EIO;
    uint16_t ctrl = pci_read16(d, (uint16_t)(pm + PM_CTRL));
    int cur = ctrl & 3;
    if (cur == state) return 0;
    /* bit 15 (PME status) is write-one-to-clear: leave it alone */
    pci_write16(d, (uint16_t)(pm + PM_CTRL), (uint16_t)((ctrl & ~0x8003) | state));
    if (cur == 3 || state == 3) msleep(10);     /* PCI PM 1.2: 10 ms around D3hot */
    else udelay(200);                           /* and 200 us around D2 */
    return (pci_read16(d, (uint16_t)(pm + PM_CTRL)) & 3) == state ? 0 : -EIO;
}

void pci_save_state(struct pci_dev *d)
{
    for (int i = 0; i < 16; i++) d->saved[i] = pci_read32(d, (uint16_t)(4 * i));
    uint8_t e = pci_find_cap(d, PCI_CAP_PCIE);
    if (e) {
        d->saved_pcie[0] = pci_read16(d, (uint16_t)(e + PCIE_DEVCTL));
        d->saved_pcie[1] = pci_read16(d, (uint16_t)(e + PCIE_LNKCTL));
        d->saved_pcie[2] = (pci_read16(d, (uint16_t)(e + 2)) & 0xF) >= 2 ? pci_read16(d, (uint16_t)(e + PCIE_DEVCTL2)) : 0;
    }
    d->saved_valid = true;
}

void pci_restore_state(struct pci_dev *d)
{
    if (!d->saved_valid) return;
    uint8_t e = pci_find_cap(d, PCI_CAP_PCIE);
    if (e) {
        pci_write16(d, (uint16_t)(e + PCIE_DEVCTL), d->saved_pcie[0]);
        pci_write16(d, (uint16_t)(e + PCIE_LNKCTL), d->saved_pcie[1]);
        if ((pci_read16(d, (uint16_t)(e + 2)) & 0xF) >= 2)
            pci_write16(d, (uint16_t)(e + PCIE_DEVCTL2), d->saved_pcie[2]);
    }
    /* top down, as Linux: the BARs before the command register turns
     * decoding back on */
    for (int i = 15; i >= 0; i--)
        if (pci_read32(d, (uint16_t)(4 * i)) != d->saved[i]) pci_write32(d, (uint16_t)(4 * i), d->saved[i]);
    struct pci_intr *in = d->intr;
    if (in) {
        if (in->kind == PCI_INTR_MSIX) {
            bool on[MSI_MAX];
            for (int i = 0; i < in->count; i++) on[i] = !in->masked[i];
            msix_program(d, in, on);
        } else {
            msi_program(d, in);
        }
        pci_set_intx(d, false);
    }
}

int pci_reset_function(struct pci_dev *d)
{
    uint8_t e = pci_find_cap(d, PCI_CAP_PCIE);
    if (!e || !(pci_read32(d, (uint16_t)(e + PCIE_DEVCAP)) & (1u << 28))) return -ENOTTY;
    pci_save_state(d);
    /* let outstanding transactions finish (up to 100 ms), then reset */
    for (int i = 0; i < 10 && (pci_read16(d, (uint16_t)(e + PCIE_DEVSTA)) & 0x20); i++) msleep(10);
    pci_write16(d, (uint16_t)(e + PCIE_DEVCTL), (uint16_t)(pci_read16(d, (uint16_t)(e + PCIE_DEVCTL)) | 0x8000));
    msleep(100);                    /* PCIe: 100 ms before the function must answer */
    for (int i = 0; i < 100 && pci_read32(d, 0) == 0xFFFFFFFF; i++) msleep(10);
    pci_restore_state(d);
    return 0;
}

void pci_describe(struct sbuf *s)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &devices) {
        struct pci_dev *d = deck_entry(pos, struct pci_dev, node);
        sb_printf(s, "%02x:%02x.%x %04x:%04x %02x%02x %-14s irq %-2u %s\n", d->bus, d->slot, d->func,
                  d->vendor, d->device, d->class_code, d->subclass,
                  pci_class_name(d->class_code, d->subclass), d->irq_pin ? d->irq_line : 0,
                  d->driver ? d->driver->name : "-");
    }
}
