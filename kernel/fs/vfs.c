/*
 * vfs.c: the directory tree, path lookup, mounts and name operations.
 *
 * All changes to the tree (and lookups, which may add dentries) are made
 * under one mutex.  That is coarse, but it makes rename, unlink and mount
 * easy to get right; file data I/O does not take it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/inotify.h>
#include <kernel/landlock.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/uaccess.h>
#include <kernel/userns.h>
#include <kernel/nsproxy.h>
#include <kernel/pidns.h>


#include <lib/format.h>
#include <lib/string.h>

static struct mutex ns_lock = MUTEX_INIT(ns_lock);
static struct dentry *root_dentry;
spinlock_t dentry_name_lock = SPINLOCK_INIT("dentry names");
static struct deck fs_types = DECK_INIT(fs_types);
static struct deck mounts = DECK_INIT(mounts);

/* ---- inodes ---- */

static void now_ts(int64_t *sec, uint32_t *ns)
{
    struct timespec_k ts;
    clock_realtime(&ts);
    *sec = ts.sec;
    *ns = (uint32_t)ts.nsec;
}

struct inode *inode_new(struct super *sb, uint32_t mode)
{
    struct inode *ino = kzalloc(sizeof *ino);
    if (!ino) return NULL;
    ino->sb = sb;
    ino->mode = mode;
    ino->nlink = 1;
    ino->refs = 1;
    ino->ino = sb ? ++sb->next_ino : 0;
    now_ts(&ino->atime, &ino->atime_ns);
    ino->mtime = ino->ctime = ino->atime;
    ino->mtime_ns = ino->ctime_ns = ino->atime_ns;
    mutex_init(&ino->lock);
    deck_node_init(&ino->sb_node);
    if (sb) {
        spin_lock(&sb->inodes_lock);
        deck_push_back(&sb->inodes, &ino->sb_node);
        spin_unlock(&sb->inodes_lock);
    }
    return ino;
}

struct inode *inode_get(struct inode *ino)
{
    if (ino) __atomic_add_fetch(&ino->refs, 1, __ATOMIC_RELAXED);
    return ino;
}

