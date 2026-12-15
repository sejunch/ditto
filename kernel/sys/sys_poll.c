/*
 * sys_poll.c: poll, ppoll, select and pselect6.
 *
 * One engine serves all four.  It asks each file for its readiness with
 * fops->poll; on the first pass the file also registers a wait entry on
 * each queue that can change the answer.  If nothing is ready the task
 * sleeps until any of those queues is woken, a signal arrives or the
 * timeout passes, then asks again.
 *
 *   clear `triggered`; scan; if something is ready, stop
 *   sleep unless `triggered` was set meanwhile
 *
 * A wake-up between the scan and the sleep sets `triggered`, so it is
 * never lost.  Entries are `keep` entries: they stay on their queues for
 * the whole call and are removed at the end.
 *
 * Files without a poll method (regular files, directories) are always
 * readable and writable, as on Linux.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/wait.h>
#include <arch/cpu.h>
#include <lib/string.h>

#define DEFAULT_MASK (POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM)
#define POLLRDBAND 0x080
#define POLLWRBAND 0x200
#define POLLMSG    0x400
#define POLLRDHUP  0x2000

struct poll_entry {
    struct wait_entry we;
    struct wait_queue *wq;
};

/* Entries come in chunks so that a long fd list needs few allocations. */
#define CHUNK 32
struct poll_chunk {
    struct poll_chunk *next;
    int used;
    struct poll_entry e[CHUNK];
};

struct poll_ctx {
    struct poll_table pt;
    struct task *task;
    volatile bool triggered;
    struct poll_chunk *chunks;
    int error;
};

static void poll_wake(struct wait_entry *we)
{
    struct poll_ctx *c = we->data;
    c->triggered = true;
    wake_up_task(c->task);
}

static void poll_add(struct poll_table *pt, struct wait_queue *wq)
{
    struct poll_ctx *c = pt->priv;
    struct poll_chunk *ch = c->chunks;
    if (!ch || ch->used == CHUNK) {
        ch = kzalloc(sizeof *ch);
        if (!ch) { c->error = -ENOMEM; return; }
        ch->next = c->chunks;
        c->chunks = ch;
    }
    struct poll_entry *e = &ch->e[ch->used++];
    e->wq = wq;
    e->we.task = c->task;
    e->we.wake = poll_wake;
    e->we.data = c;
    e->we.keep = true;
    deck_node_init(&e->we.node);
    wait_add(wq, &e->we);
}

static void poll_ctx_init(struct poll_ctx *c)
{
    memset(c, 0, sizeof *c);
    c->pt.add = poll_add;
    c->pt.priv = c;
    c->task = current;
}

static void poll_ctx_free(struct poll_ctx *c)
{
    struct poll_chunk *ch = c->chunks;
    while (ch) {
        for (int i = 0; i < ch->used; i++) wait_remove(ch->e[i].wq, &ch->e[i].we);
        struct poll_chunk *next = ch->next;
        kfree(ch);
        ch = next;
    }
    c->chunks = NULL;
}

/* Readiness of one descriptor; registers through pt when it is non-NULL. */
static uint32_t poll_fd(int fd, struct poll_table *pt)
{
    struct file *f = fd_get(fd);
    if (!f) return POLLNVAL;
    uint32_t m = f->fops && f->fops->poll ? f->fops->poll(f, pt) : DEFAULT_MASK;
    file_put(f);
    return m;
}

/*
 * Sleep until triggered, a signal, or the deadline (UINT64_MAX: none).
 * Returns false when the deadline has passed.
 */
static bool poll_sleep(struct poll_ctx *c, uint64_t deadline)
{
    uint64_t now = clock_monotonic_ns();
    if (deadline != UINT64_MAX && now >= deadline) return false;
    cli();
    current->state = TASK_SLEEPING;
    if (!c->triggered && !signal_pending(current)) {
        if (deadline == UINT64_MAX) schedule();
        else schedule_timeout((deadline - now) / (NSEC_PER_SEC / HZ) + 1);
    }
    current->state = TASK_RUNNING;
    sti();
    return true;
}

/* ---- poll ---- */

struct pollfd_k { int32_t fd; int16_t events, revents; };

