/*
 * netlink.c: NETLINK_ROUTE inside a network namespace of its own.
 *
 * A sandbox that unshares the network (bubblewrap's --unshare-net) sets up
 * its loopback through rtnetlink: RTM_NEWADDR gives lo 127.0.0.1/8 and
 * RTM_NEWLINK sets it up; getifaddrs dumps the links and addresses.  That
 * much is here, for the namespace's one interface, answered at once to
 * the sender (no multicast groups: nothing is ever announced).  Changing
 * anything takes CAP_NET_ADMIN over the namespace's owner.
 *
 * In the first network namespace AF_NETLINK stays EAFNOSUPPORT, as Ditto
 * always answered there: its interfaces are set up with the ioctls.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/net.h>
#include <kernel/nsproxy.h>
#include <kernel/pidns.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/task.h>
#include <kernel/userns.h>
#include <kernel/vfs.h>
#include <lib/string.h>
#include "inet.h"

#define NETLINK_ROUTE 0
#define SOL_NETLINK 270

#define NLMSG_ERROR 2
#define NLMSG_DONE 3
#define NLM_F_REQUEST 0x1
#define NLM_F_MULTI 0x2
#define NLM_F_ACK 0x4
#define NLM_F_ROOT 0x100
#define NLM_F_MATCH 0x200
#define NLM_F_EXCL 0x200
#define NLM_F_DUMP (NLM_F_ROOT | NLM_F_MATCH)

#define RTM_NEWLINK 16
#define RTM_GETLINK 18
#define RTM_NEWADDR 20
#define RTM_DELADDR 21
#define RTM_GETADDR 22
#define RTM_GETROUTE 26

#define IFA_ADDRESS 1
#define IFA_LOCAL 2
#define IFA_LABEL 3
#define IFLA_ADDRESS 1
#define IFLA_IFNAME 3
#define IFLA_MTU 4
#define IFA_F_PERMANENT 0x80
#define RT_SCOPE_HOST 254
#define ARPHRD_LOOPBACK 772

struct nlmsghdr { uint32_t len; uint16_t type, flags; uint32_t seq, pid; };
struct ifinfomsg { uint8_t family, pad; uint16_t type; int32_t index; uint32_t flags, change; };
struct ifaddrmsg { uint8_t family, prefixlen, flags, scope; uint32_t index; };
struct rtattr { uint16_t len, type; };
struct sockaddr_nl { uint16_t family, pad; uint32_t pid, groups; };

#define NLA(n) (((n) + 3u) & ~3u)
#define NL_QUEUE_MAX (256 * 1024)

struct nl_sock {
    struct net_ns *netns;           /* a reference */
    uint32_t portid;
    uint32_t groups;
    struct deck rcvq;               /* netbufs: whole replies */
    uint32_t rcvq_bytes;
    struct wait_queue wq;
    struct mutex lock;
};

static struct nl_sock *nlk(struct socket *s) { return s->sk; }

/* ---- building replies ---- */

struct reply { struct netbuf *nb; };

static void *put(struct reply *r, uint32_t n)
{
    uint8_t *p = nb_put(r->nb, NLA(n));
    memset(p, 0, NLA(n));
    return p;
}

static struct nlmsghdr *msg_begin(struct reply *r, uint16_t type, uint16_t flags, const struct nlmsghdr *req,
                                  uint32_t portid)
{
    struct nlmsghdr *h = put(r, sizeof *h);
    h->type = type;
    h->flags = flags;
    h->seq = req->seq;
    h->pid = portid;
    return h;
}

static void attr(struct reply *r, uint16_t type, const void *data, uint32_t n)
{
    struct rtattr *a = put(r, sizeof *a + n);
    a->len = (uint16_t)(sizeof *a + n);
    a->type = type;
    memcpy(a + 1, data, n);
}

static void msg_end(struct reply *r, struct nlmsghdr *h) { h->len = (uint32_t)(r->nb->data + r->nb->len - (uint8_t *)h); }

static void link_msg(struct reply *r, struct netif *lo, const struct nlmsghdr *req, uint32_t portid, uint16_t fl)
{
    struct nlmsghdr *h = msg_begin(r, RTM_NEWLINK, fl, req, portid);
    struct ifinfomsg *i = put(r, sizeof *i);
    i->type = ARPHRD_LOOPBACK;
    i->index = lo->index;
    i->flags = lo->flags;
    uint8_t mac[6] = { 0 };
    attr(r, IFLA_IFNAME, "lo", 3);
    attr(r, IFLA_MTU, &lo->mtu, 4);
    attr(r, IFLA_ADDRESS, mac, 6);
    msg_end(r, h);
}