void inode_put(struct inode *ino)
{
    if (!ino) return;
    if (__atomic_sub_fetch(&ino->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (ino->nlink == 0 || (ino->sb && ino->sb->free_unused)) {
        if (ino->sb && ino->sb->ops && ino->sb->ops->evict) ino->sb->ops->evict(ino);
        if (ino->sb) {
            spin_lock(&ino->sb->inodes_lock);
            if (deck_node_linked(&ino->sb_node)) deck_remove(&ino->sb->inodes, &ino->sb_node);
            spin_unlock(&ino->sb->inodes_lock);
        }
        kfree(ino);
    }
    /* Linked inodes of in-memory file systems live as long as their names;
     * disk file systems keep them cached in their super's list. */
}

void inode_touch(struct inode *ino, bool m, bool c)
{
    int64_t t;
    uint32_t ns;
    now_ts(&t, &ns);
    if (m) { ino->mtime = t; ino->mtime_ns = ns; }
    if (c || m) { ino->ctime = t; ino->ctime_ns = ns; }
    if (ino->iops && ino->iops->sync_inode) ino->iops->sync_inode(ino);
}

struct super *super_new(const char *type)
{
    struct super *sb = kzalloc(sizeof *sb);
    if (!sb) return NULL;
    sb->type = type;
    deck_init(&sb->inodes);
    sb->inodes_lock = (spinlock_t)SPINLOCK_INIT("super inodes");
    static uint64_t next_dev = 1;
    sb->dev = next_dev++;
    return sb;
}

/* ---- dentries ---- */

struct dentry *dget(struct dentry *d)
{
    if (d) __atomic_add_fetch(&d->refs, 1, __ATOMIC_RELAXED);
    return d;
}

static void dentry_free(struct dentry *d)
{
    if (d->inode) inode_put(d->inode);
    kfree(d);
}

void dput(struct dentry *d)
{
    if (!d) return;
    if (__atomic_sub_fetch(&d->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    /* Only unlinked dentries (no parent link) reach zero. */
    if (!deck_node_linked(&d->sibling) && d != root_dentry) {
        struct dentry *parent = d->parent;
        dentry_free(d);
        if (parent && parent != d) dput(parent);
    }
}

/* A new dentry linked under parent; it holds one reference from the tree
 * (dropped when unlinked) and one for the caller. */
static struct dentry *d_alloc(struct dentry *parent, const char *name, struct inode *ino)
{
    struct dentry *d = kzalloc(sizeof *d);
    if (!d) return NULL;
    strlcpy(d->name, name, sizeof d->name);
    d->inode = ino;
    deck_init(&d->children);
    deck_node_init(&d->sibling);
    d->refs = 2;
    d->d_time = clock_monotonic_ns();
    if (parent) {
        d->parent = dget(parent);
        deck_push_back(&parent->children, &d->sibling);
    } else {
        d->parent = d;
    }
    return d;
}

static void d_unlink(struct dentry *d)
{
    if (deck_node_linked(&d->sibling)) {
        deck_remove(&d->parent->children, &d->sibling);
        dput(d);                        /* the tree's reference */
    }
}

static bool name_eq_fold(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return *a == *b;
}

static struct dentry *d_find(struct dentry *dir, const char *name)
{
    bool fold = dir->inode && dir->inode->sb && dir->inode->sb->fold_case;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &dir->children) {
        struct dentry *c = deck_entry(pos, struct dentry, sibling);
        if (fold ? name_eq_fold(c->name, name) : strcmp(c->name, name) == 0) return c;
    }
    return NULL;
}

/* Child of dir by name, asking the file system on a cache miss. */
/* A dentry that is not in the tree: it lives only as long as its users and
 * is freed by the last dput.  File systems whose names change behind the
 * VFS's back (/proc) hand these out instead of caching. */
struct dentry *d_alloc_transient(struct dentry *parent, const char *name, struct inode *ino)
{
    struct dentry *d = kzalloc(sizeof *d);
    if (!d) return NULL;
    strlcpy(d->name, name, sizeof d->name);
    d->inode = ino;
    deck_init(&d->children);
    deck_node_init(&d->sibling);
    d->refs = 1;
    d->parent = parent ? dget(parent) : d;
    return d;
}

static void d_prune(struct dentry *d);

static int d_lookup(struct dentry *dir, const char *name, struct dentry **out)
{
    struct inode *di = dir->inode;
    bool cache = !(di->sb && di->sb->no_dcache);
    if (cache) {
        struct dentry *c = d_find(dir, name);
        if (c && di->iops && di->iops->revalidate && !c->mounted && c->inode) {
            /* The file system may have changed it (FUSE); asking may let
             * go of ns_lock for a while, so the names are looked at again. */
            dget(c);
            int v = di->iops->revalidate(di, c);
            if (v < 0) { dput(c); return v; }
            if (v == 0 && !c->mounted && !c->mnt_root) {
                c->dead = true;
                d_prune(c);
                d_unlink(c);
            }
            dput(c);
            c = d_find(dir, name);
            if (c && v > 0) { *out = dget(c); return 0; }
            if (c && c->mounted) { *out = dget(c); return 0; }
            /* gone, or replaced: look it up anew below */
            if (c && !c->mounted && !c->mnt_root) { c->dead = true; d_prune(c); d_unlink(c); }
        } else if (c) {
            *out = dget(c);
            return 0;
        }
    } else {
        /* A file system that keeps no dentries (/proc) still keeps those
         * something is mounted on (mnt_attach links them in). */
        struct dentry *c = d_find(dir, name);
        if (c && c->mounted) { *out = dget(c); return 0; }
    }
    if (!di->iops || !di->iops->lookup) return -ENOENT;
    int err = -ENOENT;
    struct inode *ino = di->iops->lookup(di, name, &err);
    if (!ino) return err;
    if (cache) {
        /* Another lookup of the same name may have finished while this
         * one waited (FUSE lets go of ns_lock): keep the first. */
        struct dentry *c = d_find(dir, name);
        if (c) { inode_put(ino); *out = dget(c); return 0; }
    }
    struct dentry *c = cache ? d_alloc(dir, name, ino) : d_alloc_transient(dir, name, ino);
    if (!c) { inode_put(ino); return -ENOMEM; }
    *out = c;
    return 0;
}

struct dentry *vfs_root(void) { return root_dentry; }

bool vfs_ns_unlock_if_held(void)
{
    if (!current || ns_lock.owner != current) return false;
    mutex_unlock(&ns_lock);
    return true;
}

void vfs_ns_relock(bool was_held)
{
    if (was_held) mutex_lock(&ns_lock);
}

static struct dentry *proc_root(void)
{
    struct task *t = current;
    if (t && t->fs && t->fs->root) return t->fs->root;
    return root_dentry;
}

static struct dentry *proc_cwd(void)
{
    struct task *t = current;
    if (t && t->fs && t->fs->cwd) return t->fs->cwd;
    return root_dentry;
}

/* Follow mounts downward: a dentry with something mounted on it stands
 * for that file system's root. */
static struct dentry *follow_mounts(struct dentry *d)
{
    while (d->mounted) {
        struct dentry *r = dget(d->mounted->root);
        dput(d);
        d = r;
    }
    return d;
}

/* ---- path walk ---- */

static int walk(struct dentry *start, const char *path, int flags,
                struct dentry **out, char *last, int depth);

static int follow_link(struct dentry *dir, struct dentry **link, int depth, int pflags)
{
    if (depth >= 8) return -ELOOP;
    struct inode *li = (*link)->inode;
    if (li->iops && li->iops->get_link) {
        /* A "magic" link (/proc/<pid>/fd/N): it names an object, not a path. */
        int err = -ENOENT;
        struct dentry *res = li->iops->get_link(li, *link, &err);
        if (!res) return err;
        dput(*link);
        *link = res;
        return 0;
    }
    if (!li->iops || !li->iops->readlink) return -EINVAL;
    char *target = kmalloc(PATH_MAX);
    if (!target) return -ENOMEM;
    int64_t n = li->iops->readlink(li, target, PATH_MAX - 1);
    if (n < 0) { kfree(target); return (int)n; }
    target[n] = 0;
    struct dentry *res;
    int r = walk(dir, target, LOOKUP_FOLLOW | (pflags & LOOKUP_NOPERM), &res, NULL, depth + 1);
    kfree(target);
    if (r) return r;
    dput(*link);
    *link = res;
    return 0;
}

static int walk(struct dentry *start, const char *path, int flags,
                struct dentry **out, char *last, int depth)
{
    if (!*path) return -ENOENT;
    size_t plen = strnlen(path, PATH_MAX);
    if (plen >= PATH_MAX) return -ENAMETOOLONG;
    bool trailing_slash = plen > 0 && path[plen - 1] == '/';

    struct dentry *cur = dget(*path == '/' ? proc_root() : start);
    cur = follow_mounts(cur);
    const char *p = path;

    for (;;) {
        while (*p == '/') p++;
        if (!*p) {
            /* Ran out of components (path was "/" or ended in slashes). */
            if (flags & LOOKUP_PARENT) {
                if (last) last[0] = 0;
            }
            break;
        }
        const char *e = p;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - p);
        if (n > NAME_MAX) { dput(cur); return -ENAMETOOLONG; }
        char comp[NAME_MAX + 1];
        memcpy(comp, p, n);
        comp[n] = 0;
        const char *rest = e;
        while (*rest == '/') rest++;
        bool is_last = *rest == 0;

        if (!S_ISDIR(cur->inode->mode)) { dput(cur); return -ENOTDIR; }
        /* Every directory passed through must be searchable. */
        if (!(flags & LOOKUP_NOPERM)) {
            int pr = inode_permission(cur->inode, MAY_EXEC);
            if (pr) { dput(cur); return pr; }
        }

        if (is_last && (flags & LOOKUP_PARENT)) {
            if (strcmp(comp, ".") == 0 || strcmp(comp, "..") == 0) {
                /* "dir/." or "dir/..": not a creatable name. */
                if (last) strlcpy(last, comp, NAME_MAX + 1);
            } else if (last) {
                strlcpy(last, comp, NAME_MAX + 1);
            }
            break;
        }

        if (strcmp(comp, ".") == 0) {
            /* nothing */
        } else if (strcmp(comp, "..") == 0) {
            if (cur != proc_root()) {
                /* Climb out of mounted roots first. */
                while (cur->mnt_root && cur->mnt_root->mountpoint != cur && cur != proc_root()) {
                    struct dentry *mp = dget(cur->mnt_root->mountpoint);
                    dput(cur);
                    cur = mp;
                }
                if (cur != proc_root()) {
                    struct dentry *up = dget(cur->parent);
                    dput(cur);
                    cur = follow_mounts(up);
                }
            }
        } else {
            struct dentry *child;
            int r = d_lookup(cur, comp, &child);
            if (r) { dput(cur); return r; }
            child = follow_mounts(child);
            if (S_ISLNK(child->inode->mode) &&
                (!is_last || (flags & LOOKUP_FOLLOW) || trailing_slash)) {
                r = follow_link(cur, &child, depth, flags);
                if (r) { dput(child); dput(cur); return r; }
                child = follow_mounts(child);
            }
            dput(cur);
            cur = child;
        }
        p = rest;
    }

    if (!(flags & LOOKUP_PARENT) && (trailing_slash || (flags & LOOKUP_DIRECTORY)) &&
        !S_ISDIR(cur->inode->mode)) {
        dput(cur);
        return -ENOTDIR;
    }
    *out = cur;
    return 0;
}

int vfs_lookup_at(struct dentry *start, const char *path, int flags,
                  struct dentry **out, char *last)
{
    mutex_lock(&ns_lock);
    int r = walk(start ? start : proc_cwd(), path, flags, out, last, 0);
    mutex_unlock(&ns_lock);
    return r;
}

int vfs_lookup(const char *path, int flags, struct dentry **out)
{
    return vfs_lookup_at(NULL, path, flags, out, NULL);
}

int vfs_path_of(struct dentry *d, char *buf, size_t len)
{
    if (len < 2) return -ERANGE;
    mutex_lock(&ns_lock);
    struct dentry *root = proc_root();
    char *end = buf + len - 1;
    char *p = end;
    *p = 0;
    struct dentry *cur = d;
    while (cur != root) {
        if (cur->mnt_root && cur->mnt_root->mountpoint != cur) {          /* cross back to the parent tree */
            cur = cur->mnt_root->mountpoint;
            continue;
        }
        if (cur->parent == cur) break;  /* global root (outside a chroot) */
        size_t n = strlen(cur->name);
        if ((size_t)(p - buf) < n + 1) { mutex_unlock(&ns_lock); return -ERANGE; }
        p -= n;
        memcpy(p, cur->name, n);
        *--p = '/';
        cur = cur->parent;
    }
    if (p == end) *--p = '/';
    size_t n = (size_t)(end - p);
    memmove(buf, p, n + 1);
    mutex_unlock(&ns_lock);
    return (int)n;
}

/* ---- creating and removing names ---- */

static int parent_and_name(struct dentry *base, const char *path, struct dentry **dir, char *name,
                           int pflags)
{
    int r = walk(base ? base : proc_cwd(), path, LOOKUP_PARENT | pflags, dir, name, 0);
    if (r) return r;
    if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        dput(*dir);
        return -EEXIST;
    }
    if (!S_ISDIR((*dir)->inode->mode)) { dput(*dir); return -ENOTDIR; }
    return 0;
}

/* A new file is the creator's, in its group or, under a set-group-id
 * directory, in the directory's (and a new directory there is set-group-id
 * too).  ext4 and DittoFS do this as they write the inode; this covers the
 * file systems that keep owners in memory only (tmpfs). */
static void set_new_owner(struct inode *di, struct inode *ni)
{
    const struct cred *c = caller_cred();
    if (!c || !ni) return;
    uint32_t gid = (di->mode & S_ISGID) ? di->gid : c->fsgid;
    if (ni->uid != c->fsuid) ni->uid = c->fsuid;
    if (ni->gid != gid) ni->gid = gid;
    if (S_ISDIR(ni->mode) && (di->mode & S_ISGID) && !(ni->mode & S_ISGID)) ni->mode |= S_ISGID;
}

/* A name just made in dir (create, mkdir, link): its dentry, for the
 * caller.  The tree's lock may have been let go while the file system
 * worked (FUSE), so another may have put the name there meanwhile. */
static struct dentry *d_add_new(struct dentry *dir, const char *name, struct inode *ino)
{
    struct dentry *c = d_find(dir, name);
    if (c && c->inode == ino) { inode_put(ino); return dget(c); }
    if (c && !c->mounted && !c->mnt_root) { c->dead = true; d_prune(c); d_unlink(c); }
    return d_alloc(dir, name, ino);
}

/* Read-only through the file system or through this mount (ns_lock held). */
static bool d_readonly(struct dentry *d);
static uint32_t d_mnt_flags(struct dentry *d);
static bool sb_readonly(struct dentry *d) { return d_readonly(d); }

int vfs_open_at(struct dentry *base, const char *path, uint32_t flags, uint32_t mode,
                struct file **out)
{
    mutex_lock(&ns_lock);
    struct dentry *d = NULL;
    int r;
    bool created = false;
    if (flags & O_CREAT) {
        struct dentry *dir;
        char name[NAME_MAX + 1];
        r = walk(base ? base : proc_cwd(), path, LOOKUP_PARENT, &dir, name, 0);
        if (r) goto out;
        if (!name[0]) { dput(dir); r = -EISDIR; goto out; }
        r = d_lookup(dir, name, &d);
        if (r == 0) {
            d = follow_mounts(d);
            if (flags & O_EXCL) { dput(d); dput(dir); r = -EEXIST; goto out; }
            if (S_ISLNK(d->inode->mode) && !(flags & O_NOFOLLOW)) {
                r = follow_link(dir, &d, 0, 0);
                if (r == -ENOENT) {
                    /* Dangling symlink with O_CREAT: Linux creates the target;
                     * keep it simple and refuse. */
                }
                if (r) { dput(d); dput(dir); goto out; }
            }
            dput(dir);
        } else if (r == -ENOENT) {
            if (sb_readonly(dir)) { dput(dir); r = -EROFS; goto out; }
            struct inode *di = dir->inode, *ni;
            if ((r = landlock_check_make(dir, S_IFREG))) { dput(dir); goto out; }
            r = inode_permission(di, MAY_WRITE | MAY_EXEC);
            if (r) { dput(dir); goto out; }
            if (!di->iops || (!di->iops->create && !di->iops->create_open)) { dput(dir); r = -EPERM; goto out; }
            uint32_t um = current && current->fs ? current->fs->umask : 022;
            uint32_t nm = S_IFREG | (mode & 07777 & ~um);
            r = di->iops->create_open ? di->iops->create_open(di, name, nm, flags, &ni)
                                      : di->iops->create(di, name, nm, 0, &ni);
            if (r) { dput(dir); goto out; }
            set_new_owner(di, ni);
            inode_touch(di, true, true);
            d = d_add_new(dir, name, ni);
            dput(dir);
            if (!d) { r = -ENOMEM; goto out; }
            fsnotify_dir(di, IN_CREATE, 0, name);
            flags &= ~O_TRUNC;
            created = true;
        } else {
            dput(dir);
            goto out;
        }
    } else {
        int lf = (flags & O_NOFOLLOW) ? 0 : LOOKUP_FOLLOW;
        if (flags & O_DIRECTORY) lf |= LOOKUP_DIRECTORY;
        r = walk(base ? base : proc_cwd(), path, lf, &d, NULL, 0);
        if (r) goto out;
    }

    struct inode *ino = d->inode;
    if ((flags & O_NOFOLLOW) && S_ISLNK(ino->mode) && !(flags & O_PATH)) { r = -ELOOP; goto fail; }
    /* A device node on a nodev mount (a user's FUSE file system) opens nothing. */
    if ((S_ISCHR(ino->mode) || S_ISBLK(ino->mode)) && ino->sb && ino->sb->nodev && !(flags & O_PATH)) {
        r = -EACCES;
        goto fail;
    }
    if ((flags & O_DIRECTORY) && !S_ISDIR(ino->mode)) { r = -ENOTDIR; goto fail; }
    uint32_t acc = flags & O_ACCMODE;
    if (S_ISDIR(ino->mode) && (acc != O_RDONLY || (flags & O_TRUNC)) && !(flags & O_PATH)) {
        r = -EISDIR;
        goto fail;
    }
    if (acc != O_RDONLY && sb_readonly(d) && S_ISREG(ino->mode)) { r = -EROFS; goto fail; }
    /* A mount's nodev and noexec (Linux's may_open and do_open_execat) */
    if ((S_ISCHR(ino->mode) || S_ISBLK(ino->mode)) && ((d_mnt_flags(d) & MNT_NODEV) || (ino->sb && ino->sb->nodev)) &&
        !(flags & O_PATH)) {

        r = -EACCES;
        goto fail;
    }
    if ((flags & O_KEXEC) && (d_mnt_flags(d) & MNT_NOEXEC)) { r = -EACCES; goto fail; }

    if (!created && !(flags & O_PATH)) {
        int mask = acc == O_RDONLY ? MAY_READ : acc == O_WRONLY ? MAY_WRITE : MAY_READ | MAY_WRITE;
        if (flags & O_TRUNC) mask |= MAY_WRITE;
        if (flags & O_KEXEC) mask = MAY_EXEC;
        r = inode_permission(ino, mask);
        if (r) goto fail;
    }
    /* Landlock: what the open mode reads or writes (a file just made too) */
    if (!(flags & O_PATH) && (r = landlock_check_open(d, flags))) goto fail;
    flags &= ~O_KEXEC;
    mutex_unlock(&ns_lock);

    if ((flags & O_TRUNC) && S_ISREG(ino->mode) && acc != O_RDONLY) {
        r = vfs_truncate(ino, 0);
        if (r) { dput(d); return r; }
        fsnotify_dentry(d, IN_MODIFY);
    }
    struct file *f = file_open_inode(ino, d, flags);
    dput(d);
    if (IS_ERR(f)) return (int)PTR_ERR(f);
    *out = f;
    return 0;
fail:
    dput(d);
out:
    mutex_unlock(&ns_lock);
    return r;
}

int vfs_open(const char *path, uint32_t flags, uint32_t mode, struct file **out)
{
    return vfs_open_at(NULL, path, flags, mode, out);
}

static int make_node(struct dentry *base, const char *path, uint32_t mode, uint64_t dev,
                     const char *link_target, bool use_umask, bool kernel)
{
    mutex_lock(&ns_lock);
    struct dentry *dir;
    char name[NAME_MAX + 1];
    int r = parent_and_name(base, path, &dir, name, kernel ? LOOKUP_NOPERM : 0);
    if (r) goto out;
    struct dentry *existing = d_find(dir, name);
    struct inode *probe = NULL;
    if (!existing && dir->inode->iops && dir->inode->iops->lookup) {
        int e;
        probe = dir->inode->iops->lookup(dir->inode, name, &e);
    }
    if (existing || probe) {
        if (probe) inode_put(probe);
        r = -EEXIST;
        goto put;
    }
    if (sb_readonly(dir)) { r = -EROFS; goto put; }
    struct inode *di = dir->inode, *ni = NULL;
    if (!kernel && (r = landlock_check_make(dir, link_target ? S_IFLNK : mode))) goto put;
    if (!kernel && (r = inode_permission(di, MAY_WRITE | MAY_EXEC))) goto put;
    uint32_t um = use_umask && current && current->fs ? current->fs->umask : 0;
    if (link_target) {
        r = di->iops && di->iops->symlink ? di->iops->symlink(di, name, link_target, &ni) : -EPERM;
    } else if (S_ISDIR(mode)) {
        r = di->iops && di->iops->mkdir ? di->iops->mkdir(di, name, S_IFDIR | (mode & 07777 & ~um), &ni) : -EPERM;
    } else {
        r = di->iops && di->iops->create ? di->iops->create(di, name, (mode & S_IFMT) | (mode & 07777 & ~um), dev, &ni) : -EPERM;
    }
    if (r) goto put;
    if (!kernel) set_new_owner(di, ni);
    inode_touch(di, true, true);
    struct dentry *nd = d_add_new(dir, name, ni);
    if (nd) dput(nd);
    else r = -ENOMEM;
    if (nd) fsnotify_dir(di, IN_CREATE | (S_ISDIR(ni->mode) ? IN_ISDIR : 0), 0, name);
put:
    dput(dir);
out:
    mutex_unlock(&ns_lock);
    return r;
}

int vfs_mkdir_at(struct dentry *base, const char *path, uint32_t mode)
{
    return make_node(base, path, S_IFDIR | mode, 0, NULL, true, false);
}

int vfs_mknod_at(struct dentry *base, const char *path, uint32_t mode, uint64_t dev)
{
    uint32_t type = mode & S_IFMT;
    if (type == 0) mode |= S_IFREG;
    else if (type == S_IFDIR || type == S_IFLNK) return -EINVAL;
    return make_node(base, path, mode, dev, NULL, true, false);
}

/* Like vfs_mknod_at, but the mode is exact: the kernel's own nodes (devtmpfs,
 * /dev/pts) don't take the umask of whichever process caused them. */
int vfs_mknod_exact(const char *path, uint32_t mode, uint64_t dev)
{
    uint32_t type = mode & S_IFMT;
    if (type == 0 || type == S_IFDIR || type == S_IFLNK) return -EINVAL;
    /* the kernel's own nodes: from the first mount namespace's root, never
     * from the root of whichever process the driver runs for */
    while (*path == '/') path++;
    return make_node(vfs_root(), path, mode, dev, NULL, false, true);
}

int vfs_symlink_at(struct dentry *base, const char *target, const char *path)
{
    if (!*target) return -ENOENT;
    return make_node(base, path, S_IFLNK | 0777, 0, target, true, false);
}

/* ---- one file system seen through several trees ----
 *
 * A bind mount is a dentry tree of its own over inodes another tree shows
 * too (the tree it was bound from).  A name removed through one tree must
 * go from the other's cache as well, or that tree keeps finding it, and
 * keeps its inode, which then is never freed (e2fsck: "deleted inode has
 * zero dtime").  Names are not cached as missing, so new names need
 * nothing.  Only the trees of bind mounts of the same file system are
 * looked at, along the path from the bind's source down to the directory. */

static bool is_ancestor(struct dentry *a, struct dentry *d);

static struct dentry *tree_root(struct dentry *d)
{
    while (d->parent != d) d = d->parent;
    return d;
}

/* Drop the cached subtree under d (what is mounted or in use stays alive
 * through its other references). */
static void d_prune(struct dentry *d)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &d->children) {
        struct dentry *c = deck_entry(pos, struct dentry, sibling);
        if (c->mounted || c->mnt_root) continue;
        d_prune(c);
        d_unlink(c);
    }
}

