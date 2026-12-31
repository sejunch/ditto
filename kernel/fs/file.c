/*
 * file.c: open files, descriptor tables, per-process fs context, and
 * character device registration.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/block.h>
#include <kernel/vfs.h>
#include <kernel/eventpoll.h>
#include <kernel/inotify.h>
#include <kernel/pipe.h>
#include <kernel/vm.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <lib/string.h>

/* ---- files ---- */

struct file *file_open_inode(struct inode *ino, struct dentry *d, uint32_t flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f) return ERR_PTR(-ENOMEM);
    f->refs = 1;
    f->inode = inode_get(ino);
    f->dentry = dget(d);
    /* O_NOCTTY stays visible to the open method (a tty decides whether
     * to become the controlling terminal) and is dropped afterwards. */
    f->flags = flags & ~(O_CREAT | O_EXCL | O_TRUNC | O_CLOEXEC);
    mutex_init(&f->pos_lock);
    f->fops = ino->fops;
    if (S_ISFIFO(ino->mode)) f->fops = pipe_file_ops(ino);
    if (S_ISCHR(ino->mode)) {
        f->fops = chrdev_fops(ino->rdev);
        if (!f->fops) { file_put(f); return ERR_PTR(-ENXIO); }
    }
    if (S_ISBLK(ino->mode)) {
        f->fops = blkdev_fops(ino->rdev);
        if (!f->fops) { file_put(f); return ERR_PTR(-ENXIO); }
    }
    if (!(flags & O_PATH) && f->fops && f->fops->open) {
        int r = f->fops->open(ino, f);
        if (r) { f->fops = NULL; file_put(f); return ERR_PTR(r); }
    }
    if (flags & O_PATH) f->fops = NULL;
    f->flags &= ~(uint32_t)O_NOCTTY;
    if (d && !(flags & O_PATH)) fsnotify_dentry(d, IN_OPEN);
    return f;
}

struct file *file_get(struct file *f)
{
    if (f) __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
    return f;
}

void file_put(struct file *f)
{
    if (!f) return;
    if (__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (f->ep_links) eventpoll_release(f);
    if (f->dentry && f->fops && !(f->flags & O_PATH) && fsnotify_active())
        fsnotify_dentry(f->dentry, (f->flags & O_ACCMODE) != O_RDONLY ? IN_CLOSE_WRITE : IN_CLOSE_NOWRITE);
    if (f->fops && f->fops->release) f->fops->release(f->inode, f);
    if (f->inode) inode_put(f->inode);
    if (f->dentry) dput(f->dentry);
    kfree(f);
}

const char *file_path_hint(struct file *f)
{
    return f && f->dentry ? f->dentry->name : "";
}

static bool can_read(struct file *f) { return (f->flags & O_ACCMODE) != O_WRONLY && !(f->flags & O_PATH); }
static bool can_write(struct file *f) { return (f->flags & O_ACCMODE) != O_RDONLY && !(f->flags & O_PATH); }

static bool seekable(struct file *f)
{
    uint32_t m = f->inode->mode;
    if (S_ISCHR(m)) return f->fops && f->fops->lseek;     /* /dev/fb0, /dev/zero */
    return S_ISREG(m) || S_ISDIR(m) || S_ISBLK(m) || S_ISLNK(m);
}

int64_t vfs_read(struct file *f, void *buf, uint64_t len, bool user)
{
    if (!can_read(f)) return -EBADF;
    if (S_ISDIR(f->inode->mode)) return -EISDIR;
    if (!f->fops || !f->fops->read) return -EINVAL;
    if (!seekable(f)) {
        uint64_t dummy = 0;
        int64_t n = f->fops->read(f, buf, len, &dummy, user);
        if (n > 0) fsnotify_file(f, IN_ACCESS);
        return n;
    }
    mutex_lock(&f->pos_lock);
    int64_t n = f->fops->read(f, buf, len, &f->pos, user);
    mutex_unlock(&f->pos_lock);
    if (n > 0) fsnotify_file(f, IN_ACCESS);
    return n;
}

int64_t vfs_write(struct file *f, const void *buf, uint64_t len, bool user)
{
    if (!can_write(f)) return -EBADF;
    if (!f->fops || !f->fops->write) return -EINVAL;
    if (!seekable(f)) {
        uint64_t dummy = 0;
        int64_t n = f->fops->write(f, buf, len, &dummy, user);
        if (n > 0) fsnotify_file(f, IN_MODIFY);
        return n;
    }
    mutex_lock(&f->pos_lock);
    if (f->flags & O_APPEND) f->pos = f->inode->size;
    int64_t n = f->fops->write(f, buf, len, &f->pos, user);
    mutex_unlock(&f->pos_lock);
    if (n > 0) fsnotify_file(f, IN_MODIFY);
    return n;
}

int64_t vfs_pread(struct file *f, void *buf, uint64_t len, uint64_t off, bool user)
{
    if (!can_read(f)) return -EBADF;
    if (!seekable(f)) return -ESPIPE;
    if (S_ISDIR(f->inode->mode)) return -EISDIR;
    if (!f->fops || !f->fops->read) return -EINVAL;
    int64_t n = f->fops->read(f, buf, len, &off, user);
    if (n > 0) fsnotify_file(f, IN_ACCESS);
    return n;
}

int64_t vfs_pwrite(struct file *f, const void *buf, uint64_t len, uint64_t off, bool user)
{
    if (!can_write(f)) return -EBADF;
    if (!seekable(f)) return -ESPIPE;
    if (!f->fops || !f->fops->write) return -EINVAL;
    int64_t n = f->fops->write(f, buf, len, &off, user);
    if (n > 0) fsnotify_file(f, IN_MODIFY);
    return n;
}

int64_t vfs_lseek(struct file *f, int64_t off, int whence)
{
    if (f->fops && f->fops->lseek) return f->fops->lseek(f, off, whence);
    if (!seekable(f)) return -ESPIPE;
    mutex_lock(&f->pos_lock);
    int64_t base;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = (int64_t)f->pos; break;
    case SEEK_END: base = (int64_t)f->inode->size; break;
    default: mutex_unlock(&f->pos_lock); return -EINVAL;
    }
    int64_t np = base + off;
    if (np < 0 || (off > 0 && np < base)) { mutex_unlock(&f->pos_lock); return -EINVAL; }
    f->pos = (uint64_t)np;
    mutex_unlock(&f->pos_lock);
    return np;
}

