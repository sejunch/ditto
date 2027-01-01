/*
 * sys_fs.c: file and directory system calls.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/nsproxy.h>
#include <kernel/landlock.h>
#include <kernel/inotify.h>
#include <kernel/pipe.h>
#include <kernel/time.h>
#include <lib/string.h>

/* ---- helpers ---- */

int user_path(const char *upath, char *kpath, bool allow_empty)
{
    if (!upath) return allow_empty ? (kpath[0] = 0, 0) : -EFAULT;
    long n = strncpy_from_user(kpath, upath, PATH_MAX);
    if (n < 0) return (int)n;
    if (n >= PATH_MAX) return -ENAMETOOLONG;
    if (n == 0 && !allow_empty) return -ENOENT;
    return 0;
}

char *user_path_alloc(const char *upath, bool allow_empty)
{
    char *k = kmalloc(PATH_MAX);
    if (!k) return ERR_PTR(-ENOMEM);
    int r = user_path(upath, k, allow_empty);
    if (r) { kfree(k); return ERR_PTR(r); }
    return k;
}

int dirfd_base(int dirfd, const char *path, struct dentry **base)
{
    *base = NULL;
    if (path[0] == '/' || dirfd == AT_FDCWD) return 0;
    struct file *f = fd_get(dirfd);
    if (!f) return -EBADF;
    if (!S_ISDIR(f->inode->mode)) { file_put(f); return -ENOTDIR; }
    *base = dget(f->dentry);
    file_put(f);
    return 0;
}

/* The common shape of a path call: copy the path, find the base. */
struct patharg {
    char *path;
    struct dentry *base;
};

static int patharg_get(struct patharg *pa, int dirfd, const char *upath, bool allow_empty)
{
    pa->base = NULL;
    pa->path = user_path_alloc(upath, allow_empty);
    if (IS_ERR_VALUE(pa->path)) { int r = (int)PTR_ERR(pa->path); pa->path = NULL; return r; }
    if (allow_empty && !pa->path[0]) return 0;     /* AT_EMPTY_PATH: dirfd is the file itself, of any kind */
    int r = dirfd_base(dirfd, pa->path, &pa->base);
    if (r) { kfree(pa->path); pa->path = NULL; }
    return r;
}

static void patharg_put(struct patharg *pa)
{
    if (pa->base) dput(pa->base);
    kfree(pa->path);
}

/* ---- read and write ---- */

int64_t sys_read(int fd, void *buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = access_ok((uint64_t)buf, n) ? vfs_read(f, buf, n, true) : -EFAULT;
    file_put(f);
    return r;
}

int64_t sys_write(int fd, const void *buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = access_ok((uint64_t)buf, n) ? vfs_write(f, buf, n, true) : -EFAULT;
    file_put(f);
    return r;
}

int64_t sys_pread64(int fd, void *buf, uint64_t n, int64_t off)
{
    if (off < 0) return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = access_ok((uint64_t)buf, n) ? vfs_pread(f, buf, n, (uint64_t)off, true) : -EFAULT;
    file_put(f);
    return r;
}

int64_t sys_pwrite64(int fd, const void *buf, uint64_t n, int64_t off)
{
    if (off < 0) return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = access_ok((uint64_t)buf, n) ? vfs_pwrite(f, buf, n, (uint64_t)off, true) : -EFAULT;
    file_put(f);
    return r;
}

struct iovec_k { uint64_t base, len; };
#define UIO_MAXIOV 1024

/* readv/writev and their positioned forms; off < 0 means "at f->pos". */
static int64_t do_rw_vec(int fd, const struct iovec_k *uiov, int cnt, int64_t off, bool write)
{
    if (cnt < 0 || cnt > UIO_MAXIOV) return -EINVAL;
    if (cnt == 0) return 0;
    struct iovec_k *iov = kmalloc((size_t)cnt * sizeof *iov);
    if (!iov) return -ENOMEM;
    int64_t total = 0, r = 0;
    if (copy_from_user(iov, uiov, (size_t)cnt * sizeof *iov)) { kfree(iov); return -EFAULT; }
    for (int i = 0; i < cnt; i++) {
        if ((int64_t)iov[i].len < 0 || total + (int64_t)iov[i].len < total) { kfree(iov); return -EINVAL; }
        if (!access_ok(iov[i].base, iov[i].len)) { kfree(iov); return -EFAULT; }
    }
    struct file *f = fd_get(fd);
    if (!f) { kfree(iov); return -EBADF; }
    if (write && off < 0 && f->fops && f->fops->message_writes) {
        /* One message, as it came (/dev/fuse: a header and its reply). */
        for (int i = 0; i < cnt; i++) total += (int64_t)iov[i].len;
        if (total > (1 << 21)) { file_put(f); kfree(iov); return -EINVAL; }
        char *k = total ? kmalloc((size_t)total) : NULL;
        if (total && !k) { file_put(f); kfree(iov); return -ENOMEM; }
        int64_t at = 0;
        for (int i = 0; i < cnt && r == 0; i++) {
            if (copy_from_user(k + at, (const void *)iov[i].base, iov[i].len)) r = -EFAULT;
            at += (int64_t)iov[i].len;
        }
        if (r == 0) r = vfs_write(f, k, (uint64_t)total, false);
        kfree(k);
        file_put(f);
        kfree(iov);
        return r;
    }
    for (int i = 0; i < cnt; i++) {
        if (!iov[i].len) continue;
        void *b = (void *)iov[i].base;
        if (off >= 0) r = write ? vfs_pwrite(f, b, iov[i].len, (uint64_t)off + (uint64_t)total, true)
                                : vfs_pread(f, b, iov[i].len, (uint64_t)off + (uint64_t)total, true);
        else r = write ? vfs_write(f, b, iov[i].len, true) : vfs_read(f, b, iov[i].len, true);
        if (r < 0) break;
        total += r;
        if ((uint64_t)r < iov[i].len) break;
    }
    file_put(f);
    kfree(iov);
    return total ? total : r;
}

int64_t sys_readv(int fd, const struct iovec_k *iov, int cnt) { return do_rw_vec(fd, iov, cnt, -1, false); }
int64_t sys_writev(int fd, const struct iovec_k *iov, int cnt) { return do_rw_vec(fd, iov, cnt, -1, true); }

int64_t sys_preadv(int fd, const struct iovec_k *iov, int cnt, int64_t off)
{
    return off < 0 ? -EINVAL : do_rw_vec(fd, iov, cnt, off, false);
}

int64_t sys_pwritev(int fd, const struct iovec_k *iov, int cnt, int64_t off)
{
    return off < 0 ? -EINVAL : do_rw_vec(fd, iov, cnt, off, true);
}

int64_t sys_lseek(int fd, int64_t off, int whence)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = vfs_lseek(f, off, whence);
    file_put(f);
    return r;
}

/* ---- open and close ---- */

int64_t sys_openat(int dirfd, const char *upath, uint32_t flags, uint32_t mode)
{
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, false);
    if (r) return r;
    struct file *f;
    r = vfs_open_at(pa.base, pa.path, flags & ~(O_CLOEXEC | O_KEXEC), mode, &f);
    patharg_put(&pa);
    if (r) return r;
    r = fd_install(current->files, f, 0, flags & O_CLOEXEC);
    if (r < 0) file_put(f);
    return r;
}

int64_t sys_open(const char *path, uint32_t flags, uint32_t mode)
{
    return sys_openat(AT_FDCWD, path, flags, mode);
}

