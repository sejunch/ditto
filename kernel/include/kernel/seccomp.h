/*
 * seccomp.h: system-call filtering (kernel/proc/seccomp.c).
 *
 * A thread may limit the system calls it and its descendants make, for
 * good: strict mode allows read, write, exit and sigreturn only; filter
 * mode runs classic BPF programs (Linux's struct sock_filter) over each
 * call's number, architecture, instruction pointer and arguments.  The
 * filters form a chain that only grows; a child shares its parent's chain
 * and execve keeps it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_SECCOMP_H
#define KERNEL_SECCOMP_H

#include <kernel/types.h>

#define SECCOMP_MODE_DISABLED 0
#define SECCOMP_MODE_STRICT   1
#define SECCOMP_MODE_FILTER   2

#define AUDIT_ARCH_X86_64 0xC000003Eu
#define AUDIT_ARCH_I386   0x40000003u

struct task;
struct trap_frame;
struct seccomp_filter;

/* What the thread's filters said about a call: run it (false), or it was
 * dealt with (true) and *ret is what the program sees.  `ia32`: an i386
 * call, with its number and the six argument words in a[]. */
bool seccomp_syscall_enter(struct trap_frame *f, uint64_t nr, const uint64_t a[6], bool ia32,
                           int64_t *ret);

/* fork/clone: the child takes the parent's mode and filters. */
void seccomp_fork(struct task *child, struct task *parent);
/* The task struct is being freed. */
void seccomp_release(struct task *t);
/* /proc/PID/status: the mode and how many filters are in the chain. */
int seccomp_filter_count(struct task *t);

/* prctl(PR_SET_SECCOMP) and PR_GET_SECCOMP. */
int64_t seccomp_prctl_set(uint64_t mode, uint64_t filter);
int64_t seccomp_prctl_get(void);

#endif
