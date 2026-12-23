/*
 * sys_inotify.c: inotify_init, inotify_init1, inotify_add_watch and
 * inotify_rm_watch, and the fsnotify hooks the VFS calls.
 *
 * An inotify descriptor is a queue of struct inotify_event records and
 * a set of watches ("marks"), each on one inode with an event mask and a
 * watch descriptor (wd).  The VFS reports what happens to an inode; every
 * mark on it whose mask matches queues an event.  Events about a file are
 * also reported to the marks on its directory, with the file's name, as
 * Linux does.  The rules followed are Linux's:
 *
 *   - wds count up from 1 per descriptor; adding a watch on an inode the
 *     descriptor already watches returns the same wd and replaces its
 *     mask (IN_MASK_ADD: adds to it, IN_MASK_CREATE: EEXIST)
 *   - a mark ends with IN_IGNORED: on inotify_rm_watch, after IN_ONESHOT
 *     fired, after IN_DELETE_SELF, and after IN_UNMOUNT
 *   - an event identical to the last one queued is merged with it
 *   - at 16384 queued events one IN_Q_OVERFLOW (wd -1) is queued and
 *     further events are dropped until there is room again
 *   - read() returns whole events only (EINVAL if not even one fits),
 *     blocks while the queue is empty unless O_NONBLOCK (EAGAIN)
 *   - FIONREAD gives the bytes queued; poll is readable while any are
 *
 * Locking: one spinlock (in_lock, irqsave) guards every mark list and
 * every queue.  Events are queued with it held, so no hook ever sleeps;
 * marks that end are unlinked under it and their inode references are
 * dropped after it is let go.  dentry_name_lock (vfs.c) is taken before
 * in_lock to look at a file's directory and name.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/anon.h>
#include <kernel/inotify.h>
#include <kernel/wait.h>
#include <lib/string.h>

#define IN_CLOEXEC  O_CLOEXEC
#define IN_NONBLOCK O_NONBLOCK

#define INOTIFY_MAX_EVENTS    16384     /* /proc/sys/fs/inotify/max_queued_events */
#define INOTIFY_MAX_WATCHES   524288    /* max_user_watches */
#define INOTIFY_MAX_INSTANCES 1024      /* max_user_instances */
#define WD_BUCKETS 256

#define FIONREAD 0x541B

/* Bits a watch keeps besides its events. */
#define MARK_FLAGS (IN_ONESHOT | IN_EXCL_UNLINK)
#define ALL_INOTIFY_BITS (IN_ALL_EVENTS | IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK | \
                          IN_MASK_CREATE | IN_MASK_ADD | IN_ONESHOT)

struct inotify_event_node {
    struct deck_node node;
    int32_t wd;
    uint32_t mask, cookie, len;     /* len bytes of name follow, NUL-padded */
};

static char *ev_name(struct inotify_event_node *e) { return (char *)(e + 1); }

struct inotify_group {
    struct deck events;             /* inotify_event_node, oldest first */
    uint64_t bytes;                 /* what read() would return in all */
    bool overflowed;                /* the overflow event is queued */
    struct inotify_event_node overflow;
    struct deck marks;              /* inotify_mark.gnode */
    struct inotify_mark *wd_hash[WD_BUCKETS];
    int next_wd;
    struct wait_queue wq;
};

struct inotify_mark {
    struct inotify_group *g;
    struct inode *inode;            /* a reference */
    int wd;
    uint32_t mask;                  /* events, IN_ONESHOT, IN_EXCL_UNLINK */
    struct inotify_mark *inode_next;    /* the inode's marks */
    struct inotify_mark *wd_next;       /* the group's hash chain */
    struct deck_node gnode;             /* the group's marks, then the freeing list */
    struct deck_node anode;             /* every mark (umount looks here) */
};

int inotify_nmarks;
static int ngroups;
static spinlock_t in_lock = SPINLOCK_INIT("inotify");
static struct deck all_marks = DECK_INIT(all_marks);

/* ---- queues (in_lock held) ---- */

static void enqueue(struct inotify_group *g, struct inotify_event_node *e)
{
    deck_push_back(&g->events, &e->node);
    g->bytes += sizeof(struct linux_inotify_event) + e->len;
    wake_up(&g->wq);
}

