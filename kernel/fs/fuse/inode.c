/*
 * inode.c: mounting a FUSE file system, its inodes and their attributes.
 *
 * mount(2) with type "fuse" (or "fuse.NAME") takes Linux's options: fd= of
 * an open /dev/fuse, rootmode=, user_id=, group_id=, and optionally
 * default_permissions, allow_other, allow_root, max_read= and blksize=.
 * Root mounts (fusermount, set-user-id root, does it for users and forces
 * nosuid and nodev, as on Linux), and so does a user namespace's root in a
 * mount namespace of its own: ids are then that namespace's, both in the
 * options and between the kernel and the daemon.
 *
 * An inode stands for a node id the daemon gave in a LOOKUP (or CREATE,
 * MKDIR, readdirplus...) answer; it counts those answers (nlookup) and
 * gives them back with FORGET when the inode goes.  Attributes and names
 * are trusted for as long as the daemon said (attr_valid, entry_valid),
 * then asked again.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fuse_i.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/userns.h>
#include <lib/format.h>
#include <lib/string.h>

uint64_t fuse_expiry(uint64_t sec, uint32_t nsec)
{
    if (!sec && !nsec) return 0;
    uint64_t now = clock_monotonic_ns();
    if (sec > 100ULL * 365 * 86400) return UINT64_MAX;     /* "forever" */
    uint64_t d = sec * 1000000000ULL + nsec;
    return now + d < now ? UINT64_MAX : now + d;
}

bool fuse_allowed(struct fuse_conn *fc, const struct cred *c)
{
    if (!c) return true;
    /* allow_other lets in everyone in the mounter's user namespace and
     * those below it, never those above (Linux) */
    if (fc->allow_other)
        return userns_is_below(c->user_ns ? c->user_ns : &init_user_ns, fc->user_ns);
    if (fc->allow_root && c->euid == 0) return true;
    /* Linux: only the user who mounted it, with every id of its own */
    return c->uid == fc->user_id && c->euid == fc->user_id && c->suid == fc->user_id &&
           c->gid == fc->group_id && c->egid == fc->group_id && c->sgid == fc->group_id;
}

/* ---- inodes by node id ---- */