static int64_t do_poll(struct pollfd_k *ufds, uint64_t nfds, uint64_t deadline)
{
    if (nfds > rlimit_cur(RLIMIT_NOFILE) || nfds > 65536) return -EINVAL;
    struct pollfd_k *fds = NULL;
    if (nfds) {
        fds = kmalloc(nfds * sizeof *fds);
        if (!fds) return -ENOMEM;
        if (copy_from_user(fds, ufds, nfds * sizeof *fds)) { kfree(fds); return -EFAULT; }
    }
    struct poll_ctx c;
    poll_ctx_init(&c);
    struct poll_table *pt = &c.pt;
    int64_t count = 0;
    for (;;) {
        c.triggered = false;
        count = 0;
        for (uint64_t i = 0; i < nfds; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0) continue;
            /* POLLERR, POLLHUP and POLLNVAL are always reported. */
            uint32_t want = (uint16_t)fds[i].events | POLLERR | POLLHUP | POLLNVAL;
            uint32_t m = poll_fd(fds[i].fd, pt) & want;
            fds[i].revents = (int16_t)m;
            if (m) count++;
        }
        pt = NULL;                      /* register only once */
        if (c.error) { count = c.error; break; }
        if (count) break;
        if (signal_pending(current)) { count = -ERESTARTNOHAND; break; }
        if (!poll_sleep(&c, deadline)) break;
    }
    poll_ctx_free(&c);
    if (count >= 0 && nfds) {
        /* Linux writes back only revents. */
        for (uint64_t i = 0; i < nfds; i++)
            if (copy_to_user(&ufds[i].revents, &fds[i].revents, sizeof fds[i].revents)) {
                count = -EFAULT;
                break;
            }
    }
    kfree(fds);
    return count;
}

static uint64_t deadline_after(uint64_t ns)
{
    uint64_t now = clock_monotonic_ns();
    return ns > UINT64_MAX - now ? UINT64_MAX - 1 : now + ns;
}

int64_t sys_poll(struct pollfd_k *ufds, uint64_t nfds, int timeout_ms)
{
    uint64_t deadline = timeout_ms < 0 ? UINT64_MAX : deadline_after((uint64_t)timeout_ms * 1000000);
    int64_t r = do_poll(ufds, nfds, deadline);
    /* Restarting with the full timeout would be wrong; Linux restarts poll
     * through a restart block.  EINTR is the honest answer here. */
    if (r == -ERESTARTNOHAND && timeout_ms >= 0) r = -EINTR;
    return r;
}

/* Install a temporary signal mask for ppoll/pselect; the old one comes
 * back on return, or after the handler if a signal interrupted us. */
static int set_temp_mask(const sigset_t *umask, uint64_t size, bool *installed)
{
    *installed = false;
    if (!umask) return 0;
    if (size != sizeof(sigset_t)) return -EINVAL;
    sigset_t m;
    if (copy_from_user(&m, umask, sizeof m)) return -EFAULT;
    current->saved_mask = current->blocked;
    set_blocked(m);
    *installed = true;
    return 0;
}

static void end_temp_mask(bool installed, int64_t r)
{
    if (!installed) return;
    if (r == -ERESTARTNOHAND || r == -EINTR) current->restore_mask = true;
    else set_blocked(current->saved_mask);
}

static int timeout_from_ts(const struct timespec_k *uts, uint64_t *deadline)
{
    *deadline = UINT64_MAX;
    if (!uts) return 0;
    struct timespec_k ts;
    if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= (int64_t)NSEC_PER_SEC) return -EINVAL;
    *deadline = deadline_after((uint64_t)ts.sec * NSEC_PER_SEC + (uint64_t)ts.nsec);
    return 0;
}

/* Linux writes the time left back into the timespec (or timeval). */
static void write_left_ts(struct timespec_k *uts, uint64_t deadline)
{
    if (!uts || deadline == UINT64_MAX) return;
    uint64_t now = clock_monotonic_ns(), left = now < deadline ? deadline - now : 0;
    struct timespec_k ts = { (int64_t)(left / NSEC_PER_SEC), (int64_t)(left % NSEC_PER_SEC) };
    copy_to_user(uts, &ts, sizeof ts);
}

int64_t sys_ppoll(struct pollfd_k *ufds, uint64_t nfds, struct timespec_k *uts,
                  const sigset_t *umask, uint64_t sigsetsize)
{
    uint64_t deadline;
    int r = timeout_from_ts(uts, &deadline);
    if (r) return r;
    bool installed;
    if ((r = set_temp_mask(umask, sigsetsize, &installed))) return r;
    int64_t n = do_poll(ufds, nfds, deadline);
    end_temp_mask(installed, n);
    write_left_ts(uts, deadline);
    return n;
}

/* ---- select ---- */

#define SEL_IN  (POLLIN | POLLRDNORM | POLLRDBAND | POLLHUP | POLLERR)
#define SEL_OUT (POLLOUT | POLLWRNORM | POLLWRBAND | POLLERR)
#define SEL_EX  (POLLPRI)

