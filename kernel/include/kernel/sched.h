/* sched.h: the deck scheduler.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_SCHED_H
#define KERNEL_SCHED_H

#include <kernel/task.h>

#define SLICE_TICKS 4               /* 16 ms at 250 Hz */
#define KSTACK_SIZE (16 * 1024)

void sched_init(void);              /* turn the boot context into CPU 0's idle task */
__noreturn void cpu_idle(void);

/* Create a kernel thread; it starts running `fn(arg)` once woken. */
struct task *kthread_create(void (*fn)(void *), void *arg, const char *name);
struct task *kthread_run(void (*fn)(void *), void *arg, const char *name);
__noreturn void task_exit(int code);

void schedule(void);
void yield(void);
/* Reschedule if the tick asked for it; call in long kernel loops. */
void cond_resched(void);
bool need_resched(void);

/* Make a sleeping task runnable.  Returns false if it was not sleeping. */
bool wake_up_task(struct task *t);
void wake_up_new(struct task *t);

/* Sleep; return the ticks left (0 = timed out).  The caller sets
 * current->state first, as with wait queues. */
uint64_t schedule_timeout(uint64_t ticks);
void msleep(uint64_t ms);

struct task *task_by_tid(int tid);
int alloc_pid(void);
void free_pid(int pid);
void task_free(struct task *t);
struct task *task_alloc(const char *name);

/* Iterate every task under the task list lock (ps, kill -1). */
void for_each_task(void (*fn)(struct task *, void *), void *arg);
int nr_tasks(void);

void sched_stats(uint64_t *switches, uint64_t *idle_ticks);

#endif
