/*
 * linux/completion.h: one-shot (or counting) "it is done" events.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_COMPLETION_H
#define _LKPI_LINUX_COMPLETION_H
#include <linux/wait.h>

struct completion {
    unsigned int done;          /* UINT_MAX: complete_all */
    struct wait_queue_head wait;
};
#define COMPLETION_INITIALIZER(work) { 0, __WAIT_QUEUE_HEAD_INITIALIZER((work).wait) }
#define COMPLETION_INITIALIZER_ONSTACK(work) (*({ init_completion(&work); &work; }))
#define DECLARE_COMPLETION(work) struct completion work = COMPLETION_INITIALIZER(work)
#define DECLARE_COMPLETION_ONSTACK(work) DECLARE_COMPLETION(work)
#define DECLARE_COMPLETION_ONSTACK_MAP(work, map) DECLARE_COMPLETION(work)

static inline void init_completion(struct completion *x) { x->done = 0; init_waitqueue_head(&x->wait); }
static inline void reinit_completion(struct completion *x) { x->done = 0; }

void lkpi_complete(struct completion *x);
void lkpi_complete_all(struct completion *x);
long lkpi_wait_for_completion_common(struct completion *x, long timeout, int state);
bool lkpi_try_wait_for_completion(struct completion *x);
bool lkpi_completion_done(struct completion *x);

static inline void complete(struct completion *x) { lkpi_complete(x); }
static inline void complete_all(struct completion *x) { lkpi_complete_all(x); }
static inline void complete_on_current_cpu(struct completion *x) { lkpi_complete(x); }
static inline void wait_for_completion(struct completion *x)
{ (void)lkpi_wait_for_completion_common(x, MAX_SCHEDULE_TIMEOUT, TASK_UNINTERRUPTIBLE); }
static inline void wait_for_completion_io(struct completion *x) { wait_for_completion(x); }
static inline void wait_for_completion_idle(struct completion *x)
{ (void)lkpi_wait_for_completion_common(x, MAX_SCHEDULE_TIMEOUT, TASK_IDLE); }
/* Ticks left (at least 1), or 0 on timeout. */
static inline unsigned long wait_for_completion_timeout(struct completion *x, unsigned long timeout)
{ return (unsigned long)lkpi_wait_for_completion_common(x, (long)timeout, TASK_UNINTERRUPTIBLE); }
static inline unsigned long wait_for_completion_io_timeout(struct completion *x, unsigned long timeout)
{ return wait_for_completion_timeout(x, timeout); }
/* 0, or -ERESTARTSYS on a signal. */
static inline int wait_for_completion_interruptible(struct completion *x)
{ long t = lkpi_wait_for_completion_common(x, MAX_SCHEDULE_TIMEOUT, TASK_INTERRUPTIBLE); return t < 0 ? (int)t : 0; }
static inline int wait_for_completion_killable(struct completion *x)
{ long t = lkpi_wait_for_completion_common(x, MAX_SCHEDULE_TIMEOUT, TASK_KILLABLE); return t < 0 ? (int)t : 0; }
/* Ticks left (at least 1), 0 on timeout, -ERESTARTSYS on a signal. */
static inline long wait_for_completion_interruptible_timeout(struct completion *x, unsigned long timeout)
{ return lkpi_wait_for_completion_common(x, (long)timeout, TASK_INTERRUPTIBLE); }
static inline long wait_for_completion_killable_timeout(struct completion *x, unsigned long timeout)
{ return lkpi_wait_for_completion_common(x, (long)timeout, TASK_KILLABLE); }
static inline bool try_wait_for_completion(struct completion *x) { return lkpi_try_wait_for_completion(x); }
static inline bool completion_done(struct completion *x) { return lkpi_completion_done(x); }
#endif
