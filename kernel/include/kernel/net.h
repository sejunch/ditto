/*
 * net.h: Ditto's network stack (kernel/net).
 *
 * The pieces, bottom up:
 *
 *   netbuf    one packet in one buffer, with room in front for headers
 *   netif     an interface: "lo", or "eth0" from virtio-net; IPv4 address,
 *             netmask and gateway, counters
 *   netd      a kernel thread that does all protocol work: drivers queue
 *             received frames (net_rx, from interrupts), netd takes them
 *             under net_lock and runs Ethernet, ARP, IPv4, ICMP, UDP and
 *             TCP, and every protocol timer
 *   sockets   the BSD socket API over AF_INET (TCP, UDP, ping and raw
 *             ICMP) and AF_UNIX (stream, datagram and seqpacket, with file
 *             descriptor passing), as in Linux
 *
 * One mutex, net_lock, guards every protocol structure.  Interrupt
 * handlers never take it: they only queue frames.  A system call that has
 * to wait drops the lock and sleeps on the socket's wait queue; its wake
 * condition reads plain fields without the lock and the call checks again
 * under it.
 *
 * Addresses and ports are kept in host byte order inside the stack and
 * converted at the wire and at the socket API.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_NET_H
#define KERNEL_NET_H

#include <kernel/deck.h>
#include <kernel/spinlock.h>
#include <kernel/types.h>
#include <kernel/wait.h>

/* ---- byte order ---- */

static inline uint16_t htons(uint16_t x) { return (uint16_t)(x << 8 | x >> 8); }
static inline uint16_t ntohs(uint16_t x) { return htons(x); }
static inline uint32_t htonl(uint32_t x) { return __builtin_bswap32(x); }
static inline uint32_t ntohl(uint32_t x) { return __builtin_bswap32(x); }

