/*
 * unix.c: AF_UNIX sockets, local to this machine.
 *
 * Three types, as on Linux:
 *   SOCK_STREAM     a byte stream between two connected sockets
 *   SOCK_SEQPACKET  connected, but message boundaries are kept
 *   SOCK_DGRAM      messages, to a bound address or a connected peer
 *
 * Addresses: a path in the file system (bind makes a socket node there,
 * and the node, not its name, is what connect finds), an abstract name
 * (sun_path starting with a NUL byte; nothing in the file system), or
 * none.  bind with only the family autobinds to a fresh abstract name.
 *
 * Control messages: SCM_RIGHTS passes open files (up to 253 per message),
 * SCM_CREDENTIALS passes the sender's pid, uid and gid (checked; filled in
 * by the kernel when the receiver asked with SO_PASSCRED).  SO_PEERCRED
 * gives the credentials of the peer as they were at connect or listen.
 *
 * Each socket's received data is a deck of messages: for a stream, chunks
 * of bytes that a read may run across (stopping before a chunk that
 * carries files, as Linux does); for the others, whole records.  A sender
 * blocks while the receiver's queue is full.  One mutex covers all of it.
 *
 * Not here: garbage collection of sockets that are only reachable through
 * files in flight (a socket sent over itself and then closed stays until
 * the message is read or the receiver goes away).
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/net.h>
#include <kernel/proc.h>
#include <kernel/random.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>
#include "../fs/proc/procfs.h"

#define STREAM_QMAX   212992u       /* bytes queued at a stream receiver */
#define DGRAM_QLEN    512           /* messages queued at a datagram receiver */
#define DGRAM_MAX     212992u       /* the largest datagram */
#define CHUNK_MAX     16384u
#define SCM_MAX_FD    253

enum { US_UNCONN, US_LISTEN, US_CONNECTED, US_CLOSED };

struct unix_sock {
    struct socket *sock;            /* NULL for a connection not yet accepted, or after close */
    int type;
    int state;
    int refs;
    struct unix_sock *peer;         /* holds a reference */
    /* the bound address */
    struct sockaddr_un_k addr;
    int addrlen;                    /* 0: unbound */
    struct dentry *path;            /* the node bound to (a reference), for a path */
    struct inode *ino;
    /* received */
    struct deck rcvq;
    uint32_t rcv_bytes;
    bool rcv_shut;                  /* nothing more will arrive (peer shut or closed) */
    bool snd_shut;                  /* shutdown(SHUT_WR) or SHUT_RDWR */
    bool rd_shut;                   /* shutdown(SHUT_RD) */
    struct wait_queue wq;           /* readers, writers to us, acceptors, connectors */
    /* listening */
    struct deck acceptq;
    int backlog;
    struct unix_sock *listener;     /* not yet accepted: who will accept us */
    struct deck_node aq_node;
    /* credentials */
    struct ucred_k cred;            /* ours, at connect/listen/socketpair */
    struct ucred_k peercred;
    bool has_peercred;
    int err;
    struct deck_node node;          /* all sockets, for lookup and /proc/net/unix */
    uint64_t inode_no;
    struct net_ns *netns;           /* abstract names are its network namespace's (a reference) */
};

struct umsg {
    struct deck_node node;
    uint32_t len, off;
    struct sockaddr_un_k from;
    int fromlen;
    struct file **fds;
    int nfds;
    bool has_cred;
    struct ucred_k cred;
    uint8_t data[];
};

static struct mutex unix_lock = MUTEX_INIT(unix_lock);
static struct deck unix_socks = DECK_INIT(unix_socks);
static uint64_t next_ino = 1000;

static struct unix_sock *usk(struct socket *s) { return s->sk; }
static struct unix_sock *us_of(struct deck_node *n)
{
    return (struct unix_sock *)((char *)n - __builtin_offsetof(struct unix_sock, node));
}
static struct unix_sock *us_of_aq(struct deck_node *n)
{
    return (struct unix_sock *)((char *)n - __builtin_offsetof(struct unix_sock, aq_node));
}
static struct umsg *um_of(struct deck_node *n)
{
    return n ? (struct umsg *)((char *)n - __builtin_offsetof(struct umsg, node)) : NULL;
}

static void current_cred(struct ucred_k *c)
{
    c->pid = (int32_t)current->tgid;
    c->uid = current->group ? current->group->cred.euid : 0;
    c->gid = current->group ? current->group->cred.egid : 0;
}

static struct unix_sock *us_alloc(int type)
{
    struct unix_sock *u = kzalloc(sizeof *u);
    if (!u) return NULL;
    u->type = type;
    u->refs = 1;
    u->state = US_UNCONN;
    deck_init(&u->rcvq);
    deck_init(&u->acceptq);
    deck_node_init(&u->aq_node);
    wait_queue_init(&u->wq);
    u->inode_no = next_ino++;
    u->netns = net_current();
    netns_sock_get(u->netns);
    deck_push_back(&unix_socks, &u->node);
    return u;
}

static void umsg_free(struct umsg *m)
{
    for (int i = 0; i < m->nfds; i++)
        if (m->fds[i]) file_put(m->fds[i]);
    kfree(m->fds);
    kfree(m);
}

/* Drop a reference; the last frees.  Called with unix_lock held.  Files
 * in the queue are put after the lock is dropped by the caller's caller
 * only in the sense that file_put may re-enter unix_release: so the queue
 * is moved out first and purged without the lock. */
static void us_put(struct unix_sock *u, struct deck *graveyard)
{
    if (--u->refs) return;
    deck_remove(&unix_socks, &u->node);
    deck_splice_back(graveyard, &u->rcvq);
    if (u->path) dput(u->path);
    netns_sock_put(u->netns);
    kfree(u);
}

