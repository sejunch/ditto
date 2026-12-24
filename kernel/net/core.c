/*
 * core.c: packet buffers, checksums, interfaces, routes, the loopback
 * device and netd, the thread that runs every protocol.
 *
 * Drivers call net_rx() from their interrupt handlers; it puts the frame
 * on a deck and wakes netd.  netd takes frames off the front, one at a
 * time, and hands each to Ethernet (or straight to IPv4 for loopback)
 * with net_lock held.  Between frames, and whenever a protocol timer is
 * due, it runs the timers.  Doing everything in one thread keeps the
 * protocols simple (one lock, no work in interrupts) and keeps the order
 * of packets the order they arrived in.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/net.h>
#include <kernel/nsproxy.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <lib/format.h>
#include <lib/string.h>
#include "../fs/proc/procfs.h"

struct mutex net_lock = MUTEX_INIT(net_lock);

uint64_t net_now_ms(void) { return clock_monotonic_ns() / 1000000; }

/* ---- packet buffers ---- */

struct netbuf *nb_alloc(uint32_t headroom)
{
    struct netbuf *nb = kmalloc(NB_SIZE);
    if (!nb) return NULL;
    deck_node_init(&nb->node);
    nb->dev = NULL;
    nb->data = nb->buf + headroom;
    nb->len = 0;
    nb->seq = 0;
    nb->nh = NULL;
    return nb;
}

void nb_free(struct netbuf *nb)
{
    if (nb) kfree(nb);
}

struct netbuf *nb_clone(const struct netbuf *nb)
{
    struct netbuf *c = nb_alloc((uint32_t)(nb->data - nb->buf));
    if (!c) return NULL;
    memcpy(c->data, nb->data, nb->len);
    c->len = nb->len;
    c->dev = nb->dev;
    c->seq = nb->seq;
    c->nh = nb->nh ? c->data + (nb->nh - nb->data) : NULL;
    return c;
}

/* ---- checksums ---- */

uint32_t csum_add(uint32_t sum, const void *data, size_t len)
{
    const uint8_t *p = data;
    uint64_t s = sum;
    while (len >= 2) {
        s += (uint32_t)(p[0] << 8 | p[1]);
        p += 2;
        len -= 2;
    }
    if (len) s += (uint32_t)p[0] << 8;
    while (s >> 32) s = (s & 0xFFFFFFFF) + (s >> 32);
    return (uint32_t)s;
}

