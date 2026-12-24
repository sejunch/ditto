/*
 * nsproxy.c: namespaces: clone, unshare, setns and /proc/PID/ns.
 *
 * The rules are Linux's (kernel/nsproxy.c, kernel/fork.c):
 *
 *   - A new user namespace comes first (it is made from the caller's
 *     credentials), and the other new namespaces belong to it.  Making any
 *     other namespace takes CAP_SYS_ADMIN in the user namespace that will
 *     own it, which a process has right after making that user namespace.
 *   - CLONE_NEWUSER cannot go with CLONE_THREAD or CLONE_FS, CLONE_NEWNS not
 *     with CLONE_FS, CLONE_NEWPID not with CLONE_THREAD; a chrooted process
 *     may not make a user namespace.  unshare(CLONE_NEWUSER) needs a
 *     process of one thread, and CLONE_NEWNS a working directory and root
 *     of its own.
 *   - unshare(CLONE_NEWPID) does not move the caller: its next child is the
 *     new namespace's init.  It can be done once until that child exists.
 *   - setns takes a /proc/PID/ns/<name> file and needs CAP_SYS_ADMIN over
 *     the namespace's owner as well as in the caller's own user namespace
 *     (mount namespaces: also CAP_SYS_CHROOT; user namespaces: one thread,
 *     a file system context of its own, and not the caller's own).
 *
 * The time namespace (CLONE_NEWTIME) is not offered: unshare refuses it
 * with EINVAL, as a kernel without it does, and there is no
 * /proc/PID/ns/time.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/nsproxy.h>
#include <kernel/anon.h>
#include <kernel/errno.h>
#include <kernel/net.h>
#include <kernel/pidns.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/syscall.h>
#include <kernel/task.h>
#include <kernel/userns.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <lib/format.h>
#include <lib/string.h>

struct uts_ns init_uts_ns = { .refs = 1, .user_ns = &init_user_ns, .hostname = "ditto",
                              .domainname = "(none)", .ino = 0xEFFFFFFEu };
struct ipc_ns init_ipc_ns = { .refs = 1, .user_ns = &init_user_ns, .ino = 0xEFFFFFFFu };
struct net_ns init_net_ns = { .refs = 1, .user_ns = &init_user_ns, .ino = 0xF0000000u };
struct cgroup_ns init_cgroup_ns = { .refs = 1, .user_ns = &init_user_ns, .ino = 0xEFFFFFFBu };
struct nsproxy init_nsproxy = { .refs = 1, .uts = &init_uts_ns, .ipc = &init_ipc_ns, .mnt = NULL,
                                .pid_for_children = &init_pid_ns, .net = &init_net_ns,
                                .cgroup = &init_cgroup_ns };

/* ---- counting ---- */

/* One more reference (the first namespaces' counts never reach 0 anyway). */
#define NS_GET(p) do { if (p) __atomic_add_fetch(&(p)->refs, 1, __ATOMIC_RELAXED); } while (0)

