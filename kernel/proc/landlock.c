/*
 * landlock.c: Landlock, Linux's unprivileged file system sandbox, ABI 1.
 *
 * pacman's download sandbox, systemd's and others confine themselves with
 * it: a ruleset handles some kinds of file access (the 13 rights of ABI 1)
 * and holds rules, each allowing some of them beneath one file or
 * directory; landlock_restrict_self makes it a new layer of the calling
 * thread's domain, for good.  Every layer must then allow an access it
 * handles; what no layer handles stays allowed.  As on Linux:
 *
 *   - A rule names an inode (the object of a file descriptor, O_PATH
 *     ones too), not a path: an access is allowed by a layer when some
 *     directory on the way from the file up to the root of the mount
 *     namespace (crossing mounts, past the directories they cover, never
 *     stopping at a chroot) has a rule of that layer allowing it.  Rules
 *     hold their inodes, so another file can never take one's place.
 *   - Opening checks READ_FILE, WRITE_FILE or READ_DIR by the open mode
 *     (never for O_PATH), execve READ_FILE and EXECUTE on the program and
 *     its interpreter; making a name MAKE_<type> on the directory;
 *     removing REMOVE_FILE or REMOVE_DIR on it.  stat, chmod, chown,
 *     utimes, truncate(2) and the like are not restricted in ABI 1.
 *   - A file is never linked or renamed into another directory
 *     ("reparenting" needs the REFER right of ABI 2): EXDEV, or EACCES
 *     when a right the move needs is denied anyway.
 *   - Pipes, sockets, nameless files and namespace files reopened through
 *     /proc/PID/fd are not in the hierarchy and not restricted.
 *   - A restricted thread may not mount, unmount or pivot_root (EPERM),
 *     and may only ptrace or look into (/proc/PID/fd, environ...)
 *     processes of its own domain or of one nested in it.
 *   - restrict_self needs no_new_privs or CAP_SYS_ADMIN; at most 16
 *     layers; fork, clone and execve keep the domain.
 *
 * The syscalls check their arguments in Linux's order and answer its
 * errors (EINVAL, ENOMSG, E2BIG, EBADF, EBADFD, EPERM, EFAULT), so that
 * programs probing for the ABI version (1 here) take the same way.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/landlock.h>
#include <kernel/anon.h>
#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/task.h>
#include <kernel/uaccess.h>
#include <kernel/userns.h>
#include <kernel/vfs.h>
#include <lib/string.h>

/* ---- Linux's ABI ---- */

#define LANDLOCK_ABI_VERSION 1
#define LANDLOCK_CREATE_RULESET_VERSION (1u << 0)
#define LANDLOCK_RULE_PATH_BENEATH 1
#define MAX_LAYERS 16
#define MAX_RULES 65536

#define ACCESS_FS_ALL ((1ull << 13) - 1)
/* the rights that make sense on a file that is not a directory */
#define ACCESS_FILE (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_READ_FILE)

struct path_beneath_attr {
    uint64_t allowed_access;
    int32_t parent_fd;
} __attribute__((packed));

/* ---- rulesets and domains ---- */

struct rule {
    struct inode *ino;              /* a reference */
    uint64_t access;
};

/* What a landlock_create_ruleset descriptor holds: rules sorted by inode. */
struct ruleset {
    struct mutex lock;
    uint64_t handled;
    int n, cap;
    struct rule *rules;
};

/* One layer of a thread's domain: a ruleset as it was when it was
 * enforced, and the layers before it. */
struct landlock_domain {
    int refs;
    struct landlock_domain *parent; /* a reference; NULL for the first layer */
    int depth;                      /* 1 for the first layer */
    uint64_t handled;
    int n;
    struct rule rules[];
};

static struct landlock_domain *domain_get(struct landlock_domain *d)
{
    if (d) __atomic_add_fetch(&d->refs, 1, __ATOMIC_RELAXED);
    return d;
}

