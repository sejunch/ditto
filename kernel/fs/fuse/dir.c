/*
 * dir.c: names on a FUSE file system: lookups and checking cached names
 * again, making and removing names, symlinks, attributes, permissions,
 * and reading directories (readdirplus fills the name cache as it goes).
 *
 * SPDX-License-Identifier: MIT
 */
#include "fuse_i.h"

#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/userns.h>
#include <lib/string.h>

uint32_t fuse_umask(void)
{
    return current && current->fs ? current->fs->umask : 022;
}

static void expire_attr(struct inode *ino)
{
    if (ino && FI(ino)) FI(ino)->attr_expire = 0;
}

/* An entry answer (LOOKUP, MKNOD, MKDIR, SYMLINK, LINK, CREATE) as an inode. */
static struct inode *entry_inode(struct fuse_conn *fc, const struct fuse_entry_out *eo, int *err)
{
    if (!eo->nodeid) { *err = -ENOENT; return NULL; }
    if (!(eo->attr.mode & S_IFMT) || eo->nodeid == FUSE_ROOT_ID) { *err = -EIO; return NULL; }
    struct inode *ino = fuse_iget(fc, eo->nodeid, eo->generation, &eo->attr,
                                  fuse_expiry(eo->attr_valid, eo->attr_valid_nsec));
    if (!ino) { *err = -ENOMEM; return NULL; }
    FI(ino)->entry_expire = fuse_expiry(eo->entry_valid, eo->entry_valid_nsec);
    return ino;
}

static int do_lookup(struct inode *dir, const char *name, struct fuse_entry_out *eo)
{
    size_t n = strlen(name);
    if (n > NAME_MAX) return -ENAMETOOLONG;
    struct fuse_req *req = fuse_req_new(FC(dir), FUSE_LOOKUP, FI(dir)->nodeid, name, (uint32_t)n + 1, sizeof *eo);
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    if (r >= 0 && r < (int)sizeof *eo) r = -EIO;
    if (r >= 0) memcpy(eo, req->out, sizeof *eo);
    fuse_req_put(req);
    return r < 0 ? r : 0;
}

static struct inode *fuse_lookup(struct inode *dir, const char *name, int *err)
{
    struct fuse_entry_out eo;
    int r = do_lookup(dir, name, &eo);
    if (r) { *err = r; return NULL; }
    return entry_inode(FC(dir), &eo, err);
}

static int fuse_revalidate(struct inode *dir, struct dentry *d)
{
    struct inode *ino = d->inode;
    struct fuse_inode *fi = FI(ino), *pi = FI(dir);
    if (!fi || !pi) return 0;
    uint64_t now = clock_monotonic_ns();
    if (now < fi->entry_expire && d->d_time >= pi->inval_time) return 1;
    struct fuse_entry_out eo;
    int r = do_lookup(dir, d->name, &eo);
    if (r == -ENOENT) return 0;
    if (r) return r;
    if (!eo.nodeid) return 0;
    struct fuse_conn *fc = fi->fc;
    if (eo.nodeid != fi->nodeid || eo.generation != fi->generation ||
        (eo.attr.mode & S_IFMT) != (ino->mode & S_IFMT)) {
        /* another file has the name now: give back the answer's lookup */
        fuse_queue_forget(fc, eo.nodeid, 1);
        return 0;
    }
    spin_lock(&fc->ilock);
    fi->nlookup++;
    spin_unlock(&fc->ilock);
    fuse_apply_attr(ino, &eo.attr, fuse_expiry(eo.attr_valid, eo.attr_valid_nsec));
    fi->entry_expire = fuse_expiry(eo.entry_valid, eo.entry_valid_nsec);
    d->d_time = now;
    return 1;
}

