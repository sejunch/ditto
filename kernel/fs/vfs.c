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
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/uaccess.h>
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

static bool sb_readonly(struct dentry *d) { return d->inode->sb && d->inode->sb->readonly; }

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
            r = inode_permission(di, MAY_WRITE | MAY_EXEC);
            if (r) { dput(dir); goto out; }
            if (!di->iops || !di->iops->create) { dput(dir); r = -EPERM; goto out; }
            uint32_t um = current && current->fs ? current->fs->umask : 022;
            r = di->iops->create(di, name, S_IFREG | (mode & 07777 & ~um), 0, &ni);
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
    if (!created && !(flags & O_PATH)) {
        int mask = acc == O_RDONLY ? MAY_READ : acc == O_WRONLY ? MAY_WRITE : MAY_READ | MAY_WRITE;
        if (flags & O_TRUNC) mask |= MAY_WRITE;
        if (flags & O_KEXEC) mask = MAY_EXEC;
        r = inode_permission(ino, mask);
        if (r) goto fail;
    }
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

/* The cached dentry under `from` that the names from `top` down to d lead
 * to (d at or under top), or NULL. */
static struct dentry *d_counterpart(struct dentry *top, struct dentry *d, struct dentry *from)
{
    const char *names[64];
    int n = 0;
    for (struct dentry *c = d; c != top; c = c->parent) {
        if (c->parent == c || n == 64) return NULL;
        names[n++] = c->name;
    }
    struct dentry *x = from;
    while (n > 0 && x) x = d_find(x, names[--n]);
    return x;
}

static void d_forget_in(struct dentry *x, const char *name)
{
    struct dentry *c = x ? d_find(x, name) : NULL;
    if (!c || c->mounted || c->mnt_root) return;
    c->dead = true;
    d_prune(c);
    d_unlink(c);
}

/* name went from dir: forget it in the other trees of dir's file system.
 * ns_lock held. */
static void d_forget_elsewhere(struct dentry *dir, const char *name)
{
    struct dentry *root = tree_root(dir);
    struct super *sb = dir->inode->sb;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (!m->bind || !m->src || m->sb != sb) continue;
        if (root == m->root) d_forget_in(d_counterpart(m->root, dir, m->src), name);
        else if (is_ancestor(m->src, dir)) d_forget_in(d_counterpart(m->src, dir, m->root), name);
    }
}

static bool is_mountpoint_or_root(struct dentry *d)
{
    return d->mounted || d->mnt_root || d == root_dentry;
}

