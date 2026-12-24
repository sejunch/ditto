/*
 * sys.h: shared helpers for the system-call implementations (private to
 * kernel/sys).
 *
 * Every sys_* function takes the Linux argument registers in order and
 * returns a value or -errno, exactly as the Linux x86-64 ABI does.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_SYS_SYS_H
#define KERNEL_SYS_SYS_H

#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/syscall.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/userns.h>
#include <arch/trap.h>

/* The user registers of the current system call. */
static inline struct trap_frame *sys_frame(void) { return current->uregs; }

/* Copy a path from user memory into a PATH_MAX buffer. */
int user_path(const char *upath, char *kpath, bool allow_empty);

/* A kmalloc'd copy of a user path (kfree it); ERR_PTR on failure. */
char *user_path_alloc(const char *upath, bool allow_empty);

/* The directory a *at() call starts from: NULL for the cwd or an absolute
 * path, otherwise a dentry reference (dput it). */
int dirfd_base(int dirfd, const char *path, struct dentry **base);

/* Sleep interruptibly for `ns`; 0 or -ERESTARTSYS-style codes, remaining
 * time in *left_ns. */
int sleep_ns(uint64_t ns, uint64_t *left_ns);

/* Shared by poll, select and epoll (sys_poll.c).  Deadlines are
 * CLOCK_MONOTONIC nanoseconds; UINT64_MAX means none. */
struct timespec_k;
uint64_t deadline_after(uint64_t ns);
int timeout_from_ts(const struct timespec_k *uts, uint64_t *deadline);
/* ppoll/pselect/epoll_pwait: install a temporary signal mask; end_temp_mask
 * restores it now, or after the handler when r says a signal interrupted. */
int set_temp_mask(const sigset_t *umask, uint64_t size, bool *installed);
void end_temp_mask(bool installed, int64_t r);

#endif
