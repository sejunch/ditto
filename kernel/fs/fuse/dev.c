/*
 * dev.c: /dev/fuse, the daemon's side of a FUSE connection.
 *
 * read() hands the daemon one request (interrupts first, then forgets now
 * and then, then the oldest request); write() takes one answer, or a
 * notification when its unique is 0.  A request is owned by a reference
 * count: one for its caller (none for background requests such as
 * RELEASE) and one for whichever queue holds it, so a caller that dies
 * and a daemon that answers late never meet freed memory.
 *
 * Request states: PENDING (queued, unread), SENT (read, unanswered),
 * ANSWERING (the answer is being copied in) and DONE.  A caller's wait
 * ends when the request is DONE; an ordinary signal turns a PENDING
 * request into EINTR and a SENT one into a FUSE_INTERRUPT for the daemon
 * (the wait goes on, for the daemon's answer, until a fatal signal); a
 * fatal signal ends the wait at once.  Aborting ends every request with
 * ENOTCONN, and read() then fails with ENODEV, which tells libfuse to stop.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fuse_i.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <kernel/userns.h>
#include <lib/string.h>

#define MISC_MAJOR 10
#define FUSE_MINOR 229
enum { REQ_ANSWERING = REQ_DONE + 1 };

spinlock_t fuse_conns_lock = SPINLOCK_INIT("fuse conns");
struct deck fuse_conns = DECK_INIT(fuse_conns);
static const struct file_ops fuse_dev_fops;

/* ---- connections ---- */

struct fuse_conn *fuse_conn_new(void)
{
    struct fuse_conn *fc = kzalloc(sizeof *fc);
    if (!fc) return NULL;
    fc->refs = 1;
    fc->lock = (spinlock_t)SPINLOCK_INIT("fuse conn");
    fc->ilock = (spinlock_t)SPINLOCK_INIT("fuse inodes");
    wait_queue_init(&fc->readers);
    wait_queue_init(&fc->init_wq);
    deck_init(&fc->pending);
    deck_init(&fc->processing);
    deck_init(&fc->interrupts);
    deck_init(&fc->forgets);
    fc->connected = true;
    fc->max_write = 4096;
    fc->max_read = FUSE_MAX_IO;
    fc->max_background = 12;
    fc->congestion_threshold = 9;
    fc->user_ns = &init_user_ns;      /* fuse_mount() sets the mounter's */
    deck_node_init(&fc->list_node);
    spin_lock(&fuse_conns_lock);
    deck_push_back(&fuse_conns, &fc->list_node);
    spin_unlock(&fuse_conns_lock);
    return fc;
}

void fuse_conn_get(struct fuse_conn *fc)
{
    __atomic_add_fetch(&fc->refs, 1, __ATOMIC_RELAXED);
}