/* Send a request whose answer is an entry, and make its inode. */
static int entry_request(struct inode *dir, uint32_t op, const void *a, uint32_t alen, const char *name,
                         const char *name2, struct inode **out)
{
    struct fuse_conn *fc = FC(dir);
    uint32_t nl = (uint32_t)strlen(name) + 1, n2 = name2 ? (uint32_t)strlen(name2) + 1 : 0;
    if (nl > NAME_MAX + 1) return -ENAMETOOLONG;
    struct fuse_req *req = fuse_req_new2(fc, op, FI(dir)->nodeid, a, alen, name, nl, name2, n2,
                                         sizeof(struct fuse_entry_out));
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    if (r >= 0 && r < (int)sizeof(struct fuse_entry_out)) r = -EIO;
    struct inode *ino = NULL;
    if (r >= 0) {
        int err = -EIO;
        ino = entry_inode(fc, req->out, &err);
        if (!ino) r = err;
    }
    fuse_req_put(req);
    expire_attr(dir);
    if (r < 0) return r;
    if (out) *out = ino;
    else inode_put(ino);
    return 0;
}

static int create_request(struct inode *dir, const char *name, uint32_t mode, uint32_t flags, struct inode **out,
                          bool keep);

static int fuse_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev, struct inode **out)
{
    struct fuse_conn *fc = FC(dir);
    if (!fc->no_mknod) {
        struct fuse_mknod_in in = { mode, (uint32_t)rdev, fuse_umask(), 0 };
        int r = entry_request(dir, FUSE_MKNOD, &in, fc->minor >= 12 ? sizeof in : 8, name, NULL, out);
        if (r != -ENOSYS || !S_ISREG(mode)) return r;
        fc->no_mknod = true;
    }
    if (!S_ISREG(mode) || fc->no_create) return -ENOSYS;
    /* A daemon without MKNOD: CREATE makes and opens it; the handle goes
     * at once (nobody opens it: this is mknod(2)). */
    return create_request(dir, name, mode, 0x41 /* O_WRONLY | O_CREAT */ | O_EXCL, out, false);
}

/* FUSE_CREATE: make the file and open it in one step, with the open's
 * flags.  The handle is kept for the open that follows in this task
 * (fuse_open_common), as Linux's atomic open does, or let go at once. */
static int create_request(struct inode *dir, const char *name, uint32_t mode, uint32_t flags, struct inode **out,
                          bool keep)
{
    struct fuse_conn *fc = FC(dir);
    uint32_t nl = (uint32_t)strlen(name) + 1;
    if (nl > NAME_MAX + 1) return -ENAMETOOLONG;
    struct fuse_create_in in = { flags, mode, fuse_umask(), 0 };
    struct fuse_req *req = fuse_req_new2(fc, FUSE_CREATE, FI(dir)->nodeid, &in, fc->minor >= 12 ? sizeof in : 8,
                                         name, nl, NULL, 0,
                                         sizeof(struct fuse_entry_out) + sizeof(struct fuse_open_out));
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    if (r == -ENOSYS) fc->no_create = true;
    if (r >= 0 && r < (int)(sizeof(struct fuse_entry_out) + sizeof(struct fuse_open_out))) r = -EIO;
    struct inode *ino = NULL;
    if (r >= 0) {
        int err = -EIO;
        const struct fuse_entry_out *eo = req->out;
        const struct fuse_open_out *oo = (const void *)((const uint8_t *)req->out + sizeof *eo);
        ino = entry_inode(fc, eo, &err);
        if (!ino) r = err;
        spin_lock(&fc->lock);
        fc->open_files++;       /* fuse_file_gone() takes it back */
        spin_unlock(&fc->lock);
        if (ino && keep) {
            fuse_stash_handle(FI(ino), oo->fh, oo->open_flags, flags);
        } else {
            struct fuse_release_in ri = { oo->fh, flags, 0, 0 };
            struct fuse_req *rel = fuse_req_new(fc, FUSE_RELEASE, eo->nodeid, &ri, sizeof ri, 0);
            if (rel) fuse_send_bg(rel);
            else fuse_file_gone(fc);
        }
    }
    fuse_req_put(req);
    expire_attr(dir);
    if (r < 0) return r;
    *out = ino;
    return 0;
}

static int fuse_create_open(struct inode *dir, const char *name, uint32_t mode, uint32_t flags, struct inode **out)
{
    struct fuse_conn *fc = FC(dir);
    if (!fc->no_create) {
        uint32_t f = (flags & ~(uint32_t)(O_NOCTTY | O_CLOEXEC | O_PATH | O_KEXEC)) | O_CREAT;
        int r = create_request(dir, name, mode, f, out, !(flags & O_PATH));
        if (r != -ENOSYS) return r;
    }
    /* no CREATE: MKNOD, and the VFS's open asks for a handle (OPEN) */
    return fuse_create(dir, name, mode, 0, out);
}

