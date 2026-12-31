/*
 * procfs.c: the /proc file system: inodes, directories, lookups, links and
 * the open/read/write path shared by every generated file.
 *
 * See procfs.h for the model.  The files themselves are in proc_pid.c
 * (one process or thread) and proc_sys.c (the whole system).
 *
 * SPDX-License-Identifier: MIT
 */
#include "procfs.h"

#include <kernel/landlock.h>
#include <kernel/nsproxy.h>
#include <kernel/pidns.h>
#include <kernel/userns.h>

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/uaccess.h>
#include <lib/format.h>
#include <lib/string.h>
#include <kernel/procdyn.h>
#include <kernel/sched.h>

/* ---- text buffers ---- */

static bool sb_reserve(struct sbuf *s, size_t extra)
{
    if (s->oom) return false;
    if (s->len + extra + 1 <= s->cap) return true;
    size_t cap = s->cap ? s->cap : 256;
    while (cap < s->len + extra + 1) cap *= 2;
    char *nb = krealloc(s->buf, cap);
    if (!nb) { s->oom = true; return false; }
    s->buf = nb;
    s->cap = cap;
    return true;
}

void sb_printf(struct sbuf *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char small[160];
    int n = vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof small) { sb_put(s, small, (size_t)n); return; }
    if (!sb_reserve(s, (size_t)n)) return;
    va_start(ap, fmt);
    vsnprintf(s->buf + s->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    s->len += (size_t)n;
}

void sb_put(struct sbuf *s, const void *data, size_t n)
{
    if (!sb_reserve(s, n)) return;
    memcpy(s->buf + s->len, data, n);
    s->len += n;
    s->buf[s->len] = 0;
}

/* Pad with spaces so the next text starts at column `col` of the line that
 * began at `line_start` (the maps file lines up its path names this way). */
void sb_pad_to(struct sbuf *s, size_t line_start, size_t col)
{
    while (s->len - line_start < col && !s->oom) sb_put(s, " ", 1);
}

void sb_free(struct sbuf *s)
{
    kfree(s->buf);
    s->buf = NULL;
    s->len = s->cap = 0;
}

/* ---- tasks and their resources ---- */

struct task *pnode_task(const struct pnode *n)
{
    struct task *t = get_task_by_tid(n->tid);
    if (!t) return NULL;
    if (t->tgid != n->pid || t->state == TASK_DEAD) { put_task(t); return NULL; }
    return t;
}

/* ---- pid namespaces ----
 * The first /proc shows the first namespace; /proc mounted from inside a
 * pid namespace has a super of its own (pidns->proc_sb) and shows that
 * namespace: its processes by their numbers there, and nothing else. */

static struct super *proc_sb;

static struct pid_ns *sb_pidns(struct super *sb)
{
    if (!sb || sb == proc_sb) return &init_pid_ns;
    return sb->priv;                    /* NULL once the namespace is gone */
}

static struct super *pidns_sb(struct pid_ns *ns)
{
    return !ns || ns == &init_pid_ns ? proc_sb : ns->proc_sb;
}

void procfs_pidns_gone(struct pid_ns *ns)
{
    if (ns->proc_sb) ns->proc_sb->priv = NULL;
    ns->proc_sb = NULL;
}

static int pid_global_in(struct pid_ns *ns, int nr)
{
    struct task *t = task_by_pid_ns(nr, ns);
    return t ? t->tid : 0;
}

/* A node's namespace comes from its super at each use, so a node of a
 * namespace that is gone sees NULL instead of a freed one. */
static void pnode_fresh(struct inode *ino)
{
    struct pnode *n = ino->priv;
    if (n) n->ns = sb_pidns(ino->sb);
}

/* A task by its number in ns, with a reference. */


static struct task *get_task_in(struct pid_ns *ns, int nr)
{
    if (!ns) return NULL;
    if (ns == &init_pid_ns) return get_task_by_tid(nr);
    struct task *t = task_by_pid_ns(nr, ns);
    return t ? get_task(t) : NULL;
}

struct next_proc { struct pid_ns *ns; int from, best; struct task *leader; };

static void next_proc_one(struct task *t, void *arg)
{
    struct next_proc *p = arg;
    if (p->leader ? t->tgid != p->leader->tgid : !task_is_leader(t)) return;
    if (t->state == TASK_DEAD) return;
    int nr = task_pid_nr_ns(t, p->ns);
    if (nr >= p->from && (p->best < 0 || nr < p->best)) p->best = nr;
}

/* The smallest process number >= from in ns (or thread number of leader's
 * process), -1 if none. */
static int next_in_ns(struct pid_ns *ns, int from, struct task *leader)
{
    if (!ns) return -1;
    if (ns == &init_pid_ns && !leader) return next_process_pid(from);
    struct next_proc p = { ns, from < 1 ? 1 : from, -1, leader };
    for_each_task(next_proc_one, &p);
    return p.best;
}


struct mm *proc_task_mm(struct task *t)
{
    task_lock(t);
    struct mm *mm = t->mm;
    if (mm) mm_get(mm);
    task_unlock(t);
    if (mm || !t->group) return mm;
    /* An exited leader keeps the process directory; the memory is still
     * there while other threads run, so use one of them. */
    struct tgroup *g = proc_task_group(t);
    if (!g) return NULL;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &g->threads) {
        struct task *th = deck_entry(pos, struct task, thread_node);
        task_lock(th);
        mm = th->mm;
        if (mm) mm_get(mm);
        task_unlock(th);
        if (mm) break;
    }
    spin_unlock_irqrestore(&tasklist_lock, f);
    tgroup_put(g);
    return mm;
}

struct files *proc_task_files(struct task *t)
{
    task_lock(t);
    struct files *fs = t->files;
    if (fs) __atomic_add_fetch(&fs->refs, 1, __ATOMIC_RELAXED);
    task_unlock(t);
    return fs;
}