static int64_t do_select(int n, uint64_t *uin, uint64_t *uout, uint64_t *uex, uint64_t deadline)
{
    if (n < 0) return -EINVAL;
    if (n > FD_MAX) n = FD_MAX;
    size_t words = ((size_t)n + 63) / 64, bytes = words * 8;
    if (!words) words = 1;
    /* Six bitmaps in one allocation: the sets asked for and the results. */
    uint64_t *in = kzalloc(6 * words * 8);
    if (!in) return -ENOMEM;
    uint64_t *out = in + words, *ex = out + words;
    uint64_t *rin = ex + words, *rout = rin + words, *rex = rout + words;
    size_t ubytes = ((size_t)n + 7) / 8;
    int64_t count = 0;
    if ((uin && copy_from_user(in, uin, ubytes)) || (uout && copy_from_user(out, uout, ubytes)) ||
        (uex && copy_from_user(ex, uex, ubytes))) {
        count = -EFAULT;
        goto done;
    }
    if (n % 64) {
        uint64_t keep = (1ULL << (n % 64)) - 1;
        in[words - 1] &= keep; out[words - 1] &= keep; ex[words - 1] &= keep;
    }
    /* Every descriptor named must be open. */
    for (int fd = 0; fd < n; fd++) {
        uint64_t bit = 1ULL << (fd % 64);
        if ((in[fd / 64] | out[fd / 64] | ex[fd / 64]) & bit) {
            struct file *f = fd_get(fd);
            if (!f) { count = -EBADF; goto done; }
            file_put(f);
        }
    }

    struct poll_ctx c;
    poll_ctx_init(&c);
    struct poll_table *pt = &c.pt;
    for (;;) {
        c.triggered = false;
        count = 0;
        memset(rin, 0, bytes); memset(rout, 0, bytes); memset(rex, 0, bytes);
        for (int fd = 0; fd < n; fd++) {
            uint64_t bit = 1ULL << (fd % 64);
            size_t w = (size_t)fd / 64;
            if (!((in[w] | out[w] | ex[w]) & bit)) continue;
            uint32_t m = poll_fd(fd, pt);
            if ((in[w] & bit) && (m & SEL_IN)) { rin[w] |= bit; count++; }
            if ((out[w] & bit) && (m & SEL_OUT)) { rout[w] |= bit; count++; }
            if ((ex[w] & bit) && (m & SEL_EX)) { rex[w] |= bit; count++; }
        }
        pt = NULL;
        if (c.error) { count = c.error; break; }
        if (count) break;
        if (signal_pending(current)) { count = -ERESTARTNOHAND; break; }
        if (!poll_sleep(&c, deadline)) break;
    }
    poll_ctx_free(&c);
    if (count >= 0 && ((uin && copy_to_user(uin, rin, ubytes)) ||
                       (uout && copy_to_user(uout, rout, ubytes)) ||
                       (uex && copy_to_user(uex, rex, ubytes))))
        count = -EFAULT;
done:
    kfree(in);
    return count;
}

struct timeval_k { int64_t sec, usec; };

int64_t sys_select(int n, uint64_t *in, uint64_t *out, uint64_t *ex, struct timeval_k *utv)
{
    uint64_t deadline = UINT64_MAX;
    if (utv) {
        struct timeval_k tv;
        if (copy_from_user(&tv, utv, sizeof tv)) return -EFAULT;
        if (tv.sec < 0 || tv.usec < 0) return -EINVAL;
        /* Linux normalizes rather than rejects usec >= 1000000. */
        deadline = deadline_after((uint64_t)tv.sec * NSEC_PER_SEC + (uint64_t)tv.usec * 1000);
    }
    int64_t r = do_select(n, in, out, ex, deadline);
    if (utv) {
        uint64_t now = clock_monotonic_ns(), left = now < deadline ? deadline - now : 0;
        struct timeval_k tv = { (int64_t)(left / NSEC_PER_SEC), (int64_t)(left % NSEC_PER_SEC / 1000) };
        copy_to_user(utv, &tv, sizeof tv);
    }
    if (r == -ERESTARTNOHAND && utv) r = -EINTR;
    return r;
}

int64_t sys_pselect6(int n, uint64_t *in, uint64_t *out, uint64_t *ex, struct timespec_k *uts,
                     const uint64_t *usig)
{
    uint64_t deadline;
    int r = timeout_from_ts(uts, &deadline);
    if (r) return r;
    /* The sixth argument points at { const sigset_t *ss; size_t ss_len; }. */
    uint64_t sig[2] = { 0, 0 };
    if (usig && copy_from_user(sig, usig, sizeof sig)) return -EFAULT;
    bool installed;
    if ((r = set_temp_mask((const sigset_t *)sig[0], sig[1], &installed))) return r;
    int64_t cnt = do_select(n, in, out, ex, deadline);
    end_temp_mask(installed, cnt);
    write_left_ts(uts, deadline);
    return cnt;
}
