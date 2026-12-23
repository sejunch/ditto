/*
 * tty.c: terminal devices, sessions and job control.
 *
 * Device numbers follow Linux, so programs that look at st_rdev (ps, tty,
 * busybox) see what they expect:
 *
 *   4:0     /dev/tty0      the current virtual console
 *   4:1..   /dev/tty1..    virtual consoles on the screen
 *   4:64..  /dev/ttyS0..   serial ports
 *   5:0     /dev/tty       the caller's controlling terminal
 *   5:1     /dev/console   the system console (console= on the command line)
 *   5:2     /dev/ptmx      allocates a pseudo-terminal pair
 *   136:N   /dev/pts/N     pseudo-terminal slaves
 *
 * Job control is the POSIX model.  A session leader acquires a
 * controlling terminal by opening one (without O_NOCTTY) or with
 * TIOCSCTTY; the terminal remembers the session and its foreground
 * process group.  Background groups that read get SIGTTIN, and with
 * TOSTOP set, those that write get SIGTTOU; an orphaned group gets EIO
 * instead, since nothing would ever continue it.  When the session leader
 * exits, the foreground group gets SIGHUP and SIGCONT and the terminal is
 * free for the next session.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/tty.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/deck.h>
#include <kernel/multiboot.h>
#include <lib/format.h>
#include <lib/string.h>
#include <uapi/linux/kd.h>

const struct termios_k tty_std_termios = {
    .c_iflag = ICRNL | IXON | IUTF8,
    .c_oflag = OPOST | ONLCR,
    .c_cflag = B38400 | CS8 | CREAD | HUPCL,
    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN,
    .c_line = 0,
    .c_cc = {
        [VINTR] = 003, [VQUIT] = 034, [VERASE] = 0177, [VKILL] = 025,
        [VEOF] = 004, [VTIME] = 0, [VMIN] = 1, [VSWTC] = 0,
        [VSTART] = 021, [VSTOP] = 023, [VSUSP] = 032, [VEOL] = 0,
        [VREPRINT] = 022, [VDISCARD] = 017, [VWERASE] = 027, [VLNEXT] = 026,
        [VEOL2] = 0,
    },
};

/* ---- registry ---- */

#define TTY_MAX 512
static struct tty *ttys[TTY_MAX];
static spinlock_t ttys_lock = SPINLOCK_INIT("ttys");
static struct tty *console_tty;

void tty_init(struct tty *t, const char *name, uint64_t dev, const struct tty_ops *ops)
{
    snprintf(t->name, sizeof t->name, "%s", name);
    t->dev = dev;
    t->ops = ops;
    t->refs = 1;
    t->lock = (spinlock_t)SPINLOCK_INIT("tty");
    t->output_lock = (spinlock_t)SPINLOCK_INIT("tty output");
    t->termios = tty_std_termios;
    t->ispeed = t->ospeed = 38400;
    t->winsize = (struct winsize_k){ 24, 80, 0, 0 };
    wait_queue_init(&t->read_wait);
    wait_queue_init(&t->write_wait);
    mutex_init(&t->write_mutex);
}

void tty_register(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&ttys_lock);
    for (int i = 0; i < TTY_MAX; i++) {
        if (!ttys[i]) {
            ttys[i] = t;
            break;
        }
    }
    spin_unlock_irqrestore(&ttys_lock, f);
}

void tty_unregister(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&ttys_lock);
    for (int i = 0; i < TTY_MAX; i++)
        if (ttys[i] == t) ttys[i] = NULL;
    spin_unlock_irqrestore(&ttys_lock, f);
}

struct tty *tty_get(struct tty *t)
{
    if (t) __atomic_add_fetch(&t->refs, 1, __ATOMIC_RELAXED);
    return t;
}

void tty_put(struct tty *t)
{
    if (!t) return;
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (t->ops->destroy) t->ops->destroy(t);
}

