/*
 * pidns.c: pid namespaces.
 *
 * A task keeps its global tid; pid_nrs[] holds its number in each
 * namespace below the first, down to its own (task->pid_ns).  Numbers are
 * handed out per namespace from 1, the first being the namespace's init.
 * Looking a number up in a namespace other than the first walks the task
 * list: those namespaces hold a few sandboxed processes, and the first
 * namespace (where nearly every call is made) keeps its hash.
 *
 * See pidns.h for the rules.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/pidns.h>
#include <kernel/errno.h>
#include <kernel/nsproxy.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/task.h>
#include <kernel/userns.h>
#include <lib/string.h>

struct pid_ns init_pid_ns = {
    .refs = 1,
    .level = 0,
    .user_ns = &init_user_ns,
    .ino = 0xEFFFFFFCu,             /* PROC_PID_INIT_INO */
};

static int nr_pidns;
#define PIDNS_MAX 8192

struct pid_ns *pidns_get(struct pid_ns *ns)
{
    if (ns && ns != &init_pid_ns) __atomic_add_fetch(&ns->refs, 1, __ATOMIC_RELAXED);
    return ns;
}

void pidns_put(struct pid_ns *ns)
{
    while (ns && ns != &init_pid_ns && __atomic_sub_fetch(&ns->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        struct pid_ns *parent = ns->parent;
        extern void procfs_pidns_gone(struct pid_ns *ns);
        procfs_pidns_gone(ns);
        userns_put(ns->user_ns);
        kfree(ns->bitmap);
        kfree(ns);
        nr_pidns--;
        ns = parent;
    }
}

struct pid_ns *pidns_create(struct pid_ns *parent, struct user_ns *user_ns, int *err)
{
    if (parent->level >= PIDNS_MAX_LEVEL) { *err = -ENOSPC; return NULL; }
    if (nr_pidns >= PIDNS_MAX) { *err = -ENOSPC; return NULL; }
    struct pid_ns *ns = kzalloc(sizeof *ns);
    uint64_t *bm = kzalloc(PID_MAX / 8);
    if (!ns || !bm) { kfree(ns); kfree(bm); *err = -ENOMEM; return NULL; }
    ns->refs = 1;
    ns->parent = pidns_get(parent);
    ns->level = parent->level + 1;
    ns->user_ns = userns_get(user_ns);
    ns->bitmap = bm;
    ns->ino = ns_alloc_ino();
    nr_pidns++;
    return ns;
}

struct pid_ns *task_pidns(struct task *t)
{
    return t && t->pid_ns ? t->pid_ns : &init_pid_ns;
}

bool pidns_is_below(struct pid_ns *ns, struct pid_ns *anc)
{
    for (; ns; ns = ns->parent) if (ns == anc) return true;
    return false;
}

/* ---- numbers ---- */

static int alloc_nr(struct pid_ns *ns)
{
    for (int i = 1; i < PID_MAX; i++) {
        int nr = (ns->last + i) % PID_MAX;
        if (nr == 0) continue;
        if (!(ns->bitmap[nr / 64] & (1ULL << (nr % 64)))) {
            ns->bitmap[nr / 64] |= 1ULL << (nr % 64);
            ns->last = nr;
            return nr;
        }
    }
    return -EAGAIN;
}

static void free_nr(struct pid_ns *ns, int nr)
{
    if (nr > 0 && nr < PID_MAX) ns->bitmap[nr / 64] &= ~(1ULL << (nr % 64));
}

int pidns_attach(struct task *t, struct pid_ns *ns)
{
    if (ns == &init_pid_ns) { t->pid_ns = NULL; return 0; }
    for (struct pid_ns *p = ns; p != &init_pid_ns; p = p->parent)
        if (p->dying) return -ENOMEM;           /* Linux: fork fails once init is gone */
    int done = 0;
    for (struct pid_ns *p = ns; p != &init_pid_ns; p = p->parent) {
        int nr = alloc_nr(p);
        if (nr < 0) {
            /* give back what was taken below this level */
            for (struct pid_ns *q = ns; q != p; q = q->parent) free_nr(q, t->pid_nrs[q->level - 1]);
            return nr;
        }
        t->pid_nrs[p->level - 1] = nr;
        done++;
    }
    for (struct pid_ns *p = ns; p != &init_pid_ns; p = p->parent) p->nr_tasks++;
    t->pid_ns = pidns_get(ns);
    (void)done;
    return 0;
}

void pidns_detach(struct task *t)
{
    struct pid_ns *ns = t->pid_ns;
    if (!ns) return;
    for (struct pid_ns *p = ns; p != &init_pid_ns; p = p->parent) {
        free_nr(p, t->pid_nrs[p->level - 1]);
        p->nr_tasks--;
        if (p->reaper == t) p->reaper = NULL;
    }
    t->pid_ns = NULL;
    pidns_put(ns);
}

void pidns_swap(struct task *a, struct task *b)
{
    int tmp[PIDNS_MAX_LEVEL];
    memcpy(tmp, a->pid_nrs, sizeof tmp);
    memcpy(a->pid_nrs, b->pid_nrs, sizeof tmp);
    memcpy(b->pid_nrs, tmp, sizeof tmp);
    /* threads share the namespace; the reaper is the leader */
    for (struct pid_ns *p = a->pid_ns; p && p != &init_pid_ns; p = p->parent) {
        if (p->reaper == b) p->reaper = a;
        else if (p->reaper == a) p->reaper = b;
    }
}

int task_pid_nr_ns(struct task *t, struct pid_ns *ns)
{
    if (!t) return 0;
    if (ns == &init_pid_ns) return t->tid;
    struct pid_ns *mine = task_pidns(t);
    if (ns->level > mine->level) return 0;
    struct pid_ns *p = mine;
    while (p->level > ns->level) p = p->parent;
    return p == ns ? t->pid_nrs[ns->level - 1] : 0;
}

int task_tgid_nr_ns(struct task *t, struct pid_ns *ns)
{
    if (!t) return 0;
    if (ns == &init_pid_ns) return t->tgid;
    if (t->tid == t->tgid) return task_pid_nr_ns(t, ns);
    struct task *leader = task_by_tid(t->tgid);
    return leader ? task_pid_nr_ns(leader, ns) : 0;
}

int pid_nr_ns_of_global(int pid, struct pid_ns *ns)
{
    if (ns == &init_pid_ns || pid <= 0) return pid;
    struct task *t = task_by_tid(pid);
    return t ? task_pid_nr_ns(t, ns) : 0;
}

int task_pid_vnr(struct task *t) { return task_pid_nr_ns(t, task_pidns(current)); }
int task_tgid_vnr(struct task *t) { return task_tgid_nr_ns(t, task_pidns(current)); }
int pid_vnr_of_global(int pid) { return pid_nr_ns_of_global(pid, task_pidns(current)); }

struct find { struct pid_ns *ns; int nr; struct task *found; };

static void find_one(struct task *t, void *arg)
{
    struct find *f = arg;
    if (f->found || t->state == TASK_DEAD) return;
    if (task_pid_nr_ns(t, f->ns) == f->nr) f->found = t;
}

struct task *task_by_pid_ns(int nr, struct pid_ns *ns)
{
    if (nr <= 0) return NULL;
    if (ns == &init_pid_ns) return task_by_tid(nr);
    struct find f = { ns, nr, NULL };
    for_each_task(find_one, &f);
    return f.found;
}

struct task *task_by_vpid(int nr)
{
    return task_by_pid_ns(nr, task_pidns(current));
}

int pid_global_of_vnr(int nr)
{
    struct pid_ns *ns = task_pidns(current);
    if (ns == &init_pid_ns) return nr;
    struct task *t = task_by_pid_ns(nr, ns);
    return t ? t->tid : -1;
}

/* ---- init of a namespace ---- */

struct task *pidns_reaper_for(struct task *leader)
{
    for (struct pid_ns *p = task_pidns(leader); p != &init_pid_ns; p = p->parent) {
        struct task *r = p->reaper;
        if (r && r != leader && r->state != TASK_DEAD && r->state != TASK_ZOMBIE) return r;
    }
    return NULL;
}


bool pidns_is_child_init(struct task *t)
{
    struct pid_ns *ns = t->group && t->group->leader ? task_pidns(t->group->leader) : task_pidns(t);
    return ns != &init_pid_ns && ns->reaper && t->group && ns->reaper->group == t->group;
}

struct kill_ns { struct pid_ns *ns; struct task *except; };

static void kill_in_ns(struct task *t, void *arg)
{
    struct kill_ns *k = arg;
    if (!t->group || t->group == k->except->group || t->state == TASK_DEAD || t->state == TASK_ZOMBIE) return;
    if (!task_is_leader(t)) return;
    if (!pidns_is_below(task_pidns(t), k->ns)) return;
    send_signal_group(t, SIGKILL, NULL);
}

void pidns_init_exiting(struct task *leader)
{
    struct pid_ns *ns = task_pidns(leader);
    if (ns == &init_pid_ns || ns->reaper != leader) return;
    ns->dying = true;
    struct kill_ns k = { ns, leader };
    for_each_task(kill_in_ns, &k);
}

struct task *get_task_by_vpid(int nr)
{
    if (task_pidns(current) == &init_pid_ns) return get_task_by_tid(nr);
    struct task *t = task_by_vpid(nr);
    return t ? get_task(t) : NULL;
}
