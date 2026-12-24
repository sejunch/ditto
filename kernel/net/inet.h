/*
 * inet.h: what the AF_INET protocols share (private to kernel/net).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_NET_INET_H
#define KERNEL_NET_INET_H

#include <kernel/net.h>

/* The common part of every AF_INET socket; the protocols embed it first. */
struct inet_sock {
    struct socket *sock;            /* NULL once the descriptor is closed (TCP lingers) */
    int proto;                      /* IPPROTO_TCP, _UDP, _ICMP (ping) or raw */
    bool raw;
    uint32_t laddr, raddr;          /* host order; 0 = any / none */
    uint16_t lport, rport;          /* host order */
    bool bound, connected;
    struct ip_opts ipo;
    int err;                        /* SO_ERROR, positive errno */
    bool shut_rd, shut_wr;
    struct wait_queue wq;           /* readers, writers, connectors, acceptors */
    struct deck_node node;          /* in the protocol's socket list */
    /* datagram sockets: received packets, each with its sender in seq/len */
    struct deck rcvq;
    uint32_t rcvq_bytes;
};

static inline struct inet_sock *inet_of(struct deck_node *n)
{
    return (struct inet_sock *)((char *)n - __builtin_offsetof(struct inet_sock, node));
}

/* What a datagram carries along in the receive queue: its sender. */
struct dgram_meta {
    uint32_t src;
    uint16_t sport;
};

/* Port allocation: true if (proto, lport) on laddr is free for a new bind. */
bool inet_port_free(struct deck *list, struct net_ns *ns, uint32_t laddr, uint16_t port, bool reuse);
uint16_t inet_ephemeral(struct deck *list, struct net_ns *ns, uint32_t laddr);

/* sockaddr_in <-> host order */
int inet_addr_in(const void *addr, int len, uint32_t *ip, uint16_t *port);
void inet_addr_out(void *addr, int *len, uint32_t ip, uint16_t port);

/* Generic socket options for AF_INET (SOL_SOCKET and IPPROTO_IP). */
int inet_setsockopt_common(struct socket *s, struct inet_sock *is, int level, int name,
                           const void *val, int len);
int inet_getsockopt_common(struct socket *s, struct inet_sock *is, int level, int name,
                           void *val, int *len);

/* Wait on is->wq for cond, with the socket's timeout; nonblock gives
 * -EAGAIN at once.  Called without net_lock.  0, -EAGAIN (timed out),
 * or -ERESTARTSYS/-EINTR. */
#define sk_wait(is, nonblock, tmo_ms, cond) ({                          \
    int __r = 0;                                                        \
    if (nonblock) __r = -EAGAIN;                                        \
    else if (!(tmo_ms)) __r = wait_event_interruptible(&(is)->wq, (cond)); \
    else {                                                              \
        int64_t __l = wait_event_timeout(&(is)->wq, (cond), sock_timeout_ticks(tmo_ms)); \
        __r = __l > 0 ? 0 : __l == 0 ? -EAGAIN : -EINTR;                \
    }                                                                   \
    __r;                                                                \
})

extern const struct proto_ops udp_ops, ping_ops, raw_ops, tcp_ops;
int udp_create(struct socket *s);
int ping_create(struct socket *s);
int raw_create(struct socket *s, int protocol);
int tcp_create(struct socket *s);

/* datagram helpers shared by UDP, ping and raw */
int64_t dgram_recv(struct socket *s, struct inet_sock *is, struct kmsg *m, int flags, bool nonblock,
                   uint32_t skip);
uint32_t dgram_poll(struct inet_sock *is, struct poll_table *pt);
bool dgram_queue(struct inet_sock *is, struct netbuf *nb, uint32_t src, uint16_t sport);
void dgram_purge(struct inet_sock *is);

#endif