/* Find a registered tty by device number; with a reference. */
static struct tty *tty_lookup(uint64_t dev)
{
    if (dev == MKDEV(TTY_MAJOR, 0)) dev = MKDEV(TTY_MAJOR, 1);     /* tty0: current console */
    struct tty *found = NULL;
    uint64_t f = spin_lock_irqsave(&ttys_lock);
    for (int i = 0; i < TTY_MAX; i++) {
        if (ttys[i] && ttys[i]->dev == dev) {
            found = tty_get(ttys[i]);
            break;
        }
    }
    spin_unlock_irqrestore(&ttys_lock, f);
    return found;
}

void tty_set_console(struct tty *t) { console_tty = t; }
struct tty *tty_console(void) { return console_tty; }

void tty_signal_pgrp(struct tty *t, int sig)
{
    int pgrp = __atomic_load_n(&t->pgrp, __ATOMIC_RELAXED);
    if (pgrp > 0) kill_pgrp(pgrp, sig, NULL);
}

/* ---- sessions ---- */

struct detach_scan { struct tty *tty; };

static void detach_one(struct task *p, void *arg)
{
    struct detach_scan *d = arg;
    if (p->group && p->group->tty == d->tty) p->group->tty = NULL;
}

/* Cut the tty loose from its session.  tasklist_lock held.  Returns true
 * if the session's reference on the tty must be dropped (after unlocking). */
static bool disassociate_locked(struct tty *t)
{
    struct detach_scan d = { t };
    for_each_task(detach_one, &d);
    bool had = t->session != 0;
    t->session = 0;
    t->pgrp = 0;
    return had;
}

static void attach_locked(struct tty *t, struct tgroup *g)
{
    if (!t->session) tty_get(t);            /* the session's reference */
    t->session = g->sid;
    t->pgrp = g->pgid;
    g->tty = t;
}

/* A session leader exited: its terminal goes back to nobody. */
void tty_session_exit(struct tgroup *g)
{
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    struct tty *t = g->tty;
    if (!t || t->session != g->sid) {
        g->tty = NULL;
        spin_unlock_irqrestore(&tasklist_lock, f);
        return;
    }
    int pgrp = t->pgrp;
    bool drop = disassociate_locked(t);
    spin_unlock_irqrestore(&tasklist_lock, f);
    if (pgrp > 0) {
        kill_pgrp(pgrp, SIGHUP, NULL);
        kill_pgrp(pgrp, SIGCONT, NULL);
    }
    if (drop) tty_put(t);
}

/* The line went away (a pty whose master closed).  Reads return end of
 * file and writes fail from now on; the session leader gets SIGHUP and
 * SIGCONT, and the session loses its terminal. */
void tty_hangup(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    t->hung_up = true;
    spin_unlock_irqrestore(&t->lock, f);
    wake_up(&t->read_wait);
    wake_up(&t->write_wait);

    f = spin_lock_irqsave(&tasklist_lock);
    int sid = t->session;
    bool drop = sid ? disassociate_locked(t) : false;
    struct task *leader = sid ? task_by_tid(sid) : NULL;
    if (leader) {
        send_signal_group(leader, SIGHUP, NULL);
        send_signal_group(leader, SIGCONT, NULL);
    }
    spin_unlock_irqrestore(&tasklist_lock, f);
    if (drop) tty_put(t);
}

/* ---- job control ---- */

static bool ignoring(int sig)
{
    struct task *c = current;
    return (c->blocked & SIGBIT(sig)) || c->sighand->action[sig - 1].handler == SIG_IGN;
}

/* May the caller change or (with TOSTOP) write to this terminal?  0 if so;
 * otherwise its background group is sent SIGTTOU and the call restarts
 * once it is continued in the foreground. */
static int tty_check_change(struct tty *t)
{
    struct tgroup *g = current->group;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    bool ctty = g->tty == t;
    int fg = t->pgrp, mine = g->pgid;
    spin_unlock_irqrestore(&tasklist_lock, f);
    if (!ctty || fg <= 0 || fg == mine) return 0;
    if (ignoring(SIGTTOU)) return 0;
    if (pgrp_is_orphaned(mine)) return -EIO;
    kill_pgrp(mine, SIGTTOU, NULL);
    return -ERESTARTSYS;
}