static int fuse_mkdir(struct inode *dir, const char *name, uint32_t mode, struct inode **out)
{
    struct fuse_mkdir_in in = { mode, fuse_umask() };
    return entry_request(dir, FUSE_MKDIR, &in, sizeof in, name, NULL, out);
}

static int fuse_symlink(struct inode *dir, const char *name, const char *target, struct inode **out)
{
    if (strlen(target) >= PATH_MAX) return -ENAMETOOLONG;
    return entry_request(dir, FUSE_SYMLINK, NULL, 0, name, target, out);
}

static int fuse_link(struct inode *dir, const char *name, struct inode *target)
{
    if (!FI(target) || FI(target)->fc != FC(dir)) return -EXDEV;
    struct fuse_link_in in = { FI(target)->nodeid };
    struct inode *ino = NULL;
    int r = entry_request(dir, FUSE_LINK, &in, sizeof in, name, NULL, &ino);
    if (r) return r;
    /* the same node: entry_inode found target and counted a lookup */
    inode_put(ino);
    expire_attr(target);
    return 0;
}

static int remove_name(struct inode *dir, uint32_t op, const char *name, struct inode *victim)
{
    uint32_t nl = (uint32_t)strlen(name) + 1;
    int r = fuse_simple(FC(dir), op, FI(dir)->nodeid, name, nl, NULL, 0);
    expire_attr(dir);
    if (r < 0) return r;
    if (victim) {
        if (victim->nlink && op == FUSE_UNLINK) victim->nlink--;
        else if (op == FUSE_RMDIR) victim->nlink = 0;
        expire_attr(victim);
        if (FI(victim)) FI(victim)->entry_expire = 0;
    }
    return 0;
}

static int fuse_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    return remove_name(dir, FUSE_UNLINK, name, victim);
}

static int fuse_rmdir(struct inode *dir, const char *name, struct inode *victim)
{
    return remove_name(dir, FUSE_RMDIR, name, victim);
}

static int fuse_rename(struct inode *odir, const char *oname, struct inode *ndir, const char *nname,
                       struct inode *victim)
{
    if (!FI(ndir) || FI(ndir)->fc != FC(odir)) return -EXDEV;
    struct fuse_rename_in in = { FI(ndir)->nodeid };
    struct fuse_req *req = fuse_req_new2(FC(odir), FUSE_RENAME, FI(odir)->nodeid, &in, sizeof in, oname,
                                         (uint32_t)strlen(oname) + 1, nname, (uint32_t)strlen(nname) + 1, 0);
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    fuse_req_put(req);
    expire_attr(odir);
    expire_attr(ndir);
    if (r < 0) return r;
    if (victim) {
        if (victim->nlink) victim->nlink--;
        expire_attr(victim);
    }
    return 0;
}

static int64_t fuse_readlink(struct inode *ino, char *buf, uint64_t len)
{
    struct fuse_req *req = fuse_req_new(FC(ino), FUSE_READLINK, FI(ino)->nodeid, NULL, 0, PATH_MAX);
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    if (r >= 0) {
        uint32_t n = (uint32_t)r;
        const char *s = req->out;
        if (n && s[n - 1] == 0) n--;                /* some daemons count the 0 */
        if (n > len) n = (uint32_t)len;
        memcpy(buf, s, n);
        r = (int)n;
    }
    fuse_req_put(req);
    return r;
}

static int send_setattr(struct inode *ino, struct fuse_setattr_in *in)
{
    struct fuse_attr_out out;
    int r = fuse_simple(FC(ino), FUSE_SETATTR, FI(ino)->nodeid, in, sizeof *in, &out, sizeof out);
    if (r < 0) return r;
    if (r < (int)sizeof out) return -EIO;
    if ((out.attr.mode & S_IFMT) != (ino->mode & S_IFMT)) return -EIO;
    fuse_apply_attr(ino, &out.attr, fuse_expiry(out.attr_valid, out.attr_valid_nsec));
    return 0;
}