int vfs_unlink_at(struct dentry *base, const char *path, bool want_dir)
{
    mutex_lock(&ns_lock);
    struct dentry *dir, *victim;
    char name[NAME_MAX + 1];
    int r = parent_and_name(base, path, &dir, name, 0);
    if (r) {
        if (r == -EEXIST) r = want_dir ? -EBUSY : -EISDIR;  /* ".", "..", "/" */
        goto out;
    }
    r = d_lookup(dir, name, &victim);
    if (r) goto put_dir;
    struct inode *vi = victim->inode, *di = dir->inode;
    if (is_mountpoint_or_root(victim)) { r = -EBUSY; goto put; }
    if (sb_readonly(dir)) { r = -EROFS; goto put; }
    if ((r = may_delete(di, vi))) goto put;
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
    if (dir->inode->sb != src->inode->sb) { r = -EXDEV; goto put_dir; }
    struct dentry *ex;
    if (d_lookup(dir, name, &ex) == 0) { dput(ex); r = -EEXIST; goto put_dir; }
    struct inode *di = dir->inode;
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
    if (odir->inode->sb != ndir->inode->sb) { r = -EXDEV; goto put_src; }
    if (S_ISDIR(src->inode->mode) && is_ancestor(src, ndir)) { r = -EINVAL; goto put_src; }
    if (d_lookup(ndir, nname, &dst) == 0) {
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
    st->st_uid = ino->uid;
    st->st_gid = ino->gid;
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

#define MS_RDONLY  1
#define MS_REMOUNT 0x20
#define MS_BIND    0x1000
#define MS_MOVE    0x2000

/* mount --bind: the directory `source` (on any mounted file system) seen
 * again at target.  The view has its own dentries over the same inodes;
 * mounts below source are not carried along (no MS_REC). */
static int bind_mount(const char *source, const char *target, uint32_t flags)
{
    struct dentry *src, *mp;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), source, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &src, NULL, 0);
    if (!r) {
        r = walk(proc_cwd(), target, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &mp, NULL, 0);
        if (r) dput(src);
    }
    if (r) { mutex_unlock(&ns_lock); return r; }
    /* The file system itself, whatever is mounted on src's dentry. */
    struct dentry *top = src;
    while (top->mounted) top = top->mounted->root;
    struct mount *m = kzalloc(sizeof *m);
    if (!m) { dput(src); dput(mp); mutex_unlock(&ns_lock); return -ENOMEM; }
    m->sb = top->inode->sb;
    m->bind = true;
    strlcpy(m->source, source, sizeof m->source);
    deck_node_init(&m->node);
    m->root = d_alloc(NULL, "/", inode_get(top->inode));
    m->root->refs = 1;
    m->root->mnt_root = m;
    m->src = dget(top);
    dput(src);
    struct dentry *at = mp;
    while (at->mounted) at = at->mounted->root;
    at->mounted = m;
    m->mountpoint = at;
    if (at != mp) { dget(at); dput(mp); }
    deck_push_back(&mounts, &m->node);
    mutex_unlock(&ns_lock);
    (void)flags;
    return 0;
}

/* mount -o remount: only read-only and read-write change. */
static int remount(const char *target, uint32_t flags)
{
    struct dentry *d;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), target, LOOKUP_FOLLOW, &d, NULL, 0);
    if (!r) {
        struct mount *m = d->mnt_root;
        if (!m || d != m->root) r = -EINVAL;
        else if (!(flags & MS_BIND)) {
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
        dput(d);
    }
    mutex_unlock(&ns_lock);
    return r;
}

static int move_mount(const char *source, const char *target);