int64_t sys_creat(const char *path, uint32_t mode)
{
    return sys_openat(AT_FDCWD, path, O_CREAT | O_WRONLY | O_TRUNC, mode);
}

int64_t sys_close(int fd)
{
    return fd_close(current->files, fd);
}

int64_t sys_close_range(uint32_t first, uint32_t last, uint32_t flags)
{
    if (flags & ~4u /* CLOSE_RANGE_CLOEXEC */) return -EINVAL;
    if (first > last) return -EINVAL;
    struct files *fs = current->files;
    for (uint64_t fd = first; fd <= last && fd < (uint64_t)fs->count; fd++) {
        if (flags & 4u) fd_set_cloexec((int)fd, true);
        else fd_close(fs, (int)fd);
    }
    return 0;
}

/* ---- stat ---- */

static int lookup_for_stat(int dirfd, const char *upath, int flags, struct inode **ino,
                           struct dentry **dout)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | 0x800 /* AT_NO_AUTOMOUNT */ | 0x6000 /* sync */))
        return -EINVAL;
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, flags & AT_EMPTY_PATH);
    if (r) return r;
    if (!pa.path[0]) {
        /* AT_EMPTY_PATH: the file dirfd itself (any kind of file). */
        patharg_put(&pa);
        if (dirfd == AT_FDCWD) {
            *dout = dget(current->fs->cwd);
            *ino = (*dout)->inode;
            return 0;
        }
        struct file *f = fd_get(dirfd);
        if (!f) return -EBADF;
        if (f->dentry) {
            *dout = dget(f->dentry);
            *ino = f->inode;
            r = 0;
        } else {
            *dout = NULL;               /* an anonymous file (a pipe): hold the inode */
            *ino = inode_get(f->inode);
            r = 1;
        }
        file_put(f);
        return r;
    }
    struct dentry *d;
    r = vfs_lookup_at(pa.base, pa.path, (flags & AT_SYMLINK_NOFOLLOW) ? 0 : LOOKUP_FOLLOW, &d, NULL);
    patharg_put(&pa);
    if (r) return r;
    *dout = d;
    *ino = d->inode;
    return 0;
}

/* lookup_for_stat returns 0 with a dentry reference in *d, or 1 with an
 * inode reference only; this drops whichever it was. */
static void stat_release(struct dentry *d, struct inode *ino, int how)
{
    if (how == 1) inode_put(ino);
    else dput(d);
}

int64_t sys_newfstatat(int dirfd, const char *upath, struct linux_stat *ust, int flags)
{
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(dirfd, upath, flags, &ino, &d);
    if (how < 0) return how;
    struct linux_stat st;
    int gr = vfs_getattr(ino, &st);
    stat_release(d, ino, how);
    if (gr) return gr;
    return copy_to_user(ust, &st, sizeof st) ? -EFAULT : 0;
}

int64_t sys_stat(const char *p, struct linux_stat *st) { return sys_newfstatat(AT_FDCWD, p, st, 0); }
int64_t sys_lstat(const char *p, struct linux_stat *st) { return sys_newfstatat(AT_FDCWD, p, st, AT_SYMLINK_NOFOLLOW); }

int64_t sys_fstat(int fd, struct linux_stat *ust)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    struct linux_stat st;
    int gr = vfs_getattr(f->inode, &st);
    file_put(f);
    if (gr) return gr;
    return copy_to_user(ust, &st, sizeof st) ? -EFAULT : 0;
}

struct statx_ts { int64_t sec; uint32_t nsec; int32_t pad; };
struct statx_k {
    uint32_t mask, blksize;
    uint64_t attributes;
    uint32_t nlink, uid, gid;
    uint16_t mode, pad1;
    uint64_t ino, size, blocks, attributes_mask;
    struct statx_ts atime, btime, ctime, mtime;
    uint32_t rdev_major, rdev_minor, dev_major, dev_minor;
    uint64_t spare[14];
};
_Static_assert(sizeof(struct statx_k) == 256, "statx");

int64_t sys_statx(int dirfd, const char *upath, int flags, uint32_t mask, struct statx_k *ubuf)
{
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(dirfd, upath, flags, &ino, &d);
    if (how < 0) return how;
    struct linux_stat st;
    int gr = vfs_getattr(ino, &st);
    stat_release(d, ino, how);
    if (gr) return gr;
    struct statx_k x;
    memset(&x, 0, sizeof x);
    x.mask = 0x7FF;                 /* STATX_BASIC_STATS */
    x.blksize = (uint32_t)st.st_blksize;
    x.nlink = (uint32_t)st.st_nlink;
    x.uid = st.st_uid;
    x.gid = st.st_gid;
    x.mode = (uint16_t)st.st_mode;
    x.ino = st.st_ino;
    x.size = (uint64_t)st.st_size;
    x.blocks = (uint64_t)st.st_blocks;
    x.atime.sec = st.st_atime;
    x.mtime.sec = st.st_mtime;
    x.ctime.sec = st.st_ctime;
    x.atime.nsec = (uint32_t)st.st_atime_nsec;
    x.mtime.nsec = (uint32_t)st.st_mtime_nsec;
    x.ctime.nsec = (uint32_t)st.st_ctime_nsec;
    x.rdev_major = MAJOR(st.st_rdev);
    x.rdev_minor = MINOR(st.st_rdev);
    x.dev_major = MAJOR(st.st_dev);
    x.dev_minor = MINOR(st.st_dev);
    return copy_to_user(ubuf, &x, sizeof x) ? -EFAULT : 0;
}

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

int64_t sys_faccessat2(int dirfd, const char *upath, int mode, int flags)
{
    if (mode & ~7) return -EINVAL;
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | 0x200 /* AT_EACCESS */)) return -EINVAL;
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(dirfd, upath, flags & ~0x200, &ino, &d);
    if (how < 0) return how;
    /* access() asks with the real ids (a set-user-id program checking
     * for its caller); AT_EACCESS with the effective ones. */
    const struct cred *me = caller_cred();
    struct cred as = me ? *me : (struct cred){ 0 };
    if (me && !(flags & 0x200)) {
        as.fsuid = me->uid;
        as.fsgid = me->gid;
        /* and the capabilities the real uid would have (Linux's access()) */
        if (!(me->securebits & SECBIT_NO_SETUID_FIXUP))
            as.cap_effective = me->uid == make_kuid(current_user_ns(), 0) ? me->cap_permitted : 0;
    }
    int r = 0;
    if (mode && me) r = inode_permission_cred(&as, ino, mode & 7);
    stat_release(d, ino, how);
    return r;
}

int64_t sys_faccessat(int dirfd, const char *p, int mode) { return sys_faccessat2(dirfd, p, mode, 0); }
int64_t sys_access(const char *p, int mode) { return sys_faccessat2(AT_FDCWD, p, mode, 0); }

/* ---- the working directory ---- */

int64_t sys_getcwd(char *ubuf, uint64_t size)
{
    char *k = kmalloc(PATH_MAX);
    if (!k) return -ENOMEM;
    int n = vfs_path_of(current->fs->cwd, k, PATH_MAX);
    int64_t r;
    if (n < 0) r = n;
    else if ((uint64_t)n + 1 > size) r = -ERANGE;
    else r = copy_to_user(ubuf, k, (size_t)n + 1) ? -EFAULT : n + 1;
    kfree(k);
    return r;
}

static int set_dir(struct dentry *d, bool root)
{
    if (!S_ISDIR(d->inode->mode)) { dput(d); return -ENOTDIR; }
    int r = inode_permission(d->inode, MAY_EXEC);
    if (r) { dput(d); return r; }
    fs_ctx_set_dir(current->fs, root, d);
    return 0;
}

