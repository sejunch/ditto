/*
 * sys_epoll.c: epoll_create, epoll_ctl, epoll_wait and their variants.
 *
 * An epoll instance is a set of watched (file, fd) pairs and a ready
 * list.  Adding a file polls it once with a poll table whose entries stay
 * on the file's wait queues; when the file wakes one of them, the
 * callback puts the item on the ready list and wakes epoll_wait.  Nothing
 * scans the whole set: epoll_wait looks only at the ready list, asks each
 * item's file for its current readiness and reports what matches.
 *
 *   level-triggered (default)  a reported item goes back on the ready list,
 *                              so the next epoll_wait asks again
 *   EPOLLET                    reported once per wake-up of its file
 *   EPOLLONESHOT               reported once, then disabled until MOD
 *   EPOLLERR, EPOLLHUP         always watched
 *
 * As on Linux, an item belongs to the open file, not the descriptor: it
 * goes away when the last descriptor for the file is closed (file_put
 * calls eventpoll_release), not when one dup of it is.
 *
 * Locks, in order: epmutex (changes to any item set, the file-side item
 * chains and loop checks), ep->mtx (one instance's items while they are
 * being reported), ep->lock (the ready list; taken from wake-up
 * callbacks with interrupts off).
 *
 * An epoll file can itself be watched (by poll, select or another
 * epoll), up to EP_MAX_NESTS deep and never in a loop (ELOOP).
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/anon.h>
#include <kernel/eventpoll.h>
#include <kernel/time.h>
#include <kernel/wait.h>
#include <arch/cpu.h>
#include <lib/format.h>

#define EPOLLIN        0x001
#define EPOLLPRI       0x002
#define EPOLLOUT       0x004
#define EPOLLERR       0x008
#define EPOLLHUP       0x010
#define EPOLLRDNORM    0x040
#define EPOLLRDHUP     0x2000
#define EPOLLEXCLUSIVE (1u << 28)
#define EPOLLWAKEUP    (1u << 29)
#define EPOLLONESHOT   (1u << 30)
#define EPOLLET        (1u << 31)
#define EP_PRIVATE     (EPOLLEXCLUSIVE | EPOLLWAKEUP | EPOLLONESHOT | EPOLLET)

#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3
#define EPOLL_CLOEXEC O_CLOEXEC

#define EP_MAX_NESTS 4

/* The x86-64 layout is packed: 12 bytes. */
struct epoll_event_k {
    uint32_t events;
    uint64_t data;
} __attribute__((packed));

#define EP_MAX_EVENTS (INT32_MAX / (int)sizeof(struct epoll_event_k))

struct ep_wait {
    struct wait_entry we;
    struct wait_queue *wq;
    struct ep_wait *next;
};

struct epitem {
    struct deck_node ep_node;       /* in ep->items */
    struct deck_node rdl_node;      /* in ep->ready while linked */
    struct epitem *f_next;          /* the watched file's chain (epmutex) */
    struct eventpoll *ep;
    struct file *file;              /* not a reference: see eventpoll_release */
    int fd;
    uint32_t events;                /* with EPOLLERR|EPOLLHUP; 0 user bits = disabled */
    uint64_t data;
    struct ep_wait *waits;
};

struct eventpoll {
    struct mutex mtx;
    spinlock_t lock;
    struct deck items;
    struct deck ready;
    struct wait_queue wq;           /* epoll_wait sleeps here */
    struct wait_queue poll_wait;    /* whoever polls the epoll file itself */
    struct file *file;
};

static struct mutex epmutex = MUTEX_INIT(epmutex);
static const struct file_ops epoll_fops;

static bool is_epoll(struct file *f) { return anon_file_is(f, &epoll_fops); }

/* ---- the ready list ---- */

static void ready_add_locked(struct eventpoll *ep, struct epitem *it)
{
    if (!deck_node_linked(&it->rdl_node)) deck_push_back(&ep->ready, &it->rdl_node);
}

static void ready_add(struct eventpoll *ep, struct epitem *it)
{
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    ready_add_locked(ep, it);
    spin_unlock_irqrestore(&ep->lock, fl);
    wake_up(&ep->wq);
    wake_up(&ep->poll_wait);
}

