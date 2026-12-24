/*
 * pipe.c: pipes and FIFOs.
 *
 * A pipe is a ring buffer (64 KiB by default, changeable with
 * F_SETPIPE_SZ up to 1 MiB) with a reader and a writer count.  The rules
 * are Linux's (and POSIX's):
 *
 *   - read returns what is there, up to the request; it blocks only while
 *     the pipe is empty and a writer exists; with no writers it returns 0
 *   - a write of at most PIPE_BUF (4096) bytes is atomic: it is never
 *     interleaved with another writer's data
 *   - a larger write may be split; a blocking one keeps going until all of
 *     it is written or a signal arrives (then it returns what it wrote)
 *   - writing with no readers raises SIGPIPE and fails with EPIPE
 *   - O_NONBLOCK turns every would-block into EAGAIN
 *
 * Anonymous pipes (pipe2) live on an internal "pipefs" super; FIFOs are
 * inodes in any file system whose `pipe` field holds the same structure,
 * created on first open.  Opening a FIFO for reading blocks until a writer
 * opens it and the other way round, unless O_NONBLOCK or O_RDWR.
 *
 * For record/replay, data read from a pipe is an input like any other
 * read: the bytes are logged at the system-call boundary.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <kernel/pipe.h>
#include <kernel/proc.h>
#include <lib/string.h>

struct pipe {
    struct mutex lock;
    char *buf;
    uint32_t size;              /* capacity, a power of two */
    uint64_t rpos, wpos;        /* free-running; used = wpos - rpos */
    int readers, writers;
    uint64_t r_opens, w_opens;  /* FIFO open counters, for blocking opens */
    struct wait_queue rd_wait;  /* readers waiting for data */
    struct wait_queue wr_wait;  /* writers waiting for room */
    struct wait_queue open_wait;
};

static struct super *pipefs;
static struct mutex fifo_lock = MUTEX_INIT(fifo_lock);  /* creates inode->pipe */

static struct pipe *pipe_new(void)
{
    struct pipe *p = kzalloc(sizeof *p);
    if (!p) return NULL;
    p->size = PIPE_DEF_SIZE;
    p->buf = vmalloc(p->size);
    if (!p->buf) { kfree(p); return NULL; }
    mutex_init(&p->lock);
    wait_queue_init(&p->rd_wait);
    wait_queue_init(&p->wr_wait);
    wait_queue_init(&p->open_wait);
    return p;
}

static void pipe_free(struct pipe *p)
{
    vfree(p->buf);
    kfree(p);
}

static inline uint32_t used(const struct pipe *p) { return (uint32_t)(p->wpos - p->rpos); }
static inline uint32_t room(const struct pipe *p) { return p->size - used(p); }

static struct pipe *file_pipe(struct file *f) { return f->inode->pipe; }

/* ---- read and write ---- */

/* Copy n bytes out of the ring at rpos.  Returns 0 or -EFAULT. */
static int ring_out(struct pipe *p, void *dst, uint32_t n, bool user)
{
    uint32_t off = (uint32_t)p->rpos & (p->size - 1);
    uint32_t first = n < p->size - off ? n : p->size - off;
    if (vfs_copy_out(dst, p->buf + off, first, user)) return -EFAULT;
    if (n > first && vfs_copy_out((char *)dst + first, p->buf, n - first, user)) return -EFAULT;
    return 0;
}

static int ring_in(struct pipe *p, const void *src, uint32_t n, bool user)
{
    uint32_t off = (uint32_t)p->wpos & (p->size - 1);
    uint32_t first = n < p->size - off ? n : p->size - off;
    if (vfs_copy_in(p->buf + off, src, first, user)) return -EFAULT;
    if (n > first && vfs_copy_in(p->buf, (const char *)src + first, n - first, user)) return -EFAULT;
    return 0;
}

static int64_t pipe_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct pipe *p = file_pipe(f);
    if (!len) return 0;
    if (mutex_lock_interruptible(&p->lock)) return -ERESTARTSYS;
    while (!used(p)) {
        if (!p->writers) { mutex_unlock(&p->lock); return 0; }
        if (f->flags & O_NONBLOCK) { mutex_unlock(&p->lock); return -EAGAIN; }
        mutex_unlock(&p->lock);
        int r = wait_event_interruptible(&p->rd_wait, used(p) || !p->writers);
        if (r) return r;
        if (mutex_lock_interruptible(&p->lock)) return -ERESTARTSYS;
    }
    uint32_t n = used(p) < len ? used(p) : (uint32_t)len;
    int r = ring_out(p, buf, n, user);
    if (!r) p->rpos += n;
    mutex_unlock(&p->lock);
    if (r) return r;
    wake_up(&p->wr_wait);
    return n;
}