int64_t sys_chdir(const char *upath)
{
    struct patharg pa;
    int r = patharg_get(&pa, AT_FDCWD, upath, false);
    if (r) return r;
    struct dentry *d;
    r = vfs_lookup_at(NULL, pa.path, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &d, NULL);
    patharg_put(&pa);
    return r ? r : set_dir(d, false);
}

int64_t sys_fchdir(int fd)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    struct dentry *d = f->dentry ? dget(f->dentry) : NULL;
    file_put(f);
    return d ? set_dir(d, false) : -ENOTDIR;
}

int64_t sys_chroot(const char *upath)
{
    if (!ns_capable(current_user_ns(), CAP_SYS_CHROOT)) return -EPERM;
    struct patharg pa;
    int r = patharg_get(&pa, AT_FDCWD, upath, false);
    if (r) return r;
    struct dentry *d;
    r = vfs_lookup_at(NULL, pa.path, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, &d, NULL);
    patharg_put(&pa);
    return r ? r : set_dir(d, true);
}

/* ---- names ---- */

int64_t sys_mkdirat(int dirfd, const char *upath, uint32_t mode)
{
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, false);
    if (r) return r;
    uint32_t um = current->fs->umask;
    r = vfs_mkdir_at(pa.base, pa.path, mode & 07777 & ~um);
    patharg_put(&pa);
    return r;
}

int64_t sys_mkdir(const char *p, uint32_t mode) { return sys_mkdirat(AT_FDCWD, p, mode); }

int64_t sys_mknodat(int dirfd, const char *upath, uint32_t mode, uint32_t dev)
{
    uint32_t type = mode & S_IFMT;
    if (type == 0) mode |= S_IFREG;
    else if (type != S_IFREG && type != S_IFCHR && type != S_IFBLK && type != S_IFIFO &&
             type != S_IFSOCK) return -EINVAL;
    if ((type == S_IFCHR || type == S_IFBLK) && !capable_cap(CAP_MKNOD)) return -EPERM;
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, false);
    if (r) return r;
    uint32_t um = current->fs->umask;
    /* Linux's dev_t from mknod is (major << 8 | minor) for small numbers. */
    r = vfs_mknod_at(pa.base, pa.path, (mode & S_IFMT) | (mode & 07777 & ~um),
                     MKDEV((dev >> 8) & 0xFFF, dev & 0xFF));
    patharg_put(&pa);
    return r;
}

int64_t sys_mknod(const char *p, uint32_t mode, uint32_t dev) { return sys_mknodat(AT_FDCWD, p, mode, dev); }

int64_t sys_unlinkat(int dirfd, const char *upath, int flags)
{
    if (flags & ~AT_REMOVEDIR) return -EINVAL;
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, false);
    if (r) return r;
    r = vfs_unlink_at(pa.base, pa.path, flags & AT_REMOVEDIR);
    patharg_put(&pa);
    return r;
}

int64_t sys_unlink(const char *p) { return sys_unlinkat(AT_FDCWD, p, 0); }
int64_t sys_rmdir(const char *p) { return sys_unlinkat(AT_FDCWD, p, AT_REMOVEDIR); }

int64_t sys_symlinkat(const char *utarget, int dirfd, const char *upath)
{
    char *target = user_path_alloc(utarget, false);
    if (IS_ERR_VALUE(target)) return PTR_ERR(target);
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, false);
    if (!r) {
        r = vfs_symlink_at(pa.base, target, pa.path);
        patharg_put(&pa);
    }
    kfree(target);
    return r;
}

int64_t sys_symlink(const char *t, const char *p) { return sys_symlinkat(t, AT_FDCWD, p); }

int64_t sys_readlinkat(int dirfd, const char *upath, char *ubuf, int64_t size)
{
    if (size <= 0) return -EINVAL;
    struct patharg pa;
    int r = patharg_get(&pa, dirfd, upath, false);
    if (r) return r;
    char *k = kmalloc(PATH_MAX);
    int64_t n = k ? vfs_readlink_at(pa.base, pa.path, k, PATH_MAX) : -ENOMEM;
    patharg_put(&pa);
    if (n >= 0) {
        if (n > size) n = size;
        if (copy_to_user(ubuf, k, (size_t)n)) n = -EFAULT;
    }
    kfree(k);
    return n;
}

int64_t sys_readlink(const char *p, char *b, int64_t n) { return sys_readlinkat(AT_FDCWD, p, b, n); }

int64_t sys_linkat(int odirfd, const char *uold, int ndirfd, const char *unew, int flags)
{
    if (flags & ~(AT_SYMLINK_FOLLOW | AT_EMPTY_PATH)) return -EINVAL;
    if (flags & AT_EMPTY_PATH) return -ENOENT;          /* needs CAP_DAC_READ_SEARCH-style lookup */
    struct patharg o, n;
    int r = patharg_get(&o, odirfd, uold, false);
    if (r) return r;
    r = patharg_get(&n, ndirfd, unew, false);
    if (!r) {
        r = vfs_link_at(o.base, o.path, n.base, n.path, flags);
        patharg_put(&n);
    }
    patharg_put(&o);
    return r;
}

int64_t sys_link(const char *o, const char *n) { return sys_linkat(AT_FDCWD, o, AT_FDCWD, n, 0); }

#define RENAME_NOREPLACE 1
#define RENAME_EXCHANGE 2
#define RENAME_WHITEOUT 4

int64_t sys_renameat2(int odirfd, const char *uold, int ndirfd, const char *unew, uint32_t flags)
{
    if (flags & ~RENAME_NOREPLACE) return -EINVAL;      /* EXCHANGE/WHITEOUT not supported */
    struct patharg o, n;
    int r = patharg_get(&o, odirfd, uold, false);
    if (r) return r;
    r = patharg_get(&n, ndirfd, unew, false);
    if (!r) {
        if (flags & RENAME_NOREPLACE) {
            struct dentry *d;
            if (vfs_lookup_at(n.base, n.path, 0, &d, NULL) == 0) { dput(d); r = -EEXIST; }
        }
        if (!r) r = vfs_rename_at(o.base, o.path, n.base, n.path);
        patharg_put(&n);
    }
    patharg_put(&o);
    return r;
}

int64_t sys_renameat(int od, const char *o, int nd, const char *n) { return sys_renameat2(od, o, nd, n, 0); }
int64_t sys_rename(const char *o, const char *n) { return sys_renameat2(AT_FDCWD, o, AT_FDCWD, n, 0); }

int64_t sys_getdents64(int fd, void *buf, uint64_t len)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = access_ok((uint64_t)buf, len) ? vfs_getdents(f, buf, len, true) : -EFAULT;
    file_put(f);
    return r;
}

/* ---- descriptors ---- */

/* ---- pipes ---- */

int64_t sys_pipe2(int *ufds, uint32_t flags)
{
    if (flags & ~(O_CLOEXEC | O_NONBLOCK | 040000 /* O_DIRECT */)) return -EINVAL;
    struct file *rd, *wr;
    int r = pipe_create(&rd, &wr, flags);
    if (r) return r;
    bool cloexec = flags & O_CLOEXEC;
    int fds[2] = { -1, -1 };
    fds[0] = fd_install(current->files, rd, 0, cloexec);
    if (fds[0] < 0) { file_put(rd); file_put(wr); return fds[0]; }
    fds[1] = fd_install(current->files, wr, 0, cloexec);
    if (fds[1] < 0) { fd_close(current->files, fds[0]); file_put(wr); return fds[1]; }
    if (copy_to_user(ufds, fds, sizeof fds)) {
        fd_close(current->files, fds[0]);
        fd_close(current->files, fds[1]);
        return -EFAULT;
    }
    return 0;
}