/* A watched file woke one of its queues (called under that queue's lock). */
static void ep_callback(struct wait_entry *we)
{
    struct epitem *it = we->data;
    struct eventpoll *ep = it->ep;
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    bool armed = it->events & ~EP_PRIVATE;
    if (armed) ready_add_locked(ep, it);
    spin_unlock_irqrestore(&ep->lock, fl);
    if (!armed) return;
    wake_up(&ep->wq);
    wake_up(&ep->poll_wait);
}

struct ep_pt {
    struct poll_table pt;
    struct epitem *it;
    int error;
};

static void ep_ptable_add(struct poll_table *pt, struct wait_queue *wq)
{
    struct ep_pt *p = pt->priv;
    struct ep_wait *w = kzalloc(sizeof *w);
    if (!w) { p->error = -ENOMEM; return; }
    w->wq = wq;
    w->we.wake = ep_callback;
    w->we.data = p->it;
    w->we.keep = true;
    deck_node_init(&w->we.node);
    w->next = p->it->waits;
    p->it->waits = w;
    wait_add(wq, &w->we);
}

static uint32_t item_poll(struct epitem *it, struct poll_table *pt)
{
    return it->file->fops->poll(it->file, pt) & it->events;
}

/* ---- adding and removing items (epmutex and ep->mtx held) ---- */

static struct epitem *ep_find(struct eventpoll *ep, struct file *f, int fd)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &ep->items) {
        struct epitem *it = deck_entry(pos, struct epitem, ep_node);
        if (it->file == f && it->fd == fd) return it;
    }
    return NULL;
}

static void ep_remove(struct eventpoll *ep, struct epitem *it)
{
    for (struct ep_wait *w = it->waits, *next; w; w = next) {
        next = w->next;
        wait_remove(w->wq, &w->we);
        kfree(w);
    }
    it->waits = NULL;
    for (struct epitem **pp = &it->file->ep_links; *pp; pp = &(*pp)->f_next) {
        if (*pp == it) { *pp = it->f_next; break; }
    }
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    if (deck_node_linked(&it->rdl_node)) deck_remove(&ep->ready, &it->rdl_node);
    spin_unlock_irqrestore(&ep->lock, fl);
    deck_remove(&ep->items, &it->ep_node);
    kfree(it);
}

/* Does `from` (an epoll instance) reach `to` through the files it watches? */
static bool ep_reaches(struct eventpoll *from, struct eventpoll *to, int depth)
{
    if (from == to) return true;
    if (depth > EP_MAX_NESTS + 1) return true;  /* too deep to tell: refuse */
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &from->items) {
        struct epitem *it = deck_entry(pos, struct epitem, ep_node);
        if (is_epoll(it->file) && ep_reaches(it->file->priv, to, depth + 1)) return true;
    }
    return false;
}

/* Levels of epoll instances from `ep` down (ep alone is 1). */
static int ep_height(struct eventpoll *ep, int depth)
{
    int h = 1;
    if (depth > EP_MAX_NESTS + 1) return h;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &ep->items) {
        struct epitem *it = deck_entry(pos, struct epitem, ep_node);
        if (!is_epoll(it->file)) continue;
        int k = 1 + ep_height(it->file->priv, depth + 1);
        if (k > h) h = k;
    }
    return h;
}

/* Levels of epoll instances watching `ep` from above (none is 0). */
static int ep_depth_above(struct eventpoll *ep, int depth)
{
    int d = 0;
    if (depth > EP_MAX_NESTS + 1) return d;
    for (struct epitem *it = ep->file->ep_links; it; it = it->f_next) {
        int k = 1 + ep_depth_above(it->ep, depth + 1);
        if (k > d) d = k;
    }
    return d;
}

