/*
 * linux/wait.h: wait queues and wait_event.
 *
 * A wait queue head is a spinlock and a list of entries, each a task and
 * a wake function, as in Linux.  Exclusive entries (prepare_to_wait_
 * exclusive) sit at the tail, and wake_up() wakes every non-exclusive
 * one and the first nr_exclusive exclusive ones.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_WAIT_H
#define _LKPI_LINUX_WAIT_H
#include <linux/types.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/sched.h>

struct wait_queue_entry;
typedef int (*wait_queue_func_t)(struct wait_queue_entry *wq_entry, unsigned mode, int flags, void *key);

#define WQ_FLAG_EXCLUSIVE 0x01
#define WQ_FLAG_WOKEN     0x02

struct wait_queue_entry {
    unsigned int flags;
    void *private;              /* the task */
    wait_queue_func_t func;
    struct list_head entry;
};
typedef struct wait_queue_entry wait_queue_entry_t;

struct wait_queue_head {
    spinlock_t lock;
    struct list_head head;
};
typedef struct wait_queue_head wait_queue_head_t;

int lkpi_default_wake_function(struct wait_queue_entry *e, unsigned mode, int flags, void *key);
int lkpi_autoremove_wake_function(struct wait_queue_entry *e, unsigned mode, int flags, void *key);
int lkpi_woken_wake_function(struct wait_queue_entry *e, unsigned mode, int flags, void *key);
#define default_wake_function lkpi_default_wake_function
#define autoremove_wake_function lkpi_autoremove_wake_function
#define woken_wake_function lkpi_woken_wake_function

#define __WAITQUEUE_INITIALIZER(name, tsk) { .private = (tsk), .func = default_wake_function, .entry = { NULL, NULL } }
#define DECLARE_WAITQUEUE(name, tsk) struct wait_queue_entry name = __WAITQUEUE_INITIALIZER(name, tsk)
#define __WAIT_QUEUE_HEAD_INITIALIZER(name) { .lock = __SPIN_LOCK_UNLOCKED(name.lock), .head = LIST_HEAD_INIT(name.head) }
#define DECLARE_WAIT_QUEUE_HEAD(name) struct wait_queue_head name = __WAIT_QUEUE_HEAD_INITIALIZER(name)
#define DECLARE_WAIT_QUEUE_HEAD_ONSTACK(name) DECLARE_WAIT_QUEUE_HEAD(name)

static inline void __init_waitqueue_head(struct wait_queue_head *wq)
{
    spin_lock_init(&wq->lock);
    INIT_LIST_HEAD(&wq->head);
}
#define init_waitqueue_head(wq) __init_waitqueue_head(wq)
static inline void init_waitqueue_entry(struct wait_queue_entry *e, struct task_struct *p)
{
    e->flags = 0;
    e->private = p;
    e->func = default_wake_function;
}
static inline void init_waitqueue_func_entry(struct wait_queue_entry *e, wait_queue_func_t func)
{
    e->flags = 0;
    e->private = NULL;
    e->func = func;
}
static inline void init_wait_entry(struct wait_queue_entry *e, int flags)
{
    e->flags = (unsigned)flags;
    e->private = current;
    e->func = autoremove_wake_function;
    INIT_LIST_HEAD(&e->entry);
}
#define DEFINE_WAIT_FUNC(name, function) struct wait_queue_entry name = { \
        .private = current, .func = function, .entry = LIST_HEAD_INIT((name).entry) }
#define DEFINE_WAIT(name) DEFINE_WAIT_FUNC(name, autoremove_wake_function)
#define init_wait(wait) init_wait_entry(wait, 0)

static inline int waitqueue_active(struct wait_queue_head *wq) { return !list_empty(&wq->head); }
static inline bool wq_has_single_sleeper(struct wait_queue_head *wq) { return list_is_singular(&wq->head); }
static inline bool wq_has_sleeper(struct wait_queue_head *wq) { smp_mb(); return waitqueue_active(wq); }

void lkpi_add_wait_queue(struct wait_queue_head *wq, struct wait_queue_entry *e);
void lkpi_add_wait_queue_exclusive(struct wait_queue_head *wq, struct wait_queue_entry *e);
void lkpi_remove_wait_queue(struct wait_queue_head *wq, struct wait_queue_entry *e);
void lkpi_prepare_to_wait(struct wait_queue_head *wq, struct wait_queue_entry *e, int state);
bool lkpi_prepare_to_wait_exclusive(struct wait_queue_head *wq, struct wait_queue_entry *e, int state);
long lkpi_prepare_to_wait_event(struct wait_queue_head *wq, struct wait_queue_entry *e, int state);
void lkpi_finish_wait(struct wait_queue_head *wq, struct wait_queue_entry *e);
int lkpi_wake_up(struct wait_queue_head *wq, unsigned int mode, int nr_exclusive, void *key);
int lkpi_wake_up_locked(struct wait_queue_head *wq, unsigned int mode, int nr_exclusive, void *key);
long lkpi_wait_woken(struct wait_queue_entry *e, unsigned mode, long timeout);

