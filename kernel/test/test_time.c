/* Unit tests: clocks, RTC conversion, timer wheel.  SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <arch/cpu.h>

KTEST(rtc_unix_conversion)
{
    struct rtc_time t = { 1970, 1, 1, 0, 0, 0 };
    KEXPECT_EQ(rtc_to_unix(&t), 0);
    t = (struct rtc_time){ 2000, 2, 29, 12, 34, 56 };
    KEXPECT_EQ(rtc_to_unix(&t), 951827696);
    t = (struct rtc_time){ 2026, 12, 31, 23, 59, 59 };
    int64_t s = rtc_to_unix(&t);
    KEXPECT_EQ(s, 1798761599);
    struct rtc_time u;
    unix_to_rtc(s, &u);
    KEXPECT(u.year == 2026 && u.mon == 12 && u.day == 31);
    KEXPECT(u.hour == 23 && u.min == 59 && u.sec == 59);
    unix_to_rtc(-1, &u);
    KEXPECT(u.year == 1969 && u.mon == 12 && u.day == 31 && u.sec == 59);
}

KTEST(monotonic_clock_advances)
{
    uint64_t a = clock_monotonic_ns();
    udelay(2000);
    uint64_t b = clock_monotonic_ns();
    KEXPECT(b > a);
    /* At least the 2 ms asked for; at most generously more under emulation. */
    KEXPECT(b - a >= 2 * NSEC_PER_MSEC);
    KEXPECT(b - a < 500 * NSEC_PER_MSEC);
}

static volatile int fired;
static volatile uint64_t fired_at;

static void on_timer(struct ktimer *t)
{
    fired++;
    fired_at = jiffies;
}

KTEST(timer_wheel_fires_in_order)
{
    KEXPECT(irqs_enabled());
    static struct ktimer a, b, far;
    fired = 0;
    ktimer_init(&a, on_timer, NULL);
    ktimer_init(&b, on_timer, NULL);
    ktimer_init(&far, on_timer, NULL);
    uint64_t start = jiffies;
    ktimer_arm(&a, 3);
    ktimer_arm(&b, 5);
    ktimer_arm(&far, 256 + 3);      /* same slot as `a`, one lap later */
    KEXPECT(ktimer_cancel(&b));
    KEXPECT(!ktimer_cancel(&b));
    uint64_t deadline = clock_monotonic_ns() + 2 * NSEC_PER_SEC;
    while (fired < 1 && clock_monotonic_ns() < deadline) hlt();
    KEXPECT_EQ(fired, 1);
    KEXPECT(fired_at >= start + 3);
    KEXPECT(ktimer_pending(&far));
    KEXPECT(!ktimer_pending(&a));
    /* Wait a little longer: `b` was cancelled, `far` is a lap away. */
    uint64_t until = jiffies + 6;
    while (jiffies < until) hlt();
    KEXPECT_EQ(fired, 1);
    KEXPECT(ktimer_cancel(&far));
}