static int ep_insert(struct eventpoll *ep, struct file *f, int fd, const struct epoll_event_k *ev)
{
    if (is_epoll(f)) {
        struct eventpoll *t = f->priv;
        /* No loops, and a chain of at most EP_MAX_NESTS + 1 instances. */
        if (ep_reaches(t, ep, 0)) return -ELOOP;
        if (ep_depth_above(ep, 0) + 1 + ep_height(t, 0) > EP_MAX_NESTS + 1) return -ELOOP;
    }
    struct epitem *it = kzalloc(sizeof *it);
    if (!it) return -ENOMEM;
    deck_node_init(&it->ep_node);
    deck_node_init(&it->rdl_node);
    it->ep = ep;
    it->file = f;
    it->fd = fd;
    it->events = ev->events | EPOLLERR | EPOLLHUP;
    it->data = ev->data;
    deck_push_back(&ep->items, &it->ep_node);
    it->f_next = f->ep_links;
    f->ep_links = it;

    struct ep_pt p = { .pt = { .add = ep_ptable_add }, .it = it };
    p.pt.priv = &p;
    uint32_t m = item_poll(it, &p.pt);
    if (p.error) {
        ep_remove(ep, it);
        return p.error;
    }
    if (m) ready_add(ep, it);
    return 0;
}

static void ep_modify(struct eventpoll *ep, struct epitem *it, const struct epoll_event_k *ev)
{
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    it->events = ev->events | EPOLLERR | EPOLLHUP;
    it->data = ev->data;
    spin_unlock_irqrestore(&ep->lock, fl);
    if (item_poll(it, NULL)) ready_add(ep, it);
}

/* The last reference to a watched file is gone: drop it from every set. */
void eventpoll_release(struct file *f)
{
    mutex_lock(&epmutex);
    while (f->ep_links) {
        struct epitem *it = f->ep_links;
        struct eventpoll *ep = it->ep;
        mutex_lock(&ep->mtx);
        ep_remove(ep, it);
        mutex_unlock(&ep->mtx);
    }
    mutex_unlock(&epmutex);
}

/* ---- reporting ---- */

/*
 * Report up to `max` ready items into the user array.  Items taken off
 * the ready list are polled afresh; those with nothing to report are
 * dropped (their next wake-up queues them again).  Returns the count or
 * -EFAULT if nothing could be written.
 */
static int64_t ep_send_events(struct eventpoll *ep, struct epoll_event_k *uev, int max)
{
    if (mutex_lock_interruptible(&ep->mtx)) return -EINTR;
    struct deck tx;
    deck_init(&tx);
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    deck_splice_back(&tx, &ep->ready);
    spin_unlock_irqrestore(&ep->lock, fl);

    int n = 0, err = 0;
    for (;;) {
        fl = spin_lock_irqsave(&ep->lock);
        struct deck_node *node = n < max ? deck_pop_front(&tx) : NULL;
        spin_unlock_irqrestore(&ep->lock, fl);
        if (!node) break;
        struct epitem *it = deck_entry(node, struct epitem, rdl_node);
        uint32_t m = item_poll(it, NULL) & ~EP_PRIVATE;
        if (!m) continue;
        struct epoll_event_k ev = { m, it->data };
        if (copy_to_user(&uev[n], &ev, sizeof ev)) {
            fl = spin_lock_irqsave(&ep->lock);
            deck_push_front(&tx, &it->rdl_node);
            spin_unlock_irqrestore(&ep->lock, fl);
            err = -EFAULT;
            break;
        }
        n++;
        fl = spin_lock_irqsave(&ep->lock);
        if (it->events & EPOLLONESHOT) it->events &= EP_PRIVATE;
        else if (!(it->events & EPOLLET)) ready_add_locked(ep, it);
        spin_unlock_irqrestore(&ep->lock, fl);
    }
    /* What was not looked at goes back in front, in order. */
    fl = spin_lock_irqsave(&ep->lock);
    struct deck_node *node;
    while ((node = deck_pop_back(&tx))) {
        if (!deck_node_linked(node)) deck_push_front(&ep->ready, node);
    }
    bool more = !deck_empty(&ep->ready);
    spin_unlock_irqrestore(&ep->lock, fl);
    mutex_unlock(&ep->mtx);
    if (more) wake_up(&ep->poll_wait);
    return n ? n : err;
}

static bool ep_ready_nonempty(struct eventpoll *ep)
{
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    bool r = !deck_empty(&ep->ready);
    spin_unlock_irqrestore(&ep->lock, fl);
    return r;
}