static void bury(struct deck *graveyard)
{
    struct umsg *m;
    while ((m = um_of(deck_pop_front(graveyard)))) umsg_free(m);
}

/* ---- addresses ---- */

/* Parse a sockaddr_un: abstract (name in *abs, *len) or a path (in path). */
static int addr_parse(const void *addr, int len, char *path, bool *abstract, int *namelen)
{
    const struct sockaddr_un_k *sa = addr;
    if (len < 2 || len > (int)sizeof *sa) return -EINVAL;
    if (sa->sun_family != AF_UNIX) return -EINVAL;
    int n = len - 2;
    if (n > 0 && sa->sun_path[0] == 0) {
        *abstract = true;
        *namelen = n;
        return 0;
    }
    *abstract = false;
    int l = 0;
    while (l < n && sa->sun_path[l]) l++;
    if (l == 0) return n == 0 ? -EINVAL : -ENOENT;
    memcpy(path, sa->sun_path, (size_t)l);
    path[l] = 0;
    *namelen = l;
    return 0;
}

/* The socket bound to an abstract name in network namespace ns (as on
 * Linux, a sandbox with a network of its own sees none of the abstract
 * names outside: X's, D-Bus's). */
static struct unix_sock *find_abstract(struct net_ns *ns, const struct sockaddr_un_k *sa, int len, int type)
{
    for (struct deck_node *n = unix_socks.head.next; n != &unix_socks.head; n = n->next) {
        struct unix_sock *u = us_of(n);
        if (u->netns == ns && u->addrlen == len && !u->path && u->type == type && u->state != US_CLOSED &&
            !memcmp(u->addr.sun_path, sa->sun_path, (size_t)(len - 2)))
            return u;
    }
    return NULL;
}

static struct unix_sock *find_ino(struct inode *ino, int type, bool *wrong_type)
{
    for (struct deck_node *n = unix_socks.head.next; n != &unix_socks.head; n = n->next) {
        struct unix_sock *u = us_of(n);
        if (u->ino == ino && u->state != US_CLOSED) {
            if (u->type != type) {
                *wrong_type = true;
                continue;
            }
            return u;
        }
    }
    return NULL;
}

/* The socket bound at an address; -ECONNREFUSED, -ENOENT, -EPROTOTYPE. */
static int lookup_addr(struct net_ns *ns, const void *addr, int len, int type, struct unix_sock **out)
{
    char path[UNIX_PATH_MAX + 1];
    bool abstract;
    int nl;
    int r = addr_parse(addr, len, path, &abstract, &nl);
    if (r) return r;
    if (abstract) {
        struct unix_sock *u = find_abstract(ns, addr, len, type);
        if (!u) return -ECONNREFUSED;
        *out = u;
        return 0;
    }
    /* The lookup may sleep on the file system; drop our lock for it. */
    mutex_unlock(&unix_lock);
    struct dentry *d;
    r = vfs_lookup(path, LOOKUP_FOLLOW, &d);
    mutex_lock(&unix_lock);
    if (r) return r;
    struct inode *ino = d->inode;
    if (!ino || !S_ISSOCK(ino->mode)) {
        dput(d);
        return -ECONNREFUSED;
    }
    /* Connecting is writing to the socket file (Linux). */
    if (inode_permission(ino, MAY_WRITE)) {
        dput(d);
        return -EACCES;
    }
    bool wrong = false;
    struct unix_sock *u = find_ino(ino, type, &wrong);
    dput(d);
    if (!u) return wrong ? -EPROTOTYPE : -ECONNREFUSED;
    *out = u;
    return 0;
}

static int unix_autobind(struct unix_sock *u)
{
    for (int tries = 0; tries < 1000; tries++) {
        struct sockaddr_un_k sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        snprintf(sa.sun_path + 1, 6, "%05x", (unsigned)(get_random_u64() & 0xFFFFF));
        int len = 2 + 6;
        if (find_abstract(u->netns, &sa, len, u->type)) continue;
        u->addr = sa;
        u->addrlen = len;
        return 0;
    }
    return -EADDRINUSE;
}

static int unix_bind(struct socket *s, const void *addr, int len)
{
    struct unix_sock *u = usk(s);
    if (len == 2 && ((const struct sockaddr_un_k *)addr)->sun_family == AF_UNIX) {
        mutex_lock(&unix_lock);
        int r = u->addrlen ? -EINVAL : unix_autobind(u);
        mutex_unlock(&unix_lock);
        return r;
    }
    char path[UNIX_PATH_MAX + 1];
    bool abstract;
    int nl;
    int r = addr_parse(addr, len, path, &abstract, &nl);
    if (r) return r == -ENOENT ? -EINVAL : r;
    if (u->addrlen) return -EINVAL;
    if (abstract) {
        mutex_lock(&unix_lock);
        if (u->addrlen) r = -EINVAL;
        else if (find_abstract(u->netns, addr, len, u->type)) r = -EADDRINUSE;
        else {
            memcpy(&u->addr, addr, (size_t)len);
            u->addrlen = len;
        }
        mutex_unlock(&unix_lock);
        return r;
    }
    /* A path: make the node (EADDRINUSE if anything is there). */
    r = vfs_mknod_at(NULL, path, S_IFSOCK | 0777, 0);
    if (r == -EEXIST) return -EADDRINUSE;
    if (r) return r;
    struct dentry *d;
    r = vfs_lookup(path, 0, &d);
    if (r) return r;
    mutex_lock(&unix_lock);
    if (u->addrlen) {
        mutex_unlock(&unix_lock);
        dput(d);
        return -EINVAL;
    }
    u->path = d;
    u->ino = d->inode;
    memset(&u->addr, 0, sizeof u->addr);
    u->addr.sun_family = AF_UNIX;
    memcpy(u->addr.sun_path, path, (size_t)nl);
    u->addrlen = 2 + nl + 1;
    mutex_unlock(&unix_lock);
    return 0;
}

