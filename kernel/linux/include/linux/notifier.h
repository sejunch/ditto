/*
 * linux/notifier.h: notifier chains, Linux's: blocking (an rwsem, the
 * callbacks may sleep), atomic (a spinlock, callbacks under RCU-like
 * rules: here, under the lock) and raw (the caller locks).  A chain is
 * kept by priority, highest first; NOTIFY_STOP_MASK stops a call.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_NOTIFIER_H
#define _LKPI_LINUX_NOTIFIER_H
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/rwsem.h>
#include <linux/spinlock.h>

struct notifier_block;
typedef int (*notifier_fn_t)(struct notifier_block *nb, unsigned long action, void *data);
struct notifier_block {
    notifier_fn_t notifier_call;
    struct notifier_block *next;
    int priority;
};

struct raw_notifier_head { struct notifier_block *head; };
struct atomic_notifier_head { spinlock_t lock; struct notifier_block *head; };
struct blocking_notifier_head { struct rw_semaphore rwsem; struct notifier_block *head; };

#define RAW_NOTIFIER_INIT(name) { .head = NULL }
#define ATOMIC_NOTIFIER_INIT(name) { .lock = __SPIN_LOCK_UNLOCKED(name.lock), .head = NULL }
#define BLOCKING_NOTIFIER_INIT(name) { .rwsem = __RWSEM_INITIALIZER((name).rwsem), .head = NULL }
#define RAW_NOTIFIER_HEAD(name) struct raw_notifier_head name = RAW_NOTIFIER_INIT(name)
#define ATOMIC_NOTIFIER_HEAD(name) struct atomic_notifier_head name = ATOMIC_NOTIFIER_INIT(name)
#define BLOCKING_NOTIFIER_HEAD(name) struct blocking_notifier_head name = BLOCKING_NOTIFIER_INIT(name)
#define RAW_INIT_NOTIFIER_HEAD(name) do { (name)->head = NULL; } while (0)
#define ATOMIC_INIT_NOTIFIER_HEAD(name) do { spin_lock_init(&(name)->lock); (name)->head = NULL; } while (0)
#define BLOCKING_INIT_NOTIFIER_HEAD(name) do { init_rwsem(&(name)->rwsem); (name)->head = NULL; } while (0)

#define NOTIFY_DONE      0x0000
#define NOTIFY_OK        0x0001
#define NOTIFY_STOP_MASK 0x8000
#define NOTIFY_BAD       (NOTIFY_STOP_MASK | 0x0002)
#define NOTIFY_STOP      (NOTIFY_OK | NOTIFY_STOP_MASK)
static inline int notifier_from_errno(int err) { return err ? NOTIFY_STOP_MASK | (NOTIFY_OK - err) : NOTIFY_OK; }
static inline int notifier_to_errno(int ret) { ret &= ~NOTIFY_STOP_MASK; return ret > NOTIFY_OK ? NOTIFY_OK - ret : 0; }

/* The chain operations without locking (lib.c); the heads add theirs. */
int lkpi_notifier_register(struct notifier_block **head, struct notifier_block *n, bool unique);
int lkpi_notifier_unregister(struct notifier_block **head, struct notifier_block *n);
int lkpi_notifier_call(struct notifier_block **head, unsigned long val, void *v, int nr_to_call, int *nr_calls);

static inline int raw_notifier_chain_register(struct raw_notifier_head *nh, struct notifier_block *n)
{ return lkpi_notifier_register(&nh->head, n, false); }
static inline int raw_notifier_chain_unregister(struct raw_notifier_head *nh, struct notifier_block *n)
{ return lkpi_notifier_unregister(&nh->head, n); }
static inline int raw_notifier_call_chain(struct raw_notifier_head *nh, unsigned long val, void *v)
{ return lkpi_notifier_call(&nh->head, val, v, -1, NULL); }

static inline int atomic_notifier_chain_register(struct atomic_notifier_head *nh, struct notifier_block *n)
{
    unsigned long f;
    spin_lock_irqsave(&nh->lock, f);
    int r = lkpi_notifier_register(&nh->head, n, false);
    spin_unlock_irqrestore(&nh->lock, f);
    return r;
}
static inline int atomic_notifier_chain_unregister(struct atomic_notifier_head *nh, struct notifier_block *n)
{
    unsigned long f;
    spin_lock_irqsave(&nh->lock, f);
    int r = lkpi_notifier_unregister(&nh->head, n);
    spin_unlock_irqrestore(&nh->lock, f);
    return r;
}
static inline int atomic_notifier_call_chain(struct atomic_notifier_head *nh, unsigned long val, void *v)
{
    unsigned long f;
    spin_lock_irqsave(&nh->lock, f);
    int r = lkpi_notifier_call(&nh->head, val, v, -1, NULL);
    spin_unlock_irqrestore(&nh->lock, f);
    return r;
}

static inline int blocking_notifier_chain_register(struct blocking_notifier_head *nh, struct notifier_block *n)
{
    down_write(&nh->rwsem);
    int r = lkpi_notifier_register(&nh->head, n, false);
    up_write(&nh->rwsem);
    return r;
}
static inline int blocking_notifier_chain_register_unique_prio(struct blocking_notifier_head *nh, struct notifier_block *n)
{
    down_write(&nh->rwsem);
    int r = lkpi_notifier_register(&nh->head, n, true);
    up_write(&nh->rwsem);
    return r;
}
static inline int blocking_notifier_chain_unregister(struct blocking_notifier_head *nh, struct notifier_block *n)
{
    down_write(&nh->rwsem);
    int r = lkpi_notifier_unregister(&nh->head, n);
    up_write(&nh->rwsem);
    return r;
}
static inline int blocking_notifier_call_chain(struct blocking_notifier_head *nh, unsigned long val, void *v)
{
    if (!READ_ONCE(nh->head)) return NOTIFY_DONE;
    down_read(&nh->rwsem);
    int r = lkpi_notifier_call(&nh->head, val, v, -1, NULL);
    up_read(&nh->rwsem);
    return r;
}
#endif