static void queue_overflow(struct inotify_group *g)
{
    if (g->overflowed) return;
    g->overflowed = true;
    g->overflow.wd = -1;
    g->overflow.mask = IN_Q_OVERFLOW;
    g->overflow.cookie = 0;
    g->overflow.len = 0;
    enqueue(g, &g->overflow);
}

static void queue_event(struct inotify_group *g, int wd, uint32_t mask, uint32_t cookie,
                        const char *name)
{
    size_t nlen = name ? strlen(name) : 0;
    uint32_t len = nlen ? (uint32_t)ALIGN_UP(nlen + 1, sizeof(struct linux_inotify_event)) : 0;
    struct deck_node *bn = deck_back(&g->events);
    if (bn) {
        struct inotify_event_node *last = deck_entry(bn, struct inotify_event_node, node);
        if (last->wd == wd && last->mask == mask && last->cookie == cookie && last->len == len &&
            (!nlen || strcmp(ev_name(last), name) == 0))
            return;
    }
    if (deck_count(&g->events) >= INOTIFY_MAX_EVENTS) { queue_overflow(g); return; }
    struct inotify_event_node *e = kmalloc(sizeof *e + len);
    if (!e) { queue_overflow(g); return; }
    e->wd = wd;
    e->mask = mask;
    e->cookie = cookie;
    e->len = len;
    if (len) {
        memset(ev_name(e), 0, len);
        memcpy(ev_name(e), name, nlen);
    }
    enqueue(g, e);
}

static void free_event(struct inotify_group *g, struct inotify_event_node *e)
{
    if (e == &g->overflow) g->overflowed = false;
    else kfree(e);
}

/* ---- marks (in_lock held) ---- */

static struct inotify_mark **wd_slot(struct inotify_group *g, int wd)
{
    return &g->wd_hash[(uint32_t)wd % WD_BUCKETS];
}

static struct inotify_mark *mark_by_wd(struct inotify_group *g, int wd)
{
    for (struct inotify_mark *m = *wd_slot(g, wd); m; m = m->wd_next)
        if (m->wd == wd) return m;
    return NULL;
}

static struct inotify_mark *mark_on(struct inotify_group *g, struct inode *ino)
{
    for (struct inotify_mark *m = ino->inotify; m; m = m->inode_next)
        if (m->g == g) return m;
    return NULL;
}

/* Unlink a mark from everything and put it on `dead`, which the caller
 * frees with free_dead() once in_lock is let go. */
static void mark_detach(struct inotify_mark *m, struct deck *dead)
{
    for (struct inotify_mark **p = &m->inode->inotify; *p; p = &(*p)->inode_next)
        if (*p == m) { *p = m->inode_next; break; }
    for (struct inotify_mark **p = wd_slot(m->g, m->wd); *p; p = &(*p)->wd_next)
        if (*p == m) { *p = m->wd_next; break; }
    deck_remove(&m->g->marks, &m->gnode);
    deck_remove(&all_marks, &m->anode);
    __atomic_sub_fetch(&inotify_nmarks, 1, __ATOMIC_RELAXED);
    deck_push_back(dead, &m->gnode);
}

/* IN_IGNORED, then the mark goes. */
static void mark_end(struct inotify_mark *m, struct deck *dead)
{
    queue_event(m->g, m->wd, IN_IGNORED, 0, NULL);
    mark_detach(m, dead);
}

static void free_dead(struct deck *dead)
{
    struct deck_node *n;
    while ((n = deck_pop_front(dead))) {
        struct inotify_mark *m = deck_entry(n, struct inotify_mark, gnode);
        inode_put(m->inode);
        kfree(m);
    }
}

/* Queue `mask` for every mark on ino that wants it.  name is the child's
 * name for an event on a directory's entry; unlinked says that child no
 * longer has that name (IN_EXCL_UNLINK marks skip it). */
static void deliver(struct inode *ino, uint32_t mask, uint32_t cookie, const char *name,
                    bool unlinked, struct deck *dead)
{
    struct inotify_mark *next;
    for (struct inotify_mark *m = ino->inotify; m; m = next) {
        next = m->inode_next;
        uint32_t ev = mask & m->mask & IN_ALL_EVENTS;
        if (!ev) continue;
        if (unlinked && (m->mask & IN_EXCL_UNLINK)) continue;
        queue_event(m->g, m->wd, ev | (mask & IN_ISDIR), cookie, name);
        if (m->mask & IN_ONESHOT) mark_end(m, dead);
    }
}