static int unix_getname(struct socket *s, void *addr, int *len, bool peer)
{
    struct unix_sock *u = usk(s);
    mutex_lock(&unix_lock);
    struct unix_sock *w = u;
    if (peer) {
        if (u->state != US_CONNECTED || !u->peer) {
            mutex_unlock(&unix_lock);
            return -ENOTCONN;
        }
        w = u->peer;
    }
    if (w->addrlen) {
        memcpy(addr, &w->addr, (size_t)w->addrlen);
        *len = w->addrlen;
    } else {
        struct sockaddr_un_k *sa = addr;
        sa->sun_family = AF_UNIX;
        *len = 2;
    }
    mutex_unlock(&unix_lock);
    return 0;
}

/* ---- connecting ---- */

static void link_peers(struct unix_sock *a, struct unix_sock *b)
{
    a->peer = b;
    b->refs++;
    b->peer = a;
    a->refs++;
    a->state = b->state = US_CONNECTED;
}

int unix_socketpair(struct socket *sa, struct socket *sb)
{
    struct unix_sock *a = usk(sa), *b = usk(sb);
    if (a->type == SOCK_DGRAM) {
        mutex_lock(&unix_lock);
        a->peer = b;
        b->refs++;
        b->peer = a;
        a->refs++;
        a->state = b->state = US_CONNECTED;
    } else {
        mutex_lock(&unix_lock);
        link_peers(a, b);
    }
    current_cred(&a->cred);
    b->cred = a->cred;
    a->peercred = b->peercred = a->cred;
    a->has_peercred = b->has_peercred = true;
    mutex_unlock(&unix_lock);
    return 0;
}

static int unix_listen(struct socket *s, int backlog)
{
    struct unix_sock *u = usk(s);
    if (u->type == SOCK_DGRAM) return -EOPNOTSUPP;
    mutex_lock(&unix_lock);
    int r = 0;
    if (!u->addrlen) r = -EINVAL;
    else if (u->state != US_UNCONN && u->state != US_LISTEN) r = -EINVAL;
    else {
        if (backlog < 0) backlog = 0;
        if (backlog > 4096) backlog = 4096;
        u->backlog = backlog;
        if (u->state != US_LISTEN) current_cred(&u->cred);
        u->state = US_LISTEN;
    }
    mutex_unlock(&unix_lock);
    return r;
}

static void drop_peer(struct unix_sock *u, struct deck *g)
{
    struct unix_sock *p = u->peer;
    if (!p) return;
    u->peer = NULL;
    us_put(p, g);
}

static int dgram_connect(struct unix_sock *u, const void *addr, int len)
{
    struct deck g = DECK_INIT(g);
    mutex_lock(&unix_lock);
    int r = 0;
    if (len >= 2 && ((const struct sockaddr_un_k *)addr)->sun_family == AF_UNSPEC) {
        drop_peer(u, &g);
        u->state = US_UNCONN;
        goto out;
    }
    struct unix_sock *t;
    if ((r = lookup_addr(u->netns, addr, len, SOCK_DGRAM, &t))) goto out;
    drop_peer(u, &g);
    u->peer = t;
    t->refs++;
    u->state = US_CONNECTED;
    current_cred(&u->cred);
out:
    mutex_unlock(&unix_lock);
    bury(&g);
    return r;
}

static int unix_connect(struct socket *s, const void *addr, int len, bool nonblock)
{
    struct unix_sock *u = usk(s);
    if (u->type == SOCK_DGRAM) return dgram_connect(u, addr, len);
    mutex_lock(&unix_lock);
    int r;
    for (;;) {
        if (u->state == US_CONNECTED) { r = -EISCONN; break; }
        if (u->state != US_UNCONN) { r = -EINVAL; break; }
        struct unix_sock *l;
        if ((r = lookup_addr(u->netns, addr, len, u->type, &l))) break;
        if (u->state != US_UNCONN) continue;    /* raced while unlocked */
        if (l->state != US_LISTEN) { r = -ECONNREFUSED; break; }
        if ((int)deck_count(&l->acceptq) > l->backlog) {
            if (nonblock) { r = -EAGAIN; break; }
            l->refs++;
            mutex_unlock(&unix_lock);
            uint64_t tmo = s->sndtimeo_ms;
            int w = 0;
            if (!tmo) w = wait_event_interruptible(&l->wq, (int)deck_count(&l->acceptq) <= l->backlog || l->state != US_LISTEN);
            else {
                int64_t left = wait_event_timeout(&l->wq, (int)deck_count(&l->acceptq) <= l->backlog || l->state != US_LISTEN,
                                                  sock_timeout_ticks(tmo));
                w = left > 0 ? 0 : left == 0 ? -EAGAIN : -EINTR;
            }
            mutex_lock(&unix_lock);
            struct deck g = DECK_INIT(g);
            us_put(l, &g);
            if (!deck_empty(&g)) {
                mutex_unlock(&unix_lock);
                bury(&g);
                mutex_lock(&unix_lock);
            }
            if (w) { r = w; break; }
            continue;
        }
        /* The server's end, waiting in the listener's queue to be accepted. */
        struct unix_sock *e = us_alloc(u->type);
        if (!e) { r = -ENOMEM; break; }
        e->addr = l->addr;
        e->addrlen = l->addrlen;
        if (l->path) {                  /* getsockname on the accepted socket gives the path */
            e->path = NULL;
            e->ino = NULL;
        }
        e->listener = l;
        l->refs++;
        current_cred(&u->cred);
        e->cred = l->cred;
        e->peercred = u->cred;
        e->has_peercred = true;
        u->peercred = l->cred;
        u->has_peercred = true;
        link_peers(u, e);
        deck_push_back(&l->acceptq, &e->aq_node);
        e->refs++;                      /* the accept queue's */
        wake_up(&l->wq);
        r = 0;
        break;
    }
    mutex_unlock(&unix_lock);
    return r;
}

