/*
 * sync.c: the linuxkpi's sleeping and locking: wait queues, completions,
 * mutexes, reader-writer semaphores, counting semaphores, the per-CPU
 * context counts and the sleep calls.
 *
 * Every sleeping lock is a state word guarded by its wait queue's
 * spinlock, and a wait for "the state lets me in"; taking the lock and
 * the check are one step under the spinlock, so no wake-up is lost.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/sched.h>
#include <linux/wait.h>
#include <linux/completion.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/semaphore.h>
#include <linux/delay.h>
#include <linux/ktime.h>

/* ---- per-CPU context ---- */

#define LKPI_MAX_CPUS 64
static int preempt_counts[LKPI_MAX_CPUS];
static int bh_depth[LKPI_MAX_CPUS];
static unsigned long bh_flags[LKPI_MAX_CPUS];

int *lkpi_preempt_count_ptr(void) { return &preempt_counts[lkpi_os_cpu_id() % LKPI_MAX_CPUS]; }

void lkpi_local_bh_disable(void)
{
    unsigned long f = arch_local_irq_save();
    unsigned cpu = lkpi_os_cpu_id() % LKPI_MAX_CPUS;
    if (bh_depth[cpu]++ == 0) bh_flags[cpu] = f;
    __preempt_count_add(SOFTIRQ_OFFSET);
}

void lkpi_local_bh_enable(void)
{
    unsigned cpu = lkpi_os_cpu_id() % LKPI_MAX_CPUS;
    __preempt_count_sub(SOFTIRQ_OFFSET);
    if (WARN_ON(bh_depth[cpu] <= 0)) return;
    if (--bh_depth[cpu] == 0) arch_local_irq_restore(bh_flags[cpu]);
}

void lkpi_might_sleep(const char *file, int line)
{
    static bool warned;
    if ((in_atomic() || irqs_disabled()) && !warned) {
        warned = true;
        printk(KERN_ERR "BUG: sleeping function called from invalid context at %s:%d "
               "(in_atomic %d, irqs_disabled %d)\n", file, line, preempt_count(), irqs_disabled());
        lkpi_dump_stack();
    }
}

int lkpi_cond_resched(void)
{
    if (in_atomic() || irqs_disabled()) return 0;
    lkpi_os_cond_resched();
    return 0;
}

/* ---- sleeping ---- */

long lkpi_schedule_timeout(long timeout)
{
    if (timeout == MAX_SCHEDULE_TIMEOUT) {
        lkpi_os_schedule();
        return MAX_SCHEDULE_TIMEOUT;
    }
    if (timeout < 0) {
        printk(KERN_ERR "schedule_timeout: wrong timeout value %lx\n", (unsigned long)timeout);
        lkpi_dump_stack();
        __set_current_state(TASK_RUNNING);
        return 0;
    }
    return lkpi_os_schedule_timeout(timeout);
}

int lkpi_wake_up_state(struct task_struct *t, unsigned int state)
{
    return lkpi_os_wake(t, (state & TASK_UNINTERRUPTIBLE) != 0);
}

void lkpi_msleep(unsigned int ms)
{
    lkpi_os_msleep(ms);
}

unsigned long lkpi_msleep_interruptible(unsigned int ms)
{
    unsigned long left = msecs_to_jiffies(ms) + 1;
    while (left && !signal_pending(current)) {
        __set_current_state(TASK_INTERRUPTIBLE);
        left = (unsigned long)schedule_timeout((long)left);
    }
    return jiffies_to_msecs(left);
}

void lkpi_usleep_range_state(unsigned long min, unsigned long max, unsigned int state)
{
    (void)max;
    u64 deadline = ktime_get_ns() + (u64)min * NSEC_PER_USEC;
    for (;;) {
        __set_current_state(state);
        if (lkpi_os_schedule_until_ns(deadline)) break;
        if ((state & TASK_INTERRUPTIBLE) && signal_pending(current)) break;
    }
    __set_current_state(TASK_RUNNING);
}

/* ---- wait queues ---- */

int lkpi_default_wake_function(struct wait_queue_entry *e, unsigned mode, int flags, void *key)
{
    (void)flags; (void)key;
    return lkpi_wake_up_state(e->private, mode);
}

int lkpi_autoremove_wake_function(struct wait_queue_entry *e, unsigned mode, int flags, void *key)
{
    int r = lkpi_default_wake_function(e, mode, flags, key);
    if (r) list_del_init(&e->entry);
    return r;
}

