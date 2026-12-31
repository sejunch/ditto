/*
 * pty.c: pseudo-terminals, /dev/ptmx and /dev/pts/N.
 *
 * Opening /dev/ptmx makes a pair: the master, held by whoever opened it
 * (a terminal window, a remote shell server, a test), and the slave,
 * /dev/pts/N, which a shell opens as its terminal.  What the master
 * writes is the slave's input, run through the slave's line discipline
 * (so ^C typed into the master interrupts the slave's foreground job);
 * what the slave writes, after output processing, is the master's input.
 *
 * Each direction has backpressure: a writer whose bytes the other side
 * has no room for waits until the other side reads.
 *
 * Lifetimes: the master's file holds the master; the master holds the
 * slave.  When the last master file closes, the slave hangs up (its
 * session leader gets SIGHUP), /dev/pts/N disappears, and the pair is
 * freed once the slave's last file is closed too.  When the slave's last
 * file closes, the master reads EIO after the buffer is empty, as on
 * Linux, until a slave is opened again.
 *
 * The node is /dev/pts/N in devtmpfs, mode 0620, owned by whoever opened
 * the master, created locked: the slave cannot be opened until the master
 * unlocks it (unlockpt).  The name is the kernel's: it goes when the master
 * does, whoever closes the last master file (an ordinary user, a process
 * in a Landlock sandbox or a user namespace), with no permission checks,
 * as it came.  Numbers are handed out lowest first, so a name that no
 * terminal owns (one an older kernel left, or made by hand) is replaced
 * by the next terminal of that number instead of keeping it from opening.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/tty.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <lib/format.h>
#include <lib/string.h>

#define PTY_MAX 1024
#define TTY_GID 5           /* the "tty" group */

/* devpts.c: a devpts mount's own slaves */
bool devpts_super(struct super *sb);
void *devpts_add(struct super *sb, int index, uint64_t rdev);
void devpts_remove(void *instance, int index);

struct pty_pair {
    int index;
    void *devpts;           /* opened through a devpts mount's ptmx: its instance */
    struct inode *node;     /* else: the /dev/pts/N it made (a reference) */
    bool locked;
    int slave_opens;
    int live;               /* halves not yet destroyed */
    struct tty master, slave;
};

static spinlock_t pty_lock = SPINLOCK_INIT("pty");
static uint64_t pty_used[PTY_MAX / 64];

static struct pty_pair *pair_of(struct tty *t) { return t->driver_data; }

static uint64_t slave_dev(int index)
{
    return MKDEV(PTS_MAJOR + index / 256, index % 256);
}

/* ---- data path: one half's output is the other half's input ---- */

static size_t pty_write(struct tty *t, const uint8_t *s, size_t n)
{
    struct tty *other = t->link;
    if (!other) return n;                   /* the other half is gone: discard */
    tty_receive(other, s, n);
    return n;
}

static size_t pty_write_room(struct tty *t)
{
    struct tty *other = t->link;
    if (!other) return N_TTY_BUF;
    return n_tty_receive_room(other);
}

/* t's reader made room: whoever writes into t may go on. */
static void pty_unthrottle(struct tty *t)
{
    struct tty *other = t->link;
    if (other) tty_wakeup(other);
}

static size_t pty_chars_in_buffer(struct tty *t)
{
    return 0;                               /* nothing waits between the halves */
}

/* ---- the slave ---- */

static int slave_open(struct tty *t, struct file *f)
{
    struct pty_pair *p = pair_of(t);
    uint64_t fl = spin_lock_irqsave(&pty_lock);
    int r = 0;
    if (p->locked || t->hung_up || !t->link) r = -EIO;
    else {
        p->slave_opens++;
        p->master.other_closed = false;
    }
    spin_unlock_irqrestore(&pty_lock, fl);
    return r;
}

static void slave_close(struct tty *t, struct file *f)
{
    struct pty_pair *p = pair_of(t);
    uint64_t fl = spin_lock_irqsave(&pty_lock);
    bool last = --p->slave_opens == 0;
    if (last) p->master.other_closed = true;
    spin_unlock_irqrestore(&pty_lock, fl);
    if (last) {
        wake_up(&p->master.read_wait);
        wake_up(&p->master.write_wait);
    }
}

static void pair_release(struct pty_pair *p)
{
    uint64_t fl = spin_lock_irqsave(&pty_lock);
    bool free = --p->live == 0;
    spin_unlock_irqrestore(&pty_lock, fl);
    if (free) kfree(p);
}

static void slave_destroy(struct tty *t)
{
    pair_release(pair_of(t));
}

static const struct tty_ops slave_ops = {
    .write = pty_write,
    .write_room = pty_write_room,
    .chars_in_buffer = pty_chars_in_buffer,
    .unthrottle = pty_unthrottle,
    .open = slave_open,
    .close = slave_close,
    .destroy = slave_destroy,
};

/* ---- the master ---- */

