/*
 * wait.c: wait queues, completions and mutexes.  Waiters sit in a deck:
 * wake_up_one() takes the front, so waiting is first come, first served.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/wait.h>
#include <kernel/errno.h>
#include <kernel/printk.h>

__attribute__((weak)) bool signal_pending(struct task *t) { (void)t; return false; }

void wait_queue_init(struct wait_queue *wq)
{
    wq->lock = (spinlock_t)SPINLOCK_INIT("wait queue");
    deck_init(&wq->waiters);
}

void prepare_to_wait(struct wait_queue *wq, int state)
{
    struct task *t = current;
    uint64_t f = spin_lock_irqsave(&wq->lock);
    if (!deck_node_linked(&t->wait.node))
        deck_push_back(&wq->waiters, &t->wait.node);
    t->state = state;
    spin_unlock_irqrestore(&wq->lock, f);
}

void finish_wait(struct wait_queue *wq)
{
    struct task *t = current;
    t->state = TASK_RUNNING;
    uint64_t f = spin_lock_irqsave(&wq->lock);
    if (deck_node_linked(&t->wait.node))
        deck_remove(&wq->waiters, &t->wait.node);
    spin_unlock_irqrestore(&wq->lock, f);
}

/*
 * Waiters that sleep (wait_event, mutexes, completions) leave the queue
 * when woken, and wake_up_one() wakes only the first of them.  Entries
 * with `keep` (poll and select watching several queues) are told about
 * every wake-up and stay queued until their owner removes them.
 */
static int wake(struct wait_queue *wq, int max)
{
    int n = 0;
    uint64_t f = spin_lock_irqsave(&wq->lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &wq->waiters) {
        struct wait_entry *e = deck_entry(pos, struct wait_entry, node);
        if (e->keep) {
            e->wake(e);
            continue;
        }
        if (n == max) continue;
        deck_remove(&wq->waiters, pos);
        if (e->wake) e->wake(e);
        else wake_up_task(e->task);
        n++;
    }
    spin_unlock_irqrestore(&wq->lock, f);
    return n;
}

void wait_add(struct wait_queue *wq, struct wait_entry *e)
{
    uint64_t f = spin_lock_irqsave(&wq->lock);
    deck_push_back(&wq->waiters, &e->node);
    spin_unlock_irqrestore(&wq->lock, f);
}

void wait_remove(struct wait_queue *wq, struct wait_entry *e)
{
    uint64_t f = spin_lock_irqsave(&wq->lock);
    if (deck_node_linked(&e->node)) deck_remove(&wq->waiters, &e->node);
    spin_unlock_irqrestore(&wq->lock, f);
}

int wake_up(struct wait_queue *wq) { return wake(wq, 1 << 30); }
int wake_up_one(struct wait_queue *wq) { return wake(wq, 1); }

/* ---- completions ---- */

void completion_init(struct completion *c)
{
    c->done = 0;
    wait_queue_init(&c->wq);
}

void complete(struct completion *c)
{
    __atomic_add_fetch(&c->done, 1, __ATOMIC_RELEASE);
    wake_up_one(&c->wq);
}

void complete_all(struct completion *c)
{
    __atomic_store_n(&c->done, 1 << 30, __ATOMIC_RELEASE);
    wake_up(&c->wq);
}

static bool take_completion(struct completion *c)
{
    int v = __atomic_load_n(&c->done, __ATOMIC_ACQUIRE);
    while (v > 0) {
        if (v >= (1 << 30)) return true;    /* complete_all: stays done */
        if (__atomic_compare_exchange_n(&c->done, &v, v - 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return true;
    }
    return false;
}

void wait_for_completion(struct completion *c)
{
    wait_event(&c->wq, take_completion(c));
}

/* ---- mutexes ---- */

void mutex_init(struct mutex *m)
{
    m->locked = 0;
    m->owner = NULL;
    wait_queue_init(&m->wq);
}

bool mutex_trylock(struct mutex *m)
{
    int expect = 0;
    if (__atomic_compare_exchange_n(&m->locked, &expect, 1, false,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        m->owner = current;
        return true;
    }
    return false;
}

void mutex_lock(struct mutex *m)
{
    if (m->owner == current && current)
        panic("mutex_lock: recursive lock by %s", current->name);
    wait_event(&m->wq, mutex_trylock(m));
}

int mutex_lock_interruptible(struct mutex *m)
{
    return wait_event_interruptible(&m->wq, mutex_trylock(m));
}

void mutex_unlock(struct mutex *m)
{
    m->owner = NULL;
    __atomic_store_n(&m->locked, 0, __ATOMIC_RELEASE);
    wake_up_one(&m->wq);
}