/* ---- the hooks ---- */

void __fsnotify_inode(struct inode *ino, uint32_t mask)
{
    if (!ino || !__atomic_load_n(&ino->inotify, __ATOMIC_RELAXED)) return;
    struct deck dead = DECK_INIT(dead);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    deliver(ino, mask, 0, NULL, false, &dead);
    spin_unlock_irqrestore(&in_lock, fl);
    free_dead(&dead);
}

void __fsnotify_dir(struct inode *dir, uint32_t mask, uint32_t cookie, const char *name)
{
    if (!dir || !__atomic_load_n(&dir->inotify, __ATOMIC_RELAXED)) return;
    struct deck dead = DECK_INIT(dead);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    deliver(dir, mask, cookie, name, false, &dead);
    spin_unlock_irqrestore(&in_lock, fl);
    free_dead(&dead);
}

void __fsnotify_dentry(struct dentry *d, uint32_t mask)
{
    struct inode *ino = d->inode;
    if (!ino) return;
    if (S_ISDIR(ino->mode)) mask |= IN_ISDIR;
    struct deck dead = DECK_INIT(dead);
    /* The name lock keeps d's parent and name still (rename changes them)
     * and the parent alive: d holds a reference to it. */
    uint64_t nf = spin_lock_irqsave(&dentry_name_lock);
    struct dentry *p = d->parent;
    bool self = __atomic_load_n(&ino->inotify, __ATOMIC_RELAXED) != NULL;
    bool dir = p && p != d && p->inode && __atomic_load_n(&p->inode->inotify, __ATOMIC_RELAXED);
    if (self || dir) {
        spin_lock(&in_lock);
        if (self) deliver(ino, mask, 0, NULL, false, &dead);
        if (dir) deliver(p->inode, mask, 0, d->name, d->dead, &dead);
        spin_unlock(&in_lock);
    }
    spin_unlock_irqrestore(&dentry_name_lock, nf);
    free_dead(&dead);
}

void __fsnotify_file(struct file *f, uint32_t mask)
{
    if (f->dentry) __fsnotify_dentry(f->dentry, mask);
    else if (f->inode) __fsnotify_inode(f->inode, S_ISDIR(f->inode->mode) ? mask | IN_ISDIR : mask);
}

void __fsnotify_removed(struct inode *ino)
{
    if (!ino || !__atomic_load_n(&ino->inotify, __ATOMIC_RELAXED)) return;
    struct deck dead = DECK_INIT(dead);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    deliver(ino, IN_DELETE_SELF, 0, NULL, false, &dead);
    while (ino->inotify) mark_end(ino->inotify, &dead);
    spin_unlock_irqrestore(&in_lock, fl);
    free_dead(&dead);
}

void __fsnotify_umount(struct super *sb)
{
    struct deck dead = DECK_INIT(dead);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &all_marks) {
        struct inotify_mark *m = deck_entry(pos, struct inotify_mark, anode);
        if (m->inode->sb != sb) continue;
        queue_event(m->g, m->wd, IN_UNMOUNT, 0, NULL);
        mark_end(m, &dead);
    }
    spin_unlock_irqrestore(&in_lock, fl);
    free_dead(&dead);
}

uint32_t fsnotify_cookie(void)
{
    static uint32_t next;
    uint32_t c;
    do c = __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED); while (!c);
    return c;
}

/* ---- the descriptor ---- */

static const struct file_ops inotify_fops;

static struct inotify_group *group_of(struct file *f) { return f->priv; }

