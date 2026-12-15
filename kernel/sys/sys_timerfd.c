/*
 * sys_timerfd.c: timerfd_create, timerfd_settime and timerfd_gettime.
 *
 * A timerfd is a timer whose expirations are read from a descriptor:
 * read(8 bytes) blocks until it has expired at least once, then returns
 * the number of expirations since the last read and resets it.  That
 * makes timers one more thing an epoll loop can wait on.
 *
 * Internally the expiry is kept on CLOCK_MONOTONIC.  An absolute
 * CLOCK_REALTIME time is converted when it is set (so setting the clock
 * later does not move it; TFD_TIMER_CANCEL_ON_SET is accepted but never
 * fires).  The timer runs on the kernel tick, so it fires up to one tick
 * (4 ms) late, never early: an early tick re-arms for the rest.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/anon.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/wait.h>

#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCK_BOOTTIME  7
#define CLOCK_REALTIME_ALARM 8
#define CLOCK_BOOTTIME_ALARM 9

#define TFD_TIMER_ABSTIME       1
#define TFD_TIMER_CANCEL_ON_SET 2
#define TFD_CLOEXEC  O_CLOEXEC
#define TFD_NONBLOCK O_NONBLOCK

#define NS_PER_TICK (NSEC_PER_SEC / HZ)

struct itimerspec_k { struct timespec_k interval, value; };

struct timerfd {
    spinlock_t lock;
    int clockid;
    uint64_t expires;               /* CLOCK_MONOTONIC ns; 0: disarmed */
    uint64_t interval;              /* ns; 0: one-shot */
    uint64_t ticks;                 /* expirations not yet read */
    struct ktimer timer;
    struct wait_queue wq;
};

static void arm_locked(struct timerfd *t, uint64_t now)
{
    uint64_t delta = t->expires > now ? t->expires - now : 0;
    ktimer_arm(&t->timer, delta / NS_PER_TICK + 1);
}

static void tfd_fire(struct ktimer *kt)
{
    struct timerfd *t = kt->data;
    uint64_t fl = spin_lock_irqsave(&t->lock);
    uint64_t now = clock_monotonic_ns();
    bool fired = false;
    if (t->expires && now >= t->expires) {
        uint64_t n = 1;
        if (t->interval) {
            n += (now - t->expires) / t->interval;
            t->expires += n * t->interval;
            arm_locked(t, now);
        } else {
            t->expires = 0;
        }
        t->ticks += n;
        fired = true;
    } else if (t->expires) {
        arm_locked(t, now);           /* the tick came early */
    }
    spin_unlock_irqrestore(&t->lock, fl);
    if (fired) wake_up(&t->wq);
}

static int64_t tfd_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct timerfd *t = f->priv;
    if (len < 8) return -EINVAL;
    uint64_t v;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&t->lock);
        v = t->ticks;
        t->ticks = 0;
        spin_unlock_irqrestore(&t->lock, fl);
        if (v) break;
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        int r = wait_event_interruptible(&t->wq, t->ticks != 0);
        if (r) return r;
    }
    if (vfs_copy_out(buf, &v, 8, user)) return -EFAULT;
    return 8;
}

static uint32_t tfd_poll(struct file *f, struct poll_table *pt)
{
    struct timerfd *t = f->priv;
    poll_wait(pt, &t->wq);
    return t->ticks ? POLLIN | POLLRDNORM : 0;
}

static int tfd_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct timerfd *t = f->priv;
    if (!t) return 0;
    ktimer_cancel(&t->timer);
    kfree(t);
    return 0;
}

static const struct file_ops timerfd_fops = {
    .read = tfd_read,
    .poll = tfd_poll,
    .release = tfd_release,
};

int64_t sys_timerfd_create(int clockid, int flags)
{
    if (flags & ~(TFD_CLOEXEC | TFD_NONBLOCK)) return -EINVAL;
    switch (clockid) {
    case CLOCK_REALTIME: case CLOCK_MONOTONIC: case CLOCK_BOOTTIME: break;
    case CLOCK_REALTIME_ALARM: case CLOCK_BOOTTIME_ALARM: return -EPERM;  /* no wake-up hardware */
    default: return -EINVAL;
    }
    struct timerfd *t = kzalloc(sizeof *t);
    if (!t) return -ENOMEM;
    t->lock = (spinlock_t)SPINLOCK_INIT("timerfd");
    t->clockid = clockid;
    wait_queue_init(&t->wq);
    ktimer_init(&t->timer, tfd_fire, t);
    int fd = anon_fd_new("timerfd", &timerfd_fops, t, O_RDWR | (uint32_t)flags, NULL);
    if (fd < 0) kfree(t);
    return fd;
}

