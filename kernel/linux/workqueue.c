/*
 * workqueue.c: Linux workqueues on linuxkpi kernel threads.
 *
 * One irq-safe lock (wq_lock) covers every queue, every worker's current
 * item and the list of queues: work is queued from timers and
 * interrupts, and the checks below ("is this item running anywhere?")
 * look across queues.  The worker never touches a work item after its
 * function returns, since the function may free it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/workqueue.h>
#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>

#define MAX_WORKERS 4

struct worker {
    struct workqueue_struct *wq;
    struct task_struct *task;
    struct work_struct *current_work;   /* identity only: may be freed by its function */
    u64 current_seq;
};

struct workqueue_struct {
    char name[24];
    unsigned int flags;
    struct list_head node;              /* in all_wqs */
    struct list_head items;
    u64 next_seq;
    int nworkers;
    struct worker workers[MAX_WORKERS];
    struct wait_queue_head more;        /* workers wait for items */
    struct wait_queue_head done;        /* flushers wait for items to finish */
};

static DEFINE_SPINLOCK(wq_lock);
static LIST_HEAD(all_wqs);

/* ---- under wq_lock ---- */

static struct worker *running_worker(struct work_struct *work)
{
    struct workqueue_struct *wq;
    list_for_each_entry(wq, &all_wqs, node)
        for (int i = 0; i < wq->nworkers; i++)
            if (wq->workers[i].current_work == work) return &wq->workers[i];
    return NULL;
}

static struct work_struct *runnable_item(struct workqueue_struct *wq)
{
    struct work_struct *w;
    list_for_each_entry(w, &wq->items, entry)
        if (!running_worker(w)) return w;
    return NULL;
}

static void enqueue_locked(struct workqueue_struct *wq, struct work_struct *work)
{
    work->wq = wq;
    work->seq = ++wq->next_seq;
    list_add_tail(&work->entry, &wq->items);
}

/* ---- workers ---- */

static bool has_work(struct worker *w)
{
    unsigned long f;
    spin_lock_irqsave(&wq_lock, f);
    bool r = runnable_item(w->wq) != NULL;
    spin_unlock_irqrestore(&wq_lock, f);
    return r;
}

static int worker_fn(void *arg)
{
    struct worker *me = arg;
    struct workqueue_struct *wq = me->wq;
    unsigned long f;
    for (;;) {
        wait_event(wq->more, has_work(me) || kthread_should_stop());
        spin_lock_irqsave(&wq_lock, f);
        struct work_struct *work = runnable_item(wq);
        if (!work) {
            spin_unlock_irqrestore(&wq_lock, f);
            if (kthread_should_stop()) break;
            continue;
        }
        list_del_init(&work->entry);
        me->current_work = work;
        me->current_seq = work->seq;
        work_func_t fn = work->func;
        /* Pending ends as it starts, so the function may queue it again. */
        clear_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work));
        spin_unlock_irqrestore(&wq_lock, f);

        fn(work);
        if (WARN_ONCE(in_atomic() || irqs_disabled(), "workqueue %s: %p left atomic context\n", wq->name, (void *)fn))
            *lkpi_preempt_count_ptr() = 0;

        spin_lock_irqsave(&wq_lock, f);
        me->current_work = NULL;
        me->current_seq = 0;
        spin_unlock_irqrestore(&wq_lock, f);
        wake_up_all(&wq->done);
        /* An item held back because it was running here may go now. */
        wake_up_all(&wq->more);
    }
    return 0;
}

