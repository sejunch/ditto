/*
 * rr.h: record/replay hooks.  The implementation is kernel/rr/rr.c and
 * the design is in docs/record-replay.md.
 *
 * Every hook is called only when task->rr is set, so a process that is
 * neither recorded nor replayed pays one pointer test per system call.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_RR_H
#define KERNEL_RR_H

#include <kernel/types.h>
#include <kernel/signal.h>

struct task;
struct trap_frame;

/* System calls.  rr_syscall_enter returns true when replay supplied the
 * result itself (*ret); otherwise the call runs and rr_syscall_exit sees
 * (and may replace) its result. */
bool rr_syscall_enter(struct trap_frame *f, int64_t *ret);
int64_t rr_syscall_exit(struct trap_frame *f, int64_t ret);
/* Bracket the return-to-user work after a system call: signals may only
 * reach a recorded program at these points. */
void rr_exit_point(struct task *t, bool on);

/* Memory the kernel writes into user space (uaccess.c). */
void rr_before_copy_to_user(void);
void rr_note_copy_to_user(void *udst, const void *src, size_t n);

/* execve's 16 AT_RANDOM bytes: recorded, or supplied by the replay. */
void rr_exec_random(uint8_t bytes[16]);

/* Threads: a clone of a recorded thread, the new thread's first return to
 * user mode, and every exit. */
void rr_clone(struct task *parent, struct task *child, uint64_t flags);
void rr_child_start(struct trap_frame *f);
void rr_child_started(void);
void rr_task_exit(struct task *t, int status);

/* Signals (signal.c). */
bool rr_accept_signal(struct task *t, int sig);         /* may it be queued? */
void rr_note_sync(struct task *t, int sig);             /* a fault: force_sig_fault */
sigset_t rr_signal_allowed(struct task *t);             /* deliverable right now */
bool rr_signal_due(struct task *t);
int rr_signal_inject(struct task *t, struct ksiginfo *info);   /* replay: a recorded one */
void rr_signal_taken(struct task *t, int sig, const struct ksiginfo *info, bool injected);
bool rr_replaying(struct task *t);

/* The debugger (ptrace.c), on a stopped thread of a replay: its position,
 * a stop at an event, a watched range for replayed writes. */
int rr_debug_where(struct task *t, uint64_t *event, uint32_t *tid);
int rr_debug_echo(struct task *t, uint64_t from);
int rr_debug_stop_at(struct task *t, uint64_t event);
int rr_debug_watch(struct task *t, uint64_t addr, uint64_t len);

#endif