int64_t sys_pipe(int *ufds) { return sys_pipe2(ufds, 0); }

int64_t sys_dup(int fd) { return fd_dup(fd, 0, 0, false, false); }

int64_t sys_dup3(int oldfd, int newfd, int flags)
{
    if (flags & ~O_CLOEXEC) return -EINVAL;
    if (oldfd == newfd) return -EINVAL;
    return fd_dup(oldfd, newfd, 0, flags & O_CLOEXEC, true);
}

int64_t sys_dup2(int oldfd, int newfd)
{
    if (oldfd == newfd) {
        struct file *f = fd_get(oldfd);
        if (!f) return -EBADF;
        file_put(f);
        return newfd;
    }
    return fd_dup(oldfd, newfd, 0, false, true);
}

#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define F_GETLK 5
#define F_SETLK 6
#define F_SETLKW 7
#define F_SETOWN 8
#define F_GETOWN 9
#define F_DUPFD_CLOEXEC 1030
#define F_OFD_GETLK 36
#define F_OFD_SETLK 37
#define F_OFD_SETLKW 38
#define FD_CLOEXEC 1
#define F_UNLCK 2

struct flock_k { int16_t type, whence; int64_t start, len; int32_t pid; };

#define SETFL_MASK (O_APPEND | O_NONBLOCK | 020000 /* O_ASYNC */ | 040000 /* O_DIRECT */ | 01000000 /* O_NOATIME */)

int64_t sys_fcntl(int fd, int cmd, uint64_t arg)
{
    switch (cmd) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
        if ((int64_t)arg < 0 || arg >= FD_MAX) return -EINVAL;
        return fd_dup(fd, 0, (int)arg, cmd == F_DUPFD_CLOEXEC, false);
    }
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = 0;
    switch (cmd) {
    case F_GETFD: r = fd_get_cloexec(fd) ? FD_CLOEXEC : 0; break;
    case F_SETFD: fd_set_cloexec(fd, arg & FD_CLOEXEC); break;
    case F_GETFL: r = f->flags & ~O_CLOEXEC; break;
    case F_SETFL: {
        uint32_t old, nw;
        do {
            old = __atomic_load_n(&f->flags, __ATOMIC_RELAXED);
            nw = (old & ~SETFL_MASK) | ((uint32_t)arg & SETFL_MASK);
        } while (!__atomic_compare_exchange_n(&f->flags, &old, nw, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
        break;
    }
    case F_GETLK:
    case F_OFD_GETLK: {
        /* Ditto has no byte-range locks yet: everything reads as unlocked. */
        struct flock_k fl;
        if (copy_from_user(&fl, (void *)arg, sizeof fl)) { r = -EFAULT; break; }
        fl.type = F_UNLCK;
        r = copy_to_user((void *)arg, &fl, sizeof fl) ? -EFAULT : 0;
        break;
    }
    case F_SETLK: case F_SETLKW: case F_OFD_SETLK: case F_OFD_SETLKW:
        r = 0;                       /* single-user system: advisory locks always succeed */
        break;
    case F_GETOWN: r = 0; break;
    case F_SETOWN: r = 0; break;
    case F_GETPIPE_SZ:
    case F_SETPIPE_SZ: r = pipe_fcntl(f, cmd, arg); break;
    case F_ADD_SEALS:
    case F_GET_SEALS: r = ramfs_seal_fcntl(f, cmd, arg); break;
    default: r = -EINVAL;
    }
    file_put(f);
    return r;
}

#define FIONCLEX 0x5450
#define FIOCLEX  0x5451
#define FIONBIO  0x5421

int64_t sys_ioctl(int fd, uint32_t cmd, uint64_t arg)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r;
    switch (cmd) {
    case FIOCLEX: fd_set_cloexec(fd, true); r = 0; break;
    case FIONCLEX: fd_set_cloexec(fd, false); r = 0; break;
    case FIONBIO: {
        int on;
        if (copy_from_user(&on, (void *)arg, sizeof on)) { r = -EFAULT; break; }
        if (on) __atomic_or_fetch(&f->flags, O_NONBLOCK, __ATOMIC_RELAXED);
        else __atomic_and_fetch(&f->flags, ~(uint32_t)O_NONBLOCK, __ATOMIC_RELAXED);
        r = 0;
        break;
    }
    default:
        r = f->fops && f->fops->ioctl ? f->fops->ioctl(f, cmd, arg) : -ENOTTY;
    }
    file_put(f);
    return r;
}

/* ---- sizes, modes and times ---- */

int64_t sys_ftruncate(int fd, int64_t len)
{
    if (len < 0) return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r;
    if ((f->flags & O_ACCMODE) == O_RDONLY) r = -EINVAL;
    else if (!S_ISREG(f->inode->mode)) r = -EINVAL;
    else r = vfs_truncate(f->inode, (uint64_t)len);
    if (r == 0) fsnotify_file(f, IN_MODIFY);
    file_put(f);
    return r;
}

int64_t sys_truncate(const char *upath, int64_t len)
{
    if (len < 0) return -EINVAL;
    struct patharg pa;
    int r = patharg_get(&pa, AT_FDCWD, upath, false);
    if (r) return r;
    struct dentry *d;
    r = vfs_lookup_at(NULL, pa.path, LOOKUP_FOLLOW, &d, NULL);
    patharg_put(&pa);
    if (r) return r;
    if (S_ISDIR(d->inode->mode)) r = -EISDIR;
    else if (!S_ISREG(d->inode->mode)) r = -EINVAL;
    else if (vfs_dentry_readonly(d)) r = -EROFS;
    else if ((r = inode_permission(d->inode, MAY_WRITE))) ;
    else r = vfs_truncate(d->inode, (uint64_t)len);
    if (r == 0) fsnotify_dentry(d, IN_MODIFY);
    dput(d);
    return r;
}

int64_t sys_fsync(int fd)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int r = f->fops && f->fops->fsync ? f->fops->fsync(f) : 0;
    file_put(f);
    return r;
}

int64_t sys_fdatasync(int fd) { return sys_fsync(fd); }
int64_t sys_sync(void)
{
    vfs_sync_all();
    return 0;
}

int64_t sys_syncfs(int fd)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    struct super *sb = f->inode->sb;
    int r = sb && sb->ops && sb->ops->sync ? sb->ops->sync(sb) : 0;
    file_put(f);
    return r;
}

int64_t sys_umask(uint32_t mask)
{
    struct fs_ctx *c = current->fs;
    uint32_t old = c->umask;
    c->umask = mask & 0777;
    return old;
}

static bool on_readonly(struct inode *ino) { return ino->sb && ino->sb->readonly; }

/* Read-only by its file system or by the mount it was reached through. */
static bool readonly_at(struct dentry *d, struct inode *ino) { return d ? vfs_dentry_readonly(d) : on_readonly(ino); }

/* IN_ATTRIB for a file found by path (d) or held only by its inode. */
static void attrib_changed(struct dentry *d, struct inode *ino)
{
    if (d) fsnotify_dentry(d, IN_ATTRIB);
    else fsnotify_inode(ino, IN_ATTRIB);
}

