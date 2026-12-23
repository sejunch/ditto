/* time.h: clocks and delays.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_TIME_H
#define KERNEL_TIME_H

#include <kernel/types.h>

#define NSEC_PER_SEC  1000000000ULL
#define NSEC_PER_MSEC 1000000ULL
#define NSEC_PER_USEC 1000ULL

#define HZ 250                          /* scheduler tick rate */

struct timespec_k { int64_t sec; int64_t nsec; };

/* Wait using a fixed-frequency reference (ACPI PM timer or PIT).  Slow
 * and only for calibration; interrupts may stay enabled. */
void reference_delay_ns(uint64_t ns);

void time_init(void);                   /* calibrate TSC, read RTC */
uint64_t tsc_hz(void);
bool tsc_invariant(void);

/* Nanoseconds since boot, monotonic, from the TSC. */
uint64_t clock_monotonic_ns(void);
/* Wall clock: RTC at boot plus monotonic time. */
void clock_realtime(struct timespec_k *ts);
int64_t clock_boot_epoch(void);         /* Unix time at boot (moved by clock steps) */
int64_t clock_realtime_ns(void);        /* the wall clock in ns since 1970 */
/* Step the wall clock (settimeofday, clock_settime) and write the RTC. */
void clock_set_realtime(int64_t sec, int64_t nsec);

void udelay(uint64_t us);
void ndelay(uint64_t ns);

/* Timer tick bookkeeping, called from the timer interrupt on every CPU. */
extern volatile uint64_t jiffies;       /* BSP ticks since timer start */

/* RTC */
struct rtc_time { int year, mon, day, hour, min, sec; };
bool rtc_read(struct rtc_time *t);
void rtc_write(const struct rtc_time *t);   /* UTC */
int64_t rtc_to_unix(const struct rtc_time *t);
void unix_to_rtc(int64_t secs, struct rtc_time *t);

#endif