static struct timerfd *timerfd_get(int fd, struct file **out)
{
    struct file *f = fd_get(fd);
    if (!f) return ERR_PTR(-EBADF);
    if (!anon_file_is(f, &timerfd_fops)) { file_put(f); return ERR_PTR(-EINVAL); }
    *out = f;
    return f->priv;
}

static struct timespec_k ns_to_ts(uint64_t ns)
{
    return (struct timespec_k){ (int64_t)(ns / NSEC_PER_SEC), (int64_t)(ns % NSEC_PER_SEC) };
}

static bool ts_valid(const struct timespec_k *ts)
{
    return ts->sec >= 0 && ts->nsec >= 0 && ts->nsec < (int64_t)NSEC_PER_SEC;
}

static uint64_t ts_to_ns(const struct timespec_k *ts)
{
    if ((uint64_t)ts->sec >= UINT64_MAX / NSEC_PER_SEC - 1) return UINT64_MAX / 2;
    return (uint64_t)ts->sec * NSEC_PER_SEC + (uint64_t)ts->nsec;
}

/* What gettime reports: time left and the interval.  Lock held. */
static struct itimerspec_k current_locked(struct timerfd *t, uint64_t now)
{
    struct itimerspec_k it;
    it.interval = ns_to_ts(t->interval);
    uint64_t left = t->expires > now ? t->expires - now : (t->expires ? 1 : 0);
    it.value = ns_to_ts(left);
    return it;
}

int64_t sys_timerfd_settime(int fd, int flags, const struct itimerspec_k *unew,
                            struct itimerspec_k *uold)
{
    if (flags & ~(TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET)) return -EINVAL;
    struct itimerspec_k nv;
    if (copy_from_user(&nv, unew, sizeof nv)) return -EFAULT;
    if (!ts_valid(&nv.value) || !ts_valid(&nv.interval)) return -EINVAL;
    struct file *f;
    struct timerfd *t = timerfd_get(fd, &f);
    if (IS_ERR(t)) return PTR_ERR(t);
    if ((flags & TFD_TIMER_CANCEL_ON_SET) &&
        (!(flags & TFD_TIMER_ABSTIME) || t->clockid != CLOCK_REALTIME)) {
        file_put(f);
        return -EINVAL;
    }

    ktimer_cancel(&t->timer);
    uint64_t fl = spin_lock_irqsave(&t->lock);
    uint64_t now = clock_monotonic_ns();
    struct itimerspec_k old = current_locked(t, now);
    t->ticks = 0;
    t->interval = ts_to_ns(&nv.interval);
    uint64_t v = ts_to_ns(&nv.value);
    if (!v) {
        t->expires = 0;
    } else if (!(flags & TFD_TIMER_ABSTIME)) {
        t->expires = now + v;
    } else if (t->clockid == CLOCK_REALTIME) {
        struct timespec_k rt;
        clock_realtime(&rt);
        uint64_t rnow = ts_to_ns(&rt);
        t->expires = v > rnow ? now + (v - rnow) : now;
    } else {
        t->expires = v;               /* monotonic and boottime are the same clock here */
    }
    if (t->expires && t->expires <= now) {
        /* Already due: count it now, as Linux does for past absolute times. */
        uint64_t n = 1;
        if (t->interval) {
            n += (now - t->expires) / t->interval;
            t->expires += n * t->interval;
        } else {
            t->expires = 0;
        }
        t->ticks = n;
    }
    if (t->expires) arm_locked(t, now);
    bool due = t->ticks;
    spin_unlock_irqrestore(&t->lock, fl);
    if (due) wake_up(&t->wq);
    file_put(f);
    if (uold && copy_to_user(uold, &old, sizeof old)) return -EFAULT;
    return 0;
}

int64_t sys_timerfd_gettime(int fd, struct itimerspec_k *ucur)
{
    struct file *f;
    struct timerfd *t = timerfd_get(fd, &f);
    if (IS_ERR(t)) return PTR_ERR(t);
    uint64_t fl = spin_lock_irqsave(&t->lock);
    struct itimerspec_k cur = current_locked(t, clock_monotonic_ns());
    spin_unlock_irqrestore(&t->lock, fl);
    file_put(f);
    return copy_to_user(ucur, &cur, sizeof cur) ? -EFAULT : 0;
}