static int set_mode(struct dentry *d, struct inode *ino, uint32_t mode)
{
    if (readonly_at(d, ino)) return -EROFS;
    /* Only the owner (or root) changes a mode; set-group-id on a file
     * whose group the caller is not in is dropped, as on Linux. */
    if (!owner_or_capable(ino)) return -EPERM;
    const struct cred *c = caller_cred();
    if (c && !S_ISDIR(ino->mode) && !cred_in_group(c, ino->gid) && !capable_wrt_inode(c, ino, CAP_FSETID) &&
        !(ino->sb && ino->sb->remote_perms))
        mode &= ~(uint32_t)S_ISGID;
    if (ino->iops && ino->iops->setattr) {
        struct iattr a = { .valid = ATTR_MODE, .mode = (ino->mode & S_IFMT) | (mode & 07777) };
        return ino->iops->setattr(ino, &a);
    }
    mutex_lock(&ino->lock);
    ino->mode = (ino->mode & S_IFMT) | (mode & 07777);
    mutex_unlock(&ino->lock);
    inode_touch(ino, false, true);
    return 0;
}

int64_t sys_fchmod(int fd, uint32_t mode)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int r = set_mode(f->dentry, f->inode, mode);
    if (r == 0) fsnotify_file(f, IN_ATTRIB);
    file_put(f);
    return r;
}

int64_t sys_fchmodat(int dirfd, const char *upath, uint32_t mode)
{
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(dirfd, upath, 0, &ino, &d);
    if (how < 0) return how;
    int r = set_mode(d, ino, mode);
    if (r == 0) attrib_changed(d, ino);
    stat_release(d, ino, how);
    return r;
}

int64_t sys_chmod(const char *p, uint32_t mode) { return sys_fchmodat(AT_FDCWD, p, mode); }

/* fchmodat2 takes flags.  Symlinks have no mode of their own, so
 * AT_SYMLINK_NOFOLLOW on one is refused, as on Linux. */
int64_t sys_fchmodat2(int dirfd, const char *upath, uint32_t mode, int flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) return -EINVAL;
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(dirfd, upath, flags, &ino, &d);
    if (how < 0) return how;
    int r = S_ISLNK(ino->mode) ? -EOPNOTSUPP : set_mode(d, ino, mode);
    if (r == 0) attrib_changed(d, ino);
    stat_release(d, ino, how);
    return r;
}

static int set_owner(struct dentry *d, struct inode *ino, uint32_t uid, uint32_t gid)
{
    if (readonly_at(d, ino)) return -EROFS;
    /* Ids are the caller's namespace's.  CAP_CHOWN gives files away; an
     * owner may only move one to a group of its own.  A new owner or group
     * takes set-user-id and set-group-id off a file, as on Linux. */
    struct user_ns *ns = current_user_ns();
    if (uid != (uint32_t)-1 && (uid = make_kuid(ns, uid)) == INVALID_ID) return -EINVAL;
    if (gid != (uint32_t)-1 && (gid = make_kgid(ns, gid)) == INVALID_ID) return -EINVAL;
    const struct cred *c = caller_cred();
    if (c && !(ino->sb && (ino->sb->no_owners || ino->sb->remote_perms)) && !capable_wrt_inode(c, ino, CAP_CHOWN)) {
        if (uid != (uint32_t)-1 && uid != ino->uid) return -EPERM;
        if (c->fsuid != ino->uid && (uid != (uint32_t)-1 || gid != (uint32_t)-1)) return -EPERM;
        if (gid != (uint32_t)-1 && gid != ino->gid && !cred_in_group(c, gid)) return -EPERM;
    }
    if (ino->iops && ino->iops->setattr) {
        struct iattr a = { .valid = (uid != (uint32_t)-1 ? ATTR_UID : 0) | (gid != (uint32_t)-1 ? ATTR_GID : 0),
                           .uid = uid, .gid = gid };
        return a.valid ? ino->iops->setattr(ino, &a) : 0;
    }
    mutex_lock(&ino->lock);
    bool changed = (uid != (uint32_t)-1 && uid != ino->uid) || (gid != (uint32_t)-1 && gid != ino->gid);
    if (uid != (uint32_t)-1) ino->uid = uid;
    if (gid != (uint32_t)-1) ino->gid = gid;
    if (changed && !S_ISDIR(ino->mode)) {
        ino->mode &= ~(uint32_t)S_ISUID;
        if (ino->mode & 0010) ino->mode &= ~(uint32_t)S_ISGID;
    }
    mutex_unlock(&ino->lock);
    inode_touch(ino, false, true);
    return 0;
}

int64_t sys_fchownat(int dirfd, const char *upath, uint32_t uid, uint32_t gid, int flags)
{
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(dirfd, upath, flags, &ino, &d);
    if (how < 0) return how;
    int r = set_owner(d, ino, uid, gid);
    if (r == 0) attrib_changed(d, ino);
    stat_release(d, ino, how);
    return r;
}

int64_t sys_chown(const char *p, uint32_t u, uint32_t g) { return sys_fchownat(AT_FDCWD, p, u, g, 0); }
int64_t sys_lchown(const char *p, uint32_t u, uint32_t g) { return sys_fchownat(AT_FDCWD, p, u, g, AT_SYMLINK_NOFOLLOW); }

int64_t sys_fchown(int fd, uint32_t uid, uint32_t gid)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int r = set_owner(f->dentry, f->inode, uid, gid);
    if (r == 0) fsnotify_file(f, IN_ATTRIB);
    file_put(f);
    return r;
}

#define UTIME_NOW  ((1L << 30) - 1)
#define UTIME_OMIT ((1L << 30) - 2)

/* utimensat and its older forms.  ts holds kernel copies of the two
 * times, or is NULL for "now"; upath NULL means the file dirfd. */
static int64_t do_utimens(int dirfd, const char *upath, struct timespec_k *tsin, int flags)
{
    struct timespec_k ts[2];
    struct timespec_k now;
    clock_realtime(&now);
    if (tsin) {
        ts[0] = tsin[0];
        ts[1] = tsin[1];
        for (int i = 0; i < 2; i++) {
            if (ts[i].nsec == UTIME_NOW) ts[i] = now;
            else if (ts[i].nsec != UTIME_OMIT && (ts[i].nsec < 0 || ts[i].nsec >= 1000000000)) return -EINVAL;
        }
    } else {
        ts[0] = ts[1] = now;
    }
    struct inode *ino;
    struct dentry *d = NULL;
    int how;
    if (!upath) {
        /* futimens: the file dirfd itself. */
        struct file *f = fd_get(dirfd);
        if (!f) return -EBADF;
        if (f->dentry) {
            d = dget(f->dentry);
            ino = f->inode;
            how = 0;
        } else {
            ino = inode_get(f->inode);
            how = 1;
        }
        file_put(f);
    } else {
        how = lookup_for_stat(dirfd, upath, flags, &ino, &d);
        if (how < 0) return how;
    }
    if (readonly_at(d, ino)) { stat_release(d, ino, how); return -EROFS; }
    /* Times of one's choosing are the owner's to set; "now" also anyone
     * who may write the file. */
    bool to_now = !tsin || ((tsin[0].nsec == UTIME_NOW || tsin[0].nsec == UTIME_OMIT) &&
                            (tsin[1].nsec == UTIME_NOW || tsin[1].nsec == UTIME_OMIT));
    if (!owner_or_capable(ino)) {
        int pr = to_now ? inode_permission(ino, MAY_WRITE) : -EPERM;
        if (pr) { stat_release(d, ino, how); return pr; }
    }
    if (ino->iops && ino->iops->setattr) {
        struct iattr a = { 0 };
        for (int i = 0; i < 2; i++) {
            if (ts[i].nsec == UTIME_OMIT) continue;
            bool now_ = !tsin || tsin[i].nsec == UTIME_NOW;
            a.valid |= i ? (ATTR_MTIME | (now_ ? ATTR_MTIME_NOW : 0)) : (ATTR_ATIME | (now_ ? ATTR_ATIME_NOW : 0));
            if (i) { a.mtime = ts[i].sec; a.mtime_ns = (uint32_t)ts[i].nsec; }
            else { a.atime = ts[i].sec; a.atime_ns = (uint32_t)ts[i].nsec; }
        }
        int r = a.valid ? ino->iops->setattr(ino, &a) : 0;
        if (r == 0) attrib_changed(d, ino);
        stat_release(d, ino, how);
        return r;
    }
    mutex_lock(&ino->lock);
    if (ts[0].nsec != UTIME_OMIT) { ino->atime = ts[0].sec; ino->atime_ns = (uint32_t)ts[0].nsec; }
    if (ts[1].nsec != UTIME_OMIT) { ino->mtime = ts[1].sec; ino->mtime_ns = (uint32_t)ts[1].nsec; }
    ino->ctime = now.sec;
    ino->ctime_ns = (uint32_t)now.nsec;
    mutex_unlock(&ino->lock);
    if (ino->iops && ino->iops->sync_inode) ino->iops->sync_inode(ino);
    attrib_changed(d, ino);
    stat_release(d, ino, how);
    return 0;
}