static void domain_put(struct landlock_domain *d)
{
    while (d && __atomic_sub_fetch(&d->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        struct landlock_domain *p = d->parent;
        for (int i = 0; i < d->n; i++) inode_put(d->rules[i].ino);
        kfree(d);
        d = p;
    }
}

void landlock_fork(struct task *child, struct task *parent)
{
    child->landlock = domain_get(parent->landlock);
}

void landlock_exit(struct task *t)
{
    task_lock(t);
    struct landlock_domain *d = t->landlock;
    t->landlock = NULL;
    task_unlock(t);
    domain_put(d);
}

/* The rule for ino, or NULL (binary search: rules are sorted). */
static const struct rule *find_rule(const struct rule *r, int n, const struct inode *ino)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (r[mid].ino == ino) return &r[mid];
        if ((uintptr_t)r[mid].ino < (uintptr_t)ino) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

/* ---- the checks ---- */

/* Not in the hierarchy (pipes, sockets, nameless files, namespace files,
 * reached through /proc/PID/fd): Linux's is_nouser_or_private. */
static bool outside_hierarchy(const struct dentry *d)
{
    return d->inode && d->inode->sb && d->inode->sb->internal;
}

/* The next directory up from cur on the way to the root of the mount
 * namespace, past mount points (the directories mounts cover are not
 * looked at, as Linux's walk skips them); NULL at the root. */
static struct dentry *step_up(struct dentry *cur)
{
    for (int guard = 0; guard < 64 && cur->mnt_root && cur->mnt_root->mountpoint != cur; guard++)
        cur = cur->mnt_root->mountpoint;
    return cur->parent == cur ? NULL : cur->parent;
}

/* Does every layer of dom that handles some of `access` allow it beneath
 * d?  Callers hold the mount namespace lock (the tree stays as it is). */
static bool allowed(struct landlock_domain *dom, struct dentry *d, uint64_t access)
{
    struct landlock_domain *layer[MAX_LAYERS];
    uint64_t need[MAX_LAYERS];
    int n = 0;
    bool any = false;
    for (struct landlock_domain *l = dom; l && n < MAX_LAYERS; l = l->parent, n++) {
        layer[n] = l;
        need[n] = access & l->handled;
        if (need[n]) any = true;
    }
    if (!any) return true;
    if (outside_hierarchy(d)) return true;
    struct dentry *cur = d;
    for (int guard = 0; cur && guard < 4096; guard++) {
        if (cur->inode) {
            bool left = false;
            for (int i = 0; i < n; i++) {
                if (!need[i]) continue;
                const struct rule *r = find_rule(layer[i]->rules, layer[i]->n, cur->inode);
                if (r) need[i] &= ~r->access;
                if (need[i]) left = true;
            }
            if (!left) return true;
        }
        cur = step_up(cur);
    }
    return false;
}

static struct landlock_domain *current_domain(void)
{
    return current ? current->landlock : NULL;
}

static uint64_t make_access(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFDIR: return LANDLOCK_ACCESS_FS_MAKE_DIR;
    case S_IFLNK: return LANDLOCK_ACCESS_FS_MAKE_SYM;
    case S_IFCHR: return LANDLOCK_ACCESS_FS_MAKE_CHAR;
    case S_IFBLK: return LANDLOCK_ACCESS_FS_MAKE_BLOCK;
    case S_IFIFO: return LANDLOCK_ACCESS_FS_MAKE_FIFO;
    case S_IFSOCK: return LANDLOCK_ACCESS_FS_MAKE_SOCK;
    default: return LANDLOCK_ACCESS_FS_MAKE_REG;   /* 0 is a regular file too */
    }
}

static uint64_t remove_access(struct dentry *victim)
{
    if (!victim || !victim->inode) return 0;
    return S_ISDIR(victim->inode->mode) ? LANDLOCK_ACCESS_FS_REMOVE_DIR : LANDLOCK_ACCESS_FS_REMOVE_FILE;
}

int landlock_check_open(struct dentry *d, uint32_t flags)
{
    struct landlock_domain *dom = current_domain();
    if (!dom || (flags & O_PATH) || !d->inode) return 0;
    uint32_t acc = flags & O_ACCMODE;
    uint64_t want = 0;
    bool rd = acc == O_RDONLY || acc == O_RDWR, wr = acc == O_WRONLY || acc == O_RDWR;
    if (rd && S_ISDIR(d->inode->mode)) {
        want = LANDLOCK_ACCESS_FS_READ_DIR;     /* a directory opens for reading only */
    } else {
        if (rd) want |= LANDLOCK_ACCESS_FS_READ_FILE;
        if (wr || (flags & O_TRUNC)) want |= LANDLOCK_ACCESS_FS_WRITE_FILE;
        if (flags & O_KEXEC) want |= LANDLOCK_ACCESS_FS_EXECUTE;
    }
    return allowed(dom, d, want) ? 0 : -EACCES;
}

int landlock_check_make(struct dentry *dir, uint32_t mode)
{
    struct landlock_domain *dom = current_domain();
    if (!dom) return 0;
    return allowed(dom, dir, make_access(mode)) ? 0 : -EACCES;
}

