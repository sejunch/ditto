/*
 * tcp.c: TCP (RFC 9293), as a host needs it.
 *
 * What is here:
 *   - the whole state machine: active and passive open (and simultaneous
 *     open), orderly close from either side and both, RST, TIME_WAIT
 *   - a 64 KiB send ring and a 64 KiB receive ring per connection; the
 *     receive window is what is free in the ring
 *   - retransmission with a measured RTO (Jacobson/Karels, RFC 6298),
 *     exponential backoff, and giving up after 8 tries (5 for a SYN)
 *   - congestion control: slow start, congestion avoidance and fast
 *     retransmit with fast recovery (Reno, RFC 5681)
 *   - out-of-order segments are kept (up to 64) and used when the gap fills
 *   - delayed ACKs (every second full segment, or after 40 ms), Nagle
 *     (off with TCP_NODELAY), zero-window probing, the MSS option
 *   - challenge ACKs for out-of-window SYN and RST (RFC 5961)
 *
 * Not here: window scaling, SACK, timestamps, urgent data, keepalive
 * probes.  None is needed to talk to any TCP; they only help on fast,
 * long paths.
 *
 * Everything runs with net_lock held: segments arrive through netd, and
 * the socket calls take the lock themselves.  A connection whose
 * descriptor is closed lives on (sock == NULL) until its close finishes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/random.h>
#include <kernel/slab.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>
#include <lib/format.h>
#include <lib/string.h>
#include "inet.h"
#include "../fs/proc/procfs.h"

#define TCP_HLEN 20

#define TH_FIN 0x01
#define TH_SYN 0x02
#define TH_RST 0x04
#define TH_PSH 0x08
#define TH_ACK 0x10
#define TH_URG 0x20

enum tcp_state {
    TCP_CLOSED, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTABLISHED,
    TCP_FIN_WAIT_1, TCP_FIN_WAIT_2, TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK, TCP_TIME_WAIT,
};

/* Linux's numbering, for /proc/net/tcp. */
static const uint8_t linux_state[] = {
    [TCP_CLOSED] = 7, [TCP_LISTEN] = 10, [TCP_SYN_SENT] = 2, [TCP_SYN_RCVD] = 3,
    [TCP_ESTABLISHED] = 1, [TCP_FIN_WAIT_1] = 4, [TCP_FIN_WAIT_2] = 5, [TCP_CLOSE_WAIT] = 8,
    [TCP_CLOSING] = 11, [TCP_LAST_ACK] = 9, [TCP_TIME_WAIT] = 6,
};

#define BUF_SIZE        65536u          /* both rings; a power of two */
#define WIN_MAX         65535u
#define DEFAULT_MSS     536u
#define RTO_INITIAL     1000u
#define RTO_MIN         200u
#define RTO_MAX         60000u
#define DELACK_MS       40u
#define TIME_WAIT_MS    30000u
#define FIN_WAIT_2_MS   60000u
#define MAX_RETRIES     8
#define MAX_SYN_RETRIES 5
#define OOO_MAX         64

#define SEQ_LT(a, b) ((int32_t)((a) - (b)) < 0)
#define SEQ_LE(a, b) ((int32_t)((a) - (b)) <= 0)
#define SEQ_GT(a, b) ((int32_t)((a) - (b)) > 0)
#define SEQ_GE(a, b) ((int32_t)((a) - (b)) >= 0)

struct tcp_sock {
    struct inet_sock in;            /* first */
    enum tcp_state state;

    /* send side */
    uint32_t iss, snd_una, snd_nxt, snd_wnd, snd_wl1, snd_wl2;
    bool syn_unacked;               /* our SYN is in snd_una..snd_nxt */
    uint8_t *sbuf;
    uint32_t sb_head, sb_len;       /* ring position and bytes of seq snd_buf_seq.. */
    uint32_t snd_buf_seq;           /* sequence number of sbuf's first byte */
    bool fin_queued, fin_sent, fin_acked;
    uint32_t fin_seq;
    uint32_t mss;                   /* what we send in one segment */
    uint32_t cwnd, ssthresh;
    int dupacks;
    bool in_recovery;
    uint32_t recover;

    /* round trip and retransmission */
    uint32_t srtt8, rttvar4, rto;   /* ms; srtt << 3, rttvar << 2 */
    bool rtt_timing;
    uint32_t rtt_seq;
    uint64_t rtt_start;
    uint64_t rto_at;                /* 0: not armed */
    int retries;

    /* receive side */
    uint32_t irs, rcv_nxt;
    uint8_t *rbuf;
    uint32_t rb_head, rb_len;
    uint32_t adv_wnd;               /* the window we last advertised */
    bool fin_rcvd;
    struct deck ooo;
    bool ack_now;
    int unacked_segs;
    uint64_t delack_at;

    uint64_t timewait_at, finwait2_at;

    /* listening */
    struct tcp_sock *parent;        /* SYN_RCVD or not yet accepted */
    struct deck acceptq;            /* established, waiting for accept() */
    struct deck_node child_node;
    int backlog, nchildren;

    bool nodelay, cork;
};

static struct deck tcp_socks = DECK_INIT(tcp_socks);

static struct tcp_sock *tsk(struct socket *s) { return s->sk; }
static struct tcp_sock *tcp_of(struct deck_node *n) { return (struct tcp_sock *)inet_of(n); }
static struct tcp_sock *child_of(struct deck_node *n)
{
    return (struct tcp_sock *)((char *)n - __builtin_offsetof(struct tcp_sock, child_node));
}

static uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }

/* ---- life and death ---- */

static struct tcp_sock *tcp_alloc(void)
{
    struct tcp_sock *tp = kzalloc(sizeof *tp);
    if (!tp) return NULL;
    tp->sbuf = vmalloc(BUF_SIZE);
    tp->rbuf = vmalloc(BUF_SIZE);
    if (!tp->sbuf || !tp->rbuf) {
        if (tp->sbuf) vfree(tp->sbuf);
        if (tp->rbuf) vfree(tp->rbuf);
        kfree(tp);
        return NULL;
    }
    tp->in.proto = IPPROTO_TCP;
    wait_queue_init(&tp->in.wq);
    deck_init(&tp->in.rcvq);
    deck_init(&tp->ooo);
    deck_init(&tp->acceptq);
    deck_node_init(&tp->child_node);
    tp->mss = DEFAULT_MSS;
    tp->rto = RTO_INITIAL;
    tp->state = TCP_CLOSED;
    tp->adv_wnd = WIN_MAX;
    deck_push_back(&tcp_socks, &tp->in.node);
    return tp;
}

static void tcp_free(struct tcp_sock *tp)
{
    deck_remove(&tcp_socks, &tp->in.node);
    struct netbuf *nb;
    while ((nb = nb_of(deck_pop_front(&tp->ooo)))) nb_free(nb);
    vfree(tp->sbuf);
    vfree(tp->rbuf);
    netns_sock_put(tp->in.ipo.netns);
    kfree(tp);
}

static void tcp_set_state(struct tcp_sock *tp, enum tcp_state st)
{
    tp->state = st;
    if (st == TCP_TIME_WAIT) {
        tp->timewait_at = net_now_ms() + TIME_WAIT_MS;
        tp->rto_at = 0;
        net_timers_kick();
    }
    if (st == TCP_FIN_WAIT_2 && !tp->in.sock) {
        tp->finwait2_at = net_now_ms() + FIN_WAIT_2_MS;
        net_timers_kick();
    }
    wake_up(&tp->in.wq);
    if (tp->parent) wake_up(&tp->parent->in.wq);
}