int vfs_mount(const char *source, const char *target, const char *fstype, uint32_t flags,
              const void *data)
{
    if (flags & MS_REMOUNT) return remount(target, flags);
    if ((flags & MS_MOVE) && root_dentry) return move_mount(source, target);
    if ((flags & MS_BIND) && root_dentry) return bind_mount(source, target, flags);
    struct fs_type *t = fs_find(fstype);
    if (!t) return -ENODEV;

    /* Find the mount point before the file system starts: a disk file
     * system writes "in use" to its superblock when it mounts. */
    struct dentry *mp = NULL;
    mutex_lock(&ns_lock);
    bool first = !root_dentry;
    if (!first) {
        int r = walk(proc_cwd(), target, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &mp, NULL, 0);
        if (r) { mutex_unlock(&ns_lock); return r; }
    }
    mutex_unlock(&ns_lock);

    struct super *sb;
    int r = t->mount(source, data, flags, &sb);
    if (r) { dput(mp); return r; }
    if (flags & 1) sb->readonly = true;         /* MS_RDONLY */
    if (flags & 2) sb->nosuid = true;           /* MS_NOSUID */
    if (flags & 4) sb->nodev = true;            /* MS_NODEV */
    if (flags & 8) sb->noexec = true;           /* MS_NOEXEC */
    if (t->subtypes && strcmp(fstype, t->name)) {
        char *ty = kstrdup(fstype);           /* "fuse.sshfs" in /proc/mounts */
        if (ty) sb->type = ty;
    }

    struct mount *m = kzalloc(sizeof *m);
    if (!m) {
        dput(mp);
        if (sb->ops && sb->ops->put_super) sb->ops->put_super(sb);
        return -ENOMEM;
    }
    m->sb = sb;
    strlcpy(m->source, source ? source : fstype, sizeof m->source);
    deck_node_init(&m->node);

    mutex_lock(&ns_lock);
    if (first) {
        /* The first mount becomes "/". */
        m->root = d_alloc(NULL, "/", inode_get(sb->root));
        m->root->refs = 1;
        root_dentry = m->root;
        m->mountpoint = m->root;
    } else {
        m->root = d_alloc(NULL, "/", inode_get(sb->root));
        m->root->refs = 1;
        m->root->mnt_root = m;
        /* Stack on whatever is mounted there already. */
        struct dentry *top = mp;
        while (top->mounted) top = top->mounted->root;
        top->mounted = m;
        m->mountpoint = top;            /* keeps the reference */
        if (top != mp) { dget(top); dput(mp); }
    }
    deck_push_back(&mounts, &m->node);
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
    int r = walk(proc_cwd(), source, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &src, NULL, 0);
    if (!r) {
        r = walk(proc_cwd(), target, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &mp, NULL, 0);
        if (r) dput(src);
    }
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m = src->mnt_root;
    if (!m || src != m->root || src == root_dentry) r = -EINVAL;
    else if (below(mp, m->root)) r = -ELOOP;        /* into itself */
    if (r) { dput(src); dput(mp); mutex_unlock(&ns_lock); return r; }
    struct dentry *old = m->mountpoint;
    old->mounted = NULL;
    mp->mounted = m;                    /* walk followed mounts: mp is the top */
    m->mountpoint = mp;                 /* keeps the walk's reference */
    dput(old);                          /* the old mount point's */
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
 * becomes "/", and the old root hangs at put_old, a directory under
 * new_root.  Processes whose root or working directory was the old root
 * get the new one (as on Linux).  The first stage of the boot uses it to
 * move from the initramfs to the root on the disk. */
int vfs_pivot_root(const char *new_root, const char *put_old)
{
    struct dentry *nr, *po;
    mutex_lock(&ns_lock);
    struct dentry *old = root_dentry;
    if (proc_root() != old) { mutex_unlock(&ns_lock); return -EINVAL; }   /* inside a chroot */
    int r = walk(proc_cwd(), new_root, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &nr, NULL, 0);
    if (!r) {
        r = walk(proc_cwd(), put_old, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &po, NULL, 0);
        if (r) dput(nr);
    }
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m1 = nr->mnt_root, *m0 = NULL;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (m->root == old) m0 = m;
    }
    if (!m1 || nr != m1->root || nr == old || !m0) r = -EINVAL;
    else if (po == nr || !below(po, nr)) r = -EINVAL;   /* put_old must be under new_root */
    if (r) { dput(nr); dput(po); mutex_unlock(&ns_lock); return r; }
    /* Take the new root off its mount point... */
    struct dentry *was = m1->mountpoint;
    was->mounted = NULL;
    m1->mountpoint = nr;
    root_dentry = nr;
    /* ...and hang the old one at put_old. */
    old->mnt_root = m0;
    po->mounted = m0;
    m0->mountpoint = po;                /* keeps the walk's reference */
    dput(was);
    struct pivot p = { old, nr };
    for_each_task(pivot_task, &p);
    dput(nr);
    mutex_unlock(&ns_lock);
    printk("vfs: new root %s, the old one at %s\n", m1->source, put_old);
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

/* Take the file system mounted at target away.  Busy (open files, a
 * working directory, a mount inside it) is -EBUSY unless flags has
 * MNT_DETACH (2), which unhooks it now and lets its users finish.  The
 * file system itself is not freed: those users may still hold it. */
int vfs_umount(const char *target, int flags)
{
    struct dentry *d;
    mutex_lock(&ns_lock);
    int r = walk(proc_cwd(), target, LOOKUP_FOLLOW, &d, NULL, 0);
    if (r) { mutex_unlock(&ns_lock); return r; }
    struct mount *m = d->mnt_root;
    if (!m || d != m->root) { dput(d); mutex_unlock(&ns_lock); return -EINVAL; }
    if (d == root_dentry) { dput(d); mutex_unlock(&ns_lock); return -EBUSY; }
    if (!(flags & 2) && subtree_busy(d, 1)) { dput(d); mutex_unlock(&ns_lock); return -EBUSY; }
    m->mountpoint->mounted = NULL;
    deck_remove(&mounts, &m->node);
    dput(d);
    /* a bind lets go of the directory it showed */
    if (m->src) { dput(m->src); m->src = NULL; }
    /* The mount point's reference goes too, or the directory it is in
     * would stay busy.  A detached mount keeps it: its users may still
     * walk ".." out through it. */
    if (!(flags & 2)) dput(m->mountpoint);
    mutex_unlock(&ns_lock);
    /* Not busy: the file system can shut down now.  A detached one keeps
     * its users, so it only writes out what it has. */
    struct super *sb = m->sb;
    bool shared = m->bind;
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts)
        if (deck_entry(pos, struct mount, node)->sb == sb) shared = true;
    mutex_unlock(&ns_lock);
    /* Watches on a file system that goes away end with IN_UNMOUNT (and
     * let go of its inodes before it shuts down). */
    if (!shared && !(flags & 2)) fsnotify_umount(sb);
    if (!shared && sb->ops && sb->ops->umounted) sb->ops->umounted(sb, flags & 2);
    if (shared) { if (sb->ops && sb->ops->sync) sb->ops->sync(sb); }
    else if (!(flags & 2) && sb->ops && sb->ops->put_super) sb->ops->put_super(sb);
    else if (sb->ops && sb->ops->sync) sb->ops->sync(sb);
    return 0;
}