int64_t sys_utimensat(int dirfd, const char *upath, const struct timespec_k *utimes, int flags)
{
    struct timespec_k ts[2];
    if (utimes && copy_from_user(ts, utimes, sizeof ts)) return -EFAULT;
    return do_utimens(dirfd, upath, utimes ? ts : NULL, flags);
}

struct timeval_k { int64_t sec, usec; };

/* utimes(2) and futimesat(2): microsecond times, NULL for now. */
static int64_t utimes_from_user(int dirfd, const char *upath, const struct timeval_k *utv)
{
    if (!upath) return -EFAULT;
    if (!utv) return do_utimens(dirfd, upath, NULL, 0);
    struct timeval_k tv[2];
    if (copy_from_user(tv, utv, sizeof tv)) return -EFAULT;
    struct timespec_k ts[2];
    for (int i = 0; i < 2; i++) {
        if (tv[i].usec < 0 || tv[i].usec >= 1000000) return -EINVAL;
        ts[i].sec = tv[i].sec;
        ts[i].nsec = tv[i].usec * 1000;
    }
    return do_utimens(dirfd, upath, ts, 0);
}

int64_t sys_utimes(const char *upath, const struct timeval_k *utv)
{
    return utimes_from_user(AT_FDCWD, upath, utv);
}

int64_t sys_futimesat(int dirfd, const char *upath, const struct timeval_k *utv)
{
    return utimes_from_user(dirfd, upath, utv);
}

int64_t sys_utime(const char *upath, const int64_t *ubuf)
{
    if (!upath) return -EFAULT;
    if (!ubuf) return do_utimens(AT_FDCWD, upath, NULL, 0);
    int64_t t[2];
    if (copy_from_user(t, ubuf, sizeof t)) return -EFAULT;
    struct timespec_k ts[2] = { { t[0], 0 }, { t[1], 0 } };
    return do_utimens(AT_FDCWD, upath, ts, 0);
}

/* ---- file systems ---- */

struct statfs_k {
    int64_t type, bsize;
    uint64_t blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    int64_t namelen, frsize, flags, spare[4];
};

static int fill_statfs(struct super *sb, struct statfs_k *s)
{
    memset(s, 0, sizeof *s);
    uint64_t blocks = 0, bfree = 0, files = 0, ffree = 0;
    uint32_t bsize = 4096;
    if (sb->ops && sb->ops->statfs) {
        int r = sb->ops->statfs(sb, &blocks, &bfree, &files, &ffree, &bsize);
        if (r) return r;
    }
    if (!strcmp(sb->type, "tmpfs") || !strcmp(sb->type, "devtmpfs")) s->type = 0x01021994;
    else if (!strcmp(sb->type, "ramfs")) s->type = 0x858458f6;
    else if (!strcmp(sb->type, "proc")) s->type = 0x9fa0;
    /* Linux's magic numbers: fusermount mounts only over the ones it knows. */
    else if (!strcmp(sb->type, "ext4") || !strcmp(sb->type, "ext3") || !strcmp(sb->type, "ext2")) s->type = 0xEF53;
    else if (!strncmp(sb->type, "fuse", 4)) s->type = 0x65735546;
    else if (!strcmp(sb->type, "vfat") || !strcmp(sb->type, "fat")) s->type = 0x4d44;
    else if (!strcmp(sb->type, "exfat")) s->type = 0x2011BAB0;
    else if (!strcmp(sb->type, "ntfs") || !strcmp(sb->type, "ntfs3")) s->type = 0x7366746e;
    else if (!strcmp(sb->type, "iso9660")) s->type = 0x9660;
    else if (!strcmp(sb->type, "fusectl")) s->type = 0x65735543;
    else if (!strcmp(sb->type, "dittofs")) s->type = 0x01021994;   /* none of its own that tools know: as tmpfs */
    s->bsize = s->frsize = bsize;
    s->blocks = blocks;
    s->bfree = s->bavail = bfree;
    s->files = files;
    s->ffree = ffree;
    s->fsid[0] = (int32_t)sb->dev;
    s->namelen = NAME_MAX;
    s->flags = sb->readonly ? 1 : 0;
    return 0;
}

/* f_flags, as Linux gives them: the mount's flags in ST_* terms. */
static void mount_statfs_flags(struct dentry *d, struct statfs_k *s)
{
    static const struct { uint32_t mnt, st; } map[] = {
        { MNT_RDONLY, 0x0001 }, { MNT_NOSUID, 0x0002 }, { MNT_NODEV, 0x0004 }, { MNT_NOEXEC, 0x0008 },
        { MNT_NOATIME, 0x0400 }, { MNT_NODIRATIME, 0x0800 }, { MNT_RELATIME, 0x1000 },
        { MNT_NOSYMFOLLOW, 0x2000 },
    };
    s->flags |= 0x0020;                 /* ST_VALID */
    if (!d) return;
    if (vfs_dentry_readonly(d)) s->flags |= 0x0001;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (vfs_dentry_mnt_flag(d, map[i].mnt)) s->flags |= map[i].st;
}

int64_t sys_statfs(const char *upath, struct statfs_k *ubuf)
{

    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(AT_FDCWD, upath, 0, &ino, &d);
    if (how < 0) return how;
    struct statfs_k s;
    int r = fill_statfs(ino->sb, &s);
    if (!r) mount_statfs_flags(d, &s);
    stat_release(d, ino, how);
    if (r) return r;
    return copy_to_user(ubuf, &s, sizeof s) ? -EFAULT : 0;
}

int64_t sys_fstatfs(int fd, struct statfs_k *ubuf)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    struct statfs_k s;
    int r = fill_statfs(f->inode->sb, &s);
    if (!r) mount_statfs_flags(f->dentry, &s);
    file_put(f);
    if (r) return r;
    return copy_to_user(ubuf, &s, sizeof s) ? -EFAULT : 0;
}

#define MOUNT_TYPE_LEN 32
static int mount_args(const char *src, const char *utarget, const char *utype, uint64_t flags,
                      const void *data, char *type);

/* Mounting needs CAP_SYS_ADMIN over the owner of the caller's mount
 * namespace (vfs.c checks, as it knows the namespace). */
