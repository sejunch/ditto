/*
 * linux/jiffies.h: Ditto's tick count, at Ditto's HZ (250).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_JIFFIES_H
#define _LKPI_LINUX_JIFFIES_H
#include <linux/types.h>
#include <linux/limits.h>
#include <linux/time64.h>
#include <lkpi/os.h>

#define HZ 250
#define USER_HZ 100
#define jiffies_64 jiffies
#define INITIAL_JIFFIES 0
#define MAX_JIFFY_OFFSET ((LONG_MAX >> 1) - 1)
static inline u64 get_jiffies_64(void) { return READ_ONCE(jiffies); }

#define time_after(a, b)     ((long)((b) - (a)) < 0)
#define time_before(a, b)    time_after(b, a)
#define time_after_eq(a, b)  ((long)((a) - (b)) >= 0)
#define time_before_eq(a, b) time_after_eq(b, a)
#define time_in_range(a, b, c) (time_after_eq(a, b) && time_before_eq(a, c))
#define time_in_range_open(a, b, c) (time_after_eq(a, b) && time_before(a, c))
#define time_after64(a, b)     ((s64)((b) - (a)) < 0)
#define time_before64(a, b)    time_after64(b, a)
#define time_after_eq64(a, b)  ((s64)((a) - (b)) >= 0)
#define time_before_eq64(a, b) time_after_eq64(b, a)
#define time_is_before_jiffies(a)    time_after(jiffies, a)
#define time_is_after_jiffies(a)     time_before(jiffies, a)
#define time_is_before_eq_jiffies(a) time_after_eq(jiffies, a)
#define time_is_after_eq_jiffies(a)  time_before_eq(jiffies, a)

/* Rounding up, as Linux: a timeout never comes early. */
static inline unsigned long msecs_to_jiffies(const unsigned int m)
{
    if ((int)m < 0) return MAX_JIFFY_OFFSET;
    return ((unsigned long)m * HZ + MSEC_PER_SEC - 1) / MSEC_PER_SEC;
}
static inline unsigned long usecs_to_jiffies(const unsigned int u)
{
    if ((int)u < 0) return MAX_JIFFY_OFFSET;
    return ((unsigned long)u * HZ + USEC_PER_SEC - 1) / USEC_PER_SEC;
}
static inline unsigned long nsecs_to_jiffies(u64 n) { return (unsigned long)((n + NSEC_PER_SEC / HZ - 1) / (NSEC_PER_SEC / HZ)); }
static inline u64 nsecs_to_jiffies64(u64 n) { return nsecs_to_jiffies(n); }
static inline unsigned int jiffies_to_msecs(const unsigned long j) { return (unsigned int)(j * (MSEC_PER_SEC / HZ)); }
static inline unsigned int jiffies_to_usecs(const unsigned long j) { return (unsigned int)(j * (USEC_PER_SEC / HZ)); }
static inline u64 jiffies_to_nsecs(const unsigned long j) { return (u64)j * (NSEC_PER_SEC / HZ); }
static inline u64 jiffies64_to_nsecs(u64 j) { return j * (NSEC_PER_SEC / HZ); }
static inline u64 jiffies64_to_msecs(u64 j) { return j * (MSEC_PER_SEC / HZ); }
static inline clock_t jiffies_to_clock_t(unsigned long x) { return (clock_t)(x / (HZ / USER_HZ)); }
static inline unsigned long timespec64_to_jiffies(const struct timespec64 *ts)
{ return nsecs_to_jiffies((u64)ts->tv_sec * NSEC_PER_SEC + (u64)ts->tv_nsec); }
static inline void jiffies_to_timespec64(const unsigned long j, struct timespec64 *ts)
{
    u64 ns = jiffies_to_nsecs(j);
    ts->tv_sec = (time64_t)(ns / NSEC_PER_SEC);
    ts->tv_nsec = (long)(ns % NSEC_PER_SEC);
}
static inline unsigned long round_jiffies(unsigned long j) { return j; }
static inline unsigned long round_jiffies_relative(unsigned long j) { return j; }
static inline unsigned long round_jiffies_up(unsigned long j) { return j; }
static inline unsigned long round_jiffies_up_relative(unsigned long j) { return j; }
#endif
