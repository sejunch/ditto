/*
 * lapic.c: the local APIC (per-CPU interrupt controller and timer).
 *
 * Uses x2APIC (MSRs) when the CPU has it, xAPIC (MMIO) otherwise.  The
 * timer is calibrated once on the bootstrap CPU against the PIT and run
 * in periodic mode; every CPU uses the same calibration.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/apic.h>
#include <arch/cpu.h>
#include <arch/paging.h>
#include <arch/trap.h>
#include <kernel/acpi.h>
#include <kernel/printk.h>
#include <kernel/time.h>
#include <kernel/vmm.h>

#define APIC_BASE_ENABLE (1ULL << 11)
#define APIC_BASE_X2     (1ULL << 10)

static volatile uint32_t *mmio;
static bool x2;
static uint32_t timer_hz;           /* LAPIC timer ticks/s with divider 16 */

static inline uint32_t rd(uint32_t reg)
{
    if (x2) return (uint32_t)rdmsr(0x800 + (reg >> 4));
    return mmio[reg / 4];
}

static inline void wr(uint32_t reg, uint32_t v)
{
    if (x2) wrmsr(0x800 + (reg >> 4), v);
    else mmio[reg / 4] = v;
}

bool lapic_x2apic(void) { return x2; }

uint32_t lapic_id(void)
{
    if (x2) return rd(LAPIC_ID);
    return rd(LAPIC_ID) >> 24;
}

void lapic_eoi(void) { wr(LAPIC_EOI, 0); }

static void spurious(struct trap_frame *f, void *ctx) { (void)f; (void)ctx; }

static void apic_error(struct trap_frame *f, void *ctx)
{
    wr(LAPIC_ESR, 0);
    pr_warn("lapic: error interrupt, ESR=%#x\n", rd(LAPIC_ESR));
    lapic_eoi();
}

void lapic_init(void)
{
    uint64_t base = rdmsr(MSR_APIC_BASE);
    static bool first = true;

    if (first) {
        uint32_t a, b, c, d;
        cpuid(1, 0, &a, &b, &c, &d);
        x2 = (c >> 21) & 1;
        if (!x2) {
            paddr_t pa = acpi.lapic_addr ? acpi.lapic_addr : (base & ~0xFFFULL);
            mmio = ioremap(pa, 4096, PTE_CACHE_UC);
        }
        trap_set_handler(VEC_SPURIOUS, spurious, NULL);
        trap_set_handler(VEC_APIC_ERROR, apic_error, NULL);
    }

    base |= APIC_BASE_ENABLE;
    if (x2) base |= APIC_BASE_X2;
    wrmsr(MSR_APIC_BASE, base);

    if (!x2) {
        wr(LAPIC_DFR, 0xFFFFFFFF);          /* flat model */
        wr(LAPIC_LDR, (rd(LAPIC_LDR) & 0x00FFFFFF) | (1u << 24));
    }
    wr(LAPIC_LVT_TIMER, LVT_MASKED);
    wr(LAPIC_LVT_LINT0, LVT_MASKED);
    wr(LAPIC_LVT_LINT1, LVT_NMI);           /* LINT1 is NMI on PCs */
    wr(LAPIC_LVT_ERROR, VEC_APIC_ERROR);
    wr(LAPIC_ESR, 0);
    wr(LAPIC_ESR, 0);
    wr(LAPIC_TPR, 0);
    wr(LAPIC_SVR, 0x100 | VEC_SPURIOUS);    /* software enable */
    lapic_eoi();

    if (first) {
        printk("lapic: %s, id %u, version %#x\n", x2 ? "x2APIC" : "xAPIC",
               lapic_id(), rd(LAPIC_VERSION) & 0xFF);
        first = false;
    }
}

/* ---- IPIs ---- */

static void wait_icr(void)
{
    if (x2) return;                         /* x2APIC writes are not posted */
    for (int i = 0; i < 1000000 && (rd(LAPIC_ICR_LO) & (1u << 12)); i++)
        cpu_relax();
}

static void send_icr(uint32_t dest, uint32_t lo)
{
    if (x2) {
        wrmsr(0x830, ((uint64_t)dest << 32) | lo);
        return;
    }
    wait_icr();
    wr(LAPIC_ICR_HI, dest << 24);
    wr(LAPIC_ICR_LO, lo);
    wait_icr();
}

void lapic_send_ipi(uint32_t apic_id, uint8_t vector)
{
    send_icr(apic_id, vector | (1u << 14));     /* fixed, assert */
}

void lapic_send_ipi_all_but_self(uint8_t vector)
{
    send_icr(0, vector | (1u << 14) | (3u << 18));
}

void lapic_send_nmi_all_but_self(void)
{
    send_icr(0, (4u << 8) | (1u << 14) | (3u << 18));   /* NMI, assert, all but self */
}

void lapic_send_init_sipi(uint32_t apic_id, uint8_t page)
{
    send_icr(apic_id, 0x4500);                  /* INIT, assert, level */
    udelay(10000);
    for (int i = 0; i < 2; i++) {
        send_icr(apic_id, 0x4600 | page);       /* STARTUP */
        udelay(200);
    }
}

/* ---- timer ---- */

static void calibrate(void)
{
    wr(LAPIC_TIMER_DIV, 0x3);                   /* divide by 16 */
    wr(LAPIC_LVT_TIMER, LVT_MASKED);
    wr(LAPIC_TIMER_INIT, 0xFFFFFFFF);
    uint64_t ns = 10 * 1000 * 1000;             /* 10 ms */
    reference_delay_ns(ns);
    uint32_t elapsed = 0xFFFFFFFF - rd(LAPIC_TIMER_CUR);
    wr(LAPIC_TIMER_INIT, 0);
    timer_hz = (uint32_t)((uint64_t)elapsed * 1000000000ULL / ns);
    printk("lapic: timer runs at %u.%03u MHz (after /16)\n",
           timer_hz / 1000000, (timer_hz / 1000) % 1000);
}

uint32_t lapic_timer_hz(void) { return timer_hz; }

/* One-shot mode: lapic_timer_fire_in() sets when the next interrupt comes.
 * The timer then runs only to the next event (a tick or a precise timer)
 * instead of at a fixed rate. */
void lapic_timer_oneshot(void)
{
    if (!timer_hz) calibrate();
    wr(LAPIC_TIMER_DIV, 0x3);
    wr(LAPIC_LVT_TIMER, VEC_APIC_TIMER);        /* one-shot, unmasked */
}

void lapic_timer_fire_in(uint64_t ns)
{
    uint64_t count = ns * timer_hz / 1000000000ULL;
    if (count < 1) count = 1;
    if (count > 0xFFFFFFFFull) count = 0xFFFFFFFFull;
    wr(LAPIC_TIMER_INIT, (uint32_t)count);
}

void lapic_timer_start(unsigned hz)
{
    if (!timer_hz) calibrate();
    uint32_t count = timer_hz / hz;
    if (count == 0) count = 1;
    wr(LAPIC_TIMER_DIV, 0x3);
    wr(LAPIC_LVT_TIMER, VEC_APIC_TIMER | LVT_PERIODIC);
    wr(LAPIC_TIMER_INIT, count);
}