static int64_t in_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct inotify_group *g = group_of(f);
    const uint64_t hdr = sizeof(struct linux_inotify_event);
    if (len < hdr) return -EINVAL;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&in_lock);
        uint64_t avail = g->bytes;
        struct deck_node *fn = deck_front(&g->events);
        uint64_t first = fn ? hdr + deck_entry(fn, struct inotify_event_node, node)->len : 0;
        spin_unlock_irqrestore(&in_lock, fl);
        if (fn && first > len) return -EINVAL;
        if (!fn) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event_interruptible(&g->wq, !deck_empty(&g->events));
            if (r) return r;
            continue;
        }
        uint64_t want = MIN(len, avail);
        if (want > 1024 * 1024) want = MAX(first, (uint64_t)1024 * 1024);
        char *kbuf = kmalloc(want);
        if (!kbuf) return -ENOMEM;
        /* Take whole events while they fit; free them outside the lock. */
        struct deck taken = DECK_INIT(taken);
        uint64_t n = 0;
        fl = spin_lock_irqsave(&in_lock);
        struct deck_node *node;
        while ((node = deck_front(&g->events))) {
            struct inotify_event_node *e = deck_entry(node, struct inotify_event_node, node);
            uint64_t sz = hdr + e->len;
            if (n + sz > want) break;
            struct linux_inotify_event h = { e->wd, e->mask, e->cookie, e->len };
            memcpy(kbuf + n, &h, hdr);
            if (e->len) memcpy(kbuf + n + hdr, ev_name(e), e->len);
            n += sz;
            deck_remove(&g->events, node);
            g->bytes -= sz;
            if (e == &g->overflow) g->overflowed = false;
            else deck_push_back(&taken, node);
        }
        spin_unlock_irqrestore(&in_lock, fl);
        while ((node = deck_pop_front(&taken))) kfree(deck_entry(node, struct inotify_event_node, node));
        if (n == 0) { kfree(kbuf); continue; }      /* another reader got there first */
        int r = vfs_copy_out(buf, kbuf, n, user);
        kfree(kbuf);
        return r ? -EFAULT : (int64_t)n;
    }
}

static uint32_t in_poll(struct file *f, struct poll_table *pt)
{
    struct inotify_group *g = group_of(f);
    poll_wait(pt, &g->wq);
    return __atomic_load_n(&g->bytes, __ATOMIC_RELAXED) ? POLLIN | POLLRDNORM : 0;
}

static int64_t in_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    if (cmd != FIONREAD) return -ENOTTY;
    struct inotify_group *g = group_of(f);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    int v = (int)MIN(g->bytes, (uint64_t)INT32_MAX);
    spin_unlock_irqrestore(&in_lock, fl);
    return copy_to_user((void *)arg, &v, sizeof v) ? -EFAULT : 0;
}

static int in_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct inotify_group *g = group_of(f);
    if (!g) return 0;
    struct deck dead = DECK_INIT(dead);
    struct deck events = DECK_INIT(events);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    struct deck_node *n;
    while ((n = deck_front(&g->marks))) mark_detach(deck_entry(n, struct inotify_mark, gnode), &dead);
    deck_splice_back(&events, &g->events);
    ngroups--;
    spin_unlock_irqrestore(&in_lock, fl);
    free_dead(&dead);
    while ((n = deck_pop_front(&events))) free_event(g, deck_entry(n, struct inotify_event_node, node));
    kfree(g);
    return 0;
}

static const struct file_ops inotify_fops = {
    .read = in_read,
    .poll = in_poll,
    .ioctl = in_ioctl,
    .release = in_release,
};

int64_t sys_inotify_init1(int flags)
{
    if (flags & ~(IN_CLOEXEC | IN_NONBLOCK)) return -EINVAL;
    struct inotify_group *g = kzalloc(sizeof *g);
    if (!g) return -ENOMEM;
    deck_init(&g->events);
    deck_init(&g->marks);
    deck_node_init(&g->overflow.node);
    wait_queue_init(&g->wq);
    g->next_wd = 1;
    uint64_t fl = spin_lock_irqsave(&in_lock);
    bool full = ngroups >= INOTIFY_MAX_INSTANCES;
    if (!full) ngroups++;
    spin_unlock_irqrestore(&in_lock, fl);
    if (full) { kfree(g); return -EMFILE; }
    uint32_t of = O_RDONLY | (flags & IN_NONBLOCK) | (flags & IN_CLOEXEC);
    int fd = anon_fd_new("inotify", &inotify_fops, g, of, NULL);
    if (fd < 0) {
        fl = spin_lock_irqsave(&in_lock);
        ngroups--;
        spin_unlock_irqrestore(&in_lock, fl);
        kfree(g);
    }
    return fd;
}

int64_t sys_inotify_init(void) { return sys_inotify_init1(0); }