static void d_forget_in(struct dentry *x, const char *name)
{
    struct dentry *c = x ? d_find(x, name) : NULL;
    if (!c || c->mounted || c->mnt_root) return;
    c->dead = true;
    d_prune(c);
    d_unlink(c);
}

/* Where a dentry is in its file system: a tree that is no other's view
 * (a whole file system's mount, or what is left of one) and the names
 * down from its root.  Bind mounts and the copies a new mount namespace
 * makes are views of other trees (mount->src), so their dentries are
 * placed through those. */
struct dloc { struct dentry *top; const char *names[64]; int n; };

static bool d_place(struct dentry *d, struct dloc *l, int depth)
{
    struct dentry *r = tree_root(d);
    const char *own[64];
    int k = 0;
    for (struct dentry *c = d; c != r; c = c->parent) {
        if (k == 64) return false;
        own[k++] = c->name;
    }
    struct mount *m = r->mnt_root;
    if (m && m->bind && m->src && depth < 8) {
        if (!d_place(m->src, l, depth + 1)) return false;
    } else {
        l->top = r;
        l->n = 0;
    }
    while (k > 0) {
        if (l->n == 64) return false;
        l->names[l->n++] = own[--k];
    }
    return true;
}

static struct dentry *d_descend(struct dentry *x, const struct dloc *l, int from)
{
    for (int i = from; x && i < l->n; i++) x = d_find(x, l->names[i]);
    return x;
}

/* name went from dir: forget it in the other trees of dir's file system.
 * ns_lock held. */
static void d_forget_elsewhere(struct dentry *dir, const char *name)
{
    struct dentry *root = tree_root(dir);
    struct super *sb = dir->inode->sb;
    struct dloc at;
    if (!d_place(dir, &at, 0)) return;
    if (at.top != root) d_forget_in(d_descend(at.top, &at, 0), name);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (m->sb != sb || m->root == root || m->root == at.top) continue;
        struct dloc ml;
        if (!d_place(m->root, &ml, 0) || ml.top != at.top || ml.n > at.n) continue;
        bool prefix = true;
        for (int i = 0; i < ml.n && prefix; i++) prefix = strcmp(ml.names[i], at.names[i]) == 0;
        if (!prefix) continue;
        struct dentry *x = d_descend(m->root, &at, ml.n);
        if (x && x != dir) d_forget_in(x, name);
    }
}


static bool is_mountpoint_or_root(struct dentry *d)
{
    return d->mounted || d->mnt_root || d == root_dentry;
}

/* Remove a name.  kernel: the kernel's own nodes (devtmpfs, /dev/pts),
 * removed for the kernel and not for whichever process caused it (a pty's
 * last master closed by an ordinary user or inside a sandbox): no
 * permission or Landlock checks, as vfs_mknod_exact makes them; and with
 * `only`, only while the name still is that inode (-ESTALE otherwise). */
static int do_unlink(struct dentry *base, const char *path, bool want_dir, bool kernel,
                     const struct inode *only)
{
    mutex_lock(&ns_lock);
    struct dentry *dir, *victim;
    char name[NAME_MAX + 1];
    int r = parent_and_name(base, path, &dir, name, kernel ? LOOKUP_NOPERM : 0);
    if (r) {
        if (r == -EEXIST) r = want_dir ? -EBUSY : -EISDIR;  /* ".", "..", "/" */
        goto out;
    }
    r = d_lookup(dir, name, &victim);
    if (r) goto put_dir;
    struct inode *vi = victim->inode, *di = dir->inode;
    if (is_mountpoint_or_root(victim)) { r = -EBUSY; goto put; }
    if (only && vi != only) { r = -ESTALE; goto put; }
    if (sb_readonly(dir)) { r = -EROFS; goto put; }
    if (!kernel && (r = landlock_check_remove(dir, want_dir))) goto put;
    if (!kernel && (r = may_delete(di, vi))) goto put;
    if (want_dir) {
        if (!S_ISDIR(vi->mode)) { r = -ENOTDIR; goto put; }
        r = di->iops && di->iops->rmdir ? di->iops->rmdir(di, name, vi) : -EPERM;
    } else {
        if (S_ISDIR(vi->mode)) { r = -EISDIR; goto put; }
        r = di->iops && di->iops->unlink ? di->iops->unlink(di, name, vi) : -EPERM;
    }
    if (r == 0) {
        inode_touch(di, true, true);
        victim->dead = true;
        d_unlink(victim);
        d_forget_elsewhere(dir, name);
        /* Linux's order: the link count (IN_ATTRIB), the inode going
         * (IN_DELETE_SELF, IN_IGNORED), then the name (IN_DELETE). */
        if (!want_dir) fsnotify_inode(vi, IN_ATTRIB);
        if (want_dir || vi->nlink == 0) fsnotify_removed(vi);
        fsnotify_dir(di, IN_DELETE | (want_dir ? IN_ISDIR : 0), 0, name);
    }
put:
    dput(victim);
put_dir:
    dput(dir);
out:
    mutex_unlock(&ns_lock);
    return r;
}

int vfs_unlink_at(struct dentry *base, const char *path, bool want_dir)
{
    return do_unlink(base, path, want_dir, false, NULL);
}

/* The other half of vfs_mknod_exact: the kernel's own node at path, from
 * the first mount namespace's root, whoever the caller is; only while it
 * still is `only`, when that is given. */
int vfs_unlink_exact(const char *path, const struct inode *only)
{
    while (*path == '/') path++;
    return do_unlink(vfs_root(), path, false, true, only);
}