int64_t vfs_getdents(struct file *f, void *buf, uint64_t len, bool user)
{
    if (!S_ISDIR(f->inode->mode)) return -ENOTDIR;
    if (!f->fops || !f->fops->getdents) return -ENOTDIR;
    uint64_t klen = MIN(len, 32768);
    void *kbuf = kmalloc(klen ? klen : 1);
    if (!kbuf) return -ENOMEM;
    mutex_lock(&f->pos_lock);
    uint64_t before = f->pos;
    int64_t n = f->fops->getdents(f, kbuf, klen);
    if (n > 0) {
        int r = vfs_copy_out(buf, kbuf, (uint64_t)n, user);
        if (r) { f->pos = before; n = r; }
        else fsnotify_file(f, IN_ACCESS);
    } else if (n == 0 && klen > 0) {
        /* Nothing fitted although entries remain: the buffer is too small. */
        uint8_t probe[sizeof(struct linux_dirent64) + NAME_MAX + 8];
        if (f->fops->getdents(f, probe, sizeof probe) > 0) { f->pos = before; n = -EINVAL; }
    }
    mutex_unlock(&f->pos_lock);
    kfree(kbuf);
    return n;
}

/* Used by page faults on file mappings. */
int64_t file_read_at(struct file *f, void *kbuf, uint64_t len, uint64_t off)
{
    if (!f->fops || !f->fops->read) return -EINVAL;
    uint64_t pos = off;
    uint64_t done = 0;
    while (done < len) {
        int64_t n = f->fops->read(f, (char *)kbuf + done, len - done, &pos, false);
        if (n < 0) return done ? (int64_t)done : n;
        if (n == 0) break;
        done += (uint64_t)n;
    }
    return (int64_t)done;
}

/* ---- descriptor tables ---- */

