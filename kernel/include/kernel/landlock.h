/*
 * landlock.h: Landlock, Linux's unprivileged file system sandbox, ABI 1
 * (kernel/proc/landlock.c).
 *
 * A thread restricts itself and its future descendants to the file
 * accesses its rulesets name; each layer (one landlock_restrict_self) must
 * allow an access it handles.  The VFS asks here, with the mount
 * namespace lock held, before it opens, makes, removes, links or renames.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_LANDLOCK_H
#define KERNEL_LANDLOCK_H

#include <kernel/types.h>

#define LANDLOCK_ACCESS_FS_EXECUTE     (1ull << 0)
#define LANDLOCK_ACCESS_FS_WRITE_FILE  (1ull << 1)
#define LANDLOCK_ACCESS_FS_READ_FILE   (1ull << 2)
#define LANDLOCK_ACCESS_FS_READ_DIR    (1ull << 3)
#define LANDLOCK_ACCESS_FS_REMOVE_DIR  (1ull << 4)
#define LANDLOCK_ACCESS_FS_REMOVE_FILE (1ull << 5)
#define LANDLOCK_ACCESS_FS_MAKE_CHAR   (1ull << 6)
#define LANDLOCK_ACCESS_FS_MAKE_DIR    (1ull << 7)
#define LANDLOCK_ACCESS_FS_MAKE_REG    (1ull << 8)
#define LANDLOCK_ACCESS_FS_MAKE_SOCK   (1ull << 9)
#define LANDLOCK_ACCESS_FS_MAKE_FIFO   (1ull << 10)
#define LANDLOCK_ACCESS_FS_MAKE_BLOCK  (1ull << 11)
#define LANDLOCK_ACCESS_FS_MAKE_SYM    (1ull << 12)

struct task;
struct dentry;
struct landlock_domain;

/* fork/clone: the child is in the parent thread's domain.  The thread is
 * leaving (exit), or its struct is being freed: its reference goes. */
void landlock_fork(struct task *child, struct task *parent);
void landlock_exit(struct task *t);

/* The checks, for the calling thread; 0 or -errno.  d is the file being
 * opened (flags: open(2)'s, O_KEXEC for execve's), dir the directory a
 * name is made in or removed from (mode: the new file's S_IF* type). */
int landlock_check_open(struct dentry *d, uint32_t flags);
int landlock_check_make(struct dentry *dir, uint32_t mode);
int landlock_check_remove(struct dentry *dir, bool want_dir);
int landlock_check_link(struct dentry *src, struct dentry *ndir);
int landlock_check_rename(struct dentry *odir, struct dentry *src, struct dentry *ndir, struct dentry *dst);
/* mount, umount2 and pivot_root: never from a restricted thread (they
 * could take its rules' directories away from under the paths). */
int landlock_check_mount(void);
/* Is the calling thread in a domain at all? */
bool landlock_restricted(void);
/* May tracer look into or trace tracee (ptrace, /proc/PID/fd...)?  Only
 * if tracee is in tracer's domain or one nested in it. */
bool landlock_may_ptrace(struct task *tracer, struct task *tracee);

#endif