int vfs_link_at(struct dentry *obase, const char *opath, struct dentry *nbase,
                const char *npath, int flags)
{
    mutex_lock(&ns_lock);
    struct dentry *src, *dir;
    char name[NAME_MAX + 1];
    int r = walk(obase ? obase : proc_cwd(), opath,
                 (flags & AT_SYMLINK_FOLLOW) ? LOOKUP_FOLLOW : 0, &src, NULL, 0);
    if (r) goto out;
    if (S_ISDIR(src->inode->mode)) { r = -EPERM; goto put_src; }
    r = parent_and_name(nbase, npath, &dir, name, 0);
    if (r) goto put_src;
    /* within one mount, as Linux: not across bind mounts of the same file system */
    if (dir->inode->sb != src->inode->sb || tree_root(dir) != tree_root(src)) { r = -EXDEV; goto put_dir; }
    if (sb_readonly(dir)) { r = -EROFS; goto put_dir; }
    struct dentry *ex;
    if (d_lookup(dir, name, &ex) == 0) { dput(ex); r = -EEXIST; goto put_dir; }
    struct inode *di = dir->inode;
    if ((r = landlock_check_link(src, dir))) goto put_dir;
    if ((r = inode_permission(di, MAY_WRITE | MAY_EXEC))) goto put_dir;
    r = di->iops && di->iops->link ? di->iops->link(di, name, src->inode) : -EPERM;
    if (r == 0) {
        inode_touch(src->inode, false, true);
        struct dentry *nd = d_add_new(dir, name, inode_get(src->inode));
        if (nd) dput(nd);
        fsnotify_inode(src->inode, IN_ATTRIB);
        fsnotify_dir(di, IN_CREATE, 0, name);
    }
put_dir:
    dput(dir);
put_src:
    dput(src);
out:
    mutex_unlock(&ns_lock);
    return r;
}

static bool is_ancestor(struct dentry *a, struct dentry *d)
{
    for (struct dentry *c = d; ; c = c->parent) {
        if (c == a) return true;
        if (c->parent == c) return false;
    }
}

int vfs_rename_at(struct dentry *obase, const char *opath, struct dentry *nbase,
                  const char *npath)
{
    mutex_lock(&ns_lock);
    struct dentry *odir, *ndir, *src, *dst = NULL;
    char oname[NAME_MAX + 1], nname[NAME_MAX + 1];
    int r = parent_and_name(obase, opath, &odir, oname, 0);
    if (r) { if (r == -EEXIST) r = -EBUSY; goto out; }
    r = parent_and_name(nbase, npath, &ndir, nname, 0);
    if (r) { if (r == -EEXIST) r = -EBUSY; goto put_odir; }
    r = d_lookup(odir, oname, &src);
    if (r) goto put_ndir;
    if (is_mountpoint_or_root(src)) { r = -EBUSY; goto put_src; }
    if (odir->inode->sb != ndir->inode->sb || tree_root(odir) != tree_root(ndir)) { r = -EXDEV; goto put_src; }
    if (sb_readonly(odir)) { r = -EROFS; goto put_src; }
    if (S_ISDIR(src->inode->mode) && is_ancestor(src, ndir)) { r = -EINVAL; goto put_src; }
    if (d_lookup(ndir, nname, &dst) != 0) dst = NULL;
    /* Landlock once both names are found, as Linux's security_path_rename */
    if ((r = landlock_check_rename(odir, src, ndir, dst))) goto put_dst;
    if (dst) {
        if (dst == src) {
            /* The same name, or (FAT, exFAT) another case of it: then
             * the file system changes how the name is written. */
            bool recase = src->inode->sb->fold_case && odir == ndir && strcmp(oname, nname) != 0;
            if (!recase) { r = 0; goto put_dst; }   /* same file: no-op */
            dput(dst);
            dst = NULL;
        }
        if (dst && is_mountpoint_or_root(dst)) { r = -EBUSY; goto put_dst; }
        if (dst && S_ISDIR(src->inode->mode) && !S_ISDIR(dst->inode->mode)) { r = -ENOTDIR; goto put_dst; }
        if (dst && !S_ISDIR(src->inode->mode) && S_ISDIR(dst->inode->mode)) { r = -EISDIR; goto put_dst; }
    } else {
        dst = NULL;
    }
    struct inode *oi = odir->inode;
    /* Both directories must be writable, the sticky bit kept, and a
     * directory moving elsewhere must be writable itself (its ".."). */
    if ((r = may_delete(oi, src->inode))) goto put_dst;
    if (dst) r = may_delete(ndir->inode, dst->inode);
    else r = inode_permission(ndir->inode, MAY_WRITE | MAY_EXEC);
    if (r) goto put_dst;
    if (S_ISDIR(src->inode->mode) && odir != ndir && (r = inode_permission(src->inode, MAY_WRITE))) goto put_dst;
    r = oi->iops && oi->iops->rename
        ? oi->iops->rename(oi, oname, ndir->inode, nname, dst ? dst->inode : NULL) : -EPERM;
    if (r == 0) {
        if (dst) { dst->dead = true; d_unlink(dst); }
        /* Another name for the new place may have been cached while a
         * FUSE daemon worked (ns_lock let go): it is stale now. */
        struct dentry *other = d_find(ndir, nname);
        if (other && other != src && !other->mounted && !other->mnt_root) {
            other->dead = true;
            d_prune(other);
            d_unlink(other);
        }
        /* Move the dentry: unlink from the old parent, relink under the new
         * (unless it went meanwhile). */
        if (deck_node_linked(&src->sibling) && src->parent == odir) {
            deck_remove(&odir->children, &src->sibling);
            uint64_t nf = spin_lock_irqsave(&dentry_name_lock);
            strlcpy(src->name, nname, sizeof src->name);
            struct dentry *oldp = src->parent;
            src->parent = dget(ndir);
            spin_unlock_irqrestore(&dentry_name_lock, nf);
            deck_push_back(&ndir->children, &src->sibling);
            dput(oldp);
        }
        inode_touch(oi, true, true);
        d_forget_elsewhere(odir, oname);
        d_forget_elsewhere(ndir, nname);
        if (ndir->inode != oi) inode_touch(ndir->inode, true, true);
        if (fsnotify_active()) {
            /* Linux's order: IN_MOVED_FROM and IN_MOVED_TO (one cookie), the
             * replaced file's link count, the moved inode, and last the
             * replaced file going. */
            struct inode *si = src->inode, *vi = dst ? dst->inode : NULL;
            uint32_t isdir = S_ISDIR(si->mode) ? IN_ISDIR : 0;
            uint32_t cookie = fsnotify_cookie();
            fsnotify_dir(oi, IN_MOVED_FROM | isdir, cookie, oname);
            fsnotify_dir(ndir->inode, IN_MOVED_TO | isdir, cookie, nname);
            if (vi && !S_ISDIR(vi->mode)) fsnotify_inode(vi, IN_ATTRIB);
            fsnotify_inode(si, IN_MOVE_SELF);
            if (vi && (S_ISDIR(vi->mode) || vi->nlink == 0)) fsnotify_removed(vi);
        }
    }
put_dst:
    if (dst) dput(dst);
put_src:
    dput(src);
put_ndir:
    dput(ndir);
put_odir:
    dput(odir);
out:
    mutex_unlock(&ns_lock);
    return r;
}

int64_t vfs_readlink_at(struct dentry *base, const char *path, char *buf, uint64_t len)
{
    struct dentry *d;
    int r = vfs_lookup_at(base, path, 0, &d, NULL);
    if (r) return r;
    struct inode *ino = d->inode;
    int64_t n = -EINVAL;
    if (S_ISLNK(ino->mode) && ino->iops && ino->iops->readlink)
        n = ino->iops->readlink(ino, buf, len);
    dput(d);
    return n;
}

int vfs_truncate(struct inode *ino, uint64_t size)
{
    if (S_ISDIR(ino->mode)) return -EISDIR;
    if (!S_ISREG(ino->mode)) return -EINVAL;
    if (ino->sb && ino->sb->readonly) return -EROFS;
    if (!ino->iops || !ino->iops->truncate) return -EPERM;
    mutex_lock(&ino->lock);
    int r = ino->iops->truncate(ino, size);
    mutex_unlock(&ino->lock);
    if (r == 0) inode_touch(ino, true, true);
    return r;
}

void vfs_fill_stat(struct inode *ino, struct linux_stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_dev = ino->sb ? ino->sb->dev : 0;
    st->st_ino = ino->ino;
    st->st_nlink = ino->nlink;
    st->st_mode = ino->mode;
    st->st_uid = from_kuid_munged(current_user_ns(), ino->uid);    /* as the caller's namespace names it */
    st->st_gid = from_kgid_munged(current_user_ns(), ino->gid);
    st->st_rdev = ino->rdev;
    st->st_size = (int64_t)ino->size;
    st->st_blksize = 4096;
    st->st_blocks = ino->blocks || (ino->sb && ino->sb->exact_blocks) ? (int64_t)ino->blocks
                                                                     : (int64_t)((ino->size + 511) / 512);
    st->st_atime = ino->atime;
    st->st_mtime = ino->mtime;
    st->st_ctime = ino->ctime;
    st->st_atime_nsec = ino->atime_ns;
    st->st_mtime_nsec = ino->mtime_ns;
    st->st_ctime_nsec = ino->ctime_ns;
}

int vfs_getattr(struct inode *ino, struct linux_stat *st)
{
    if (ino->iops && ino->iops->getattr) {
        int r = ino->iops->getattr(ino);
        if (r) return r;
    }
    vfs_fill_stat(ino, st);
    return 0;
}

/* ---- mounting ---- */

void fs_register(struct fs_type *t)
{
    deck_node_init(&t->node);
    deck_push_back(&fs_types, &t->node);
}

void for_each_fs_type(void (*fn)(const struct fs_type *t, void *arg), void *arg)
{
    /* Types are registered at boot and never removed. */
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &fs_types) fn(deck_entry(pos, struct fs_type, node), arg);
}

static struct fs_type *fs_find(const char *name)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &fs_types) {
        struct fs_type *t = deck_entry(pos, struct fs_type, node);
        if (strcmp(t->name, name) == 0) return t;
        size_t n = strlen(t->name);
        if (t->subtypes && strncmp(t->name, name, n) == 0 && name[n] == '.' && name[n + 1]) return t;
    }
    return NULL;
}

/* mount(2)'s flags (Linux's MS_*) */
#define MS_RDONLY      0x1
#define MS_NOSUID      0x2
#define MS_NODEV       0x4
#define MS_NOEXEC      0x8
#define MS_REMOUNT     0x20
#define MS_NOSYMFOLLOW 0x100
#define MS_NOATIME     0x400
#define MS_NODIRATIME  0x800
#define MS_BIND        0x1000
#define MS_MOVE        0x2000
#define MS_REC         0x4000
#define MS_SILENT      0x8000
#define MS_UNBINDABLE  (1u << 17)
#define MS_PRIVATE     (1u << 18)
#define MS_SLAVE       (1u << 19)
#define MS_SHARED      (1u << 20)
#define MS_RELATIME    (1u << 21)
#define MS_STRICTATIME (1u << 24)
#define MS_PROPAGATION (MS_UNBINDABLE | MS_PRIVATE | MS_SLAVE | MS_SHARED)
#define MNT_LOCKABLE   (MNT_RDONLY | MNT_NOSUID | MNT_NODEV | MNT_NOEXEC | MNT_NOATIME | \
                        MNT_NODIRATIME | MNT_RELATIME | MNT_STRICTATIME)