static int tty_check_read(struct tty *t)
{
    struct tgroup *g = current->group;
    uint64_t f = spin_lock_irqsave(&tasklist_lock);
    bool ctty = g->tty == t;
    int fg = t->pgrp, mine = g->pgid;
    spin_unlock_irqrestore(&tasklist_lock, f);
    if (!ctty || fg <= 0 || fg == mine) return 0;
    if (ignoring(SIGTTIN) || pgrp_is_orphaned(mine)) return -EIO;
    kill_pgrp(mine, SIGTTIN, NULL);
    return -ERESTARTSYS;
}

/* ---- file operations ---- */

static struct tty *file_tty(struct file *f) { return f->priv; }

static int64_t tty_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct tty *t = file_tty(f);
    int r = tty_check_read(t);
    if (r) return r;
    return n_tty_read(t, f, buf, len, user);
}

static int64_t tty_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct tty *t = file_tty(f);
    if (t->termios.c_lflag & TOSTOP) {
        int r = tty_check_change(t);
        if (r) return r;
    }
    return n_tty_write(t, f, buf, len, user);
}

static uint32_t tty_poll(struct file *f, struct poll_table *pt)
{
    return n_tty_poll(file_tty(f), f, pt);
}

static int64_t tty_lseek(struct file *f, int64_t off, int whence)
{
    return -ESPIPE;
}

static int tty_release(struct inode *ino, struct file *f)
{
    struct tty *t = file_tty(f);
    if (t->ops->close) t->ops->close(t, f);
    tty_put(t);
    return 0;
}

/* Wait until everything written has left (tcdrain). */
static int tty_drain(struct tty *t)
{
    if (!t->ops->chars_in_buffer) return 0;
    for (int i = 0; i < 100000; i++) {
        uint64_t f = spin_lock_irqsave(&t->output_lock);
        size_t left = t->ops->chars_in_buffer(t);
        spin_unlock_irqrestore(&t->output_lock, f);
        if (!left || t->hung_up) return 0;
        if (signal_pending(current)) return -ERESTARTSYS;
        prepare_to_wait(&t->write_wait, TASK_SLEEPING);
        schedule_timeout(1);
        finish_wait(&t->write_wait);
    }
    return 0;
}

static uint32_t baud_to_speed(uint32_t cflag)
{
    switch (cflag & CBAUD) {
    case B0: return 0;
    case B9600: return 9600;
    case B19200: return 19200;
    case B38400: return 38400;
    case B57600: return 57600;
    case B115200: return 115200;
    default: return 38400;
    }
}

static void set_termios(struct tty *t, const struct termios_k *new, uint32_t ispeed, uint32_t ospeed)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    struct termios_k old = t->termios;
    t->termios = *new;
    t->ispeed = ispeed;
    t->ospeed = ospeed;
    n_tty_set_termios(t, &old);
    spin_unlock_irqrestore(&t->lock, f);
    wake_up(&t->read_wait);
    wake_up(&t->write_wait);
    if (t->ops->set_termios) t->ops->set_termios(t, &old);
}

static int tiocsctty(struct tty *t, struct file *f, uint64_t arg)
{
    struct tgroup *g = current->group;
    bool root = g->cred.euid == 0;
    int r = 0;
    bool drop = false;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    if (g->tty == t) goto out;
    if (g->sid != current->tgid || g->tty) { r = -EPERM; goto out; }
    if ((f->flags & O_ACCMODE) == O_WRONLY && !root) { r = -EPERM; goto out; }
    if (t->session && t->session != g->sid) {
        /* Another session has it: only root may take it, and only by asking. */
        if (arg != 1 || !root) { r = -EPERM; goto out; }
        drop = disassociate_locked(t);
    }
    attach_locked(t, g);
out:
    spin_unlock_irqrestore(&tasklist_lock, fl);
    if (drop) tty_put(t);
    return r;
}

static int tiocnotty(struct tty *t)
{
    struct tgroup *g = current->group;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    if (g->tty != t) {
        spin_unlock_irqrestore(&tasklist_lock, fl);
        return -ENOTTY;
    }
    if (g->sid != current->tgid) {
        g->tty = NULL;
        spin_unlock_irqrestore(&tasklist_lock, fl);
        return 0;
    }
    spin_unlock_irqrestore(&tasklist_lock, fl);
    tty_session_exit(g);                    /* a leader giving it up ends the session's hold */
    return 0;
}