int lkpi_woken_wake_function(struct wait_queue_entry *e, unsigned mode, int flags, void *key)
{
    smp_mb();
    e->flags |= WQ_FLAG_WOKEN;
    return lkpi_default_wake_function(e, mode, flags, key);
}

void lkpi_add_wait_queue(struct wait_queue_head *wq, struct wait_queue_entry *e)
{
    unsigned long f;
    e->flags &= ~WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&wq->lock, f);
    list_add(&e->entry, &wq->head);
    spin_unlock_irqrestore(&wq->lock, f);
}

void lkpi_add_wait_queue_exclusive(struct wait_queue_head *wq, struct wait_queue_entry *e)
{
    unsigned long f;
    e->flags |= WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&wq->lock, f);
    list_add_tail(&e->entry, &wq->head);
    spin_unlock_irqrestore(&wq->lock, f);
}

void lkpi_remove_wait_queue(struct wait_queue_head *wq, struct wait_queue_entry *e)
{
    unsigned long f;
    spin_lock_irqsave(&wq->lock, f);
    list_del_init(&e->entry);
    spin_unlock_irqrestore(&wq->lock, f);
}

void lkpi_prepare_to_wait(struct wait_queue_head *wq, struct wait_queue_entry *e, int state)
{
    unsigned long f;
    e->flags &= ~WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&wq->lock, f);
    if (list_empty(&e->entry)) list_add(&e->entry, &wq->head);
    set_current_state(state);
    spin_unlock_irqrestore(&wq->lock, f);
}

bool lkpi_prepare_to_wait_exclusive(struct wait_queue_head *wq, struct wait_queue_entry *e, int state)
{
    unsigned long f;
    bool first = false;
    e->flags |= WQ_FLAG_EXCLUSIVE;
    spin_lock_irqsave(&wq->lock, f);
    if (list_empty(&e->entry)) {
        first = list_empty(&wq->head);
        list_add_tail(&e->entry, &wq->head);
    }
    set_current_state(state);
    spin_unlock_irqrestore(&wq->lock, f);
    return first;
}

/* Queue e (once) and set the state; a pending signal for an
 * interruptible state takes it off again and returns -ERESTARTSYS. */
long lkpi_prepare_to_wait_event(struct wait_queue_head *wq, struct wait_queue_entry *e, int state)
{
    unsigned long f;
    long ret = 0;
    spin_lock_irqsave(&wq->lock, f);
    if (signal_pending_state((unsigned)state, current)) {
        list_del_init(&e->entry);
        ret = -ERESTARTSYS;
    } else {
        if (list_empty(&e->entry)) {
            if (e->flags & WQ_FLAG_EXCLUSIVE) list_add_tail(&e->entry, &wq->head);
            else list_add(&e->entry, &wq->head);
        }
        set_current_state(state);
    }
    spin_unlock_irqrestore(&wq->lock, f);
    return ret;
}

void lkpi_finish_wait(struct wait_queue_head *wq, struct wait_queue_entry *e)
{
    unsigned long f;
    __set_current_state(TASK_RUNNING);
    /* Always under the lock: a waker may still be using e (and, for an
     * on-stack completion, the queue) until it lets the lock go. */
    spin_lock_irqsave(&wq->lock, f);
    if (!list_empty(&e->entry)) list_del_init(&e->entry);
    spin_unlock_irqrestore(&wq->lock, f);
}

int lkpi_wake_up_locked(struct wait_queue_head *wq, unsigned int mode, int nr_exclusive, void *key)
{
    struct wait_queue_entry *e, *next;
    int woken = 0;
    list_for_each_entry_safe(e, next, &wq->head, entry) {
        unsigned flags = e->flags;
        int r = e->func(e, mode, 0, key);
        if (r < 0) break;
        if (r) woken++;
        if (r && (flags & WQ_FLAG_EXCLUSIVE) && !--nr_exclusive) break;
    }
    return woken;
}

int lkpi_wake_up(struct wait_queue_head *wq, unsigned int mode, int nr_exclusive, void *key)
{
    unsigned long f;
    spin_lock_irqsave(&wq->lock, f);
    int n = lkpi_wake_up_locked(wq, mode, nr_exclusive, key);
    spin_unlock_irqrestore(&wq->lock, f);
    return n;
}

long lkpi_wait_woken(struct wait_queue_entry *e, unsigned mode, long timeout)
{
    set_current_state(mode);
    if (!(e->flags & WQ_FLAG_WOKEN) && !signal_pending_state(mode, current))
        timeout = schedule_timeout(timeout);
    __set_current_state(TASK_RUNNING);
    __atomic_and_fetch(&e->flags, ~WQ_FLAG_WOKEN, __ATOMIC_SEQ_CST);
    return timeout;
}