/* Done with the connection: free it now if nobody holds it, else leave it
 * CLOSED for the descriptor to find.  Returns true if it was freed. */
static bool tcp_done(struct tcp_sock *tp)
{
    tp->state = TCP_CLOSED;
    tp->rto_at = tp->delack_at = tp->timewait_at = tp->finwait2_at = 0;
    wake_up(&tp->in.wq);
    if (tp->parent) {
        struct tcp_sock *p = tp->parent;
        if (deck_node_linked(&tp->child_node)) deck_remove(&p->acceptq, &tp->child_node);
        p->nchildren--;
        tp->parent = NULL;
        tcp_free(tp);
        return true;
    }
    if (!tp->in.sock) {
        tcp_free(tp);
        return true;
    }
    return false;
}

/* ---- sending segments ---- */

static uint32_t rcv_space(const struct tcp_sock *tp) { return min32(WIN_MAX, BUF_SIZE - 1 - tp->rb_len); }

static void ring_read(const uint8_t *ring, uint32_t head, uint32_t off, void *dst, uint32_t n)
{
    uint32_t p = (head + off) & (BUF_SIZE - 1);
    uint32_t first = min32(n, BUF_SIZE - p);
    memcpy(dst, ring + p, first);
    memcpy((uint8_t *)dst + first, ring, n - first);
}

static void ring_write(uint8_t *ring, uint32_t head, uint32_t off, const void *src, uint32_t n)
{
    uint32_t p = (head + off) & (BUF_SIZE - 1);
    uint32_t first = min32(n, BUF_SIZE - p);
    memcpy(ring + p, src, first);
    memcpy(ring, (const uint8_t *)src + first, n - first);
}

/* One segment: flags, and len bytes of data from the send ring starting
 * at sequence number seq. */
static int tcp_xmit(struct tcp_sock *tp, uint32_t seq, uint8_t flags, uint32_t len)
{
    struct netbuf *nb = nb_alloc(NB_HEADROOM);
    if (!nb) return -ENOBUFS;
    uint32_t optlen = (flags & TH_SYN) ? 4 : 0;
    uint8_t *h = nb_put(nb, TCP_HLEN + optlen + len);
    put_be16(h, tp->in.lport);
    put_be16(h + 2, tp->in.rport);
    put_be32(h + 4, seq);
    put_be32(h + 8, (flags & TH_ACK) ? tp->rcv_nxt : 0);
    h[12] = (uint8_t)(((TCP_HLEN + optlen) / 4) << 4);
    h[13] = flags;
    uint32_t wnd = rcv_space(tp);
    put_be16(h + 14, (uint16_t)wnd);
    put_be16(h + 16, 0);
    put_be16(h + 18, 0);
    if (optlen) {
        uint32_t hop;
        struct netif *dev = route_lookup(tp->in.raddr, &hop);
        uint32_t mtu = dev ? dev->mtu : 576;
        h[20] = 2;                      /* MSS */
        h[21] = 4;
        put_be16(h + 22, (uint16_t)(mtu - 40));
    }
    if (len) ring_read(tp->sbuf, tp->sb_head, seq - tp->snd_buf_seq, h + TCP_HLEN + optlen, len);
    put_be16(h + 16, csum_fold(csum_add(csum_pseudo(tp->in.laddr, tp->in.raddr, IPPROTO_TCP,
                                                    (uint16_t)nb->len), h, nb->len)));
    if (flags & TH_ACK) {
        tp->adv_wnd = wnd;
        tp->ack_now = false;
        tp->unacked_segs = 0;
        tp->delack_at = 0;
    }
    return ip_output(nb, tp->in.laddr, tp->in.raddr, IPPROTO_TCP, &tp->in.ipo);
}

static void tcp_send_ack(struct tcp_sock *tp) { tcp_xmit(tp, tp->snd_nxt, TH_ACK, 0); }

/* A reset or ACK for a segment that has no connection here (RFC 9293 3.10.7.1). */
static void tcp_reply_rst(struct net_ns *ns, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport,
                          uint32_t seq, uint32_t ack, uint8_t flags)
{
    struct netbuf *nb = nb_alloc(NB_HEADROOM);
    if (!nb) return;
    uint8_t *h = nb_put(nb, TCP_HLEN);
    memset(h, 0, TCP_HLEN);
    put_be16(h, dport);
    put_be16(h + 2, sport);
    put_be32(h + 4, seq);
    put_be32(h + 8, ack);
    h[12] = (TCP_HLEN / 4) << 4;
    h[13] = flags;
    put_be16(h + 16, csum_fold(csum_add(csum_pseudo(dst, src, IPPROTO_TCP, TCP_HLEN), h, TCP_HLEN)));
    struct ip_opts o = { .netns = ns };     /* back into the namespace it came from */
    ip_output(nb, dst, src, IPPROTO_TCP, ns ? &o : NULL);
}

static void arm_rto(struct tcp_sock *tp)
{
    tp->rto_at = net_now_ms() + tp->rto;
    net_timers_kick();
}

/* Send what the windows allow: new data, then our FIN once everything
 * before it has gone. */
static void tcp_output(struct tcp_sock *tp)
{
    if (tp->state != TCP_ESTABLISHED && tp->state != TCP_CLOSE_WAIT &&
        tp->state != TCP_FIN_WAIT_1 && tp->state != TCP_LAST_ACK && tp->state != TCP_CLOSING)
        return;
    for (;;) {
        uint32_t data_end = tp->snd_buf_seq + tp->sb_len;
        uint32_t sent_end = SEQ_LT(tp->snd_nxt, data_end) ? tp->snd_nxt : data_end;
        if (tp->fin_sent) sent_end = data_end;
        uint32_t unsent = data_end - sent_end;
        uint32_t in_flight = tp->snd_nxt - tp->snd_una;
        uint32_t wnd = min32(tp->snd_wnd, tp->cwnd);
        if (unsent && !tp->fin_sent) {
            uint32_t room = wnd > in_flight ? wnd - in_flight : 0;
            if (!room) {
                /* Zero window and nothing in flight: probe with one byte. */
                if (tp->snd_wnd == 0 && in_flight == 0) {
                    tcp_xmit(tp, tp->snd_nxt, TH_ACK | TH_PSH, 1);
                    tp->snd_nxt++;
                    if (!tp->rto_at) arm_rto(tp);
                }
                return;
            }
            uint32_t seg = min32(min32(unsent, tp->mss), room);
            /* Nagle: hold a small segment while data is unacknowledged. */
            if (seg < tp->mss && seg == unsent && in_flight && (!tp->nodelay || tp->cork) && !tp->fin_queued)
                return;
            if (seg < tp->mss && tp->cork && !tp->fin_queued) return;
            uint8_t fl = TH_ACK;
            if (seg == unsent) fl |= TH_PSH;
            if (!tp->rtt_timing) {
                tp->rtt_timing = true;
                tp->rtt_seq = tp->snd_nxt + seg;
                tp->rtt_start = net_now_ms();
            }
            tcp_xmit(tp, tp->snd_nxt, fl, seg);
            tp->snd_nxt += seg;
            if (!tp->rto_at) arm_rto(tp);
            continue;
        }
        if (tp->fin_queued && !tp->fin_sent && !unsent) {
            tp->fin_seq = tp->snd_nxt;
            tcp_xmit(tp, tp->snd_nxt, TH_FIN | TH_ACK, 0);
            tp->snd_nxt++;
            tp->fin_sent = true;
            if (!tp->rto_at) arm_rto(tp);
        }
        return;
    }
}