static int tiocspgrp(struct tty *t, int *up)
{
    int pg;
    if (copy_from_user(&pg, up, sizeof pg)) return -EFAULT;
    int r = tty_check_change(t);
    if (r) return r;
    struct tgroup *g = current->group;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    if (g->tty != t || t->session != g->sid) r = -ENOTTY;
    else if (pg < 0) r = -EINVAL;
    else if (!pgrp_exists_in_session(pg, g->sid)) r = pgrp_exists_in_session(pg, 0) ? -EPERM : -ESRCH;
    else t->pgrp = pg;
    spin_unlock_irqrestore(&tasklist_lock, fl);
    return r;
}

static int put_int(uint64_t arg, int v)
{
    return copy_to_user((void *)arg, &v, sizeof v) ? -EFAULT : 0;
}

__attribute__((weak)) int64_t vt_kd_ioctl(struct tty *t, uint32_t cmd, uint64_t arg)
{
    (void)t; (void)cmd; (void)arg;
    return -ENOTTY;
}

__attribute__((weak)) int64_t pty_ioctl(struct tty *t, struct file *f, uint32_t cmd, uint64_t arg)
{
    return -ENOTTY;
}

static int64_t tty_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    struct tty *t = file_tty(f);
    void *uarg = (void *)arg;
    struct tgroup *g = current->group;
    int r;

    switch (cmd) {
    case TCGETS:
    case TCGETS2: {
        struct termios2_k tm;
        uint64_t fl = spin_lock_irqsave(&t->lock);
        memcpy(&tm, &t->termios, sizeof t->termios);
        tm.c_ispeed = t->ispeed;
        tm.c_ospeed = t->ospeed;
        spin_unlock_irqrestore(&t->lock, fl);
        size_t n = cmd == TCGETS ? sizeof(struct termios_k) : sizeof tm;
        return copy_to_user(uarg, &tm, n) ? -EFAULT : 0;
    }
    case TCSETS: case TCSETSW: case TCSETSF:
    case TCSETS2: case TCSETSW2: case TCSETSF2: {
        bool two = cmd == TCSETS2 || cmd == TCSETSW2 || cmd == TCSETSF2;
        struct termios2_k tm;
        if (copy_from_user(&tm, uarg, two ? sizeof tm : sizeof(struct termios_k))) return -EFAULT;
        if ((r = tty_check_change(t))) return r;
        if (!two) tm.c_ispeed = tm.c_ospeed = baud_to_speed(tm.c_cflag);
        if (cmd == TCSETSW || cmd == TCSETSF || cmd == TCSETSW2 || cmd == TCSETSF2)
            if ((r = tty_drain(t))) return r;
        if (cmd == TCSETSF || cmd == TCSETSF2) n_tty_flush_input(t);
        set_termios(t, (struct termios_k *)&tm, tm.c_ispeed, tm.c_ospeed);
        return 0;
    }
    case TCSBRK:
    case TCSBRKP:
        if ((r = tty_check_change(t))) return r;
        return tty_drain(t);
    case TCXONC:
        if ((r = tty_check_change(t))) return r;
        switch (arg) {
        case TCOOFF: n_tty_stop_output(t); return 0;
        case TCOON: n_tty_start_output(t); return 0;
        case TCIOFF: case TCION: {
            char c = (char)t->termios.c_cc[arg == TCIOFF ? VSTOP : VSTART];
            if (c != _POSIX_VDISABLE) n_tty_output_kernel(t, &c, 1);
            return 0;
        }
        default: return -EINVAL;
        }
    case TCFLSH:
        if ((r = tty_check_change(t))) return r;
        if (arg > TCIOFLUSH) return -EINVAL;
        if (arg == TCIFLUSH || arg == TCIOFLUSH) n_tty_flush_input(t);
        if ((arg == TCOFLUSH || arg == TCIOFLUSH) && t->ops->flush_output) {
            uint64_t fl = spin_lock_irqsave(&t->output_lock);
            t->ops->flush_output(t);
            spin_unlock_irqrestore(&t->output_lock, fl);
            wake_up(&t->write_wait);
        }
        return 0;
    case TIOCEXCL: t->exclusive = true; return 0;
    case TIOCNXCL: t->exclusive = false; return 0;
    case TIOCSCTTY: return tiocsctty(t, f, arg);
    case TIOCNOTTY: return tiocnotty(t);
    case TIOCGPGRP:
    case TIOCGSID: {
        uint64_t fl = spin_lock_irqsave(&tasklist_lock);
        bool mine = g->tty == t;
        int v = cmd == TIOCGPGRP ? t->pgrp : t->session;
        spin_unlock_irqrestore(&tasklist_lock, fl);
        if (!mine || (cmd == TIOCGSID && !v)) return -ENOTTY;
        return put_int(arg, v);
    }
    case TIOCSPGRP: return tiocspgrp(t, uarg);
    case TIOCOUTQ: {
        size_t n = 0;
        if (t->ops->chars_in_buffer) {
            uint64_t fl = spin_lock_irqsave(&t->output_lock);
            n = t->ops->chars_in_buffer(t);
            spin_unlock_irqrestore(&t->output_lock, fl);
        }
        return put_int(arg, (int)n);
    }
    case TIOCINQ: return put_int(arg, (int)n_tty_inq(t));
    case TIOCGWINSZ:
    case TIOCSWINSZ: {
        /* A pty's window size lives on the slave; the master sets it. */
        struct tty *w = t->is_pty_master && t->link ? t->link : t;
        if (cmd == TIOCGWINSZ) {
            uint64_t fl = spin_lock_irqsave(&w->lock);
            struct winsize_k ws = w->winsize;
            spin_unlock_irqrestore(&w->lock, fl);
            return copy_to_user(uarg, &ws, sizeof ws) ? -EFAULT : 0;
        }
        struct winsize_k ws;
        if (copy_from_user(&ws, uarg, sizeof ws)) return -EFAULT;
        uint64_t fl = spin_lock_irqsave(&w->lock);
        bool changed = memcmp(&ws, &w->winsize, sizeof ws) != 0;
        w->winsize = ws;
        spin_unlock_irqrestore(&w->lock, fl);
        if (changed) tty_signal_pgrp(w, SIGWINCH);
        return 0;
    }
    case TIOCGETD: return put_int(arg, 0);         /* N_TTY, the only discipline */
    case TIOCSETD: {
        int d;
        if (copy_from_user(&d, uarg, sizeof d)) return -EFAULT;
        return d == 0 ? 0 : -EINVAL;
    }
    case TIOCSTI:
        /* Faking input is how one program types commands into another's
         * shell; Linux turned it off by default for that reason. */
        return -EIO;
    case TIOCGPTN: case TIOCSPTLCK: case TIOCGPTLCK: case TIOCGPTPEER:
        return pty_ioctl(t, f, cmd, arg);
    case KDGKBTYPE: case KDGETMODE: case KDSETMODE: case KDGKBMODE: case KDSKBMODE: case KDKBDREP:
        return vt_kd_ioctl(t, cmd, arg);
    default:
        return -ENOTTY;
    }
}