static void addr_msg(struct reply *r, struct netif *lo, const struct nlmsghdr *req, uint32_t portid, uint16_t fl)
{
    struct nlmsghdr *h = msg_begin(r, RTM_NEWADDR, fl, req, portid);
    struct ifaddrmsg *a = put(r, sizeof *a);
    a->family = AF_INET;
    a->prefixlen = (uint8_t)(lo->netmask ? 32 - __builtin_ctz(lo->netmask) : 0);
    a->flags = IFA_F_PERMANENT;
    a->scope = RT_SCOPE_HOST;
    a->index = (uint32_t)lo->index;
    uint32_t be = htonl(lo->addr);
    attr(r, IFA_ADDRESS, &be, 4);
    attr(r, IFA_LOCAL, &be, 4);
    attr(r, IFA_LABEL, "lo", 3);
    msg_end(r, h);
}

static void done_msg(struct reply *r, const struct nlmsghdr *req, uint32_t portid)
{
    struct nlmsghdr *h = msg_begin(r, NLMSG_DONE, NLM_F_MULTI, req, portid);
    int32_t *z = put(r, 4);
    *z = 0;
    msg_end(r, h);
}

static void error_msg(struct reply *r, const struct nlmsghdr *req, uint32_t portid, int err)
{
    struct nlmsghdr *h = msg_begin(r, NLMSG_ERROR, 0, req, portid);
    int32_t *e = put(r, 4);
    *e = err;
    struct nlmsghdr *q = put(r, sizeof *q);
    *q = *req;
    msg_end(r, h);
}

/* An attribute of a request, or NULL. */
static const void *find_attr(const uint8_t *p, uint32_t n, uint16_t type, uint32_t *len)
{
    while (n >= sizeof(struct rtattr)) {
        const struct rtattr *a = (const void *)p;
        if (a->len < sizeof *a || a->len > n) return NULL;
        if (a->type == type) {
            *len = a->len - (uint32_t)sizeof *a;
            return a + 1;
        }
        uint32_t step = NLA(a->len);
        if (step >= n) break;
        p += step;
        n -= step;
    }
    return NULL;
}

/* One request: 0, or -errno for the error message.  net_lock held. */
static int handle(struct nl_sock *k, const struct nlmsghdr *h, struct reply *r)
{
    struct netif *lo = netns_lo(k->netns);
    const uint8_t *body = (const uint8_t *)(h + 1);
    uint32_t blen = h->len - (uint32_t)sizeof *h;
    bool admin = ns_capable(k->netns->user_ns, CAP_NET_ADMIN);
    switch (h->type) {
    case RTM_GETLINK:
        if (!(h->flags & NLM_F_DUMP)) {
            if (blen < sizeof(struct ifinfomsg)) return -EINVAL;
            const struct ifinfomsg *i = (const void *)body;
            if (i->index != lo->index) return -ENODEV;
            link_msg(r, lo, h, k->portid, 0);
            return 0;
        }
        link_msg(r, lo, h, k->portid, NLM_F_MULTI);
        done_msg(r, h, k->portid);
        return 0;
    case RTM_GETADDR:
        if (lo->addr) addr_msg(r, lo, h, k->portid, NLM_F_MULTI);
        done_msg(r, h, k->portid);
        return 0;
    case RTM_GETROUTE:
        done_msg(r, h, k->portid);
        return 0;
    case RTM_NEWLINK: {
        if (blen < sizeof(struct ifinfomsg)) return -EINVAL;
        const struct ifinfomsg *i = (const void *)body;
        if (i->index != lo->index) return -ENODEV;
        if (!admin) return -EPERM;
        uint32_t change = i->change ? i->change : 0xffffffffu;
        if (change & IFF_UP) {
            if (i->flags & IFF_UP) lo->flags |= IFF_UP | IFF_RUNNING;
            else lo->flags &= ~(uint32_t)(IFF_UP | IFF_RUNNING);
        }
        return 0;
    }
    case RTM_NEWADDR: case RTM_DELADDR: {
        if (blen < sizeof(struct ifaddrmsg)) return -EINVAL;
        const struct ifaddrmsg *a = (const void *)body;
        if (a->family != AF_INET) return -EAFNOSUPPORT;
        if (a->index != (uint32_t)lo->index) return -ENODEV;
        if (!admin) return -EPERM;
        uint32_t len = 0;
        const uint32_t *ip = find_attr(body + NLA(sizeof *a), blen - NLA(sizeof *a), IFA_LOCAL, &len);
        if (!ip || len != 4) ip = find_attr(body + NLA(sizeof *a), blen - NLA(sizeof *a), IFA_ADDRESS, &len);
        if (!ip || len != 4) return -EINVAL;
        uint32_t addr = ntohl(*ip);
        if (h->type == RTM_DELADDR) {
            if (addr != lo->addr) return -EADDRNOTAVAIL;
            lo->addr = lo->netmask = 0;
            return 0;
        }
        /* a namespace's loopback carries 127.0.0.0/8 and nothing else */
        if ((addr >> 24) != 127 || a->prefixlen < 8 || a->prefixlen > 32) return -EINVAL;
        if (lo->addr == addr && (h->flags & NLM_F_EXCL)) return -EEXIST;
        if (lo->addr && lo->addr != addr) return -EOPNOTSUPP;  /* one address */
        lo->addr = addr;
        lo->netmask = a->prefixlen == 32 ? 0xffffffffu : ~((1u << (32 - a->prefixlen)) - 1);
        return 0;
    }
    }
    return -EOPNOTSUPP;
}