int64_t sys_mount(const char *usource, const char *utarget, const char *utype, uint64_t flags,
                  const void *data)
{
    /* not from inside a Landlock domain (it could move its rules' directories) */
    if (landlock_check_mount()) return -EPERM;
    /* A bind's or a move's source is a path (of any length); other
     * mounts' is only a name, kept for /proc/mounts. */
    char *src;
    bool src_path = (flags & (0x1000 | 0x2000)) && !(flags & 0x20);    /* MS_BIND, MS_MOVE, not MS_REMOUNT */
    if (src_path) {
        src = user_path_alloc(usource, false);
        if (IS_ERR_VALUE(src)) return PTR_ERR(src);
    } else {
        src = kmalloc(64);
        if (!src) return -ENOMEM;
        strlcpy(src, "none", 64);
        if (usource && strncpy_from_user(src, usource, 64) < 0) { kfree(src); return -EFAULT; }
        src[63] = 0;
    }
    char type[MOUNT_TYPE_LEN];
    int r = mount_args(src, utarget, utype, flags, data, type);
    kfree(src);
    return r;
}

static int mount_args(const char *src, const char *utarget, const char *utype, uint64_t flags,
                      const void *data, char *type)
{
    /* moving, binding, remounting and changing propagation need no type
     * (Linux ignores it) */
    if (!utype) {
        /* MS_MOVE, MS_BIND, MS_REMOUNT; MS_UNBINDABLE, MS_PRIVATE, MS_SLAVE, MS_SHARED */
        if (!(flags & (0x2000 | 0x1000 | 0x20 | 0x1e0000))) return -EINVAL;
        strlcpy(type, "none", MOUNT_TYPE_LEN);
    } else {
        long n = strncpy_from_user(type, utype, MOUNT_TYPE_LEN);
        if (n < 0) return n;
        if (n >= MOUNT_TYPE_LEN) return -ENODEV;
    }
    char *target = user_path_alloc(utarget, false);
    if (IS_ERR_VALUE(target)) return PTR_ERR(target);
    /* The options, a string for the file systems that read them (tmpfs's
     * mode=, devpts's ptmxmode=, fuse's fd=,rootmode=...). */
    char *opts = NULL;
    if (data) {
        opts = kzalloc(4096);
        if (!opts) { kfree(target); return -ENOMEM; }
        long n = strncpy_from_user(opts, data, 4096);
        if (n < 0) { kfree(opts); kfree(target); return n; }
        opts[4095] = 0;
    }
    int r = vfs_mount(src, target, type, (uint32_t)flags, opts);
    kfree(opts);
    kfree(target);
    return r;
}

int64_t sys_pivot_root(const char *unew, const char *uold)
{
    if (landlock_check_mount()) return -EPERM;
    if (!ns_capable(mntns_user_ns(task_nsproxy(current)->mnt), CAP_SYS_ADMIN)) return -EPERM;
    char *nr = user_path_alloc(unew, false);
    if (IS_ERR_VALUE(nr)) return PTR_ERR(nr);
    char *po = user_path_alloc(uold, false);
    if (IS_ERR_VALUE(po)) { kfree(nr); return PTR_ERR(po); }
    int r = vfs_pivot_root(nr, po);
    kfree(nr);
    kfree(po);
    return r;
}

int64_t sys_umount2(const char *utarget, int flags)
{
    if (landlock_check_mount()) return -EPERM;
    if (!ns_capable(mntns_user_ns(task_nsproxy(current)->mnt), CAP_SYS_ADMIN)) return -EPERM;
    /* MNT_FORCE 1, MNT_DETACH 2, MNT_EXPIRE 4, UMOUNT_NOFOLLOW 8 (fusermount):
     * nothing here expires, so MNT_EXPIRE never finds a mount to take */
    if (flags & ~0xF) return -EINVAL;
    if (flags & 4) return (flags & 3) ? -EINVAL : -EAGAIN;
    char *target = user_path_alloc(utarget, false);
    if (IS_ERR_VALUE(target)) return PTR_ERR(target);
    int r = vfs_umount(target, flags);
    kfree(target);
    return r;
}

/* ---- older and rarer file calls ---- */

/* getdents(2), the pre-64-bit record: d_ino, d_off, d_reclen, the name,
 * then a zero byte and d_type in the last byte of the record.  Records
 * are read with getdents64 into a kernel buffer and rewritten; the two
 * layouts take the same room, but should one not fit it is read again
 * next time (f->pos goes back to it). */
struct linux_dirent_old { uint64_t d_ino; int64_t d_off; uint16_t d_reclen; char d_name[]; };

int64_t sys_getdents(int fd, void *ubuf, uint64_t len)
{
    if (!access_ok((uint64_t)ubuf, len)) return -EFAULT;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    uint64_t klen = len < 65536 ? len : 65536;
    char *k = kmalloc(klen), *out = kmalloc(klen);
    int64_t r = -ENOMEM;
    if (!k || !out) goto done;
    uint64_t start = f->pos;
    r = vfs_getdents(f, k, klen, false);
    if (r <= 0) goto done;
    uint64_t used = 0;
    int64_t last_off = 0;
    for (int64_t off = 0; off < r;) {
        struct linux_dirent64 *e = (struct linux_dirent64 *)(k + off);
        size_t nl = strlen(e->d_name);
        size_t rec = (offsetof(struct linux_dirent_old, d_name) + nl + 2 + 7) & ~(size_t)7;
        if (used + rec > len) {
            mutex_lock(&f->pos_lock);           /* resume at this entry */
            f->pos = used ? (uint64_t)last_off : start;
            mutex_unlock(&f->pos_lock);
            if (!used) { r = -EINVAL; goto done; }
            break;
        }
        struct linux_dirent_old *o = (struct linux_dirent_old *)(out + used);
        memset(o, 0, rec);
        o->d_ino = e->d_ino;
        o->d_off = e->d_off;
        o->d_reclen = (uint16_t)rec;
        memcpy(o->d_name, e->d_name, nl);
        ((uint8_t *)o)[rec - 1] = e->d_type;
        used += rec;
        last_off = e->d_off;
        start = (uint64_t)e->d_off;
        off += e->d_reclen;
    }
    r = copy_to_user(ubuf, out, used) ? -EFAULT : (int64_t)used;
done:
    kfree(k);
    kfree(out);
    file_put(f);
    return r;
}

/* posix_fadvise: hints only; Ditto's caches decide for themselves. */
int64_t sys_fadvise64(int fd, int64_t off, int64_t len, int advice)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = 0;
    if (S_ISFIFO(f->inode->mode) || S_ISSOCK(f->inode->mode)) r = -ESPIPE;
    else if (advice < 0 || advice > 5 || len < 0) r = -EINVAL;
    file_put(f);
    (void)off;
    return r;
}

int64_t sys_readahead(int fd, int64_t off, uint64_t len)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = S_ISREG(f->inode->mode) ? 0 : -EINVAL;
    file_put(f);
    (void)off; (void)len;
    return r;
}

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

/* flock: like fcntl's record locks, advisory locks are granted at once
 * (see sys_fcntl).  The arguments are still checked as Linux does. */
int64_t sys_flock(int fd, uint32_t op)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    uint32_t kind = op & ~(uint32_t)LOCK_NB;
    int64_t r = kind == LOCK_SH || kind == LOCK_EX || kind == LOCK_UN ? 0 : -EINVAL;
    file_put(f);
    return r;
}

#define FALLOC_FL_KEEP_SIZE 1

