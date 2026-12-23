/*
 * time.c: the TSC clock.
 *
 * Monotonic time is the TSC scaled to nanoseconds with a 32.32 fixed-point
 * multiplier.  The TSC frequency comes from CPUID leaf 0x15 when the CPU
 * reports it, otherwise from timing the TSC against the ACPI PM timer or,
 * failing that, PIT channel 2.  Wall time is the RTC read at boot plus
 * monotonic time.
 *
 * User programs cannot read the TSC directly (CR4.TSD), so every clock
 * value a program sees passes through a system call and can be recorded.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/time.h>
#include <kernel/acpi.h>
#include <kernel/printk.h>
#include <arch/cpu.h>
#include <arch/io.h>

volatile uint64_t jiffies;

static uint64_t tsc_freq;
static uint64_t tsc_at_boot;
static uint64_t ns_mult;            /* ns = (cycles * ns_mult) >> 32 */
static uint64_t cyc_mult;           /* cycles = (ns * cyc_mult) >> 32 */
static bool invariant;
static int64_t boot_epoch;

/* ---- reference clocks ---- */

#define PM_TIMER_HZ 3579545ULL
#define PIT_HZ      1193182ULL

static void pm_timer_delay(uint64_t ns)
{
    uint32_t mask = acpi.pm_tmr_32bit ? 0xFFFFFFFFu : 0x00FFFFFFu;
    uint64_t ticks = ns * PM_TIMER_HZ / NSEC_PER_SEC;
    uint32_t last = inl(acpi.pm_tmr) & mask;
    uint64_t elapsed = 0;
    while (elapsed < ticks) {
        uint32_t now = inl(acpi.pm_tmr) & mask;
        elapsed += (now - last) & mask;
        last = now;
    }
}

/* PIT channel 2 in one-shot mode; its output is readable on port 0x61. */
static void pit_delay(uint64_t ns)
{
    while (ns) {
        uint64_t chunk = ns > 50 * NSEC_PER_MSEC ? 50 * NSEC_PER_MSEC : ns;
        uint32_t count = (uint32_t)(chunk * PIT_HZ / NSEC_PER_SEC);
        if (count < 1) count = 1;
        uint8_t p61 = inb(0x61);
        outb(0x61, (p61 & ~0x02) | 0x01);   /* gate on, speaker off */
        outb(0x43, 0xB0);                   /* ch2, lo/hi, mode 0, binary */
        outb(0x42, count & 0xFF);
        outb(0x42, (count >> 8) & 0xFF);
        /* Re-trigger the gate so counting starts now. */
        p61 = inb(0x61);
        outb(0x61, p61 & ~0x01);
        outb(0x61, p61 | 0x01);
        while (!(inb(0x61) & 0x20))
            cpu_relax();
        ns -= chunk;
    }
}

void reference_delay_ns(uint64_t ns)
{
    if (acpi.pm_tmr) pm_timer_delay(ns);
    else pit_delay(ns);
}

/* ---- TSC ---- */

static uint64_t tsc_from_cpuid(void)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    if (a < 0x15) return 0;
    cpuid(0x15, 0, &a, &b, &c, &d);     /* TSC/crystal ratio b/a, crystal c Hz */
    if (!a || !b || !c) return 0;
    return (uint64_t)c * b / a;
}

static uint64_t tsc_calibrate(void)
{
    uint64_t best = 0;
    /* Three 10 ms runs; keep the median to shrug off one interrupted run. */
    uint64_t r[3];
    for (int i = 0; i < 3; i++) {
        uint64_t t0 = rdtsc();
        reference_delay_ns(10 * NSEC_PER_MSEC);
        r[i] = (rdtsc() - t0) * 100;
    }
    if (r[0] > r[1]) { uint64_t t = r[0]; r[0] = r[1]; r[1] = t; }
    if (r[1] > r[2]) { uint64_t t = r[1]; r[1] = r[2]; r[2] = t; }
    if (r[0] > r[1]) { uint64_t t = r[0]; r[0] = r[1]; r[1] = t; }
    best = r[1];
    return best;
}