/* ---- the socket ---- */

static int nl_bind(struct socket *s, const void *addr, int len)
{
    struct nl_sock *k = nlk(s);
    const struct sockaddr_nl *sa = addr;
    if (len < (int)sizeof *sa || sa->family != AF_NETLINK) return -EINVAL;
    mutex_lock(&k->lock);
    if (sa->pid) k->portid = sa->pid;
    k->groups = sa->groups;                 /* taken; nothing is ever sent to them */
    mutex_unlock(&k->lock);
    return 0;
}

static int nl_connect(struct socket *s, const void *addr, int len, bool nonblock)
{
    (void)nonblock;
    const struct sockaddr_nl *sa = addr;
    if (len < (int)sizeof *sa || sa->family != AF_NETLINK) return -EINVAL;
    (void)s;
    return sa->pid ? -ECONNREFUSED : 0;     /* only the kernel answers */
}

static int64_t nl_sendmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    (void)flags; (void)nonblock;
    struct nl_sock *k = nlk(s);
    if (m->namelen) {
        const struct sockaddr_nl *sa = (const void *)m->name;
        if (m->namelen < (int)sizeof *sa || sa->family != AF_NETLINK) return -EINVAL;
        if (sa->pid) return -ECONNREFUSED;
    }
    if (m->total > 65536) return -EMSGSIZE;
    uint32_t n = (uint32_t)m->total;
    uint8_t *buf = kmalloc(n ? n : 1);
    if (!buf) return -ENOMEM;
    int64_t got = kmsg_copy_from(m, buf, n);
    if (got < 0) { kfree(buf); return got; }
    /* The answers, a datagram for each request (none is larger than a
     * few hundred bytes: one interface, one address). */
    struct deck out = DECK_INIT(out);
    int64_t ret = (int64_t)n;
    mutex_lock(&net_lock);
    for (uint32_t off = 0; off + sizeof(struct nlmsghdr) <= n;) {
        const struct nlmsghdr *h = (const void *)(buf + off);
        if (h->len < sizeof *h || h->len > n - off) break;
        if (h->flags & NLM_F_REQUEST) {
            struct reply r = { nb_alloc(0) };
            if (!r.nb) { ret = -ENOBUFS; break; }
            int e = handle(k, h, &r);
            if (e || (h->flags & NLM_F_ACK)) error_msg(&r, h, k->portid, e);
            if (r.nb->len) deck_push_back(&out, &r.nb->node);
            else nb_free(r.nb);
        }
        off += NLA(h->len);
    }
    mutex_unlock(&net_lock);
    kfree(buf);
    struct netbuf *nb;
    mutex_lock(&k->lock);
    while ((nb = nb_of(deck_pop_front(&out)))) {
        if (k->rcvq_bytes + nb->len > NL_QUEUE_MAX) { nb_free(nb); continue; }    /* ENOBUFS on Linux */
        k->rcvq_bytes += nb->len;
        deck_push_back(&k->rcvq, &nb->node);
    }
    mutex_unlock(&k->lock);
    wake_up(&k->wq);
    return ret;
}