/* ---- mount namespaces ----
 *
 * Every namespace has its own mounts: struct mounts with their own dentry
 * trees over the same file systems (as bind mounts always had), hung at
 * dentries of each other's trees.  CLONE_NEWNS copies the caller's tree
 * of mounts; a process sees only its namespace's mounts, from its root.
 * The rules are Linux's:
 *
 *   - mount, umount and pivot_root need CAP_SYS_ADMIN over the user
 *     namespace that owns the mount namespace, and act on mounts of the
 *     caller's own namespace only;
 *   - a namespace made by a less privileged user namespace gets its mounts
 *     locked: the copies may not be unmounted one by one (revealing what a
 *     mount hid), their read-only, nosuid, nodev, noexec and atime flags
 *     may not be cleared, and a bind of a directory with such a mount below
 *     it must be recursive;
 *   - there, only file systems a user may make are mounted anew (tmpfs,
 *     ramfs, proc for its pid namespace, devpts as a new instance), and
 *     never with device nodes working;
 *   - bind mounts take their source's flags; MS_REMOUNT|MS_BIND changes
 *     one mount's flags (read-only, nosuid, nodev, noexec, atime), which
 *     the checks for writing, device nodes, set-user-id and executing obey.
 *
 * Propagation: MS_PRIVATE, MS_SLAVE, MS_SHARED and MS_UNBINDABLE are taken
 * and shown in mountinfo, but no mount or unmount propagates between peers
 * or to slaves: every mount behaves as private.  For the sandboxes (which
 * make everything slave or private before they start) that is what they
 * ask for; a namespace that wants mounts from outside to appear does not
 * get them.  Unbindable mounts are not carried by recursive binds. */

struct mnt_ns {
    int refs;
    struct user_ns *user_ns;        /* owner; NULL for the first namespace */
    struct dentry *root;            /* the root mount's root */
    uint64_t ino;
    int nmounts;
};

static struct mnt_ns first_mnt_ns = { .refs = 1, .ino = 0xF0000001u };
static int next_mnt_id = 20;
static int next_group = 1;
#define MNT_NS_MAX_MOUNTS 4096          /* Linux's fs.mount-max, roughly */

static struct mnt_ns *task_mntns(struct task *t)
{
    struct nsproxy *p = task_nsproxy(t);
    return p->mnt ? p->mnt : &first_mnt_ns;
}

static struct mnt_ns *cur_mntns(void) { return current ? task_mntns(current) : &first_mnt_ns; }
static struct user_ns *mntns_owner(struct mnt_ns *ns) { return ns->user_ns ? ns->user_ns : &init_user_ns; }
static bool may_mount(void) { return ns_capable(mntns_owner(cur_mntns()), CAP_SYS_ADMIN); }

struct mount *vfs_mount_of(struct dentry *d) { return d ? tree_root(d)->mnt_root : NULL; }

/* ns_lock held: the flags of the mount d is seen through. */
static uint32_t d_mnt_flags(struct dentry *d)
{
    struct mount *m = vfs_mount_of(d);
    return m ? m->flags : 0;
}

static bool d_readonly(struct dentry *d)
{
    if (d->inode && d->inode->sb && d->inode->sb->readonly) return true;
    return d_mnt_flags(d) & MNT_RDONLY;
}

bool vfs_dentry_readonly(struct dentry *d)
{
    mutex_lock(&ns_lock);
    bool r = d_readonly(d);
    mutex_unlock(&ns_lock);
    return r;
}

bool vfs_dentry_mnt_flag(struct dentry *d, uint32_t flag)
{
    if (!d) return false;
    mutex_lock(&ns_lock);
    bool r = d_mnt_flags(d) & flag;
    mutex_unlock(&ns_lock);
    return r;
}


/* Is mount m in the caller's namespace? (Linux's check_mnt) */
static bool mnt_here(struct mount *m) { return m && m->ns == cur_mntns(); }

static struct mount *mnt_alloc(struct super *sb, struct inode *root, const char *source, struct mnt_ns *ns)
{
    if (ns->nmounts >= MNT_NS_MAX_MOUNTS) return NULL;
    struct mount *m = kzalloc(sizeof *m);
    if (!m) return NULL;
    m->root = d_alloc(NULL, "/", inode_get(root));
    if (!m->root) { inode_put(root); kfree(m); return NULL; }
    m->root->refs = 1;                  /* the mount's */
    m->root->mnt_root = m;
    m->sb = sb;
    strlcpy(m->source, source, sizeof m->source);
    deck_node_init(&m->node);
    m->id = next_mnt_id++;
    m->ns = ns;
    m->flags = MNT_RELATIME;
    ns->nmounts++;
    deck_push_back(&mounts, &m->node);
    return m;
}

/* Hang m at mp (taking over the caller's reference to mp), on top of
 * whatever is mounted there already.  A mount point from a file system
 * that keeps no dentries (/proc) is linked into its parent so lookups
 * find it again. */
static void mnt_attach(struct mount *m, struct dentry *mp)
{
    while (mp->mounted) {
        struct dentry *top = dget(mp->mounted->root);
        dput(mp);
        mp = top;
    }
    if (!deck_node_linked(&mp->sibling) && mp->parent != mp) {
        deck_push_back(&mp->parent->children, &mp->sibling);
        dget(mp);                       /* the tree's */
        m->pinned = true;
    }
    mp->mounted = m;
    m->mountpoint = mp;
}

/* Take m off its mount point (and let go of the reference to it unless
 * keep).  A detached mount points at itself, so ".." stops there. */
static void mnt_unhook(struct mount *m, bool keep)
{
    struct dentry *mp = m->mountpoint;
    if (!mp || mp == m->root) return;
    if (mp->mounted == m) mp->mounted = NULL;
    if (m->pinned && !mp->mounted) {
        m->pinned = false;
        d_unlink(mp);
    }
    m->mountpoint = m->root;
    if (!keep) dput(mp);
}

static void mnt_leave_ns(struct mount *m)
{
    if (m->ns) m->ns->nmounts--;
    m->ns = NULL;
    if (deck_node_linked(&m->node)) deck_remove(&mounts, &m->node);
}

/* The names from `top` down to d (d at or below top in one tree): their
 * count, or -1 if there are too many or d is not below top. */
static int names_from(struct dentry *top, struct dentry *d, const char **names, int max)
{
    int n = 0;
    for (struct dentry *c = d; c != top; c = c->parent) {
        if (c->parent == c || n == max) return -1;
        names[n++] = c->name;
    }
    return n;
}

/* The dentry the names lead to from `top` (looked up, so it exists), a
 * reference; NULL if it does not. */
static struct dentry *walk_names(struct dentry *top, const char **names, int n)
{
    struct dentry *cur = dget(top);
    while (n > 0) {
        struct dentry *c;
        if (!cur->inode || !S_ISDIR(cur->inode->mode) || d_lookup(cur, names[--n], &c)) {
            dput(cur);
            return NULL;
        }
        dput(cur);
        cur = c;
    }
    return cur;
}

/* A copy of mount m for namespace ns (or a bind's view of it). */
static struct mount *mnt_clone(struct mount *m, struct mnt_ns *ns, struct dentry *at, bool lock)
{
    struct mount *c = mnt_alloc(m->sb, at->inode, m->source, ns);
    if (!c) return NULL;
    c->bind = true;
    c->src = dget(at);                  /* the view it mirrors, for name changes */
    c->flags = m->flags;
    c->propagation = m->propagation == MNT_UNBINDABLE ? MNT_PRIVATE : m->propagation;
    c->group = m->group;
    c->locked = m->locked || lock;
    c->lock_flags = m->lock_flags | (lock ? m->flags & MNT_LOCKABLE : 0);
    return c;
}

struct mnt_pair { struct mount *from, *to; };
struct mnt_map { struct mnt_pair *v; int n, cap; };

static void map_add(struct mnt_map *map, struct mount *from, struct mount *to)
{
    if (!map) return;
    if (map->n == map->cap) {
        int cap = map->cap ? map->cap * 2 : 16;
        struct mnt_pair *nv = krealloc(map->v, (size_t)cap * sizeof *nv);
        if (!nv) return;
        map->v = nv;
        map->cap = cap;
    }
    map->v[map->n++] = (struct mnt_pair){ from, to };
}

/* The mounts of src's namespace that hang inside src's tree at or below
 * `top`: copy each into dst's tree at the same place, and theirs below
 * them.  bind: a recursive bind (unbindable mounts stay behind). */
static int copy_children(struct mount *src, struct dentry *top, struct mount *dst, struct mnt_ns *ns,
                         bool lock, bool bind, struct mnt_map *map, int depth)
{
    if (depth > 64) return -ELOOP;
    /* first the list as it is: the copies join it as they are made */
    int n = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *c = deck_entry(pos, struct mount, node);
        if (c != src && c->ns == src->ns && c->ns && c->mountpoint && vfs_mount_of(c->mountpoint) == src &&
            is_ancestor(top, c->mountpoint))
            n++;
    }
    if (!n) return 0;
    struct mount **kids = kmalloc((size_t)n * sizeof *kids);
    if (!kids) return -ENOMEM;
    int k = 0;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *c = deck_entry(pos, struct mount, node);
        if (k < n && c != src && c->ns == src->ns && c->ns && c->mountpoint &&
            vfs_mount_of(c->mountpoint) == src && is_ancestor(top, c->mountpoint))
            kids[k++] = c;
    }
    int r = 0;
    for (int i = 0; i < k && !r; i++) {
        struct mount *c = kids[i];
        if (bind && c->propagation == MNT_UNBINDABLE) continue;
        const char *names[64];
        int nn = names_from(top, c->mountpoint, names, 64);
        if (nn < 0) continue;
        struct dentry *mp = walk_names(dst->root, names, nn);
        if (!mp) continue;                  /* its directory is gone there */
        struct mount *cc = mnt_clone(c, ns, c->root, lock);
        if (!cc) { dput(mp); r = -ENOMEM; break; }
        mnt_attach(cc, mp);
        map_add(map, c, cc);
        r = copy_children(c, c->root, cc, ns, lock, bind, map, depth + 1);
    }
    kfree(kids);
    return r;
}

/* Is a locked mount hanging inside m's tree at or below d? */
static bool has_locked_children(struct mount *m, struct dentry *d)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *c = deck_entry(pos, struct mount, node);
        if (c != m && c->locked && c->ns == m->ns && c->mountpoint && vfs_mount_of(c->mountpoint) == m &&
            is_ancestor(d, c->mountpoint))
            return true;
    }
    return false;
}

/* The dentry that stands for d (in a mount of the old namespace) in the
 * copy; d itself (a new reference) when it has none. */
static struct dentry *translate(struct dentry *d, struct mnt_map *map)
{
    struct mount *m = vfs_mount_of(d);
    for (int i = 0; m && i < map->n; i++) {
        if (map->v[i].from != m) continue;
        const char *names[64];
        int n = names_from(m->root, d, names, 64);
        struct dentry *nd = n < 0 ? NULL : walk_names(map->v[i].to->root, names, n);
        return nd ? nd : dget(map->v[i].to->root);
    }
    return dget(d);
}

