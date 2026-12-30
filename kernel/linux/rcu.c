/*
 * rcu.c: a small, correct RCU (see linux/rcupdate.h).
 *
 * Readers count into one of two phases: rcu_read_lock() on the
 * outermost level of a CPU increments readers[phase] and remembers which
 * phase it used, rcu_read_unlock() decrements that one.  A reader cannot
 * sleep or be preempted (Ditto's kernel is not preemptible), so the
 * per-CPU record is safe; an interrupt that reads nests on the same
 * record.  synchronize_rcu() flips the phase and waits for the old
 * phase's count to reach zero, twice (as SRCU does), so a reader that
 * read the phase just before a flip is waited for too.
 *
 * call_rcu() puts callbacks on a list; a work item on system_unbound_wq
 * takes the list, waits for a grace period and runs them.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/rcupdate.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/wait.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <linux/delay.h>

#define LKPI_MAX_CPUS 64

static long readers[2];
static unsigned int phase;
static struct { int nest; unsigned int idx; } percpu[LKPI_MAX_CPUS];
static DEFINE_MUTEX(gp_lock);

void lkpi_rcu_read_lock(void)
{
    unsigned long f = arch_local_irq_save();
    unsigned cpu = lkpi_os_cpu_id() % LKPI_MAX_CPUS;
    if (percpu[cpu].nest++ == 0) {
        unsigned int idx = __atomic_load_n(&phase, __ATOMIC_SEQ_CST) & 1;
        percpu[cpu].idx = idx;
        __atomic_fetch_add(&readers[idx], 1, __ATOMIC_SEQ_CST);
    }
    arch_local_irq_restore(f);
    __preempt_count_add(PREEMPT_OFFSET);    /* a reader is atomic: might_sleep() warns */
}

void lkpi_rcu_read_unlock(void)
{
    __preempt_count_sub(PREEMPT_OFFSET);
    unsigned long f = arch_local_irq_save();
    unsigned cpu = lkpi_os_cpu_id() % LKPI_MAX_CPUS;
    if (WARN_ON(percpu[cpu].nest <= 0)) {
        arch_local_irq_restore(f);
        return;
    }
    if (--percpu[cpu].nest == 0) __atomic_fetch_sub(&readers[percpu[cpu].idx], 1, __ATOMIC_SEQ_CST);
    arch_local_irq_restore(f);
}

bool lkpi_rcu_read_lock_held(void)
{
    return percpu[lkpi_os_cpu_id() % LKPI_MAX_CPUS].nest > 0;
}

static void flip_and_wait(void)
{
    unsigned int old = __atomic_fetch_add(&phase, 1, __ATOMIC_SEQ_CST) & 1;
    while (__atomic_load_n(&readers[old], __ATOMIC_SEQ_CST) != 0) {
        /* Readers are short and never sleep; let them run. */
        if (in_atomic() || irqs_disabled()) cpu_relax();
        else lkpi_os_yield();
    }
}

void lkpi_synchronize_rcu(void)
{
    if (WARN_ON(lkpi_rcu_read_lock_held())) return;     /* would wait for itself */
    might_sleep();
    mutex_lock(&gp_lock);
    flip_and_wait();
    flip_and_wait();
    mutex_unlock(&gp_lock);
}

/* ---- callbacks ---- */

static DEFINE_SPINLOCK(cb_lock);
static struct rcu_head *cb_head, **cb_tail = &cb_head;
static unsigned long cb_queued, cb_done;
static DECLARE_WAIT_QUEUE_HEAD(cb_wait);
static void cb_work_fn(struct work_struct *w);
static DECLARE_WORK(cb_work, cb_work_fn);

static void cb_work_fn(struct work_struct *w)
{
    unsigned long f;
    (void)w;
    for (;;) {
        spin_lock_irqsave(&cb_lock, f);
        struct rcu_head *list = cb_head;
        cb_head = NULL;
        cb_tail = &cb_head;
        spin_unlock_irqrestore(&cb_lock, f);
        if (!list) break;
        lkpi_synchronize_rcu();
        unsigned long n = 0;
        while (list) {
            struct rcu_head *next = list->next;
            unsigned long off = (unsigned long)list->func;
            if (off < 4096) lkpi_kvfree((char *)list - off);      /* kfree_rcu */
            else list->func(list);
            list = next;
            n++;
        }
        spin_lock_irqsave(&cb_lock, f);
        cb_done += n;
        spin_unlock_irqrestore(&cb_lock, f);
        wake_up_all(&cb_wait);
    }
}

void lkpi_call_rcu(struct rcu_head *head, rcu_callback_t func)
{
    unsigned long f;
    head->func = func;
    head->next = NULL;
    spin_lock_irqsave(&cb_lock, f);
    *cb_tail = head;
    cb_tail = &head->next;
    cb_queued++;
    spin_unlock_irqrestore(&cb_lock, f);
    queue_work(system_unbound_wq, &cb_work);
}

static bool cb_reached(unsigned long target)
{
    unsigned long f;
    spin_lock_irqsave(&cb_lock, f);
    bool r = (long)(cb_done - target) >= 0;
    spin_unlock_irqrestore(&cb_lock, f);
    return r;
}

/* Wait until every callback queued before the call has run. */
void lkpi_rcu_barrier(void)
{
    unsigned long f;
    might_sleep();
    spin_lock_irqsave(&cb_lock, f);
    unsigned long target = cb_queued;
    spin_unlock_irqrestore(&cb_lock, f);
    if (cb_reached(target)) return;
    wait_event(cb_wait, cb_reached(target));
}

/* kfree_rcu(ptr) without an rcu_head: wait here, then free. */
void lkpi_kvfree_rcu_wait(void *ptr)
{
    if (!ptr) return;
    lkpi_synchronize_rcu();
    lkpi_kvfree(ptr);
}