extern const struct proto_ops unix_stream_ops, unix_dgram_ops;

static int unix_accept(struct socket *s, struct socket *ns, bool nonblock)
{
    struct unix_sock *u = usk(s);
    if (u->type == SOCK_DGRAM) return -EOPNOTSUPP;
    for (;;) {
        mutex_lock(&unix_lock);
        if (u->state != US_LISTEN) {
            mutex_unlock(&unix_lock);
            return -EINVAL;
        }
        struct deck_node *n = deck_pop_front(&u->acceptq);
        if (n) {
            struct unix_sock *e = us_of_aq(n);
            struct deck g = DECK_INIT(g);
            e->listener = NULL;
            us_put(u, &g);              /* the embryo's reference to us */
            e->refs--;                  /* the accept queue's; the socket's takes over */
            e->sock = ns;
            ns->sk = e;
            ns->ops = &unix_stream_ops;
            ns->type = e->type;
            wake_up(&u->wq);            /* room for a waiting connect */
            mutex_unlock(&unix_lock);
            bury(&g);
            return 0;
        }
        mutex_unlock(&unix_lock);
        if (nonblock) return -EAGAIN;
        int r;
        if (!s->rcvtimeo_ms) r = wait_event_interruptible(&u->wq, !deck_empty(&u->acceptq) || u->state != US_LISTEN);
        else {
            int64_t left = wait_event_timeout(&u->wq, !deck_empty(&u->acceptq) || u->state != US_LISTEN,
                                              sock_timeout_ticks(s->rcvtimeo_ms));
            r = left > 0 ? 0 : left == 0 ? -EAGAIN : -EINTR;
        }
        if (r) return r;
    }
}

/* ---- control messages ---- */

struct cmsghdr_k {
    uint64_t len;
    int32_t level, type;
};
#define CMSG_ALIGN(n) (((n) + 7) & ~(uint64_t)7)
#define CMSG_HDR      sizeof(struct cmsghdr_k)

static int parse_control(struct kmsg *m, struct umsg *um, struct ucred_k *cred, bool *has_cred)
{
    uint64_t off = 0;
    *has_cred = false;
    while (off + CMSG_HDR <= m->controllen) {
        struct cmsghdr_k h;
        memcpy(&h, m->control + off, sizeof h);
        if (h.len < CMSG_HDR || off + h.len > m->controllen) return -EINVAL;
        const uint8_t *data = m->control + off + CMSG_HDR;
        uint64_t dlen = h.len - CMSG_HDR;
        if (h.level != SOL_SOCKET) return -EINVAL;
        if (h.type == SCM_RIGHTS) {
            int n = (int)(dlen / sizeof(int));
            if (n == 0) { off += CMSG_ALIGN(h.len); continue; }
            if (um->nfds + n > SCM_MAX_FD) return -EINVAL;
            struct file **nf = krealloc(um->fds, (size_t)(um->nfds + n) * sizeof *nf);
            if (!nf) return -ENOMEM;
            um->fds = nf;
            for (int i = 0; i < n; i++) {
                int fd;
                memcpy(&fd, data + (size_t)i * sizeof(int), sizeof fd);
                struct file *f = fd_get(fd);
                if (!f) return -EBADF;
                um->fds[um->nfds++] = f;
            }
        } else if (h.type == SCM_CREDENTIALS) {
            if (dlen < sizeof(struct ucred_k)) return -EINVAL;
            struct ucred_k c, me;
            memcpy(&c, data, sizeof c);
            current_cred(&me);
            bool root = me.uid == 0;
            if (!root && (c.pid != me.pid || c.uid != me.uid || c.gid != me.gid)) return -EPERM;
            *cred = c;
            *has_cred = true;
        } else {
            return -EINVAL;
        }
        off += CMSG_ALIGN(h.len);
    }
    return 0;
}

/* Put control messages for a received message; returns 0 and sets
 * MSG_CTRUNC where they did not fit (files that do not fit are closed). */
static void give_control(struct kmsg *m, struct umsg *um, bool passcred)
{
    uint64_t room = m->control ? m->controllen : 0, used = 0;
    if (passcred && um->has_cred) {
        uint64_t need = CMSG_HDR + sizeof(struct ucred_k);
        if (used + need <= room) {
            struct cmsghdr_k h = { need, SOL_SOCKET, SCM_CREDENTIALS };
            memcpy(m->control + used, &h, sizeof h);
            memcpy(m->control + used + CMSG_HDR, &um->cred, sizeof um->cred);
            used += CMSG_ALIGN(need);
        } else {
            m->flags_out |= MSG_CTRUNC;
        }
    }
    if (um->nfds) {
        int fit = 0;
        if (used + CMSG_HDR < room) fit = (int)((room - used - CMSG_HDR) / sizeof(int));
        if (fit > um->nfds) fit = um->nfds;
        int got = 0;
        int fds[SCM_MAX_FD];
        for (int i = 0; i < fit; i++) {
            int fd = fd_install(current->files, um->fds[i], 0, m->cloexec);
            if (fd < 0) break;
            um->fds[i] = NULL;          /* the descriptor holds it now */
            fds[got++] = fd;
        }
        if (got < um->nfds) m->flags_out |= MSG_CTRUNC;
        if (got) {
            uint64_t len = CMSG_HDR + (uint64_t)got * sizeof(int);
            struct cmsghdr_k h = { len, SOL_SOCKET, SCM_RIGHTS };
            memcpy(m->control + used, &h, sizeof h);
            memcpy(m->control + used + CMSG_HDR, fds, (size_t)got * sizeof(int));
            used += CMSG_ALIGN(len);
            if (used > room) used = room;
        }
        /* the rest (didn't fit) are closed when the message is freed */
    }
    m->controllen = used;
}