struct mnt_ns *mntns_get(struct mnt_ns *ns)
{
    if (ns && ns != &first_mnt_ns) __atomic_add_fetch(&ns->refs, 1, __ATOMIC_RELAXED);
    return ns;
}

static bool subtree_busy(struct dentry *d, int extra);
static void release_super(struct super *sb, bool detach);

/* The namespace is gone: its mounts go as umount does, or (if something
 * still uses one) as umount -l does. */
void mntns_put(struct mnt_ns *ns)
{
    if (!ns || ns == &first_mnt_ns || __atomic_sub_fetch(&ns->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    mutex_lock(&ns_lock);
    for (;;) {
        struct mount *m = NULL;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &mounts) {
            struct mount *c = deck_entry(pos, struct mount, node);
            if (c->ns == ns) m = c;         /* the last: children before parents */
        }
        if (!m) break;
        mnt_leave_ns(m);
        mnt_unhook(m, false);
        d_prune(m->root);
        bool busy = subtree_busy(m->root, 1);
        if (m->src) { dput(m->src); m->src = NULL; }
        struct super *sb = m->sb;
        mutex_unlock(&ns_lock);
        release_super(sb, busy);
        mutex_lock(&ns_lock);
    }
    mutex_unlock(&ns_lock);
    userns_put(ns->user_ns);
    kfree(ns);
}

struct mnt_ns *mntns_copy(struct mnt_ns *old, struct user_ns *user, struct fs_ctx *fs, int *err)
{
    if (!old) old = &first_mnt_ns;
    struct mnt_ns *ns = kzalloc(sizeof *ns);
    if (!ns) { *err = -ENOMEM; return NULL; }
    ns->refs = 1;
    ns->user_ns = user == &init_user_ns ? NULL : userns_get(user);
    ns->ino = ns_alloc_ino();
    /* a less privileged owner gets the mounts locked */
    bool lock = mntns_owner(old) != user;
    mutex_lock(&ns_lock);
    struct mount *r0 = old->root->mnt_root;
    struct mnt_map map = { 0 };
    int r = -ENOMEM;
    struct mount *nr = r0 ? mnt_clone(r0, ns, r0->root, false) : NULL;
    if (nr) {
        if (lock) nr->lock_flags |= r0->flags & MNT_LOCKABLE;
        nr->locked = false;
        nr->mountpoint = nr->root;
        ns->root = nr->root;
        map_add(&map, r0, nr);
        r = copy_children(r0, r0->root, nr, ns, lock, false, &map, 0);
    }
    if (r) {
        mutex_unlock(&ns_lock);
        kfree(map.v);
        if (!nr) { userns_put(ns->user_ns); kfree(ns); *err = r; return NULL; }
        mntns_put(ns);
        *err = r;
        return NULL;
    }
    /* the caller's root and working directory move into the copy */
    if (fs) {
        spin_lock(&fs->lock);
        struct dentry *oroot = fs->root, *ocwd = fs->cwd;
        spin_unlock(&fs->lock);
        struct dentry *nroot = translate(oroot, &map), *ncwd = translate(ocwd, &map);
        spin_lock(&fs->lock);
        fs->root = nroot;
        fs->cwd = ncwd;
        spin_unlock(&fs->lock);
        dput(oroot);
        dput(ocwd);
    }
    mutex_unlock(&ns_lock);
    kfree(map.v);
    return ns;
}

uint64_t mntns_ino(struct mnt_ns *ns) { return (ns ? ns : &first_mnt_ns)->ino; }
struct user_ns *mntns_user_ns(struct mnt_ns *ns) { return mntns_owner(ns ? ns : &first_mnt_ns); }

int mntns_install(struct mnt_ns *ns, struct fs_ctx *fs)
{
    if (!ns) ns = &first_mnt_ns;
    fs_ctx_set_dir(fs, true, dget(ns->root));
    fs_ctx_set_dir(fs, false, dget(ns->root));
    return 0;
}

bool fs_chrooted(struct fs_ctx *fs, struct mnt_ns *ns)
{
    if (!ns) ns = &first_mnt_ns;
    return fs && fs->root != ns->root;
}

/* ---- the calls ---- */

/* mount --bind: the directory or file `source` seen again at target.  The
 * view has its own dentries over the same inodes and the source mount's
 * flags; MS_REC carries the mounts below the source along. */
static int bind_mount(const char *source, const char *target, uint32_t flags)
{
    struct dentry *src, *mp;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), source, LOOKUP_FOLLOW, &src, NULL, 0);
    if (!r) {
        r = walk(proc_cwd(), target, LOOKUP_FOLLOW, &mp, NULL, 0);
        if (r) dput(src);
    }
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *sm = vfs_mount_of(src), *tm = vfs_mount_of(mp);
    /* a directory on a directory, anything else on anything else */
    if (S_ISDIR(src->inode->mode) != S_ISDIR(mp->inode->mode)) r = S_ISDIR(src->inode->mode) ? -ENOTDIR : -EINVAL;
    /* both in the caller's namespace (not another's, not a detached tree) */
    else if (!sm || !tm || !mnt_here(tm) || !mnt_here(sm)) r = -EINVAL;
    else if (sm->propagation == MNT_UNBINDABLE) r = -EINVAL;
    else if (!(flags & MS_REC) && has_locked_children(sm, src)) r = -EINVAL;
    if (r) { dput(src); dput(mp); mutex_unlock(&ns_lock); return r; }
    struct mount *m = mnt_clone(sm, cur_mntns(), src, false);
    if (!m) { dput(src); dput(mp); mutex_unlock(&ns_lock); return -ENOMEM; }
    m->locked = false;
    strlcpy(m->source, sm->source, sizeof m->source);
    /* the mounts below first, so that the new one is not among them */
    if (flags & MS_REC) r = copy_children(sm, src, m, cur_mntns(), false, true, NULL, 0);
    mnt_attach(m, mp);
    dput(src);

    mutex_unlock(&ns_lock);
    return r;
}

/* mount -o remount: the file system read-only or read-write (with
 * MS_BIND: this mount's own flags only). */
static int remount(const char *target, uint32_t flags)
{
    struct dentry *d;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), target, LOOKUP_FOLLOW, &d, NULL, 0);
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m = d->mnt_root;
    uint32_t nf = flags & (MNT_RDONLY | MNT_NOSUID | MNT_NODEV | MNT_NOEXEC | MNT_NOSYMFOLLOW |
                           MNT_NOATIME | MNT_NODIRATIME | MNT_STRICTATIME);
    if (!(nf & (MNT_NOATIME | MNT_STRICTATIME))) nf |= MNT_RELATIME;
    if (!m || d != m->root || !mnt_here(m)) r = -EINVAL;
    /* what a more privileged namespace set stays set */
    else if ((m->lock_flags & MNT_LOCKABLE & ~MNT_RELATIME) & ~nf) r = -EPERM;
    else if ((m->lock_flags & (MNT_NOATIME | MNT_NODIRATIME | MNT_RELATIME | MNT_STRICTATIME)) &&
             ((m->flags ^ nf) & (MNT_NOATIME | MNT_RELATIME | MNT_STRICTATIME)))
        r = -EPERM;
    else if (!(flags & MS_BIND)) {
        /* the file system itself: CAP_SYS_ADMIN over its owner */
        struct user_ns *owner = m->sb->user_ns ? m->sb->user_ns : &init_user_ns;
        if (!ns_capable(owner, CAP_SYS_ADMIN)) r = -EPERM;
        else {
            const struct super_ops *ops = m->sb->ops;
            if (flags & MS_RDONLY) {
                if (ops && ops->remount) ops->remount(m->sb, true);
                else if (ops && ops->sync) ops->sync(m->sb);
                m->sb->readonly = true;
            } else if (m->sb->readonly) {
                /* back to read-write, when the file system can */
                r = ops && ops->remount ? ops->remount(m->sb, false) : -EROFS;
                if (!r) m->sb->readonly = false;
            }
        }
    }
    if (!r) m->flags = nf;
    dput(d);
    mutex_unlock(&ns_lock);
    return r;
}

/* MS_SHARED, MS_PRIVATE, MS_SLAVE, MS_UNBINDABLE (MS_REC: the whole
 * subtree).  Recorded; see the namespace notes above. */
static void set_type(struct mount *m, int type, bool rec, int depth)
{
    if (type == MNT_SHARED) {
        if (m->propagation != MNT_SHARED || !m->group) m->group = next_group++;
    } else if (type != MNT_SLAVE || m->propagation != MNT_SHARED) {
        m->group = 0;
    } else {
        /* a slave of its old group: with no propagation, it keeps no peers */
        m->group = 0;
    }
    /* a private mount made slave stays private (it has no master) */
    if (!(type == MNT_SLAVE && m->propagation == MNT_PRIVATE)) m->propagation = (uint8_t)type;
    if (!rec || depth > 64) return;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *c = deck_entry(pos, struct mount, node);
        if (c != m && c->ns == m->ns && c->mountpoint && c->mountpoint != c->root && vfs_mount_of(c->mountpoint) == m)
            set_type(c, type, true, depth + 1);
    }
}

static int change_type(const char *target, uint32_t flags)
{
    uint32_t t = flags & MS_PROPAGATION;
    if (t & (t - 1)) return -EINVAL;                /* one at a time */
    int type = t == MS_SHARED ? MNT_SHARED : t == MS_SLAVE ? MNT_SLAVE :
               t == MS_UNBINDABLE ? MNT_UNBINDABLE : MNT_PRIVATE;
    struct dentry *d;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), target, LOOKUP_FOLLOW, &d, NULL, 0);
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m = d->mnt_root;
    if (!m || d != m->root || !mnt_here(m)) r = -EINVAL;
    else set_type(m, type, flags & MS_REC, 0);
    dput(d);
    mutex_unlock(&ns_lock);
    return r;
}

static int move_mount(const char *source, const char *target);

/* Is a whole proc file system mounted in ns, nothing that a more privileged
 * namespace mounted over any part of it (a locked mount), and no locked flag that a mount with `flags` would not keep?
 * ns_lock held. */
static bool proc_fully_visible(struct mnt_ns *ns, uint32_t flags)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (m->ns != ns || strcmp(m->sb->type, "proc") != 0 || m->root->inode != m->sb->root) continue;
        uint32_t need = m->lock_flags & (MNT_RDONLY | MNT_NOSUID | MNT_NODEV | MNT_NOEXEC);
        if (need & ~flags) continue;
        bool covered = false;
        struct deck_node *p2, *t2;
        deck_for_each(p2, t2, &mounts) {
            struct mount *c = deck_entry(p2, struct mount, node);
            if (c != m && c->ns == ns && c->locked && c->mountpoint && c->mountpoint != c->root &&
                vfs_mount_of(c->mountpoint) == m)
                covered = true;
        }
        if (!covered) return true;
    }
    return false;
}

/* What a user namespace's root may mount anew. */

static bool userns_mountable(const char *type)
{
    return !strcmp(type, "tmpfs") || !strcmp(type, "ramfs") || !strcmp(type, "proc") ||
           !strcmp(type, "devpts") ||
           !strcmp(type, "fuse") || !strncmp(type, "fuse.", 5);   /* ids in the namespace's terms (fs/fuse) */
}

