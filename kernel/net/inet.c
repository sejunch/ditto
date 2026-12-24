/*
 * inet.c: what every AF_INET socket shares: creation, ports, addresses,
 * the generic options, and the receive queue of datagram sockets.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/random.h>
#include <kernel/vfs.h>
#include <lib/string.h>
#include "inet.h"

static int inet_create_type(struct socket *s, int type, int protocol);

/* Every AF_INET socket lives in the network namespace it was made in. */
int inet_create(struct socket *s, int type, int protocol)
{
    int r = inet_create_type(s, type, protocol);
    if (r) return r;
    struct inet_sock *is = s->sk;
    is->ipo.netns = net_current();
    netns_sock_get(is->ipo.netns);
    return 0;
}

static int inet_create_type(struct socket *s, int type, int protocol)
{
    switch (type) {
    case SOCK_STREAM:
        if (protocol && protocol != IPPROTO_TCP) return -EPROTONOSUPPORT;
        s->protocol = IPPROTO_TCP;
        return tcp_create(s);
    case SOCK_DGRAM:
        if (protocol == IPPROTO_ICMP) return ping_create(s);
        if (protocol && protocol != IPPROTO_UDP) return -EPROTONOSUPPORT;
        s->protocol = IPPROTO_UDP;
        return udp_create(s);
    case SOCK_RAW:
        if (protocol <= 0 || protocol > 255) return -EPROTONOSUPPORT;
        return raw_create(s, protocol);
    }
    return -ESOCKTNOSUPPORT;
}

/* ---- ports ---- */

bool inet_port_free(struct deck *list, struct net_ns *ns, uint32_t laddr, uint16_t port, bool reuse)
{
    for (struct deck_node *n = list->head.next; n != &list->head; n = n->next) {
        struct inet_sock *o = inet_of(n);
        if (!o->bound || o->lport != port || o->ipo.netns != ns) continue;
        if (o->laddr && laddr && o->laddr != laddr) continue;
        if (reuse && o->sock && o->sock->reuseaddr) continue;
        return false;
    }
    return true;
}

uint16_t inet_ephemeral(struct deck *list, struct net_ns *ns, uint32_t laddr)
{
    /* Linux's range: 32768-60999, starting at a random place. */
    uint32_t span = 60999 - 32768 + 1;
    uint32_t start = (uint32_t)(get_random_u64() % span);
    for (uint32_t i = 0; i < span; i++) {
        uint16_t p = (uint16_t)(32768 + (start + i) % span);
        if (inet_port_free(list, ns, laddr, p, false)) return p;
    }
    return 0;
}

/* ---- addresses ---- */

int inet_addr_in(const void *addr, int len, uint32_t *ip, uint16_t *port)
{
    const struct sockaddr_in_k *sin = addr;
    if (len < (int)sizeof(uint16_t)) return -EINVAL;
    if (sin->sin_family != AF_INET) return sin->sin_family == AF_UNSPEC ? -EAFNOSUPPORT : -EAFNOSUPPORT;
    if (len < 8) return -EINVAL;
    *ip = ntohl(sin->sin_addr);
    *port = ntohs(sin->sin_port);
    return 0;
}

void inet_addr_out(void *addr, int *len, uint32_t ip, uint16_t port)
{
    struct sockaddr_in_k *sin = addr;
    memset(sin, 0, sizeof *sin);
    sin->sin_family = AF_INET;
    sin->sin_port = htons(port);
    sin->sin_addr = htonl(ip);
    *len = (int)sizeof *sin;
}

/* ---- options ---- */

static int opt_int(const void *val, int len, int *out)
{
    if (len < (int)sizeof(int)) {
        if (len >= 1) { *out = *(const uint8_t *)val; return 0; }
        return -EINVAL;
    }
    memcpy(out, val, sizeof(int));
    return 0;
}

static int put_int(void *val, int *len, int v)
{
    if (*len < (int)sizeof(int)) return -EINVAL;
    memcpy(val, &v, sizeof v);
    *len = sizeof v;
    return 0;
}

int inet_setsockopt_common(struct socket *s, struct inet_sock *is, int level, int name,
                           const void *val, int len)
{
    (void)s;
    int v = 0;
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_BROADCAST:
            if (opt_int(val, len, &v)) return -EINVAL;
            is->ipo.broadcast = v != 0;
            return 0;
        case SO_BINDTODEVICE: {
            char name_buf[16];
            int n = len < 15 ? len : 15;
            memcpy(name_buf, val, (size_t)n);
            name_buf[n] = 0;
            if (!name_buf[0]) { is->ipo.dev = NULL; return 0; }
            struct netif *d = netif_by_name_ns(is->ipo.netns, name_buf);
            if (!d) return -ENODEV;
            is->ipo.dev = d;
            return 0;
        }
        }
        return -ENOPROTOOPT;
    }
    if (level == IPPROTO_IP) {
        switch (name) {
        case IP_TTL:
            if (opt_int(val, len, &v)) return -EINVAL;
            if (v == -1) v = 64;
            if (v < 1 || v > 255) return -EINVAL;
            is->ipo.ttl = (uint8_t)v;
            return 0;
        case IP_TOS:
            if (opt_int(val, len, &v)) return -EINVAL;
            is->ipo.tos = (uint8_t)v;
            return 0;
        case IP_RECVERR: case IP_MTU_DISCOVER:
        case IP_MULTICAST_IF: case IP_MULTICAST_TTL: case IP_MULTICAST_LOOP:
            return 0;                   /* accepted; nothing to change here */
        }
        return -ENOPROTOOPT;
    }
    return -ENOPROTOOPT;
}