void fuse_conn_put(struct fuse_conn *fc)
{
    if (!fc || __atomic_sub_fetch(&fc->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    spin_lock(&fuse_conns_lock);
    if (deck_node_linked(&fc->list_node)) deck_remove(&fuse_conns, &fc->list_node);
    spin_unlock(&fuse_conns_lock);
    userns_put(fc->user_ns);
    kfree(fc);
}

/* ---- requests ---- */

static struct fuse_req *req_alloc(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid, uint32_t in_len,
                                  uint32_t out_cap)
{
    struct fuse_req *req = kzalloc(sizeof *req);
    if (!req) return NULL;
    req->in = in_len ? kmalloc(in_len) : NULL;
    req->out = out_cap ? kzalloc(out_cap) : NULL;
    if ((in_len && !req->in) || (out_cap && !req->out)) {
        kfree(req->in);
        kfree(req->out);
        kfree(req);
        return NULL;
    }
    req->refs = 1;
    req->fc = fc;
    req->in_len = in_len;
    req->out_cap = out_cap;
    req->ih.opcode = opcode;
    req->ih.nodeid = nodeid;
    deck_node_init(&req->node);
    deck_node_init(&req->intr_node);
    wait_queue_init(&req->wq);
    return req;
}

struct fuse_req *fuse_req_new2(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid,
                               const void *a, uint32_t alen, const void *b, uint32_t blen,
                               const void *c, uint32_t clen, uint32_t out_cap)
{
    struct fuse_req *req = req_alloc(fc, opcode, nodeid, alen + blen + clen, out_cap);
    if (!req) return NULL;
    uint8_t *p = req->in;
    if (alen) memcpy(p, a, alen);
    if (blen) memcpy(p + alen, b, blen);
    if (clen) memcpy(p + alen + blen, c, clen);
    return req;
}

struct fuse_req *fuse_req_new(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid,
                              const void *in, uint32_t in_len, uint32_t out_cap)
{
    return fuse_req_new2(fc, opcode, nodeid, in, in_len, NULL, 0, NULL, 0, out_cap);
}

void fuse_req_put(struct fuse_req *req)
{
    if (!req || __atomic_sub_fetch(&req->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (req->after) fuse_send_bg(req->after);   /* never queued: what waited for it goes anyway */
    kfree(req->in);
    kfree(req->out);
    kfree(req);
}

static bool fatal_pending(void)
{
    struct task *t = current;
    if (!t || !t->group) return false;
    if (t->group->exiting) return true;
    return ((t->pending.set | t->group->shared_pending.set) & SIGBIT(SIGKILL)) != 0;
}

static bool has_work(struct fuse_conn *fc)
{
    return !deck_empty(&fc->interrupts) || fc->nforgets || !deck_empty(&fc->pending);
}

/* The request is answered (or failed): wake its caller, run what a
 * background request does at its end, drop the queue's reference.
 * Called without fc->lock; the request is in no queue any more. */
static void req_end(struct fuse_req *req);

/* Queue it (fc->lock not held).  Requests before INIT's answer wait for it. */
static int queue_req(struct fuse_req *req)
{
    struct fuse_conn *fc = req->fc;
    if (req->ih.opcode != FUSE_INIT) {
        for (;;) {
            prepare_to_wait(&fc->init_wq, TASK_SLEEPING);
            if (__atomic_load_n(&fc->initialized, __ATOMIC_ACQUIRE) || !__atomic_load_n(&fc->connected, __ATOMIC_ACQUIRE))
                break;
            if (fatal_pending()) { finish_wait(&fc->init_wq); return -EINTR; }
            schedule();
        }
        finish_wait(&fc->init_wq);
    }
    const struct cred *c = caller_cred();
    /* the ids in the mounter's namespace, as the daemon knows them; a
     * caller it cannot name gets EOVERFLOW (Linux), but for what goes in
     * the background (RELEASE, FORGET...), which goes anyway */
    struct user_ns *uns = fc->user_ns;
    uint32_t ku = c ? c->fsuid : 0, kg = c ? c->fsgid : 0;
    uint32_t uid = from_kuid(uns, ku), gid = from_kgid(uns, kg);
    if ((uid == INVALID_ID || gid == INVALID_ID) && !req->background) return -EOVERFLOW;
    req->ih.uid = uid == INVALID_ID ? from_kuid_munged(uns, ku) : uid;
    req->ih.gid = gid == INVALID_ID ? from_kgid_munged(uns, kg) : gid;
    req->ih.pid = current && current->group ? (uint32_t)current->tid : 0;
    req->ih.len = (uint32_t)sizeof req->ih + req->in_len;
    spin_lock(&fc->lock);
    if (!fc->connected) {
        spin_unlock(&fc->lock);
        return -ENOTCONN;
    }
    fc->reqctr += 2;
    req->ih.unique = fc->reqctr;
    req->state = REQ_PENDING;
    __atomic_add_fetch(&req->refs, 1, __ATOMIC_RELAXED);    /* the queue's */
    deck_push_back(&fc->pending, &req->node);
    spin_unlock(&fc->lock);
    wake_up(&fc->readers);
    return 0;
}

/* Wait for the answer: 0 when it came, -EINTR when the wait ended without. */
static int wait_answer(struct fuse_req *req)
{
    struct fuse_conn *fc = req->fc;
    for (;;) {
        prepare_to_wait(&req->wq, TASK_SLEEPING);
        if (__atomic_load_n(&req->state, __ATOMIC_ACQUIRE) == REQ_DONE) break;
        bool fatal = fatal_pending();
        if (fatal || (!req->killable_only && !req->interrupted && signal_pending(current))) {
            spin_lock(&fc->lock);
            if (req->state == REQ_PENDING) {
                /* the daemon never saw it */
                deck_remove(&fc->pending, &req->node);
                req->state = REQ_DONE;
                req->error = -EINTR;
                spin_unlock(&fc->lock);
                finish_wait(&req->wq);
                fuse_req_put(req);              /* the queue's */
                return -EINTR;
            }
            if (fatal && req->state == REQ_ANSWERING) {
                /* the answer is being copied in: it is ours in a moment */
                spin_unlock(&fc->lock);
                continue;
            }
            if (fatal) {
                /* leave it to be answered (and freed) without us; what the
                 * answer gives is given back then (answer_nobody_took) */
                req->abandoned = true;
                spin_unlock(&fc->lock);
                finish_wait(&req->wq);
                return -EINTR;
            }
            req->interrupted = true;
            bool wake = false;
            if (req->state == REQ_SENT && !fc->no_interrupt && !req->intr_queued) {
                req->intr_queued = true;
                deck_push_back(&fc->interrupts, &req->intr_node);
                wake = true;
            }
            spin_unlock(&fc->lock);
            if (wake) wake_up(&fc->readers);
            continue;
        }
        schedule();
    }
    finish_wait(&req->wq);
    return 0;
}

int fuse_send(struct fuse_req *req)
{
    /* A daemon that is slow or stuck must not hold up the whole tree. */
    bool held = vfs_ns_unlock_if_held();
    int r = queue_req(req);
    if (r == 0) {
        r = wait_answer(req);
        if (r == 0) r = req->error ? req->error : (int)req->out_len;
    }
    vfs_ns_relock(held);
    return r;
}

void fuse_send_bg(struct fuse_req *req)
{
    req->background = true;
    int r = queue_req(req);
    if (r) {
        req->error = r;
        req->state = REQ_DONE;
        __atomic_add_fetch(&req->refs, 1, __ATOMIC_RELAXED);
        req_end(req);
    }
    fuse_req_put(req);
}

int fuse_simple(struct fuse_conn *fc, uint32_t opcode, uint64_t nodeid, const void *in, uint32_t in_len,
                void *out, uint32_t out_len)
{
    struct fuse_req *req = fuse_req_new(fc, opcode, nodeid, in, in_len, out_len);
    if (!req) return -ENOMEM;
    int r = fuse_send(req);
    if (r > 0 && out) memcpy(out, req->out, MIN((uint32_t)r, out_len));
    fuse_req_put(req);
    return r;
}

/* ---- the end of requests ---- */

static void init_answered(struct fuse_req *req);

void fuse_file_gone(struct fuse_conn *fc)
{
    /* The last file of a lazily unmounted file system: now it is gone. */
    spin_lock(&fc->lock);
    bool last = --fc->open_files <= 0 && fc->detached;
    spin_unlock(&fc->lock);
    if (last) fuse_abort(fc);
}

/* An answer whose caller was killed while the daemon worked on it: what
 * the daemon counted for it (a lookup of a node, an open handle) is given
 * back, as nobody will use it. */
static void answer_nobody_took(struct fuse_req *req)
{
    struct fuse_conn *fc = req->fc;
    if (req->error || !req->out) return;
    uint32_t op = req->ih.opcode;
    const struct fuse_entry_out *eo = req->out;
    const struct fuse_open_out *oo = NULL;
    uint64_t node = req->ih.nodeid;
    bool entry = op == FUSE_LOOKUP || op == FUSE_MKNOD || op == FUSE_MKDIR || op == FUSE_SYMLINK ||
                 op == FUSE_LINK || op == FUSE_CREATE;
    if (entry && req->out_len >= sizeof *eo && eo->nodeid) fuse_queue_forget(fc, eo->nodeid, 1);
    if (op == FUSE_CREATE && req->out_len >= sizeof *eo + sizeof *oo) {
        oo = (const void *)(eo + 1);
        node = eo->nodeid;
    } else if ((op == FUSE_OPEN || op == FUSE_OPENDIR) && req->out_len >= sizeof *oo) {
        oo = req->out;
    }
    if (!oo) return;
    struct fuse_release_in in = { oo->fh, 0, 0, 0 };
    struct fuse_req *rel = fuse_req_new(fc, op == FUSE_OPENDIR ? FUSE_RELEASEDIR : FUSE_RELEASE, node, &in, sizeof in, 0);
    if (!rel) return;
    spin_lock(&fc->lock);
    fc->open_files++;           /* the RELEASE's end takes it back (fuse_file_gone) */
    spin_unlock(&fc->lock);
    fuse_send_bg(rel);
}

static void req_end(struct fuse_req *req)
{
    wake_up(&req->wq);
    if (req->abandoned) answer_nobody_took(req);
    if (req->after) {
        /* what waited for this one to end (a RELEASE for its FLUSH) goes now */
        struct fuse_req *a = req->after;
        req->after = NULL;
        fuse_send_bg(a);
    }
    if (req->background) {
        if (req->ih.opcode == FUSE_INIT) init_answered(req);
        else if (req->ih.opcode == FUSE_RELEASE || req->ih.opcode == FUSE_RELEASEDIR) fuse_file_gone(req->fc);
        else if (req->ih.opcode == FUSE_FLUSH && req->error == -ENOSYS) req->fc->no_flush = true;
    }
    fuse_req_put(req);      /* the queue's */
}

void fuse_abort(struct fuse_conn *fc)
{
    struct deck done = DECK_INIT(done);
    spin_lock(&fc->lock);
    if (!fc->connected) { spin_unlock(&fc->lock); return; }
    fc->connected = false;
    struct deck *queues[2] = { &fc->pending, &fc->processing };
    for (int q = 0; q < 2; q++) {
        while (!deck_empty(queues[q])) {
            struct fuse_req *req = deck_entry(deck_front(queues[q]), struct fuse_req, node);
            deck_remove(queues[q], &req->node);
            if (req->intr_queued) { deck_remove(&fc->interrupts, &req->intr_node); req->intr_queued = false; }
            req->error = -ENOTCONN;
            __atomic_store_n(&req->state, REQ_DONE, __ATOMIC_RELEASE);
            deck_push_back(&done, &req->node);
        }
    }
    while (!deck_empty(&fc->interrupts)) {
        struct fuse_req *req = deck_entry(deck_front(&fc->interrupts), struct fuse_req, intr_node);
        deck_remove(&fc->interrupts, &req->intr_node);
        req->intr_queued = false;
    }
    struct deck forgets = DECK_INIT(forgets);
    while (!deck_empty(&fc->forgets)) {
        struct deck_node *n = deck_front(&fc->forgets);
        deck_remove(&fc->forgets, n);
        deck_push_back(&forgets, n);
    }
    fc->nforgets = 0;
    spin_unlock(&fc->lock);
    while (!deck_empty(&done)) {
        struct fuse_req *req = deck_entry(deck_front(&done), struct fuse_req, node);
        deck_remove(&done, &req->node);
        req_end(req);
    }
    while (!deck_empty(&forgets)) {
        struct deck_node *n = deck_front(&forgets);
        deck_remove(&forgets, n);
        kfree(deck_entry(n, struct fuse_forget_link, node));
    }
    wake_up(&fc->readers);
    wake_up(&fc->init_wq);
    /* Cached pages of a file system nobody serves any more go now. */
    fuse_cache_drop_conn(fc);
}

void fuse_queue_forget(struct fuse_conn *fc, uint64_t nodeid, uint64_t nlookup)
{
    struct fuse_forget_link *l = kzalloc(sizeof *l);
    if (!l) return;         /* the daemon keeps the node: a leak there, never a crash */
    l->one.nodeid = nodeid;
    l->one.nlookup = nlookup;
    deck_node_init(&l->node);
    spin_lock(&fc->lock);
    if (!fc->connected) { spin_unlock(&fc->lock); kfree(l); return; }
    deck_push_back(&fc->forgets, &l->node);
    fc->nforgets++;
    spin_unlock(&fc->lock);
    wake_up(&fc->readers);
}

/* ---- INIT ---- */

#define OFFERED (FUSE_ASYNC_READ | FUSE_BIG_WRITES | FUSE_AUTO_INVAL_DATA | FUSE_DO_READDIRPLUS | \
                 FUSE_NO_OPEN_SUPPORT | FUSE_NO_OPENDIR_SUPPORT | FUSE_PARALLEL_DIROPS | FUSE_MAX_PAGES)

void fuse_send_init(struct fuse_conn *fc)
{
    struct fuse_init_in in = { FUSE_KERNEL_VERSION, FUSE_KERNEL_MINOR_VERSION, FUSE_MAX_IO, OFFERED };
    struct fuse_req *req = fuse_req_new(fc, FUSE_INIT, 0, &in, sizeof in, sizeof(struct fuse_init_out));
    if (!req) { fuse_abort(fc); return; }
    fuse_send_bg(req);
}

static void init_answered(struct fuse_req *req)
{
    struct fuse_conn *fc = req->fc;
    struct fuse_init_out *o = req->out;
    if (req->error || req->out_len < 8 || o->major != FUSE_KERNEL_VERSION || o->minor < 9) {
        if (!req->error)
            printk("fuse: connection %d: the daemon speaks %u.%u; 7.9 or newer is needed\n", fc->id, o->major, o->minor);
        fuse_abort(fc);
        return;
    }
    fc->minor = MIN(o->minor, (uint32_t)FUSE_KERNEL_MINOR_VERSION);
    uint32_t fl = req->out_len >= 16 ? o->flags & OFFERED : 0;
    fc->init_flags = fl;
    fc->readdirplus = fl & FUSE_DO_READDIRPLUS;
    fc->auto_inval = fl & FUSE_AUTO_INVAL_DATA;
    uint32_t mw = req->out_len >= 24 ? o->max_write : 4096;
    if (fc->minor < 5 || mw < 4096) mw = 4096;
    fc->max_write = MIN(mw, FUSE_MAX_IO);
    if (req->out_len >= 20 && o->max_background) fc->max_background = o->max_background;
    if (req->out_len >= 20 && o->congestion_threshold) fc->congestion_threshold = o->congestion_threshold;
    __atomic_store_n(&fc->initialized, true, __ATOMIC_RELEASE);
    wake_up(&fc->init_wq);
}

/* ---- the device ---- */

static int dev_open(struct inode *ino, struct file *f)
{
    (void)ino;
    f->priv = NULL;     /* a connection comes with mount(..., "fd=N") */
    return 0;
}

int fuse_dev_attach(int fd, struct fuse_conn *fc)
{
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    int r = 0;
    void *expect = NULL;
    if (f->fops != &fuse_dev_fops || (f->flags & O_ACCMODE) != O_RDWR) r = -EINVAL;
    else if (!__atomic_compare_exchange_n(&f->priv, &expect, fc, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        r = -EINVAL;        /* already serves a file system */
    if (r == 0) {
        fuse_conn_get(fc);
        spin_lock(&fc->lock);
        fc->devs++;
        spin_unlock(&fc->lock);
    }
    file_put(f);
    return r;
}

static int dev_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct fuse_conn *fc = f->priv;
    if (!fc) return 0;
    f->priv = NULL;
    spin_lock(&fc->lock);
    bool last = --fc->devs == 0;
    spin_unlock(&fc->lock);
    if (last) {
        /* The daemon is gone (closed or died): nobody answers any more.
         * On Linux the mount stays, failing with ENOTCONN, until someone
         * runs fusermount -u; here it comes off by itself. */
        fuse_abort(fc);
        if (fc->sb) {
            bool held = vfs_ns_unlock_if_held();
            vfs_detach_super(fc->sb);
            vfs_ns_relock(held);
        }
    }
    fuse_conn_put(fc);
    return 0;
}

static int64_t copy_to(void *dst, const void *src, uint64_t n, bool user)
{
    return vfs_copy_out(dst, src, n, user) ? -EFAULT : 0;
}

static int64_t dev_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct fuse_conn *fc = f->priv;
    if (!fc) return -EPERM;
    if (len < FUSE_MIN_READ_BUFFER) return -EINVAL;
    for (;;) {
        prepare_to_wait(&fc->readers, TASK_SLEEPING);
        spin_lock(&fc->lock);
        if (!fc->connected || has_work(fc)) break;
        spin_unlock(&fc->lock);
        if (f->flags & O_NONBLOCK) { finish_wait(&fc->readers); return -EAGAIN; }
        if (signal_pending(current)) { finish_wait(&fc->readers); return -ERESTARTSYS; }
        schedule();
    }
    /* fc->lock held */
    finish_wait(&fc->readers);
    if (!fc->connected) { spin_unlock(&fc->lock); return -ENODEV; }

    if (!deck_empty(&fc->interrupts)) {
        struct fuse_req *req = deck_entry(deck_front(&fc->interrupts), struct fuse_req, intr_node);
        deck_remove(&fc->interrupts, &req->intr_node);
        req->intr_queued = false;
        struct { struct fuse_in_header h; struct fuse_interrupt_in in; } m = { 0 };
        m.h.len = sizeof m;
        m.h.opcode = FUSE_INTERRUPT;
        m.h.unique = req->ih.unique | 1;
        m.in.unique = req->ih.unique;
        spin_unlock(&fc->lock);
        int64_t r = copy_to(buf, &m, sizeof m, user);
        return r ? r : (int64_t)sizeof m;
    }

    fc->forget_turn++;
    if (fc->nforgets && (deck_empty(&fc->pending) || fc->forget_turn % 16 == 0)) {
        /* FORGETs have no answer: several at once when the daemon knows BATCH_FORGET */
        uint32_t max = fc->minor >= 16 ? (uint32_t)((len - sizeof(struct fuse_in_header) -
                                                     sizeof(struct fuse_batch_forget_in)) / sizeof(struct fuse_forget_one)) : 1;
        if (max > 256) max = 256;
        uint32_t n = MIN(max, fc->nforgets);
        struct fuse_forget_one *list = kmalloc(n * sizeof *list);
        if (!list) { spin_unlock(&fc->lock); return -ENOMEM; }
        struct deck gone = DECK_INIT(gone);
        for (uint32_t i = 0; i < n; i++) {
            struct deck_node *node = deck_front(&fc->forgets);
            deck_remove(&fc->forgets, node);
            list[i] = deck_entry(node, struct fuse_forget_link, node)->one;
            deck_push_back(&gone, node);
        }
        fc->nforgets -= n;
        spin_unlock(&fc->lock);
        while (!deck_empty(&gone)) {
            struct deck_node *node = deck_front(&gone);
            deck_remove(&gone, node);
            kfree(deck_entry(node, struct fuse_forget_link, node));
        }
        struct fuse_in_header h = { 0 };
        h.unique = 0;
        int64_t r, total;
        if (fc->minor >= 16) {
            struct fuse_batch_forget_in bi = { n, 0 };
            h.opcode = FUSE_BATCH_FORGET;
            total = (int64_t)(sizeof h + sizeof bi + n * sizeof *list);
            h.len = (uint32_t)total;
            r = copy_to(buf, &h, sizeof h, user);
            if (!r) r = copy_to((uint8_t *)buf + sizeof h, &bi, sizeof bi, user);
            if (!r) r = copy_to((uint8_t *)buf + sizeof h + sizeof bi, list, n * sizeof *list, user);
        } else {
            struct fuse_forget_in fi = { list[0].nlookup };
            h.opcode = FUSE_FORGET;
            h.nodeid = list[0].nodeid;
            total = (int64_t)(sizeof h + sizeof fi);
            h.len = (uint32_t)total;
            r = copy_to(buf, &h, sizeof h, user);
            if (!r) r = copy_to((uint8_t *)buf + sizeof h, &fi, sizeof fi, user);
        }
        kfree(list);
        return r ? r : total;
    }

    struct fuse_req *req = deck_entry(deck_front(&fc->pending), struct fuse_req, node);
    deck_remove(&fc->pending, &req->node);
    req->state = REQ_SENT;
    deck_push_back(&fc->processing, &req->node);
    if (req->interrupted && !fc->no_interrupt && !req->intr_queued) {
        /* a signal came while it waited: the interrupt follows it */
        req->intr_queued = true;
        deck_push_back(&fc->interrupts, &req->intr_node);
    }
    __atomic_add_fetch(&req->refs, 1, __ATOMIC_RELAXED);    /* ours, while copying */
    spin_unlock(&fc->lock);

    int64_t r = 0;
    uint64_t size = req->ih.len;
    if (size > len) r = -EIO;
    if (!r) r = copy_to(buf, &req->ih, sizeof req->ih, user);
    if (!r && req->in_len) r = copy_to((uint8_t *)buf + sizeof req->ih, req->in, req->in_len, user);
    if (r) {
        /* The daemon could not take it: the request fails. */
        bool end = false;
        spin_lock(&fc->lock);
        if (req->state == REQ_SENT && deck_node_linked(&req->node)) {
            deck_remove(&fc->processing, &req->node);
            if (req->intr_queued) { deck_remove(&fc->interrupts, &req->intr_node); req->intr_queued = false; }
            req->error = -EIO;
            __atomic_store_n(&req->state, REQ_DONE, __ATOMIC_RELEASE);
            end = true;
        }
        spin_unlock(&fc->lock);
        if (end) req_end(req);
        fuse_req_put(req);
        return r;
    }
    fuse_req_put(req);
    return (int64_t)size;
}

static int64_t dev_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct fuse_conn *fc = f->priv;
    if (!fc) return -EPERM;
    struct fuse_out_header oh;
    if (len < sizeof oh) return -EINVAL;
    if (vfs_copy_in(&oh, buf, sizeof oh, user)) return -EFAULT;
    if (oh.len != len) return -EINVAL;
    uint32_t plen = (uint32_t)(len - sizeof oh);
    const uint8_t *payload = (const uint8_t *)buf + sizeof oh;

    if (oh.unique == 0) {
        /* a notification: oh.error is its code */
        if (plen > 65536) return -EINVAL;
        void *k = plen ? kmalloc(plen) : NULL;
        if (plen && !k) return -ENOMEM;
        int r = plen && vfs_copy_in(k, payload, plen, user) ? -EFAULT : 0;
        if (!r) r = fuse_notify(fc, oh.error, k, plen);
        kfree(k);
        return r ? r : (int64_t)len;
    }
    if (oh.error > 0 || oh.error < -1000) return -EINVAL;
    if (oh.error && plen) return -EINVAL;

    spin_lock(&fc->lock);
    if (!fc->connected) { spin_unlock(&fc->lock); return -ENOENT; }
    struct fuse_req *req = NULL;
    uint64_t want = oh.unique & ~1ULL;
    struct deck_node *p, *t;
    deck_for_each(p, t, &fc->processing) {
        struct fuse_req *r = deck_entry(p, struct fuse_req, node);
        if (r->ih.unique == want) { req = r; break; }
    }
    if (!req) { spin_unlock(&fc->lock); return -ENOENT; }   /* answered already, or abandoned and aborted */
    if (oh.unique & 1) {
        /* the answer to an INTERRUPT: EAGAIN asks for it again later,
         * ENOSYS says the daemon does not do interrupts */
        if (oh.error == -EAGAIN && !req->intr_queued && req->state == REQ_SENT) {
            req->intr_queued = true;
            deck_push_back(&fc->interrupts, &req->intr_node);
        } else if (oh.error == -ENOSYS) {
            fc->no_interrupt = true;
        }
        spin_unlock(&fc->lock);
        if (oh.error == -EAGAIN) wake_up(&fc->readers);
        return (int64_t)len;
    }
    deck_remove(&fc->processing, &req->node);
    if (req->intr_queued) { deck_remove(&fc->interrupts, &req->intr_node); req->intr_queued = false; }
    req->state = REQ_ANSWERING;     /* the queue's reference is ours now */
    spin_unlock(&fc->lock);

    int64_t ret = (int64_t)len;
    if (oh.error) {
        /* Errors past what a program may see (restart codes) become EIO. */
        req->error = oh.error < -511 ? -EIO : oh.error;
    } else if (plen > req->out_cap) {
        req->error = -EIO;
        ret = -EINVAL;
    } else if (plen && vfs_copy_in(req->out, payload, plen, user)) {
        req->error = -EIO;
        ret = -EFAULT;
    } else {
        req->out_len = plen;
    }
    __atomic_store_n(&req->state, REQ_DONE, __ATOMIC_RELEASE);
    req_end(req);
    return ret;
}

static uint32_t dev_poll(struct file *f, struct poll_table *pt)
{
    struct fuse_conn *fc = f->priv;
    if (!fc) return POLLERR;
    poll_wait(pt, &fc->readers);
    uint32_t m = POLLOUT | POLLWRNORM;
    spin_lock(&fc->lock);
    if (!fc->connected) m |= POLLERR;
    else if (has_work(fc)) m |= POLLIN | POLLRDNORM;
    spin_unlock(&fc->lock);
    return m;
}

static int64_t dev_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    if (cmd != FUSE_DEV_IOC_CLONE) return -ENOTTY;
    uint32_t oldfd;
    if (copy_from_user(&oldfd, (const void *)arg, sizeof oldfd)) return -EFAULT;
    struct file *old = fd_get((int)oldfd);
    if (!old) return -EBADF;
    int r = 0;
    struct fuse_conn *fc = old->fops == &fuse_dev_fops ? old->priv : NULL;
    void *expect = NULL;
    if (!fc) r = -EINVAL;
    else if (!__atomic_compare_exchange_n(&f->priv, &expect, fc, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        r = -EINVAL;
    if (r == 0) {
        fuse_conn_get(fc);
        spin_lock(&fc->lock);
        fc->devs++;
        spin_unlock(&fc->lock);
    }
    file_put(old);
    return r;
}

static const struct file_ops fuse_dev_fops = {
    .open = dev_open,
    .release = dev_release,
    .read = dev_read,
    .write = dev_write,
    .poll = dev_poll,
    .ioctl = dev_ioctl,
    .message_writes = true,
};

void fuse_dev_register(void)
{
    chrdev_register(MISC_MAJOR, "misc", &fuse_dev_fops);
    devfs_add("fuse", S_IFCHR | 0666, MKDEV(MISC_MAJOR, FUSE_MINOR));
}