int vfs_mount(const char *source, const char *target, const char *fstype, uint32_t flags,
              const void *data)
{
    if ((flags & 0xffff0000u) == 0xC0ED0000u) flags &= 0xffff;     /* MS_MGC_VAL */
    if (root_dentry && current && current->group && !may_mount()) return -EPERM;
    if ((flags & (MS_REMOUNT | MS_BIND)) == (MS_REMOUNT | MS_BIND)) return remount(target, flags);
    if (flags & MS_REMOUNT) return remount(target, flags);
    if ((flags & MS_BIND) && root_dentry) return bind_mount(source, target, flags);
    if ((flags & MS_PROPAGATION) && root_dentry) return change_type(target, flags);
    if ((flags & MS_MOVE) && root_dentry) return move_mount(source, target);
    struct fs_type *t = fs_find(fstype);
    if (!t) return -ENODEV;
    struct mnt_ns *ns = cur_mntns();
    bool userns = mntns_owner(ns) != &init_user_ns;
    if (userns && !userns_mountable(fstype)) return -EPERM;
    /* /proc shows the caller's pid namespace: its owner decides */
    if (!strcmp(fstype, "proc") && current && current->group &&
        !ns_capable(task_pidns(current)->user_ns, CAP_SYS_ADMIN))
        return -EPERM;
    /* ...and from a user namespace only where a whole /proc can be seen
     * already, with nothing a more privileged namespace mounted over any
     * of it and no lock this mount would undo (Linux's mount_too_revealing) */
    if (userns && !strcmp(fstype, "proc")) {
        mutex_lock(&ns_lock);
        bool visible = proc_fully_visible(ns, flags);
        mutex_unlock(&ns_lock);
        if (!visible) return -EPERM;
    }


    /* Find the mount point before the file system starts: a disk file
     * system writes "in use" to its superblock when it mounts. */
    struct dentry *mp = NULL;
    mutex_lock(&ns_lock);
    bool first = !root_dentry;
    if (!first) {
        int r = walk(proc_cwd(), target, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &mp, NULL, 0);
        if (!r && !mnt_here(vfs_mount_of(mp))) { dput(mp); r = -EINVAL; }
        if (r) { mutex_unlock(&ns_lock); return r; }
    }
    mutex_unlock(&ns_lock);

    struct super *sb;
    int r = t->mount(source, data, flags, &sb);
    if (r) { dput(mp); return r; }
    /* /proc hands out supers that other mounts share (one per pid
     * namespace): read-only is then this mount's, not the file system's */
    bool shared_sb = !strcmp(fstype, "proc");
    if ((flags & MS_RDONLY) && !shared_sb) sb->readonly = true;
    if (userns && !sb->user_ns && !shared_sb) sb->user_ns = userns_get(mntns_owner(ns));
    if (t->subtypes && strcmp(fstype, t->name)) {
        char *ty = kstrdup(fstype);           /* "fuse.sshfs" in /proc/mounts */
        if (ty) sb->type = ty;
    }

    mutex_lock(&ns_lock);
    struct mount *m = mnt_alloc(sb, sb->root, source ? source : fstype, ns);
    if (!m) {
        mutex_unlock(&ns_lock);
        dput(mp);
        if (!shared_sb && sb->ops && sb->ops->put_super) sb->ops->put_super(sb);
        return -ENOMEM;
    }
    m->flags = flags & (MNT_RDONLY | MNT_NOSUID | MNT_NODEV | MNT_NOEXEC | MNT_NOSYMFOLLOW |
                        MNT_NOATIME | MNT_NODIRATIME | MNT_STRICTATIME);
    if (!(m->flags & (MNT_NOATIME | MNT_STRICTATIME))) m->flags |= MNT_RELATIME;
    /* No device nodes from a file system a user namespace mounted, through
     * any mount of it, but for devpts's own terminals (Linux's SB_I_NODEV,
     * which devpts clears) */
    if (userns && !shared_sb && strcmp(fstype, "devpts") != 0) sb->nodev = true;

    if (first) {
        /* The first mount becomes "/". */
        root_dentry = m->root;
        first_mnt_ns.root = m->root;
        m->mountpoint = m->root;
    } else {
        mnt_attach(m, mp);              /* keeps the walk's reference */
    }
    mutex_unlock(&ns_lock);
    return 0;
}

/* Is d at or below top in the tree (crossing mounts upward)? */
static bool below(struct dentry *d, struct dentry *top)
{
    for (int guard = 0; guard < 4096; guard++) {
        if (d == top) return true;
        if (d->mnt_root && d->mnt_root->mountpoint != d) {
            d = d->mnt_root->mountpoint;
            continue;
        }
        if (d->parent == d) return false;
        d = d->parent;
    }
    return false;
}

/* mount --move: the file system mounted at source hangs at target from
 * now on, with whatever is mounted inside it.  Used to carry /dev and
 * /proc into a new root before pivot_root. */
static int move_mount(const char *source, const char *target)
{
    struct dentry *src, *mp;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), source, LOOKUP_FOLLOW, &src, NULL, 0);
    if (!r) {
        r = walk(proc_cwd(), target, LOOKUP_FOLLOW, &mp, NULL, 0);
        if (r) dput(src);
    }
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m = src->mnt_root;
    if (!m || src != m->root || src == cur_mntns()->root || !mnt_here(m)) r = -EINVAL;
    else if (!mnt_here(vfs_mount_of(mp))) r = -EINVAL;
    else if (m->locked) r = -EINVAL;
    else if (S_ISDIR(src->inode->mode) != S_ISDIR(mp->inode->mode)) r = -ENOTDIR;
    else if (below(mp, m->root)) r = -ELOOP;        /* into itself */
    if (r) { dput(src); dput(mp); mutex_unlock(&ns_lock); return r; }
    mnt_unhook(m, false);
    mnt_attach(m, mp);                  /* keeps the walk's reference */
    dput(src);
    mutex_unlock(&ns_lock);
    return 0;
}

struct pivot { struct dentry *from, *to; };

static void pivot_task(struct task *t, void *arg)
{
    struct pivot *p = arg;
    struct fs_ctx *c = t->fs;
    if (!c) return;
    spin_lock(&c->lock);
    if (c->root == p->from) { c->root = dget(p->to); dput(p->from); }
    if (c->cwd == p->from) { c->cwd = dget(p->to); dput(p->from); }
    spin_unlock(&c->lock);
}

/* pivot_root(new_root, put_old): the file system mounted at new_root
 * becomes "/" of the caller's mount namespace, and the old root hangs at
 * put_old, at or under new_root (the same directory, too: then the old
 * root covers the new one until it is unmounted, the way container
 * runtimes use it).  Processes whose root or working directory was the
 * old root get the new one (as on Linux).  The first stage of the boot
 * uses it to move from the initramfs to the root on the disk. */
int vfs_pivot_root(const char *new_root, const char *put_old)
{
    struct dentry *nr, *po;
    mutex_lock(&ns_lock);
    struct mnt_ns *ns = cur_mntns();
    struct dentry *old = ns->root;
    if (proc_root() != old) { mutex_unlock(&ns_lock); return -EINVAL; }   /* inside a chroot */
    int r = walk(proc_cwd(), new_root, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &nr, NULL, 0);
    if (!r) {
        r = walk(proc_cwd(), put_old, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &po, NULL, 0);
        if (r) dput(nr);
    }
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m1 = nr->mnt_root, *m0 = old->mnt_root;
    if (!m1 || nr != m1->root || nr == old || !m0 || !mnt_here(m1)) r = -EINVAL;
    else if (m1->locked) r = -EINVAL;
    else if (nr->dead) r = -ENOENT;
    else if (vfs_mount_of(po) == m0) r = -EBUSY;    /* put_old on the old root itself */
    else if (!below(po, nr)) r = -EINVAL;           /* put_old must be at or under new_root */
    else if (!below(nr, old)) r = -EINVAL;
    if (r) { dput(nr); dput(po); mutex_unlock(&ns_lock); return r; }
    /* Take the new root off its mount point... */
    mnt_unhook(m1, false);
    m1->mountpoint = nr;
    ns->root = nr;
    if (ns == &first_mnt_ns) root_dentry = nr;
    /* the lock moves with the root (Linux) */
    if (m0->locked) { m1->locked = true; m0->locked = false; }
    /* ...and hang the old one at put_old (on top of the new root when it
     * is the same directory). */
    mnt_attach(m0, po);                 /* keeps the walk's reference */
    struct pivot p = { old, nr };
    for_each_task(pivot_task, &p);
    dput(nr);
    mutex_unlock(&ns_lock);
    if (ns == &first_mnt_ns) printk("vfs: new root %s, the old one at %s\n", m1->source, put_old);
    return 0;
}

/* Users of a dentry: references beyond the tree's own and its children's. */
static bool subtree_busy(struct dentry *d, int extra)
{
    int children = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &d->children) {
        struct dentry *c = deck_entry(pos, struct dentry, sibling);
        if (subtree_busy(c, 0)) return true;
        children++;
    }
    if (d->mounted) return true;
    return d->refs - 1 - children - extra > 0;
}

/* A file system that lost a mount: shut down when no mount shows it any
 * more and nothing uses it (detach: something may), else write it out. */
static void release_super(struct super *sb, bool detach)
{
    bool shared = false;
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts)
        if (deck_entry(pos, struct mount, node)->sb == sb) shared = true;
    mutex_unlock(&ns_lock);
    /* Watches on a file system that goes away end with IN_UNMOUNT (and
     * let go of its inodes before it shuts down). */
    if (!shared && !detach) fsnotify_umount(sb);
    /* the file system hears that its last mount went (FUSE tells its daemon) */
    if (!shared && sb->ops && sb->ops->umounted) sb->ops->umounted(sb, detach);
    if (shared) { if (sb->ops && sb->ops->sync) sb->ops->sync(sb); }
    else if (!detach && sb->ops && sb->ops->put_super) sb->ops->put_super(sb);
    else if (sb->ops && sb->ops->sync) sb->ops->sync(sb);
}

/* MNT_DETACH: m and every mount inside it leave the namespace now; their
 * trees stay for whoever still uses them. */
static void detach_tree(struct mount *m, int depth)
{
    struct mnt_ns *ns = m->ns;
    mnt_leave_ns(m);
    if (!ns || depth > 64) return;
    for (;;) {
        struct mount *c = NULL;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &mounts) {
            struct mount *x = deck_entry(pos, struct mount, node);
            if (x->ns == ns && x->mountpoint && x->mountpoint != x->root && vfs_mount_of(x->mountpoint) == m) {
                c = x;
                break;
            }
        }
        if (!c) break;
        detach_tree(c, depth + 1);
    }
}

#define MNT_FORCE       1
#define MNT_DETACH      2
#define MNT_EXPIRE      4
#define UMOUNT_NOFOLLOW 8

/* Take the file system mounted at target away.  Busy (open files, a
 * working directory, a mount inside it) is -EBUSY unless flags has
 * MNT_DETACH, which unhooks it, with the mounts inside it, now and lets
 * its users finish.  The file system itself is not freed: those users may
 * still hold it. */