static int files_grow(struct files *fs, int want)
{
    int n = fs->count ? fs->count : 16;
    while (n <= want) n *= 2;
    if (n > FD_MAX) n = FD_MAX;
    if (want >= n) return -EMFILE;
    struct file **nfd = kzalloc(sizeof(struct file *) * (size_t)n);
    uint64_t *nce = kzalloc(sizeof(uint64_t) * (size_t)((n + 63) / 64));
    if (!nfd || !nce) { kfree(nfd); kfree(nce); return -ENOMEM; }
    if (fs->count) {
        memcpy(nfd, fs->fd, sizeof(struct file *) * (size_t)fs->count);
        memcpy(nce, fs->cloexec, sizeof(uint64_t) * (size_t)((fs->count + 63) / 64));
    }
    kfree(fs->fd);
    kfree(fs->cloexec);
    fs->fd = nfd;
    fs->cloexec = nce;
    fs->count = n;
    return 0;
}

struct files *files_new(void)
{
    struct files *fs = kzalloc(sizeof *fs);
    if (!fs) return NULL;
    fs->refs = 1;
    fs->lock = (spinlock_t)SPINLOCK_INIT("files");
    if (files_grow(fs, 0)) { kfree(fs); return NULL; }
    return fs;
}

struct files *files_dup(struct files *src)
{
    struct files *fs = kzalloc(sizeof *fs);
    if (!fs) return NULL;
    fs->refs = 1;
    fs->lock = (spinlock_t)SPINLOCK_INIT("files");
    uint64_t fl = spin_lock_irqsave(&src->lock);
    int n = src->count;
    spin_unlock_irqrestore(&src->lock, fl);
    if (files_grow(fs, n - 1)) { kfree(fs); return NULL; }
    fl = spin_lock_irqsave(&src->lock);
    for (int i = 0; i < n && i < fs->count; i++) {
        fs->fd[i] = file_get(src->fd[i]);
        if (src->cloexec[i / 64] & (1ULL << (i % 64))) fs->cloexec[i / 64] |= 1ULL << (i % 64);
    }
    spin_unlock_irqrestore(&src->lock, fl);
    return fs;
}

void files_put(struct files *fs)
{
    if (!fs) return;
    if (__atomic_sub_fetch(&fs->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    for (int i = 0; i < fs->count; i++) file_put(fs->fd[i]);
    kfree(fs->fd);
    kfree(fs->cloexec);
    kfree(fs);
}

static void set_cloexec(struct files *fs, int fd, bool on)
{
    if (on) fs->cloexec[fd / 64] |= 1ULL << (fd % 64);
    else fs->cloexec[fd / 64] &= ~(1ULL << (fd % 64));
}

int fd_install(struct files *fs, struct file *f, int min_fd, bool cloexec)
{
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&fs->lock);
        for (int i = min_fd; i < fs->count; i++) {
            if (!fs->fd[i]) {
                fs->fd[i] = f;
                set_cloexec(fs, i, cloexec);
                spin_unlock_irqrestore(&fs->lock, fl);
                return i;
            }
        }
        int want = fs->count > min_fd ? fs->count : min_fd;
        spin_unlock_irqrestore(&fs->lock, fl);
        int r = files_grow(fs, want);
        if (r) return r;
    }
}

struct file *fd_get(int fd)
{
    struct files *fs = current->files;
    if (!fs || fd < 0) return NULL;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    struct file *f = fd < fs->count ? file_get(fs->fd[fd]) : NULL;
    spin_unlock_irqrestore(&fs->lock, fl);
    return f;
}

int fd_close(struct files *fs, int fd)
{
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    if (fd < 0 || fd >= fs->count || !fs->fd[fd]) {
        spin_unlock_irqrestore(&fs->lock, fl);
        return -EBADF;
    }
    struct file *f = fs->fd[fd];
    fs->fd[fd] = NULL;
    set_cloexec(fs, fd, false);
    spin_unlock_irqrestore(&fs->lock, fl);
    file_put(f);
    return 0;
}

int fd_dup(int oldfd, int newfd, int min, bool cloexec, bool exact)
{
    struct files *fs = current->files;
    struct file *f = fd_get(oldfd);
    if (!f) return -EBADF;
    if (!exact) {
        int r = fd_install(fs, f, min, cloexec);
        if (r < 0) file_put(f);
        return r;
    }
    if (newfd < 0 || newfd >= FD_MAX) { file_put(f); return -EBADF; }
    if (newfd >= fs->count) {
        int r = files_grow(fs, newfd);
        if (r) { file_put(f); return r; }
    }
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    struct file *old = fs->fd[newfd];
    fs->fd[newfd] = f;
    set_cloexec(fs, newfd, cloexec);
    spin_unlock_irqrestore(&fs->lock, fl);
    if (old) file_put(old);
    return newfd;
}