/* ---- sending ---- */

static struct umsg *umsg_new(uint32_t len)
{
    struct umsg *m = kmalloc(sizeof *m + len);
    if (!m) return NULL;
    memset(m, 0, sizeof *m);
    deck_node_init(&m->node);
    m->len = len;
    return m;
}

static bool stream_room(struct unix_sock *p) { return p->rcv_bytes < STREAM_QMAX; }

static int64_t unix_wait(struct socket *s, struct unix_sock *on, bool nonblock, uint64_t tmo, bool rd)
{
    (void)rd;
    if (nonblock) return -EAGAIN;
    /* Wake on any change to `on` (shutdown(SHUT_RD) of it by another thread
     * too: Firefox stops its sandbox reporter so); the caller re-checks under
     * the lock. */
    uint64_t gen_bytes = on->rcv_bytes;
    size_t gen_count = deck_count(&on->rcvq);
    bool gen_shut = on->rcv_shut, gen_rd_shut = on->rd_shut, gen_closed = on->state == US_CLOSED;
    struct unix_sock *gen_peer = on->peer;
    mutex_unlock(&unix_lock);
#define CHANGED (on->rcv_bytes != gen_bytes || deck_count(&on->rcvq) != gen_count || \
                 on->rcv_shut != gen_shut || on->rd_shut != gen_rd_shut || (on->state == US_CLOSED) != gen_closed || \
                 on->peer != gen_peer)
    int64_t r;
    if (!tmo) r = wait_event_interruptible(&on->wq, CHANGED);
    else {
        int64_t left = wait_event_timeout(&on->wq, CHANGED, sock_timeout_ticks(tmo));
        r = left > 0 ? 0 : left == 0 ? -EAGAIN : -EINTR;
    }
#undef CHANGED
    mutex_lock(&unix_lock);
    (void)s;
    return r;
}

static int64_t stream_send(struct socket *s, struct unix_sock *u, struct kmsg *m, int flags, bool nonblock)
{
    struct umsg *ctl = umsg_new(0);
    if (!ctl) return -ENOMEM;
    struct ucred_k cred;
    bool has_cred = false;
    int64_t r = 0;
    if (m->controllen && (r = parse_control(m, ctl, &cred, &has_cred))) {
        umsg_free(ctl);
        return r;
    }
    uint64_t done = 0;
    mutex_lock(&unix_lock);
    for (;;) {
        struct unix_sock *p = u->peer;
        if (u->snd_shut || u->state != US_CONNECTED || !p || p->state == US_CLOSED || p->rd_shut) {
            if (!done) r = u->state == US_CONNECTED || u->snd_shut || (p && p->state == US_CLOSED) ? -EPIPE : -ENOTCONN;
            break;
        }
        if (done == m->total && (done || !ctl->nfds) && done) break;
        if (!stream_room(p)) {
            p->refs++;
            r = unix_wait(s, p, nonblock, s->sndtimeo_ms, false);
            struct deck g = DECK_INIT(g);
            us_put(p, &g);
            if (!deck_empty(&g)) { mutex_unlock(&unix_lock); bury(&g); mutex_lock(&unix_lock); }
            if (r) {
                if (done) r = 0;
                break;
            }
            continue;
        }
        uint64_t want = m->total - done;
        uint32_t room = STREAM_QMAX - p->rcv_bytes;
        uint32_t n = (uint32_t)(want < room ? want : room);
        if (n > CHUNK_MAX) n = CHUNK_MAX;
        struct umsg *um = umsg_new(n);
        if (!um) { if (!done) r = -ENOMEM; break; }
        /* Copying from user memory may fault in pages: do it unlocked. */
        p->refs++;
        mutex_unlock(&unix_lock);
        int64_t c = n ? kmsg_copy_from(m, um->data, n) : 0;
        mutex_lock(&unix_lock);
        struct deck g = DECK_INIT(g);
        bool alive = p == u->peer && p->state != US_CLOSED;
        us_put(p, &g);
        if (c < 0 || (uint32_t)c != n || !alive) {
            umsg_free(um);
            if (!deck_empty(&g)) { mutex_unlock(&unix_lock); bury(&g); mutex_lock(&unix_lock); }
            if (!done) r = c < 0 ? c : -EPIPE;
            break;
        }
        if (!done && ctl->nfds) {       /* the files ride with the first chunk */
            um->fds = ctl->fds;
            um->nfds = ctl->nfds;
            ctl->fds = NULL;
            ctl->nfds = 0;
        }
        if (has_cred) { um->has_cred = true; um->cred = cred; }
        else if (p->sock && p->sock->passcred) { current_cred(&um->cred); um->has_cred = true; }
        deck_push_back(&p->rcvq, &um->node);
        p->rcv_bytes += n;
        done += n;
        wake_up(&p->wq);
        if (!deck_empty(&g)) { mutex_unlock(&unix_lock); bury(&g); mutex_lock(&unix_lock); }
        if (done == m->total) break;
    }
    mutex_unlock(&unix_lock);
    umsg_free(ctl);
    if (r == -EPIPE && !(flags & MSG_NOSIGNAL)) sock_sigpipe();
    return done ? (int64_t)done : r;
}