int vfs_umount(const char *target, int flags)
{
    struct dentry *d;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), target, (flags & UMOUNT_NOFOLLOW) ? 0 : LOOKUP_FOLLOW, &d, NULL, 0);
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m = d->mnt_root;
    if (!m || d != m->root || !mnt_here(m)) { dput(d); mutex_unlock(&ns_lock); return -EINVAL; }
    if (m->locked) { dput(d); mutex_unlock(&ns_lock); return -EINVAL; }
    if (d == cur_mntns()->root) { dput(d); mutex_unlock(&ns_lock); return -EBUSY; }
    bool detach = flags & MNT_DETACH;
    if (!detach && subtree_busy(d, 1)) { dput(d); mutex_unlock(&ns_lock); return -EBUSY; }
    /* The mount point's reference goes too, or the directory it is in
     * would stay busy.  A detached mount keeps it: its users may still
     * walk ".." out through it. */
    if (detach) {
        mnt_unhook(m, false);
        detach_tree(m, 0);
    } else {

        mnt_unhook(m, false);
        mnt_leave_ns(m);
    }
    dput(d);
    /* a bind lets go of the directory it showed */
    if (m->src) { dput(m->src); m->src = NULL; }
    struct super *sb = m->sb;
    mutex_unlock(&ns_lock);
    release_super(sb, detach);
    return 0;
}

/* Every mount of sb comes off, as umount -l would (its users keep what they
 * hold).  For a FUSE file system whose daemon went away. */
void vfs_detach_super(struct super *sb)
{
    mutex_lock(&ns_lock);
    /* in every mount namespace: one at a time, the list changes as they go */
    for (;;) {
        struct mount *m = NULL;
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &mounts) {
            struct mount *x = deck_entry(pos, struct mount, node);
            if (x->sb == sb && x->root != root_dentry && !(x->ns && x->root == x->ns->root)) { m = x; break; }
        }
        if (!m) break;
        mnt_unhook(m, false);
        detach_tree(m, 0);
        if (m->src) { dput(m->src); m->src = NULL; }
    }
    mutex_unlock(&ns_lock);
}

void vfs_prime_child(struct dentry *dir, const char *name, struct inode *ino)
{
    if (!dir || !dir->inode || (dir->inode->sb && dir->inode->sb->no_dcache) || !name[0] ||
        !strcmp(name, ".") || !strcmp(name, "..") || strchr(name, '/')) {
        inode_put(ino);
        return;
    }
    mutex_lock(&ns_lock);
    if (dir->dead || d_find(dir, name)) {
        inode_put(ino);
    } else {
        struct dentry *d = d_alloc(dir, name, ino);
        if (d) dput(d);
        else inode_put(ino);
    }
    mutex_unlock(&ns_lock);
}

void vfs_sync_all(void)
{
    struct super *list[64];
    int n = 0;
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (!m->sb->ops || !m->sb->ops->sync) continue;
        bool seen = false;
        for (int i = 0; i < n; i++) if (list[i] == m->sb) seen = true;
        if (!seen && n < 64) list[n++] = m->sb;
    }
    mutex_unlock(&ns_lock);
    for (int i = 0; i < n; i++) list[i]->ops->sync(list[i]);
}

/* The path of d from root, as the process with that root sees it; -ENOENT
 * when d is not under root (a mount outside a chroot). */
static int path_from(struct dentry *d, struct dentry *root, char *buf, size_t len)
{
    char *end = buf + len - 1, *p = end;
    *p = 0;
    struct dentry *cur = d;
    for (int guard = 0; cur != root; guard++) {
        if (guard > 4096) return -ELOOP;
        if (cur->mnt_root && cur->mnt_root->mountpoint != cur) { cur = cur->mnt_root->mountpoint; continue; }
        if (cur->parent == cur) return -ENOENT;
        size_t n = strlen(cur->name);
        if ((size_t)(p - buf) < n + 1) return -ERANGE;
        p -= n;
        memcpy(p, cur->name, n);
        *--p = '/';
        cur = cur->parent;
    }
    if (p == end) *--p = '/';
    size_t n = (size_t)(end - p);
    memmove(buf, p, n + 1);
    return (int)n;
}

/* Where a bind shows its file system from: the path within it ("/" for a
 * whole file system). */
static void fs_path_of(struct mount *m, char *buf, size_t len, int depth)
{
    if (!m->bind || !m->src || depth > 8) { strlcpy(buf, "/", len); return; }
    struct dentry *top = tree_root(m->src);
    struct mount *sm = top->mnt_root;
    char inner[256];
    if (sm) fs_path_of(sm, inner, sizeof inner, depth + 1);
    else strlcpy(inner, "/", sizeof inner);
    const char *names[64];
    int n = names_from(top, m->src, names, 64);
    size_t at = strlcpy(buf, inner, len);
    if (n < 0) return;
    while (n > 0 && at < len) {
        if (at > 0 && buf[at - 1] != '/') at += strlcpy(buf + at, "/", len - at);
        if (at < len) at += strlcpy(buf + at, names[--n], len - at);
    }
}

/* mountinfo's way to write a path: space, tab, newline and backslash as
 * octal escapes. */
static int escaped(char *out, size_t len, const char *s)
{
    size_t n = 0;
    for (; *s && n + 5 < len; s++) {
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\\') n += (size_t)snprintf(out + n, len - n, "\\%03o", (unsigned char)*s);
        else out[n++] = *s;
    }
    out[n] = 0;
    return (int)n;
}

static void mount_options(struct mount *m, char *buf, size_t len)
{
    snprintf(buf, len, "%s%s%s%s%s%s%s", (m->flags & MNT_RDONLY) || m->sb->readonly ? "ro" : "rw",
             m->flags & MNT_NOSUID ? ",nosuid" : "", m->flags & MNT_NODEV ? ",nodev" : "",
             m->flags & MNT_NOEXEC ? ",noexec" : "",
             m->flags & MNT_NOATIME ? ",noatime" : "", m->flags & MNT_NODIRATIME ? ",nodiratime" : "",
             m->flags & MNT_RELATIME ? ",relatime" : "");
}

/* /proc/PID/mounts (info false) or mountinfo (info true) of the process
 * with fs context `fs` in namespace `ns`.  Writes at most len bytes and
 * returns the full length (call again if larger). */
static size_t describe(struct mnt_ns *ns, struct dentry *root, bool info, char *buf, size_t len)
{
    size_t n = 0;
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (m->ns != ns) continue;
        char path[256], epath[512], opts[96], fsp[256], efsp[512], esrc[260], sbopts[128] = "";
        if (path_from(m->root, root, path, sizeof path) < 0) continue;     /* not visible from root */
        escaped(epath, sizeof epath, path);
        escaped(esrc, sizeof esrc, m->source);
        mount_options(m, opts, sizeof opts);
        /* the file system's own options (FUSE: ",user_id=1000,group_id=1000") */
        if (m->sb->ops && m->sb->ops->show_options) m->sb->ops->show_options(m->sb, sbopts, sizeof sbopts);
        int k;
        if (!info) {
            k = snprintf(buf + n, n < len ? len - n : 0, "%s %s %s %s%s 0 0\n", esrc, epath,
                         m->sb->type, opts, sbopts);
        } else {
            struct mount *pm = m->mountpoint && m->mountpoint != m->root ? vfs_mount_of(m->mountpoint) : NULL;
            int parent = pm && pm->ns == ns ? pm->id : 1;
            fs_path_of(m, fsp, sizeof fsp, 0);
            escaped(efsp, sizeof efsp, fsp);
            char opt[32] = "";
            if (m->propagation == MNT_SHARED) snprintf(opt, sizeof opt, " shared:%d", m->group);
            else if (m->propagation == MNT_UNBINDABLE) snprintf(opt, sizeof opt, " unbindable");
            k = snprintf(buf + n, n < len ? len - n : 0, "%d %d 0:%lu %s %s %s%s - %s %s %s%s\n",
                         m->id, parent, m->sb->dev, efsp, epath, opts, opt, m->sb->type, esrc,
                         m->sb->readonly ? "ro" : "rw", sbopts);
        }
        if (k > 0) n += (size_t)k;
    }
    mutex_unlock(&ns_lock);
    return n;
}

size_t vfs_describe_mounts(struct mnt_ns *ns, struct dentry *root, bool info, char *buf, size_t len)
{
    return describe(ns ? ns : &first_mnt_ns, root, info, buf, len);
}

/* The mount namespace a task is in, with a reference (the task may be
 * exiting: its nsproxy goes under its lock). */
struct mnt_ns *task_mntns_get(struct task *t)
{
    task_lock(t);
    struct mnt_ns *ns = t->nsproxy ? t->nsproxy->mnt : NULL;
    mntns_get(ns);
    task_unlock(t);
    return ns;
}


/* ---- helpers for file systems ---- */

int vfs_copy_out(void *dst, const void *src, uint64_t n, bool user)
{
    if (user) return copy_to_user(dst, src, n);
    memcpy(dst, src, n);
    return 0;
}

int vfs_copy_in(void *dst, const void *src, uint64_t n, bool user)
{
    if (user) return copy_from_user(dst, src, n);
    memcpy(dst, src, n);
    return 0;
}

uint8_t mode_to_dtype(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: return DT_REG;
    case S_IFDIR: return DT_DIR;
    case S_IFLNK: return DT_LNK;
    case S_IFCHR: return DT_CHR;
    case S_IFBLK: return DT_BLK;
    case S_IFIFO: return DT_FIFO;
    case S_IFSOCK: return DT_SOCK;
    default: return DT_UNKNOWN;
    }
}

size_t dirent_emit(void *buf, size_t space, uint64_t ino, int64_t next_off,
                   uint8_t type, const char *name)
{
    size_t nlen = strlen(name);
    size_t rec = ALIGN_UP(__builtin_offsetof(struct linux_dirent64, d_name) + nlen + 1, 8);
    if (rec > space) return 0;
    struct linux_dirent64 *d = buf;
    memset(d, 0, rec);
    d->d_ino = ino;
    d->d_off = next_off;
    d->d_reclen = (uint16_t)rec;
    d->d_type = type;
    memcpy(d->d_name, name, nlen + 1);
    return rec;
}

void vfs_init(void)
{
    ramfs_register();
    extern void devpts_register(void);
    devpts_register();
    extern void dittofs_register(void);
    dittofs_register();
    extern void ext4_register(void);
    ext4_register();
    extern void fat_register(void);
    fat_register();
    extern void iso9660_register(void);
    iso9660_register();
    extern void exfat_register(void);
    exfat_register();
    extern void ntfs_register(void);
    ntfs_register();
    /* Named "ramfs", not Linux's "rootfs": tools such as BusyBox's df
     * skip a mount called rootfs, so `df /` would find no mount. */
    int r = vfs_mount("ramfs", "/", "ramfs", 0, NULL);
    if (r) panic("vfs: cannot mount the root ramfs (%d)", r);
    printk("vfs: root file system is ramfs\n");
}

