/*
 * Unit tests for the linuxkpi's deferred work and time: workqueues
 * (ordering, flush, cancel, requeue, destroy), delayed work, timer_list,
 * hrtimer and the sleeps.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/workqueue.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/completion.h>
#include <linux/slab.h>
#include <linux/sched.h>

/* ---- workqueues ---- */

struct order_item { struct work_struct work; int id; };
static int order_log[16];
static volatile int order_n;
static DECLARE_COMPLETION(order_done);

static void order_fn(struct work_struct *w)
{
    struct order_item *it = container_of(w, struct order_item, work);
    if (it->id % 3 == 0) msleep(2);
    order_log[order_n++] = it->id;
    if (order_n == 8) complete(&order_done);
}

KTEST(lkpi_workqueue_ordered)
{
    struct workqueue_struct *wq = alloc_ordered_workqueue("lkpi-ordered", 0);
    KEXPECT(wq != NULL);
    struct order_item items[8];
    order_n = 0;
    reinit_completion(&order_done);
    for (int i = 0; i < 8; i++) {
        items[i].id = i;
        INIT_WORK(&items[i].work, order_fn);
        KEXPECT(queue_work(wq, &items[i].work));
    }
    KEXPECT(!queue_work(wq, &items[7].work) || order_n == 8);   /* pending: not queued twice */
    wait_for_completion(&order_done);
    for (int i = 0; i < 8; i++) KEXPECT_EQ(order_log[i], i);
    flush_workqueue(wq);
    destroy_workqueue(wq);
}

static volatile int slow_runs, slow_started;
static void slow_fn(struct work_struct *w)
{
    (void)w;
    WRITE_ONCE(slow_started, 1);
    msleep(20);
    slow_runs++;
}

static volatile int requeue_left;
static struct workqueue_struct *requeue_wq;
static void requeue_fn(struct work_struct *w)
{
    if (--requeue_left > 0) queue_work(requeue_wq, w);
}

KTEST(lkpi_workqueue_flush_cancel)
{
    struct workqueue_struct *wq = alloc_workqueue("lkpi-wq", WQ_UNBOUND, 0);
    KEXPECT(wq != NULL);
    struct work_struct w;
    INIT_WORK(&w, slow_fn);

    /* flush_work waits for the queued run. */
    slow_runs = slow_started = 0;
    KEXPECT(queue_work(wq, &w));
    KEXPECT(work_pending(&w) || slow_started);
    KEXPECT(flush_work(&w));
    KEXPECT_EQ(slow_runs, 1);
    KEXPECT(!work_pending(&w));
    KEXPECT(!flush_work(&w));                   /* nothing to wait for */

    /* cancel_work_sync on a running item waits for it to end. */
    slow_started = 0;
    queue_work(wq, &w);
    while (!READ_ONCE(slow_started)) msleep(1);
    KEXPECT(!cancel_work_sync(&w));             /* running, not pending */
    KEXPECT_EQ(slow_runs, 2);
    KEXPECT_EQ(work_busy(&w), 0);

    /* cancel before it runs: an ordered queue kept busy by another item */
    struct workqueue_struct *owq = alloc_ordered_workqueue("lkpi-o2", 0);
    struct work_struct busy, victim;
    INIT_WORK(&busy, slow_fn);
    INIT_WORK(&victim, slow_fn);
    slow_runs = slow_started = 0;
    queue_work(owq, &busy);
    queue_work(owq, &victim);
    KEXPECT(cancel_work_sync(&victim));         /* was pending */
    flush_workqueue(owq);
    KEXPECT_EQ(slow_runs, 1);                   /* only busy ran */
    KEXPECT(queue_work(owq, &victim));          /* can be queued again */
    flush_work(&victim);
    KEXPECT_EQ(slow_runs, 2);
    destroy_workqueue(owq);

    /* A work item that queues itself again; flush_workqueue and drain. */
    struct work_struct rq;
    INIT_WORK(&rq, requeue_fn);
    requeue_left = 5;
    requeue_wq = wq;
    queue_work(wq, &rq);
    drain_workqueue(wq);
    KEXPECT_EQ(requeue_left, 0);
    destroy_workqueue(wq);

    /* The system queue */
    slow_runs = 0;
    KEXPECT(schedule_work(&w));
    flush_work(&w);
    KEXPECT_EQ(slow_runs, 1);
}

