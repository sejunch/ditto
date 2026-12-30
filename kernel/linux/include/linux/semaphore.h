/*
 * linux/semaphore.h: counting semaphores.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SEMAPHORE_H
#define _LKPI_LINUX_SEMAPHORE_H
#include <linux/wait.h>

struct semaphore {
    unsigned int count;
    struct wait_queue_head wait;
};
#define __SEMAPHORE_INITIALIZER(name, n) { (n), __WAIT_QUEUE_HEAD_INITIALIZER((name).wait) }
/* DEFINE_SEMAPHORE(name) (count 1, before Linux 6.4) or DEFINE_SEMAPHORE(name, n). */
#define __LKPI_SEM_COUNT(name, n, ...) n
#define DEFINE_SEMAPHORE(name, ...) struct semaphore name = __SEMAPHORE_INITIALIZER(name, __LKPI_SEM_COUNT(name, ##__VA_ARGS__, 1))
static inline void sema_init(struct semaphore *s, int val) { s->count = (unsigned int)val; init_waitqueue_head(&s->wait); }

int lkpi_down_common(struct semaphore *s, int state, long timeout);
int lkpi_down_trylock(struct semaphore *s);
void lkpi_up(struct semaphore *s);

static inline void down(struct semaphore *s) { (void)lkpi_down_common(s, TASK_UNINTERRUPTIBLE, MAX_SCHEDULE_TIMEOUT); }
/* 0, or -EINTR on a signal. */
static inline int down_interruptible(struct semaphore *s) { return lkpi_down_common(s, TASK_INTERRUPTIBLE, MAX_SCHEDULE_TIMEOUT); }
static inline int down_killable(struct semaphore *s) { return lkpi_down_common(s, TASK_KILLABLE, MAX_SCHEDULE_TIMEOUT); }
/* 0, or -ETIME when the jiffies ran out. */
static inline int down_timeout(struct semaphore *s, long jiffies_) { return lkpi_down_common(s, TASK_UNINTERRUPTIBLE, jiffies_); }
/* 0 when taken, 1 when not (the opposite of mutex_trylock). */
static inline int down_trylock(struct semaphore *s) { return lkpi_down_trylock(s); }
static inline void up(struct semaphore *s) { lkpi_up(s); }
#endif