/* A datagram or seqpacket record. */
static int64_t record_send(struct socket *s, struct unix_sock *u, struct kmsg *m, int flags, bool nonblock)
{
    (void)flags;
    if (m->total > DGRAM_MAX) return -EMSGSIZE;
    struct umsg *um = umsg_new((uint32_t)m->total);
    if (!um) return -ENOMEM;
    struct ucred_k cred;
    bool has_cred = false;
    int64_t r = 0;
    if (m->controllen && (r = parse_control(m, um, &cred, &has_cred))) goto fail;
    if (m->total && kmsg_copy_from(m, um->data, m->total) != (int64_t)m->total) { r = -EFAULT; goto fail; }
    if (has_cred) { um->has_cred = true; um->cred = cred; }

    mutex_lock(&unix_lock);
    struct unix_sock *t = NULL;
    for (;;) {
        if (u->snd_shut) { r = -EPIPE; break; }
        if (u->type == SOCK_SEQPACKET) {
            if (u->state != US_CONNECTED || !u->peer) { r = -ENOTCONN; break; }
            if (m->namelen) { r = -EISCONN; break; }
            t = u->peer;
            if (t->state == US_CLOSED || t->rd_shut) { r = -EPIPE; break; }
        } else if (m->namelen) {
            if ((r = lookup_addr(u->netns, m->name, m->namelen, SOCK_DGRAM, &t))) break;
        } else {
            if (!u->peer) { r = u->state == US_CONNECTED ? -ECONNREFUSED : -ENOTCONN; break; }
            t = u->peer;
            if (t->state == US_CLOSED) { r = -ECONNREFUSED; break; }
        }
        if (u->type == SOCK_DGRAM && t->peer && t->peer != u && t->state == US_CONNECTED) { r = -EPERM; break; }
        bool full = u->type == SOCK_DGRAM ? deck_count(&t->rcvq) >= DGRAM_QLEN
                                          : t->rcv_bytes + um->len > STREAM_QMAX && !deck_empty(&t->rcvq);
        if (!full) break;
        t->refs++;
        r = unix_wait(s, t, nonblock, s->sndtimeo_ms, false);
        struct deck g = DECK_INIT(g);
        us_put(t, &g);
        if (!deck_empty(&g)) { mutex_unlock(&unix_lock); bury(&g); mutex_lock(&unix_lock); }
        t = NULL;
        if (r) break;
    }
    if (!r) {
        if (u->addrlen) {
            um->from = u->addr;
            um->fromlen = u->addrlen;
        }
        if (!um->has_cred && t->sock && t->sock->passcred) { current_cred(&um->cred); um->has_cred = true; }
        deck_push_back(&t->rcvq, &um->node);
        t->rcv_bytes += um->len;
        wake_up(&t->wq);
        um = NULL;
    }
    mutex_unlock(&unix_lock);
    if (r == -EPIPE && !(flags & MSG_NOSIGNAL)) sock_sigpipe();
    if (um) umsg_free(um);
    return r ? r : (int64_t)m->total;
fail:
    umsg_free(um);
    return r;
}

static int64_t unix_sendmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    struct unix_sock *u = usk(s);
    nonblock = nonblock || (flags & MSG_DONTWAIT);
    if (flags & MSG_OOB) return -EOPNOTSUPP;
    if (u->type == SOCK_STREAM) {
        if (m->namelen) return u->state == US_CONNECTED ? -EISCONN : -EOPNOTSUPP;
        return stream_send(s, u, m, flags, nonblock);
    }
    return record_send(s, u, m, flags, nonblock);
}

/* ---- receiving ---- */

static bool rcv_eof(struct unix_sock *u)
{
    if (u->rd_shut || u->rcv_shut) return true;
    if (u->type == SOCK_DGRAM) return false;
    return u->state != US_CONNECTED || !u->peer || u->peer->state == US_CLOSED || u->peer->snd_shut;
}

static int64_t stream_recv(struct socket *s, struct unix_sock *u, struct kmsg *m, int flags, bool nonblock)
{
    uint64_t done = 0;
    bool got_ctl = false;
    int64_t r = 0;
    mutex_lock(&unix_lock);
    for (;;) {
        struct umsg *um = um_of(deck_front(&u->rcvq));
        if (!um) {
            if (done && !(flags & MSG_WAITALL)) break;
            if (done == m->total && done) break;
            if (u->state == US_UNCONN || u->state == US_LISTEN) { r = -EINVAL; break; }
            if (rcv_eof(u)) break;
            if (u->err) { r = -u->err; u->err = 0; break; }
            r = unix_wait(s, u, nonblock, s->rcvtimeo_ms, true);
            if (r) break;
            continue;
        }
        /* Don't run on into a chunk that brings files or other credentials. */
        if (done && (um->nfds || got_ctl)) break;
        struct deck_node *it = &um->node;
        uint32_t skip = 0;
        if (flags & MSG_PEEK) {
            /* peek from the front without consuming; walk across chunks */
            uint64_t copied = 0;
            mutex_unlock(&unix_lock);
            for (; it != &u->rcvq.head && copied < m->total; it = it->next) {
                struct umsg *x = um_of(it);
                uint32_t avail = x->len - x->off;
                uint64_t k = m->total - copied < avail ? m->total - copied : avail;
                int64_t c = kmsg_copy_to(m, x->data + x->off, k);
                if (c < 0) { r = c; break; }
                copied += (uint64_t)c;
                if (x->nfds) break;
            }
            mutex_lock(&unix_lock);
            done = copied;
            (void)skip;
            break;
        }
        if (um->nfds || um->has_cred) {
            give_control(m, um, s->passcred);
            got_ctl = true;
            /* files given (or closed): the chunk keeps only its bytes */
            for (int i = 0; i < um->nfds; i++)
                if (um->fds[i]) file_put(um->fds[i]);
            kfree(um->fds);
            um->fds = NULL;
            um->nfds = 0;
            um->has_cred = false;
        }
        uint32_t avail = um->len - um->off;
        uint64_t k = m->total - done < avail ? m->total - done : avail;
        mutex_unlock(&unix_lock);
        int64_t c = k ? kmsg_copy_to(m, um->data + um->off, k) : 0;
        mutex_lock(&unix_lock);
        if (c < 0) { if (!done) r = c; break; }
        /* we are the only reader under the lock, but re-find the chunk */
        if (um_of(deck_front(&u->rcvq)) != um) break;
        um->off += (uint32_t)c;
        u->rcv_bytes -= (uint32_t)c;
        done += (uint64_t)c;
        if (um->off == um->len) {
            deck_remove(&u->rcvq, &um->node);
            umsg_free(um);
        }
        wake_up(&u->wq);                /* room for the sender */
        if (done == m->total) break;
    }
    mutex_unlock(&unix_lock);
    if (!got_ctl && m->control) m->controllen = 0;
    return r && !done ? r : (int64_t)done;
}