/* Retransmit the first unacknowledged segment. */
static void tcp_retransmit_first(struct tcp_sock *tp)
{
    if (tp->syn_unacked) {
        tcp_xmit(tp, tp->iss, tp->state == TCP_SYN_RCVD ? TH_SYN | TH_ACK : TH_SYN, 0);
        return;
    }
    uint32_t data_end = tp->snd_buf_seq + tp->sb_len;
    if (SEQ_LT(tp->snd_una, data_end)) {
        uint32_t n = min32(min32(tp->mss, data_end - tp->snd_una), tp->snd_nxt - tp->snd_una);
        if (!n) n = 1;
        tcp_xmit(tp, tp->snd_una, TH_ACK | TH_PSH, n);
    } else if (tp->fin_sent && !tp->fin_acked) {
        tcp_xmit(tp, tp->fin_seq, TH_FIN | TH_ACK, 0);
    }
}

/* ---- timers ---- */

static void rto_fired(struct tcp_sock *tp)
{
    tp->rto_at = 0;
    if (tp->snd_una == tp->snd_nxt) return;
    int limit = tp->syn_unacked ? MAX_SYN_RETRIES : MAX_RETRIES;
    if (tp->snd_wnd != 0 || tp->syn_unacked) tp->retries++;
    if (tp->retries > limit) {
        tp->in.err = ETIMEDOUT;
        if (tp->state != TCP_SYN_SENT && tp->state != TCP_SYN_RCVD)
            tcp_reply_rst(tp->in.ipo.netns, tp->in.raddr, tp->in.rport, tp->in.laddr, tp->in.lport, 0,
                          tp->snd_nxt, TH_RST);
        tcp_done(tp);
        return;
    }
    uint32_t flight = tp->snd_nxt - tp->snd_una;
    tp->ssthresh = max32(flight / 2, 2 * tp->mss);
    tp->cwnd = tp->mss;
    tp->in_recovery = false;
    tp->dupacks = 0;
    tp->rtt_timing = false;             /* Karn: no samples from retransmissions */
    tp->rto = min32(tp->rto * 2, RTO_MAX);
    tcp_retransmit_first(tp);
    arm_rto(tp);
}

bool tcp_timer(void)
{
    uint64_t now = net_now_ms();
    bool armed = false;
    struct deck_node *n = tcp_socks.head.next;
    while (n != &tcp_socks.head) {
        struct tcp_sock *tp = tcp_of(n);
        n = n->next;                    /* tp may be freed below */
        if (tp->timewait_at && now >= tp->timewait_at) {
            tcp_done(tp);
            continue;
        }
        if (tp->finwait2_at && now >= tp->finwait2_at) {
            tcp_done(tp);
            continue;
        }
        if (tp->rto_at && now >= tp->rto_at) {
            rto_fired(tp);
            if (tp->state == TCP_CLOSED && !tp->in.sock) continue;   /* freed */
        }
        if (tp->delack_at && now >= tp->delack_at) tcp_send_ack(tp);
        if (tp->rto_at || tp->delack_at || tp->timewait_at || tp->finwait2_at) armed = true;
    }
    return armed;
}

/* ---- round-trip time (RFC 6298) ---- */

static void rtt_sample(struct tcp_sock *tp, uint32_t m)
{
    if (!m) m = 1;
    if (!tp->srtt8) {
        tp->srtt8 = m << 3;
        tp->rttvar4 = m << 1;
    } else {
        int32_t delta = (int32_t)m - (int32_t)(tp->srtt8 >> 3);
        tp->srtt8 = (uint32_t)((int32_t)tp->srtt8 + delta);
        if (delta < 0) delta = -delta;
        delta -= (int32_t)(tp->rttvar4 >> 2);
        tp->rttvar4 = (uint32_t)((int32_t)tp->rttvar4 + delta);
    }
    uint32_t rto = (tp->srtt8 >> 3) + max32(10, tp->rttvar4);
    tp->rto = min32(max32(rto, RTO_MIN), RTO_MAX);
}

/* ---- receiving ---- */

/* Parse the options of a SYN: the peer's MSS. */
static uint32_t syn_mss(const uint8_t *h, uint32_t hl)
{
    uint32_t i = TCP_HLEN;
    while (i < hl) {
        uint8_t kind = h[i];
        if (kind == 0) break;
        if (kind == 1) { i++; continue; }
        if (i + 1 >= hl) break;
        uint8_t l = h[i + 1];
        if (l < 2 || i + l > hl) break;
        if (kind == 2 && l == 4) return get_be16(h + i + 2);
        i += l;
    }
    return DEFAULT_MSS;
}

static void set_mss(struct tcp_sock *tp, uint32_t peer)
{
    uint32_t hop;
    struct netif *dev = route_lookup(tp->in.raddr, &hop);
    uint32_t ours = (dev ? dev->mtu : 576) - 40;
    tp->mss = max32(min32(peer, ours), 64);
    tp->cwnd = min32(4 * tp->mss, max32(2 * tp->mss, 4380));   /* RFC 3390 */
    tp->ssthresh = WIN_MAX;
}

/* Append in-order bytes to the receive ring. */
static uint32_t rcv_append(struct tcp_sock *tp, const uint8_t *data, uint32_t len)
{
    uint32_t room = BUF_SIZE - 1 - tp->rb_len;
    if (len > room) len = room;
    ring_write(tp->rbuf, tp->rb_head, tp->rb_len, data, len);
    tp->rb_len += len;
    tp->rcv_nxt += len;
    return len;
}

struct ooo_meta { bool fin; };
static struct ooo_meta *ooo_meta(struct netbuf *nb) { return (struct ooo_meta *)nb->buf; }

static void got_fin(struct tcp_sock *tp)
{
    tp->rcv_nxt++;
    tp->fin_rcvd = true;
    tp->ack_now = true;
    switch (tp->state) {
    case TCP_SYN_RCVD: case TCP_ESTABLISHED: tcp_set_state(tp, TCP_CLOSE_WAIT); break;
    case TCP_FIN_WAIT_1: tcp_set_state(tp, tp->fin_acked ? TCP_TIME_WAIT : TCP_CLOSING); break;
    case TCP_FIN_WAIT_2: tcp_set_state(tp, TCP_TIME_WAIT); break;
    default: break;
    }
    wake_up(&tp->in.wq);
}

/* Take queued out-of-order segments that now fit. */
static void ooo_drain(struct tcp_sock *tp)
{
    struct netbuf *nb;
    while ((nb = nb_of(deck_front(&tp->ooo)))) {
        if (SEQ_GT(nb->seq, tp->rcv_nxt)) break;
        deck_remove(&tp->ooo, &nb->node);
        uint32_t end = nb->seq + nb->len;
        bool fin = ooo_meta(nb)->fin;
        if (SEQ_GT(end, tp->rcv_nxt)) {
            uint32_t skip = tp->rcv_nxt - nb->seq;
            uint32_t got = rcv_append(tp, nb->data + skip, nb->len - skip);
            if (got < nb->len - skip) fin = false;
        }
        if (fin && tp->rcv_nxt == end && !tp->fin_rcvd) got_fin(tp);
        nb_free(nb);
    }
}

