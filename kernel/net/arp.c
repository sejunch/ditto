/*
 * arp.c: Ethernet framing and ARP (RFC 826).
 *
 * The cache holds 64 entries.  An address being resolved keeps up to
 * four packets waiting for it; the request is sent again every second,
 * three times, and then the waiting packets are dropped (TCP will try
 * again; a UDP sender has lost a datagram, as with any network).  Known
 * entries live 5 minutes.  Requests for our address are answered, and an
 * ARP packet from a host we already know refreshes its entry.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/net.h>
#include <kernel/printk.h>
#include <lib/format.h>
#include <lib/string.h>
#include "../fs/proc/procfs.h"

#define ARP_ENTRIES     64
#define ARP_PENDING_MAX 4
#define ARP_LIFE_MS     (5 * 60 * 1000)
#define ARP_RETRY_MS    1000
#define ARP_TRIES       3

struct arp_entry {
    uint32_t ip;
    struct netif *dev;
    uint8_t mac[6];
    bool used, resolved;
    int tries;
    uint64_t when;                  /* resolved: learnt at; else: last request */
    struct deck pending;
};

static struct arp_entry cache[ARP_ENTRIES];
static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static struct arp_entry *arp_find(struct netif *dev, uint32_t ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (cache[i].used && cache[i].ip == ip && cache[i].dev == dev) return &cache[i];
    return NULL;
}

static void drop_pending(struct arp_entry *e)
{
    struct netbuf *nb;
    while ((nb = nb_of(deck_pop_front(&e->pending)))) {
        e->dev->stats.tx_dropped++;
        nb_free(nb);
    }
}

static struct arp_entry *arp_new(struct netif *dev, uint32_t ip)
{
    struct arp_entry *victim = NULL;
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (!cache[i].used) { victim = &cache[i]; break; }
        if (cache[i].resolved && (!victim || cache[i].when < victim->when)) victim = &cache[i];
    }
    if (!victim) return NULL;
    if (victim->used) drop_pending(victim);
    memset(victim, 0, sizeof *victim);
    victim->used = true;
    victim->ip = ip;
    victim->dev = dev;
    deck_init(&victim->pending);
    return victim;
}

static int eth_send(struct netif *dev, struct netbuf *nb, const uint8_t *dst, uint16_t type)
{
    uint8_t *h = nb_push(nb, ETH_HLEN);
    memcpy(h, dst, 6);
    memcpy(h + 6, dev->mac, 6);
    put_be16(h + 12, type);
    /* Ethernet's minimum frame is 60 bytes before the CRC. */
    if (nb->len < 60) {
        memset(nb->data + nb->len, 0, 60 - nb->len);
        nb->len = 60;
    }
    return netif_xmit(dev, nb);
}

static void arp_send(struct netif *dev, uint16_t op, const uint8_t *tmac, uint32_t tip,
                     const uint8_t *eth_dst)
{
    struct netbuf *nb = nb_alloc(NB_HEADROOM);
    if (!nb) return;
    uint8_t *a = nb_put(nb, 28);
    put_be16(a, 1);                     /* Ethernet */
    put_be16(a + 2, ETH_P_IP);
    a[4] = 6;
    a[5] = 4;
    put_be16(a + 6, op);
    memcpy(a + 8, dev->mac, 6);
    put_be32(a + 14, dev->addr);
    memcpy(a + 18, tmac, 6);
    put_be32(a + 24, tip);
    eth_send(dev, nb, eth_dst, ETH_P_ARP);
}

static void arp_request(struct arp_entry *e)
{
    static const uint8_t zero[6];
    e->tries++;
    e->when = net_now_ms();
    arp_send(e->dev, 1, zero, e->ip, bcast);
}

/* Learn (or refresh) ip -> mac and send whatever was waiting for it. */
static void arp_learn(struct netif *dev, uint32_t ip, const uint8_t *mac, bool create)
{
    struct arp_entry *e = arp_find(dev, ip);
    if (!e) {
        if (!create) return;
        e = arp_new(dev, ip);
        if (!e) return;
    }
    memcpy(e->mac, mac, 6);
    e->resolved = true;
    e->when = net_now_ms();
    struct netbuf *nb;
    while ((nb = nb_of(deck_pop_front(&e->pending))))
        eth_send(dev, nb, e->mac, ETH_P_IP);
}