#define add_wait_queue(wq, e) lkpi_add_wait_queue(wq, e)
#define add_wait_queue_exclusive(wq, e) lkpi_add_wait_queue_exclusive(wq, e)
#define remove_wait_queue(wq, e) lkpi_remove_wait_queue(wq, e)
#define prepare_to_wait(wq, e, state) lkpi_prepare_to_wait(wq, e, state)
#define prepare_to_wait_exclusive(wq, e, state) lkpi_prepare_to_wait_exclusive(wq, e, state)
#define prepare_to_wait_event(wq, e, state) lkpi_prepare_to_wait_event(wq, e, state)
#define finish_wait(wq, e) lkpi_finish_wait(wq, e)
#define wait_woken(e, mode, timeout) lkpi_wait_woken(e, mode, timeout)
static inline void __add_wait_queue(struct wait_queue_head *wq, struct wait_queue_entry *e) { list_add(&e->entry, &wq->head); }
static inline void __add_wait_queue_entry_tail(struct wait_queue_head *wq, struct wait_queue_entry *e) { list_add_tail(&e->entry, &wq->head); }
static inline void __remove_wait_queue(struct wait_queue_head *wq, struct wait_queue_entry *e) { (void)wq; list_del(&e->entry); }

#define wake_up(x)                      lkpi_wake_up(x, TASK_NORMAL, 1, NULL)
#define wake_up_nr(x, nr)               lkpi_wake_up(x, TASK_NORMAL, nr, NULL)
#define wake_up_all(x)                  lkpi_wake_up(x, TASK_NORMAL, 0, NULL)
#define wake_up_locked(x)               lkpi_wake_up_locked(x, TASK_NORMAL, 1, NULL)
#define wake_up_all_locked(x)           lkpi_wake_up_locked(x, TASK_NORMAL, 0, NULL)
#define wake_up_interruptible(x)        lkpi_wake_up(x, TASK_INTERRUPTIBLE, 1, NULL)
#define wake_up_interruptible_nr(x, nr) lkpi_wake_up(x, TASK_INTERRUPTIBLE, nr, NULL)
#define wake_up_interruptible_all(x)    lkpi_wake_up(x, TASK_INTERRUPTIBLE, 0, NULL)
#define wake_up_interruptible_sync(x)   lkpi_wake_up(x, TASK_INTERRUPTIBLE, 1, NULL)
#define wake_up_poll(x, m)              lkpi_wake_up(x, TASK_NORMAL, 1, (void *)(uintptr_t)(m))
#define wake_up_interruptible_poll(x, m) lkpi_wake_up(x, TASK_INTERRUPTIBLE, 1, (void *)(uintptr_t)(m))

/*
 * ___wait_event: the loop every wait_event form is built of.  `cmd` is
 * the sleep (schedule() or a timeout); for interruptible and killable
 * states a pending signal ends the wait with -ERESTARTSYS.
 */
#define ___wait_is_interruptible(state) \
        (__builtin_constant_p(state) ? ((state) == TASK_INTERRUPTIBLE || (state) == TASK_KILLABLE) : \
         ((state) & (TASK_INTERRUPTIBLE | TASK_WAKEKILL)) != 0)
#define ___wait_event(wq_head, condition, state, exclusive, ret, cmd) ({         \
        __label__ __out;                                                        \
        struct wait_queue_entry __wq_entry;                                     \
        long __ret = ret;                                                       \
        init_wait_entry(&__wq_entry, exclusive ? WQ_FLAG_EXCLUSIVE : 0);        \
        for (;;) {                                                              \
            long __int = prepare_to_wait_event(&(wq_head), &__wq_entry, state); \
            if (condition) break;                                               \
            if (___wait_is_interruptible(state) && __int) { __ret = __int; goto __out; } \
            cmd;                                                                \
        }                                                                       \
        finish_wait(&(wq_head), &__wq_entry);                                   \
    __out: __ret;                                                               \
})

#define __wait_event(wq_head, condition) \
        (void)___wait_event(wq_head, condition, TASK_UNINTERRUPTIBLE, 0, 0, schedule())
#define wait_event(wq_head, condition) do { \
        might_sleep(); if (condition) break; __wait_event(wq_head, condition); } while (0)
#define __wait_event_idle(wq_head, condition) \
        (void)___wait_event(wq_head, condition, TASK_IDLE, 0, 0, schedule())