static void ooo_insert(struct tcp_sock *tp, struct netbuf *nb, bool fin)
{
    if (deck_count(&tp->ooo) >= OOO_MAX || (uint32_t)(nb->data - nb->buf) < sizeof(struct ooo_meta)) {
        nb_free(nb);
        return;
    }
    ooo_meta(nb)->fin = fin;
    struct deck_node *pos = tp->ooo.head.next;
    while (pos != &tp->ooo.head && SEQ_LE(nb_of(pos)->seq, nb->seq)) {
        if (nb_of(pos)->seq == nb->seq && nb_of(pos)->len >= nb->len) {   /* a duplicate */
            nb_free(nb);
            return;
        }
        pos = pos->next;
    }
    deck_insert_before(&tp->ooo, pos, &nb->node);
}

/* The data and FIN of an acceptable segment (data already trimmed to
 * start at or after rcv_nxt, within the window).  Consumes nb. */
static void tcp_data(struct tcp_sock *tp, struct netbuf *nb, uint32_t seq, bool fin, bool psh)
{
    (void)psh;
    uint32_t len = nb->len;
    if (!len && !fin) {
        nb_free(nb);
        return;
    }
    if (tp->state != TCP_ESTABLISHED && tp->state != TCP_FIN_WAIT_1 && tp->state != TCP_FIN_WAIT_2 &&
        tp->state != TCP_SYN_RCVD) {
        nb_free(nb);
        return;
    }
    if (len && (!tp->in.sock || tp->in.shut_rd) && !tp->parent) {
        /* Data for a socket nobody will read: reset, as Linux does. */
        tcp_xmit(tp, tp->snd_nxt, TH_RST | TH_ACK, 0);
        nb_free(nb);
        tp->in.err = ECONNRESET;
        tcp_done(tp);
        return;
    }
    if (seq == tp->rcv_nxt) {
        uint32_t got = rcv_append(tp, nb->data, len);
        if (got < len) fin = false;
        if (len) {
            tp->unacked_segs++;
            if (tp->unacked_segs >= 2 || !deck_empty(&tp->ooo)) tp->ack_now = true;
            else if (!tp->delack_at) {
                tp->delack_at = net_now_ms() + DELACK_MS;
                net_timers_kick();
            }
        }
        nb_free(nb);
        if (fin) got_fin(tp);
        ooo_drain(tp);
        if (len) wake_up(&tp->in.wq);
    } else {
        nb->seq = seq;
        ooo_insert(tp, nb, fin);
        tp->ack_now = true;             /* a duplicate ACK tells the sender */
    }
}

/* Process the ACK field (states past SYN_SENT).  Returns false if the
 * connection went away. */
static bool tcp_ack(struct tcp_sock *tp, uint32_t seq, uint32_t ack, uint32_t wnd, uint32_t len)
{
    if (SEQ_GT(ack, tp->snd_nxt)) {
        tp->ack_now = true;             /* acks something not yet sent */
        return true;
    }
    if (SEQ_GT(ack, tp->snd_una)) {
        uint32_t newly = ack - tp->snd_una;
        if (tp->syn_unacked) {
            tp->syn_unacked = false;
            newly--;
        }
        uint32_t data = min32(newly, tp->sb_len);
        tp->sb_head = (tp->sb_head + data) & (BUF_SIZE - 1);
        tp->sb_len -= data;
        tp->snd_buf_seq += data;
        newly -= data;
        if (newly && tp->fin_sent) tp->fin_acked = true;
        uint32_t acked = ack - tp->snd_una;
        tp->snd_una = ack;
        if (tp->rtt_timing && SEQ_GE(ack, tp->rtt_seq)) {
            tp->rtt_timing = false;
            rtt_sample(tp, (uint32_t)(net_now_ms() - tp->rtt_start));
        }
        tp->retries = 0;
        /* congestion control */
        if (tp->in_recovery) {
            if (SEQ_GE(ack, tp->recover)) {
                tp->in_recovery = false;
                tp->cwnd = tp->ssthresh;
            } else {
                tcp_retransmit_first(tp);   /* partial ACK (NewReno) */
            }
        } else if (tp->cwnd < tp->ssthresh) {
            tp->cwnd += min32(acked, tp->mss);
        } else {
            tp->cwnd += max32(1, tp->mss * tp->mss / tp->cwnd);
        }
        if (tp->cwnd > 4 * BUF_SIZE) tp->cwnd = 4 * BUF_SIZE;
        tp->dupacks = 0;
        if (tp->snd_una == tp->snd_nxt) tp->rto_at = 0;
        else arm_rto(tp);
        wake_up(&tp->in.wq);
    } else if (ack == tp->snd_una && !len && wnd == tp->snd_wnd && tp->snd_una != tp->snd_nxt) {
        if (++tp->dupacks == 3 && !tp->in_recovery) {
            uint32_t flight = tp->snd_nxt - tp->snd_una;
            tp->ssthresh = max32(flight / 2, 2 * tp->mss);
            tp->cwnd = tp->ssthresh + 3 * tp->mss;
            tp->in_recovery = true;
            tp->recover = tp->snd_nxt;
            tp->rtt_timing = false;
            tcp_retransmit_first(tp);
        } else if (tp->in_recovery) {
            tp->cwnd += tp->mss;
        }
    }
    /* the send window (RFC 9293 3.10.7.4) */
    if (SEQ_LT(tp->snd_wl1, seq) || (tp->snd_wl1 == seq && SEQ_LE(tp->snd_wl2, ack))) {
        tp->snd_wnd = wnd;
        tp->snd_wl1 = seq;
        tp->snd_wl2 = ack;
        if (wnd) wake_up(&tp->in.wq);
    }
    /* our FIN, acknowledged */
    if (tp->fin_acked) {
        switch (tp->state) {
        case TCP_FIN_WAIT_1: tcp_set_state(tp, TCP_FIN_WAIT_2); break;
        case TCP_CLOSING: tcp_set_state(tp, TCP_TIME_WAIT); break;
        case TCP_LAST_ACK: tcp_done(tp); return false;
        default: break;
        }
    }
    return true;
}

/* The connection (or listener) of network namespace ns a segment is for. */
static struct tcp_sock *tcp_lookup(struct net_ns *ns, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport)
{
    struct tcp_sock *listener = NULL;
    for (struct deck_node *n = tcp_socks.head.next; n != &tcp_socks.head; n = n->next) {
        struct tcp_sock *tp = tcp_of(n);
        if (tp->in.lport != dport || tp->in.ipo.netns != ns) continue;
        if (tp->state == TCP_LISTEN) {
            if (!tp->in.laddr || tp->in.laddr == dst)
                if (!listener || tp->in.laddr) listener = tp;
            continue;
        }
        if (tp->state == TCP_CLOSED) continue;
        if (tp->in.rport == sport && tp->in.raddr == src && tp->in.laddr == dst) return tp;
    }
    return listener;
}

/* A SYN for a listening socket: a new connection in SYN_RCVD. */
static void tcp_listen_syn(struct tcp_sock *lp, const uint8_t *h, uint32_t hl, uint32_t src,
                           uint16_t sport, uint32_t dst, uint32_t seq, uint32_t wnd)
{
    if (lp->nchildren >= lp->backlog) return;           /* the client will try again */
    struct tcp_sock *c = tcp_alloc();
    if (!c) return;
    c->in.laddr = dst;
    c->in.lport = lp->in.lport;
    c->in.raddr = src;
    c->in.rport = sport;
    c->in.bound = c->in.connected = true;
    c->in.ipo = lp->in.ipo;
    netns_sock_get(c->in.ipo.netns);
    c->nodelay = lp->nodelay;
    c->parent = lp;
    lp->nchildren++;
    c->irs = seq;
    c->rcv_nxt = seq + 1;
    c->iss = (uint32_t)get_random_u64();
    c->snd_una = c->iss;
    c->snd_nxt = c->iss + 1;
    c->snd_buf_seq = c->iss + 1;
    c->syn_unacked = true;
    c->snd_wnd = wnd;
    c->snd_wl1 = seq;
    c->snd_wl2 = c->iss;
    set_mss(c, syn_mss(h, hl));
    c->state = TCP_SYN_RCVD;
    tcp_xmit(c, c->iss, TH_SYN | TH_ACK, 0);
    arm_rto(c);
}