static void raise_sigpipe(void)
{
    struct ksiginfo info;
    memset(&info, 0, sizeof info);
    info.si_signo = SIGPIPE;
    info.si_code = SI_USER;
    info.kill.pid = current->tgid;
    send_signal_task(current, SIGPIPE, &info);
}

static int64_t pipe_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct pipe *p = file_pipe(f);
    bool nonblock = f->flags & O_NONBLOCK;
    bool atomic = len <= PIPE_BUF;
    uint64_t done = 0;
    if (!len) return 0;
    if (mutex_lock_interruptible(&p->lock)) return -ERESTARTSYS;
    while (done < len) {
        if (!p->readers) {
            mutex_unlock(&p->lock);
            raise_sigpipe();
            return done ? (int64_t)done : -EPIPE;
        }
        uint32_t need = atomic ? (uint32_t)len : 1;
        if (room(p) < need) {
            if (nonblock) {
                mutex_unlock(&p->lock);
                return done ? (int64_t)done : -EAGAIN;
            }
            mutex_unlock(&p->lock);
            wake_up(&p->rd_wait);       /* let readers drain what is there */
            int r = wait_event_interruptible(&p->wr_wait, room(p) >= need || !p->readers);
            if (r) return done ? (int64_t)done : r;
            if (mutex_lock_interruptible(&p->lock)) return done ? (int64_t)done : -ERESTARTSYS;
            continue;
        }
        uint64_t left = len - done;
        uint32_t n = room(p) < left ? room(p) : (uint32_t)left;
        int r = ring_in(p, (const char *)buf + done, n, user);
        if (r) { mutex_unlock(&p->lock); return done ? (int64_t)done : r; }
        p->wpos += n;
        done += n;
        wake_up(&p->rd_wait);
    }
    mutex_unlock(&p->lock);
    if (f->inode) inode_touch(f->inode, true, true);
    return (int64_t)done;
}

/* ---- poll, ioctl, size ---- */

static uint32_t pipe_poll(struct file *f, struct poll_table *pt)
{
    struct pipe *p = file_pipe(f);
    uint32_t acc = f->flags & O_ACCMODE, mask = 0;
    if (acc != O_WRONLY) poll_wait(pt, &p->rd_wait);
    if (acc != O_RDONLY) poll_wait(pt, &p->wr_wait);
    /* Racy reads are fine: a change wakes the queues we registered on. */
    if (acc != O_WRONLY) {
        if (used(p)) mask |= POLLIN | POLLRDNORM;
        /* A FIFO with no writer yet is not hung up, only idle. */
        if (!p->writers && p->w_opens) mask |= POLLHUP;
    }
    if (acc != O_RDONLY) {
        if (room(p) >= PIPE_BUF) mask |= POLLOUT | POLLWRNORM;
        if (!p->readers) mask |= POLLERR;
    }
    return mask;
}

#define FIONREAD 0x541B

static int64_t pipe_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    struct pipe *p = file_pipe(f);
    if (cmd == FIONREAD) {
        int n = (int)used(p);
        return copy_to_user((void *)arg, &n, sizeof n) ? -EFAULT : 0;
    }
    return -ENOTTY;
}

int64_t pipe_fcntl(struct file *f, int cmd, uint64_t arg)
{
    if (!f->inode || !f->inode->pipe || !(S_ISFIFO(f->inode->mode))) return -EBADF;
    struct pipe *p = file_pipe(f);
    if (cmd == F_GETPIPE_SZ) return p->size;
    if (cmd != F_SETPIPE_SZ) return -EINVAL;
    if (arg > PIPE_MAX_SIZE) return -EPERM;
    uint32_t size = 4096;
    while (size < arg) size <<= 1;
    char *nb = vmalloc(size);
    if (!nb) return -ENOMEM;
    mutex_lock(&p->lock);
    if (used(p) > size) {
        mutex_unlock(&p->lock);
        vfree(nb);
        return -EBUSY;
    }
    uint32_t n = used(p);
    ring_out(p, nb, n, false);
    vfree(p->buf);
    p->buf = nb;
    p->size = size;
    p->rpos = 0;
    p->wpos = n;
    mutex_unlock(&p->lock);
    wake_up(&p->wr_wait);
    return size;
}

/* ---- open and release ---- */

static void count_open(struct pipe *p, uint32_t acc, int delta)
{
    if (acc != O_WRONLY) p->readers += delta;
    if (acc != O_RDONLY) p->writers += delta;
}