/* fallocate: Ditto's file systems allocate on write, so reserving space
 * only has to make the file long enough. */
int64_t sys_fallocate(int fd, int mode, int64_t off, int64_t len)
{
    if (off < 0 || len <= 0) return -EINVAL;
    if (off + len < off) return -EFBIG;
    if (mode & ~FALLOC_FL_KEEP_SIZE) return -EOPNOTSUPP;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int64_t r = 0;
    if ((f->flags & O_ACCMODE) == O_RDONLY) r = -EBADF;
    else if (S_ISDIR(f->inode->mode)) r = -EISDIR;
    else if (!S_ISREG(f->inode->mode)) r = -ENODEV;
    else if (!(mode & FALLOC_FL_KEEP_SIZE) && (uint64_t)(off + len) > f->inode->size) {
        r = vfs_truncate(f->inode, (uint64_t)(off + len));
        if (r == 0) fsnotify_file(f, IN_MODIFY);
    }
    file_put(f);
    return r;
}

#define RWF_SUPPORTED 0x1f      /* HIPRI DSYNC SYNC NOWAIT APPEND: all hints here */

int64_t sys_preadv2(int fd, const struct iovec_k *iov, int cnt, int64_t off, int64_t off_hi, int flags)
{
    (void)off_hi;
    if (flags & ~RWF_SUPPORTED) return -EOPNOTSUPP;
    if (off < -1) return -EINVAL;
    return do_rw_vec(fd, iov, cnt, off, false);
}

int64_t sys_pwritev2(int fd, const struct iovec_k *iov, int cnt, int64_t off, int64_t off_hi, int flags)
{
    (void)off_hi;
    if (flags & ~RWF_SUPPORTED) return -EOPNOTSUPP;
    if (off < -1) return -EINVAL;
    return do_rw_vec(fd, iov, cnt, off, true);
}

/* ---- extended attributes ----
 *
 * Ditto's file systems keep no extended attributes.  Reads find none
 * (ENODATA), lists are empty and writes are refused with ENOTSUP, which is
 * what Linux says on a file system without them; ls, cp -a, tar and
 * rsync all take that in their stride.  The file is still looked up, so a
 * missing one reports ENOENT as it should. */

static int xattr_name_ok(const char *uname)
{
    char name[256];
    long n = strncpy_from_user(name, uname, sizeof name);
    if (n < 0) return (int)n;
    if (n == 0 || n >= (long)sizeof name) return -ERANGE;
    return 0;
}

static int xattr_path(const char *upath, bool follow)
{
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(AT_FDCWD, upath, follow ? 0 : AT_SYMLINK_NOFOLLOW, &ino, &d);
    if (how < 0) return how;
    stat_release(d, ino, how);
    return 0;
}

static int xattr_fd(int fd)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    file_put(f);
    return 0;
}

static int64_t xattr_get(int r, const char *uname)
{
    if (r) return r;
    r = xattr_name_ok(uname);
    return r ? r : -ENODATA;
}

static int64_t xattr_set(int r, const char *uname, int flags)
{
    if (r) return r;
    if (flags & ~3) return -EINVAL;
    r = xattr_name_ok(uname);
    return r ? r : -ENOTSUP;
}

int64_t sys_getxattr(const char *p, const char *n, void *v, uint64_t s)  { (void)v; (void)s; return xattr_get(xattr_path(p, true), n); }
int64_t sys_lgetxattr(const char *p, const char *n, void *v, uint64_t s) { (void)v; (void)s; return xattr_get(xattr_path(p, false), n); }
int64_t sys_fgetxattr(int fd, const char *n, void *v, uint64_t s)        { (void)v; (void)s; return xattr_get(xattr_fd(fd), n); }
int64_t sys_listxattr(const char *p, char *l, uint64_t s)  { (void)l; (void)s; return xattr_path(p, true); }
int64_t sys_llistxattr(const char *p, char *l, uint64_t s) { (void)l; (void)s; return xattr_path(p, false); }
int64_t sys_flistxattr(int fd, char *l, uint64_t s)        { (void)l; (void)s; return xattr_fd(fd); }
int64_t sys_setxattr(const char *p, const char *n, const void *v, uint64_t s, int fl)  { (void)v; (void)s; return xattr_set(xattr_path(p, true), n, fl); }
int64_t sys_lsetxattr(const char *p, const char *n, const void *v, uint64_t s, int fl) { (void)v; (void)s; return xattr_set(xattr_path(p, false), n, fl); }
int64_t sys_fsetxattr(int fd, const char *n, const void *v, uint64_t s, int fl)        { (void)v; (void)s; return xattr_set(xattr_fd(fd), n, fl); }
int64_t sys_removexattr(const char *p, const char *n)  { return xattr_get(xattr_path(p, true), n); }
int64_t sys_lremovexattr(const char *p, const char *n) { return xattr_get(xattr_path(p, false), n); }
int64_t sys_fremovexattr(int fd, const char *n)        { return xattr_get(xattr_fd(fd), n); }

/* sync_file_range: every write already goes to the block cache, and the
 * flags only ask to start or wait for write-back of a range. */
int64_t sys_sync_file_range(int fd, int64_t off, int64_t len, uint32_t flags)
{
    if (off < 0 || len < 0 || (flags & ~7u)) return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int r = 0;
    if (!S_ISREG(f->inode->mode) && !S_ISDIR(f->inode->mode) && !S_ISLNK(f->inode->mode)) r = -ESPIPE;
    else if ((flags & 2) && f->fops && f->fops->fsync) r = f->fops->fsync(f);   /* WRITE: push it out */
    file_put(f);
    return r;
}

/* Disk quotas: Ditto's file systems keep none.  Linux answers a question
 * about quotas on a file system that has them off with ESRCH, and that
 * is what programs expect (Firefox's cache asks for the user's quota on
 * its disk and goes by statfs when there is none).  The device is looked
 * up first, as Linux does: a path that isn't there is ENOENT, one that
 * isn't a block device ENOTBLK.  Turning quotas on or setting one takes
 * CAP_SYS_ADMIN, then fails as on a file system without quota support. */
#define Q_SYNC 0x800001
#define Q_QUOTAON 0x800002
#define Q_QUOTAOFF 0x800003
#define Q_SETINFO 0x800006
#define Q_SETQUOTA 0x800008

static int64_t quota_answer(int sub)
{
    switch (sub) {
    case Q_SYNC: return 0;
    case Q_QUOTAON: case Q_QUOTAOFF: case Q_SETINFO: case Q_SETQUOTA:
        if (!capable_cap(CAP_SYS_ADMIN)) return -EPERM;
        return -EINVAL;
    default: return -ESRCH;
    }
}

int64_t sys_quotactl(uint32_t cmd, const char *special, int32_t id, void *addr)
{
    int sub = (int)(cmd >> 8);
    if (sub == Q_SYNC && !special) return 0;        /* every file system: nothing to write */
    if (!special) return -EINVAL;
    struct inode *ino;
    struct dentry *d;
    int how = lookup_for_stat(AT_FDCWD, special, 0, &ino, &d);
    if (how < 0) return how;
    struct linux_stat st;
    int gr = vfs_getattr(ino, &st);
    stat_release(d, ino, how);
    if (gr) return gr;
    if ((st.st_mode & S_IFMT) != S_IFBLK) return -ENOTBLK;
    return quota_answer(sub);
}

int64_t sys_quotactl_fd(int fd, uint32_t cmd, int32_t id, void *addr)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    file_put(f);
    return quota_answer((int)(cmd >> 8));
}