/* The inotify group behind fd (with a file reference in *fp), or -errno. */
static struct inotify_group *group_get(int fd, struct file **fp)
{
    struct file *f = fd_get(fd);
    if (!f) return ERR_PTR(-EBADF);
    if (!anon_file_is(f, &inotify_fops)) { file_put(f); return ERR_PTR(-EINVAL); }
    *fp = f;
    return group_of(f);
}

int64_t sys_inotify_add_watch(int fd, const char *upath, uint32_t mask)
{
    if (!(mask & ALL_INOTIFY_BITS)) return -EINVAL;
    if ((mask & IN_MASK_ADD) && (mask & IN_MASK_CREATE)) return -EINVAL;
    struct file *f;
    struct inotify_group *g = group_get(fd, &f);
    if (IS_ERR(g)) return PTR_ERR(g);
    char *path = user_path_alloc(upath, false);
    if (IS_ERR_VALUE(path)) { file_put(f); return PTR_ERR(path); }
    int lf = (mask & IN_DONT_FOLLOW) ? 0 : LOOKUP_FOLLOW;
    if (mask & IN_ONLYDIR) lf |= LOOKUP_DIRECTORY;
    struct dentry *d;
    int r = vfs_lookup(path, lf, &d);
    kfree(path);
    if (r) { file_put(f); return r; }
    struct inode *ino = inode_get(d->inode);
    dput(d);
    if ((mask & IN_ONLYDIR) && !S_ISDIR(ino->mode)) { inode_put(ino); file_put(f); return -ENOTDIR; }

    uint32_t want = mask & (IN_ALL_EVENTS | MARK_FLAGS);
    struct inotify_mark *nm = kzalloc(sizeof *nm);
    if (!nm) { inode_put(ino); file_put(f); return -ENOMEM; }
    int64_t ret;
    uint64_t fl = spin_lock_irqsave(&in_lock);
    struct inotify_mark *m = mark_on(g, ino);
    if (m) {
        if (mask & IN_MASK_CREATE) ret = -EEXIST;
        else {
            m->mask = (mask & IN_MASK_ADD) ? m->mask | want : want;
            ret = m->wd;
        }
    } else if (__atomic_load_n(&inotify_nmarks, __ATOMIC_RELAXED) >= INOTIFY_MAX_WATCHES) {
        ret = -ENOSPC;
    } else {
        /* The next free wd, counting up as Linux's cyclic allocator does. */
        int wd = g->next_wd;
        while (mark_by_wd(g, wd)) wd = wd == INT32_MAX ? 1 : wd + 1;
        g->next_wd = wd == INT32_MAX ? 1 : wd + 1;
        nm->g = g;
        nm->inode = ino;
        nm->wd = wd;
        nm->mask = want;
        deck_node_init(&nm->gnode);
        deck_node_init(&nm->anode);
        deck_push_back(&g->marks, &nm->gnode);
        deck_push_back(&all_marks, &nm->anode);
        struct inotify_mark **slot = wd_slot(g, wd);
        nm->wd_next = *slot;
        *slot = nm;
        nm->inode_next = ino->inotify;
        __atomic_store_n(&ino->inotify, nm, __ATOMIC_RELEASE);
        __atomic_add_fetch(&inotify_nmarks, 1, __ATOMIC_RELAXED);
        ret = wd;
        nm = NULL;
        ino = NULL;                     /* the mark has the reference now */
    }
    spin_unlock_irqrestore(&in_lock, fl);
    kfree(nm);
    if (ino) inode_put(ino);
    file_put(f);
    return ret;
}

int64_t sys_inotify_rm_watch(int fd, int wd)
{
    struct file *f;
    struct inotify_group *g = group_get(fd, &f);
    if (IS_ERR(g)) return PTR_ERR(g);
    struct deck dead = DECK_INIT(dead);
    uint64_t fl = spin_lock_irqsave(&in_lock);
    struct inotify_mark *m = mark_by_wd(g, wd);
    if (m) mark_end(m, &dead);
    spin_unlock_irqrestore(&in_lock, fl);
    free_dead(&dead);
    file_put(f);
    return m ? 0 : -EINVAL;
}

/* For /proc/sys/fs/inotify. */
void inotify_limits(uint32_t *events, uint32_t *watches, uint32_t *instances)
{
    *events = INOTIFY_MAX_EVENTS;
    *watches = INOTIFY_MAX_WATCHES;
    *instances = INOTIFY_MAX_INSTANCES;
}