void tcp_input(struct netbuf *nb, uint32_t src, uint32_t dst)
{
    if (nb->len < TCP_HLEN) goto drop;
    uint8_t *h = nb->data;
    uint32_t hl = (uint32_t)(h[12] >> 4) * 4;
    if (hl < TCP_HLEN || hl > nb->len) goto drop;
    if (csum_fold(csum_add(csum_pseudo(src, dst, IPPROTO_TCP, (uint16_t)nb->len), h, nb->len)) != 0)
        goto drop;
    struct net_ns *ns = nb->dev ? nb->dev->netns : NULL;
    if (dst == INADDR_BROADCAST || !netns_addr_local(ns, dst)) goto drop;
    uint16_t sport = get_be16(h), dport = get_be16(h + 2);
    uint32_t seq = get_be32(h + 4), ack = get_be32(h + 8);
    uint8_t fl = h[13];
    uint32_t wnd = get_be16(h + 14);
    uint32_t mss_opt = (fl & TH_SYN) ? syn_mss(h, hl) : 0;
    nb_pull(nb, hl);
    uint32_t len = nb->len;
    uint32_t seglen = len + ((fl & TH_SYN) ? 1 : 0) + ((fl & TH_FIN) ? 1 : 0);

    struct tcp_sock *tp = tcp_lookup(ns, src, sport, dst, dport);
    if (!tp) {
        if (fl & TH_RST) goto drop;
        if (fl & TH_ACK) tcp_reply_rst(ns, src, sport, dst, dport, ack, 0, TH_RST);
        else tcp_reply_rst(ns, src, sport, dst, dport, 0, seq + seglen, TH_RST | TH_ACK);
        goto drop;
    }

    if (tp->state == TCP_LISTEN) {
        if (fl & TH_RST) goto drop;
        if (fl & TH_ACK) {
            tcp_reply_rst(ns, src, sport, dst, dport, ack, 0, TH_RST);
            goto drop;
        }
        if (fl & TH_SYN) tcp_listen_syn(tp, h, hl, src, sport, dst, seq, wnd);
        goto drop;
    }

    if (tp->state == TCP_SYN_SENT) {
        bool ack_ok = false;
        if (fl & TH_ACK) {
            if (SEQ_LE(ack, tp->iss) || SEQ_GT(ack, tp->snd_nxt)) {
                if (!(fl & TH_RST)) tcp_reply_rst(ns, src, sport, dst, dport, ack, 0, TH_RST);
                goto drop;
            }
            ack_ok = true;
        }
        if (fl & TH_RST) {
            if (ack_ok) {
                tp->in.err = ECONNREFUSED;
                tcp_done(tp);
            }
            goto drop;
        }
        if (!(fl & TH_SYN)) goto drop;
        tp->irs = seq;
        tp->rcv_nxt = seq + 1;
        set_mss(tp, mss_opt);
        tp->snd_wnd = wnd;
        tp->snd_wl1 = seq;
        tp->snd_wl2 = ack;
        if (ack_ok) {
            tp->snd_una = ack;
            tp->syn_unacked = false;
            tp->rto_at = 0;
            tp->retries = 0;
            if (tp->rtt_timing) {
                tp->rtt_timing = false;
                rtt_sample(tp, (uint32_t)(net_now_ms() - tp->rtt_start));
            }
            tcp_set_state(tp, TCP_ESTABLISHED);
            tcp_send_ack(tp);
            tcp_output(tp);
        } else {
            tp->state = TCP_SYN_RCVD;   /* simultaneous open */
            tcp_xmit(tp, tp->iss, TH_SYN | TH_ACK, 0);
        }
        goto drop;
    }

    /* ---- synchronized states: is the segment acceptable? ---- */
    uint32_t rwnd = rcv_space(tp);
    bool ok;
    if (seglen == 0)
        ok = rwnd == 0 ? seq == tp->rcv_nxt
                       : SEQ_GE(seq, tp->rcv_nxt) && SEQ_LT(seq, tp->rcv_nxt + rwnd);
    else
        ok = rwnd != 0 && ((SEQ_GE(seq, tp->rcv_nxt) && SEQ_LT(seq, tp->rcv_nxt + rwnd)) ||
                           (SEQ_GE(seq + seglen - 1, tp->rcv_nxt) && SEQ_LT(seq + seglen - 1, tp->rcv_nxt + rwnd)));
    if (!ok) {
        if (tp->state == TCP_TIME_WAIT && (fl & TH_FIN)) {
            tcp_send_ack(tp);           /* the peer missed our ACK of its FIN */
            tp->timewait_at = net_now_ms() + TIME_WAIT_MS;
        } else if (!(fl & TH_RST)) {
            tcp_send_ack(tp);
        }
        goto drop;
    }
    if (fl & TH_RST) {
        if (seq != tp->rcv_nxt) {       /* RFC 5961: in the window but not exact */
            tcp_send_ack(tp);
            goto drop;
        }
        if (tp->state == TCP_SYN_RCVD && tp->parent) {
            tcp_done(tp);
            goto drop;
        }
        if (tp->state != TCP_TIME_WAIT && tp->state != TCP_LAST_ACK && tp->state != TCP_CLOSING)
            tp->in.err = tp->state == TCP_CLOSE_WAIT ? EPIPE : ECONNRESET;
        tcp_done(tp);
        goto drop;
    }
    if (fl & TH_SYN) {                  /* RFC 5961: challenge ACK */
        tcp_send_ack(tp);
        goto drop;
    }
    if (!(fl & TH_ACK)) goto drop;

    if (tp->state == TCP_SYN_RCVD) {
        if (SEQ_LE(ack, tp->snd_una) || SEQ_GT(ack, tp->snd_nxt)) {
            tcp_reply_rst(ns, src, sport, dst, dport, ack, 0, TH_RST);
            goto drop;
        }
        tcp_set_state(tp, TCP_ESTABLISHED);
        if (tp->parent) deck_push_back(&tp->parent->acceptq, &tp->child_node);
    }
    if (!tcp_ack(tp, seq, ack, wnd, len)) goto drop;
    if (tp->state == TCP_CLOSED) goto drop;

    /* trim to rcv_nxt and to the window */
    bool fin = fl & TH_FIN;
    if (SEQ_LT(seq, tp->rcv_nxt)) {
        uint32_t skip = tp->rcv_nxt - seq;
        if (skip >= len) {              /* no new data; a retransmitted FIN still counts */
            nb_pull(nb, len);
            if (fin && seq + len != tp->rcv_nxt) fin = false;
            if (fin && tp->fin_rcvd) { fin = false; tp->ack_now = true; }
        } else {
            nb_pull(nb, skip);
        }
        seq = tp->rcv_nxt;
        if (len) tp->ack_now = true;    /* a duplicate: tell the peer where we are */
    }
    if (nb->len > rwnd) {
        nb->len = rwnd;
        fin = false;
    }
    if (tp->fin_rcvd) fin = false;
    tcp_data(tp, nb, seq, fin, fl & TH_PSH);
    /* the connection may be gone after tcp_data; look it up again */
    tp = tcp_lookup(ns, src, sport, dst, dport);
    if (!tp || tp->state == TCP_LISTEN || tp->state == TCP_CLOSED) return;
    tcp_output(tp);
    if (tp->ack_now) tcp_send_ack(tp);
    return;
drop:
    nb_free(nb);
}

