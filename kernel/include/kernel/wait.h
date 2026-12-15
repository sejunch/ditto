/*
 * wait.h: wait queues and completions.
 *
 * A wait queue is a deck of sleeping tasks.  The pattern is:
 *
 *     wait_event(&wq, condition);              // or the _interruptible form
 *
 * and on the other side, after making the condition true:
 *
 *     wake_up(&wq);
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_WAIT_H
#define KERNEL_WAIT_H

#include <kernel/deck.h>
#include <kernel/sched.h>
#include <kernel/spinlock.h>

struct wait_queue {
    spinlock_t lock;
    struct deck waiters;
};

#define WAIT_QUEUE_INIT(wq) { SPINLOCK_INIT("wait queue"), DECK_INIT((wq).waiters) }

void wait_queue_init(struct wait_queue *wq);
void prepare_to_wait(struct wait_queue *wq, int state);
void finish_wait(struct wait_queue *wq);
/* Queue or dequeue a caller-owned entry (poll, select, epoll). */
struct wait_entry;
void wait_add(struct wait_queue *wq, struct wait_entry *e);
void wait_remove(struct wait_queue *wq, struct wait_entry *e);
/* Wake every waiter (or the first, for wake_up_one); returns how many. */
int wake_up(struct wait_queue *wq);
int wake_up_one(struct wait_queue *wq);
bool signal_pending(struct task *t);

/* Sleep until `cond` holds.  Signals do not interrupt it. */
#define wait_event(wq, cond) do {                       \
    for (;;) {                                          \
        prepare_to_wait(wq, TASK_UNINTERRUPTIBLE);      \
        if (cond) break;                                \
        schedule();                                     \
    }                                                   \
    finish_wait(wq);                                    \
} while (0)

/* Sleep until `cond` holds or a signal arrives; -ERESTARTSYS on a signal
 * (the system-call exit turns it into EINTR or a restart). */
#define wait_event_interruptible(wq, cond) ({           \
    int __r = 0;                                        \
    for (;;) {                                          \
        prepare_to_wait(wq, TASK_SLEEPING);             \
        if (cond) break;                                \
        if (signal_pending(current)) { __r = -ERESTARTSYS; break; } \
        schedule();                                     \
    }                                                   \
    finish_wait(wq);                                    \
    __r;                                                \
})

/* As above with a tick timeout: >0 ticks left, 0 timed out, -ERESTARTSYS. */
#define wait_event_timeout(wq, cond, ticks) ({          \
    int64_t __left = (int64_t)(ticks);                  \
    for (;;) {                                          \
        prepare_to_wait(wq, TASK_SLEEPING);             \
        if (cond) { if (!__left) __left = 1; break; }   \
        if (signal_pending(current)) { __left = -ERESTARTSYS; break; } \
        if (__left <= 0) { __left = 0; break; }         \
        __left = (int64_t)schedule_timeout((uint64_t)__left); \
        if (__left == 0 && (cond)) __left = 1;          \
    }                                                   \
    finish_wait(wq);                                    \
    __left;                                             \
})

struct completion {
    volatile int done;
    struct wait_queue wq;
};
void completion_init(struct completion *c);
void complete(struct completion *c);
void complete_all(struct completion *c);
void wait_for_completion(struct completion *c);

struct mutex {
    volatile int locked;
    struct task *owner;
    struct wait_queue wq;
};
#define MUTEX_INIT(m) { 0, NULL, WAIT_QUEUE_INIT((m).wq) }
void mutex_init(struct mutex *m);
void mutex_lock(struct mutex *m);
int mutex_lock_interruptible(struct mutex *m);
bool mutex_trylock(struct mutex *m);
void mutex_unlock(struct mutex *m);

#endif