static inline uint16_t get_be16(const void *p)
{
    const uint8_t *b = p;
    return (uint16_t)(b[0] << 8 | b[1]);
}
static inline uint32_t get_be32(const void *p)
{
    const uint8_t *b = p;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
static inline void put_be16(void *p, uint16_t v)
{
    uint8_t *b = p;
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}
static inline void put_be32(void *p, uint32_t v)
{
    uint8_t *b = p;
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

/* The Internet checksum (RFC 1071): add into a running sum, then fold. */
uint32_t csum_add(uint32_t sum, const void *data, size_t len);
uint16_t csum_fold(uint32_t sum);
/* The TCP/UDP pseudo-header sum. */
uint32_t csum_pseudo(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len);

/* ---- packets ---- */

#define NB_SIZE     2048            /* whole allocation */
#define NB_HEADROOM 128             /* room for Ethernet + IPv4 + TCP headers */

struct netif;

struct netbuf {
    struct deck_node node;
    struct netif *dev;              /* received on, or to be sent on */
    uint8_t *data;                  /* current start (moves as headers come and go) */
    uint32_t len;
    uint32_t seq;                   /* TCP: sequence number of data[0] (queues) */
    uint8_t *nh;                    /* network header, once parsed */
    uint8_t buf[];
};

#define NB_CAPACITY (NB_SIZE - (uint32_t)sizeof(struct netbuf))

struct netbuf *nb_alloc(uint32_t headroom);   /* empty, data at buf + headroom */
void nb_free(struct netbuf *nb);
static inline uint8_t *nb_push(struct netbuf *nb, uint32_t n) { nb->data -= n; nb->len += n; return nb->data; }
static inline uint8_t *nb_pull(struct netbuf *nb, uint32_t n) { nb->data += n; nb->len -= n; return nb->data; }
static inline uint8_t *nb_put(struct netbuf *nb, uint32_t n) { uint8_t *p = nb->data + nb->len; nb->len += n; return p; }
static inline uint32_t nb_tailroom(const struct netbuf *nb) { return (uint32_t)(nb->buf + NB_CAPACITY - (nb->data + nb->len)); }
struct netbuf *nb_clone(const struct netbuf *nb);
static inline struct netbuf *nb_of(struct deck_node *n)
{
    return n ? (struct netbuf *)((char *)n - __builtin_offsetof(struct netbuf, node)) : NULL;
}

/* ---- interfaces ---- */

#define IFF_UP          0x1
#define IFF_BROADCAST   0x2
#define IFF_LOOPBACK    0x8
#define IFF_RUNNING     0x40
#define IFF_MULTICAST   0x1000

struct netif_stats {
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes;
    uint64_t rx_errors, tx_errors, rx_dropped, tx_dropped;
};

struct netif;
struct netif_ops {
    /* Send one frame (Ethernet header included unless IFF_LOOPBACK).  The
     * driver owns nb from here on. */
    int (*xmit)(struct netif *dev, struct netbuf *nb);
};

struct netif {
    char name[16];
    int index;
    uint32_t flags;                 /* IFF_* */
    uint32_t mtu;
    uint8_t mac[6];
    uint32_t addr, netmask, broadcast;  /* 0 until configured */
    const struct netif_ops *ops;
    void *priv;
    struct netif_stats stats;
    struct deck_node node;
    struct net_ns *netns;           /* a network namespace's own loopback; NULL: the machine's */
};

/* ---- network namespaces (core.c) ----
 *
 * The first namespace has the machine's interfaces.  Every other one has
 * only a loopback of its own, down and without an address until it is set
 * up (bubblewrap does that through netlink): its sockets reach 127.0.0.0/8
 * through that loopback and nothing else, and find, and are found by, only
 * the sockets of the same namespace.  A socket keeps the namespace it was
 * made in (ip_opts.netns), whoever holds it later. */
struct net_ns;
struct net_ns *net_current(void);           /* the caller's; NULL for the first */
struct netif *netns_lo(struct net_ns *ns);  /* NULL for the first */
/* May a socket of ns use addr as its own (bind, an arriving packet's dst)? */
bool netns_addr_local(struct net_ns *ns, uint32_t addr);
/* An interface by name or index as ns sees it */
struct netif *netif_by_name_ns(struct net_ns *ns, const char *name);
struct netif *netif_by_index_ns(struct net_ns *ns, int index);
void netns_sock_get(struct net_ns *ns);
void netns_sock_put(struct net_ns *ns);
/* nsproxy.c: a new namespace's loopback; and its end (the memory goes once
 * no packet in the receive queue names it) */
int netns_net_init(struct net_ns *ns);
void netns_net_free(struct net_ns *ns);

int netif_register(struct netif *dev);
/* The next free Ethernet name, eth0, eth1, ... (shared by every driver). */
void netif_eth_name(char *buf, size_t n);
struct netif *netif_by_name(const char *name);
struct netif *netif_by_index(int index);
struct netif *netif_by_addr(uint32_t addr);
void netif_foreach(void (*fn)(struct netif *dev, void *arg), void *arg);
extern struct netif *loopback_dev;

/* A received frame (driver context, interrupts allowed off): queue it for netd. */
void net_rx(struct netif *dev, struct netbuf *nb);
/* Transmit with the counters kept (net_lock held). */
int netif_xmit(struct netif *dev, struct netbuf *nb);

/* ---- the big lock and the protocol thread ---- */

extern struct mutex net_lock;
void net_init(void);                /* loopback, netd; called once at boot */
void virtio_net_init(void);         /* network cards (drivers/virtio_net.c) */
void e1000_init(void);              /* Intel PRO/1000 cards (drivers/e1000.c) */
uint64_t net_now_ms(void);          /* monotonic milliseconds */
/* Ask netd to run the protocol timers soon (net_lock held or not). */
void net_timers_kick(void);

/* ---- routes (a small table; the default route has mask 0) ---- */

struct route {
    uint32_t dst, mask, gateway;
    struct netif *dev;
    bool used;
};
#define NR_ROUTES 16
extern struct route routes[NR_ROUTES];
int route_add(uint32_t dst, uint32_t mask, uint32_t gw, struct netif *dev);
int route_del(uint32_t dst, uint32_t mask);
/* Pick the interface and next hop for dst; NULL if there is no route. */
struct netif *route_lookup(uint32_t dst, uint32_t *next_hop);
/* The source address to use towards dst (0 if unroutable). */
uint32_t route_source(uint32_t dst);
/* Set an interface's address (and the matching network route). */
void netif_set_addr(struct netif *dev, uint32_t addr, uint32_t mask);

/* ---- Ethernet and ARP ---- */

#define ETH_HLEN    14
#define ETH_P_IP    0x0800
#define ETH_P_ARP   0x0806

void eth_input(struct netif *dev, struct netbuf *nb);
/* Send an IPv4 packet to next_hop on dev: resolves the address with ARP
 * (holding the packet meanwhile) and adds the Ethernet header. */
int eth_output_ip(struct netif *dev, struct netbuf *nb, uint32_t next_hop);
void arp_timer(void);
bool arp_busy(void);                /* a resolution or pending packet is waiting on the timer */
struct sbuf;
void arp_describe(struct sbuf *s);  /* /proc/net/arp */

/* ---- IPv4 ---- */

#define IPPROTO_IP      0
#define IPPROTO_ICMP    1
#define IPPROTO_TCP     6
#define IPPROTO_UDP     17
#define IPPROTO_RAW     255

#define INADDR_ANY       0u
#define INADDR_BROADCAST 0xFFFFFFFFu
#define INADDR_LOOPBACK  0x7F000001u

struct ip_opts {
    uint8_t ttl, tos;
    struct netif *dev;              /* SO_BINDTODEVICE (or NULL) */
    bool broadcast;                 /* SO_BROADCAST */
    struct net_ns *netns;           /* the socket's network namespace (NULL: the first) */
};

void ip_input(struct netif *dev, struct netbuf *nb);
/* nb holds the transport payload; adds the IPv4 header and sends.
 * src 0 means "pick one".  Consumes nb. */
int ip_output(struct netbuf *nb, uint32_t src, uint32_t dst, uint8_t proto, const struct ip_opts *o);
/* The source address ip_output would give a datagram to dst (0: none).
 * Callers that checksum a pseudo-header must use the same one. */
uint32_t ip_source(uint32_t dst, const struct ip_opts *o);
bool ip_is_local(uint32_t addr);
void icmp_input(struct netif *dev, struct netbuf *nb, uint32_t src, uint32_t dst);
/* An ICMP error about a packet we sent (port unreachable and so on). */
void icmp_send_unreach(struct netbuf *orig, uint8_t code);

/* ---- per-protocol entry points (net_lock held) ---- */

void udp_input(struct netbuf *nb, uint32_t src, uint32_t dst);
void tcp_input(struct netbuf *nb, uint32_t src, uint32_t dst);
void raw_input(struct netbuf *nb, uint8_t proto, uint32_t src, uint32_t dst);
void udp_icmp_error(struct net_ns *ns, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, int err);
void tcp_icmp_error(struct net_ns *ns, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, int err);
bool tcp_timer(void);               /* true if any TCP timer is still armed */
void tcp_describe(struct sbuf *s);  /* /proc/net/tcp */
void udp_describe(struct sbuf *s);  /* /proc/net/udp */
void unix_describe(struct sbuf *s); /* /proc/net/unix */
void netif_describe(struct sbuf *s);   /* /proc/net/dev */
void route_describe(struct sbuf *s);   /* /proc/net/route */

/* ---- sockets ---- */

#define AF_UNSPEC   0
#define AF_UNIX     1
#define AF_INET     2
#define AF_INET6    10
#define AF_NETLINK  16
#define AF_PACKET   17

#define SOCK_STREAM     1
#define SOCK_DGRAM      2
#define SOCK_RAW        3
#define SOCK_SEQPACKET  5
#define SOCK_TYPE_MASK  0xF
#define SOCK_NONBLOCK   04000
#define SOCK_CLOEXEC    02000000

#define MSG_OOB         0x1
#define MSG_PEEK        0x2
#define MSG_DONTROUTE   0x4
#define MSG_CTRUNC      0x8
#define MSG_TRUNC       0x20
#define MSG_DONTWAIT    0x40
#define MSG_EOR         0x80
#define MSG_WAITALL     0x100
#define MSG_NOSIGNAL    0x4000
#define MSG_MORE        0x8000
#define MSG_CMSG_CLOEXEC 0x40000000

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

#define SOL_SOCKET  1
#define SO_DEBUG        1
#define SO_REUSEADDR    2
#define SO_TYPE         3
#define SO_ERROR        4
#define SO_DONTROUTE    5
#define SO_BROADCAST    6
#define SO_SNDBUF       7
#define SO_RCVBUF       8
#define SO_KEEPALIVE    9
#define SO_OOBINLINE    10
#define SO_LINGER       13
#define SO_REUSEPORT    15
#define SO_PASSCRED     16
#define SO_PEERCRED     17
#define SO_RCVLOWAT     18
#define SO_SNDLOWAT     19
#define SO_RCVTIMEO     20
#define SO_SNDTIMEO     21
#define SO_BINDTODEVICE 25
#define SO_TIMESTAMP    29
#define SO_ACCEPTCONN   30
#define SO_SNDBUFFORCE  32
#define SO_RCVBUFFORCE  33
#define SO_PROTOCOL     38
#define SO_DOMAIN       39

#define SCM_RIGHTS      1
#define SCM_CREDENTIALS 2

#define TCP_NODELAY     1
#define TCP_MAXSEG      2
#define TCP_CORK        3
#define TCP_KEEPIDLE    4
#define TCP_KEEPINTVL   5
#define TCP_KEEPCNT     6
#define TCP_INFO        11
#define TCP_QUICKACK    12

#define IP_TOS          1
#define IP_TTL          2
#define IP_HDRINCL      3
#define IP_RECVERR      11
#define IP_MTU_DISCOVER 10
#define IP_MULTICAST_IF   32
#define IP_MULTICAST_TTL  33
#define IP_MULTICAST_LOOP 34

#define POLLRDHUP 0x2000

/* The sockaddr forms the stack understands, as user space lays them out. */
struct sockaddr_in_k {
    uint16_t sin_family;
    uint16_t sin_port;              /* network order */
    uint32_t sin_addr;              /* network order */
    uint8_t zero[8];
};

#define UNIX_PATH_MAX 108
struct sockaddr_un_k {
    uint16_t sun_family;
    char sun_path[UNIX_PATH_MAX];
};

#define SOCKADDR_MAX 128
struct ucred_k {
    int32_t pid;
    uint32_t uid, gid;
};

struct socket;
struct poll_table;
struct file;

/* A message as the protocols see it: data in an iovec array (user or
 * kernel memory), an address, and control data in a kernel buffer. */
struct iovec_k {
    void *base;
    uint64_t len;
};

struct kmsg {
    struct iovec_k *iov;
    int iovcnt;
    bool user;                      /* iov points into user memory */
    int iov_idx;                    /* iterator */
    uint64_t iov_off;
    uint64_t total;                 /* sum of the lengths */
    uint8_t name[SOCKADDR_MAX];     /* send: destination; recv: source */
    int namelen;                    /* 0: none */
    uint8_t *control;               /* send: the caller's cmsgs; recv: room to fill */
    uint64_t controllen;            /* recv: room in, used out */
    int flags_out;                  /* recv: MSG_TRUNC, MSG_CTRUNC ... */
    bool cloexec;                   /* recv: MSG_CMSG_CLOEXEC */
};

/* Copy up to n bytes between the message's iovecs and a kernel buffer,
 * advancing the iterator; returns bytes copied or -EFAULT. */
int64_t kmsg_copy_from(struct kmsg *m, void *dst, uint64_t n);
int64_t kmsg_copy_to(struct kmsg *m, const void *src, uint64_t n);
static inline uint64_t kmsg_left(const struct kmsg *m)
{
    uint64_t left = 0;
    for (int i = m->iov_idx; i < m->iovcnt; i++)
        left += m->iov[i].len - (i == m->iov_idx ? m->iov_off : 0);
    return left;
}

struct proto_ops {
    int (*bind)(struct socket *s, const void *addr, int len);
    int (*connect)(struct socket *s, const void *addr, int len, bool nonblock);
    int (*listen)(struct socket *s, int backlog);
    /* A new connected socket (its ops set); *out is filled. */
    int (*accept)(struct socket *s, struct socket *newsock, bool nonblock);
    int64_t (*sendmsg)(struct socket *s, struct kmsg *m, int flags, bool nonblock);
    int64_t (*recvmsg)(struct socket *s, struct kmsg *m, int flags, bool nonblock);
    int (*shutdown)(struct socket *s, int how);
    uint32_t (*poll)(struct socket *s, struct poll_table *pt);
    int (*getname)(struct socket *s, void *addr, int *len, bool peer);
    int (*setsockopt)(struct socket *s, int level, int name, const void *val, int len);
    int (*getsockopt)(struct socket *s, int level, int name, void *val, int *len);
    int64_t (*ioctl)(struct socket *s, uint32_t cmd, uint64_t arg);
    void (*release)(struct socket *s);
};

struct socket {
    int family, type, protocol;
    const struct proto_ops *ops;
    void *sk;                       /* the protocol's own state */
    struct file *file;
    uint64_t rcvtimeo_ms, sndtimeo_ms;  /* 0: forever */
    bool reuseaddr, keepalive, passcred;
    int rcvbuf, sndbuf;
};

/* sys_socket.c */
struct socket *socket_of(struct file *f);   /* NULL if f is not a socket */
/* Wrap a socket in a file and a descriptor; returns the fd or -errno (and
 * then releases the socket). */
int socket_install(struct socket *s, uint32_t flags);
/* The wait for a blocking call: the timeout in ticks (0 = forever). */
uint64_t sock_timeout_ticks(uint64_t ms);
void sock_sigpipe(void);

/* Socket families' constructors (fill s->ops and s->sk). */
int inet_create(struct socket *s, int type, int protocol);
int unix_create(struct socket *s, int type, int protocol);
int unix_socketpair(struct socket *a, struct socket *b);
int netlink_create(struct socket *s, int type, int protocol);   /* in a network namespace of its own */

/* Interface ioctls (SIOC*), shared by every socket. */
int64_t net_ioctl(uint32_t cmd, uint64_t arg);

#endif
