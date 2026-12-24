/*
 * udp.c: UDP (RFC 768), ping sockets and raw sockets.
 *
 * UDP: bind, connect (which also filters what is received, as in Linux),
 * sendto/sendmsg, recvfrom/recvmsg.  A datagram goes to the socket bound
 * to its port that matches it best (connected beats unconnected, a
 * specific address beats INADDR_ANY); a broadcast goes to every match.
 * When nothing wants a unicast datagram, the sender gets "port
 * unreachable", which a connected UDP socket over there reports as
 * ECONNREFUSED.  Datagrams are not fragmented, so one is at most the MTU
 * less 28 bytes (EMSGSIZE otherwise).
 *
 * Ping sockets (SOCK_DGRAM, IPPROTO_ICMP) are Linux's unprivileged ping:
 * the program sends ICMP echo requests, the kernel fills in the
 * identifier (the socket's "port") and the checksum, and the socket gets
 * the echo replies with that identifier.
 *
 * Raw sockets (SOCK_RAW) send the payload of one IP protocol and receive
 * every packet of it, IP header included, as Linux does.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/slab.h>
#include <kernel/vfs.h>
#include <lib/format.h>
#include <lib/string.h>
#include "inet.h"
#include "../fs/proc/procfs.h"

#define UDP_HLEN 8

static struct deck udp_socks = DECK_INIT(udp_socks);
static struct deck ping_socks = DECK_INIT(ping_socks);
static struct deck raw_socks = DECK_INIT(raw_socks);

static struct inet_sock *isk(struct socket *s) { return s->sk; }

static struct inet_sock *isk_new(struct socket *s, int proto, struct deck *list)
{
    struct inet_sock *is = kzalloc(sizeof *is);
    if (!is) return NULL;
    is->sock = s;
    is->proto = proto;
    wait_queue_init(&is->wq);
    deck_init(&is->rcvq);
    s->sk = is;
    mutex_lock(&net_lock);
    deck_push_back(list, &is->node);
    mutex_unlock(&net_lock);
    return is;
}

static struct deck *list_of(struct inet_sock *is)
{
    return is->raw ? &raw_socks : is->proto == IPPROTO_ICMP ? &ping_socks : &udp_socks;
}

static void dgram_release(struct socket *s)
{
    struct inet_sock *is = isk(s);
    mutex_lock(&net_lock);
    deck_remove(list_of(is), &is->node);
    dgram_purge(is);
    mutex_unlock(&net_lock);
    netns_sock_put(is->ipo.netns);
    kfree(is);
}

/* ---- binding ---- */

static int dgram_bind_locked(struct inet_sock *is, uint32_t addr, uint16_t port)
{
    if (is->bound) return -EINVAL;
    struct net_ns *ns = is->ipo.netns;
    if (addr && (addr != INADDR_BROADCAST || ns) && !netns_addr_local(ns, addr)) return -EADDRNOTAVAIL;
    struct deck *list = list_of(is);
    if (!is->raw) {
        if (port) {
            if (!inet_port_free(list, ns, addr, port, is->sock && is->sock->reuseaddr)) return -EADDRINUSE;
        } else {
            port = inet_ephemeral(list, ns, addr);
            if (!port) return -EADDRINUSE;
        }
    }
    is->laddr = addr == INADDR_BROADCAST ? 0 : addr;
    is->lport = port;
    is->bound = true;
    return 0;
}

static int dgram_bind(struct socket *s, const void *addr, int len)
{
    uint32_t ip;
    uint16_t port;
    int r = inet_addr_in(addr, len, &ip, &port);
    if (r) return r;
    mutex_lock(&net_lock);
    r = dgram_bind_locked(isk(s), ip, port);
    mutex_unlock(&net_lock);
    return r;
}

