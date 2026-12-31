/*
 * linux/sched.h: the current task, task states and sleeping.
 *
 * struct task_struct is a Ditto task, opaque to the Linux world: its
 * fields are reached through helpers (task_pid_nr, get_task_comm, ...).
 * The sleep pattern is Linux's: set_current_state(), check, schedule();
 * a wake-up between the two makes schedule() return at once.
 *
 * TASK_KILLABLE sleeps wake for any signal here (as TASK_INTERRUPTIBLE),
 * and TASK_IDLE is TASK_UNINTERRUPTIBLE.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SCHED_H
#define _LKPI_LINUX_SCHED_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/jiffies.h>
#include <linux/preempt.h>
#include <asm/barrier.h>
#include <lkpi/os.h>

#define TASK_RUNNING         0x0000
#define TASK_INTERRUPTIBLE   0x0001
#define TASK_UNINTERRUPTIBLE 0x0002
#define __TASK_STOPPED       0x0004
#define __TASK_TRACED        0x0008
#define TASK_PARKED          0x0040
#define TASK_DEAD            0x0080
#define TASK_WAKEKILL        0x0100
#define TASK_WAKING          0x0200
#define TASK_NOLOAD          0x0400
#define TASK_NEW             0x0800
#define TASK_FREEZABLE       0x2000
#define TASK_KILLABLE        (TASK_WAKEKILL | TASK_UNINTERRUPTIBLE)
#define TASK_IDLE            (TASK_UNINTERRUPTIBLE | TASK_NOLOAD)
#define TASK_NORMAL          (TASK_INTERRUPTIBLE | TASK_UNINTERRUPTIBLE)
#define TASK_COMM_LEN        16
#define MAX_SCHEDULE_TIMEOUT LONG_MAX
#define PF_KTHREAD           0x00200000
#define PF_EXITING           0x00000004
#define PF_MEMALLOC          0x00000800
#define PF_NOFREEZE          0x00008000

/* Which Ditto sleep a Linux state is (killable: woken by any signal). */
static inline int lkpi_state(unsigned int state)
{
    if (state == TASK_RUNNING) return LKPI_TASK_RUNNING;
    if ((state & TASK_INTERRUPTIBLE) || (state & TASK_WAKEKILL)) return LKPI_TASK_INTERRUPTIBLE;
    return LKPI_TASK_UNINTERRUPTIBLE;
}

#define current lkpi_os_current()
#define get_current() lkpi_os_current()
#define __set_current_state(state) lkpi_os_set_state(lkpi_state(state))
#define set_current_state(state) do { lkpi_os_set_state(lkpi_state(state)); smp_mb(); } while (0)
#define set_special_state(state) set_current_state(state)

static inline void schedule(void) { lkpi_os_schedule(); }
long lkpi_schedule_timeout(long timeout);
static inline long schedule_timeout(long timeout) { return lkpi_schedule_timeout(timeout); }
static inline long schedule_timeout_interruptible(long t) { __set_current_state(TASK_INTERRUPTIBLE); return schedule_timeout(t); }
static inline long schedule_timeout_killable(long t) { __set_current_state(TASK_KILLABLE); return schedule_timeout(t); }
static inline long schedule_timeout_uninterruptible(long t) { __set_current_state(TASK_UNINTERRUPTIBLE); return schedule_timeout(t); }
static inline long schedule_timeout_idle(long t) { __set_current_state(TASK_IDLE); return schedule_timeout(t); }
static inline void io_schedule(void) { schedule(); }
static inline long io_schedule_timeout(long t) { return schedule_timeout(t); }
static inline void yield(void) { lkpi_os_yield(); }

int lkpi_wake_up_process(struct task_struct *t);
int lkpi_wake_up_state(struct task_struct *t, unsigned int state);
static inline int wake_up_process(struct task_struct *t) { return lkpi_wake_up_process(t); }
static inline int wake_up_state(struct task_struct *t, unsigned int state) { return lkpi_wake_up_state(t, state); }

static inline int signal_pending(struct task_struct *t) { return lkpi_os_signal_pending(t); }
/* Ditto does not tell fatal signals from others: any one counts. */
static inline int fatal_signal_pending(struct task_struct *t) { return lkpi_os_signal_pending(t); }
static inline int signal_pending_state(unsigned int state, struct task_struct *t)
{
    if (!(state & (TASK_INTERRUPTIBLE | TASK_WAKEKILL))) return 0;
    return signal_pending(t);
}

static inline pid_t task_pid_nr(struct task_struct *t) { return lkpi_os_task_pid(t); }
static inline pid_t task_tgid_nr(struct task_struct *t) { return lkpi_os_task_pid(t); }
static inline const char *lkpi_task_comm(struct task_struct *t) { return lkpi_os_task_comm(t); }
#define get_task_comm(buf, t) ({ strscpy(buf, lkpi_task_comm(t), sizeof(buf)); buf; })
static inline struct task_struct *get_task_struct(struct task_struct *t) { lkpi_os_task_get(t); return t; }
/* The fields the linuxkpi shows of a task (mm, files) are refreshed by
 * the task itself, under the kernel lock: there is nothing to lock. */
static inline void task_lock(struct task_struct *t) { (void)t; }
static inline void task_unlock(struct task_struct *t) { (void)t; }
static inline void put_task_struct(struct task_struct *t) { lkpi_os_task_put(t); }
static inline void set_user_nice(struct task_struct *t, long nice) { (void)t; (void)nice; }
static inline void sched_set_fifo(struct task_struct *t) { (void)t; }
static inline void sched_set_fifo_low(struct task_struct *t) { (void)t; }
static inline void sched_set_normal(struct task_struct *t, int nice) { (void)t; (void)nice; }
static inline bool need_resched(void) { return false; }

/* CPUs */
static inline unsigned int lkpi_smp_processor_id(void) { return lkpi_os_cpu_id(); }
#define smp_processor_id() lkpi_smp_processor_id()
#define raw_smp_processor_id() lkpi_smp_processor_id()
#define get_cpu() ({ preempt_disable(); lkpi_smp_processor_id(); })
#define put_cpu() preempt_enable()
#define num_online_cpus() lkpi_os_cpu_count()
#define num_possible_cpus() lkpi_os_cpu_count()
#define nr_cpu_ids lkpi_os_cpu_count()
#define NR_CPUS 64

#include <linux/string.h>
#include <linux/cred.h>
#endif