static void master_destroy(struct tty *t)
{
    struct pty_pair *p = pair_of(t);
    struct tty *s = &p->slave;

    /* Cut the link both ways, then hang the slave up. */
    uint64_t fl = spin_lock_irqsave(&s->output_lock);
    s->link = NULL;
    spin_unlock_irqrestore(&s->output_lock, fl);
    fl = spin_lock_irqsave(&t->output_lock);
    t->link = NULL;
    spin_unlock_irqrestore(&t->output_lock, fl);

    tty_unregister(s);
    tty_hangup(s);

    if (p->devpts) {
        devpts_remove(p->devpts, p->index);
    } else {
        char path[32];
        snprintf(path, sizeof path, "pts/%d", p->index);
        /* for the kernel, whoever closed the last master: an ordinary user
         * or a sandboxed process may not remove names in /dev/pts, and a
         * name left behind would take the number from the next terminal */
        int r = devfs_remove(path, p->node);
        if (r && r != -ENOENT && r != -ESTALE) printk("pty: cannot remove /dev/%s: %d\n", path, r);
        if (p->node) inode_put(p->node);
    }

    fl = spin_lock_irqsave(&pty_lock);
    pty_used[p->index / 64] &= ~(1ULL << (p->index % 64));
    spin_unlock_irqrestore(&pty_lock, fl);

    tty_put(s);                             /* the master's hold on the slave */
    pair_release(p);
}

static const struct tty_ops master_ops = {
    .write = pty_write,
    .write_room = pty_write_room,
    .chars_in_buffer = pty_chars_in_buffer,
    .unthrottle = pty_unthrottle,
    .destroy = master_destroy,
};

static int alloc_index(void)
{
    uint64_t fl = spin_lock_irqsave(&pty_lock);
    int idx = -1;
    for (int i = 0; i < PTY_MAX; i++) {
        if (!(pty_used[i / 64] & (1ULL << (i % 64)))) {
            pty_used[i / 64] |= 1ULL << (i % 64);
            idx = i;
            break;
        }
    }
    spin_unlock_irqrestore(&pty_lock, fl);
    return idx;
}

int ptmx_open(struct inode *ino, struct file *f)
{
    int idx = alloc_index();
    if (idx < 0) return -ENOSPC;
    struct pty_pair *p = kzalloc(sizeof *p);
    if (!p) {
        uint64_t fl = spin_lock_irqsave(&pty_lock);
        pty_used[idx / 64] &= ~(1ULL << (idx % 64));
        spin_unlock_irqrestore(&pty_lock, fl);
        return -ENOMEM;
    }
    p->index = idx;
    p->locked = true;
    p->live = 2;

    char name[16];
    snprintf(name, sizeof name, "ptm%d", idx);
    tty_init(&p->master, name, 0, &master_ops);
    snprintf(name, sizeof name, "pts/%d", idx);
    tty_init(&p->slave, name, slave_dev(idx), &slave_ops);

    /* The master is a raw byte pipe; the slave is a terminal. */
    struct termios_k *m = &p->master.termios;
    m->c_iflag = 0;
    m->c_oflag = 0;
    m->c_lflag = 0;
    m->c_cc[VMIN] = 1;
    m->c_cc[VTIME] = 0;
    p->master.is_pty_master = true;
    p->master.driver_data = p->slave.driver_data = p;
    p->master.link = &p->slave;
    p->slave.link = &p->master;
    p->master.other_closed = true;          /* until a slave is opened */

    tty_register(&p->slave);
    char path[32];
    int r = 0;
    if (devpts_super(ino->sb)) {
        /* the ptmx of a devpts mount: the slave shows there only */
        p->devpts = devpts_add(ino->sb, idx, slave_dev(idx));
        if (!p->devpts) r = -ENOMEM;
    } else {
        snprintf(path, sizeof path, "pts/%d", idx);
        r = devfs_add(path, S_IFCHR | 0620, slave_dev(idx));
        if (r == -EEXIST && devfs_remove(path, NULL) == 0) {
            /* The number is free (no terminal holds it), so the name is one
             * left behind: by a kernel that could not remove it, or made by
             * hand.  It must not keep every later terminal from opening. */
            printk("pty: replaced a stale /dev/%s\n", path);
            r = devfs_add(path, S_IFCHR | 0620, slave_dev(idx));
        }
    }
    if (r == 0 && !p->devpts) {

        snprintf(path, sizeof path, "dev/pts/%d", idx);
        struct dentry *d;
        if (vfs_lookup_at(vfs_root(), path, LOOKUP_NOPERM, &d, NULL) == 0) {
            d->inode->uid = current->group->cred.fsuid;
            d->inode->gid = TTY_GID;
            p->node = inode_get(d->inode);
            dput(d);
        }
    }
    if (r) {
        tty_unregister(&p->slave);
        uint64_t fl = spin_lock_irqsave(&pty_lock);
        pty_used[idx / 64] &= ~(1ULL << (idx % 64));
        spin_unlock_irqrestore(&pty_lock, fl);
        kfree(p);
        return r;
    }
    f->priv = &p->master;
    f->fops = &tty_fops;
    return 0;
}

int64_t pty_ioctl(struct tty *t, struct file *f, uint32_t cmd, uint64_t arg)
{
    if (!t->is_pty_master) return -ENOTTY;
    struct pty_pair *p = pair_of(t);
    switch (cmd) {
    case TIOCGPTN: {
        unsigned int n = (unsigned int)p->index;
        return copy_to_user((void *)arg, &n, sizeof n) ? -EFAULT : 0;
    }
    case TIOCSPTLCK: {
        int lock;
        if (copy_from_user(&lock, (void *)arg, sizeof lock)) return -EFAULT;
        p->locked = lock != 0;
        return 0;
    }
    case TIOCGPTLCK: {
        int lock = p->locked;
        return copy_to_user((void *)arg, &lock, sizeof lock) ? -EFAULT : 0;
    }
    default:
        return -ENOTTY;
    }
}

void pty_init(void)
{
}