int inet_getsockopt_common(struct socket *s, struct inet_sock *is, int level, int name,
                           void *val, int *len)
{
    (void)s;
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_ERROR: {
            int e = is->err;
            is->err = 0;
            return put_int(val, len, e);
        }
        case SO_BROADCAST: return put_int(val, len, is->ipo.broadcast);
        case SO_BINDTODEVICE: {
            const char *n = is->ipo.dev ? is->ipo.dev->name : "";
            int l = (int)strlen(n) + 1;
            if (*len < l) return -EINVAL;
            memcpy(val, n, (size_t)l);
            *len = l;
            return 0;
        }
        }
        return -ENOPROTOOPT;
    }
    if (level == IPPROTO_IP) {
        switch (name) {
        case IP_TTL: return put_int(val, len, is->ipo.ttl ? is->ipo.ttl : 64);
        case IP_TOS: return put_int(val, len, is->ipo.tos);
        }
    }
    return -ENOPROTOOPT;
}

/* ---- the datagram receive queue ---- */

#define DGRAM_QUEUE_MAX (212992)        /* Linux's default rmem */

static struct dgram_meta *meta_of(struct netbuf *nb) { return (struct dgram_meta *)nb->buf; }

bool dgram_queue(struct inet_sock *is, struct netbuf *nb, uint32_t src, uint16_t sport)
{
    uint32_t limit = is->sock && is->sock->rcvbuf ? (uint32_t)is->sock->rcvbuf : DGRAM_QUEUE_MAX;
    if (is->shut_rd || is->rcvq_bytes + nb->len > limit || (uint32_t)(nb->data - nb->buf) < sizeof(struct dgram_meta)) {
        nb_free(nb);
        return false;
    }
    meta_of(nb)->src = src;
    meta_of(nb)->sport = sport;
    deck_push_back(&is->rcvq, &nb->node);
    is->rcvq_bytes += nb->len;
    wake_up(&is->wq);
    return true;
}

void dgram_purge(struct inet_sock *is)
{
    struct netbuf *nb;
    while ((nb = nb_of(deck_pop_front(&is->rcvq)))) nb_free(nb);
    is->rcvq_bytes = 0;
}

int64_t dgram_recv(struct socket *s, struct inet_sock *is, struct kmsg *m, int flags, bool nonblock,
                   uint32_t skip)
{
    (void)skip;
    for (;;) {
        mutex_lock(&net_lock);
        struct netbuf *nb = nb_of(deck_front(&is->rcvq));
        if (nb) {
            if (!(flags & MSG_PEEK)) {
                deck_remove(&is->rcvq, &nb->node);
                is->rcvq_bytes -= nb->len;
            } else {
                nb = nb_clone(nb);
                if (!nb) { mutex_unlock(&net_lock); return -ENOMEM; }
                meta_of(nb)->src = meta_of(nb_of(deck_front(&is->rcvq)))->src;
                meta_of(nb)->sport = meta_of(nb_of(deck_front(&is->rcvq)))->sport;
            }
            mutex_unlock(&net_lock);
            uint64_t want = m->total;
            uint64_t n = nb->len < want ? nb->len : want;
            int64_t r = kmsg_copy_to(m, nb->data, n);
            if (r >= 0) {
                if (nb->len > want) m->flags_out |= MSG_TRUNC;
                inet_addr_out(m->name, &m->namelen, meta_of(nb)->src, meta_of(nb)->sport);
                if (flags & MSG_TRUNC) r = nb->len;
            }
            nb_free(nb);
            return r;
        }
        int err = is->err;
        if (err) is->err = 0;
        bool shut = is->shut_rd;
        mutex_unlock(&net_lock);
        if (err) return -err;
        if (shut) return 0;
        int w = sk_wait(is, nonblock || (flags & MSG_DONTWAIT), s->rcvtimeo_ms,
                        !deck_empty(&is->rcvq) || is->err || is->shut_rd);
        if (w) return w;
    }
}

uint32_t dgram_poll(struct inet_sock *is, struct poll_table *pt)
{
    poll_wait(pt, &is->wq);
    uint32_t m = POLLOUT | POLLWRNORM;
    if (!deck_empty(&is->rcvq)) m |= POLLIN | POLLRDNORM;
    if (is->err) m |= POLLERR;
    if (is->shut_rd) m |= POLLIN | POLLRDHUP;
    if (is->shut_rd && is->shut_wr) m |= POLLHUP;
    return m;
}