static int fuse_truncate(struct inode *ino, uint64_t size)
{
    struct fuse_setattr_in in = { 0 };
    in.valid = FATTR_SIZE;
    in.size = size;
    fuse_cache_drop(FI(ino));
    return send_setattr(ino, &in);
}

static int fuse_setattr(struct inode *ino, const struct iattr *a)
{
    struct fuse_setattr_in in = { 0 };
    if (a->valid & ATTR_MODE) { in.valid |= FATTR_MODE; in.mode = a->mode; }
    /* chown: the ids as the daemon knows them (the mounter's namespace) */
    if (a->valid & ATTR_UID) {
        in.valid |= FATTR_UID;
        in.uid = from_kuid(FC(ino)->user_ns, a->uid);
        if (in.uid == INVALID_ID) return -EINVAL;
    }
    if (a->valid & ATTR_GID) {
        in.valid |= FATTR_GID;
        in.gid = from_kgid(FC(ino)->user_ns, a->gid);
        if (in.gid == INVALID_ID) return -EINVAL;
    }
    if (a->valid & ATTR_SIZE) { in.valid |= FATTR_SIZE; in.size = a->size; fuse_cache_drop(FI(ino)); }
    if (a->valid & ATTR_ATIME) {
        in.valid |= FATTR_ATIME | ((a->valid & ATTR_ATIME_NOW) ? FATTR_ATIME_NOW : 0);
        in.atime = (uint64_t)a->atime;
        in.atimensec = a->atime_ns;
    }
    if (a->valid & ATTR_MTIME) {
        in.valid |= FATTR_MTIME | ((a->valid & ATTR_MTIME_NOW) ? FATTR_MTIME_NOW : 0);
        in.mtime = (uint64_t)a->mtime;
        in.mtimensec = a->mtime_ns;
    }
    if (!in.valid) return 0;
    return send_setattr(ino, &in);
}

static int fuse_getattr(struct inode *ino)
{
    if (!fuse_allowed(FC(ino), caller_cred())) return -EACCES;
    return fuse_refresh_attr(ino, false);
}

static int fuse_permission(struct inode *ino, int mask, const struct cred *c)
{
    struct fuse_conn *fc = FC(ino);
    if (!fuse_allowed(fc, c)) return -EACCES;
    if (fc->default_permissions) {
        /* the kernel checks, with fresh attributes */
        int r = fuse_refresh_attr(ino, false);
        if (r) return r;
        return generic_permission(c, ino, mask);
    }
    /* The daemon decides, except that only what has an execute bit runs. */
    if ((mask & MAY_EXEC) && S_ISREG(ino->mode) && !(ino->mode & 0111)) {
        if (fuse_refresh_attr(ino, true) == 0 && (ino->mode & 0111)) return 0;
        return -EACCES;
    }
    return 0;
}

const struct inode_ops fuse_dir_iops = {
    .lookup = fuse_lookup,
    .create = fuse_create,
    .create_open = fuse_create_open,
    .mkdir = fuse_mkdir,
    .symlink = fuse_symlink,
    .link = fuse_link,
    .unlink = fuse_unlink,
    .rmdir = fuse_rmdir,
    .rename = fuse_rename,
    .revalidate = fuse_revalidate,
    .getattr = fuse_getattr,
    .setattr = fuse_setattr,
    .permission = fuse_permission,
};

const struct inode_ops fuse_file_iops = {
    .truncate = fuse_truncate,
    .getattr = fuse_getattr,
    .setattr = fuse_setattr,
    .permission = fuse_permission,
};

const struct inode_ops fuse_link_iops = {
    .readlink = fuse_readlink,
    .getattr = fuse_getattr,
    .setattr = fuse_setattr,
    .permission = fuse_permission,
};

/* ---- reading directories ---- */

static int dir_open(struct inode *ino, struct file *f)
{
    return fuse_open_common(ino, f, true);
}

static int dir_release(struct inode *ino, struct file *f)
{
    return fuse_release_common(ino, f);
}