struct workqueue_struct *lkpi_alloc_workqueue(const char *fmt, unsigned int flags, int max_active, ...)
{
    struct workqueue_struct *wq = kzalloc(sizeof *wq, GFP_KERNEL);
    unsigned long f;
    va_list ap;
    might_sleep();
    if (!wq) return NULL;
    va_start(ap, max_active);
    lkpi_vsnprintf(wq->name, sizeof wq->name, fmt, ap);
    va_end(ap);
    wq->flags = flags;
    INIT_LIST_HEAD(&wq->items);
    init_waitqueue_head(&wq->more);
    init_waitqueue_head(&wq->done);
    int n = (flags & __WQ_ORDERED) || max_active == 1 ? 1 : MAX_WORKERS;
    if (max_active > 1 && max_active < n) n = max_active;
    for (int i = 0; i < n; i++) wq->workers[i].wq = wq;

    spin_lock_irqsave(&wq_lock, f);
    list_add_tail(&wq->node, &all_wqs);
    spin_unlock_irqrestore(&wq_lock, f);
    for (int i = 0; i < n; i++) {
        struct task_struct *t = kthread_create(worker_fn, &wq->workers[i], "kworker/%s", wq->name);
        if (IS_ERR(t)) break;
        spin_lock_irqsave(&wq_lock, f);
        wq->workers[i].task = t;
        wq->nworkers = i + 1;
        spin_unlock_irqrestore(&wq_lock, f);
        wake_up_process(t);
    }
    if (!wq->nworkers) {
        spin_lock_irqsave(&wq_lock, f);
        list_del(&wq->node);
        spin_unlock_irqrestore(&wq_lock, f);
        kfree(wq);
        return NULL;
    }
    return wq;
}

void lkpi_destroy_workqueue(struct workqueue_struct *wq)
{
    unsigned long f;
    if (!wq) return;
    lkpi_drain_workqueue(wq);
    for (int i = 0; i < wq->nworkers; i++) kthread_stop(wq->workers[i].task);
    spin_lock_irqsave(&wq_lock, f);
    WARN_ON(!list_empty(&wq->items));
    list_del(&wq->node);
    spin_unlock_irqrestore(&wq_lock, f);
    kfree(wq);
}

/* system_wq and the rest, made on first use (by a task, not an interrupt). */
struct workqueue_struct *lkpi_system_wq(int which)
{
    static struct workqueue_struct *wqs[3];
    static DEFINE_MUTEX(create_lock);
    static const char *const names[3] = { "events", "events_long", "events_unbound" };
    struct workqueue_struct *wq = smp_load_acquire(&wqs[which]);
    if (likely(wq)) return wq;
    WARN_ONCE(in_atomic() || irqs_disabled(), "linuxkpi: first use of a system workqueue from atomic context\n");
    mutex_lock(&create_lock);
    wq = wqs[which];
    if (!wq) {
        wq = lkpi_alloc_workqueue("%s", which == 2 ? WQ_UNBOUND : 0, 0, names[which]);
        if (!wq) panic("linuxkpi: cannot create workqueue %s", names[which]);
        smp_store_release(&wqs[which], wq);
    }
    mutex_unlock(&create_lock);
    return wq;
}

/* ---- queueing ---- */

void lkpi_work_init(struct work_struct *work, work_func_t func)
{
    memset(work, 0, sizeof *work);
    INIT_LIST_HEAD(&work->entry);
    work->func = func;
}

void lkpi_delayed_work_init(struct delayed_work *dw, work_func_t func)
{
    lkpi_work_init(&dw->work, func);
    timer_setup(&dw->timer, lkpi_delayed_work_timer_fn, 0);
    dw->wq = NULL;
    dw->cpu = 0;
}

/* The caller owns the pending bit. */
static void queue_owned(struct workqueue_struct *wq, struct work_struct *work)
{
    unsigned long f;
    spin_lock_irqsave(&wq_lock, f);
    if (!work->entry.next) INIT_LIST_HEAD(&work->entry);   /* DECLARE_WORK in zeroed memory */
    enqueue_locked(wq, work);
    spin_unlock_irqrestore(&wq_lock, f);
    wake_up(&wq->more);
}

bool lkpi_queue_work(struct workqueue_struct *wq, struct work_struct *work)
{
    if (test_and_set_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work))) return false;
    queue_owned(wq, work);
    return true;
}