struct fs_ctx *proc_task_fs(struct task *t)
{
    task_lock(t);
    struct fs_ctx *c = t->fs;
    if (c) __atomic_add_fetch(&c->refs, 1, __ATOMIC_RELAXED);
    task_unlock(t);
    return c;
}

struct tgroup *proc_task_group(struct task *t)
{
    task_lock(t);
    struct tgroup *g = t->group;
    if (g) __atomic_add_fetch(&g->refs, 1, __ATOMIC_RELAXED);
    task_unlock(t);
    return g;
}

struct sighand *proc_task_sighand(struct task *t)
{
    task_lock(t);
    struct sighand *h = t->sighand;
    if (h) __atomic_add_fetch(&h->refs, 1, __ATOMIC_RELAXED);
    task_unlock(t);
    return h;
}

void proc_task_name(struct task *t, char out[TASK_NAME_LEN])
{
    task_lock(t);
    memcpy(out, t->name, TASK_NAME_LEN);
    task_unlock(t);
    out[TASK_NAME_LEN - 1] = 0;
}

/* Linux's rule for looking inside another process (ptrace "read" mode):
 * root may; otherwise every one of its user and group ids must be ours. */
bool proc_may_inspect(struct task *t)
{
    struct tgroup *me = current->group;
    if (t->tgid == current->tgid) return true;
    /* Landlock: not a process outside the caller's domain, root or not */
    if (!landlock_may_ptrace(current, t)) return false;
    if (!me || me->cred.euid == 0) return true;
    struct tgroup *g = proc_task_group(t);
    if (!g) return false;            /* kernel threads and the dead */
    const struct cred *a = &me->cred, *b = &g->cred;
    bool ok = a->fsuid == b->uid && a->fsuid == b->euid && a->fsuid == b->suid &&
              a->fsgid == b->gid && a->fsgid == b->egid && a->fsgid == b->sgid;
    tgroup_put(g);
    return ok;
}

struct file *proc_task_fd(struct task *t, int fd, bool *cloexec)
{
    struct files *fs = proc_task_files(t);
    if (!fs) return NULL;
    struct file *f = NULL;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    if (fd >= 0 && fd < fs->count && fs->fd[fd]) {
        f = file_get(fs->fd[fd]);
        if (cloexec) *cloexec = fs->cloexec[fd / 64] & (1ULL << (fd % 64));
    }
    spin_unlock_irqrestore(&fs->lock, fl);
    files_put(fs);
    return f;
}

void proc_describe_file(struct file *f, char *buf, size_t len)
{
    struct inode *ino = f->inode;
    if (f->dentry) {
        int n = vfs_path_of(f->dentry, buf, len);
        if (n < 0) { snprintf(buf, len, "?"); return; }
        if (f->dentry->dead && (size_t)n + 10 < len) strlcpy(buf + n, " (deleted)", len - (size_t)n);
        return;
    }
    const char *type = ino->sb ? ino->sb->type : "";
    const char *memfd = ramfs_memfd_name(ino);
    if (memfd) snprintf(buf, len, "/memfd:%s (deleted)", memfd);
    else if (S_ISFIFO(ino->mode)) snprintf(buf, len, "pipe:[%lu]", ino->ino);
    else if (S_ISSOCK(ino->mode)) snprintf(buf, len, "socket:[%lu]", ino->ino);
    else snprintf(buf, len, "anon_inode:[%s]", *type ? type : "unknown");
}

uint64_t proc_ticks_to_clock(uint64_t ticks) { return ticks * USER_HZ / HZ; }
uint64_t proc_ns_to_clock(uint64_t ns) { return ns / (NSEC_PER_SEC / USER_HZ); }

/* ---- inodes ---- */

static const struct inode_ops dir_iops, link_iops, magic_iops, file_iops;
static const struct file_ops dir_fops, file_fops;

static uint64_t pnode_ino(const struct pnode *n)
{
    if (n->type == PN_FIXED) return 1 + (uint64_t)n->idx;
    return ((uint64_t)n->tid << 32) | ((uint64_t)n->type << 28) | ((uint64_t)n->in_task << 27) |
           ((uint64_t)(n->idx & 0x7ff) << 16) | (uint64_t)(n->fd & 0xffff);
}

static struct inode *proc_inode(const struct pnode *n, uint32_t mode, const struct inode_ops *iops,
                                const struct file_ops *fops)
{
    struct super *sb = pidns_sb(n->ns);
    if (!sb) return NULL;
    struct inode *ino = inode_new(sb, mode);
    if (!ino) return NULL;
    struct pnode *p = kmalloc(sizeof *p);
    if (!p) { ino->nlink = 0; inode_put(ino); return NULL; }
    *p = *n;
    ino->priv = p;
    ino->ino = pnode_ino(n);
    ino->iops = iops;
    ino->fops = fops;
    ino->nlink = S_ISDIR(mode) ? 2 : 1;
    struct timespec_k now;
    clock_realtime(&now);
    ino->atime = ino->mtime = ino->ctime = now.sec;
    return ino;
}

static void proc_evict(struct inode *ino)
{
    kfree(ino->priv);
    ino->priv = NULL;
}

static const struct super_ops proc_sops = { .evict = proc_evict };

/* Owner of a process's files: its effective ids, as on Linux. */
static void own_by_process(struct inode *ino, struct task *t)
{
    struct tgroup *g = proc_task_group(t);
    if (g) {
        ino->uid = g->cred.euid;
        ino->gid = g->cred.egid;
        tgroup_put(g);
    }
}

