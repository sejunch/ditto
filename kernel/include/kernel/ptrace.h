/*
 * ptrace.h: a parent debugging its child (kernel/proc/ptrace.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_PTRACE_H
#define KERNEL_PTRACE_H

#include <kernel/types.h>
#include <kernel/signal.h>

struct task;
struct trap_frame;

/* A traced thread took `sig`: stop until the tracer resumes it.  Returns
 * the signal to go on with (0: none). */
int ptrace_stop(int sig, struct ksiginfo *info);
/* After a successful execve: SIGTRAP if traced. */
void ptrace_exec_trap(void);
/* wait4 (tasklist locked): a debugger stop of child c to report? */
bool ptrace_wait_report(struct task *c, int *status);
void ptrace_wait_reported(struct task *c);
/* The tracer is exiting: its traced child goes too. */
void ptrace_tracer_gone(struct task *child);
/* #DB from user mode: si_code for SIGTRAP and the address. */
int ptrace_debug_trap(struct trap_frame *f, uint64_t *addr);
/* Context switch: the next task's watchpoints. */
void ptrace_load_debugregs(struct task *next);

#endif