/*
 * Wait on wq until take(obj) succeeds (called with wq->lock held).
 * Returns 0, -ERESTARTSYS for a signal (interruptible states) or
 * -ETIME when timeout jiffies passed.  An exclusive waiter that gives
 * up passes its wake-up on, so no other waiter misses a free lock.
 */
static long wait_take(struct wait_queue_head *wq, bool (*take)(void *), void *obj,
                      int state, long timeout, long *left)
{
    struct wait_queue_entry e;
    unsigned long f;
    long ret = 0;
    init_wait_entry(&e, WQ_FLAG_EXCLUSIVE);
    spin_lock_irqsave(&wq->lock, f);
    for (;;) {
        if (take(obj)) break;
        if (signal_pending_state((unsigned)state, current)) { ret = -ERESTARTSYS; break; }
        if (timeout <= 0) { ret = -ETIME; break; }
        if (list_empty(&e.entry)) list_add_tail(&e.entry, &wq->head);
        set_current_state(state);
        spin_unlock_irqrestore(&wq->lock, f);
        timeout = schedule_timeout(timeout);
        spin_lock_irqsave(&wq->lock, f);
    }
    if (!list_empty(&e.entry)) list_del_init(&e.entry);
    __set_current_state(TASK_RUNNING);
    if (ret) lkpi_wake_up_locked(wq, TASK_NORMAL, 1, NULL);
    spin_unlock_irqrestore(&wq->lock, f);
    if (left) *left = timeout;
    return ret;
}

/* ---- completions ---- */

void lkpi_complete(struct completion *x)
{
    unsigned long f;
    spin_lock_irqsave(&x->wait.lock, f);
    if (x->done != UINT_MAX) x->done++;
    lkpi_wake_up_locked(&x->wait, TASK_NORMAL, 1, NULL);
    spin_unlock_irqrestore(&x->wait.lock, f);
}

void lkpi_complete_all(struct completion *x)
{
    unsigned long f;
    spin_lock_irqsave(&x->wait.lock, f);
    x->done = UINT_MAX;
    lkpi_wake_up_locked(&x->wait, TASK_NORMAL, 0, NULL);
    spin_unlock_irqrestore(&x->wait.lock, f);
}

static bool take_completion(void *p)
{
    struct completion *x = p;
    if (!x->done) return false;
    if (x->done != UINT_MAX) x->done--;
    return true;
}

long lkpi_wait_for_completion_common(struct completion *x, long timeout, int state)
{
    long left = timeout;
    might_sleep();
    long r = wait_take(&x->wait, take_completion, x, state, timeout, &left);
    if (r == -ETIME) return 0;
    if (r) return r;
    return timeout == MAX_SCHEDULE_TIMEOUT ? timeout : (left > 0 ? left : 1);
}

bool lkpi_try_wait_for_completion(struct completion *x)
{
    unsigned long f;
    if (!READ_ONCE(x->done)) return false;
    spin_lock_irqsave(&x->wait.lock, f);
    bool r = take_completion(x);
    spin_unlock_irqrestore(&x->wait.lock, f);
    return r;
}

bool lkpi_completion_done(struct completion *x)
{
    unsigned long f;
    if (!READ_ONCE(x->done)) return false;
    /* Let a complete() still waking waiters finish with x. */
    spin_lock_irqsave(&x->wait.lock, f);
    spin_unlock_irqrestore(&x->wait.lock, f);
    return true;
}

/* ---- mutexes ---- */

static bool take_mutex(void *p)
{
    struct mutex *m = p;
    if (m->locked) return false;
    m->locked = 1;
    m->owner = current;
    return true;
}

static void mutex_check_recursion(struct mutex *m)
{
    if (READ_ONCE(m->owner) == current)
        WARN(1, "mutex %p: recursive lock (deadlock)\n", (void *)m);
}

void lkpi_mutex_lock(struct mutex *m)
{
    might_sleep();
    mutex_check_recursion(m);
    wait_take(&m->wait, take_mutex, m, TASK_UNINTERRUPTIBLE, MAX_SCHEDULE_TIMEOUT, NULL);
}

/* 0, or -EINTR on a signal (mutex_lock_interruptible's answer). */
int lkpi_mutex_lock_state(struct mutex *m, int state)
{
    might_sleep();
    mutex_check_recursion(m);
    return wait_take(&m->wait, take_mutex, m, state, MAX_SCHEDULE_TIMEOUT, NULL) ? -EINTR : 0;
}