static int64_t ep_wait(struct eventpoll *ep, struct epoll_event_k *uev, int max, uint64_t deadline)
{
    for (;;) {
        int64_t n = ep_send_events(ep, uev, max);
        if (n) return n;
        if (signal_pending(current)) return -EINTR;
        uint64_t now = clock_monotonic_ns();
        if (deadline != UINT64_MAX && now >= deadline) return 0;
        prepare_to_wait(&ep->wq, TASK_SLEEPING);
        if (!ep_ready_nonempty(ep) && !signal_pending(current)) {
            if (deadline == UINT64_MAX) schedule();
            else schedule_timeout((deadline - now) / (NSEC_PER_SEC / HZ) + 1);
        }
        finish_wait(&ep->wq);
    }
}

/* ---- the epoll file ---- */

/* Is anything in the set ready right now?  (For poll on the epoll file.) */
static bool ep_any_ready(struct eventpoll *ep)
{
    enum { PEEK = 16 };
    struct epitem *peek[PEEK];
    int n = 0;
    mutex_lock(&ep->mtx);
    uint64_t fl = spin_lock_irqsave(&ep->lock);
    bool more = deck_count(&ep->ready) > PEEK;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &ep->ready) {
        if (n == PEEK) break;
        peek[n++] = deck_entry(pos, struct epitem, rdl_node);
    }
    spin_unlock_irqrestore(&ep->lock, fl);
    bool ready = more;
    for (int i = 0; i < n && !ready; i++) ready = item_poll(peek[i], NULL) & ~EP_PRIVATE;
    mutex_unlock(&ep->mtx);
    return ready;
}

static uint32_t epoll_fpoll(struct file *f, struct poll_table *pt)
{
    struct eventpoll *ep = f->priv;
    poll_wait(pt, &ep->poll_wait);
    return ep_any_ready(ep) ? POLLIN | POLLRDNORM : 0;
}

static int epoll_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct eventpoll *ep = f->priv;
    if (!ep) return 0;
    mutex_lock(&epmutex);
    mutex_lock(&ep->mtx);
    struct deck_node *node;
    while ((node = deck_front(&ep->items)))
        ep_remove(ep, deck_entry(node, struct epitem, ep_node));
    mutex_unlock(&ep->mtx);
    mutex_unlock(&epmutex);
    kfree(ep);
    return 0;
}

static const struct file_ops epoll_fops = {
    .poll = epoll_fpoll,
    .release = epoll_release,
};

/* For /proc/<pid>/fdinfo: one "tfd:" line per item. */
size_t eventpoll_fdinfo(struct file *f, char *buf, size_t len)
{
    if (!is_epoll(f)) return 0;
    struct eventpoll *ep = f->priv;
    size_t used = 0;
    mutex_lock(&ep->mtx);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &ep->items) {
        struct epitem *it = deck_entry(pos, struct epitem, ep_node);
        int k = snprintf(buf + (used < len ? used : len), used < len ? len - used : 0,
                         "tfd: %8d events: %8x data: %16lx  pos:%lu ino:%lx sdev:%lx\n",
                         it->fd, it->events, it->data, it->file->pos, it->file->inode->ino,
                         it->file->inode->sb ? it->file->inode->sb->dev : 0);
        if (k > 0) used += (size_t)k;
    }
    mutex_unlock(&ep->mtx);
    return used;
}

/* ---- system calls ---- */

int64_t sys_epoll_create1(int flags)
{
    if (flags & ~EPOLL_CLOEXEC) return -EINVAL;
    struct eventpoll *ep = kzalloc(sizeof *ep);
    if (!ep) return -ENOMEM;
    mutex_init(&ep->mtx);
    ep->lock = (spinlock_t)SPINLOCK_INIT("eventpoll");
    deck_init(&ep->items);
    deck_init(&ep->ready);
    wait_queue_init(&ep->wq);
    wait_queue_init(&ep->poll_wait);
    struct file *f;
    int fd = anon_fd_new("eventpoll", &epoll_fops, ep, O_RDWR | (uint32_t)flags, &f);
    if (fd < 0) { kfree(ep); return fd; }
    ep->file = f;
    return fd;
}

