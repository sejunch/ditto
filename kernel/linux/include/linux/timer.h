/*
 * linux/timer.h: timer_list on Ditto's tick timers (ktimer).  The
 * callback runs from the timer interrupt, counted as softirq context.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_TIMER_H
#define _LKPI_LINUX_TIMER_H
#include <linux/types.h>
#include <linux/jiffies.h>
#include <linux/compiler.h>
#include <lkpi/os.h>

#define TIMER_DEFERRABLE 0x00080000
#define TIMER_PINNED     0x00100000
#define TIMER_IRQSAFE    0x00200000

struct timer_list {
    struct lkpi_os_timer os;
    unsigned long expires;
    void (*function)(struct timer_list *t);
    u32 flags;
    int armed;          /* queued with Ditto and not yet fired or cancelled */
    int running;        /* the callback is running */
    int shutdown;       /* timer_shutdown(): never arm again */
    int inited;         /* os set up (a static timer is set up on first use) */
};

void lkpi_timer_setup(struct timer_list *t, void (*fn)(struct timer_list *), unsigned int flags);
int lkpi_mod_timer(struct timer_list *t, unsigned long expires);
int lkpi_timer_delete(struct timer_list *t, bool sync, bool shutdown);

#define timer_setup(t, fn, flags) lkpi_timer_setup(t, fn, flags)
#define timer_setup_on_stack(t, fn, flags) lkpi_timer_setup(t, fn, flags)
#define destroy_timer_on_stack(t) do { } while (0)
#define from_timer(var, callback_timer, timer_fieldname) container_of(callback_timer, typeof(*var), timer_fieldname)
#define timer_container_of(var, callback_timer, timer_fieldname) from_timer(var, callback_timer, timer_fieldname)
static inline int mod_timer(struct timer_list *t, unsigned long expires) { return lkpi_mod_timer(t, expires); }
static inline int mod_timer_pending(struct timer_list *t, unsigned long expires)
{ return READ_ONCE(t->armed) ? lkpi_mod_timer(t, expires) : 0; }
static inline int timer_reduce(struct timer_list *t, unsigned long expires)
{ return (READ_ONCE(t->armed) && time_before_eq(t->expires, expires)) ? 1 : lkpi_mod_timer(t, expires); }
static inline void add_timer(struct timer_list *t) { (void)lkpi_mod_timer(t, t->expires); }
static inline void add_timer_on(struct timer_list *t, int cpu) { (void)cpu; add_timer(t); }
static inline void add_timer_local(struct timer_list *t) { add_timer(t); }
static inline int timer_pending(const struct timer_list *t) { return READ_ONCE(t->armed); }
/* Returns 1 when the timer was pending. */
static inline int timer_delete(struct timer_list *t) { return lkpi_timer_delete(t, false, false); }
static inline int timer_delete_sync(struct timer_list *t) { return lkpi_timer_delete(t, true, false); }
static inline int timer_shutdown(struct timer_list *t) { return lkpi_timer_delete(t, false, true); }
static inline int timer_shutdown_sync(struct timer_list *t) { return lkpi_timer_delete(t, true, true); }
static inline int del_timer(struct timer_list *t) { return timer_delete(t); }
static inline int del_timer_sync(struct timer_list *t) { return timer_delete_sync(t); }
static inline int try_to_del_timer_sync(struct timer_list *t) { return READ_ONCE(t->running) ? -1 : timer_delete(t); }
#endif
