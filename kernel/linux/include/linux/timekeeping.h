/* linux/timekeeping.h: reading the clocks.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_TIMEKEEPING_H
#define _LKPI_LINUX_TIMEKEEPING_H
#include <linux/ktime.h>
#include <lkpi/os.h>

static inline ktime_t ktime_get(void) { return (ktime_t)lkpi_os_monotonic_ns(); }
static inline u64 ktime_get_ns(void) { return lkpi_os_monotonic_ns(); }
static inline ktime_t ktime_get_raw(void) { return ktime_get(); }
static inline u64 ktime_get_raw_ns(void) { return ktime_get_ns(); }
static inline u64 ktime_get_mono_fast_ns(void) { return ktime_get_ns(); }
static inline u64 ktime_get_raw_fast_ns(void) { return ktime_get_ns(); }
static inline ktime_t ktime_get_boottime(void) { return ktime_get(); }
static inline u64 ktime_get_boottime_ns(void) { return ktime_get_ns(); }
static inline u64 ktime_get_boot_fast_ns(void) { return ktime_get_ns(); }
static inline ktime_t ktime_get_real(void) { return (ktime_t)lkpi_os_realtime_ns(); }
static inline u64 ktime_get_real_ns(void) { return (u64)lkpi_os_realtime_ns(); }
static inline u64 ktime_get_real_fast_ns(void) { return ktime_get_real_ns(); }
static inline ktime_t ktime_get_clocktai(void) { return ktime_get_real(); }
static inline time64_t ktime_get_seconds(void) { return (time64_t)(ktime_get_ns() / NSEC_PER_SEC); }
static inline time64_t ktime_get_real_seconds(void) { return (time64_t)(ktime_get_real_ns() / NSEC_PER_SEC); }
static inline time64_t ktime_get_boottime_seconds(void) { return ktime_get_seconds(); }
static inline void ktime_get_ts64(struct timespec64 *ts) { *ts = ns_to_timespec64(ktime_get()); }
static inline void ktime_get_raw_ts64(struct timespec64 *ts) { *ts = ns_to_timespec64(ktime_get()); }
static inline void ktime_get_boottime_ts64(struct timespec64 *ts) { *ts = ns_to_timespec64(ktime_get()); }
static inline void ktime_get_real_ts64(struct timespec64 *ts) { *ts = ns_to_timespec64(ktime_get_real()); }
static inline void ktime_get_coarse_real_ts64(struct timespec64 *ts) { ktime_get_real_ts64(ts); }
static inline void ktime_get_coarse_ts64(struct timespec64 *ts) { ktime_get_ts64(ts); }
#define getnstimeofday64(ts) ktime_get_real_ts64(ts)
#define ktime_get_coarse() ktime_get()
#endif
