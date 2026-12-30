/*
 * timer.c: timer_list and hrtimer on Ditto's ktimer and hrtimer.
 *
 * One lock (irq-safe) covers the armed and running state of every
 * linuxkpi timer, so arming, cancelling and firing never race:
 *
 *   - arming sets armed and (re)arms the Ditto timer;
 *   - the Ditto callback runs the Linux callback only if armed is still
 *     set, clearing it and setting running first, all under the lock;
 *   - cancelling clears armed and cancels the Ditto timer; the _sync
 *     forms then wait until running is clear.
 *
 * The callback runs without the lock, so it may re-arm its timer.  It
 * counts as softirq (timer_list) or hardirq (hrtimer) context.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/spinlock.h>
#include <linux/hardirq.h>
#include <linux/sched.h>

static DEFINE_SPINLOCK(timer_lock);

static void wait_not_running(int *running)
{
    /* The callback runs in an interrupt, on another CPU when it runs at
     * all now (we are in task context here); it does not take long. */
    while (READ_ONCE(*running)) {
        if (in_atomic() || irqs_disabled()) cpu_relax();
        else lkpi_os_yield();
    }
}

/* ---- timer_list ---- */

static void timer_fire(void *arg)
{
    struct timer_list *t = arg;
    unsigned long f;
    spin_lock_irqsave(&timer_lock, f);
    bool go = t->armed;
    t->armed = 0;
    if (go) t->running = 1;
    spin_unlock_irqrestore(&timer_lock, f);
    if (!go) return;
    __preempt_count_add(SOFTIRQ_OFFSET);
    t->function(t);
    __preempt_count_sub(SOFTIRQ_OFFSET);
    smp_store_release(&t->running, 0);
}

void lkpi_timer_setup(struct timer_list *t, void (*fn)(struct timer_list *), unsigned int flags)
{
    memset(t, 0, sizeof *t);
    t->function = fn;
    t->flags = flags;
    lkpi_os_timer_init(&t->os, timer_fire, t);
    t->inited = 1;
}

/* Returns 1 when the timer was pending (and is now moved). */
int lkpi_mod_timer(struct timer_list *t, unsigned long expires)
{
    unsigned long f;
    spin_lock_irqsave(&timer_lock, f);
    if (!t->inited) {           /* DEFINE_TIMER / DECLARE_DELAYED_WORK */
        lkpi_os_timer_init(&t->os, timer_fire, t);
        t->inited = 1;
    }
    int was = t->armed;
    if (t->shutdown) {
        spin_unlock_irqrestore(&timer_lock, f);
        return was;
    }
    t->expires = expires;
    long delta = (long)(expires - jiffies);
    t->armed = 1;
    lkpi_os_timer_arm(&t->os, delta > 0 ? (u64)delta : 1);
    spin_unlock_irqrestore(&timer_lock, f);
    return was;
}

int lkpi_timer_delete(struct timer_list *t, bool sync, bool shutdown)
{
    unsigned long f;
    spin_lock_irqsave(&timer_lock, f);
    int was = t->armed;
    t->armed = 0;
    if (shutdown) t->shutdown = 1;
    if (t->inited) lkpi_os_timer_cancel(&t->os);
    spin_unlock_irqrestore(&timer_lock, f);
    if (sync) {
        wait_not_running(&t->running);
        /* A callback that re-armed itself meanwhile: cancel that too. */
        spin_lock_irqsave(&timer_lock, f);
        if (t->armed) {
            t->armed = 0;
            lkpi_os_timer_cancel(&t->os);
            was = 1;
        }
        spin_unlock_irqrestore(&timer_lock, f);
        wait_not_running(&t->running);
    }
    return was;
}

/* ---- hrtimer ---- */

static void hrtimer_fire(void *arg)
{
    struct hrtimer *t = arg;
    unsigned long f;
    spin_lock_irqsave(&timer_lock, f);
    bool go = t->armed && t->function;
    t->armed = 0;
    if (go) t->running = 1;
    spin_unlock_irqrestore(&timer_lock, f);
    if (!go) return;
    __irq_enter();
    enum hrtimer_restart r = t->function(t);
    __irq_exit();
    spin_lock_irqsave(&timer_lock, f);
    /* HRTIMER_RESTART: again at the expiry the callback moved forward
     * (unless it was started or cancelled meanwhile). */
    if (r == HRTIMER_RESTART && !t->armed) {
        t->armed = 1;
        lkpi_os_hrtimer_arm(&t->os, (u64)t->expires);
    }
    t->running = 0;
    spin_unlock_irqrestore(&timer_lock, f);
}

void lkpi_hrtimer_setup(struct hrtimer *t, enum hrtimer_restart (*fn)(struct hrtimer *), clockid_t clock, enum hrtimer_mode mode)
{
    (void)mode;
    memset(t, 0, sizeof *t);
    t->function = fn;
    t->clock = clock;
    lkpi_os_hrtimer_init(&t->os, hrtimer_fire, t);
}

void lkpi_hrtimer_start(struct hrtimer *t, ktime_t tim, enum hrtimer_mode mode)
{
    unsigned long f;
    ktime_t now = ktime_get();
    if (mode & HRTIMER_MODE_REL) tim = ktime_add(now, tim);
    else if (t->clock == CLOCK_REALTIME || t->clock == CLOCK_TAI) tim = now + (tim - ktime_get_real());
    if (tim < 0) tim = 0;
    spin_lock_irqsave(&timer_lock, f);
    t->expires = tim;
    t->armed = 1;
    lkpi_os_hrtimer_arm(&t->os, (u64)tim);
    spin_unlock_irqrestore(&timer_lock, f);
}

int lkpi_hrtimer_cancel(struct hrtimer *t, bool sync)
{
    unsigned long f;
    spin_lock_irqsave(&timer_lock, f);
    if (!sync && t->running) {
        spin_unlock_irqrestore(&timer_lock, f);
        return -1;
    }
    int was = t->armed;
    t->armed = 0;
    lkpi_os_hrtimer_cancel(&t->os);
    spin_unlock_irqrestore(&timer_lock, f);
    if (sync) {
        wait_not_running(&t->running);
        spin_lock_irqsave(&timer_lock, f);
        if (t->armed) {         /* restarted by its callback */
            t->armed = 0;
            lkpi_os_hrtimer_cancel(&t->os);
            was = 1;
        }
        spin_unlock_irqrestore(&timer_lock, f);
    }
    return was;
}

u64 lkpi_hrtimer_forward(struct hrtimer *t, ktime_t now, ktime_t interval)
{
    if (interval <= 0 || t->expires > now) return 0;
    u64 n = (u64)((now - t->expires) / interval) + 1;
    t->expires += (ktime_t)n * interval;
    return n;
}