const struct file_ops tty_fops = {
    .release = tty_release,
    .read = tty_read,
    .write = tty_write,
    .lseek = tty_lseek,
    .ioctl = tty_ioctl,
    .poll = tty_poll,
};

/* A session leader without a terminal that opens one gets it. */
static void maybe_acquire(struct tty *t)
{
    struct tgroup *g = current->group;
    uint64_t fl = spin_lock_irqsave(&tasklist_lock);
    if (g->sid == current->tgid && !g->tty && !t->session && !t->hung_up) attach_locked(t, g);
    spin_unlock_irqrestore(&tasklist_lock, fl);
}

/* Finish opening `t` (a reference the caller passes on) as file f. */
int tty_open_file(struct tty *t, struct file *f)
{
    if (t->exclusive && current->group->cred.euid != 0) {
        tty_put(t);
        return -EBUSY;
    }
    if (t->ops->open) {
        int r = t->ops->open(t, f);
        if (r) {
            tty_put(t);
            return r;
        }
    }
    f->priv = t;
    f->fops = &tty_fops;
    return 0;
}

__attribute__((weak)) int ptmx_open(struct inode *ino, struct file *f)
{
    return -ENODEV;
}

static int tty_dev_open(struct inode *ino, struct file *f)
{
    uint64_t dev = ino->rdev;
    bool noctty = f->flags & O_NOCTTY;
    struct tty *t;
    if (dev == MKDEV(TTYAUX_MAJOR, 2)) return ptmx_open(ino, f);
    if (dev == MKDEV(TTYAUX_MAJOR, 0)) {
        uint64_t fl = spin_lock_irqsave(&tasklist_lock);
        t = tty_get(current->group->tty);
        spin_unlock_irqrestore(&tasklist_lock, fl);
        if (!t) return -ENXIO;
        noctty = true;
    } else if (dev == MKDEV(TTYAUX_MAJOR, 1)) {
        t = tty_get(console_tty);
        if (!t) return -ENODEV;
        noctty = true;
    } else {
        t = tty_lookup(dev);
        if (!t) return -ENXIO;
        if (t->no_ctty_on_open || dev == MKDEV(TTY_MAJOR, 0)) noctty = true;
    }
    int r = tty_open_file(t, f);
    if (r) return r;
    if (!noctty) maybe_acquire(t);
    return 0;
}