void time_init(void)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    if (a >= 0x80000007) {
        cpuid(0x80000007, 0, &a, &b, &c, &d);
        invariant = (d >> 8) & 1;
    }

    const char *how = "cpuid";
    tsc_freq = tsc_from_cpuid();
    if (!tsc_freq) {
        tsc_freq = tsc_calibrate();
        how = acpi.pm_tmr ? "ACPI PM timer" : "PIT";
    }
    if (!tsc_freq) panic("time: TSC frequency is zero");
    ns_mult = (NSEC_PER_SEC << 32) / tsc_freq;
    /* tsc_freq * 2^32 / 1e9, split so no step overflows 64 bits. */
    cyc_mult = ((tsc_freq / NSEC_PER_SEC) << 32) +
               ((tsc_freq % NSEC_PER_SEC) << 32) / NSEC_PER_SEC;
    tsc_at_boot = rdtsc();

    struct rtc_time t;
    if (rtc_read(&t)) {
        boot_epoch = rtc_to_unix(&t);
        printk("time: TSC %lu.%03lu MHz (%s%s), RTC %04d-%02d-%02d %02d:%02d:%02d UTC\n",
               tsc_freq / 1000000, (tsc_freq / 1000) % 1000, how,
               invariant ? ", invariant" : "",
               t.year, t.mon, t.day, t.hour, t.min, t.sec);
    } else {
        pr_warn("time: RTC unreadable, wall clock starts at 1970\n");
    }
}

uint64_t tsc_hz(void) { return tsc_freq; }
bool tsc_invariant(void) { return invariant; }

uint64_t clock_monotonic_ns(void)
{
    uint64_t delta = rdtsc() - tsc_at_boot;
    return (uint64_t)(((unsigned __int128)delta * ns_mult) >> 32);
}

/* What settimeofday and clock_settime moved the wall clock by, in ns. */
static int64_t realtime_step_ns;

int64_t clock_boot_epoch(void)
{
    return boot_epoch + __atomic_load_n(&realtime_step_ns, __ATOMIC_RELAXED) / (int64_t)NSEC_PER_SEC;
}

int64_t clock_realtime_ns(void)
{
    return boot_epoch * (int64_t)NSEC_PER_SEC + (int64_t)clock_monotonic_ns() +
           __atomic_load_n(&realtime_step_ns, __ATOMIC_RELAXED);
}

void clock_realtime(struct timespec_k *ts)
{
    int64_t ns = clock_realtime_ns();
    ts->sec = ns / (int64_t)NSEC_PER_SEC;
    ts->nsec = ns % (int64_t)NSEC_PER_SEC;
    if (ts->nsec < 0) { ts->nsec += (int64_t)NSEC_PER_SEC; ts->sec--; }
}

void clock_set_realtime(int64_t sec, int64_t nsec)
{
    int64_t want = sec * (int64_t)NSEC_PER_SEC + nsec;
    int64_t base = boot_epoch * (int64_t)NSEC_PER_SEC + (int64_t)clock_monotonic_ns();
    __atomic_store_n(&realtime_step_ns, want - base, __ATOMIC_RELAXED);
    /* The RTC keeps it for the next boot (whole seconds, UTC). */
    struct rtc_time t;
    unix_to_rtc(sec, &t);
    rtc_write(&t);
}

void ndelay(uint64_t ns)
{
    if (!tsc_freq) { reference_delay_ns(ns); return; }
    uint64_t end = rdtsc() + (uint64_t)(((unsigned __int128)ns * cyc_mult) >> 32);
    while ((int64_t)(rdtsc() - end) < 0)
        cpu_relax();
}

void udelay(uint64_t us) { ndelay(us * NSEC_PER_USEC); }