void tcp_icmp_error(struct net_ns *ns, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, int err)
{
    struct tcp_sock *tp = tcp_lookup(ns, dst, dport, src, sport);
    if (!tp || tp->state == TCP_LISTEN) return;
    if (tp->state == TCP_SYN_SENT && (err == ECONNREFUSED || err == EHOSTUNREACH || err == ENETUNREACH)) {
        tp->in.err = err;
        tcp_done(tp);
        return;
    }
    tp->in.err = err;                   /* soft: reported if the connection times out */
}

/* ---- the socket calls ---- */

static bool tcp_port_free(struct net_ns *ns, uint32_t laddr, uint16_t port, bool reuse)
{
    for (struct deck_node *n = tcp_socks.head.next; n != &tcp_socks.head; n = n->next) {
        struct tcp_sock *o = tcp_of(n);
        if (!o->in.bound || o->in.lport != port || o->in.ipo.netns != ns) continue;
        if (o->in.laddr && laddr && o->in.laddr != laddr) continue;
        if (reuse && o->state != TCP_LISTEN) continue;
        return false;
    }
    return true;
}

static int tcp_bind_locked(struct tcp_sock *tp, uint32_t addr, uint16_t port, bool reuse)
{
    if (tp->in.bound) return -EINVAL;
    struct net_ns *ns = tp->in.ipo.netns;
    if (addr && !netns_addr_local(ns, addr)) return -EADDRNOTAVAIL;
    if (port) {
        if (!tcp_port_free(ns, addr, port, reuse)) return -EADDRINUSE;
    } else {
        port = inet_ephemeral(&tcp_socks, ns, addr);
        if (!port) return -EADDRINUSE;
    }
    tp->in.laddr = addr;
    tp->in.lport = port;
    tp->in.bound = true;
    return 0;
}

static int tcp_bind(struct socket *s, const void *addr, int len)
{
    uint32_t ip;
    uint16_t port;
    int r = inet_addr_in(addr, len, &ip, &port);
    if (r) return r;
    mutex_lock(&net_lock);
    r = tcp_bind_locked(tsk(s), ip, port, s->reuseaddr);
    mutex_unlock(&net_lock);
    return r;
}

static int tcp_listen(struct socket *s, int backlog)
{
    struct tcp_sock *tp = tsk(s);
    mutex_lock(&net_lock);
    int r = 0;
    if (tp->state != TCP_CLOSED && tp->state != TCP_LISTEN) { r = -EINVAL; goto out; }
    if (!tp->in.bound && (r = tcp_bind_locked(tp, 0, 0, false))) goto out;
    if (backlog < 1) backlog = 1;
    if (backlog > 4096) backlog = 4096;
    tp->backlog = backlog;
    tp->state = TCP_LISTEN;
out:
    mutex_unlock(&net_lock);
    return r;
}

static int tcp_connect(struct socket *s, const void *addr, int len, bool nonblock)
{
    struct tcp_sock *tp = tsk(s);
    uint32_t ip;
    uint16_t port;
    int r = inet_addr_in(addr, len, &ip, &port);
    if (r) return r;
    mutex_lock(&net_lock);
    switch (tp->state) {
    case TCP_SYN_SENT: r = nonblock ? -EALREADY : 0; break;
    case TCP_CLOSED:
        if (tp->in.connected) {         /* a finished attempt: report it once */
            r = tp->in.err ? -tp->in.err : -EISCONN;
            tp->in.err = 0;
            goto out;
        }
        break;
    case TCP_LISTEN: r = -EINVAL; goto out;
    default: r = -EISCONN; goto out;
    }
    if (tp->state == TCP_CLOSED) {
        if (!port) { r = -ECONNREFUSED; goto out; }
        if (ip == INADDR_ANY) ip = INADDR_LOOPBACK;
        uint32_t src = tp->in.ipo.netns ? ip_source(ip, &tp->in.ipo) : route_source(ip);
        if (!src) { r = -ENETUNREACH; goto out; }
        if (!tp->in.bound && (r = tcp_bind_locked(tp, 0, 0, false))) goto out;
        if (!tp->in.laddr) tp->in.laddr = src;
        for (struct deck_node *n = tcp_socks.head.next; n != &tcp_socks.head; n = n->next) {
            struct tcp_sock *o = tcp_of(n);
            if (o != tp && o->in.ipo.netns == tp->in.ipo.netns && o->state != TCP_LISTEN &&
                o->state != TCP_CLOSED && o->in.lport == tp->in.lport &&
                o->in.laddr == tp->in.laddr && o->in.raddr == ip && o->in.rport == port) {
                r = -EADDRNOTAVAIL;
                goto out;
            }
        }
        tp->in.raddr = ip;
        tp->in.rport = port;
        tp->in.connected = true;
        tp->in.err = 0;
        tp->iss = (uint32_t)get_random_u64();
        tp->snd_una = tp->iss;
        tp->snd_nxt = tp->iss + 1;
        tp->snd_buf_seq = tp->iss + 1;
        tp->syn_unacked = true;
        set_mss(tp, DEFAULT_MSS);
        tp->mss = DEFAULT_MSS;
        tp->state = TCP_SYN_SENT;
        tp->rtt_timing = true;
        tp->rtt_seq = tp->iss + 1;
        tp->rtt_start = net_now_ms();
        tcp_xmit(tp, tp->iss, TH_SYN, 0);
        arm_rto(tp);
        if (nonblock) { r = -EINPROGRESS; goto out; }
    }
    mutex_unlock(&net_lock);
    r = sk_wait(&tp->in, false, s->sndtimeo_ms, tp->state != TCP_SYN_SENT);
    mutex_lock(&net_lock);
    if (r == -EAGAIN) r = -EINPROGRESS;     /* SO_SNDTIMEO ran out: Linux says EINPROGRESS */
    else if (!r) {
        if (tp->state == TCP_SYN_SENT) r = -EINPROGRESS;
        else if (tp->state == TCP_CLOSED) {
            r = tp->in.err ? -tp->in.err : -ECONNREFUSED;
            tp->in.err = 0;
        }
    }
out:
    mutex_unlock(&net_lock);
    return r;
}

static int tcp_accept(struct socket *s, struct socket *ns, bool nonblock)
{
    struct tcp_sock *tp = tsk(s);
    for (;;) {
        mutex_lock(&net_lock);
        if (tp->state != TCP_LISTEN) {
            mutex_unlock(&net_lock);
            return -EINVAL;
        }
        struct deck_node *n = deck_pop_front(&tp->acceptq);
        if (n) {
            struct tcp_sock *c = child_of(n);
            c->parent = NULL;
            tp->nchildren--;
            c->in.sock = ns;
            ns->sk = c;
            ns->ops = &tcp_ops;
            ns->protocol = IPPROTO_TCP;
            mutex_unlock(&net_lock);
            return 0;
        }
        mutex_unlock(&net_lock);
        int r = sk_wait(&tp->in, nonblock, s->rcvtimeo_ms, !deck_empty(&tp->acceptq) || tp->state != TCP_LISTEN);
        if (r) return r;
    }
}