static void uts_put(struct uts_ns *u)
{
    if (u && u != &init_uts_ns && __atomic_sub_fetch(&u->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        userns_put(u->user_ns);
        kfree(u);
    }
}

void ipc_ns_destroy(struct ipc_ns *ns);     /* sys_ipc.c, sys_shm.c: its objects go */

static void ipc_put(struct ipc_ns *i)
{
    if (i && i != &init_ipc_ns && __atomic_sub_fetch(&i->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        ipc_ns_destroy(i);
        userns_put(i->user_ns);
        kfree(i);
    }
}

static void net_put(struct net_ns *n)
{
    if (n && n != &init_net_ns && __atomic_sub_fetch(&n->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        userns_put(n->user_ns);
        n->user_ns = NULL;
        netns_net_free(n);              /* its loopback, and itself, once no packet names them */
    }
}

/* Sockets keep their namespace (kernel/net). */
void netns_sock_get(struct net_ns *ns) { if (ns && ns != &init_net_ns) NS_GET(ns); }
void netns_sock_put(struct net_ns *ns) { net_put(ns); }

struct net_ns *net_current(void)
{
    struct net_ns *n = current ? current_net_ns() : &init_net_ns;
    return n == &init_net_ns ? NULL : n;
}

static void cgroup_put(struct cgroup_ns *c)
{
    if (c && c != &init_cgroup_ns && __atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        userns_put(c->user_ns);
        kfree(c);
    }
}

struct nsproxy *task_nsproxy(struct task *t)
{
    return t && t->nsproxy ? t->nsproxy : &init_nsproxy;
}

struct nsproxy *nsproxy_get(struct nsproxy *p)
{
    if (p && p != &init_nsproxy) __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
    return p;
}

void nsproxy_put(struct nsproxy *p)
{
    if (!p || p == &init_nsproxy || __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    uts_put(p->uts);
    ipc_put(p->ipc);
    mntns_put(p->mnt);
    pidns_put(p->pid_for_children);
    net_put(p->net);
    cgroup_put(p->cgroup);
    kfree(p);
}

struct uts_ns *current_uts_ns(void) { return task_nsproxy(current)->uts; }
struct ipc_ns *current_ipc_ns(void) { return task_nsproxy(current)->ipc; }
struct net_ns *current_net_ns(void) { return task_nsproxy(current)->net; }
struct user_ns *current_uts_user_ns(void) { return current_uts_ns()->user_ns; }
struct user_ns *current_net_user_ns(void) { return current_net_ns()->user_ns; }
struct user_ns *current_ipc_user_ns(void) { return current_ipc_ns()->user_ns; }

/* ---- making new ones ---- */

static void *new_ns(size_t size, struct user_ns *user)
{
    struct { int refs; struct user_ns *user_ns; } *n = kzalloc(size);
    if (!n) return NULL;
    n->refs = 1;
    n->user_ns = userns_get(user);
    return n;
}

#define NS_FLAGS (CLONE_NEWNS | CLONE_NEWUTS | CLONE_NEWIPC | CLONE_NEWNET | CLONE_NEWCGROUP | CLONE_NEWPID)

/* A copy of `old` with the namespaces `flags` asks for made anew, owned by
 * `user`.  fs: the file system context whose root and working directory
 * move with a new mount namespace. */
static int ns_copy(uint64_t flags, struct nsproxy *old, struct user_ns *user, struct fs_ctx *fs,
                   struct nsproxy **out)
{
    struct nsproxy *p = kzalloc(sizeof *p);
    if (!p) return -ENOMEM;
    p->refs = 1;
    int r = -ENOMEM;
    if (flags & CLONE_NEWUTS) {
        struct uts_ns *u = new_ns(sizeof *u, user);
        if (!u) goto fail;
        memcpy(u->hostname, old->uts->hostname, sizeof u->hostname);
        memcpy(u->domainname, old->uts->domainname, sizeof u->domainname);
        u->ino = ns_alloc_ino();
        p->uts = u;
    } else {
        NS_GET(old->uts);
        p->uts = old->uts;
    }
    if (flags & CLONE_NEWIPC) {
        struct ipc_ns *i = new_ns(sizeof *i, user);
        if (!i) goto fail;
        i->ino = ns_alloc_ino();
        p->ipc = i;
    } else {
        NS_GET(old->ipc);
        p->ipc = old->ipc;
    }
    if (flags & CLONE_NEWNET) {
        struct net_ns *n = new_ns(sizeof *n, user);
        if (!n) goto fail;
        n->ino = ns_alloc_ino();
        if (netns_net_init(n)) {
            userns_put(n->user_ns);
            kfree(n);
            goto fail;
        }
        p->net = n;
    } else {
        NS_GET(old->net);
        p->net = old->net;
    }
    if (flags & CLONE_NEWCGROUP) {
        struct cgroup_ns *c = new_ns(sizeof *c, user);
        if (!c) goto fail;
        c->ino = ns_alloc_ino();
        p->cgroup = c;
    } else {
        NS_GET(old->cgroup);
        p->cgroup = old->cgroup;
    }
    if (flags & CLONE_NEWPID) {
        struct pid_ns *pn = pidns_create(old->pid_for_children, user, &r);
        if (!pn) goto fail;
        p->pid_for_children = pn;
    } else {
        p->pid_for_children = pidns_get(old->pid_for_children);
    }
    if (flags & CLONE_NEWNS) {
        p->mnt = mntns_copy(old->mnt, user, fs, &r);
        if (!p->mnt) goto fail;
    } else {
        p->mnt = mntns_get(old->mnt);
    }
    *out = p;
    return 0;
fail:
    nsproxy_put(p);
    return r;
}

int ns_clone_check(uint64_t flags)
{
    if ((flags & CLONE_NEWUSER) && (flags & (CLONE_THREAD | CLONE_FS))) return -EINVAL;
    if ((flags & CLONE_NEWNS) && (flags & CLONE_FS)) return -EINVAL;
    if ((flags & CLONE_NEWPID) && (flags & CLONE_THREAD)) return -EINVAL;
    if ((flags & (CLONE_NEWUTS | CLONE_NEWIPC | CLONE_NEWNET | CLONE_NEWCGROUP | CLONE_NEWNS)) &&
        (flags & CLONE_THREAD)) return -EINVAL;
    /* A thread must live in its process's pid namespace. */
    struct nsproxy *p = task_nsproxy(current);
    if ((flags & CLONE_THREAD) && p->pid_for_children != task_pidns(current)) return -EINVAL;
    /* The init of a pid namespace may not make siblings of itself. */
    if ((flags & CLONE_PARENT) && pidns_is_child_init(current)) return -EINVAL;
    return 0;
}

int ns_clone(struct task *child, struct task *parent, uint64_t flags, struct cred *cc)
{
    struct nsproxy *old = task_nsproxy(parent);
    child->nsproxy = NULL;
    if (!(flags & NS_FLAGS)) {
        child->nsproxy = old == &init_nsproxy ? NULL : nsproxy_get(old);
        return 0;
    }
    struct user_ns *user = cc->user_ns ? cc->user_ns : &init_user_ns;
    if (!cred_ns_capable(cc, user, CAP_SYS_ADMIN)) return -EPERM;
    struct nsproxy *p;
    int r = ns_copy(flags, old, user, child->fs, &p);
    if (r) return r;
    child->nsproxy = p;
    return 0;
}

/* The task is freed: its pid numbers go (do_exit let go of the rest; a
 * failed clone has its nsproxy still). */
void ns_exit(struct task *t)
{
    struct nsproxy *p = t->nsproxy;
    t->nsproxy = NULL;
    nsproxy_put(p);
    pidns_detach(t);
}


/* ---- unshare ---- */

static bool chrooted(struct task *t)
{
    return fs_chrooted(t->fs, task_nsproxy(t)->mnt);
}

int64_t sys_unshare(uint64_t flags)
{
    struct task *t = current;
    if (flags & ~(uint64_t)(CLONE_THREAD | CLONE_FS | CLONE_NEWNS | CLONE_SIGHAND | CLONE_VM |
                            CLONE_FILES | CLONE_SYSVSEM | NS_FLAGS | CLONE_NEWUSER))
        return -EINVAL;
    /* what the namespaces drag along (Linux's unshare) */
    if (flags & CLONE_NEWUSER) flags |= CLONE_THREAD | CLONE_FS;
    if (flags & CLONE_VM) flags |= CLONE_SIGHAND;
    if (flags & CLONE_SIGHAND) flags |= CLONE_THREAD;
    if (flags & CLONE_NEWNS) flags |= CLONE_FS;
    bool multithreaded = t->group->nr_threads > 1;
    if ((flags & CLONE_THREAD) && multithreaded) return -EINVAL;
    if ((flags & CLONE_SIGHAND) && t->sighand->refs > 1) return -EINVAL;
    if ((flags & CLONE_VM) && t->mm && t->mm->users > 1) return -EINVAL;

    struct nsproxy *old = task_nsproxy(t);
    if ((flags & CLONE_NEWPID) && old->pid_for_children != task_pidns(t)) return -EINVAL;
    if ((flags & CLONE_NEWUSER) && chrooted(t)) return -EPERM;

    /* the new credentials first */
    struct cred *c = &t->group->cred;
    struct cred nc = *c;
    nc.user_ns = userns_get(c->user_ns);
    int r = 0;
    if (flags & CLONE_NEWUSER) {
        r = userns_create(&nc);
        if (r) { userns_put(nc.user_ns); return r; }
    }
    struct user_ns *user = nc.user_ns ? nc.user_ns : &init_user_ns;
    if ((flags & NS_FLAGS) && !cred_ns_capable(&nc, user, CAP_SYS_ADMIN)) {
        userns_put(nc.user_ns);
        return -EPERM;
    }
    /* a working directory and root of our own, for a new mount namespace */
    struct fs_ctx *nfs = NULL;
    if ((flags & CLONE_FS) && t->fs->refs > 1) {
        nfs = fs_ctx_dup(t->fs);
        if (!nfs) { userns_put(nc.user_ns); return -ENOMEM; }
    }
    struct files *nfiles = NULL;
    if ((flags & CLONE_FILES) && t->files->refs > 1) {
        nfiles = files_dup(t->files);
        if (!nfiles) { if (nfs) fs_ctx_put(nfs); userns_put(nc.user_ns); return -ENOMEM; }
    }
    struct nsproxy *np = NULL;
    if (flags & NS_FLAGS) {
        r = ns_copy(flags & NS_FLAGS, old, user, nfs ? nfs : t->fs, &np);
        if (r) {
            if (nfs) fs_ctx_put(nfs);
            if (nfiles) files_put(nfiles);
            userns_put(nc.user_ns);
            return r;
        }
    }
    /* No failure from here on. */
    if (nfs) {
        task_lock(t);
        struct fs_ctx *of = t->fs;
        t->fs = nfs;
        task_unlock(t);
        fs_ctx_put(of);
    }
    if (nfiles) {
        task_lock(t);
        struct files *of = t->files;
        t->files = nfiles;
        task_unlock(t);
        files_put(of);
    }
    if (flags & CLONE_NEWUSER) {
        struct user_ns *was = c->user_ns;
        *c = nc;                                /* takes over nc's reference */
        userns_put(was);
    } else {
        userns_put(nc.user_ns);
    }
    if (np) {
        struct nsproxy *op = t->nsproxy;
        t->nsproxy = np;
        nsproxy_put(op);
    }
    return 0;
}

/* ---- /proc/PID/ns files ---- */

static const char *const type_names[NS_NTYPES] = {
    [NS_CGROUP] = "cgroup", [NS_IPC] = "ipc", [NS_MNT] = "mnt", [NS_NET] = "net",
    [NS_PID] = "pid", [NS_PID_CHILDREN] = "pid", [NS_USER] = "user", [NS_UTS] = "uts",
    [NS_TIME] = "time", [NS_TIME_CHILDREN] = "time",
};

const char *ns_type_name(enum ns_type t) { return t < NS_NTYPES ? type_names[t] : "?"; }

/* The namespace of the given kind a task is in, its number and owner. */
static void *task_ns(struct task *t, enum ns_type type, uint64_t *ino)
{
    struct nsproxy *p = task_nsproxy(t);
    switch (type) {
    case NS_CGROUP: *ino = p->cgroup->ino; return p->cgroup;
    case NS_IPC: *ino = p->ipc->ino; return p->ipc;
    case NS_MNT: *ino = mntns_ino(p->mnt); return p->mnt ? (void *)p->mnt : (void *)&init_nsproxy;
    case NS_NET: *ino = p->net->ino; return p->net;
    case NS_PID: { struct pid_ns *n = task_pidns(t); *ino = n->ino; return n; }
    case NS_PID_CHILDREN: *ino = p->pid_for_children->ino; return p->pid_for_children;
    case NS_USER: {
        struct user_ns *u = t->group && t->group->cred.user_ns ? t->group->cred.user_ns : &init_user_ns;
        *ino = u->ino;
        return u;
    }
    case NS_UTS: *ino = p->uts->ino; return p->uts;
    default: return NULL;
    }
}

int ns_describe(struct task *t, enum ns_type type, char *buf, size_t len)
{
    uint64_t ino = 0;
    if (!task_ns(t, type, &ino)) return -ENOENT;
    return snprintf(buf, len, "%s:[%lu]", ns_type_name(type), ino);
}

/* An open namespace file holds a reference to the namespace itself, so
 * setns works after the process is gone (as an nsfs file does). */
struct nsfile {
    enum ns_type type;
    union {
        struct uts_ns *uts;
        struct ipc_ns *ipc;
        struct net_ns *net;
        struct cgroup_ns *cgroup;
        struct pid_ns *pid;
        struct user_ns *user;
        struct mnt_ns *mnt;
    };
    uint64_t ino;
};

static struct super *nsfs_sb;

static void nsfile_drop(struct nsfile *nf)
{
    switch (nf->type) {
    case NS_UTS: uts_put(nf->uts); break;
    case NS_IPC: ipc_put(nf->ipc); break;
    case NS_NET: net_put(nf->net); break;
    case NS_CGROUP: cgroup_put(nf->cgroup); break;
    case NS_PID: case NS_PID_CHILDREN: pidns_put(nf->pid); break;
    case NS_USER: userns_put(nf->user); break;
    case NS_MNT: mntns_put(nf->mnt); break;
    default: break;
    }
    kfree(nf);
}

static void nsfs_evict(struct inode *ino)
{
    if (ino->priv) nsfile_drop(ino->priv);
    ino->priv = NULL;
}

static const struct super_ops nsfs_sops = { .evict = nsfs_evict };

/* NS_GET_USERNS and friends are not offered: ENOTTY, as an old kernel. */
static int64_t nsfs_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    (void)f; (void)cmd; (void)arg;
    return -ENOTTY;
}

static const struct file_ops nsfs_fops = { .ioctl = nsfs_ioctl };

bool nsfs_file(struct file *f) { return f && f->inode && f->inode->fops == &nsfs_fops && f->inode->priv; }

struct inode *ns_inode(struct task *t, enum ns_type type, int *err)
{
    uint64_t ino = 0;
    void *ns = task_ns(t, type, &ino);
    if (!ns) { *err = -ENOENT; return NULL; }
    if (!nsfs_sb) {
        nsfs_sb = super_new("nsfs");
        if (!nsfs_sb) { *err = -ENOMEM; return NULL; }
        nsfs_sb->ops = &nsfs_sops;
        nsfs_sb->free_unused = true;
        nsfs_sb->internal = true;
    }
    struct nsfile *nf = kzalloc(sizeof *nf);
    if (!nf) { *err = -ENOMEM; return NULL; }
    nf->type = type;
    nf->ino = ino;
    struct nsproxy *p = task_nsproxy(t);
    switch (type) {
    case NS_UTS: nf->uts = p->uts; NS_GET(nf->uts); break;
    case NS_IPC: nf->ipc = p->ipc; NS_GET(nf->ipc); break;
    case NS_NET: nf->net = p->net; NS_GET(nf->net); break;
    case NS_CGROUP: nf->cgroup = p->cgroup; NS_GET(nf->cgroup); break;
    case NS_PID: nf->pid = pidns_get(ns); break;
    case NS_PID_CHILDREN: nf->pid = pidns_get(ns); break;
    case NS_USER: nf->user = userns_get(ns); break;
    case NS_MNT: nf->mnt = mntns_get(p->mnt); break;
    default: kfree(nf); *err = -ENOENT; return NULL;
    }
    struct inode *in = inode_new(nsfs_sb, S_IFREG | 0444);
    if (!in) { nsfile_drop(nf); *err = -ENOMEM; return NULL; }
    in->ino = ino;
    in->nlink = 1;
    in->priv = nf;
    in->fops = &nsfs_fops;
    return in;
}

struct file *ns_open_file(struct task *t, enum ns_type type, int *err)
{
    struct inode *in = ns_inode(t, type, err);
    if (!in) return NULL;
    struct file *f = file_open_inode(in, NULL, O_RDONLY);
    inode_put(in);
    if (!f) { *err = -ENOMEM; return NULL; }
    return f;
}


/* ---- setns ---- */

static int install_user(struct nsfile *nf)
{
    struct task *t = current;
    if (t->group->nr_threads > 1) return -EINVAL;        /* threads share credentials */
    if (t->fs->refs > 1) return -EINVAL;
    struct cred nc = t->group->cred;
    nc.user_ns = userns_get(nc.user_ns);
    int r = userns_install(&nc, nf->user);
    if (r) { userns_put(nc.user_ns); return r; }
    struct user_ns *was = t->group->cred.user_ns;
    t->group->cred = nc;
    userns_put(was);
    return 0;
}

int64_t sys_setns(int fd, int nstype)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    if (!nsfs_file(f)) { file_put(f); return -EINVAL; }      /* pidfds are not offered */
    struct nsfile *nf = f->inode->priv;
    static const int flag_of[NS_NTYPES] = {
        [NS_CGROUP] = CLONE_NEWCGROUP, [NS_IPC] = CLONE_NEWIPC, [NS_MNT] = CLONE_NEWNS,
        [NS_NET] = CLONE_NEWNET, [NS_PID] = CLONE_NEWPID, [NS_PID_CHILDREN] = CLONE_NEWPID,
        [NS_USER] = CLONE_NEWUSER, [NS_UTS] = CLONE_NEWUTS,
    };
    int want = flag_of[nf->type];
    if (nstype && nstype != want) { file_put(f); return -EINVAL; }
    struct task *t = current;
    int r = 0;
    if (nf->type == NS_USER) {
        r = install_user(nf);
        file_put(f);
        return r;
    }
    /* Everything else: CAP_SYS_ADMIN over its owner and in our own. */
    struct user_ns *owner = NULL;
    switch (nf->type) {
    case NS_UTS: owner = nf->uts->user_ns; break;
    case NS_IPC: owner = nf->ipc->user_ns; break;
    case NS_NET: owner = nf->net->user_ns; break;
    case NS_CGROUP: owner = nf->cgroup->user_ns; break;
    case NS_PID: case NS_PID_CHILDREN: owner = nf->pid->user_ns; break;
    case NS_MNT: owner = mntns_user_ns(nf->mnt); break;
    default: break;
    }
    if (!ns_capable(owner, CAP_SYS_ADMIN) || !ns_capable(current_user_ns(), CAP_SYS_ADMIN)) {
        file_put(f);
        return -EPERM;
    }
    if (nf->type == NS_MNT && !ns_capable(current_user_ns(), CAP_SYS_CHROOT)) { file_put(f); return -EPERM; }
    /* A pid namespace: only ours or one below it, for the next children. */
    if ((nf->type == NS_PID || nf->type == NS_PID_CHILDREN) && !pidns_is_below(nf->pid, task_pidns(t))) {
        file_put(f);
        return -EINVAL;
    }
    if (nf->type == NS_MNT && t->fs->refs > 1) { file_put(f); return -EINVAL; }
    struct nsproxy *old = task_nsproxy(t);
    struct nsproxy *p = kzalloc(sizeof *p);
    if (!p) { file_put(f); return -ENOMEM; }
    *p = *old;
    p->refs = 1;
    NS_GET(p->uts);
    NS_GET(p->ipc);
    NS_GET(p->net);
    NS_GET(p->cgroup);
    pidns_get(p->pid_for_children);
    mntns_get(p->mnt);
    switch (nf->type) {
    case NS_UTS: uts_put(p->uts); p->uts = nf->uts; NS_GET(p->uts); break;
    case NS_IPC: ipc_put(p->ipc); p->ipc = nf->ipc; NS_GET(p->ipc); break;
    case NS_NET: net_put(p->net); p->net = nf->net; NS_GET(p->net); break;
    case NS_CGROUP: cgroup_put(p->cgroup); p->cgroup = nf->cgroup; NS_GET(p->cgroup); break;
    case NS_PID: case NS_PID_CHILDREN:
        pidns_put(p->pid_for_children);
        p->pid_for_children = pidns_get(nf->pid);
        break;
    case NS_MNT:
        r = mntns_install(nf->mnt, t->fs);
        if (r) { nsproxy_put(p); file_put(f); return r; }
        mntns_put(p->mnt);
        p->mnt = mntns_get(nf->mnt);
        break;
    default: break;
    }
    struct nsproxy *op = t->nsproxy;
    t->nsproxy = p;
    nsproxy_put(op);
    file_put(f);
    return 0;
}