void fd_set_cloexec(int fd, bool on)
{
    struct files *fs = current->files;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    if (fd >= 0 && fd < fs->count && fs->fd[fd]) set_cloexec(fs, fd, on);
    spin_unlock_irqrestore(&fs->lock, fl);
}

bool fd_get_cloexec(int fd)
{
    struct files *fs = current->files;
    return fd >= 0 && fd < fs->count && (fs->cloexec[fd / 64] & (1ULL << (fd % 64)));
}

void files_close_on_exec(struct files *fs)
{
    for (int i = 0; i < fs->count; i++)
        if (fs->fd[i] && (fs->cloexec[i / 64] & (1ULL << (i % 64))))
            fd_close(fs, i);
}

/* ---- fs context ---- */

struct fs_ctx *fs_ctx_new(void)
{
    struct fs_ctx *c = kzalloc(sizeof *c);
    if (!c) return NULL;
    c->refs = 1;
    c->root = dget(vfs_root());
    c->cwd = dget(vfs_root());
    c->umask = 022;
    return c;
}

struct fs_ctx *fs_ctx_dup(struct fs_ctx *src)
{
    struct fs_ctx *c = kzalloc(sizeof *c);
    if (!c) return NULL;
    c->refs = 1;
    spin_lock(&src->lock);
    c->root = dget(src->root);
    c->cwd = dget(src->cwd);
    spin_unlock(&src->lock);
    c->umask = src->umask;
    return c;
}

struct dentry *fs_ctx_dir(struct fs_ctx *c, bool root)
{
    spin_lock(&c->lock);
    struct dentry *d = dget(root ? c->root : c->cwd);
    spin_unlock(&c->lock);
    return d;
}

void fs_ctx_set_dir(struct fs_ctx *c, bool root, struct dentry *d)
{
    spin_lock(&c->lock);
    struct dentry **slot = root ? &c->root : &c->cwd;
    struct dentry *old = *slot;
    *slot = d;
    spin_unlock(&c->lock);
    dput(old);
}

void fs_ctx_put(struct fs_ctx *c)
{
    if (!c) return;
    if (__atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    dput(c->root);
    dput(c->cwd);
    kfree(c);
}

/* ---- character devices ---- */

struct chrdev { const char *name; const struct file_ops *fops; };
static struct chrdev chrdevs[256];

int chrdev_register(uint32_t major, const char *name, const struct file_ops *fops)
{
    if (major >= 256 || chrdevs[major].fops) return -EBUSY;
    chrdevs[major].name = name;
    chrdevs[major].fops = fops;
    return 0;
}

const char *chrdev_name(uint32_t major)
{
    return major < 256 && chrdevs[major].fops ? chrdevs[major].name : NULL;
}

const struct file_ops *chrdev_fops(uint64_t rdev)
{
    uint32_t ma = MAJOR(rdev);
    return ma < 256 ? chrdevs[ma].fops : NULL;
}

int chrdev_unregister(uint32_t major, const struct file_ops *fops)
{
    if (major >= 256 || chrdevs[major].fops != fops) return -EINVAL;
    chrdevs[major].fops = NULL;
    chrdevs[major].name = NULL;
    return 0;
}

/* Put f into slot fd if the file there now is one of expect's (a
 * placeholder that reserved it: the linuxkpi's get_unused_fd_flags), and
 * let go of the placeholder.  Otherwise (the program closed the slot or
 * put something else there) f is dropped.  0 or -EBADF. */
int fd_replace(struct files *fs, int fd, const struct file_ops *expect, struct file *f)
{
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    if (fd < 0 || fd >= fs->count || !fs->fd[fd] || fs->fd[fd]->fops != expect) {
        spin_unlock_irqrestore(&fs->lock, fl);
        file_put(f);
        return -EBADF;
    }
    struct file *old = fs->fd[fd];
    fs->fd[fd] = f;
    spin_unlock_irqrestore(&fs->lock, fl);
    file_put(old);
    return 0;
}
