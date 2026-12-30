/*
 * lkpi/task.h: struct task_struct, the Linux world's view of a Ditto task.
 *
 * Linux code reads a few fields of a task directly (current->comm,
 * current->pid, a thread's ->stack).  Each Ditto task that the Linux
 * world asks about gets one of these, made on first use by the bridge
 * (kernel/linux/bridge.c) and freed with the task; Ditto's struct task
 * points at it (task->lkpi).  The bridge fills it; Linux code only reads.
 * The address-space side (mm, files, cred) is filled in by later steps of
 * docs/nvidia.md; until then mm is NULL, as for a kernel thread.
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
};

#endif