static bool can_send(const struct tcp_sock *tp)
{
    return tp->state == TCP_ESTABLISHED || tp->state == TCP_CLOSE_WAIT;
}

static int64_t tcp_sendmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    struct tcp_sock *tp = tsk(s);
    nonblock = nonblock || (flags & MSG_DONTWAIT);
    if (m->namelen && tp->state == TCP_CLOSED && !tp->in.connected) return -EOPNOTSUPP;
    uint64_t done = 0, total = m->total;
    for (;;) {
        mutex_lock(&net_lock);
        if (tp->in.err && done == 0 && tp->state == TCP_CLOSED) {
            int e = tp->in.err;
            tp->in.err = 0;
            mutex_unlock(&net_lock);
            if (e == ECONNRESET || e == EPIPE) {
                if (!(flags & MSG_NOSIGNAL)) sock_sigpipe();
                return -EPIPE;
            }
            return -e;
        }
        if (tp->state == TCP_SYN_SENT || tp->state == TCP_SYN_RCVD) {
            mutex_unlock(&net_lock);
            int r = sk_wait(&tp->in, nonblock, s->sndtimeo_ms, tp->state != TCP_SYN_SENT && tp->state != TCP_SYN_RCVD);
            if (r) return done ? (int64_t)done : r;
            continue;
        }
        if (!can_send(tp) || tp->fin_queued || tp->in.shut_wr) {
            bool never = tp->state == TCP_CLOSED && !tp->in.connected;
            mutex_unlock(&net_lock);
            if (done) return (int64_t)done;
            if (never || tp->state == TCP_LISTEN) return -ENOTCONN;
            if (!(flags & MSG_NOSIGNAL)) sock_sigpipe();
            return -EPIPE;
        }
        uint32_t room = BUF_SIZE - 1 - tp->sb_len;
        if (room) {
            uint64_t n = min32(room, (uint32_t)min32((uint32_t)(total - done > 0xFFFFFFFF ? 0xFFFFFFFF : total - done), room));
            /* copy through a bounce of at most 4 KiB at a time into the ring */
            uint8_t tmp[1024];
            uint64_t copied = 0;
            while (copied < n) {
                uint32_t k = (uint32_t)min32((uint32_t)(n - copied), sizeof tmp);
                int64_t c = kmsg_copy_from(m, tmp, k);
                if (c <= 0) {
                    mutex_unlock(&net_lock);
                    return done + copied ? (int64_t)(done + copied) : -EFAULT;
                }
                ring_write(tp->sbuf, tp->sb_head, tp->sb_len, tmp, (uint32_t)c);
                tp->sb_len += (uint32_t)c;
                copied += (uint64_t)c;
            }
            done += copied;
            bool saved_cork = tp->cork;
            if (flags & MSG_MORE) tp->cork = true;
            tcp_output(tp);
            tp->cork = saved_cork;
        }
        mutex_unlock(&net_lock);
        if (done == total) return (int64_t)done;
        int r = sk_wait(&tp->in, nonblock, s->sndtimeo_ms,
                        tp->sb_len < BUF_SIZE - 1 || !can_send(tp) || tp->in.err);
        if (r) return done ? (int64_t)done : r;
    }
}

static int64_t tcp_recvmsg(struct socket *s, struct kmsg *m, int flags, bool nonblock)
{
    struct tcp_sock *tp = tsk(s);
    nonblock = nonblock || (flags & MSG_DONTWAIT);
    if (flags & MSG_OOB) return -EINVAL;
    uint64_t want = m->total, done = 0;
    if (!want) return 0;
    for (;;) {
        mutex_lock(&net_lock);
        if (tp->state == TCP_LISTEN) {
            mutex_unlock(&net_lock);
            return -ENOTCONN;
        }
        if (tp->rb_len) {
            uint32_t n = (uint32_t)min32(tp->rb_len, (uint32_t)(want - done > 0xFFFFFFFF ? 0xFFFFFFFF : want - done));
            uint8_t tmp[1024];
            uint32_t got = 0;
            while (got < n) {
                uint32_t k = min32(n - got, sizeof tmp);
                ring_read(tp->rbuf, tp->rb_head, got, tmp, k);
                int64_t c = kmsg_copy_to(m, tmp, k);
                if (c <= 0) break;
                got += (uint32_t)c;
                if ((uint32_t)c < k) break;
            }
            if (!got && n) {
                mutex_unlock(&net_lock);
                return done ? (int64_t)done : -EFAULT;
            }
            if (!(flags & MSG_PEEK)) {
                tp->rb_head = (tp->rb_head + got) & (BUF_SIZE - 1);
                tp->rb_len -= got;
                /* window update when the window has opened enough */
                uint32_t space = rcv_space(tp);
                if (can_send(tp) || tp->state == TCP_FIN_WAIT_1 || tp->state == TCP_FIN_WAIT_2) {
                    if (space - tp->adv_wnd >= min32(BUF_SIZE / 2, 2 * tp->mss) || (tp->adv_wnd < tp->mss && space >= tp->mss))
                        tcp_send_ack(tp);
                }
            }
            done += got;
            mutex_unlock(&net_lock);
            if (done == want || !(flags & MSG_WAITALL) || (flags & MSG_PEEK)) return (int64_t)done;
            continue;
        }
        if (tp->fin_rcvd || tp->in.shut_rd) {
            mutex_unlock(&net_lock);
            return (int64_t)done;
        }
        if (tp->in.err) {
            int e = tp->in.err;
            if (!done) tp->in.err = 0;
            mutex_unlock(&net_lock);
            return done ? (int64_t)done : -(e == EPIPE ? ECONNRESET : e);
        }
        if (tp->state == TCP_CLOSED) {
            mutex_unlock(&net_lock);
            return done ? (int64_t)done : (tp->in.connected ? 0 : -ENOTCONN);
        }
        mutex_unlock(&net_lock);
        if (done && !(flags & MSG_WAITALL)) return (int64_t)done;
        int r = sk_wait(&tp->in, nonblock, s->rcvtimeo_ms,
                        tp->rb_len || tp->fin_rcvd || tp->in.err || tp->state == TCP_CLOSED || tp->in.shut_rd);
        if (r) return done ? (int64_t)done : r;
    }
}

static int tcp_shutdown(struct socket *s, int how)
{
    struct tcp_sock *tp = tsk(s);
    mutex_lock(&net_lock);
    int r = 0;
    if (tp->state == TCP_LISTEN || tp->state == TCP_SYN_SENT) {
        if (how != SHUT_WR) {
            tp->in.shut_rd = true;
            wake_up(&tp->in.wq);
        }
        if (tp->state == TCP_SYN_SENT && how != SHUT_RD) { tp->in.err = 0; tcp_done(tp); }
        mutex_unlock(&net_lock);
        return 0;
    }
    if (tp->state == TCP_CLOSED) {
        mutex_unlock(&net_lock);
        return -ENOTCONN;
    }
    if (how != SHUT_WR) tp->in.shut_rd = true;
    if (how != SHUT_RD && !tp->fin_queued) {
        tp->in.shut_wr = true;
        tp->fin_queued = true;
        if (tp->state == TCP_ESTABLISHED) tcp_set_state(tp, TCP_FIN_WAIT_1);
        else if (tp->state == TCP_CLOSE_WAIT) tcp_set_state(tp, TCP_LAST_ACK);
        tcp_output(tp);
    }
    wake_up(&tp->in.wq);
    mutex_unlock(&net_lock);
    return r;
}