static void arp_input(struct netif *dev, struct netbuf *nb)
{
    if (nb->len < 28) goto out;
    uint8_t *a = nb->data;
    if (get_be16(a) != 1 || get_be16(a + 2) != ETH_P_IP || a[4] != 6 || a[5] != 4) goto out;
    uint16_t op = get_be16(a + 6);
    uint32_t sip = get_be32(a + 14), tip = get_be32(a + 24);
    bool for_us = dev->addr && tip == dev->addr;
    if (sip) arp_learn(dev, sip, a + 8, for_us);
    if (op == 1 && for_us) arp_send(dev, 2, a + 8, sip, a + 8);
out:
    nb_free(nb);
}

void eth_input(struct netif *dev, struct netbuf *nb)
{
    if (nb->len < ETH_HLEN) {
        dev->stats.rx_errors++;
        nb_free(nb);
        return;
    }
    uint8_t *h = nb->data;
    bool to_us = !memcmp(h, dev->mac, 6) || !memcmp(h, bcast, 6) || (h[0] & 1);
    uint16_t type = get_be16(h + 12);
    nb_pull(nb, ETH_HLEN);
    if (!to_us) {
        nb_free(nb);
        return;
    }
    if (type == ETH_P_IP) ip_input(dev, nb);
    else if (type == ETH_P_ARP) arp_input(dev, nb);
    else nb_free(nb);
}

int eth_output_ip(struct netif *dev, struct netbuf *nb, uint32_t next_hop)
{
    if (next_hop == INADDR_BROADCAST || (dev->broadcast && next_hop == dev->broadcast))
        return eth_send(dev, nb, bcast, ETH_P_IP);
    struct arp_entry *e = arp_find(dev, next_hop);
    if (e && e->resolved) return eth_send(dev, nb, e->mac, ETH_P_IP);
    if (!e) {
        e = arp_new(dev, next_hop);
        if (!e) {
            nb_free(nb);
            return -ENOBUFS;
        }
        arp_request(e);
        net_timers_kick();
    }
    if (deck_count(&e->pending) >= ARP_PENDING_MAX) {
        struct netbuf *old = nb_of(deck_pop_front(&e->pending));
        dev->stats.tx_dropped++;
        nb_free(old);
    }
    deck_push_back(&e->pending, &nb->node);
    return 0;
}

void arp_timer(void)
{
    uint64_t now = net_now_ms();
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct arp_entry *e = &cache[i];
        if (!e->used) continue;
        if (e->resolved) {
            if (now - e->when > ARP_LIFE_MS) e->used = false;
        } else if (now - e->when >= ARP_RETRY_MS) {
            if (e->tries >= ARP_TRIES) {
                drop_pending(e);
                e->used = false;
            } else {
                arp_request(e);
            }
        }
    }
}

bool arp_busy(void)
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (cache[i].used && !cache[i].resolved) return true;
    return false;
}

void arp_describe(struct sbuf *s)
{
    sb_printf(s, "IP address       HW type     Flags       HW address            Mask     Device\n");
    if (net_current()) return;                  /* a namespace of its own: no neighbours */
    mutex_lock(&net_lock);
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct arp_entry *e = &cache[i];
        if (!e->used) continue;
        char ip[16];
        snprintf(ip, sizeof ip, "%u.%u.%u.%u", e->ip >> 24, (e->ip >> 16) & 255, (e->ip >> 8) & 255, e->ip & 255);
        sb_printf(s, "%-16s 0x1         0x%x         %02x:%02x:%02x:%02x:%02x:%02x     *        %s\n",
                  ip, e->resolved ? 2 : 0, e->mac[0], e->mac[1], e->mac[2], e->mac[3], e->mac[4],
                  e->mac[5], e->dev->name);
    }
    mutex_unlock(&net_lock);
}