int landlock_check_remove(struct dentry *dir, bool want_dir)
{
    struct landlock_domain *dom = current_domain();
    if (!dom) return 0;
    /* by the call, as Linux's unlink and rmdir hooks ask */
    uint64_t want = want_dir ? LANDLOCK_ACCESS_FS_REMOVE_DIR : LANDLOCK_ACCESS_FS_REMOVE_FILE;
    return allowed(dom, dir, want) ? 0 : -EACCES;
}

bool landlock_restricted(void)
{
    return current_domain() != NULL;
}

/* Linux's current_check_refer_path without the REFER right: in one
 * directory the rights it needs there; into another, EACCES when one of
 * them is denied anyway, else EXDEV (no ABI 1 rule can allow it). */
static int check_refer(struct dentry *odir, struct dentry *src, struct dentry *ndir, uint64_t old_need,
                       uint64_t new_need)
{
    struct landlock_domain *dom = current_domain();
    if (!dom) return 0;
    if (!src->inode) return -ENOENT;
    if (odir == ndir) return allowed(dom, ndir, old_need | new_need) ? 0 : -EACCES;
    if (!allowed(dom, odir, old_need) || !allowed(dom, ndir, new_need)) return -EACCES;
    return -EXDEV;
}

int landlock_check_link(struct dentry *src, struct dentry *ndir)
{
    if (!current_domain()) return 0;
    struct dentry *odir = src->parent;
    return check_refer(odir, src, ndir, 0, make_access(src->inode ? src->inode->mode : 0));
}

int landlock_check_rename(struct dentry *odir, struct dentry *src, struct dentry *ndir, struct dentry *dst)
{
    if (!current_domain()) return 0;
    return check_refer(odir, src, ndir, remove_access(src),
                       make_access(src->inode ? src->inode->mode : 0) | remove_access(dst));
}

int landlock_check_mount(void)
{
    return current_domain() ? -EPERM : 0;
}

/* Is d an ancestor of (or) e? */
static bool nested_in(struct landlock_domain *d, struct landlock_domain *e)
{
    for (; e; e = e->parent)
        if (e == d) return true;
    return false;
}

bool landlock_may_ptrace(struct task *tracer, struct task *tracee)
{
    if (tracer == tracee) return true;
    task_lock(tracer);
    struct landlock_domain *a = domain_get(tracer->landlock);
    task_unlock(tracer);
    if (!a) return true;
    task_lock(tracee);
    struct landlock_domain *b = domain_get(tracee->landlock);
    task_unlock(tracee);
    bool ok = nested_in(a, b);
    domain_put(a);
    domain_put(b);
    return ok;
}

/* ---- the ruleset descriptor ---- */

static int ruleset_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct ruleset *rs = f->priv;
    if (!rs) return 0;
    for (int i = 0; i < rs->n; i++) inode_put(rs->rules[i].ino);
    kfree(rs->rules);
    kfree(rs);
    f->priv = NULL;
    return 0;
}

static const struct file_ops ruleset_fops = { .release = ruleset_release };

/* The ruleset behind fd (a new reference to its file in *fp): Linux's
 * get_ruleset_from_fd. */
static struct ruleset *ruleset_of(int fd, bool write, struct file **fp, int *err)
{
    struct file *f = fd_get(fd);
    if (!f) { *err = -EBADF; return NULL; }
    if (!anon_file_is(f, &ruleset_fops)) { file_put(f); *err = -EBADFD; return NULL; }
    uint32_t acc = f->flags & O_ACCMODE;
    if (write ? acc == O_RDONLY : acc == O_WRONLY) { file_put(f); *err = -EPERM; return NULL; }
    *fp = f;
    return f->priv;
}

/* ---- the system calls ---- */

int64_t sys_landlock_create_ruleset(const void *uattr, uint64_t size, uint32_t flags)
{
    if (flags) {
        if (flags == LANDLOCK_CREATE_RULESET_VERSION && !uattr && !size) return LANDLOCK_ABI_VERSION;
        return -EINVAL;
    }
    /* Linux's copy_min_struct_from_user: at least handled_access_fs, any
     * bytes beyond what this ABI knows zero */
    if (!uattr) return -EFAULT;
    if (size < sizeof(uint64_t)) return -EINVAL;
    if (size > 4096) return -E2BIG;
    uint64_t handled;
    if (copy_from_user(&handled, uattr, sizeof handled)) return -EFAULT;
    for (uint64_t off = sizeof handled; off < size; off++) {
        uint8_t b;
        if (copy_from_user(&b, (const uint8_t *)uattr + off, 1)) return -EFAULT;
        if (b) return -E2BIG;
    }
    if ((handled | ACCESS_FS_ALL) != ACCESS_FS_ALL) return -EINVAL;
    if (!handled) return -ENOMSG;
    struct ruleset *rs = kzalloc(sizeof *rs);
    if (!rs) return -ENOMEM;
    mutex_init(&rs->lock);
    rs->handled = handled;
    int fd = anon_fd_new("landlock-ruleset", &ruleset_fops, rs, O_RDWR | O_CLOEXEC, NULL);
    if (fd < 0) kfree(rs);
    return fd;
}