static uint32_t fixed_mode(const struct proc_fixed_entry *e)
{
    switch (e->kind) {
    case FK_DIR: return S_IFDIR | e->perm;
    case FK_FILE: return S_IFREG | e->perm;
    default: return S_IFLNK | 0777;
    }
}

static struct inode *fixed_inode(int idx, struct pid_ns *ns)
{
    const struct proc_fixed_entry *e = &proc_fixed[idx];
    struct pnode n = { .type = PN_FIXED, .idx = idx, .ns = ns };
    switch (e->kind) {
    case FK_DIR: return proc_inode(&n, fixed_mode(e), &dir_iops, &dir_fops);
    case FK_FILE: return proc_inode(&n, fixed_mode(e), &file_iops, &file_fops);
    default: return proc_inode(&n, fixed_mode(e), &link_iops, NULL);
    }
}

static uint32_t pid_entry_mode(const struct proc_pid_entry *e)
{
    switch (e->kind) {
    case PK_FILE: return S_IFREG | e->perm;
    case PK_LINK: return S_IFLNK | e->perm;
    default: return S_IFDIR | e->perm;
    }
}

static struct inode *pid_entry_inode(const struct pnode *dir, int idx, struct task *t)
{
    const struct proc_pid_entry *e = &proc_pid_entries[idx];
    struct pnode n = *dir;
    n.type = PN_PID_ENTRY;
    n.idx = idx;
    struct inode *ino;
    switch (e->kind) {
    case PK_FILE: ino = proc_inode(&n, pid_entry_mode(e), &file_iops, &file_fops); break;
    case PK_LINK: ino = proc_inode(&n, pid_entry_mode(e), &magic_iops, NULL); break;
    default: ino = proc_inode(&n, pid_entry_mode(e), &dir_iops, &dir_fops); break;
    }
    if (ino) own_by_process(ino, t);
    return ino;
}

static struct inode *process_dir_inode(int pid, int tid, bool in_task, struct task *t, struct pid_ns *ns)
{
    struct pnode n = { .type = in_task ? PN_TID_DIR : PN_PID_DIR, .pid = pid, .tid = tid,
                       .in_task = in_task, .ns = ns };
    struct inode *ino = proc_inode(&n, S_IFDIR | 0555, &dir_iops, &dir_fops);
    if (ino) own_by_process(ino, t);
    return ino;
}

/* "123" -> 123; anything else (leading zeros, signs, junk) -> -1. */
static int parse_number(const char *s)
{
    if (!*s || (s[0] == '0' && s[1]) || strlen(s) > 9) return -1;
    int v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
    }
    return v;
}


/* ---- entries added at run time (procdyn.h) ----
 *
 * A small table: an entry's id is its index.  A show runs without the
 * table's lock, counted in users; removal marks the entry gone (lookups
 * and listings stop seeing it at once) and waits for running shows, so the
 * owner may free ctx when proc_dyn_remove returns.  Children of a removed
 * directory go with it. */

struct dyn_entry {
    bool used, gone;
    bool dir;
    int parent;
    int users;
    uint32_t perm;
    proc_dyn_show_fn show;
    void *ctx;
    char name[64];
};
static struct dyn_entry dyn[PROC_DYN_MAX];
static spinlock_t dyn_lock = SPINLOCK_INIT("procdyn");

static bool dyn_live(int i) { return i >= 0 && i < PROC_DYN_MAX && dyn[i].used && !dyn[i].gone; }

int proc_dyn_add(int parent, const char *name, bool dir, uint32_t perm, proc_dyn_show_fn show, void *ctx)
{
    if (!name || !*name || strchr(name, '/') || strlen(name) >= sizeof dyn[0].name) return -EINVAL;
    if (!dir && !show) return -EINVAL;
    int id = -ENOSPC;
    spin_lock(&dyn_lock);
    if (parent != PROC_DYN_ROOT && !(dyn_live(parent) && dyn[parent].dir)) { id = -ENOENT; goto out; }
    for (int i = 0; i < PROC_DYN_MAX; i++)
        if (dyn_live(i) && dyn[i].parent == parent && !strcmp(dyn[i].name, name)) { id = -EEXIST; goto out; }
    if (parent == PROC_DYN_ROOT)
        for (int i = 1; i < proc_fixed_count; i++)
            if (proc_fixed[i].parent == 0 && !strcmp(proc_fixed[i].name, name)) { id = -EEXIST; goto out; }
    for (int i = 0; i < PROC_DYN_MAX; i++)
        if (!dyn[i].used) {
            dyn[i] = (struct dyn_entry){ .used = true, .dir = dir, .parent = parent,
                                         .perm = perm & 0777, .show = show, .ctx = ctx };
            strlcpy(dyn[i].name, name, sizeof dyn[i].name);
            id = i;
            break;
        }
out:
    spin_unlock(&dyn_lock);
    return id;
}

static void dyn_mark_gone(int id)
{
    dyn[id].gone = true;
    for (int i = 0; i < PROC_DYN_MAX; i++)
        if (dyn[i].used && !dyn[i].gone && dyn[i].parent == id) dyn_mark_gone(i);
}

void proc_dyn_remove(int id)
{
    if (id < 0 || id >= PROC_DYN_MAX) return;
    spin_lock(&dyn_lock);
    if (dyn_live(id)) dyn_mark_gone(id);
    spin_unlock(&dyn_lock);
    /* Wait for shows still running, then free the slots. */
    for (;;) {
        bool busy = false;
        spin_lock(&dyn_lock);
        for (int i = 0; i < PROC_DYN_MAX; i++)
            if (dyn[i].used && dyn[i].gone) {
                if (dyn[i].users) busy = true;
                else dyn[i].used = false;
            }
        spin_unlock(&dyn_lock);
        if (!busy) break;
        msleep(1);
    }
}