static int dgram_connect(struct socket *s, const void *addr, int len, bool nonblock)
{
    (void)nonblock;
    struct inet_sock *is = isk(s);
    if (len >= 2 && ((const struct sockaddr_in_k *)addr)->sin_family == AF_UNSPEC) {
        mutex_lock(&net_lock);
        is->connected = false;
        is->raddr = 0;
        is->rport = 0;
        mutex_unlock(&net_lock);
        return 0;
    }
    uint32_t ip;
    uint16_t port;
    int r = inet_addr_in(addr, len, &ip, &port);
    if (r) return r;
    mutex_lock(&net_lock);
    if (ip == INADDR_ANY) ip = INADDR_LOOPBACK;
    if (ip == INADDR_BROADCAST && !is->ipo.broadcast) { r = -EACCES; goto out; }
    uint32_t src = ip == INADDR_BROADCAST ? 0 : is->ipo.netns ? ip_source(ip, &is->ipo) : route_source(ip);
    if (!src && ip != INADDR_BROADCAST) { r = -ENETUNREACH; goto out; }
    if (!is->bound && (r = dgram_bind_locked(is, 0, 0))) goto out;
    if (!is->laddr) is->laddr = src;
    is->raddr = ip;
    is->rport = port;
    is->connected = true;
out:
    mutex_unlock(&net_lock);
    return r;
}

static int dgram_getname(struct socket *s, void *addr, int *len, bool peer)
{
    struct inet_sock *is = isk(s);
    if (peer) {
        if (!is->connected) return -ENOTCONN;
        inet_addr_out(addr, len, is->raddr, is->rport);
    } else {
        inet_addr_out(addr, len, is->laddr, is->lport);
    }
    return 0;
}

static int dgram_shutdown(struct socket *s, int how)
{
    struct inet_sock *is = isk(s);
    mutex_lock(&net_lock);
    if (how != SHUT_WR) is->shut_rd = true;
    if (how != SHUT_RD) is->shut_wr = true;
    wake_up(&is->wq);
    mutex_unlock(&net_lock);
    return is->connected ? 0 : -ENOTCONN;
}

static int dgram_setsockopt(struct socket *s, int level, int name, const void *val, int len)
{
    return inet_setsockopt_common(s, isk(s), level, name, val, len);
}

static int dgram_getsockopt(struct socket *s, int level, int name, void *val, int *len)
{
    return inet_getsockopt_common(s, isk(s), level, name, val, len);
}

static int64_t dgram_ioctl(struct socket *s, uint32_t cmd, uint64_t arg)
{
    struct inet_sock *is = isk(s);
    if (cmd == 0x541B) {                /* FIONREAD: the size of the next datagram */
        mutex_lock(&net_lock);
        struct netbuf *nb = nb_of(deck_front(&is->rcvq));
        int v = nb ? (int)nb->len : 0;
        mutex_unlock(&net_lock);
        return vfs_copy_out((void *)arg, &v, sizeof v, true) ? -EFAULT : 0;
    }
    return -ENOTTY;
}

static uint32_t dgram_poll_op(struct socket *s, struct poll_table *pt) { return dgram_poll(isk(s), pt); }

static int64_t dgram_recvmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    return dgram_recv(s, isk(s), m, flags, nonblock, 0);
}

/* Where a datagram goes: the message's address or the connected peer. */
static int dgram_dest(struct inet_sock *is, struct kmsg *m, uint32_t *ip, uint16_t *port)
{
    if (m->namelen) {
        int r = inet_addr_in(m->name, m->namelen, ip, port);
        if (r) return r;
        if (*ip == INADDR_ANY) *ip = INADDR_LOOPBACK;
        return 0;
    }
    if (!is->connected) return -EDESTADDRREQ;
    *ip = is->raddr;
    *port = is->rport;
    return 0;
}

/* Copy the message into a fresh packet with headroom; checks the size. */
static int64_t dgram_gather(struct kmsg *m, uint32_t hdr, uint32_t max, struct netbuf **out)
{
    if (m->total > max) return -EMSGSIZE;
    struct netbuf *nb = nb_alloc(NB_HEADROOM);
    if (!nb) return -ENOBUFS;
    uint8_t *p = nb_put(nb, hdr + (uint32_t)m->total);
    int64_t r = kmsg_copy_from(m, p + hdr, m->total);
    if (r < 0) {
        nb_free(nb);
        return r;
    }
    *out = nb;
    return 0;
}