static const struct file_ops tty_dev_fops = { .open = tty_dev_open };

static struct tty *find_by_name(const char *name)
{
    struct tty *found = NULL;
    uint64_t f = spin_lock_irqsave(&ttys_lock);
    for (int i = 0; i < TTY_MAX; i++)
        if (ttys[i] && !strcmp(ttys[i]->name, name)) found = ttys[i];
    spin_unlock_irqrestore(&ttys_lock, f);
    return found;
}

void tty_devices_init(void)
{
    chrdev_register(TTY_MAJOR, "tty", &tty_dev_fops);
    chrdev_register(TTYAUX_MAJOR, "ttyaux", &tty_dev_fops);
    for (int m = 0; m < 8; m++) chrdev_register(PTS_MAJOR + m, "pts", &tty_dev_fops);

    vt_tty_init();
    serial_tty_init();
    pty_init();

    devfs_add("tty", S_IFCHR | 0666, MKDEV(TTYAUX_MAJOR, 0));
    devfs_add("console", S_IFCHR | 0600, MKDEV(TTYAUX_MAJOR, 1));
    devfs_add("ptmx", S_IFCHR | 0666, MKDEV(TTYAUX_MAJOR, 2));
    devfs_add("tty0", S_IFCHR | 0620, MKDEV(TTY_MAJOR, 0));
    devfs_set_owner("tty0", 0620, GID_TTY);
    vfs_mkdir_at(vfs_root(), "/dev/pts", 0755);
    uint64_t f = spin_lock_irqsave(&ttys_lock);
    struct tty *list[TTY_MAX];
    int n = 0;
    for (int i = 0; i < TTY_MAX; i++)
        if (ttys[i] && MAJOR(ttys[i]->dev) == TTY_MAJOR) list[n++] = ttys[i];
    spin_unlock_irqrestore(&ttys_lock, f);
    for (int i = 0; i < n; i++) {
        devfs_add(list[i]->name, S_IFCHR | 0620, list[i]->dev);
        devfs_set_owner(list[i]->name, 0620, GID_TTY);
    }

    /* console=ttyS0 or console=tty1; like Linux, the screen by default. */
    const char *want = boot_cmdline_get("console");
    struct tty *con = NULL;
    if (want) {
        char name[16];
        size_t i = 0;
        while (want[i] && want[i] != ' ' && want[i] != ',' && i < sizeof name - 1) {
            name[i] = want[i];
            i++;
        }
        name[i] = 0;
        con = find_by_name(!strcmp(name, "tty0") ? "tty1" : name);
        if (!con) printk("tty: console=%s: no such terminal\n", name);
    }
    if (!con) con = find_by_name("tty1");
    if (!con) con = find_by_name("ttyS0");
    tty_set_console(con);
    if (con) printk("tty: console is %s\n", con->name);
}