int64_t sys_epoll_create(int size)
{
    if (size <= 0) return -EINVAL;
    return sys_epoll_create1(0);
}

int64_t sys_epoll_ctl(int epfd, int op, int fd, const struct epoll_event_k *uev)
{
    struct epoll_event_k ev = { 0, 0 };
    if (op != EPOLL_CTL_DEL && copy_from_user(&ev, uev, sizeof ev)) return -EFAULT;
    struct file *ef = fd_get(epfd);
    if (!ef) return -EBADF;
    struct file *f = fd_get(fd);
    int64_t r;
    if (!f) { r = -EBADF; goto out; }
    r = -EPERM;
    if (!f->fops || !f->fops->poll) goto out;      /* regular files, directories */
    r = -EINVAL;
    if (!is_epoll(ef) || f == ef) goto out;
    if (ev.events & EPOLLEXCLUSIVE) {
        if (op == EPOLL_CTL_MOD) goto out;
        if (ev.events & EPOLLONESHOT) goto out;
        if (is_epoll(f)) goto out;
    }

    struct eventpoll *ep = ef->priv;
    bool structural = op == EPOLL_CTL_ADD || op == EPOLL_CTL_DEL;
    if (structural) mutex_lock(&epmutex);
    mutex_lock(&ep->mtx);
    struct epitem *it = ep_find(ep, f, fd);
    switch (op) {
    case EPOLL_CTL_ADD:
        r = it ? -EEXIST : ep_insert(ep, f, fd, &ev);
        break;
    case EPOLL_CTL_DEL:
        if (it) ep_remove(ep, it);
        r = it ? 0 : -ENOENT;
        break;
    case EPOLL_CTL_MOD:
        if (it && (it->events & EPOLLEXCLUSIVE)) r = -EINVAL;
        else if (it) { ep_modify(ep, it, &ev); r = 0; }
        else r = -ENOENT;
        break;
    default:
        r = -EINVAL;
    }
    mutex_unlock(&ep->mtx);
    if (structural) mutex_unlock(&epmutex);
out:
    if (f) file_put(f);
    file_put(ef);
    return r;
}

static int64_t do_epoll_wait(int epfd, struct epoll_event_k *uev, int max, uint64_t deadline)
{
    if (max <= 0 || max > EP_MAX_EVENTS) return -EINVAL;
    if (!access_ok((uint64_t)uev, (uint64_t)max * sizeof *uev)) return -EFAULT;
    struct file *f = fd_get(epfd);
    if (!f) return -EBADF;
    int64_t r = is_epoll(f) ? ep_wait(f->priv, uev, max, deadline) : -EINVAL;
    file_put(f);
    return r;
}

static uint64_t ms_deadline(int timeout_ms)
{
    if (timeout_ms < 0) return UINT64_MAX;
    if (timeout_ms == 0) return 0;
    return deadline_after((uint64_t)timeout_ms * 1000000);
}

int64_t sys_epoll_wait(int epfd, struct epoll_event_k *uev, int max, int timeout_ms)
{
    return do_epoll_wait(epfd, uev, max, ms_deadline(timeout_ms));
}

int64_t sys_epoll_pwait(int epfd, struct epoll_event_k *uev, int max, int timeout_ms,
                        const sigset_t *umask, uint64_t sigsetsize)
{
    bool installed;
    int r = set_temp_mask(umask, sigsetsize, &installed);
    if (r) return r;
    int64_t n = do_epoll_wait(epfd, uev, max, ms_deadline(timeout_ms));
    end_temp_mask(installed, n);
    return n;
}

int64_t sys_epoll_pwait2(int epfd, struct epoll_event_k *uev, int max,
                         const struct timespec_k *uts, const sigset_t *umask, uint64_t sigsetsize)
{
    uint64_t deadline;
    int r = timeout_from_ts(uts, &deadline);
    if (r) return r;
    bool installed;
    if ((r = set_temp_mask(umask, sigsetsize, &installed))) return r;
    int64_t n = do_epoll_wait(epfd, uev, max, deadline);
    end_temp_mask(installed, n);
    return n;
}
