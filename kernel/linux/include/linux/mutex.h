/*
 * linux/mutex.h: sleeping locks with an owner.  Taking a mutex the
 * caller already holds is a bug (it warns and would deadlock, as Linux).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_MUTEX_H
#define _LKPI_LINUX_MUTEX_H
#include <linux/wait.h>
#include <linux/atomic.h>
#include <linux/lockdep.h>

struct mutex {
    int locked;
    struct task_struct *owner;
    struct wait_queue_head wait;
};
#define __MUTEX_INITIALIZER(name) { 0, NULL, __WAIT_QUEUE_HEAD_INITIALIZER((name).wait) }
#define DEFINE_MUTEX(name) struct mutex name = __MUTEX_INITIALIZER(name)

static inline void __mutex_init(struct mutex *m, const char *name, struct lock_class_key *key)
{ (void)name; (void)key; m->locked = 0; m->owner = NULL; init_waitqueue_head(&m->wait); }
#define mutex_init(m) __mutex_init((m), #m, NULL)
static inline void mutex_destroy(struct mutex *m) { (void)m; }

void lkpi_mutex_lock(struct mutex *m);
int lkpi_mutex_lock_state(struct mutex *m, int state);
int lkpi_mutex_trylock(struct mutex *m);
void lkpi_mutex_unlock(struct mutex *m);

static inline void mutex_lock(struct mutex *m) { lkpi_mutex_lock(m); }
static inline int mutex_lock_interruptible(struct mutex *m) { return lkpi_mutex_lock_state(m, TASK_INTERRUPTIBLE); }
static inline int mutex_lock_killable(struct mutex *m) { return lkpi_mutex_lock_state(m, TASK_KILLABLE); }
static inline void mutex_lock_io(struct mutex *m) { lkpi_mutex_lock(m); }
static inline int mutex_trylock(struct mutex *m) { return lkpi_mutex_trylock(m); }
static inline void mutex_unlock(struct mutex *m) { lkpi_mutex_unlock(m); }
static inline bool mutex_is_locked(struct mutex *m) { return __atomic_load_n(&m->locked, __ATOMIC_RELAXED) != 0; }
#define mutex_lock_nested(m, sub) mutex_lock(m)
#define mutex_lock_interruptible_nested(m, sub) mutex_lock_interruptible(m)
#define mutex_lock_killable_nested(m, sub) mutex_lock_killable(m)
#define mutex_lock_nest_lock(m, nest) mutex_lock(m)
static inline int atomic_dec_and_mutex_lock(atomic_t *cnt, struct mutex *m)
{
    if (atomic_add_unless(cnt, -1, 1)) return 0;
    mutex_lock(m);
    if (!atomic_dec_and_test(cnt)) { mutex_unlock(m); return 0; }
    return 1;
}
#endif
