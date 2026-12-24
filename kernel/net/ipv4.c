/*
 * ipv4.c: IPv4 (RFC 791) and ICMP (RFC 792).
 *
 * Received packets are checked (version, header length, checksum, total
 * length), kept only if they are for one of our addresses or a broadcast,
 * and handed to TCP, UDP, ICMP and any raw sockets.  Fragments are not
 * reassembled: Ditto sends with "don't fragment" and TCP keeps segments
 * within the MTU, so a fragment only comes from a large UDP datagram,
 * which is dropped.  Ditto is a host, not a router: packets for others
 * are dropped too.
 *
 * ICMP: echo requests are answered (so `ping` to Ditto works), echo
 * replies go to ping sockets, and "destination unreachable" is passed to
 * the TCP or UDP socket it is about.  Ditto sends "port unreachable" for
 * UDP datagrams no socket wants, as Linux does.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/net.h>
#include <lib/string.h>

#define IP_HLEN 20
#define IP_DF   0x4000
#define IP_MF   0x2000

static uint16_t ip_ident;

bool ip_is_local(uint32_t addr)
{
    if ((addr >> 24) == 127) return true;
    return netif_by_addr(addr) != NULL;
}

static bool ip_wanted(struct netif *dev, uint32_t dst)
{
    if (dst == INADDR_BROADCAST) return true;
    if (dev->flags & IFF_LOOPBACK) return true;
    if (dev->broadcast && dst == dev->broadcast) return true;
    if (!dev->addr) return true;        /* unconfigured (DHCP): take everything */
    return ip_is_local(dst);
}

void ip_input(struct netif *dev, struct netbuf *nb)
{
    if (nb->len < IP_HLEN) goto bad;
    uint8_t *h = nb->data;
    uint32_t hl = (uint32_t)(h[0] & 0xF) * 4;
    uint32_t total = get_be16(h + 2);
    if ((h[0] >> 4) != 4 || hl < IP_HLEN || total < hl || total > nb->len) goto bad;
    if (csum_fold(csum_add(0, h, hl)) != 0) goto bad;
    nb->len = total;                    /* drop Ethernet padding */
    nb->nh = h;
    uint16_t frag = get_be16(h + 6);
    uint32_t src = get_be32(h + 12), dst = get_be32(h + 16);
    uint8_t proto = h[9];
    if ((frag & IP_MF) || (frag & 0x1FFF) || !ip_wanted(dev, dst)) {
        nb_free(nb);
        return;
    }
    raw_input(nb, proto, src, dst);    /* raw sockets get a copy, header and all */
    nb_pull(nb, hl);
    switch (proto) {
    case IPPROTO_ICMP: icmp_input(dev, nb, src, dst); return;
    case IPPROTO_UDP: udp_input(nb, src, dst); return;
    case IPPROTO_TCP: tcp_input(nb, src, dst); return;
    }
    nb_free(nb);
    return;
bad:
    dev->stats.rx_errors++;
    nb_free(nb);
}

/* Where a datagram to dst leaves (and the next hop), honouring a socket's
 * bound device; NULL if nowhere. */
static struct netif *out_dev(uint32_t dst, const struct ip_opts *o, uint32_t *hop_out)
{
    uint32_t hop;
    struct netif *dev;
    if (o && o->netns) {
        /* a namespace of its own: its loopback, once up with an address,
         * for 127.0.0.0/8, and nowhere else */
        struct netif *l = netns_lo(o->netns);
        *hop_out = dst;
        if ((o->dev && o->dev != l) || (dst >> 24) != 127 || !(l->flags & IFF_UP) || !l->addr) return NULL;
        return l;
    }
    if (o && o->dev) {
        dev = o->dev;
        hop = dst;
        /* A broadcast stays a broadcast on the link, even when the
         * default route goes out of the same card (DHCP renewing). */
        if (dst != INADDR_BROADCAST && !(dev->broadcast && dst == dev->broadcast)) {
            uint32_t via;
            struct netif *r = route_lookup(dst, &via);
            if (r == dev) hop = via;
        }
    } else if (dst == INADDR_BROADCAST) {
        /* Limited broadcast: out of the first interface that is up (DHCP
         * uses this before anything is configured). */
        dev = NULL;
        for (int i = 1; i < 64 && !dev; i++) {
            struct netif *d = netif_by_index(i);
            if (d && !(d->flags & IFF_LOOPBACK) && (d->flags & IFF_UP)) dev = d;
        }
        hop = dst;
    } else {
        dev = route_lookup(dst, &hop);
    }
    *hop_out = hop;
    return dev;
}

uint32_t ip_source(uint32_t dst, const struct ip_opts *o)
{
    uint32_t hop;
    struct netif *dev = out_dev(dst, o, &hop);
    if (!dev) return 0;
    return (dev->flags & IFF_LOOPBACK) ? dst : dev->addr;
}

/* Options that send a reply out the way a packet came in: into the
 * namespace of the loopback it arrived on. */
static const struct ip_opts *reply_opts(struct netif *dev, struct ip_opts *tmp)
{
    if (!dev || !dev->netns) return NULL;
    memset(tmp, 0, sizeof *tmp);
    tmp->netns = dev->netns;
    return tmp;
}

