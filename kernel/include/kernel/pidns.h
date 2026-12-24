/*
 * pidns.h: pid namespaces (kernel/proc/pidns.c).
 *
 * Inside the kernel a task is named by its tid and tgid: its numbers in
 * the first pid namespace.  A task created in a namespace below that
 * gets a number in each namespace from the first down to its own (as on
 * Linux), and system calls take and give numbers in the caller's own
 * namespace: a process there sees itself, its children and their
 * descendants, never its ancestors or siblings outside.  The first
 * process of a namespace is its init: it adopts the namespace's orphans,
 * only gets the signals it has handlers for from inside, and when it
 * ends, every other process of the namespace is killed and no new one
 * can be made there.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_PIDNS_H
#define KERNEL_PIDNS_H

#include <kernel/types.h>

#define PIDNS_MAX_LEVEL 32

struct user_ns;
struct task;
struct super;

struct pid_ns {
    int refs;
    struct pid_ns *parent;
    int level;                      /* 0 for the first namespace */
    struct user_ns *user_ns;        /* owner */
    struct task *reaper;            /* its init (a process leader), NULL before it exists */
    bool dying;                     /* init is gone: no more processes here */
    int nr_tasks;                   /* tasks with a number here */
    int last;                       /* the number given last */
    uint64_t *bitmap;               /* numbers in use (PID_MAX bits) */
    uint64_t ino;
    struct super *proc_sb;          /* /proc mounted from inside: shows this namespace */
};

extern struct pid_ns init_pid_ns;

struct pid_ns *pidns_get(struct pid_ns *ns);
void pidns_put(struct pid_ns *ns);
/* A namespace below parent, owned by user_ns. */
struct pid_ns *pidns_create(struct pid_ns *parent, struct user_ns *user_ns, int *err);

/* The namespace a task's pid lives in (the first for kernel threads). */
struct pid_ns *task_pidns(struct task *t);
/* Is ns `anc` or below it? */
bool pidns_is_below(struct pid_ns *ns, struct pid_ns *anc);

/* fork: number t in ns and every namespace above it.  t->tid is already
 * its number in the first.  -ENOMEM when ns has lost its init. */
int pidns_attach(struct task *t, struct pid_ns *ns);
void pidns_detach(struct task *t);
/* execve by a thread that is not the leader: the two swap numbers. */
void pidns_swap(struct task *a, struct task *b);

/* Numbers in a namespace: 0 when t is not visible there. */
int task_pid_nr_ns(struct task *t, struct pid_ns *ns);       /* its tid */
int task_tgid_nr_ns(struct task *t, struct pid_ns *ns);      /* its process's */
/* A process group or session (a global number) seen from ns, 0 if not. */
int pid_nr_ns_of_global(int pid, struct pid_ns *ns);
/* In the caller's namespace. */
int task_pid_vnr(struct task *t);
int task_tgid_vnr(struct task *t);
int pid_vnr_of_global(int pid);
/* A number of ns (the caller's for _vpid) to the task, or NULL. */
struct task *task_by_pid_ns(int nr, struct pid_ns *ns);
/* The global number for one of the caller's (a pgid in setpgid, kill(-pgrp)):
 * -1 if it names nothing there. */
int pid_global_of_vnr(int nr);

/* The reaper for an orphan of `leader`'s namespace (its init), or NULL for
 * the first namespace (the caller then uses PID 1). */
struct task *pidns_reaper_for(struct task *leader);
/* The init of a namespace other than the first is exiting: kill the rest. */
void pidns_init_exiting(struct task *leader);
/* Is t the init of its namespace (not the first one)? */
bool pidns_is_child_init(struct task *t);

#endif