void lkpi_delayed_work_timer_fn(struct timer_list *t)
{
    struct delayed_work *dw = from_timer(dw, t, timer);
    queue_owned(dw->wq, &dw->work);
}

bool lkpi_queue_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{
    if (test_and_set_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(&dw->work))) return false;
    if (!delay) {
        queue_owned(wq, &dw->work);
        return true;
    }
    dw->wq = wq;
    dw->timer.function = lkpi_delayed_work_timer_fn;
    mod_timer(&dw->timer, jiffies + delay);
    return true;
}

/*
 * Take the pending bit away from whoever has it: from the queue (the item
 * is taken off) or from the delayed-work timer (cancelled).  Returns
 * whether the item was pending; either way the caller owns the bit after.
 */
static bool grab_pending(struct work_struct *work, struct delayed_work *dw)
{
    unsigned long f;
    for (;;) {
        if (dw && timer_delete(&dw->timer)) return true;    /* the timer had it */
        if (!test_and_set_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work))) return false;
        spin_lock_irqsave(&wq_lock, f);
        if (work->entry.next && !list_empty(&work->entry)) {
            list_del_init(&work->entry);
            spin_unlock_irqrestore(&wq_lock, f);
            return true;
        }
        spin_unlock_irqrestore(&wq_lock, f);
        /* Between a timer firing and the queue: soon in the queue. */
        cpu_relax();
    }
}

static bool running_now(struct work_struct *work)
{
    unsigned long f;
    spin_lock_irqsave(&wq_lock, f);
    bool r = running_worker(work) != NULL;
    spin_unlock_irqrestore(&wq_lock, f);
    return r;
}

static void wait_done(struct work_struct *work, bool (*cond)(struct work_struct *))
{
    struct workqueue_struct *wq = READ_ONCE(work->wq);
    if (!wq) {
        while (!cond(work)) lkpi_os_yield();
        return;
    }
    wait_event(wq->done, cond(work));
}

static bool not_running(struct work_struct *work) { return !running_now(work); }

static bool cancel_common(struct work_struct *work, struct delayed_work *dw, bool sync)
{
    bool was = grab_pending(work, dw);
    if (sync) {
        might_sleep();
        wait_done(work, not_running);
    }
    clear_bit_unlock(WORK_STRUCT_PENDING_BIT, work_data_bits(work));
    return was;
}

bool lkpi_cancel_work(struct work_struct *work, bool sync) { return cancel_common(work, NULL, sync); }
bool lkpi_cancel_delayed_work(struct delayed_work *dw, bool sync) { return cancel_common(&dw->work, dw, sync); }

bool lkpi_mod_delayed_work(struct workqueue_struct *wq, struct delayed_work *dw, unsigned long delay)
{
    bool was = grab_pending(&dw->work, dw);
    /* We own the pending bit: queue it as queue_delayed_work would. */
    if (!delay) {
        queue_owned(wq, &dw->work);
    } else {
        dw->wq = wq;
        dw->timer.function = lkpi_delayed_work_timer_fn;
        mod_timer(&dw->timer, jiffies + delay);
    }
    return was;
}

/* ---- flushing ---- */

/* Is the instance of work queued (or running) at flush time, seq, done? */
static bool work_flushed(struct work_struct *work, u64 seq)
{
    unsigned long f;
    bool done = true;
    spin_lock_irqsave(&wq_lock, f);
    if (work->entry.next && !list_empty(&work->entry) && work->seq <= seq) done = false;
    struct worker *w = running_worker(work);
    if (w && w->current_seq <= seq) done = false;
    spin_unlock_irqrestore(&wq_lock, f);
    return done;
}