int lkpi_mutex_trylock(struct mutex *m)
{
    unsigned long f;
    spin_lock_irqsave(&m->wait.lock, f);
    bool r = take_mutex(m);
    spin_unlock_irqrestore(&m->wait.lock, f);
    return r;
}

void lkpi_mutex_unlock(struct mutex *m)
{
    unsigned long f;
    spin_lock_irqsave(&m->wait.lock, f);
    if (WARN_ON(!m->locked)) {
        spin_unlock_irqrestore(&m->wait.lock, f);
        return;
    }
    if (m->owner != current) WARN(1, "mutex %p unlocked by a task that does not own it\n", (void *)m);
    m->locked = 0;
    m->owner = NULL;
    lkpi_wake_up_locked(&m->wait, TASK_NORMAL, 1, NULL);
    spin_unlock_irqrestore(&m->wait.lock, f);
}

/* ---- reader-writer semaphores ---- */

static bool take_read(void *p)
{
    struct rw_semaphore *s = p;
    if (s->count < 0 || s->writers_waiting) return false;
    s->count++;
    return true;
}

static bool take_write(void *p)
{
    struct rw_semaphore *s = p;
    if (s->count != 0) return false;
    s->count = -1;
    s->owner = current;
    return true;
}

/* Waking: readers and writers share the queue, and either kind may be
 * the one that can go now, so a release wakes every waiter. */
int lkpi_down_read_state(struct rw_semaphore *s, int state)
{
    might_sleep();
    return wait_take(&s->wait, take_read, s, state, MAX_SCHEDULE_TIMEOUT, NULL) ? -EINTR : 0;
}

int lkpi_down_read_trylock(struct rw_semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    bool r = take_read(s);
    spin_unlock_irqrestore(&s->wait.lock, f);
    return r;
}

void lkpi_up_read(struct rw_semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    if (!WARN_ON(s->count <= 0) && --s->count == 0)
        lkpi_wake_up_locked(&s->wait, TASK_NORMAL, 0, NULL);
    spin_unlock_irqrestore(&s->wait.lock, f);
}

int lkpi_down_write_state(struct rw_semaphore *s, int state)
{
    unsigned long f;
    might_sleep();
    spin_lock_irqsave(&s->wait.lock, f);
    s->writers_waiting++;
    spin_unlock_irqrestore(&s->wait.lock, f);
    int r = wait_take(&s->wait, take_write, s, state, MAX_SCHEDULE_TIMEOUT, NULL) ? -EINTR : 0;
    spin_lock_irqsave(&s->wait.lock, f);
    /* With no writer left waiting, readers held back for us may go. */
    if (--s->writers_waiting == 0 && s->count >= 0) lkpi_wake_up_locked(&s->wait, TASK_NORMAL, 0, NULL);
    spin_unlock_irqrestore(&s->wait.lock, f);
    return r;
}

int lkpi_down_write_trylock(struct rw_semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    bool r = take_write(s);
    spin_unlock_irqrestore(&s->wait.lock, f);
    return r;
}

void lkpi_up_write(struct rw_semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    if (!WARN_ON(s->count != -1)) {
        s->count = 0;
        s->owner = NULL;
        lkpi_wake_up_locked(&s->wait, TASK_NORMAL, 0, NULL);
    }
    spin_unlock_irqrestore(&s->wait.lock, f);
}

void lkpi_downgrade_write(struct rw_semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    if (!WARN_ON(s->count != -1)) {
        s->count = 1;
        s->owner = NULL;
        lkpi_wake_up_locked(&s->wait, TASK_NORMAL, 0, NULL);
    }
    spin_unlock_irqrestore(&s->wait.lock, f);
}

/* ---- counting semaphores ---- */

static bool take_sem(void *p)
{
    struct semaphore *s = p;
    if (!s->count) return false;
    s->count--;
    return true;
}

/* 0; -EINTR for a signal; -ETIME when the timeout ran out. */
int lkpi_down_common(struct semaphore *s, int state, long timeout)
{
    might_sleep();
    long r = wait_take(&s->wait, take_sem, s, state, timeout, NULL);
    if (r == -ERESTARTSYS) return -EINTR;
    return (int)r;
}

int lkpi_down_trylock(struct semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    bool r = take_sem(s);
    spin_unlock_irqrestore(&s->wait.lock, f);
    return !r;
}

void lkpi_up(struct semaphore *s)
{
    unsigned long f;
    spin_lock_irqsave(&s->wait.lock, f);
    s->count++;
    lkpi_wake_up_locked(&s->wait, TASK_NORMAL, 1, NULL);
    spin_unlock_irqrestore(&s->wait.lock, f);
}
