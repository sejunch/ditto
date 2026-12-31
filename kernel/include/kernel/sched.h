/* sched.h: the deck scheduler.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_SCHED_H
#define KERNEL_SCHED_H

#include <kernel/task.h>
#include <kernel/time.h>

#define SLICE_TICKS 4               /* 16 ms at 250 Hz */
#define KSTACK_SIZE (16 * 1024)
#define PID_MAX 32768               /* ids run 1 .. PID_MAX-1 */

/* Policies (Linux's numbers) */
#define SCHED_NORMAL 0
#define SCHED_FIFO 1
#define SCHED_RR 2
#define SCHED_BATCH 3
#define SCHED_IDLE 5
#define SCHED_DEADLINE 6
#define SCHED_RESET_ON_FORK 0x40000000
#define MAX_RT_PRIO 99
#define RR_TICKS (100 * HZ / 1000)  /* SCHED_RR's slice: 100 ms, as Linux */
#define NICE_0_WEIGHT 1024

static inline bool policy_is_rt(int p) { return p == SCHED_FIFO || p == SCHED_RR; }
static inline bool task_is_rt(const struct task *t) { return policy_is_rt(t->policy); }

/* The weight of a nice value (Linux's table: each step is about 1.25x). */
uint32_t nice_to_weight(int nice);
/* Give t a policy, its real-time priority (0 for the normal ones) and a
 * nice value, moving it between the decks if it waits on one.  The
 * caller has checked the values and the permissions (sys_proc.c). */
void sched_set_policy(struct task *t, int policy, int rt_priority, int nice, bool reset_on_fork);
void sched_set_nice(struct task *t, int nice);
/* A new task takes its parent's policy, unless SCHED_RESET_ON_FORK says no. */
void sched_fork(struct task *child, const struct task *parent);
/* RT throttling: real-time tasks get at most sched_rt_runtime_us of each
 * sched_rt_period_us on a CPU while normal tasks wait (-1: no limit). */
extern int64_t sched_rt_runtime_us, sched_rt_period_us;
/* Set both (checked by the caller); every CPU starts a new period. */
void sched_set_rt_bandwidth(int64_t runtime_us, int64_t period_us);

void sched_init(void);              /* turn the boot context into CPU 0's idle task */
__noreturn void cpu_idle(void);
struct task *sched_make_idle(int cpu, void *stack, uint64_t stack_top);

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
/* Wake only from the given states (signals must not end an
 * uninterruptible sleep; SIGCONT and SIGKILL end a stop). */
#define WAKE_SLEEPING        (1u << TASK_SLEEPING)
#define WAKE_UNINTERRUPTIBLE (1u << TASK_UNINTERRUPTIBLE)
#define WAKE_STOPPED         (1u << TASK_STOPPED)
bool wake_up_state(struct task *t, unsigned states);
void wake_up_new(struct task *t);

/* Sleep; return the ticks left (0 = timed out).  The caller sets
 * current->state first, as with wait queues. */
uint64_t schedule_timeout(uint64_t ticks);
bool schedule_until_ns(uint64_t deadline_ns);   /* precise; state set by the caller */
void msleep(uint64_t ms);

struct task *task_by_tid(int tid);
/* By a pid as the caller's pid namespace numbers it (kernel/proc/pidns.c). */
struct task *task_by_vpid(int nr);
struct task *get_task_by_vpid(int nr);     /* with a reference */

/* sched_setaffinity's mask (bit n: CPU n); setting it moves the task if
 * it may no longer run where it is */
void sched_set_affinity(struct task *t, uint64_t mask);
uint64_t sched_get_affinity(const struct task *t);
/* Find a task and take a reference (put_task it), or NULL. */
struct task *get_task_by_tid(int tid);
struct task *get_task(struct task *t);
void put_task(struct task *t);
/* The smallest PID >= from that names a live or zombie process, or -1. */
int next_process_pid(int from);
/* Processes created since boot (fork/clone of a new group). */
extern uint64_t total_forks;
/* Tasks running or waiting to run, and tasks in uninterruptible sleep. */
int nr_running(void);
int nr_uninterruptible(void);
/* Load averages (1, 5, 15 min) in fixed point with FSHIFT fraction bits. */
#define FSHIFT 11
#define FIXED_1 (1 << FSHIFT)
void get_loadavg(uint64_t avg[3]);
int last_pid_allocated(void);
int alloc_pid(void);
void free_pid(int pid);
void task_free(struct task *t);
void task_sync_user_state(struct task *t);  /* t == current: read back FS/GS bases and data selectors */
struct task *task_alloc(const char *name);
/* Give t a tid and make it findable. */
int task_register(struct task *t);
void task_swap_tids(struct task *a, struct task *b);
int task_count(void);
/* Set up t's kernel stack so its first run calls entry(arg). */
void task_prepare_stack(struct task *t, void (*entry)(void *), void *arg);

/* Iterate every task under the task list lock (ps, kill -1). */
void for_each_task(void (*fn)(struct task *, void *), void *arg);
int nr_tasks(void);

void sched_stats(uint64_t *switches, uint64_t *idle_ticks);

#endif