static uint32_t tcp_poll(struct socket *s, struct poll_table *pt)
{
    struct tcp_sock *tp = tsk(s);
    poll_wait(pt, &tp->in.wq);
    uint32_t m = 0;
    if (tp->state == TCP_LISTEN) {
        if (!deck_empty(&tp->acceptq)) m |= POLLIN | POLLRDNORM;
        return m;
    }
    if (tp->rb_len) m |= POLLIN | POLLRDNORM;
    if (tp->fin_rcvd || tp->in.shut_rd) m |= POLLIN | POLLRDNORM | POLLRDHUP;
    if (can_send(tp) && !tp->in.shut_wr && BUF_SIZE - 1 - tp->sb_len >= BUF_SIZE / 4) m |= POLLOUT | POLLWRNORM;
    if (tp->in.err) m |= POLLERR;
    if (tp->state == TCP_CLOSED && tp->in.connected) m |= POLLHUP | POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM;
    if ((tp->fin_rcvd || tp->in.shut_rd) && (tp->in.shut_wr || tp->fin_queued)) m |= POLLHUP;
    return m;
}

static int tcp_getname(struct socket *s, void *addr, int *len, bool peer)
{
    struct tcp_sock *tp = tsk(s);
    if (peer) {
        if (!tp->in.connected || tp->state == TCP_SYN_SENT ||
            (tp->state == TCP_CLOSED && tp->in.err)) return -ENOTCONN;
        inet_addr_out(addr, len, tp->in.raddr, tp->in.rport);
    } else {
        inet_addr_out(addr, len, tp->in.laddr, tp->in.lport);
    }
    return 0;
}

static int tcp_setsockopt(struct socket *s, int level, int name, const void *val, int len)
{
    struct tcp_sock *tp = tsk(s);
    if (level == IPPROTO_TCP) {
        int v = 0;
        if (len >= (int)sizeof(int)) memcpy(&v, val, sizeof v);
        else if (len >= 1) v = *(const uint8_t *)val;
        else return -EINVAL;
        mutex_lock(&net_lock);
        switch (name) {
        case TCP_NODELAY:
            tp->nodelay = v != 0;
            if (tp->nodelay) tcp_output(tp);
            break;
        case TCP_CORK:
            tp->cork = v != 0;
            if (!tp->cork) tcp_output(tp);
            break;
        case TCP_MAXSEG: case TCP_KEEPIDLE: case TCP_KEEPINTVL: case TCP_KEEPCNT: case TCP_QUICKACK:
            break;                      /* accepted */
        default:
            mutex_unlock(&net_lock);
            return -ENOPROTOOPT;
        }
        mutex_unlock(&net_lock);
        return 0;
    }
    return inet_setsockopt_common(s, &tp->in, level, name, val, len);
}

static int tcp_getsockopt(struct socket *s, int level, int name, void *val, int *len)
{
    struct tcp_sock *tp = tsk(s);
    int v;
    if (level == IPPROTO_TCP) {
        switch (name) {
        case TCP_NODELAY: v = tp->nodelay; break;
        case TCP_CORK: v = tp->cork; break;
        case TCP_MAXSEG: v = (int)tp->mss; break;
        default: return -ENOPROTOOPT;
        }
    } else if (level == SOL_SOCKET && name == SO_ACCEPTCONN) {
        v = tp->state == TCP_LISTEN;
    } else {
        return inet_getsockopt_common(s, &tp->in, level, name, val, len);
    }
    if (*len < (int)sizeof v) return -EINVAL;
    memcpy(val, &v, sizeof v);
    *len = sizeof v;
    return 0;
}

static int64_t tcp_ioctl(struct socket *s, uint32_t cmd, uint64_t arg)
{
    struct tcp_sock *tp = tsk(s);
    int v;
    switch (cmd) {
    case 0x541B: v = tp->state == TCP_LISTEN ? 0 : (int)tp->rb_len; break;     /* FIONREAD */
    case 0x5411: v = (int)tp->sb_len; break;                                     /* TIOCOUTQ */
    default: return -ENOTTY;
    }
    return vfs_copy_out((void *)arg, &v, sizeof v, true) ? -EFAULT : 0;
}

static void tcp_release(struct socket *s)
{
    struct tcp_sock *tp = tsk(s);
    mutex_lock(&net_lock);
    tp->in.sock = NULL;
    switch (tp->state) {
    case TCP_LISTEN: {
        struct tcp_sock *c;
        /* Connections nobody accepted, and those still opening: reset them. */
        for (struct deck_node *n = tcp_socks.head.next; n != &tcp_socks.head;) {
            c = tcp_of(n);
            n = n->next;
            if (c->parent == tp) {
                tcp_xmit(c, c->snd_nxt, TH_RST | TH_ACK, 0);
                tcp_done(c);
            }
        }
        tcp_free(tp);
        break;
    }
    case TCP_CLOSED: case TCP_SYN_SENT:
        tcp_free(tp);
        break;
    case TCP_TIME_WAIT: case TCP_FIN_WAIT_2: case TCP_CLOSING: case TCP_LAST_ACK: case TCP_FIN_WAIT_1:
        if (tp->state == TCP_FIN_WAIT_2) {
            tp->finwait2_at = net_now_ms() + FIN_WAIT_2_MS;
            net_timers_kick();
        }
        break;
    default:
        if (tp->rb_len) {
            /* Unread data: abort, so the peer knows it was not read (RFC 2525). */
            tcp_xmit(tp, tp->snd_nxt, TH_RST | TH_ACK, 0);
            tcp_free(tp);
            break;
        }
        tp->fin_queued = true;
        tcp_set_state(tp, tp->state == TCP_CLOSE_WAIT ? TCP_LAST_ACK : TCP_FIN_WAIT_1);
        tcp_output(tp);
        break;
    }
    mutex_unlock(&net_lock);
}

const struct proto_ops tcp_ops = {
    .bind = tcp_bind, .connect = tcp_connect, .listen = tcp_listen, .accept = tcp_accept,
    .sendmsg = tcp_sendmsg, .recvmsg = tcp_recvmsg, .shutdown = tcp_shutdown, .poll = tcp_poll,
    .getname = tcp_getname, .setsockopt = tcp_setsockopt, .getsockopt = tcp_getsockopt,
    .ioctl = tcp_ioctl, .release = tcp_release,
};

int tcp_create(struct socket *s)
{
    mutex_lock(&net_lock);
    struct tcp_sock *tp = tcp_alloc();
    mutex_unlock(&net_lock);
    if (!tp) return -ENOMEM;
    tp->in.sock = s;
    s->sk = tp;
    s->ops = &tcp_ops;
    return 0;
}

/* ---- /proc/net/tcp ---- */

void tcp_describe(struct sbuf *s)
{
    sb_printf(s, "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n");
    mutex_lock(&net_lock);
    int i = 0;
    struct net_ns *ns = net_current();
    for (struct deck_node *n = tcp_socks.head.next; n != &tcp_socks.head; n = n->next, i++) {
        struct tcp_sock *tp = tcp_of(n);
        if (tp->state == TCP_CLOSED || tp->in.ipo.netns != ns) continue;
        sb_printf(s, "%4d: %08X:%04X %08X:%04X %02X %08X:%08X 00:00000000 %08X     0        0 0\n",
                  i, htonl(tp->in.laddr), tp->in.lport, htonl(tp->in.raddr), tp->in.rport,
                  linux_state[tp->state], tp->sb_len, tp->rb_len, tp->retries);
    }
    mutex_unlock(&net_lock);
}