bool lkpi_flush_work(struct work_struct *work)
{
    unsigned long f;
    might_sleep();
    spin_lock_irqsave(&wq_lock, f);
    struct workqueue_struct *wq = work->wq;
    u64 seq = 0;
    if (work->entry.next && !list_empty(&work->entry)) seq = work->seq;
    struct worker *w = running_worker(work);
    if (w && w->current_seq > seq) seq = w->current_seq;
    spin_unlock_irqrestore(&wq_lock, f);
    if (!seq || !wq) return false;
    if (w && w->task == current) {
        WARN(1, "flush_work: a work item flushing itself would deadlock\n");
        return false;
    }
    wait_event(wq->done, work_flushed(work, seq));
    return true;
}

bool lkpi_flush_delayed_work(struct delayed_work *dw)
{
    /* Queued on a timer: queue it now (we keep the pending bit). */
    if (timer_delete_sync(&dw->timer)) queue_owned(dw->wq, &dw->work);
    return lkpi_flush_work(&dw->work);
}

/* Every item queued on wq up to seq has run? */
static bool wq_flushed(struct workqueue_struct *wq, u64 seq)
{
    unsigned long f;
    bool done = true;
    struct work_struct *w;
    spin_lock_irqsave(&wq_lock, f);
    list_for_each_entry(w, &wq->items, entry)
        if (w->seq <= seq) { done = false; break; }
    for (int i = 0; i < wq->nworkers && done; i++)
        if (wq->workers[i].current_work && wq->workers[i].current_seq <= seq) done = false;
    spin_unlock_irqrestore(&wq_lock, f);
    return done;
}

void lkpi_flush_workqueue(struct workqueue_struct *wq)
{
    unsigned long f;
    might_sleep();
    spin_lock_irqsave(&wq_lock, f);
    u64 seq = wq->next_seq;
    spin_unlock_irqrestore(&wq_lock, f);
    for (int i = 0; i < wq->nworkers; i++)
        if (wq->workers[i].task == current) {
            WARN(1, "flush_workqueue(%s) from its own worker would deadlock\n", wq->name);
            return;
        }
    wait_event(wq->done, wq_flushed(wq, seq));
}

static bool wq_idle(struct workqueue_struct *wq)
{
    unsigned long f;
    spin_lock_irqsave(&wq_lock, f);
    bool idle = list_empty(&wq->items);
    for (int i = 0; i < wq->nworkers && idle; i++)
        if (wq->workers[i].current_work) idle = false;
    spin_unlock_irqrestore(&wq_lock, f);
    return idle;
}

/* Flush until nothing is left (items may queue more items). */
void lkpi_drain_workqueue(struct workqueue_struct *wq)
{
    for (int i = 0; i < 1000 && !wq_idle(wq); i++) lkpi_flush_workqueue(wq);
    WARN(!wq_idle(wq), "drain_workqueue(%s): items keep queueing more\n", wq->name);
}

struct work_struct *lkpi_current_work(void)
{
    unsigned long f;
    struct workqueue_struct *wq;
    struct work_struct *r = NULL;
    spin_lock_irqsave(&wq_lock, f);
    list_for_each_entry(wq, &all_wqs, node)
        for (int i = 0; i < wq->nworkers; i++)
            if (wq->workers[i].task == current) r = wq->workers[i].current_work;
    spin_unlock_irqrestore(&wq_lock, f);
    return r;
}

unsigned int lkpi_work_busy(struct work_struct *work)
{
    return (work_pending(work) ? WORK_BUSY_PENDING : 0) | (running_now(work) ? WORK_BUSY_RUNNING : 0);
}

/* ---- rcu_work ---- */

static void rcu_work_cb(struct rcu_head *head)
{
    struct rcu_work *rw = container_of(head, struct rcu_work, rcu);
    queue_owned(rw->wq, &rw->work);
}

bool lkpi_queue_rcu_work(struct workqueue_struct *wq, struct rcu_work *rw)
{
    if (test_and_set_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(&rw->work))) return false;
    rw->wq = wq;
    call_rcu(&rw->rcu, rcu_work_cb);
    return true;
}