static struct inode *dyn_inode(int i, struct pid_ns *ns)
{
    struct pnode n = { .type = PN_DYN, .idx = i, .ns = ns };
    if (dyn[i].dir) return proc_inode(&n, S_IFDIR | (dyn[i].perm ? dyn[i].perm : 0555), &dir_iops, &dir_fops);
    return proc_inode(&n, S_IFREG | (dyn[i].perm & 0444), &file_iops, &file_fops);
}

/* NULL (and *err untouched) when parent has no such child. */
static struct inode *lookup_dyn(int parent, const char *name, int *err, struct pid_ns *ns)
{
    if (!ns) return NULL;
    spin_lock(&dyn_lock);
    int found = -1;
    for (int i = 0; i < PROC_DYN_MAX; i++)
        if (dyn_live(i) && dyn[i].parent == parent && !strcmp(dyn[i].name, name)) { found = i; break; }
    spin_unlock(&dyn_lock);
    if (found < 0) return NULL;
    struct inode *ino = dyn_inode(found, ns);
    if (!ino) *err = -ENOMEM;
    return ino;
}

/* The child of parent at or after slot *i: its name and inode number. */
static bool next_dyn(int parent, int *i, char name[64], uint64_t *ino, uint8_t *dtype)
{
    bool ok = false;
    spin_lock(&dyn_lock);
    for (; *i < PROC_DYN_MAX; (*i)++)
        if (dyn_live(*i) && dyn[*i].parent == parent) {
            strlcpy(name, dyn[*i].name, 64);
            struct pnode n = { .type = PN_DYN, .idx = *i };
            *ino = pnode_ino(&n);
            *dtype = dyn[*i].dir ? DT_DIR : DT_REG;
            ok = true;
            break;
        }
    spin_unlock(&dyn_lock);
    return ok;
}

static void dyn_put(void *out, const void *data, size_t n) { sb_put(out, data, n); }

static int dyn_show(struct pctx *c, struct sbuf *s)
{
    int i = c->n->idx;
    spin_lock(&dyn_lock);
    if (!dyn_live(i) || dyn[i].dir) { spin_unlock(&dyn_lock); return -ENOENT; }
    dyn[i].users++;
    proc_dyn_show_fn show = dyn[i].show;
    void *ctx = dyn[i].ctx;
    spin_unlock(&dyn_lock);
    int r = show(ctx, dyn_put, s);
    spin_lock(&dyn_lock);
    dyn[i].users--;
    spin_unlock(&dyn_lock);
    return r;
}
/* ---- lookup ---- */

static struct inode *lookup_fixed(int dir_idx, const char *name, int *err, struct pid_ns *ns)
{
    if (!ns) return NULL;                       /* its pid namespace is gone */
    for (int i = 1; i < proc_fixed_count; i++)
        if (proc_fixed[i].parent == dir_idx && !strcmp(proc_fixed[i].name, name)) {
            struct inode *ino = fixed_inode(i, ns);
            if (!ino) *err = -ENOMEM;
            return ino;
        }
    if (dir_idx != 0) return NULL;
    struct inode *d = lookup_dyn(PROC_DYN_ROOT, name, err, ns);
    if (d || *err != -ENOENT) return d;
    /* /proc/<pid>: any thread's id works, as on Linux, though only process
     * ids are listed.  The number is the namespace's. */
    int nr = parse_number(name);
    if (nr <= 0) return NULL;
    struct task *t = get_task_in(ns, nr);
    if (!t) return NULL;
    int tid = t->tid;
    struct inode *ino = NULL;
    if (t->tgid > 0 && t->state != TASK_DEAD) {
        ino = process_dir_inode(t->tgid, tid, false, t, ns);
        if (ino) ((struct pnode *)ino->priv)->pid = t->tgid;
        if (!ino) *err = -ENOMEM;
    }
    put_task(t);
    return ino;
}

static struct inode *lookup_process(const struct pnode *dn, const char *name, int *err)
{
    struct task *t = pnode_task(dn);
    if (!t) { *err = -ENOENT; return NULL; }
    struct inode *ino = NULL;
    for (int i = 0; i < proc_pid_entry_count; i++) {
        const struct proc_pid_entry *e = &proc_pid_entries[i];
        if (dn->in_task && (e->flags & PE_PID_ONLY)) continue;
        if (strcmp(e->name, name)) continue;
        ino = pid_entry_inode(dn, i, t);
        if (!ino) *err = -ENOMEM;
        break;
    }
    put_task(t);
    return ino;
}

static bool thread_in_group(struct task *leader, int nr, struct pid_ns *ns, struct task **out)
{
    struct task *th = get_task_in(ns, nr);
    if (!th) return false;
    if (th->tgid != leader->tgid || th->state == TASK_DEAD) { put_task(th); return false; }
    *out = th;
    return true;
}

/* ns/<name>: links to the namespaces (nsfs inodes) */
static int ns_index(const char *name)
{
    if (!strcmp(name, "pid_for_children")) return NS_PID_CHILDREN;
    for (int i = 0; i < NS_NTYPES; i++)
        if (i != NS_PID_CHILDREN && i != NS_TIME && i != NS_TIME_CHILDREN && !strcmp(name, ns_type_name(i)))
            return i;
    return -1;
}