static uint32_t path_mtu(uint32_t dst, const struct ip_opts *o)
{
    uint32_t hop;
    struct netif *dev = o->dev ? o->dev : route_lookup(dst, &hop);
    if (!dev && dst == INADDR_BROADCAST) return 1500;
    return dev ? dev->mtu : 1500;
}

/* ---- UDP ---- */

static int64_t udp_sendmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    (void)nonblock;
    struct inet_sock *is = isk(s);
    uint32_t dst;
    uint16_t dport;
    mutex_lock(&net_lock);
    int64_t r = dgram_dest(is, m, &dst, &dport);
    if (r) goto out;
    if (is->shut_wr) {
        r = -EPIPE;
        if (!(flags & MSG_NOSIGNAL)) sock_sigpipe();
        goto out;
    }
    if (!dport) { r = -EINVAL; goto out; }
    if ((dst == INADDR_BROADCAST) && !is->ipo.broadcast) { r = -EACCES; goto out; }
    if (!is->bound && (r = dgram_bind_locked(is, 0, 0))) goto out;
    uint32_t mtu = path_mtu(dst, &is->ipo);
    struct netbuf *nb;
    if ((r = dgram_gather(m, UDP_HLEN, mtu - 20 - UDP_HLEN, &nb))) goto out;
    uint32_t src = is->laddr;
    if (!src) src = ip_source(dst, &is->ipo);
    if (!src && dst != INADDR_BROADCAST) {
        nb_free(nb);
        r = -ENETUNREACH;
        goto out;
    }
    uint8_t *u = nb->data;
    put_be16(u, is->lport);
    put_be16(u + 2, dport);
    put_be16(u + 4, (uint16_t)nb->len);
    put_be16(u + 6, 0);
    uint16_t c = csum_fold(csum_add(csum_pseudo(src, dst, IPPROTO_UDP, (uint16_t)nb->len), u, nb->len));
    put_be16(u + 6, c ? c : 0xFFFF);
    uint64_t sent = m->total;
    r = ip_output(nb, src, dst, IPPROTO_UDP, &is->ipo);
    if (r == 0) r = (int64_t)sent;
out:
    mutex_unlock(&net_lock);
    return r;
}

/* How well a socket matches a datagram: -1 not at all, more is better. */
static int udp_score(struct inet_sock *is, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport)
{
    if (!is->bound || is->lport != dport) return -1;
    int score = 0;
    if (is->laddr) {
        if (is->laddr != dst) return -1;
        score += 2;
    }
    if (is->connected) {
        if (is->raddr != src || is->rport != sport) return -1;
        score += 4;
    }
    if (is->ipo.dev) score += 1;
    return score;
}

void udp_input(struct netbuf *nb, uint32_t src, uint32_t dst)
{
    if (nb->len < UDP_HLEN) goto drop;
    uint8_t *u = nb->data;
    uint16_t sport = get_be16(u), dport = get_be16(u + 2), ulen = get_be16(u + 4);
    if (ulen < UDP_HLEN || ulen > nb->len) goto drop;
    nb->len = ulen;
    if (get_be16(u + 6) &&
        csum_fold(csum_add(csum_pseudo(src, dst, IPPROTO_UDP, ulen), u, ulen)) != 0) goto drop;
    nb_pull(nb, UDP_HLEN);
    struct net_ns *ns = nb->dev ? nb->dev->netns : NULL;
    bool bcast = dst == INADDR_BROADCAST || (nb->dev && nb->dev->broadcast == dst);
    if (bcast) {
        bool any = false;
        for (struct deck_node *n = udp_socks.head.next; n != &udp_socks.head; n = n->next) {
            struct inet_sock *is = inet_of(n);
            if (is->ipo.netns != ns) continue;
            if (!is->bound || is->lport != dport || (is->laddr && is->laddr != dst)) continue;
            if (is->ipo.dev && is->ipo.dev != nb->dev) continue;
            struct netbuf *c = nb_clone(nb);
            if (c) dgram_queue(is, c, src, sport);
            any = true;
        }
        (void)any;
        nb_free(nb);
        return;
    }
    struct inet_sock *best = NULL;
    int best_score = -1;
    for (struct deck_node *n = udp_socks.head.next; n != &udp_socks.head; n = n->next) {
        struct inet_sock *is = inet_of(n);
        if (is->ipo.netns != ns) continue;
        int sc = udp_score(is, src, sport, dst, dport);
        if (is->ipo.dev && is->ipo.dev != nb->dev && nb->dev != loopback_dev) continue;
        if (sc > best_score) { best = is; best_score = sc; }
    }
    if (best) {
        dgram_queue(best, nb, src, sport);
        return;
    }
    icmp_send_unreach(nb, 3);
drop:
    nb_free(nb);
}

