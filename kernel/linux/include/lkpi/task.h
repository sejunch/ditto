/*
 * lkpi/task.h: struct task_struct, the Linux world's view of a Ditto task.
 *
 * Linux code reads a few fields of a task directly (current->comm,
 * current->pid, a thread's ->stack).  Each Ditto task that the Linux
 * world asks about gets one of these, made on first use by the bridge
 * (kernel/linux/bridge.c) and freed with the task; Ditto's struct task
 * points at it (task->lkpi).  The bridge fills it; Linux code only reads.
 * mm (the Linux view of the task's address space, NULL for a kernel
 * thread) and files follow the task, refreshed whenever it is current.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LKPI_TASK_H
#define LKPI_TASK_H

struct mm_struct;

struct task_struct {
    void *lkpi_os;                      /* the Ditto struct task */
    int pid;                            /* thread id */
    int tgid;                           /* process id */
    unsigned int flags;                 /* PF_KTHREAD */
    char comm[16];                      /* TASK_COMM_LEN */
    void *stack;                        /* the kernel stack (vmalloc) */
    struct mm_struct *mm;               /* NULL: no user address space yet */
    struct mm_struct *active_mm;
    struct task_struct *group_leader;   /* itself for now */
    void *files;                        /* the Ditto descriptor table, NULL for none (iterate_fd) */
    /* The task's ids (uid gid suid sgid euid egid fsuid fsgid), refreshed
     * with mm; cred and real_cred point at them as a Linux struct cred
     * (linux/cred.h has the same layout).  fs is always NULL: the linuxkpi
     * has no fs_struct (NVIDIA then opens no files for the task). */
    unsigned int lkpi_ids[8];
    const struct cred *cred, *real_cred;
    void *fs;
};

#endif