static bool try_get(struct inode *ino)
{
    int r = __atomic_load_n(&ino->refs, __ATOMIC_RELAXED);
    while (r > 0)
        if (__atomic_compare_exchange_n(&ino->refs, &r, r + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
    return false;           /* on its way out: a new inode takes its place */
}

struct fuse_inode *fuse_ilookup(struct fuse_conn *fc, uint64_t nodeid)
{
    spin_lock(&fc->ilock);
    for (struct fuse_inode *fi = fc->ihash[nodeid % FUSE_IHASH]; fi; fi = fi->hnext)
        if (fi->nodeid == nodeid && try_get(fi->vfs)) {
            spin_unlock(&fc->ilock);
            return fi;
        }
    spin_unlock(&fc->ilock);
    return NULL;
}

static void set_ops(struct inode *ino)
{
    switch (ino->mode & S_IFMT) {
    case S_IFDIR: ino->iops = &fuse_dir_iops; ino->fops = &fuse_dir_fops; break;
    case S_IFLNK: ino->iops = &fuse_link_iops; ino->fops = NULL; break;
    case S_IFREG: ino->iops = &fuse_file_iops; ino->fops = &fuse_file_fops; break;
    default: ino->iops = &fuse_file_iops; ino->fops = NULL; break;   /* devices, FIFOs: the VFS picks */
    }
}

void fuse_apply_attr(struct inode *ino, const struct fuse_attr *a, uint64_t attr_expire)
{
    struct fuse_inode *fi = FI(ino);
    if (!fi) return;
    bool changed = fi->npages && (a->mtime != (uint64_t)fi->cache_mtime || a->mtimensec != fi->cache_mtime_ns ||
                                  a->size != fi->cache_size);
    ino->ino = a->ino ? a->ino : fi->nodeid;
    ino->mode = (ino->mode & S_IFMT) | (a->mode & 07777);
    ino->nlink = a->nlink;
    /* the daemon's ids are the mounter's namespace's (unmapped: INVALID_ID,
     * shown as the overflow id) */
    ino->uid = make_kuid(fi->fc->user_ns, a->uid);
    ino->gid = make_kgid(fi->fc->user_ns, a->gid);
    ino->rdev = a->rdev;
    ino->size = a->size;
    ino->blocks = a->blocks;
    ino->atime = (int64_t)a->atime;
    ino->mtime = (int64_t)a->mtime;
    ino->ctime = (int64_t)a->ctime;
    ino->atime_ns = a->atimensec;
    ino->mtime_ns = a->mtimensec;
    ino->ctime_ns = a->ctimensec;
    fi->attr_expire = attr_expire;
    /* The file changed under the cache (FUSE_AUTO_INVAL_DATA, which Ditto
     * does whether the daemon asked or not). */
    if (changed) fuse_cache_drop(fi);
}

struct inode *fuse_iget(struct fuse_conn *fc, uint64_t nodeid, uint64_t generation,
                        const struct fuse_attr *attr, uint64_t attr_expire)
{
    uint32_t type = attr->mode & S_IFMT;
    struct fuse_inode *nfi = NULL;
    struct inode *nino = NULL;
    for (;;) {
        spin_lock(&fc->ilock);
        struct fuse_inode *fi;
        for (fi = fc->ihash[nodeid % FUSE_IHASH]; fi; fi = fi->hnext)
            if (fi->nodeid == nodeid && fi->generation == generation && (fi->vfs->mode & S_IFMT) == type &&
                try_get(fi->vfs))
                break;
        if (fi) {
            fi->nlookup++;
            spin_unlock(&fc->ilock);
            if (nino) inode_put(nino);      /* priv NULL: just freed */
            kfree(nfi);
            fuse_apply_attr(fi->vfs, attr, attr_expire);
            return fi->vfs;
        }
        if (nfi) {
            nfi->hnext = fc->ihash[nodeid % FUSE_IHASH];
            fc->ihash[nodeid % FUSE_IHASH] = nfi;
            nino->priv = nfi;
            spin_unlock(&fc->ilock);
            set_ops(nino);
            fuse_apply_attr(nino, attr, attr_expire);
            return nino;
        }
        spin_unlock(&fc->ilock);
        nfi = kzalloc(sizeof *nfi);
        nino = nfi ? inode_new(fc->sb, type) : NULL;
        if (!nino) { kfree(nfi); return NULL; }
        nfi->vfs = nino;
        nfi->fc = fc;
        nfi->nodeid = nodeid;
        nfi->generation = generation;
        nfi->nlookup = 1;
        deck_init(&nfi->pages);
    }
}

int fuse_refresh_attr(struct inode *ino, bool force)
{
    struct fuse_inode *fi = FI(ino);
    if (!fi) return -EIO;
    if (!force && clock_monotonic_ns() < fi->attr_expire) return 0;
    struct fuse_getattr_in in = { 0 };
    struct fuse_attr_out out;
    int r = fuse_simple(fi->fc, FUSE_GETATTR, fi->nodeid, &in, sizeof in, &out, sizeof out);
    if (r < 0) return r;
    if (r < (int)sizeof out) return -EIO;
    if ((out.attr.mode & S_IFMT) != (ino->mode & S_IFMT)) {
        /* the daemon says it is another kind of file now: it is stale */
        fi->entry_expire = 0;
        return -EIO;
    }
    fuse_apply_attr(ino, &out.attr, fuse_expiry(out.attr_valid, out.attr_valid_nsec));
    return 0;
}

/* ---- notifications from the daemon ---- */

int fuse_notify(struct fuse_conn *fc, int code, const void *buf, uint32_t len)
{
    switch (code) {
    case FUSE_NOTIFY_POLL:
        return 0;                       /* no FUSE_POLL requests are sent */
    case FUSE_NOTIFY_INVAL_INODE: {
        if (len != sizeof(struct fuse_notify_inval_inode_out)) return -EINVAL;
        const struct fuse_notify_inval_inode_out *o = buf;
        struct fuse_inode *fi = fuse_ilookup(fc, o->ino);
        if (!fi) return -ENOENT;
        fi->attr_expire = 0;
        if (o->off >= 0) fuse_cache_drop(fi);
        inode_put(fi->vfs);
        return 0;
    }
    case FUSE_NOTIFY_INVAL_ENTRY:
    case FUSE_NOTIFY_DELETE: {
        uint64_t parent;
        uint32_t namelen;
        if (code == FUSE_NOTIFY_INVAL_ENTRY) {
            if (len < sizeof(struct fuse_notify_inval_entry_out)) return -EINVAL;
            const struct fuse_notify_inval_entry_out *o = buf;
            parent = o->parent, namelen = o->namelen;
            if (len != sizeof *o + namelen + 1) return -EINVAL;
        } else {
            if (len < sizeof(struct fuse_notify_delete_out)) return -EINVAL;
            const struct fuse_notify_delete_out *o = buf;
            parent = o->parent, namelen = o->namelen;
            if (len != sizeof *o + namelen + 1) return -EINVAL;
            struct fuse_inode *ci = fuse_ilookup(fc, o->child);
            if (ci) { ci->entry_expire = 0; ci->attr_expire = 0; inode_put(ci->vfs); }
        }
        if (namelen > NAME_MAX) return -ENAMETOOLONG;
        struct fuse_inode *pi = fuse_ilookup(fc, parent);
        if (!pi) return -ENOENT;
        /* Every name under it is checked again (finer would need the
         * dentry by name; the next lookup of each costs one request). */
        pi->inval_time = clock_monotonic_ns() + 1;
        pi->attr_expire = 0;
        inode_put(pi->vfs);
        return 0;
    }
    case FUSE_NOTIFY_STORE:
    case FUSE_NOTIFY_RETRIEVE:
        return -ENOSYS;
    default:
        return -EINVAL;
    }
}

/* ---- the super block ---- */

static void fuse_evict(struct inode *ino)
{
    struct fuse_inode *fi = FI(ino);
    if (!fi) return;
    struct fuse_conn *fc = fi->fc;
    spin_lock(&fc->ilock);
    struct fuse_inode **pp = &fc->ihash[fi->nodeid % FUSE_IHASH];
    while (*pp && *pp != fi) pp = &(*pp)->hnext;
    if (*pp) *pp = fi->hnext;
    uint64_t n = fi->nlookup;
    spin_unlock(&fc->ilock);
    fuse_drop_stash(fi);            /* a CREATE handle no open took */
    fuse_cache_drop(fi);
    if (n && fi->nodeid != FUSE_ROOT_ID) fuse_queue_forget(fc, fi->nodeid, n);
    ino->priv = NULL;
    kfree(fi);
}

static int fuse_statfs(struct super *sb, uint64_t *blocks, uint64_t *bfree, uint64_t *files, uint64_t *ffree,
                       uint32_t *bsize)
{
    struct fuse_conn *fc = sb->priv;
    if (!fuse_allowed(fc, caller_cred())) {
        /* Linux answers other users with an empty file system */
        *blocks = *bfree = *files = *ffree = 0;
        *bsize = 512;
        return 0;
    }
    struct fuse_statfs_out o;
    int r = fuse_simple(fc, FUSE_STATFS, FUSE_ROOT_ID, NULL, 0, &o, sizeof o);
    if (r < 0) return r;
    if (r < (int)sizeof o) return -EIO;
    uint32_t bs = o.st.frsize ? o.st.frsize : o.st.bsize;
    *bsize = bs ? bs : 512;
    *blocks = o.st.blocks;
    *bfree = o.st.bavail ? o.st.bavail : o.st.bfree;
    *files = o.st.files;
    *ffree = o.st.ffree;
    return 0;
}

static void fuse_put_super(struct super *sb)
{
    fuse_abort(sb->priv);
}

static void fuse_umounted(struct super *sb, bool lazy)
{
    struct fuse_conn *fc = sb->priv;
    if (!lazy) { fuse_abort(fc); return; }
    /* umount -l (fusermount -u -z): the daemon is told (its read() fails
     * with ENODEV) once the last open file of it is closed. */
    spin_lock(&fc->lock);
    fc->detached = true;
    bool idle = fc->open_files <= 0;
    spin_unlock(&fc->lock);
    if (idle) fuse_abort(fc);
}

static void fuse_show_options(struct super *sb, char *buf, size_t len)
{
    struct fuse_conn *fc = sb->priv;
    int n = snprintf(buf, len, ",user_id=%u,group_id=%u%s%s%s", from_kuid_munged(fc->user_ns, fc->user_id),
                     from_kgid_munged(fc->user_ns, fc->group_id),
                     fc->default_permissions ? ",default_permissions" : "", fc->allow_other ? ",allow_other" : "",
                     fc->allow_root ? ",allow_root" : "");
    if (n > 0 && (size_t)n < len && fc->max_read != FUSE_MAX_IO)
        snprintf(buf + n, len - (size_t)n, ",max_read=%u", fc->max_read);
}

static const struct super_ops fuse_sops = {
    .evict = fuse_evict,
    .statfs = fuse_statfs,
    .put_super = fuse_put_super,
    .show_options = fuse_show_options,
    .umounted = fuse_umounted,
};

/* "fd=5,rootmode=40000,user_id=1000,group_id=1000,allow_other" */
static int parse_options(struct fuse_conn *fc, const char *data, int *fd)
{
    bool have_fd = false, have_mode = false, have_uid = false, have_gid = false;
    char opt[128];
    const char *p = data ? data : "";
    while (*p) {
        size_t n = 0;
        while (p[n] && p[n] != ',') n++;
        if (n >= sizeof opt) return -EINVAL;
        memcpy(opt, p, n);
        opt[n] = 0;
        p += n;
        if (*p == ',') p++;
        if (!opt[0]) continue;
        char *eq = strchr(opt, '=');
        const char *val = eq ? eq + 1 : "";
        if (eq) *eq = 0;
        char *end;
        unsigned long v = strtoul(val, &end, !strcmp(opt, "rootmode") ? 8 : 10);
        bool num_ok = eq && *val && !*end;
        if (!strcmp(opt, "fd") && num_ok) { *fd = (int)v; have_fd = true; }
        else if (!strcmp(opt, "rootmode") && num_ok) { fc->rootmode = (uint32_t)v; have_mode = true; }
        else if (!strcmp(opt, "user_id") && num_ok) {
            fc->user_id = make_kuid(fc->user_ns, (uint32_t)v);    /* the mounter's namespace's id */
            if (fc->user_id == INVALID_ID) return -EINVAL;
            have_uid = true;
        } else if (!strcmp(opt, "group_id") && num_ok) {
            fc->group_id = make_kgid(fc->user_ns, (uint32_t)v);
            if (fc->group_id == INVALID_ID) return -EINVAL;
            have_gid = true;
        }
        else if (!strcmp(opt, "default_permissions") && !eq) fc->default_permissions = true;
        else if (!strcmp(opt, "allow_other") && !eq) fc->allow_other = true;
        else if (!strcmp(opt, "allow_root") && !eq) fc->allow_root = true;
        else if (!strcmp(opt, "max_read") && num_ok) fc->max_read = v < 4096 ? 4096 : MIN((uint32_t)v, FUSE_MAX_IO);
        else if (!strcmp(opt, "blksize") && num_ok) fc->blksize = (uint32_t)v;
        else if (!strcmp(opt, "subtype") || !strcmp(opt, "fsname")) { /* names only */ }
        else return -EINVAL;
    }
    if (!have_fd || !have_mode || !have_uid || !have_gid) return -EINVAL;
    if (!S_ISDIR(fc->rootmode) && !S_ISREG(fc->rootmode)) return -EINVAL;
    return 0;
}

static int fuse_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    (void)source;
    (void)flags;
    struct fuse_conn *fc = fuse_conn_new();
    if (!fc) return -ENOMEM;
    int fd = -1;
    /* ids in the options and to and from the daemon are the mounter's
     * namespace's; a user namespace's root may mount one (vfs_mount) */
    fc->user_ns = userns_get(current_user_ns());
    int r = parse_options(fc, data, &fd);
    if (r) { fuse_conn_put(fc); return r; }
    struct super *sb = super_new("fuse");
    if (!sb) { fuse_conn_put(fc); return -ENOMEM; }
    sb->ops = &fuse_sops;
    sb->priv = fc;              /* the connection's first reference, for good */
    sb->free_unused = true;
    sb->exact_blocks = true;
    sb->remote_perms = !fc->default_permissions;
    fc->sb = sb;
    fc->id = (int)sb->dev;
    struct fuse_attr ra = { 0 };
    ra.ino = FUSE_ROOT_ID;
    ra.mode = fc->rootmode;
    ra.nlink = 1;
    ra.uid = from_kuid(fc->user_ns, fc->user_id);     /* fuse_iget maps them back */
    ra.gid = from_kgid(fc->user_ns, fc->group_id);
    struct inode *root = fuse_iget(fc, FUSE_ROOT_ID, 0, &ra, 0);
    if (!root) { fuse_conn_put(fc); kfree(sb); return -ENOMEM; }
    FI(root)->nlookup = 0;      /* the root is never forgotten */
    sb->root = root;
    r = fuse_dev_attach(fd, fc);
    if (r) {
        fuse_abort(fc);
        /* the super is never freed (nothing may hold it yet, but the VFS
         * frees no supers): keep it, small */
        return r;
    }
    fuse_send_init(fc);
    *out = sb;
    return 0;
}

static struct fs_type fuse_type = { .name = "fuse", .mount = fuse_mount, .subtypes = true };

void fuse_register(void)
{
    fs_register(&fuse_type);
    fuse_dev_register();
    fusectl_register();
}