static int64_t nl_recvmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    struct nl_sock *k = nlk(s);
    for (;;) {
        mutex_lock(&k->lock);
        struct netbuf *nb = nb_of(deck_front(&k->rcvq));
        if (nb) {
            if (!(flags & MSG_PEEK)) {
                deck_remove(&k->rcvq, &nb->node);
                k->rcvq_bytes -= nb->len;
            }
            uint64_t want = m->total, n = nb->len < want ? nb->len : want;
            int64_t r = kmsg_copy_to(m, nb->data, n);
            if (r >= 0) {
                if (nb->len > want) m->flags_out |= MSG_TRUNC;
                if (flags & MSG_TRUNC) r = nb->len;
                struct sockaddr_nl sa = { .family = AF_NETLINK };
                memcpy(m->name, &sa, sizeof sa);
                m->namelen = (int)sizeof sa;
            }
            mutex_unlock(&k->lock);
            if (!(flags & MSG_PEEK)) nb_free(nb);
            return r;
        }
        mutex_unlock(&k->lock);
        if (nonblock || (flags & MSG_DONTWAIT)) return -EAGAIN;
        int w;
        if (!s->rcvtimeo_ms) {
            w = wait_event_interruptible(&k->wq, !deck_empty(&k->rcvq));
        } else {
            int64_t l = wait_event_timeout(&k->wq, !deck_empty(&k->rcvq), sock_timeout_ticks(s->rcvtimeo_ms));
            w = l > 0 ? 0 : l == 0 ? -EAGAIN : -EINTR;
        }
        if (w) return w;
    }
}

static uint32_t nl_poll(struct socket *s, struct poll_table *pt)
{
    struct nl_sock *k = nlk(s);
    poll_wait(pt, &k->wq);
    return POLLOUT | POLLWRNORM | (!deck_empty(&k->rcvq) ? POLLIN | POLLRDNORM : 0);
}

static int nl_getname(struct socket *s, void *addr, int *len, bool peer)
{
    struct nl_sock *k = nlk(s);
    struct sockaddr_nl sa = { .family = AF_NETLINK, .pid = peer ? 0 : k->portid, .groups = peer ? 0 : k->groups };
    memcpy(addr, &sa, sizeof sa);
    *len = (int)sizeof sa;
    return 0;
}

/* NETLINK_* options (extended acks, strict checking...): taken. */
static int nl_setsockopt(struct socket *s, int level, int name, const void *val, int len)
{
    (void)s; (void)name; (void)val; (void)len;
    return level == SOL_NETLINK ? 0 : -ENOPROTOOPT;
}

static int nl_getsockopt(struct socket *s, int level, int name, void *val, int *len)
{
    (void)s; (void)name;
    if (level != SOL_NETLINK) return -ENOPROTOOPT;
    if (*len < 4) return -EINVAL;
    memset(val, 0, 4);
    *len = 4;
    return 0;
}

static void nl_release(struct socket *s)
{
    struct nl_sock *k = nlk(s);
    struct netbuf *nb;
    while ((nb = nb_of(deck_pop_front(&k->rcvq)))) nb_free(nb);
    netns_sock_put(k->netns);
    kfree(k);
    s->sk = NULL;
}

static const struct proto_ops nl_ops = {
    .bind = nl_bind, .connect = nl_connect, .sendmsg = nl_sendmsg, .recvmsg = nl_recvmsg,
    .poll = nl_poll, .getname = nl_getname, .setsockopt = nl_setsockopt, .getsockopt = nl_getsockopt,
    .release = nl_release,
};

int netlink_create(struct socket *s, int type, int protocol)
{
    struct net_ns *ns = net_current();
    if (!ns) return -EAFNOSUPPORT;          /* the first namespace: as before */
    if (type != SOCK_RAW && type != SOCK_DGRAM) return -ESOCKTNOSUPPORT;
    if (protocol != NETLINK_ROUTE) return -EPROTONOSUPPORT;
    struct nl_sock *k = kzalloc(sizeof *k);
    if (!k) return -ENOMEM;
    k->netns = ns;
    netns_sock_get(ns);
    k->portid = (uint32_t)task_tgid_vnr(current);
    deck_init(&k->rcvq);
    wait_queue_init(&k->wq);
    mutex_init(&k->lock);
    s->sk = k;
    s->ops = &nl_ops;
    return 0;
}