static struct inode *lookup_in_entry(const struct pnode *dn, const char *name, int *err)
{
    const struct proc_pid_entry *e = &proc_pid_entries[dn->idx];
    if (e->kind == PK_NS_DIR) {
        int i = ns_index(name);
        if (i < 0) return NULL;
        struct task *t = pnode_task(dn);
        if (!t) { *err = -ENOENT; return NULL; }
        struct pnode n = *dn;
        n.type = PN_NS_LINK;
        n.fd = i;
        struct inode *ino = proc_inode(&n, S_IFLNK | 0777, &magic_iops, NULL);
        if (ino) own_by_process(ino, t);
        else *err = -ENOMEM;
        put_task(t);
        return ino;
    }
    int num = parse_number(name);
    if (num < 0) return NULL;
    struct task *t = pnode_task(dn);
    if (!t) { *err = -ENOENT; return NULL; }
    struct inode *ino = NULL;
    if (e->kind == PK_TASK_DIR) {
        struct task *th;
        if (thread_in_group(t, num, dn->ns, &th)) {
            ino = process_dir_inode(dn->pid, th->tid, true, th, dn->ns);
            put_task(th);
            if (!ino) *err = -ENOMEM;
        }
    } else if (e->kind == PK_FD_DIR || e->kind == PK_FDINFO_DIR) {
        if (!proc_may_inspect(t)) {
            *err = -EACCES;
        } else {
            struct file *f = proc_task_fd(t, num, NULL);
            if (f) {
                struct pnode n = *dn;
                n.type = e->kind == PK_FD_DIR ? PN_FD_LINK : PN_FDINFO;
                n.fd = num;
                n.idx = dn->idx;
                if (e->kind == PK_FD_DIR) {
                    /* The link's permissions say how the file is open. */
                    uint32_t acc = f->flags & O_ACCMODE, perm = 0;
                    if (acc != O_WRONLY) perm |= 0500;
                    if (acc != O_RDONLY) perm |= 0200;
                    ino = proc_inode(&n, S_IFLNK | perm, &magic_iops, NULL);
                } else {
                    ino = proc_inode(&n, S_IFREG | 0400, NULL, &file_fops);
                }
                if (ino) own_by_process(ino, t);
                else *err = -ENOMEM;
                file_put(f);
            }
        }
    }
    put_task(t);
    return ino;
}

static struct inode *proc_lookup(struct inode *dir, const char *name, int *err)
{
    pnode_fresh(dir);
    const struct pnode *dn = dir->priv;
    *err = -ENOENT;
    switch (dn->type) {
    case PN_FIXED: return lookup_fixed(dn->idx, name, err, dn->ns);
    case PN_DYN: return lookup_dyn(dn->idx, name, err, dn->ns);

    case PN_PID_DIR:
    case PN_TID_DIR: return lookup_process(dn, name, err);
    case PN_PID_ENTRY: return lookup_in_entry(dn, name, err);
    default: return NULL;
    }
}

/* ---- directory listings ----
 *
 * f->pos: 0 ".", 1 "..", then 2 + i for the i-th fixed entry; numbered
 * entries (processes, threads, descriptors) continue at NUM_BASE + number,
 * so a listing resumes correctly when entries appear or vanish meanwhile.
 */

#define NUM_BASE 0x100000ULL
#define POS_END  (NUM_BASE + (1ULL << 31))     /* listing finished */

struct emit { uint8_t *out; uint64_t used, len; };

static bool emit(struct emit *e, uint64_t ino, uint64_t next, uint8_t type, const char *name)
{
    size_t n = dirent_emit(e->out + e->used, e->len - e->used, ino, (int64_t)next, type, name);
    if (!n) return false;
    e->used += n;
    return true;
}

static uint8_t fixed_dtype(const struct proc_fixed_entry *e)
{
    return e->kind == FK_DIR ? DT_DIR : e->kind == FK_FILE ? DT_REG : DT_LNK;
}

/* Smallest open descriptor >= from, or -1. */
static int next_fd(struct task *t, int from)
{
    struct files *fs = proc_task_files(t);
    if (!fs) return -1;
    int found = -1;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    for (int i = from < 0 ? 0 : from; i < fs->count; i++)
        if (fs->fd[i]) { found = i; break; }
    spin_unlock_irqrestore(&fs->lock, fl);
    files_put(fs);
    return found;
}