/* Called with f->pos_lock held; f->pos is the daemon's offset cookie. */
static int64_t dir_getdents(struct file *f, void *kbuf, uint64_t len)
{
    struct fuse_file *ff = f->priv;
    struct inode *dir = f->inode;
    struct fuse_conn *fc = FC(dir);
    if (!ff) return -EBADF;
    bool plus = fc->readdirplus && f->dentry;
    /* A FUSE record is at least as large as the dirent64 it becomes, so
     * an answer of len bytes always fits; readdirplus records carry an
     * entry each and are asked for in a larger piece. */
    uint32_t size = (uint32_t)MIN(len, (uint64_t)FUSE_MAX_IO);
    if (plus) size = (uint32_t)MIN((uint64_t)size * 4, (uint64_t)FUSE_MAX_IO);
    if (size < 4096) size = 4096;
    struct fuse_read_in in = { 0 };
    in.fh = ff->fh;
    in.offset = f->pos;
    in.size = size;
    struct fuse_req *req = fuse_req_new(fc, plus ? FUSE_READDIRPLUS : FUSE_READDIR, FI(dir)->nodeid, &in,
                                        sizeof in, size);
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    if (r == -ENOSYS && plus) {
        fuse_req_put(req);
        fc->readdirplus = false;
        return dir_getdents(f, kbuf, len);
    }
    if (r < 0) { fuse_req_put(req); return r; }
    const uint8_t *p = req->out, *end = p + r;
    uint64_t used = 0;
    bool any = false, full = false;
    while (p < end && !full) {
        const struct fuse_entry_out *eo = NULL;
        if (plus) {
            if (end - p < (long)FUSE_NAME_OFFSET_DIRENTPLUS) break;
            eo = (const struct fuse_entry_out *)p;
            p += sizeof *eo;
        }
        if (end - p < FUSE_NAME_OFFSET) break;
        const struct fuse_dirent *de = (const struct fuse_dirent *)p;
        uint64_t rec = FUSE_DIRENT_SIZE(de);
        if (de->namelen == 0 || de->namelen > 1024 || (uint64_t)(end - p) < FUSE_NAME_OFFSET + de->namelen) break;
        p += rec > (uint64_t)(end - p) ? (uint64_t)(end - p) : rec;
        any = true;
        if (de->namelen > NAME_MAX) continue;       /* no Linux program could open it */
        char name[NAME_MAX + 1];
        memcpy(name, de->name, de->namelen);
        name[de->namelen] = 0;
        if (memchr(name, '/', de->namelen) || memchr(name, 0, de->namelen)) continue;
        if (eo && eo->nodeid && strcmp(name, ".") && strcmp(name, "..")) {
            int err;
            struct inode *ino = entry_inode(fc, eo, &err);
            if (ino) vfs_prime_child(f->dentry, name, ino);
        }
        size_t n = dirent_emit((uint8_t *)kbuf + used, len - used, de->ino, (int64_t)de->off,
                               (uint8_t)de->type, name);
        if (!n) { full = true; break; }
        used += n;
        f->pos = de->off;
    }
    fuse_req_put(req);
    if (!used && any && full) return -EINVAL;
    return (int64_t)used;
}

static int64_t dir_lseek(struct file *f, int64_t off, int whence)
{
    mutex_lock(&f->pos_lock);
    int64_t r;
    if (whence == SEEK_SET && off >= 0) r = (int64_t)(f->pos = (uint64_t)off);
    else if (whence == SEEK_CUR && (int64_t)f->pos + off >= 0) r = (int64_t)(f->pos += (uint64_t)off);
    else r = -EINVAL;
    mutex_unlock(&f->pos_lock);
    return r;
}

static int dir_fsync(struct file *f)
{
    struct fuse_file *ff = f->priv;
    struct fuse_conn *fc = FC(f->inode);
    if (!ff || fc->no_fsyncdir) return 0;
    struct fuse_fsync_in in = { ff->fh, 0, 0 };
    int r = fuse_simple(fc, FUSE_FSYNCDIR, FI(f->inode)->nodeid, &in, sizeof in, NULL, 0);
    if (r == -ENOSYS) { fc->no_fsyncdir = true; r = 0; }
    return r < 0 ? r : 0;
}

const struct file_ops fuse_dir_fops = {
    .open = dir_open,
    .release = dir_release,
    .getdents = dir_getdents,
    .lseek = dir_lseek,
    .fsync = dir_fsync,
};
