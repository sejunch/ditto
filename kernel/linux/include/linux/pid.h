/*
 * linux/pid.h: struct pid, minimal.  A task's pid is its Ditto process
 * id (tgid) or thread id, in the one pid namespace the Linux world sees
 * (the initial one): get_task_pid makes a small counted record of it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_PID_H
#define _LKPI_LINUX_PID_H
#include <linux/types.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <lkpi/task.h>

enum pid_type { PIDTYPE_PID, PIDTYPE_TGID, PIDTYPE_PGID, PIDTYPE_SID, PIDTYPE_MAX };
struct pid {
    refcount_t count;
    int nr;
};
struct pid_namespace;

static inline struct pid *get_task_pid(struct task_struct *task, enum pid_type type)
{
    struct pid *p = kmalloc(sizeof *p, GFP_KERNEL);
    if (!p) return NULL;
    refcount_set(&p->count, 1);
    p->nr = type == PIDTYPE_PID ? task->pid : task->tgid;
    return p;
}
static inline struct pid *get_pid(struct pid *p) { if (p) refcount_inc(&p->count); return p; }
static inline void put_pid(struct pid *p) { if (p && refcount_dec_and_test(&p->count)) kfree(p); }
static inline pid_t pid_nr(struct pid *p) { return p ? p->nr : 0; }
static inline pid_t pid_vnr(struct pid *p) { return pid_nr(p); }
static inline pid_t task_tgid_vnr(struct task_struct *t) { return t->tgid; }
static inline pid_t task_pid_vnr(struct task_struct *t) { return t->pid; }
#endif