static int64_t proc_getdents(struct file *f, void *buf, uint64_t len)
{
    struct inode *dir = f->inode;
    pnode_fresh(dir);
    const struct pnode *dn = dir->priv;
    struct emit e = { buf, 0, len };
    char name[64];

    if (f->pos == 0) {
        if (!emit(&e, dir->ino, 1, DT_DIR, ".")) return 0;
        f->pos = 1;
    }
    if (f->pos == 1) {
        if (!emit(&e, dir->ino, 2, DT_DIR, "..")) return (int64_t)e.used;
        f->pos = 2;
    }

    if (dn->type == PN_FIXED) {
        while (f->pos < NUM_BASE && f->pos - 2 < (uint64_t)proc_fixed_count) {
            int i = (int)(f->pos - 2);
            const struct proc_fixed_entry *fe = &proc_fixed[i];
            if (i > 0 && fe->parent == dn->idx) {
                struct pnode n = { .type = PN_FIXED, .idx = i };
                if (!emit(&e, pnode_ino(&n), f->pos + 1, fixed_dtype(fe), fe->name)) return (int64_t)e.used;
            }
            f->pos++;
        }
        if (dn->idx != 0) return (int64_t)e.used;
        /* then the entries added at run time, at 2 + proc_fixed_count + slot */
        uint64_t dbase = 2 + (uint64_t)proc_fixed_count;
        if (f->pos < dbase) f->pos = dbase;
        while (f->pos < dbase + PROC_DYN_MAX) {
            int i = (int)(f->pos - dbase);
            uint64_t dino;
            uint8_t dt;
            if (!next_dyn(PROC_DYN_ROOT, &i, name, &dino, &dt)) { f->pos = dbase + PROC_DYN_MAX; break; }
            if (!emit(&e, dino, dbase + (uint64_t)i + 1, dt, name)) { f->pos = dbase + (uint64_t)i; return (int64_t)e.used; }
            f->pos = dbase + (uint64_t)i + 1;
        }
        if (f->pos < NUM_BASE) f->pos = NUM_BASE;
        while (f->pos < POS_END) {
            int pid = next_in_ns(dn->ns, (int)(f->pos - NUM_BASE), NULL);
            if (pid < 0) { f->pos = POS_END; break; }
            int gpid = dn->ns == &init_pid_ns ? pid : pid_global_in(dn->ns, pid);
            struct pnode n = { .type = PN_PID_DIR, .pid = gpid, .tid = gpid, .ns = dn->ns };
            snprintf(name, sizeof name, "%d", pid);
            if (!emit(&e, pnode_ino(&n), NUM_BASE + (uint64_t)pid + 1, DT_DIR, name)) break;
            f->pos = NUM_BASE + (uint64_t)pid + 1;
        }
        return (int64_t)e.used;
    }

    if (dn->type == PN_DYN) {
        while (f->pos < 2 + PROC_DYN_MAX) {
            int i = (int)(f->pos - 2);
            uint64_t dino;
            uint8_t dt;
            if (!next_dyn(dn->idx, &i, name, &dino, &dt)) { f->pos = 2 + PROC_DYN_MAX; break; }
            if (!emit(&e, dino, 3 + (uint64_t)i, dt, name)) { f->pos = 2 + (uint64_t)i; break; }
            f->pos = 3 + (uint64_t)i;
        }
        return (int64_t)e.used;
    }

    struct task *t = pnode_task(dn);
    if (!t) return -ENOENT;
    if (dn->type == PN_PID_DIR || dn->type == PN_TID_DIR) {
        while (f->pos - 2 < (uint64_t)proc_pid_entry_count) {
            int i = (int)(f->pos - 2);
            const struct proc_pid_entry *pe = &proc_pid_entries[i];
            if (!(dn->in_task && (pe->flags & PE_PID_ONLY))) {
                struct pnode n = *dn;
                n.type = PN_PID_ENTRY;
                n.idx = i;
                uint8_t type = pe->kind == PK_FILE ? DT_REG : pe->kind == PK_LINK ? DT_LNK : DT_DIR;
                if (!emit(&e, pnode_ino(&n), f->pos + 1, type, pe->name)) break;
            }
            f->pos++;
        }
    } else if (dn->type == PN_PID_ENTRY && proc_pid_entries[dn->idx].kind == PK_NS_DIR) {
        while (f->pos - 2 < NS_NTYPES) {
            int i = (int)(f->pos - 2);
            if (i != NS_TIME && i != NS_TIME_CHILDREN) {
                struct pnode n = *dn;
                n.type = PN_NS_LINK;
                n.fd = i;
                const char *nm = i == NS_PID_CHILDREN ? "pid_for_children" : ns_type_name(i);
                if (!emit(&e, pnode_ino(&n), f->pos + 1, DT_LNK, nm)) break;
            }
            f->pos++;
        }
    } else if (dn->type == PN_PID_ENTRY) {
        const struct proc_pid_entry *pe = &proc_pid_entries[dn->idx];
        if (f->pos < NUM_BASE) f->pos = NUM_BASE;
        bool fds = pe->kind == PK_FD_DIR || pe->kind == PK_FDINFO_DIR;
        if (fds && !proc_may_inspect(t)) { put_task(t); return -EACCES; }
        while (f->pos < POS_END) {
            int from = (int)(f->pos - NUM_BASE);
            int num = fds ? next_fd(t, from) : next_in_ns(dn->ns, from, t);

            if (num < 0) { f->pos = POS_END; break; }
            struct pnode n = *dn;
            if (pe->kind == PK_TASK_DIR) {
                struct task *th = get_task_in(dn->ns, num);
                n.type = PN_TID_DIR;
                n.tid = th ? th->tid : 0;
                n.in_task = true;
                if (th) put_task(th);
            }

            else { n.type = pe->kind == PK_FD_DIR ? PN_FD_LINK : PN_FDINFO; n.fd = num; }
            uint8_t type = pe->kind == PK_TASK_DIR ? DT_DIR : pe->kind == PK_FD_DIR ? DT_LNK : DT_REG;
            snprintf(name, sizeof name, "%d", num);
            if (!emit(&e, pnode_ino(&n), NUM_BASE + (uint64_t)num + 1, type, name)) break;
            f->pos = NUM_BASE + (uint64_t)num + 1;
        }
    }
    put_task(t);
    return (int64_t)e.used;
}

/* ---- links ---- */

static int64_t fixed_readlink(struct inode *ino, char *buf, uint64_t len)
{
    pnode_fresh(ino);
    const struct pnode *n = ino->priv;
    const struct proc_fixed_entry *e = &proc_fixed[n->idx];
    char tmp[64];
    switch (e->kind) {
    case FK_SELF:
    case FK_THREAD_SELF: {
        /* our numbers in the namespace this /proc shows; none outside it */
        int pid = n->ns ? task_tgid_nr_ns(current, n->ns) : 0;
        int tid = n->ns ? task_pid_nr_ns(current, n->ns) : 0;
        if (current->tgid <= 0 || pid <= 0) return -ENOENT;     /* kernel threads have no self */
        if (e->kind == FK_SELF) snprintf(tmp, sizeof tmp, "%d", pid);
        else snprintf(tmp, sizeof tmp, "%d/task/%d", pid, tid);
        break;
    }

    default:
        strlcpy(tmp, e->link ? e->link : "", sizeof tmp);
    }
    size_t n2 = strlen(tmp);
    if (n2 > len) n2 = len;
    memcpy(buf, tmp, n2);
    return (int64_t)n2;
}