void udp_icmp_error(struct net_ns *ns, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, int err)
{
    for (struct deck_node *n = udp_socks.head.next; n != &udp_socks.head; n = n->next) {
        struct inet_sock *is = inet_of(n);
        if (is->ipo.netns != ns) continue;
        /* Linux reports these only on connected sockets. */
        if (is->lport == sport && is->connected && is->raddr == dst && is->rport == dport &&
            (!is->laddr || is->laddr == src)) {
            is->err = err;
            wake_up(&is->wq);
        }
    }
}

const struct proto_ops udp_ops = {
    .bind = dgram_bind, .connect = dgram_connect, .sendmsg = udp_sendmsg,
    .recvmsg = dgram_recvmsg, .shutdown = dgram_shutdown, .poll = dgram_poll_op,
    .getname = dgram_getname, .setsockopt = dgram_setsockopt, .getsockopt = dgram_getsockopt,
    .ioctl = dgram_ioctl, .release = dgram_release,
};

int udp_create(struct socket *s)
{
    s->ops = &udp_ops;
    return isk_new(s, IPPROTO_UDP, &udp_socks) ? 0 : -ENOMEM;
}

/* ---- ping ---- */

static int64_t ping_sendmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    (void)flags; (void)nonblock;
    struct inet_sock *is = isk(s);
    uint32_t dst;
    uint16_t unused;
    mutex_lock(&net_lock);
    int64_t r;
    if (m->namelen) {
        r = inet_addr_in(m->name, m->namelen, &dst, &unused);
        if (!r && dst == INADDR_ANY) dst = INADDR_LOOPBACK;
    } else if (is->connected) {
        dst = is->raddr;
        r = 0;
    } else {
        r = -EDESTADDRREQ;
    }
    if (r) goto out;
    if (m->total < 8) { r = -EINVAL; goto out; }
    if (!is->bound && (r = dgram_bind_locked(is, 0, 0))) goto out;
    struct netbuf *nb;
    if ((r = dgram_gather(m, 0, path_mtu(dst, &is->ipo) - 20, &nb))) goto out;
    uint8_t *p = nb->data;
    if (p[0] != 8 || p[1] != 0) {      /* only echo requests */
        nb_free(nb);
        r = -EINVAL;
        goto out;
    }
    put_be16(p + 4, is->lport);         /* the identifier */
    put_be16(p + 2, 0);
    put_be16(p + 2, csum_fold(csum_add(0, p, nb->len)));
    uint64_t sent = m->total;
    r = ip_output(nb, is->laddr, dst, IPPROTO_ICMP, &is->ipo);
    if (r == 0) r = (int64_t)sent;
out:
    mutex_unlock(&net_lock);
    return r;
}

void ping_input(struct netbuf *nb, uint32_t src, uint32_t dst)
{
    uint16_t id = get_be16(nb->data + 4);
    struct net_ns *ns = nb->dev ? nb->dev->netns : NULL;
    for (struct deck_node *n = ping_socks.head.next; n != &ping_socks.head; n = n->next) {
        struct inet_sock *is = inet_of(n);
        if (is->ipo.netns == ns && is->bound && is->lport == id && (!is->laddr || is->laddr == dst)) {
            dgram_queue(is, nb, src, 0);
            return;
        }
    }
    nb_free(nb);
}