/* Add a rule for ino (merging with one already there, as Linux does). */
static int ruleset_add(struct ruleset *rs, struct inode *ino, uint64_t access)
{
    int lo = 0, hi = rs->n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((uintptr_t)rs->rules[mid].ino < (uintptr_t)ino) lo = mid + 1;
        else hi = mid;
    }
    if (lo < rs->n && rs->rules[lo].ino == ino) {
        rs->rules[lo].access |= access;
        return 0;
    }
    if (rs->n >= MAX_RULES) return -E2BIG;
    if (rs->n == rs->cap) {
        int cap = rs->cap ? rs->cap * 2 : 16;
        struct rule *nr = krealloc(rs->rules, (size_t)cap * sizeof *nr);
        if (!nr) return -ENOMEM;
        rs->rules = nr;
        rs->cap = cap;
    }
    memmove(&rs->rules[lo + 1], &rs->rules[lo], (size_t)(rs->n - lo) * sizeof *rs->rules);
    rs->rules[lo].ino = inode_get(ino);
    rs->rules[lo].access = access;
    rs->n++;
    return 0;
}

int64_t sys_landlock_add_rule(int fd, int rule_type, const void *uattr, uint32_t flags)
{
    if (flags) return -EINVAL;
    struct file *rf;
    int err;
    struct ruleset *rs = ruleset_of(fd, true, &rf, &err);
    if (!rs) return err;
    struct path_beneath_attr a;
    int64_t r;
    if (rule_type != LANDLOCK_RULE_PATH_BENEATH) { r = -EINVAL; goto out; }
    if (copy_from_user(&a, uattr, sizeof a)) { r = -EFAULT; goto out; }
    /* empty rules are useless: Linux says so */
    if (!a.allowed_access) { r = -ENOMSG; goto out; }
    if ((a.allowed_access | rs->handled) != rs->handled) { r = -EINVAL; goto out; }
    /* the object: any descriptor (O_PATH too) of a file in the hierarchy */
    struct file *pf = fd_get(a.parent_fd);
    if (!pf) { r = -EBADF; goto out; }
    if (anon_file_is(pf, &ruleset_fops) || !pf->dentry || !pf->inode || outside_hierarchy(pf->dentry)) {
        file_put(pf);
        r = -EBADFD;
        goto out;
    }
    if (!S_ISDIR(pf->inode->mode) && (a.allowed_access | ACCESS_FILE) != ACCESS_FILE) {
        file_put(pf);
        r = -EINVAL;
        goto out;
    }
    mutex_lock(&rs->lock);
    r = ruleset_add(rs, pf->inode, a.allowed_access);
    mutex_unlock(&rs->lock);
    file_put(pf);
out:
    file_put(rf);
    return r;
}

int64_t sys_landlock_restrict_self(int fd, uint32_t flags)
{
    if (flags) return -EINVAL;
    /* as for seccomp filters, except that the answer is EPERM */
    if (!current->no_new_privs && !ns_capable(current_user_ns(), CAP_SYS_ADMIN)) return -EPERM;
    struct file *rf;
    int err;
    struct ruleset *rs = ruleset_of(fd, false, &rf, &err);
    if (!rs) return err;
    struct landlock_domain *parent = current->landlock;
    int64_t r = 0;
    if (parent && parent->depth >= MAX_LAYERS) { r = -E2BIG; goto out; }
    mutex_lock(&rs->lock);
    struct landlock_domain *d = kzalloc(sizeof *d + (size_t)rs->n * sizeof d->rules[0]);
    if (!d) {
        mutex_unlock(&rs->lock);
        r = -ENOMEM;
        goto out;
    }
    d->refs = 1;
    d->handled = rs->handled;
    d->n = rs->n;
    for (int i = 0; i < rs->n; i++) {
        d->rules[i].ino = inode_get(rs->rules[i].ino);
        d->rules[i].access = rs->rules[i].access;
    }
    mutex_unlock(&rs->lock);
    d->parent = domain_get(parent);
    d->depth = parent ? parent->depth + 1 : 1;
    /* only this thread changes its own domain; others read it locked */
    task_lock(current);
    current->landlock = d;
    task_unlock(current);
    domain_put(parent);
out:
    file_put(rf);
    return r;
}