static volatile u64 dw_ran_at;
static volatile int dw_runs;
static void dw_fn(struct work_struct *w)
{
    (void)to_delayed_work(w);
    dw_ran_at = ktime_get_ns();
    dw_runs++;
}

KTEST(lkpi_delayed_work)
{
    struct delayed_work dw;
    INIT_DELAYED_WORK(&dw, dw_fn);
    dw_runs = 0;
    u64 t0 = ktime_get_ns();
    KEXPECT(schedule_delayed_work(&dw, msecs_to_jiffies(40)));
    KEXPECT(delayed_work_pending(&dw));
    KEXPECT(!schedule_delayed_work(&dw, 1));    /* already pending */
    msleep(10);
    KEXPECT_EQ(dw_runs, 0);                     /* not early */
    while (!READ_ONCE(dw_runs) && ktime_get_ns() - t0 < 2000 * NSEC_PER_MSEC) msleep(2);
    KEXPECT_EQ(dw_runs, 1);
    KEXPECT(dw_ran_at - t0 >= 36 * NSEC_PER_MSEC);
    KEXPECT(dw_ran_at - t0 < 1000 * NSEC_PER_MSEC);

    /* cancelled before its time: never runs */
    dw_runs = 0;
    schedule_delayed_work(&dw, msecs_to_jiffies(30));
    KEXPECT(cancel_delayed_work_sync(&dw));
    msleep(50);
    KEXPECT_EQ(dw_runs, 0);
    KEXPECT(!cancel_delayed_work(&dw));

    /* mod_delayed_work moves it; flush_delayed_work runs it now */
    schedule_delayed_work(&dw, msecs_to_jiffies(5000));
    KEXPECT(mod_delayed_work(system_wq, &dw, msecs_to_jiffies(10)));
    msleep(60);
    KEXPECT_EQ(dw_runs, 1);
    schedule_delayed_work(&dw, msecs_to_jiffies(5000));
    t0 = ktime_get_ns();
    KEXPECT(flush_delayed_work(&dw));
    KEXPECT_EQ(dw_runs, 2);
    KEXPECT(ktime_get_ns() - t0 < 1000 * NSEC_PER_MSEC);
    KEXPECT(queue_delayed_work(system_long_wq, &dw, 0));
    flush_delayed_work(&dw);
    KEXPECT_EQ(dw_runs, 3);
}

/* ---- timer_list ---- */

struct tl { struct timer_list t; volatile int fired; volatile u64 at; int rearm; volatile int in_irq; };

static void tl_fn(struct timer_list *t)
{
    struct tl *x = from_timer(x, t, t);
    x->at = ktime_get_ns();
    x->in_irq = in_interrupt();
    x->fired++;
    if (x->rearm-- > 0) mod_timer(&x->t, jiffies + 1);
}

KTEST(lkpi_timer_list)
{
    struct tl x = { 0 };
    timer_setup(&x.t, tl_fn, 0);
    KEXPECT(!timer_pending(&x.t));
    u64 t0 = ktime_get_ns();
    KEXPECT_EQ(mod_timer(&x.t, jiffies + msecs_to_jiffies(20)), 0);
    KEXPECT(timer_pending(&x.t));
    KEXPECT_EQ(mod_timer(&x.t, jiffies + msecs_to_jiffies(20)), 1);
    while (!READ_ONCE(x.fired) && ktime_get_ns() - t0 < 2000 * NSEC_PER_MSEC) msleep(1);
    KEXPECT_EQ(x.fired, 1);
    KEXPECT(x.at - t0 >= 16 * NSEC_PER_MSEC);
    KEXPECT(x.in_irq);
    KEXPECT(!timer_pending(&x.t));

    /* deleted before it fires */
    x.fired = 0;
    mod_timer(&x.t, jiffies + msecs_to_jiffies(20));
    KEXPECT_EQ(timer_delete_sync(&x.t), 1);
    msleep(40);
    KEXPECT_EQ(x.fired, 0);
    KEXPECT_EQ(del_timer(&x.t), 0);

    /* re-armed from its own callback, then stopped for good */
    x.fired = 0;
    x.rearm = 3;
    mod_timer(&x.t, jiffies + 1);
    t0 = ktime_get_ns();
    while (READ_ONCE(x.fired) < 4 && ktime_get_ns() - t0 < 2000 * NSEC_PER_MSEC) msleep(1);
    KEXPECT_EQ(x.fired, 4);
    x.rearm = 1000;
    mod_timer(&x.t, jiffies + 1);
    msleep(20);
    timer_shutdown_sync(&x.t);
    int n = x.fired;
    msleep(20);
    KEXPECT_EQ(x.fired, n);                     /* no more after shutdown */
    mod_timer(&x.t, jiffies + 1);               /* ignored */
    msleep(20);
    KEXPECT_EQ(x.fired, n);
}