#define wait_event_idle(wq_head, condition) do { \
        might_sleep(); if (!(condition)) __wait_event_idle(wq_head, condition); } while (0)
#define wait_event_idle_exclusive(wq_head, condition) do { might_sleep(); if (!(condition)) \
        (void)___wait_event(wq_head, condition, TASK_IDLE, 1, 0, schedule()); } while (0)

#define ___wait_cond_timeout(condition) ({ bool __cond = (condition); \
        if (__cond && !__ret) __ret = 1; __cond || !__ret; })
#define __wait_event_timeout(wq_head, condition, timeout) \
        ___wait_event(wq_head, ___wait_cond_timeout(condition), TASK_UNINTERRUPTIBLE, 0, timeout, \
                      __ret = schedule_timeout(__ret))
/* Ticks left (at least 1) once condition holds, or 0 on timeout. */
#define wait_event_timeout(wq_head, condition, timeout) ({ long __ret = timeout; might_sleep(); \
        if (!___wait_cond_timeout(condition)) __ret = __wait_event_timeout(wq_head, condition, timeout); __ret; })
#define wait_event_idle_timeout(wq_head, condition, timeout) ({ long __ret = timeout; might_sleep(); \
        if (!___wait_cond_timeout(condition)) __ret = ___wait_event(wq_head, ___wait_cond_timeout(condition), \
            TASK_IDLE, 0, timeout, __ret = schedule_timeout(__ret)); __ret; })

#define __wait_event_interruptible(wq_head, condition) \
        ___wait_event(wq_head, condition, TASK_INTERRUPTIBLE, 0, 0, schedule())
/* 0 once condition holds, -ERESTARTSYS on a signal. */
#define wait_event_interruptible(wq_head, condition) ({ int __ret = 0; might_sleep(); \
        if (!(condition)) __ret = (int)__wait_event_interruptible(wq_head, condition); __ret; })
#define wait_event_interruptible_exclusive(wq_head, condition) ({ int __ret = 0; might_sleep(); \
        if (!(condition)) __ret = (int)___wait_event(wq_head, condition, TASK_INTERRUPTIBLE, 1, 0, schedule()); __ret; })
#define wait_event_killable(wq_head, condition) ({ int __ret = 0; might_sleep(); \
        if (!(condition)) __ret = (int)___wait_event(wq_head, condition, TASK_KILLABLE, 0, 0, schedule()); __ret; })
#define wait_event_killable_exclusive(wq_head, condition) ({ int __ret = 0; might_sleep(); \
        if (!(condition)) __ret = (int)___wait_event(wq_head, condition, TASK_KILLABLE, 1, 0, schedule()); __ret; })
#define __wait_event_interruptible_timeout(wq_head, condition, timeout) \
        ___wait_event(wq_head, ___wait_cond_timeout(condition), TASK_INTERRUPTIBLE, 0, timeout, \
                      __ret = schedule_timeout(__ret))
/* Ticks left (at least 1), 0 on timeout, -ERESTARTSYS on a signal. */
#define wait_event_interruptible_timeout(wq_head, condition, timeout) ({ long __ret = timeout; might_sleep(); \
        if (!___wait_cond_timeout(condition)) __ret = __wait_event_interruptible_timeout(wq_head, condition, timeout); __ret; })
#define wait_event_killable_timeout(wq_head, condition, timeout) ({ long __ret = timeout; might_sleep(); \
        if (!___wait_cond_timeout(condition)) __ret = ___wait_event(wq_head, ___wait_cond_timeout(condition), \
            TASK_KILLABLE, 0, timeout, __ret = schedule_timeout(__ret)); __ret; })

/* Variants that drop a spinlock (held on entry and on return) around the sleep. */
#define __wait_event_lock_irq(wq_head, condition, lock, cmd) \
        (void)___wait_event(wq_head, condition, TASK_UNINTERRUPTIBLE, 0, 0, \
                            spin_unlock_irq(&lock); cmd; schedule(); spin_lock_irq(&lock))
#define wait_event_lock_irq(wq_head, condition, lock) do { \
        if (!(condition)) __wait_event_lock_irq(wq_head, condition, lock, ); } while (0)
#define wait_event_lock_irq_cmd(wq_head, condition, lock, cmd) do { \
        if (!(condition)) __wait_event_lock_irq(wq_head, condition, lock, cmd); } while (0)
#define wait_event_interruptible_lock_irq(wq_head, condition, lock) ({ int __ret = 0; if (!(condition)) \
        __ret = (int)___wait_event(wq_head, condition, TASK_INTERRUPTIBLE, 0, 0, \
                   spin_unlock_irq(&lock); schedule(); spin_lock_irq(&lock)); __ret; })

#endif
