/*
 * linux/rwsem.h: sleeping reader-writer locks.  A waiting writer keeps
 * new readers out (so writers do not starve); a reader taking the lock
 * again while a writer waits deadlocks, as in Linux.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_RWSEM_H
#define _LKPI_LINUX_RWSEM_H
#include <linux/wait.h>
#include <linux/lockdep.h>

struct rw_semaphore {
    long count;                 /* readers holding it, or -1 for a writer */
    int writers_waiting;
    struct task_struct *owner;  /* the writer */
    struct wait_queue_head wait;
};
#define __RWSEM_INITIALIZER(name) { 0, 0, NULL, __WAIT_QUEUE_HEAD_INITIALIZER((name).wait) }
#define DECLARE_RWSEM(name) struct rw_semaphore name = __RWSEM_INITIALIZER(name)
static inline void __init_rwsem(struct rw_semaphore *s, const char *name, struct lock_class_key *key)
{ (void)name; (void)key; s->count = 0; s->writers_waiting = 0; s->owner = NULL; init_waitqueue_head(&s->wait); }
#define init_rwsem(s) __init_rwsem((s), #s, NULL)

int lkpi_down_read_state(struct rw_semaphore *s, int state);
int lkpi_down_read_trylock(struct rw_semaphore *s);
void lkpi_up_read(struct rw_semaphore *s);
int lkpi_down_write_state(struct rw_semaphore *s, int state);
int lkpi_down_write_trylock(struct rw_semaphore *s);
void lkpi_up_write(struct rw_semaphore *s);
void lkpi_downgrade_write(struct rw_semaphore *s);

static inline void down_read(struct rw_semaphore *s) { (void)lkpi_down_read_state(s, TASK_UNINTERRUPTIBLE); }
static inline int down_read_interruptible(struct rw_semaphore *s) { return lkpi_down_read_state(s, TASK_INTERRUPTIBLE); }
static inline int down_read_killable(struct rw_semaphore *s) { return lkpi_down_read_state(s, TASK_KILLABLE); }
static inline int down_read_trylock(struct rw_semaphore *s) { return lkpi_down_read_trylock(s); }
static inline void up_read(struct rw_semaphore *s) { lkpi_up_read(s); }
static inline void down_write(struct rw_semaphore *s) { (void)lkpi_down_write_state(s, TASK_UNINTERRUPTIBLE); }
static inline int down_write_killable(struct rw_semaphore *s) { return lkpi_down_write_state(s, TASK_KILLABLE); }
static inline int down_write_trylock(struct rw_semaphore *s) { return lkpi_down_write_trylock(s); }
static inline void up_write(struct rw_semaphore *s) { lkpi_up_write(s); }
static inline void downgrade_write(struct rw_semaphore *s) { lkpi_downgrade_write(s); }
static inline int rwsem_is_locked(struct rw_semaphore *s) { return READ_ONCE(s->count) != 0; }
static inline int rwsem_is_contended(struct rw_semaphore *s) { return waitqueue_active(&s->wait); }
#define down_read_nested(s, sub) down_read(s)
#define down_write_nested(s, sub) down_write(s)
#define down_read_non_owner(s) down_read(s)
#define up_read_non_owner(s) up_read(s)
#define rwsem_assert_held(s) WARN_ON(!rwsem_is_locked(s))
#define rwsem_assert_held_write(s) WARN_ON(READ_ONCE((s)->count) != -1)
#endif
