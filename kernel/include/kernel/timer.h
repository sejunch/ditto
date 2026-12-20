/* timer.h: the periodic tick and software timers.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_TIMER_H
#define KERNEL_TIMER_H

#include <kernel/deck.h>
#include <kernel/types.h>

struct ktimer {
    struct deck_node node;
    uint64_t expires;               /* jiffies */
    void (*fn)(struct ktimer *t);
    void *data;
    uint32_t slot;
};

void timer_init(void);              /* start the tick on the BSP */
void timer_init_ap(void);           /* start the tick on another CPU */

void ktimer_init(struct ktimer *t, void (*fn)(struct ktimer *), void *data);
/* (Re)arm to fire `ticks` from now (at least one tick). */
void ktimer_arm(struct ktimer *t, uint64_t ticks);
/* Disarm; returns true if it was pending. */
bool ktimer_cancel(struct ktimer *t);
bool ktimer_pending(const struct ktimer *t);

/* Precise timers, in CLOCK_MONOTONIC nanoseconds.  The callback runs in
 * interrupt context on the CPU that armed it (or the next to take a
 * timer interrupt); it may re-arm its own timer. */
struct hrtimer {
    struct deck_node node;
    uint64_t expires_ns;
    void (*fn)(struct hrtimer *t);
    void *data;
};

void hrtimer_init(struct hrtimer *t, void (*fn)(struct hrtimer *), void *data);
void hrtimer_arm(struct hrtimer *t, uint64_t expires_ns);
bool hrtimer_cancel(struct hrtimer *t);
bool hrtimer_pending(const struct hrtimer *t);

static inline uint64_t ms_to_ticks(uint64_t ms) { return (ms * 250 + 999) / 1000; }

/* Called from the tick on each CPU; the scheduler overrides it. */
void scheduler_tick(bool user);   /* user: the tick interrupted user mode */

#endif