static int pipe_release(struct inode *ino, struct file *f)
{
    mutex_lock(&fifo_lock);
    struct pipe *p = ino->pipe;
    mutex_lock(&p->lock);
    count_open(p, f->flags & O_ACCMODE, -1);
    bool last = !p->readers && !p->writers;
    mutex_unlock(&p->lock);
    wake_up(&p->rd_wait);
    wake_up(&p->wr_wait);
    if (last) {
        /* A FIFO drops its data when the last user closes it, like Linux. */
        ino->pipe = NULL;
        pipe_free(p);
    }
    mutex_unlock(&fifo_lock);
    return 0;
}

/* Opening a FIFO (a named pipe in some file system). */
static int fifo_open(struct inode *ino, struct file *f)
{
    uint32_t acc = f->flags & O_ACCMODE;
    bool nonblock = f->flags & O_NONBLOCK;
    /* An anonymous pipe reopened through /proc/<pid>/fd/N never waits for
     * the other end, as on Linux: bash's <(...) opens /dev/fd/63 after its
     * writer may already have finished. */
    bool anon = pipefs && ino->sb == pipefs;
    mutex_lock(&fifo_lock);
    struct pipe *p = ino->pipe;
    if (!p) {
        p = pipe_new();
        if (!p) { mutex_unlock(&fifo_lock); return -ENOMEM; }
        ino->pipe = p;
    }
    if (acc == O_WRONLY && nonblock && !p->readers && !anon) {
        if (!p->writers) { ino->pipe = NULL; pipe_free(p); }
        mutex_unlock(&fifo_lock);
        return -ENXIO;
    }
    mutex_lock(&p->lock);
    count_open(p, acc, 1);
    if (acc != O_WRONLY) p->r_opens++;
    if (acc != O_RDONLY) p->w_opens++;
    uint64_t r0 = p->r_opens, w0 = p->w_opens;
    bool need_writer = acc == O_RDONLY && !p->writers && !nonblock && !anon;
    bool need_reader = acc == O_WRONLY && !p->readers && !anon;
    mutex_unlock(&p->lock);
    mutex_unlock(&fifo_lock);
    wake_up(&p->open_wait);
    wake_up(&p->rd_wait);
    wake_up(&p->wr_wait);

    int r = 0;
    if (need_writer) r = wait_event_interruptible(&p->open_wait, p->w_opens != w0);
    else if (need_reader) r = wait_event_interruptible(&p->open_wait, p->r_opens != r0);
    if (r) {
        pipe_release(ino, f);
        return r;
    }
    return 0;
}

/* An anonymous pipe opens like a FIFO: pipe2() opens both ends through
 * here, and so does reopening one through /proc/<pid>/fd/N. */
static const struct file_ops pipe_fops = {
    .open = fifo_open,
    .read = pipe_read,
    .write = pipe_write,
    .poll = pipe_poll,
    .ioctl = pipe_ioctl,
    .release = pipe_release,
};

static const struct file_ops fifo_fops = {
    .open = fifo_open,
    .read = pipe_read,
    .write = pipe_write,
    .poll = pipe_poll,
    .ioctl = pipe_ioctl,
    .release = pipe_release,
};

const struct file_ops *pipe_file_ops(struct inode *ino)
{
    return pipefs && ino->sb == pipefs ? &pipe_fops : &fifo_fops;
}

/* pipe2: two files on one anonymous inode. */
int pipe_create(struct file **rd, struct file **wr, uint32_t flags)
{
    if (!pipefs) {
        pipefs = super_new("pipefs");
        if (!pipefs) return -ENOMEM;
        pipefs->internal = true;
    }
    struct pipe *p = pipe_new();
    if (!p) return -ENOMEM;
    struct inode *ino = inode_new(pipefs, S_IFIFO | 0600);
    if (!ino) { pipe_free(p); return -ENOMEM; }
    ino->pipe = p;
    ino->fops = &pipe_fops;
    ino->nlink = 0;                       /* nameless: freed with its last file */
    if (current->group) {
        ino->uid = current->group->cred.fsuid;
        ino->gid = current->group->cred.fsgid;
    }

    /* Open the read end first without blocking (no writer yet), then the
     * write end, which finds its reader; then apply the caller's flags. */
    uint32_t fl = flags & O_NONBLOCK;
    struct file *r = file_open_inode(ino, NULL, O_RDONLY | O_NONBLOCK);
    struct file *w = IS_ERR(r) ? r : file_open_inode(ino, NULL, O_WRONLY | O_NONBLOCK);
    if (IS_ERR(r)) {
        ino->pipe = NULL;
        pipe_free(p);
        inode_put(ino);
        return (int)PTR_ERR(r);
    }
    inode_put(ino);                       /* the files hold it now */
    if (IS_ERR(w)) {
        file_put(r);                      /* last user: frees the pipe */
        return (int)PTR_ERR(w);
    }
    r->flags = O_RDONLY | fl;
    w->flags = O_WRONLY | fl;
    *rd = r;
    *wr = w;
    return 0;
}