static int64_t record_recv(struct socket *s, struct unix_sock *u, struct kmsg *m, int flags, bool nonblock)
{
    int64_t r = 0;
    mutex_lock(&unix_lock);
    struct umsg *um;
    for (;;) {
        um = um_of(deck_front(&u->rcvq));
        if (um) break;
        if (u->type == SOCK_SEQPACKET && (u->state == US_UNCONN || u->state == US_LISTEN)) { r = -ENOTCONN; goto out; }
        if (rcv_eof(u)) { r = 0; goto out; }
        if (u->err) { r = -u->err; u->err = 0; goto out; }
        if ((r = unix_wait(s, u, nonblock, s->rcvtimeo_ms, true))) goto out;
    }
    if (!(flags & MSG_PEEK)) {
        deck_remove(&u->rcvq, &um->node);
        u->rcv_bytes -= um->len;
        wake_up(&u->wq);
    }
    mutex_unlock(&unix_lock);
    uint64_t k = m->total < um->len ? m->total : um->len;
    int64_t c = k ? kmsg_copy_to(m, um->data, k) : 0;
    if (c >= 0 && um->len > k) m->flags_out |= MSG_TRUNC;
    if (um->fromlen) {
        memcpy(m->name, &um->from, (size_t)um->fromlen);
        m->namelen = um->fromlen;
    } else if (u->type == SOCK_DGRAM) {
        ((struct sockaddr_un_k *)m->name)->sun_family = AF_UNIX;
        m->namelen = 2;
    }
    if (flags & MSG_PEEK) {
        if (m->control) m->controllen = 0;
        return c < 0 ? c : (flags & MSG_TRUNC) ? (int64_t)um->len : c;
    }
    give_control(m, um, s->passcred);
    int64_t len = um->len;
    umsg_free(um);
    if (c < 0) return c;
    return (flags & MSG_TRUNC) ? len : c;
out:
    mutex_unlock(&unix_lock);
    if (m->control) m->controllen = 0;
    return r;
}

static int64_t unix_recvmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    struct unix_sock *u = usk(s);
    nonblock = nonblock || (flags & MSG_DONTWAIT);
    if (flags & MSG_OOB) return -EOPNOTSUPP;
    m->namelen = 0;
    if (u->type == SOCK_STREAM) return stream_recv(s, u, m, flags, nonblock);
    return record_recv(s, u, m, flags, nonblock);
}

/* ---- the rest ---- */

static int unix_shutdown(struct socket *s, int how)
{
    struct unix_sock *u = usk(s);
    mutex_lock(&unix_lock);
    if (u->state != US_CONNECTED && u->type != SOCK_DGRAM) {
        mutex_unlock(&unix_lock);
        return -ENOTCONN;
    }
    if (how != SHUT_WR) u->rd_shut = true;
    if (how != SHUT_RD) u->snd_shut = true;
    wake_up(&u->wq);
    if (u->peer && u->type != SOCK_DGRAM) {
        if (how != SHUT_RD) u->peer->rcv_shut = true;
        wake_up(&u->peer->wq);
    }
    mutex_unlock(&unix_lock);
    return 0;
}

static uint32_t unix_poll(struct socket *s, struct poll_table *pt)
{
    struct unix_sock *u = usk(s);
    poll_wait(pt, &u->wq);
    struct unix_sock *p = u->peer;
    if (p && u->type != SOCK_DGRAM) poll_wait(pt, &p->wq);
    uint32_t m = 0;
    if (u->state == US_LISTEN) return deck_empty(&u->acceptq) ? 0 : POLLIN | POLLRDNORM;
    if (!deck_empty(&u->rcvq)) m |= POLLIN | POLLRDNORM;
    if (u->err) m |= POLLERR;
    if (u->type == SOCK_DGRAM) {
        if (u->rd_shut) m |= POLLIN | POLLRDNORM | POLLRDHUP;
        if (u->rd_shut && u->snd_shut) m |= POLLHUP;
        if (!u->snd_shut && (!p || (deck_count(&p->rcvq) < DGRAM_QLEN))) m |= POLLOUT | POLLWRNORM;
        if (p && p->state == US_CLOSED) m |= POLLOUT | POLLWRNORM;
        return m;
    }
    if (u->state != US_CONNECTED) return m | POLLOUT | POLLWRNORM | POLLHUP;
    bool peer_gone = !p || p->state == US_CLOSED;
    if (rcv_eof(u)) m |= POLLIN | POLLRDNORM | POLLRDHUP;
    if (peer_gone || (u->snd_shut && rcv_eof(u))) m |= POLLHUP;
    if (!u->snd_shut && !peer_gone && stream_room(p)) m |= POLLOUT | POLLWRNORM;
    if (peer_gone || u->snd_shut) m |= POLLOUT | POLLWRNORM;    /* a write would fail at once */
    return m;
}

static int unix_setsockopt(struct socket *s, int level, int name, const void *val, int len)
{
    (void)s; (void)val; (void)len;
    if (level == SOL_SOCKET && name == SO_BROADCAST) return 0;
    return -ENOPROTOOPT;
}

