/*
 * sys_signalfd.c: signalfd and signalfd4.
 *
 * A signalfd turns signals into data: with the signals blocked, a read
 * takes pending ones in the descriptor's mask off the reader's queue
 * (its own thread's first, then the process's) and returns one 128-byte
 * struct signalfd_siginfo for each.  poll and epoll see it readable
 * while such a signal is pending for the task that asks.
 *
 * Calling signalfd4 on an existing signalfd replaces its mask.  SIGKILL
 * and SIGSTOP are never taken this way.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/anon.h>
#include <kernel/wait.h>
#include <lib/string.h>

#define SFD_CLOEXEC  O_CLOEXEC
#define SFD_NONBLOCK O_NONBLOCK

struct signalfd_siginfo_k {
    uint32_t ssi_signo;
    int32_t ssi_errno;
    int32_t ssi_code;
    uint32_t ssi_pid;
    uint32_t ssi_uid;
    int32_t ssi_fd;
    uint32_t ssi_tid;
    uint32_t ssi_band;
    uint32_t ssi_overrun;
    uint32_t ssi_trapno;
    int32_t ssi_status;
    int32_t ssi_int;
    uint64_t ssi_ptr;
    uint64_t ssi_utime;
    uint64_t ssi_stime;
    uint64_t ssi_addr;
    uint16_t ssi_addr_lsb;
    uint16_t pad2;
    int32_t ssi_syscall;
    uint64_t ssi_call_addr;
    uint32_t ssi_arch;
    uint8_t pad[28];
};
_Static_assert(sizeof(struct signalfd_siginfo_k) == 128, "signalfd_siginfo is 128 bytes");

struct signalfd_ctx {
    sigset_t mask;
};

static void to_ssi(const struct ksiginfo *in, struct signalfd_siginfo_k *o)
{
    memset(o, 0, sizeof *o);
    o->ssi_signo = (uint32_t)in->si_signo;
    o->ssi_errno = in->si_errno;
    o->ssi_code = in->si_code;
    switch (in->si_signo) {
    case SIGCHLD:
        o->ssi_pid = (uint32_t)in->chld.pid;
        o->ssi_uid = in->chld.uid;
        o->ssi_status = in->chld.status;
        o->ssi_utime = (uint64_t)in->chld.utime;
        o->ssi_stime = (uint64_t)in->chld.stime;
        return;
    case SIGSEGV: case SIGBUS: case SIGILL: case SIGFPE: case SIGTRAP:
        if (in->si_code > 0) { o->ssi_addr = in->fault.addr; return; }
        break;
    case SIGIO:
        if (in->si_code > 0) { o->ssi_band = (uint32_t)in->poll.band; o->ssi_fd = in->poll.fd; return; }
        break;
    }
    /* kill, tkill, sigqueue and kernel-sent signals */
    o->ssi_pid = (uint32_t)in->kill.pid;
    o->ssi_uid = in->kill.uid;
    o->ssi_int = (int32_t)in->kill.value;
    o->ssi_ptr = in->kill.value;
}

static bool has_pending(struct signalfd_ctx *c) { return signal_pending_all() & c->mask; }

static int64_t sfd_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct signalfd_ctx *c = f->priv;
    size_t rec = sizeof(struct signalfd_siginfo_k);
    if (len < rec) return -EINVAL;
    uint64_t done = 0;
    while (done + rec <= len) {
        struct ksiginfo info;
        int sig = signal_dequeue(c->mask, &info);
        if (!sig) {
            if (done) break;
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event_interruptible(&signalfd_wait, has_pending(c));
            if (r) return r;
            continue;
        }
        struct signalfd_siginfo_k o;
        to_ssi(&info, &o);
        if (vfs_copy_out((char *)buf + done, &o, rec, user)) return done ? (int64_t)done : -EFAULT;
        done += rec;
    }
    return (int64_t)done;
}

static uint32_t sfd_poll(struct file *f, struct poll_table *pt)
{
    struct signalfd_ctx *c = f->priv;
    poll_wait(pt, &signalfd_wait);
    return has_pending(c) ? POLLIN | POLLRDNORM : 0;
}

static int sfd_release(struct inode *ino, struct file *f)
{
    (void)ino;
    kfree(f->priv);
    return 0;
}

static const struct file_ops signalfd_fops = {
    .read = sfd_read,
    .poll = sfd_poll,
    .release = sfd_release,
};

int64_t sys_signalfd4(int fd, const sigset_t *umask, uint64_t sizemask, int flags)
{
    if (flags & ~(SFD_CLOEXEC | SFD_NONBLOCK)) return -EINVAL;
    if (sizemask != sizeof(sigset_t)) return -EINVAL;
    sigset_t mask;
    if (copy_from_user(&mask, umask, sizeof mask)) return -EFAULT;
    mask &= ~SIG_UNBLOCKABLE;

    if (fd != -1) {
        struct file *f = fd_get(fd);
        if (!f) return -EBADF;
        if (!anon_file_is(f, &signalfd_fops)) { file_put(f); return -EINVAL; }
        ((struct signalfd_ctx *)f->priv)->mask = mask;
        file_put(f);
        wake_up(&signalfd_wait);       /* a waiter may now have something */
        return fd;
    }
    struct signalfd_ctx *c = kzalloc(sizeof *c);
    if (!c) return -ENOMEM;
    c->mask = mask;
    int r = anon_fd_new("signalfd", &signalfd_fops, c, O_RDWR | (uint32_t)flags, NULL);
    if (r < 0) kfree(c);
    return r;
}

int64_t sys_signalfd(int fd, const sigset_t *umask, uint64_t sizemask)
{
    return sys_signalfd4(fd, umask, sizemask, 0);
}
