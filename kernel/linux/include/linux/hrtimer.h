/*
 * linux/hrtimer.h: high-resolution timers on Ditto's hrtimers.  The
 * callback runs from the timer interrupt (hard interrupt context).
 * CLOCK_MONOTONIC and the clocks equal to it here (BOOTTIME, RAW) are
 * supported; CLOCK_REALTIME times are converted when started.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_HRTIMER_H
#define _LKPI_LINUX_HRTIMER_H
#include <linux/types.h>
#include <linux/ktime.h>
#include <linux/time.h>
#include <lkpi/os.h>

enum hrtimer_mode {
    HRTIMER_MODE_ABS = 0x00,
    HRTIMER_MODE_REL = 0x01,
    HRTIMER_MODE_PINNED = 0x02,
    HRTIMER_MODE_SOFT = 0x04,
    HRTIMER_MODE_HARD = 0x08,
    HRTIMER_MODE_ABS_PINNED = 0x02,
    HRTIMER_MODE_REL_PINNED = 0x03,
    HRTIMER_MODE_ABS_SOFT = 0x04,
    HRTIMER_MODE_REL_SOFT = 0x05,
    HRTIMER_MODE_ABS_HARD = 0x08,
    HRTIMER_MODE_REL_HARD = 0x09,
};
enum hrtimer_restart { HRTIMER_NORESTART, HRTIMER_RESTART };

struct hrtimer {
    struct lkpi_os_hrtimer os;
    ktime_t expires;            /* CLOCK_MONOTONIC */
    enum hrtimer_restart (*function)(struct hrtimer *t);
    clockid_t clock;
    int armed, running;
};

void lkpi_hrtimer_setup(struct hrtimer *t, enum hrtimer_restart (*fn)(struct hrtimer *), clockid_t clock, enum hrtimer_mode mode);
void lkpi_hrtimer_start(struct hrtimer *t, ktime_t tim, enum hrtimer_mode mode);
int lkpi_hrtimer_cancel(struct hrtimer *t, bool sync);
u64 lkpi_hrtimer_forward(struct hrtimer *t, ktime_t now, ktime_t interval);

static inline void hrtimer_setup(struct hrtimer *t, enum hrtimer_restart (*fn)(struct hrtimer *), clockid_t clock, enum hrtimer_mode mode)
{ lkpi_hrtimer_setup(t, fn, clock, mode); }
/* The old form: the caller sets ->function afterwards. */
static inline void hrtimer_init(struct hrtimer *t, clockid_t clock, enum hrtimer_mode mode)
{ lkpi_hrtimer_setup(t, NULL, clock, mode); }
static inline void hrtimer_start(struct hrtimer *t, ktime_t tim, enum hrtimer_mode mode) { lkpi_hrtimer_start(t, tim, mode); }
static inline void hrtimer_start_range_ns(struct hrtimer *t, ktime_t tim, u64 slack, enum hrtimer_mode mode)
{ (void)slack; lkpi_hrtimer_start(t, tim, mode); }
static inline void hrtimer_restart(struct hrtimer *t) { lkpi_hrtimer_start(t, t->expires, HRTIMER_MODE_ABS); }
/* 1 when it was queued; waits for a running callback. */
static inline int hrtimer_cancel(struct hrtimer *t) { return lkpi_hrtimer_cancel(t, true); }
/* -1 when the callback is running (not cancelled), else as above. */
static inline int hrtimer_try_to_cancel(struct hrtimer *t) { return lkpi_hrtimer_cancel(t, false); }
static inline bool hrtimer_active(const struct hrtimer *t) { return READ_ONCE(t->armed) || READ_ONCE(t->running); }
static inline bool hrtimer_is_queued(const struct hrtimer *t) { return READ_ONCE(t->armed); }
static inline bool hrtimer_callback_running(const struct hrtimer *t) { return READ_ONCE(t->running); }
static inline ktime_t hrtimer_get_expires(const struct hrtimer *t) { return t->expires; }
static inline s64 hrtimer_get_expires_ns(const struct hrtimer *t) { return t->expires; }
static inline ktime_t hrtimer_get_softexpires(const struct hrtimer *t) { return t->expires; }
static inline void hrtimer_set_expires(struct hrtimer *t, ktime_t time) { t->expires = time; }
static inline void hrtimer_set_expires_range_ns(struct hrtimer *t, ktime_t time, u64 delta) { (void)delta; t->expires = time; }
static inline void hrtimer_add_expires_ns(struct hrtimer *t, u64 ns) { t->expires += (s64)ns; }
static inline void hrtimer_add_expires(struct hrtimer *t, ktime_t time) { t->expires += time; }
static inline ktime_t hrtimer_get_remaining(const struct hrtimer *t) { return t->expires - ktime_get(); }
static inline ktime_t hrtimer_expires_remaining(const struct hrtimer *t) { return t->expires - ktime_get(); }
static inline ktime_t hrtimer_cb_get_time(const struct hrtimer *t) { (void)t; return ktime_get(); }
/* Move the expiry past now in steps of interval; returns the steps. */
static inline u64 hrtimer_forward(struct hrtimer *t, ktime_t now, ktime_t interval) { return lkpi_hrtimer_forward(t, now, interval); }
static inline u64 hrtimer_forward_now(struct hrtimer *t, ktime_t interval) { return lkpi_hrtimer_forward(t, ktime_get(), interval); }
#endif