const struct proto_ops ping_ops = {
    .bind = dgram_bind, .connect = dgram_connect, .sendmsg = ping_sendmsg,
    .recvmsg = dgram_recvmsg, .shutdown = dgram_shutdown, .poll = dgram_poll_op,
    .getname = dgram_getname, .setsockopt = dgram_setsockopt, .getsockopt = dgram_getsockopt,
    .ioctl = dgram_ioctl, .release = dgram_release,
};

int ping_create(struct socket *s)
{
    s->ops = &ping_ops;
    s->protocol = IPPROTO_ICMP;
    return isk_new(s, IPPROTO_ICMP, &ping_socks) ? 0 : -ENOMEM;
}

/* ---- raw ---- */

static int64_t raw_sendmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    (void)flags; (void)nonblock;
    struct inet_sock *is = isk(s);
    uint32_t dst;
    uint16_t unused;
    mutex_lock(&net_lock);
    int64_t r;
    if (m->namelen) r = inet_addr_in(m->name, m->namelen, &dst, &unused);
    else if (is->connected) { dst = is->raddr; r = 0; }
    else r = -EDESTADDRREQ;
    if (r) goto out;
    struct netbuf *nb;
    if ((r = dgram_gather(m, 0, path_mtu(dst, &is->ipo) - 20, &nb))) goto out;
    uint64_t sent = m->total;
    r = ip_output(nb, is->laddr, dst, (uint8_t)is->proto, &is->ipo);
    if (r == 0) r = (int64_t)sent;
out:
    mutex_unlock(&net_lock);
    return r;
}

void raw_input(struct netbuf *nb, uint8_t proto, uint32_t src, uint32_t dst)
{
    if (deck_empty(&raw_socks)) return;
    struct net_ns *ns = nb->dev ? nb->dev->netns : NULL;
    for (struct deck_node *n = raw_socks.head.next; n != &raw_socks.head; n = n->next) {
        struct inet_sock *is = inet_of(n);
        if (is->ipo.netns != ns || is->proto != proto || (is->laddr && is->laddr != dst)) continue;
        if (is->connected && is->raddr != src) continue;
        struct netbuf *c = nb_clone(nb);
        if (c) dgram_queue(is, c, src, 0);
    }
}

static int raw_bind(struct socket *s, const void *addr, int len)
{
    uint32_t ip;
    uint16_t port;
    int r = inet_addr_in(addr, len, &ip, &port);
    if (r) return r;
    if (ip && !netns_addr_local(isk(s)->ipo.netns, ip)) return -EADDRNOTAVAIL;
    mutex_lock(&net_lock);
    isk(s)->laddr = ip;
    isk(s)->bound = true;
    mutex_unlock(&net_lock);
    return 0;
}

const struct proto_ops raw_ops = {
    .bind = raw_bind, .connect = dgram_connect, .sendmsg = raw_sendmsg,
    .recvmsg = dgram_recvmsg, .shutdown = dgram_shutdown, .poll = dgram_poll_op,
    .getname = dgram_getname, .setsockopt = dgram_setsockopt, .getsockopt = dgram_getsockopt,
    .ioctl = dgram_ioctl, .release = dgram_release,
};

int raw_create(struct socket *s, int protocol)
{
    s->ops = &raw_ops;
    s->protocol = protocol;
    struct inet_sock *is = isk_new(s, protocol, &raw_socks);
    if (!is) return -ENOMEM;
    is->raw = true;
    return 0;
}

/* ---- /proc/net/udp ---- */

void udp_describe(struct sbuf *s)
{
    sb_printf(s, "   sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops\n");
    mutex_lock(&net_lock);
    int i = 0;
    struct net_ns *ns = net_current();
    for (struct deck_node *n = udp_socks.head.next; n != &udp_socks.head; n = n->next, i++) {
        struct inet_sock *is = inet_of(n);
        if (is->ipo.netns != ns) continue;
        sb_printf(s, "%5d: %08X:%04X %08X:%04X %02X %08X:%08X 00:00000000 00000000     0        0 0 2 0000000000000000 0\n",
                  i, htonl(is->laddr), is->lport, htonl(is->raddr), is->rport, is->connected ? 1 : 7,
                  0, is->rcvq_bytes);
    }
    mutex_unlock(&net_lock);
}