/* ---- hrtimer ---- */

struct hr { struct hrtimer t; volatile int fired; volatile u64 at; int periodic; };

static enum hrtimer_restart hr_fn(struct hrtimer *t)
{
    struct hr *x = container_of(t, struct hr, t);
    x->at = ktime_get_ns();
    x->fired++;
    if (x->periodic && x->fired < 5) {
        hrtimer_forward_now(t, ms_to_ktime(2));
        return HRTIMER_RESTART;
    }
    return HRTIMER_NORESTART;
}

KTEST(lkpi_hrtimer)
{
    struct hr x = { 0 };
    hrtimer_setup(&x.t, hr_fn, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
    u64 t0 = ktime_get_ns();
    hrtimer_start(&x.t, ms_to_ktime(5), HRTIMER_MODE_REL);
    KEXPECT(hrtimer_active(&x.t));
    while (!READ_ONCE(x.fired) && ktime_get_ns() - t0 < 2000 * NSEC_PER_MSEC) msleep(1);
    KEXPECT_EQ(x.fired, 1);
    KEXPECT(x.at - t0 >= 5 * NSEC_PER_MSEC);
    KEXPECT(!hrtimer_active(&x.t));

    x.fired = 0;
    hrtimer_start(&x.t, ms_to_ktime(20), HRTIMER_MODE_REL);
    KEXPECT_EQ(hrtimer_cancel(&x.t), 1);
    msleep(40);
    KEXPECT_EQ(x.fired, 0);
    KEXPECT_EQ(hrtimer_cancel(&x.t), 0);

    /* periodic: HRTIMER_RESTART with hrtimer_forward_now */
    x.fired = 0;
    x.periodic = 1;
    t0 = ktime_get_ns();
    hrtimer_start(&x.t, ktime_add_ms(ktime_get(), 2), HRTIMER_MODE_ABS);
    while (READ_ONCE(x.fired) < 5 && ktime_get_ns() - t0 < 2000 * NSEC_PER_MSEC) msleep(1);
    KEXPECT_EQ(x.fired, 5);
    KEXPECT(x.at - t0 >= 8 * NSEC_PER_MSEC);
    hrtimer_cancel(&x.t);

    /* the old form: init, then ->function */
    struct hr y = { 0 };
    hrtimer_init(&y.t, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
    y.t.function = hr_fn;
    hrtimer_start(&y.t, ktime_set(0, 1000000), HRTIMER_MODE_REL);
    msleep(20);
    KEXPECT_EQ(y.fired, 1);
}

/* ---- sleeps ---- */

KTEST(lkpi_sleeps)
{
    u64 t0 = ktime_get_ns();
    msleep(20);
    u64 dt = ktime_get_ns() - t0;
    KEXPECT(dt >= 16 * NSEC_PER_MSEC && dt < 1000 * NSEC_PER_MSEC);
    t0 = ktime_get_ns();
    usleep_range(3000, 4000);
    dt = ktime_get_ns() - t0;
    KEXPECT(dt >= 3 * NSEC_PER_MSEC && dt < 500 * NSEC_PER_MSEC);
    t0 = ktime_get_ns();
    udelay(500);
    KEXPECT(ktime_get_ns() - t0 >= 500 * NSEC_PER_USEC);
    t0 = ktime_get_ns();
    mdelay(2);
    KEXPECT(ktime_get_ns() - t0 >= 2 * NSEC_PER_MSEC);
    unsigned long j0 = jiffies;
    set_current_state(TASK_UNINTERRUPTIBLE);
    long left = schedule_timeout(msecs_to_jiffies(20));
    KEXPECT_EQ(left, 0);
    KEXPECT(time_after_eq(jiffies, j0 + msecs_to_jiffies(20)));
    KEXPECT_EQ(schedule_timeout_uninterruptible(0), 0);
    KEXPECT_EQ(msleep_interruptible(5), 0);
    KEXPECT_EQ(cond_resched(), 0);
}