/* Every mount of sb comes off, as umount -l would (its users keep what they
 * hold).  For a FUSE file system whose daemon went away. */
void vfs_detach_super(struct super *sb)
{
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (m->sb != sb || m->root == root_dentry) continue;
        if (m->mountpoint && m->mountpoint->mounted == m) m->mountpoint->mounted = NULL;
        deck_remove(&mounts, &m->node);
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
    struct super *list[32];
    int n = 0;
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        if (n < 32 && m->sb->ops && m->sb->ops->sync) list[n++] = m->sb;
    }
    mutex_unlock(&ns_lock);
    for (int i = 0; i < n; i++) list[i]->ops->sync(list[i]);
}

/* /proc/mounts writes a blank, tab, newline or backslash in a name as
 * \ooo (getmntent reads it back). */
static void mount_escape(const char *s, char *out, size_t len)
{
    size_t n = 0;
    for (; *s && n + 5 < len; s++) {
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\\') {
            snprintf(out + n, len - n, "\\%03o", (unsigned char)*s);
            n += 4;
        } else {
            out[n++] = *s;
        }
    }
    out[n] = 0;
}

size_t vfs_describe_mounts(char *buf, size_t len)
{
    size_t n = 0;
    mutex_lock(&ns_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mounts) {
        struct mount *m = deck_entry(pos, struct mount, node);
        char path[256];
        mutex_unlock(&ns_lock);
        if (vfs_path_of(m->mountpoint, path, sizeof path) < 0) strlcpy(path, "?", sizeof path);
        mutex_lock(&ns_lock);
        char opts[192];
        snprintf(opts, sizeof opts, "%s%s%s%s", m->sb->readonly ? "ro" : "rw", m->sb->nosuid ? ",nosuid" : "",
                 m->sb->nodev ? ",nodev" : "", m->sb->noexec ? ",noexec" : "");
        if (m->sb->ops && m->sb->ops->show_options) {
            size_t ol = strlen(opts);
            m->sb->ops->show_options(m->sb, opts + ol, sizeof opts - ol);
        }
        char esrc[260], epath[1028];
        mount_escape(m->source, esrc, sizeof esrc);
        mount_escape(path, epath, sizeof epath);
        int k = snprintf(buf + n, n < len ? len - n : 0, "%s %s %s %s 0 0\n", esrc, epath,
                         m->sb->type, opts);
        if (k > 0) n += (size_t)k;
    }
    mutex_unlock(&ns_lock);
    return n;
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