uint16_t csum_fold(uint32_t sum)
{
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

uint32_t csum_pseudo(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len)
{
    uint64_t s = (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + len;
    while (s >> 32) s = (s & 0xFFFFFFFF) + (s >> 32);
    return (uint32_t)s;
}

/* ---- interfaces ---- */

static struct deck ifaces = DECK_INIT(ifaces);
static int next_index = 1;
struct netif *loopback_dev;

static struct netif *if_of(struct deck_node *n)
{
    return (struct netif *)((char *)n - __builtin_offsetof(struct netif, node));
}

void netif_eth_name(char *buf, size_t n)
{
    static int next_eth;
    snprintf(buf, n, "eth%d", __atomic_fetch_add(&next_eth, 1, __ATOMIC_RELAXED));
}

int netif_register(struct netif *dev)
{
    mutex_lock(&net_lock);
    dev->index = next_index++;
    deck_push_back(&ifaces, &dev->node);
    mutex_unlock(&net_lock);
    printk("net: %s (%02x:%02x:%02x:%02x:%02x:%02x, MTU %u)\n", dev->name, dev->mac[0], dev->mac[1],
           dev->mac[2], dev->mac[3], dev->mac[4], dev->mac[5], dev->mtu);
    return 0;
}

struct netif *netif_by_name(const char *name)
{
    for (struct deck_node *n = ifaces.head.next; n != &ifaces.head; n = n->next)
        if (!strcmp(if_of(n)->name, name)) return if_of(n);
    return NULL;
}

struct netif *netif_by_index(int index)
{
    for (struct deck_node *n = ifaces.head.next; n != &ifaces.head; n = n->next)
        if (if_of(n)->index == index) return if_of(n);
    return NULL;
}

struct netif *netif_by_addr(uint32_t addr)
{
    for (struct deck_node *n = ifaces.head.next; n != &ifaces.head; n = n->next)
        if (if_of(n)->addr == addr && addr) return if_of(n);
    return NULL;
}

void netif_foreach(void (*fn)(struct netif *dev, void *arg), void *arg)
{
    for (struct deck_node *n = ifaces.head.next; n != &ifaces.head; n = n->next)
        fn(if_of(n), arg);
}

int netif_xmit(struct netif *dev, struct netbuf *nb)
{
    if (!(dev->flags & IFF_UP)) {
        dev->stats.tx_dropped++;
        nb_free(nb);
        return -ENETDOWN;
    }
    uint32_t len = nb->len;
    int r = dev->ops->xmit(dev, nb);
    if (r == 0) {
        dev->stats.tx_packets++;
        dev->stats.tx_bytes += len;
    } else {
        dev->stats.tx_errors++;
    }
    return r;
}

/* ---- routes ---- */

struct route routes[NR_ROUTES];

int route_add(uint32_t dst, uint32_t mask, uint32_t gw, struct netif *dev)
{
    dst &= mask;
    struct route *free = NULL;
    for (int i = 0; i < NR_ROUTES; i++) {
        struct route *r = &routes[i];
        if (r->used && r->dst == dst && r->mask == mask) {
            if (r->gateway == gw && r->dev == dev) return -EEXIST;
            r->gateway = gw;            /* replace, as `route add` over an old one */
            r->dev = dev;
            return 0;
        }
        if (!r->used && !free) free = r;
    }
    if (!free) return -ENOBUFS;
    *free = (struct route){ dst, mask, gw, dev, true };
    return 0;
}

int route_del(uint32_t dst, uint32_t mask)
{
    for (int i = 0; i < NR_ROUTES; i++)
        if (routes[i].used && routes[i].dst == (dst & mask) && routes[i].mask == mask) {
            routes[i].used = false;
            return 0;
        }
    return -ESRCH;
}

static int prefix_len(uint32_t mask) { return mask ? 32 - __builtin_ctz(mask) : 0; }

struct netif *route_lookup(uint32_t dst, uint32_t *next_hop)
{
    if ((dst >> 24) == 127) {
        *next_hop = dst;
        return loopback_dev;
    }
    struct netif *own = netif_by_addr(dst);
    if (own) {                          /* our own address on another interface: loop it */
        *next_hop = dst;
        return loopback_dev;
    }
    struct route *best = NULL;
    for (int i = 0; i < NR_ROUTES; i++) {
        struct route *r = &routes[i];
        if (!r->used || (dst & r->mask) != r->dst || !(r->dev->flags & IFF_UP)) continue;
        if (!best || prefix_len(r->mask) > prefix_len(best->mask)) best = r;
    }
    if (!best) return NULL;
    *next_hop = best->gateway ? best->gateway : dst;
    return best->dev;
}

uint32_t route_source(uint32_t dst)
{
    uint32_t hop;
    struct netif *dev = route_lookup(dst, &hop);
    if (!dev) return 0;
    if (dev == loopback_dev) return (dst >> 24) == 127 ? dst : dst;
    return dev->addr;
}

void netif_set_addr(struct netif *dev, uint32_t addr, uint32_t mask)
{
    if (dev->addr && dev->netmask) route_del(dev->addr & dev->netmask, dev->netmask);
    dev->addr = addr;
    dev->netmask = mask;
    dev->broadcast = addr ? (addr | ~mask) : 0;
    if (addr && dev != loopback_dev && mask) route_add(addr & mask, mask, 0, dev);
}

/* ---- loopback ---- */

static int lo_xmit(struct netif *dev, struct netbuf *nb)
{
    net_rx(dev, nb);                    /* comes back through netd, after this packet's sender */
    return 0;
}

static const struct netif_ops lo_ops = { .xmit = lo_xmit };
static struct netif lo = {
    .name = "lo",
    .flags = IFF_UP | IFF_LOOPBACK | IFF_RUNNING,
    .mtu = 1500,
    .ops = &lo_ops,
};

/* ---- network namespaces (see net.h) ---- */

struct netif *netns_lo(struct net_ns *ns) { return ns ? ns->lo : NULL; }

bool netns_addr_local(struct net_ns *ns, uint32_t addr)
{
    if (!ns) return ip_is_local(addr);
    struct netif *l = ns->lo;
    return (addr >> 24) == 127 && l->addr && (l->flags & IFF_UP);
}

struct netif *netif_by_name_ns(struct net_ns *ns, const char *name)
{
    if (!ns) return netif_by_name(name);
    return !strcmp(name, "lo") ? ns->lo : NULL;
}

struct netif *netif_by_index_ns(struct net_ns *ns, int index)
{
    if (!ns) return netif_by_index(index);
    return index == 1 ? ns->lo : NULL;
}

int netns_net_init(struct net_ns *ns)
{
    struct netif *l = kzalloc(sizeof *l);
    if (!l) return -ENOMEM;
    strlcpy(l->name, "lo", sizeof l->name);
    l->index = 1;
    l->flags = IFF_LOOPBACK;            /* down, no address, as Linux makes it */
    l->mtu = 65536;
    l->ops = &lo_ops;
    l->netns = ns;
    deck_node_init(&l->node);
    ns->lo = l;
    return 0;
}

/* Namespaces whose last reference went: netd frees them between packets,
 * after dropping whatever of theirs is still queued (net_rx). */
static spinlock_t dead_lock = SPINLOCK_INIT("netns dead");
static struct net_ns *dead[64];
static int ndead;
static struct wait_queue netd_wq;

void netns_net_free(struct net_ns *ns)
{
    uint64_t f = spin_lock_irqsave(&dead_lock);
    if (ndead < (int)(sizeof dead / sizeof dead[0])) {
        dead[ndead++] = ns;
    }
    spin_unlock_irqrestore(&dead_lock, f);
    /* (more than that at once: kept, a loopback's worth of memory each) */
    wake_up(&netd_wq);
}

/* ---- the receive queue and netd ---- */

static spinlock_t rxq_lock = SPINLOCK_INIT("net rx");
static struct deck rxq = DECK_INIT(rxq);
static struct wait_queue netd_wq = WAIT_QUEUE_INIT(netd_wq);

/* netd, between packets: free the namespaces that went, and any packet
 * still queued on their loopbacks. */
static void reap_dead_netns(void)
{
    for (;;) {
        uint64_t f = spin_lock_irqsave(&dead_lock);
        struct net_ns *ns = ndead ? dead[--ndead] : NULL;
        spin_unlock_irqrestore(&dead_lock, f);
        if (!ns) return;
        struct deck gone = DECK_INIT(gone);
        f = spin_lock_irqsave(&rxq_lock);
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &rxq) {
            struct netbuf *nb = nb_of(pos);
            if (nb->dev == ns->lo) {
                deck_remove(&rxq, pos);
                deck_push_back(&gone, pos);
            }
        }
        spin_unlock_irqrestore(&rxq_lock, f);
        struct netbuf *nb;
        while ((nb = nb_of(deck_pop_front(&gone)))) nb_free(nb);
        kfree(ns->lo);
        kfree(ns);
    }
}

static volatile bool timers_due;
#define RXQ_MAX 512

void net_rx(struct netif *dev, struct netbuf *nb)
{
    nb->dev = dev;
    uint64_t f = spin_lock_irqsave(&rxq_lock);
    if (deck_count(&rxq) >= RXQ_MAX) {
        spin_unlock_irqrestore(&rxq_lock, f);
        dev->stats.rx_dropped++;
        nb_free(nb);
        return;
    }
    deck_push_back(&rxq, &nb->node);
    spin_unlock_irqrestore(&rxq_lock, f);
    wake_up(&netd_wq);
}

void net_timers_kick(void)
{
    timers_due = true;
    wake_up(&netd_wq);
}

static struct netbuf *rx_take(void)
{
    uint64_t f = spin_lock_irqsave(&rxq_lock);
    struct netbuf *nb = nb_of(deck_pop_front(&rxq));
    spin_unlock_irqrestore(&rxq_lock, f);
    return nb;
}

static void deliver(struct netbuf *nb)
{
    struct netif *dev = nb->dev;
    dev->stats.rx_packets++;
    dev->stats.rx_bytes += nb->len;
    if (!(dev->flags & IFF_UP)) {
        dev->stats.rx_dropped++;
        nb_free(nb);
    } else if (dev->flags & IFF_LOOPBACK) {
        ip_input(dev, nb);
    } else {
        eth_input(dev, nb);
    }
}

#define TIMER_PERIOD_MS 20

static void netd(void *arg)
{
    (void)arg;
    uint64_t next_timer = net_now_ms() + TIMER_PERIOD_MS;
    bool armed = true;
    for (;;) {
        reap_dead_netns();
        struct netbuf *nb;
        int batch = 0;
        while (batch < 64 && (nb = rx_take())) {
            mutex_lock(&net_lock);
            deliver(nb);
            mutex_unlock(&net_lock);
            batch++;
        }
        uint64_t now = net_now_ms();
        if (timers_due || now >= next_timer) {
            timers_due = false;
            mutex_lock(&net_lock);
            arp_timer();
            armed = tcp_timer();
            armed = arp_busy() || armed;
            mutex_unlock(&net_lock);
            next_timer = now + TIMER_PERIOD_MS;
        }
        if (batch == 64) continue;
        /* Sleep until a frame comes, or the next timer if one is armed. */
        prepare_to_wait(&netd_wq, TASK_SLEEPING);
        if (deck_empty(&rxq) && !timers_due && !__atomic_load_n(&ndead, __ATOMIC_RELAXED)) {
            if (armed) {
                uint64_t ms = next_timer > net_now_ms() ? next_timer - net_now_ms() : 0;
                if (ms) schedule_timeout(ms_to_ticks(ms));
            } else {
                schedule();
                next_timer = net_now_ms();
            }
        }
        finish_wait(&netd_wq);
    }
}

void net_init(void)
{
    loopback_dev = &lo;
    netif_register(&lo);
    lo.addr = INADDR_LOOPBACK;
    lo.netmask = 0xFF000000;
    kthread_run(netd, NULL, "netd");
}

/* ---- messages: iovec iteration ---- */

static int64_t kmsg_copy(struct kmsg *m, void *kbuf, uint64_t n, bool to_msg)
{
    uint64_t done = 0;
    while (done < n && m->iov_idx < m->iovcnt) {
        struct iovec_k *v = &m->iov[m->iov_idx];
        uint64_t room = v->len - m->iov_off;
        if (!room) {
            m->iov_idx++;
            m->iov_off = 0;
            continue;
        }
        uint64_t k = n - done < room ? n - done : room;
        uint8_t *p = (uint8_t *)v->base + m->iov_off;
        int r = to_msg ? vfs_copy_out(p, (const uint8_t *)kbuf + done, k, m->user)
                       : vfs_copy_in((uint8_t *)kbuf + done, p, k, m->user);
        if (r) return done ? (int64_t)done : -EFAULT;
        done += k;
        m->iov_off += k;
    }
    return (int64_t)done;
}

int64_t kmsg_copy_from(struct kmsg *m, void *dst, uint64_t n) { return kmsg_copy(m, dst, n, false); }
int64_t kmsg_copy_to(struct kmsg *m, const void *src, uint64_t n) { return kmsg_copy(m, (void *)src, n, true); }

/* ---- /proc/net ---- */

static void dev_line(struct netif *d, void *arg)
{
    struct sbuf *s = arg;
    sb_printf(s, "%6s: %7lu %7lu %4lu %4lu    0     0          0         0 %8lu %7lu %4lu %4lu    0     0       0          0\n",
              d->name, (unsigned long)d->stats.rx_bytes, (unsigned long)d->stats.rx_packets,
              (unsigned long)d->stats.rx_errors, (unsigned long)d->stats.rx_dropped,
              (unsigned long)d->stats.tx_bytes, (unsigned long)d->stats.tx_packets,
              (unsigned long)d->stats.tx_errors, (unsigned long)d->stats.tx_dropped);
}

void netif_describe(struct sbuf *s)
{
    sb_printf(s, "Inter-|   Receive                                                |  Transmit\n"
                 " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n");
    struct net_ns *ns = net_current();          /* the reader's network */
    mutex_lock(&net_lock);
    if (ns) dev_line(ns->lo, s);
    else netif_foreach(dev_line, s);
    mutex_unlock(&net_lock);
}

void route_describe(struct sbuf *s)
{
    sb_printf(s, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n");
    if (net_current()) return;                  /* a namespace of its own: no such routes */
    mutex_lock(&net_lock);
    for (int i = 0; i < NR_ROUTES; i++) {
        struct route *r = &routes[i];
        if (!r->used) continue;
        /* Linux prints the addresses as the raw (network-order) word in hex. */
        sb_printf(s, "%s\t%08X\t%08X\t%04X\t0\t0\t0\t%08X\t0\t0\t0\n", r->dev->name,
                  htonl(r->dst), htonl(r->gateway), 0x1 | (r->gateway ? 0x2 : 0), htonl(r->mask));
    }
    mutex_unlock(&net_lock);
}