static int unix_getsockopt(struct socket *s, int level, int name, void *val, int *len)
{
    struct unix_sock *u = usk(s);
    if (level != SOL_SOCKET) return -ENOPROTOOPT;
    int v;
    switch (name) {
    case SO_PEERCRED: {
        struct ucred_k c = { 0, (uint32_t)-1, (uint32_t)-1 };
        mutex_lock(&unix_lock);
        if (u->has_peercred) c = u->peercred;
        mutex_unlock(&unix_lock);
        if (*len < (int)sizeof c) {
            /* Linux copies what fits */
            memcpy(val, &c, (size_t)*len);
            return 0;
        }
        memcpy(val, &c, sizeof c);
        *len = sizeof c;
        return 0;
    }
    case SO_ERROR: v = u->err; u->err = 0; break;
    case SO_ACCEPTCONN: v = u->state == US_LISTEN; break;
    default: return -ENOPROTOOPT;
    }
    if (*len < (int)sizeof v) return -EINVAL;
    memcpy(val, &v, sizeof v);
    *len = sizeof v;
    return 0;
}

static int64_t unix_ioctl(struct socket *s, uint32_t cmd, uint64_t arg)
{
    struct unix_sock *u = usk(s);
    int v;
    mutex_lock(&unix_lock);
    switch (cmd) {
    case 0x541B: {                      /* FIONREAD */
        struct umsg *um = um_of(deck_front(&u->rcvq));
        v = u->type == SOCK_STREAM ? (int)u->rcv_bytes : um ? (int)um->len : 0;
        break;
    }
    case 0x5411:                        /* TIOCOUTQ */
        v = u->peer && u->type == SOCK_STREAM ? (int)u->peer->rcv_bytes : 0;
        break;
    default:
        mutex_unlock(&unix_lock);
        return -ENOTTY;
    }
    mutex_unlock(&unix_lock);
    return vfs_copy_out((void *)arg, &v, sizeof v, true) ? -EFAULT : 0;
}

/* The socket's end closes.  Called also for connections that were never
 * accepted (sock == NULL). */
static void us_close(struct unix_sock *u, struct deck *g)
{
    u->state = US_CLOSED;
    u->sock = NULL;
    /* not-yet-accepted connections die with their listener */
    struct deck_node *n;
    while ((n = deck_pop_front(&u->acceptq))) {
        struct unix_sock *e = us_of_aq(n);
        e->listener = NULL;
        us_put(u, g);                   /* e's reference to the listener */
        us_close(e, g);
        us_put(e, g);                   /* the accept queue's */
    }
    struct unix_sock *p = u->peer;
    if (p) {
        if (u->type != SOCK_DGRAM) {
            p->rcv_shut = true;
            if (!deck_empty(&u->rcvq)) p->err = ECONNRESET;   /* unread data: reset */
        }
        wake_up(&p->wq);
        drop_peer(u, g);
    }
    /* datagram sockets connected to us see ECONNREFUSED from now on */
    deck_splice_back(g, &u->rcvq);
    u->rcv_bytes = 0;
    if (u->path) {
        dput(u->path);
        u->path = NULL;
    }
    u->ino = NULL;
    wake_up(&u->wq);
}

static void unix_release(struct socket *s)
{
    struct unix_sock *u = usk(s);
    struct deck g = DECK_INIT(g);
    mutex_lock(&unix_lock);
    us_close(u, &g);
    us_put(u, &g);
    mutex_unlock(&unix_lock);
    bury(&g);
}

const struct proto_ops unix_stream_ops = {
    .bind = unix_bind, .connect = unix_connect, .listen = unix_listen, .accept = unix_accept,
    .sendmsg = unix_sendmsg, .recvmsg = unix_recvmsg, .shutdown = unix_shutdown, .poll = unix_poll,
    .getname = unix_getname, .setsockopt = unix_setsockopt, .getsockopt = unix_getsockopt,
    .ioctl = unix_ioctl, .release = unix_release,
};

const struct proto_ops unix_dgram_ops = {
    .bind = unix_bind, .connect = unix_connect, .sendmsg = unix_sendmsg, .recvmsg = unix_recvmsg,
    .shutdown = unix_shutdown, .poll = unix_poll, .getname = unix_getname,
    .setsockopt = unix_setsockopt, .getsockopt = unix_getsockopt, .ioctl = unix_ioctl,
    .release = unix_release,
};

int unix_create(struct socket *s, int type, int protocol)
{
    if (protocol && protocol != AF_UNIX) return -EPROTONOSUPPORT;
    if (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_SEQPACKET) return -ESOCKTNOSUPPORT;
    mutex_lock(&unix_lock);
    struct unix_sock *u = us_alloc(type);
    mutex_unlock(&unix_lock);
    if (!u) return -ENOMEM;
    u->sock = s;
    s->sk = u;
    s->ops = type == SOCK_DGRAM ? &unix_dgram_ops : &unix_stream_ops;
    return 0;
}

void unix_describe(struct sbuf *s)
{
    sb_printf(s, "Num       RefCount Protocol Flags    Type St Inode Path\n");
    mutex_lock(&unix_lock);
    struct net_ns *ns = net_current();
    for (struct deck_node *n = unix_socks.head.next; n != &unix_socks.head; n = n->next) {
        struct unix_sock *u = us_of(n);
        if (u->state == US_CLOSED || u->netns != ns) continue;
        int st = u->state == US_CONNECTED ? 3 : 1;
        uint32_t flags = u->state == US_LISTEN ? 0x10000 : 0;
        sb_printf(s, "%016lx: %08X %08X %08X %04X %02X %5lu", (unsigned long)(uintptr_t)u,
                  (unsigned)u->refs, 0u, flags, (unsigned)u->type, (unsigned)st, (unsigned long)u->inode_no);
        if (u->addrlen > 2) {
            if (u->addr.sun_path[0]) sb_printf(s, " %s", u->addr.sun_path);
            else sb_printf(s, " @%.*s", u->addrlen - 3, u->addr.sun_path + 1);
        }
        sb_printf(s, "\n");
    }
    mutex_unlock(&unix_lock);
}