/* What a magic link stands for: a dentry (with a reference) or a file. */
static int magic_target(const struct pnode *n, struct dentry **d, struct file **file)
{
    *d = NULL;
    *file = NULL;
    struct task *t = pnode_task(n);
    if (!t) return -ENOENT;
    int r = 0;
    if (!proc_may_inspect(t)) { put_task(t); return -EACCES; }
    if (n->type == PN_FD_LINK) {
        *file = proc_task_fd(t, n->fd, NULL);
        if (!*file) r = -ENOENT;
    } else {
        enum pid_link which = proc_pid_entries[n->idx].link;
        if (which == PL_EXE) {
            struct mm *mm = proc_task_mm(t);
            if (mm && mm->exe_file) *file = file_get(mm->exe_file);
            if (mm) mm_put(mm);
            if (!*file) r = -ENOENT;
        } else {
            struct fs_ctx *c = proc_task_fs(t);
            if (c) {
                *d = fs_ctx_dir(c, which == PL_ROOT);
                fs_ctx_put(c);
            } else {
                r = -ENOENT;
            }
        }
    }
    put_task(t);
    return r;
}

static int64_t magic_readlink(struct inode *ino, char *buf, uint64_t len)
{
    pnode_fresh(ino);
    const struct pnode *pn = ino->priv;
    if (pn->type == PN_NS_LINK) {
        struct task *t = pnode_task(pn);
        if (!t) return -ENOENT;
        if (!proc_may_inspect(t)) { put_task(t); return -EACCES; }
        char tmp[48];
        int n = ns_describe(t, (enum ns_type)pn->fd, tmp, sizeof tmp);
        put_task(t);
        if (n < 0) return n;
        if ((uint64_t)n > len) n = (int)len;
        memcpy(buf, tmp, (size_t)n);
        return n;
    }
    struct dentry *d;
    struct file *f;
    pnode_fresh(ino);
    int r = magic_target(ino->priv, &d, &f);
    if (r) return r;
    char *tmp = kmalloc(PATH_MAX);
    if (!tmp) { dput(d); file_put(f); return -ENOMEM; }
    if (f) {
        proc_describe_file(f, tmp, PATH_MAX);
    } else {
        int n = vfs_path_of(d, tmp, PATH_MAX);
        if (n < 0) strlcpy(tmp, "?", PATH_MAX);
    }
    size_t n = strlen(tmp);
    if (n > len) n = len;
    memcpy(buf, tmp, n);
    kfree(tmp);
    dput(d);
    file_put(f);
    return (int64_t)n;
}

/* Following /proc/<pid>/fd/N reaches the open file itself, even when it
 * has no name any more (deleted) or never had one (a pipe). */
static struct dentry *magic_get_link(struct inode *ino, struct dentry *self, int *err)
{
    pnode_fresh(ino);
    const struct pnode *pn = ino->priv;
    if (pn->type == PN_NS_LINK) {
        /* the namespace itself, as an nsfs file (setns takes it) */
        struct task *t = pnode_task(pn);
        if (!t) { *err = -ENOENT; return NULL; }
        if (!proc_may_inspect(t)) { put_task(t); *err = -EACCES; return NULL; }
        char name[48];
        ns_describe(t, (enum ns_type)pn->fd, name, sizeof name);
        struct inode *ni = ns_inode(t, (enum ns_type)pn->fd, err);
        put_task(t);
        if (!ni) return NULL;
        struct dentry *nd = d_alloc_transient(self->parent, name, ni);
        if (!nd) { inode_put(ni); *err = -ENOMEM; }
        return nd;
    }
    struct dentry *d;

    struct file *f;
    pnode_fresh(ino);
    int r = magic_target(ino->priv, &d, &f);
    if (r) { *err = r; return NULL; }
    if (d) return d;
    if (f->dentry) {
        d = dget(f->dentry);
    } else {
        char name[48];
        proc_describe_file(f, name, sizeof name);
        d = d_alloc_transient(self->parent, name, inode_get(f->inode));
        if (!d) { inode_put(f->inode); *err = -ENOMEM; }
    }
    file_put(f);
    return d;
}

static const struct inode_ops dir_iops = { .lookup = proc_lookup };
static const struct inode_ops link_iops = { .readlink = fixed_readlink };
static const struct inode_ops magic_iops = { .readlink = magic_readlink, .get_link = magic_get_link };
/* Truncating a file here does nothing and succeeds, as on Linux:
 * pam_loginuid writes /proc/self/loginuid after lseek and ftruncate. */
static int file_truncate(struct inode *ino, uint64_t size)
{
    (void)ino, (void)size;
    return 0;
}
static const struct inode_ops file_iops = { .truncate = file_truncate };
/* fd/ and fdinfo/ of another process: only for those who may look inside. */
static int dir_open(struct inode *ino, struct file *f)
{
    (void)f;
    pnode_fresh(ino);
    const struct pnode *n = ino->priv;
    if (n->type != PN_PID_ENTRY) return 0;
    if (!(proc_pid_entries[n->idx].flags & PE_PRIVATE)) return 0;
    struct task *t = pnode_task(n);
    if (!t) return -ENOENT;
    int r = proc_may_inspect(t) ? 0 : -EACCES;
    put_task(t);
    return r;
}

static const struct file_ops dir_fops = { .open = dir_open, .getdents = proc_getdents };

/* ---- generated files ---- */

struct pfile {
    struct sbuf text;
};

static void file_methods(const struct pnode *n, proc_show_fn *show, proc_write_fn *write, int *flags)
{
    *show = NULL;
    *write = NULL;
    *flags = 0;
    if (n->type == PN_FIXED) {
        *show = proc_fixed[n->idx].show;
        *write = proc_fixed[n->idx].write;
    } else if (n->type == PN_PID_ENTRY) {
        const struct proc_pid_entry *e = &proc_pid_entries[n->idx];
        *show = e->show;
        *write = e->write;
        *flags = e->flags;
    } else if (n->type == PN_DYN) {
        *show = dyn_show;
    } else if (n->type == PN_FDINFO) {
        extern int proc_show_fdinfo(struct pctx *c, struct sbuf *s);
        *show = proc_show_fdinfo;
        *flags = PE_PRIVATE;
    }
}