int ip_output(struct netbuf *nb, uint32_t src, uint32_t dst, uint8_t proto, const struct ip_opts *o)
{
    uint32_t hop;
    struct netif *dev = out_dev(dst, o, &hop);
    if (!dev) {
        nb_free(nb);
        return -ENETUNREACH;
    }
    if (!src) src = (dev->flags & IFF_LOOPBACK) ? dst : dev->addr;
    if (nb->len + IP_HLEN > dev->mtu) {
        nb_free(nb);
        return -EMSGSIZE;
    }
    uint8_t *h = nb_push(nb, IP_HLEN);
    nb->nh = h;
    h[0] = 0x45;
    h[1] = o ? o->tos : 0;
    put_be16(h + 2, (uint16_t)nb->len);
    put_be16(h + 4, ip_ident++);
    put_be16(h + 6, IP_DF);
    h[8] = o && o->ttl ? o->ttl : 64;
    h[9] = proto;
    put_be16(h + 10, 0);
    put_be32(h + 12, src);
    put_be32(h + 16, dst);
    put_be16(h + 10, csum_fold(csum_add(0, h, IP_HLEN)));
    if (dev->flags & IFF_LOOPBACK) return netif_xmit(dev, nb);
    return eth_output_ip(dev, nb, hop);
}

/* ---- ICMP ---- */

#define ICMP_ECHOREPLY   0
#define ICMP_UNREACH     3
#define ICMP_ECHO        8
#define ICMP_TIMXCEED    11

void ping_input(struct netbuf *nb, uint32_t src, uint32_t dst);

static void icmp_error_to_socket(struct netbuf *nb, uint8_t type, uint8_t code)
{
    /* The quoted packet: its IP header and the first 8 bytes of its payload. */
    if (nb->len < 8 + IP_HLEN + 8) return;
    uint8_t *q = nb->data + 8;
    uint32_t qhl = (uint32_t)(q[0] & 0xF) * 4;
    if (nb->len < 8 + qhl + 8) return;
    uint8_t proto = q[9];
    uint32_t qsrc = get_be32(q + 12), qdst = get_be32(q + 16);
    uint16_t sport = get_be16(q + qhl), dport = get_be16(q + qhl + 2);
    int err;
    if (type == ICMP_UNREACH)
        err = code == 3 ? ECONNREFUSED : code == 4 ? EMSGSIZE : code == 0 ? ENETUNREACH : EHOSTUNREACH;
    else
        err = EHOSTUNREACH;
    struct net_ns *ns = nb->dev ? nb->dev->netns : NULL;
    if (proto == IPPROTO_UDP) udp_icmp_error(ns, qsrc, sport, qdst, dport, err);
    else if (proto == IPPROTO_TCP) tcp_icmp_error(ns, qsrc, sport, qdst, dport, err);
}

void icmp_input(struct netif *dev, struct netbuf *nb, uint32_t src, uint32_t dst)
{
    if (nb->len < 8 || csum_fold(csum_add(0, nb->data, nb->len)) != 0) {
        dev->stats.rx_errors++;
        nb_free(nb);
        return;
    }
    uint8_t type = nb->data[0], code = nb->data[1];
    switch (type) {
    case ICMP_ECHO: {
        if (dst == INADDR_BROADCAST || (dev->broadcast && dst == dev->broadcast)) break;
        struct netbuf *r = nb_alloc(NB_HEADROOM);
        if (!r) break;
        memcpy(nb_put(r, nb->len), nb->data, nb->len);
        r->data[0] = ICMP_ECHOREPLY;
        put_be16(r->data + 2, 0);
        put_be16(r->data + 2, csum_fold(csum_add(0, r->data, r->len)));
        struct ip_opts ro;
        ip_output(r, dst, src, IPPROTO_ICMP, reply_opts(dev, &ro));
        break;
    }
    case ICMP_ECHOREPLY:
        ping_input(nb, src, dst);
        return;
    case ICMP_UNREACH: case ICMP_TIMXCEED:
        icmp_error_to_socket(nb, type, code);
        break;
    }
    nb_free(nb);
}

void icmp_send_unreach(struct netbuf *orig, uint8_t code)
{
    /* orig->nh is the offending packet's IP header; never answer a broadcast. */
    uint8_t *ih = orig->nh;
    if (!ih) return;
    uint32_t src = get_be32(ih + 12), dst = get_be32(ih + 16);
    struct net_ns *ns = orig->dev ? orig->dev->netns : NULL;
    if (dst == INADDR_BROADCAST || !netns_addr_local(ns, dst)) return;
    uint32_t hl = (uint32_t)(ih[0] & 0xF) * 4;
    uint32_t qlen = hl + 8;
    uint32_t have = (uint32_t)(orig->data + orig->len - ih);
    if (have < qlen) qlen = have;
    struct netbuf *r = nb_alloc(NB_HEADROOM);
    if (!r) return;
    uint8_t *p = nb_put(r, 8 + qlen);
    memset(p, 0, 8);
    p[0] = ICMP_UNREACH;
    p[1] = code;
    memcpy(p + 8, ih, qlen);
    put_be16(p + 2, csum_fold(csum_add(0, p, 8 + qlen)));
    struct ip_opts ro;
    ip_output(r, dst, src, IPPROTO_ICMP, reply_opts(orig->dev, &ro));
}
