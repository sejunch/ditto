/*
 * sys_eventfd.c: eventfd and eventfd2.
 *
 * An eventfd is a 64-bit counter behind a descriptor, the cheapest way
 * for one thread or process to wake another (and to wake an epoll loop).
 * The rules are Linux's:
 *
 *   - write(8 bytes) adds the value; it blocks while the sum would pass
 *     0xfffffffffffffffe (writing 0xffffffffffffffff itself is EINVAL)
 *   - read(8 bytes) blocks while the counter is 0, then returns it and
 *     resets it to 0, or with EFD_SEMAPHORE returns 1 and subtracts 1
 *   - buffers shorter than 8 bytes are EINVAL; O_NONBLOCK makes every
 *     would-block EAGAIN
 *   - poll: readable when the counter is above 0, writable while at
 *     least 1 more can be added
 *
 * For record/replay the value read is an input like any other: it is
 * logged as the bytes copied to the program.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/anon.h>
#include <kernel/wait.h>

#define EFD_SEMAPHORE 1
#define EFD_CLOEXEC   O_CLOEXEC
#define EFD_NONBLOCK  O_NONBLOCK
#define EFD_MAX       UINT64_C(0xfffffffffffffffe)

struct eventfd {
    spinlock_t lock;
    uint64_t count;
    bool semaphore;
    struct wait_queue wq;           /* readers and writers both wait here */
};

static struct eventfd *efd_of(struct file *f) { return f->priv; }

static int64_t efd_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct eventfd *e = efd_of(f);
    if (len < 8) return -EINVAL;
    uint64_t v;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&e->lock);
        if (e->count) {
            v = e->semaphore ? 1 : e->count;
            e->count -= v;
            spin_unlock_irqrestore(&e->lock, fl);
            break;
        }
        spin_unlock_irqrestore(&e->lock, fl);
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        int r = wait_event_interruptible(&e->wq, e->count != 0);
        if (r) return r;
    }
    wake_up(&e->wq);                /* room for writers */
    if (vfs_copy_out(buf, &v, 8, user)) {
        /* Linux has already consumed it too; give it back rather than lose it. */
        uint64_t fl = spin_lock_irqsave(&e->lock);
        e->count += v;
        spin_unlock_irqrestore(&e->lock, fl);
        return -EFAULT;
    }
    return 8;
}

static int64_t efd_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct eventfd *e = efd_of(f);
    if (len < 8) return -EINVAL;
    uint64_t v;
    if (vfs_copy_in(&v, buf, 8, user)) return -EFAULT;
    if (v == UINT64_MAX) return -EINVAL;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&e->lock);
        if (EFD_MAX - e->count >= v) {
            e->count += v;
            spin_unlock_irqrestore(&e->lock, fl);
            break;
        }
        spin_unlock_irqrestore(&e->lock, fl);
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        int r = wait_event_interruptible(&e->wq, EFD_MAX - e->count >= v);
        if (r) return r;
    }
    if (v) wake_up(&e->wq);
    return 8;
}

static uint32_t efd_poll(struct file *f, struct poll_table *pt)
{
    struct eventfd *e = efd_of(f);
    poll_wait(pt, &e->wq);
    uint64_t c = e->count;
    uint32_t m = 0;
    if (c > 0) m |= POLLIN | POLLRDNORM;
    if (c < EFD_MAX) m |= POLLOUT | POLLWRNORM;
    return m;
}

static int efd_release(struct inode *ino, struct file *f)
{
    (void)ino;
    kfree(f->priv);
    return 0;
}


static const struct file_ops eventfd_fops = {
    .read = efd_read,
    .write = efd_write,
    .poll = efd_poll,
    .release = efd_release,
};

int64_t sys_eventfd2(uint32_t initval, int flags)
{
    if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK)) return -EINVAL;
    struct eventfd *e = kzalloc(sizeof *e);
    if (!e) return -ENOMEM;
    e->lock = (spinlock_t)SPINLOCK_INIT("eventfd");
    e->count = initval;
    e->semaphore = flags & EFD_SEMAPHORE;
    wait_queue_init(&e->wq);
    uint32_t of = O_RDWR | (flags & EFD_NONBLOCK) | (flags & EFD_CLOEXEC);
    int fd = anon_fd_new("eventfd", &eventfd_fops, e, of, NULL);
    if (fd < 0) kfree(e);
    return fd;
}

int64_t sys_eventfd(uint32_t initval) { return sys_eventfd2(initval, 0); }

/* For /proc/<pid>/fdinfo: the counter, as Linux prints it. */
bool eventfd_count(struct file *f, uint64_t *count)
{
    if (!anon_file_is(f, &eventfd_fops)) return false;
    *count = efd_of(f)->count;
    return true;
}