static int pf_open(struct inode *ino, struct file *f)
{
    pnode_fresh(ino);
    const struct pnode *n = ino->priv;
    proc_show_fn show;
    proc_write_fn write;
    int flags;
    file_methods(n, &show, &write, &flags);
    uint32_t acc = f->flags & O_ACCMODE;
    if (acc != O_RDONLY && !write) return -EACCES;
    if (acc != O_WRONLY && !show) return -EACCES;

    struct pctx c = { .n = n, .ns = n->ns };
    if (!c.ns) return -ESRCH;                   /* its pid namespace is gone */
    if (n->type != PN_FIXED && n->type != PN_DYN) {
        c.t = pnode_task(n);
        if (!c.t) return -ESRCH;
        if ((flags & PE_PRIVATE) && !proc_may_inspect(c.t)) { put_task(c.t); return -EACCES; }
    }
    struct pfile *pf = kzalloc(sizeof *pf);
    if (!pf) { if (c.t) put_task(c.t); return -ENOMEM; }
    int r = 0;
    if (acc != O_WRONLY) {
        r = show(&c, &pf->text);
        if (!r && pf->text.oom) r = -ENOMEM;
    }
    if (c.t) put_task(c.t);
    if (r) { sb_free(&pf->text); kfree(pf); return r; }
    f->priv = pf;
    return 0;
}

static int pf_release(struct inode *ino, struct file *f)
{
    struct pfile *pf = f->priv;
    if (pf) { sb_free(&pf->text); kfree(pf); }
    return 0;
}

static int64_t pf_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct pfile *pf = f->priv;
    if (!pf || *pos >= pf->text.len) return 0;
    uint64_t n = MIN(len, pf->text.len - *pos);
    int r = vfs_copy_out(buf, pf->text.buf + *pos, n, user);
    if (r) return r;
    *pos += n;
    return (int64_t)n;
}

static int64_t pf_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    pnode_fresh(f->inode);
    const struct pnode *n = f->inode->priv;
    proc_show_fn show;
    proc_write_fn write;
    int flags;
    file_methods(n, &show, &write, &flags);
    if (!write) return -EINVAL;
    if (len > 4096) len = 4096;           /* every writable file takes a short value */
    char *k = kmalloc(len + 1);
    if (!k) return -ENOMEM;
    int r = vfs_copy_in(k, buf, len, user);
    if (r) { kfree(k); return r; }
    k[len] = 0;
    struct pctx c = { .n = n, .ns = n->ns };
    if (!c.ns || (n->type != PN_FIXED && !(c.t = pnode_task(n)))) { kfree(k); return -ESRCH; }
    int64_t w = write(&c, k, len);
    if (c.t) put_task(c.t);
    kfree(k);
    if (w > 0) *pos += (uint64_t)w;
    return w;
}

static int64_t pf_lseek(struct file *f, int64_t off, int whence)
{
    struct pfile *pf = f->priv;
    int64_t base;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = (int64_t)f->pos; break;
    case SEEK_END: base = pf ? (int64_t)pf->text.len : 0; break;
    default: return -EINVAL;
    }
    if (base + off < 0) return -EINVAL;
    mutex_lock(&f->pos_lock);
    f->pos = (uint64_t)(base + off);
    mutex_unlock(&f->pos_lock);
    return (int64_t)f->pos;
}

static const struct file_ops file_fops = {
    .open = pf_open,
    .release = pf_release,
    .read = pf_read,
    .write = pf_write,
    .lseek = pf_lseek,
};

/* ---- mounting ---- */

/* /proc shows the pid namespace of the process that mounts it (as on
 * Linux); every mount from the same namespace shows the same tree. */
static int proc_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    struct pid_ns *ns = current && current->group ? task_pidns(current) : &init_pid_ns;
    struct super *have = pidns_sb(ns);
    if (!have) {
        struct super *sb = super_new("proc");
        if (!sb) return -ENOMEM;
        sb->ops = &proc_sops;
        sb->no_dcache = true;
        sb->free_unused = true;
        if (ns == &init_pid_ns) proc_sb = sb;
        else { ns->proc_sb = sb; sb->priv = ns; }
        sb->root = fixed_inode(0, ns);
        if (!sb->root) {
            if (ns == &init_pid_ns) proc_sb = NULL;
            else ns->proc_sb = NULL;
            kfree(sb);
            return -ENOMEM;
        }
        have = sb;
    }
    *out = have;
    return 0;
}


static struct fs_type proc_type = { .name = "proc", .mount = proc_mount };

void procfs_init(void)
{
    fs_register(&proc_type);
    int r = vfs_mkdir_at(vfs_root(), "/proc", 0555);
    if (r && r != -EEXIST) { printk("proc: mkdir /proc: %d\n", r); return; }
    r = vfs_mount("proc", "/proc", "proc", 0, NULL);
    if (r) { printk("proc: mount: %d\n", r); return; }
    static const char *const links[][2] = {
        { "/proc/self/fd", "/dev/fd" },
        { "/proc/self/fd/0", "/dev/stdin" },
        { "/proc/self/fd/1", "/dev/stdout" },
        { "/proc/self/fd/2", "/dev/stderr" },
    };
    for (size_t i = 0; i < sizeof links / sizeof links[0]; i++) {
        r = vfs_symlink_at(vfs_root(), links[i][0], links[i][1]);
        if (r && r != -EEXIST) printk("proc: %s: %d\n", links[i][1], r);
    }
}
