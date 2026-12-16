/*
 * net.c: the network commands.
 *
 *   ifconfig   interfaces: show them, set an address, bring one up or down
 *   route      the routing table: show it, add or remove a route
 *   dhcp       ask the network for an address (DHCP), and set it up
 *   ping       is that host there, and how far away
 *   host       look a name up (DNS, or /etc/hosts)
 *   fetch      download over HTTP or HTTPS
 *   tls        connect with TLS, show the server's certificates, talk
 *   nc         connect to, or listen on, a port and pass data both ways
 *   netstat    the sockets that are open
 *   httpd      serve a directory over HTTP
 *
 * They use only the Linux interfaces (sockets, SIOC* ioctls, /proc/net),
 * so they behave the same on Linux, which is how they are tested on the
 * build machine too.
 *
 * SPDX-License-Identifier: MIT
 */
#include "cmd.h"
#include "../tls/tls.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/route.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static const char *ip_str(uint32_t net_order)
{
    static char buf[4][INET_ADDRSTRLEN];
    static int k;
    struct in_addr a = { net_order };
    k = (k + 1) & 3;
    return inet_ntop(AF_INET, &a, buf[k], sizeof buf[k]);
}

static bool parse_ip(const char *s, uint32_t *out)
{
    struct in_addr a;
    if (inet_pton(AF_INET, s, &a) != 1) return false;
    *out = a.s_addr;
    return true;
}

/* A name or a dotted address, to an IPv4 address (network order). */
static bool resolve(const char *host, uint32_t *out, char *canon, size_t canon_len)
{
    if (parse_ip(host, out)) {
        if (canon) snprintf(canon, canon_len, "%s", host);
        return true;
    }
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_flags = AI_CANONNAME;
    int r = getaddrinfo(host, NULL, &hints, &res);
    if (r) {
        warnx(TR("%s: 이름을 찾지 못했습니다 (%s)", "%s: name not found (%s)"), host,
              r == EAI_NONAME ? TR("그런 이름이 없습니다", "no such name") :
              r == EAI_AGAIN ? TR("DNS 서버가 답하지 않습니다", "the DNS server did not answer") : gai_strerror(r));
        return false;
    }
    *out = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    if (canon) snprintf(canon, canon_len, "%s", res->ai_canonname ? res->ai_canonname : host);
    freeaddrinfo(res);
    return true;
}

/* A column of w display columns (Hangul is two wide), then a space. */
static void col(const char *s, int w)
{
    fputs(s, stdout);
    for (int k = text_width(s); k < w; k++) putchar(' ');
    putchar(' ');
}

static int ctl_socket(void)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) diee(1, "socket");
    return s;
}

/* ================================================================ */
/* ifconfig                                                         */

struct ifstats {
    unsigned long long rx_bytes, rx_packets, rx_errs, rx_drop, tx_bytes, tx_packets, tx_errs, tx_drop;
};

/* Interface names from /proc/net/dev, in order; returns how many. */
static int list_ifaces(char names[][IFNAMSIZ], struct ifstats *st, int max)
{
    FILE *f = fopen("/proc/net/dev", "r");
    if (!f) return 0;
    char line[512];
    int n = 0;
    while (n < max && fgets(line, sizeof line, f)) {
        char *colon = strchr(line, ':');
        if (!colon || strchr(line, '|')) continue;
        *colon = 0;
        char *p = line;
        while (*p == ' ') p++;
        snprintf(names[n], IFNAMSIZ, "%.15s", p);
        struct ifstats s;
        memset(&s, 0, sizeof s);
        unsigned long long skip;
        sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
               &s.rx_bytes, &s.rx_packets, &s.rx_errs, &s.rx_drop, &skip, &skip, &skip, &skip,
               &s.tx_bytes, &s.tx_packets, &s.tx_errs, &s.tx_drop);
        if (st) st[n] = s;
        n++;
    }
    fclose(f);
    return n;
}

static void show_iface(int s, const char *name, const struct ifstats *st)
{
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
    if (ioctl(s, SIOCGIFFLAGS, &ifr) < 0) {
        warne("%s", name);
        return;
    }
    int flags = ifr.ifr_flags;
    ioctl(s, SIOCGIFMTU, &ifr);
    int mtu = ifr.ifr_mtu;
    static const struct { int bit; const char *name; } fl[] = {
        { IFF_UP, "UP" }, { IFF_BROADCAST, "BROADCAST" }, { IFF_LOOPBACK, "LOOPBACK" },
        { IFF_RUNNING, "RUNNING" }, { IFF_MULTICAST, "MULTICAST" },
    };
    char fls[96] = "";
    for (size_t i = 0; i < sizeof fl / sizeof fl[0]; i++)
        if (flags & fl[i].bit) {
            if (*fls) strcat(fls, ",");
            strcat(fls, fl[i].name);
        }
    printf("%s: %s <%s>  MTU %d\n", name, flags & IFF_UP ? TR("켜짐", "up") : TR("꺼짐", "down"), fls, mtu);
    memset(&ifr.ifr_ifru, 0, sizeof ifr.ifr_ifru);
    if (ioctl(s, SIOCGIFADDR, &ifr) == 0) {
        uint32_t a = ((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr.s_addr;
        ioctl(s, SIOCGIFNETMASK, &ifr);
        uint32_t m = ((struct sockaddr_in *)&ifr.ifr_netmask)->sin_addr.s_addr;
        printf(TR("    IPv4 %s  마스크 %s", "    inet %s  netmask %s"), ip_str(a), ip_str(m));
        if (flags & IFF_BROADCAST && ioctl(s, SIOCGIFBRDADDR, &ifr) == 0)
            printf(TR("  브로드캐스트 %s", "  broadcast %s"),
                   ip_str(((struct sockaddr_in *)&ifr.ifr_broadaddr)->sin_addr.s_addr));
        printf("\n");
    } else {
        printf(TR("    IPv4 주소 없음\n", "    no IPv4 address\n"));
    }
    if (!(flags & IFF_LOOPBACK) && ioctl(s, SIOCGIFHWADDR, &ifr) == 0) {
        const unsigned char *m = (const unsigned char *)ifr.ifr_hwaddr.sa_data;
        printf("    MAC %02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    if (st) {
        char a[16], b[16];
        human_size(a, sizeof a, st->rx_bytes);
        human_size(b, sizeof b, st->tx_bytes);
        printf(TR("    받음 %llu 패킷 (%sB)  오류 %llu  버림 %llu\n", "    RX %llu packets (%sB)  errors %llu  dropped %llu\n"),
               st->rx_packets, a, st->rx_errs, st->rx_drop);
        printf(TR("    보냄 %llu 패킷 (%sB)  오류 %llu  버림 %llu\n", "    TX %llu packets (%sB)  errors %llu  dropped %llu\n"),
               st->tx_packets, b, st->tx_errs, st->tx_drop);
    }
}

static int set_flag(int s, const char *name, bool up)
{
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
    if (ioctl(s, SIOCGIFFLAGS, &ifr) < 0) return -1;
    if (up) ifr.ifr_flags |= IFF_UP;
    else ifr.ifr_flags &= ~IFF_UP;
    return ioctl(s, SIOCSIFFLAGS, &ifr);
}

static int set_addr(int s, const char *name, unsigned long req, uint32_t a)
{
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
    struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = a;
    return ioctl(s, req, &ifr);
}

static int ifconfig_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "al");
    bool names_only = false;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'a': break;
        case 'l': names_only = true; break;
        default: usage();
        }
    }
    char names[16][IFNAMSIZ];
    struct ifstats st[16];
    int n = list_ifaces(names, st, 16);
    int s = ctl_socket();
    if (o.ind >= argc) {
        for (int i = 0; i < n; i++) {
            if (names_only) puts(names[i]);
            else {
                if (i) putchar('\n');
                show_iface(s, names[i], &st[i]);
            }
        }
        return 0;
    }
    const char *name = argv[o.ind++];
    int idx = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(names[i], name)) idx = i;
    if (idx < 0) diex(1, TR("%s: 그런 인터페이스가 없습니다", "%s: no such interface"), name);
    if (o.ind >= argc) {
        show_iface(s, name, &st[idx]);
        return 0;
    }
    for (; o.ind < argc; o.ind++) {
        const char *w = argv[o.ind];
        const char *val = o.ind + 1 < argc ? argv[o.ind + 1] : NULL;
        uint32_t a;
        int r = 0;
        if (!strcmp(w, "up")) r = set_flag(s, name, true);
        else if (!strcmp(w, "down")) r = set_flag(s, name, false);
        else if (!strcmp(w, "netmask") || !strcmp(w, "broadcast")) {
            if (!val || !parse_ip(val, &a)) diex(2, TR("%s 뒤에 주소가 와야 합니다", "%s needs an address"), w);
            r = set_addr(s, name, !strcmp(w, "netmask") ? SIOCSIFNETMASK : SIOCSIFBRDADDR, a);
            o.ind++;
        } else if (!strcmp(w, "mtu")) {
            if (!val) usage();
            struct ifreq ifr;
            memset(&ifr, 0, sizeof ifr);
            snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
            ifr.ifr_mtu = (int)parse_long(val, "mtu");
            r = ioctl(s, SIOCSIFMTU, &ifr);
            o.ind++;
        } else if (strchr(w, '/') || parse_ip(w, &a)) {
            /* 10.0.2.15 or 10.0.2.15/24 */
            char buf[32];
            snprintf(buf, sizeof buf, "%s", w);
            char *slash = strchr(buf, '/');
            int bits = -1;
            if (slash) {
                *slash = 0;
                bits = (int)parse_long(slash + 1, TR("마스크 길이", "prefix length"));
                if (bits < 0 || bits > 32) diex(2, TR("마스크 길이는 0에서 32까지입니다", "prefix length is 0 to 32"));
            }
            if (!parse_ip(buf, &a)) diex(2, TR("%s: 주소가 아닙니다", "%s: not an address"), w);
            r = set_addr(s, name, SIOCSIFADDR, a);
            if (!r && bits >= 0)
                r = set_addr(s, name, SIOCSIFNETMASK, htonl(bits ? 0xFFFFFFFFu << (32 - bits) : 0));
            if (!r) r = set_flag(s, name, true);
        } else {
            diex(2, TR("%s: 모르는 설정입니다 (up, down, 주소, netmask, broadcast, mtu)",
                       "%s: unknown setting (up, down, address, netmask, broadcast, mtu)"), w);
        }
        if (r < 0) diee(1, "%s %s", name, w);
    }
    return 0;
}

/* ================================================================ */
/* route                                                            */

static int route_show(void)
{
    FILE *f = fopen("/proc/net/route", "r");
    if (!f) diee(1, "/proc/net/route");
    char line[256];
    col(TR("목적지", "Destination"), 15);
    col(TR("거쳐 갈 곳", "Gateway"), 15);
    col(TR("마스크", "Genmask"), 15);
    col(TR("표시", "Flags"), 5);
    puts(TR("인터페이스", "Iface"));
    fgets(line, sizeof line, f);
    while (fgets(line, sizeof line, f)) {
        char dev[IFNAMSIZ];
        unsigned dst, gw, flags, mask;
        if (sscanf(line, "%15s %X %X %X %*d %*d %*d %X", dev, &dst, &gw, &flags, &mask) != 5) continue;
        char fl[8] = "U";
        if (flags & RTF_GATEWAY) strcat(fl, "G");
        if (mask == 0xFFFFFFFF) strcat(fl, "H");
        col(dst || mask ? ip_str(dst) : TR("기본", "default"), 15);
        col(gw ? ip_str(gw) : "*", 15);
        col(ip_str(mask), 15);
        col(fl, 5);
        puts(dev);
    }
    fclose(f);
    return 0;
}

static int route_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "n");
    int ch;
    while ((ch = next_opt(&o)) != -1)
        if (ch != 'n') usage();
    if (o.ind >= argc) return route_show();
    const char *verb = argv[o.ind++];
    bool add = !strcmp(verb, "add");
    if (!add && strcmp(verb, "del") && strcmp(verb, "delete")) usage();
    struct rtentry rt;
    memset(&rt, 0, sizeof rt);
    uint32_t dst = 0, mask = 0, gw = 0;
    bool host = false, have_mask = false;
    char dev[IFNAMSIZ] = "";
    for (; o.ind < argc; o.ind++) {
        const char *w = argv[o.ind];
        const char *v = o.ind + 1 < argc ? argv[o.ind + 1] : NULL;
        if (!strcmp(w, "default")) { dst = 0; mask = 0; have_mask = true; }
        else if (!strcmp(w, "-net")) continue;
        else if (!strcmp(w, "-host")) host = true;
        else if (!strcmp(w, "netmask")) {
            if (!v || !parse_ip(v, &mask)) usage();
            have_mask = true;
            o.ind++;
        } else if (!strcmp(w, "gw")) {
            if (!v || !resolve(v, &gw, NULL, 0)) usage();
            o.ind++;
        } else if (!strcmp(w, "dev")) {
            if (!v) usage();
            snprintf(dev, sizeof dev, "%s", v);
            o.ind++;
        } else {
            char buf[32];
            snprintf(buf, sizeof buf, "%s", w);
            char *slash = strchr(buf, '/');
            if (slash) {
                *slash = 0;
                long bits = parse_long(slash + 1, TR("마스크 길이", "prefix length"));
                if (bits < 0 || bits > 32) usage();
                mask = htonl(bits ? 0xFFFFFFFFu << (32 - bits) : 0);
                have_mask = true;
            }
            if (!parse_ip(buf, &dst)) diex(2, TR("%s: 주소가 아닙니다", "%s: not an address"), w);
        }
    }
    if (host) { mask = 0xFFFFFFFF; have_mask = true; }
    if (!have_mask) mask = dst ? 0xFFFFFFFF : 0;
    struct sockaddr_in *d = (struct sockaddr_in *)&rt.rt_dst, *g = (struct sockaddr_in *)&rt.rt_gateway,
                       *m = (struct sockaddr_in *)&rt.rt_genmask;
    d->sin_family = g->sin_family = m->sin_family = AF_INET;
    d->sin_addr.s_addr = dst;
    g->sin_addr.s_addr = gw;
    m->sin_addr.s_addr = mask;
    rt.rt_flags = RTF_UP | (gw ? RTF_GATEWAY : 0) | (mask == 0xFFFFFFFF ? RTF_HOST : 0);
    if (*dev) rt.rt_dev = dev;
    int s = ctl_socket();
    if (ioctl(s, add ? SIOCADDRT : SIOCDELRT, &rt) < 0) diee(1, "%s", verb);
    return 0;
}

/* ================================================================ */
/* dhcp                                                             */

#define DHCP_DISCOVER 1
#define DHCP_OFFER    2
#define DHCP_REQUEST  3
#define DHCP_ACK      5
#define DHCP_NAK      6

struct dhcp_pkt {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16];
    uint8_t sname[64], file[128];
    uint8_t magic[4];
    uint8_t options[312];
} __attribute__((packed));

struct lease {
    uint32_t addr, mask, router, server, dns[3];
    int ndns;
    uint32_t seconds;
    char domain[64];
};

static uint8_t *opt_put(uint8_t *p, uint8_t code, const void *data, uint8_t len)
{
    *p++ = code;
    *p++ = len;
    memcpy(p, data, len);
    return p + len;
}

static int dhcp_send(int s, const uint8_t mac[6], uint32_t xid, int type, uint32_t want, uint32_t server)
{
    struct dhcp_pkt pk;
    memset(&pk, 0, sizeof pk);
    pk.op = 1;
    pk.htype = 1;
    pk.hlen = 6;
    pk.xid = xid;
    pk.flags = htons(0x8000);       /* please broadcast the answer: we have no address yet */
    memcpy(pk.chaddr, mac, 6);
    static const uint8_t magic[4] = { 99, 130, 83, 99 };
    memcpy(pk.magic, magic, 4);
    uint8_t *p = pk.options;
    uint8_t t = (uint8_t)type;
    p = opt_put(p, 53, &t, 1);
    uint8_t cid[7] = { 1, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5] };
    p = opt_put(p, 61, cid, 7);
    if (want) p = opt_put(p, 50, &want, 4);
    if (server) p = opt_put(p, 54, &server, 4);
    static const uint8_t params[] = { 1, 3, 6, 15, 28, 51 };
    p = opt_put(p, 55, params, sizeof params);
    char host[64];
    if (gethostname(host, sizeof host) == 0 && *host) p = opt_put(p, 12, host, (uint8_t)strlen(host));
    *p++ = 255;
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(67);
    to.sin_addr.s_addr = INADDR_BROADCAST;
    size_t len = sizeof pk - sizeof pk.options + (size_t)(p - pk.options);
    if (len < 300) len = 300;
    return sendto(s, &pk, len, 0, (struct sockaddr *)&to, sizeof to) < 0 ? -1 : 0;
}

/* Wait for a reply of one of the wanted types; fills the lease. */
static int dhcp_wait(int s, const uint8_t mac[6], uint32_t xid, double deadline, struct lease *l)
{
    for (;;) {
        int ms = (int)((deadline - now_s()) * 1000);
        if (ms <= 0) return -1;
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, ms) <= 0) continue;
        struct dhcp_pkt pk;
        ssize_t n = recv(s, &pk, sizeof pk, 0);
        if (n < (ssize_t)(sizeof pk - sizeof pk.options) || pk.op != 2 || pk.xid != xid ||
            memcmp(pk.chaddr, mac, 6) || pk.magic[0] != 99)
            continue;
        memset(l, 0, sizeof *l);
        l->addr = pk.yiaddr;
        int type = 0;
        const uint8_t *o = pk.options, *end = (const uint8_t *)&pk + n;
        while (o < end && *o != 255) {
            if (*o == 0) { o++; continue; }
            if (o + 2 > end || o + 2 + o[1] > end) break;
            uint8_t code = o[0], len = o[1];
            const uint8_t *v = o + 2;
            switch (code) {
            case 53: if (len >= 1) type = v[0]; break;
            case 1: if (len >= 4) memcpy(&l->mask, v, 4); break;
            case 3: if (len >= 4) memcpy(&l->router, v, 4); break;
            case 54: if (len >= 4) memcpy(&l->server, v, 4); break;
            case 51: if (len >= 4) { uint32_t t; memcpy(&t, v, 4); l->seconds = ntohl(t); } break;
            case 6:
                for (int i = 0; i + 4 <= len && l->ndns < 3; i += 4) memcpy(&l->dns[l->ndns++], v + i, 4);
                break;
            case 15:
                snprintf(l->domain, sizeof l->domain, "%.*s", len, (const char *)v);
                break;
            }
            o += 2 + len;
        }
        if (type) return type;
    }
}

static int dhcp_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "qt:n");
    bool quiet = false, dry = false;
    double timeout = 10;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'q': quiet = true; break;
        case 't': timeout = (double)parse_long(o.val, "-t"); break;
        case 'n': dry = true; break;
        default: usage();
        }
    }
    const char *name = o.ind < argc ? argv[o.ind] : "eth0";
    int c = ctl_socket();
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
    if (ioctl(c, SIOCGIFHWADDR, &ifr) < 0) diee(1, "%s", name);
    uint8_t mac[6];
    memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);
    if (set_flag(c, name, true) < 0) diee(1, "%s", name);

    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    if (setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, name, (socklen_t)strlen(name) + 1) < 0)
        diee(1, "SO_BINDTODEVICE");
    struct sockaddr_in me;
    memset(&me, 0, sizeof me);
    me.sin_family = AF_INET;
    me.sin_port = htons(68);
    if (bind(s, (struct sockaddr *)&me, sizeof me) < 0) diee(1, TR("68번 포트", "port 68"));

    uint32_t xid;
    getentropy(&xid, sizeof xid);
    double end = now_s() + timeout;
    struct lease offer, ack;
    int got = -1;
    /* DISCOVER, again every 2 seconds, until an OFFER */
    while (now_s() < end) {
        if (dhcp_send(s, mac, xid, DHCP_DISCOVER, 0, 0) < 0) diee(1, TR("보내기", "send"));
        double t = now_s() + 2;
        got = dhcp_wait(s, mac, xid, t < end ? t : end, &offer);
        if (got == DHCP_OFFER) break;
    }
    if (got != DHCP_OFFER) diex(1, TR("%s: DHCP 서버가 답하지 않습니다 (%.0f초)", "%s: no DHCP server answered (%.0f s)"), name, timeout);
    /* REQUEST what was offered */
    got = -1;
    while (now_s() < end) {
        dhcp_send(s, mac, xid, DHCP_REQUEST, offer.addr, offer.server);
        double t = now_s() + 2;
        got = dhcp_wait(s, mac, xid, t < end ? t : end, &ack);
        if (got == DHCP_ACK || got == DHCP_NAK) break;
    }
    close(s);
    if (got == DHCP_NAK) diex(1, TR("%s: DHCP 서버가 주소를 거절했습니다", "%s: the DHCP server refused the address"), name);
    if (got != DHCP_ACK) diex(1, TR("%s: DHCP 서버가 확인해 주지 않았습니다", "%s: the DHCP server did not confirm"), name);
    if (!ack.mask) ack.mask = offer.mask;
    if (!ack.router) ack.router = offer.router;
    if (!ack.ndns) { memcpy(ack.dns, offer.dns, sizeof ack.dns); ack.ndns = offer.ndns; }
    if (!ack.mask) ack.mask = htonl(0xFFFFFF00);

    if (!dry) {
        if (set_addr(c, name, SIOCSIFADDR, ack.addr) < 0 || set_addr(c, name, SIOCSIFNETMASK, ack.mask) < 0)
            diee(1, "%s", name);
        if (ack.router) {
            struct rtentry rt;
            memset(&rt, 0, sizeof rt);
            struct sockaddr_in *d = (struct sockaddr_in *)&rt.rt_dst, *g = (struct sockaddr_in *)&rt.rt_gateway,
                               *m = (struct sockaddr_in *)&rt.rt_genmask;
            d->sin_family = g->sin_family = m->sin_family = AF_INET;
            g->sin_addr.s_addr = ack.router;
            rt.rt_flags = RTF_UP | RTF_GATEWAY;
            rt.rt_dev = (char *)name;
            ioctl(c, SIOCDELRT, &rt);           /* replace an old default route */
            if (ioctl(c, SIOCADDRT, &rt) < 0) warne(TR("기본 경로", "default route"));
        }
        if (ack.ndns) {
            FILE *f = fopen("/etc/resolv.conf", "w");
            if (!f) warne("/etc/resolv.conf");
            else {
                fprintf(f, "# %s\n", TR("dhcp가 썼습니다", "written by dhcp"));
                if (*ack.domain) fprintf(f, "search %s\n", ack.domain);
                for (int i = 0; i < ack.ndns; i++) fprintf(f, "nameserver %s\n", ip_str(ack.dns[i]));
                fclose(f);
            }
        }
    }
    if (!quiet) {
        int bits = __builtin_popcount(ack.mask);
        printf(TR("%s: %s/%d 받음 (%s에게서, %u시간)\n", "%s: got %s/%d (from %s, %u hours)\n"), name,
               ip_str(ack.addr), bits, ip_str(ack.server), ack.seconds / 3600);
        if (ack.router) printf(TR("  기본 경로: %s\n", "  default route: %s\n"), ip_str(ack.router));
        for (int i = 0; i < ack.ndns; i++) printf(TR("  DNS: %s\n", "  DNS: %s\n"), ip_str(ack.dns[i]));
    }
    return 0;
}

/* ================================================================ */
/* ping                                                             */

static volatile sig_atomic_t ping_stop;
static void on_int(int sig) { (void)sig; ping_stop = 1; }

static int ping_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "c:i:W:s:q");
    long count = -1, size = 56;
    double interval = 1, wait = 2;
    bool quiet = false;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'c': count = parse_long(o.val, "-c"); break;
        case 'i': interval = atof(o.val); if (interval < 0.01) interval = 0.01; break;
        case 'W': wait = atof(o.val); break;
        case 's': size = parse_long(o.val, "-s"); if (size < 8 || size > 1472) usage(); break;
        case 'q': quiet = true; break;
        default: usage();
        }
    }
    if (o.ind >= argc) usage();
    const char *host = argv[o.ind];
    uint32_t dst;
    char canon[256];
    if (!resolve(host, &dst, canon, sizeof canon)) return 2;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_ICMP);
    if (s < 0) diee(2, "socket");
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = dst;
    printf(TR("%s (%s)에 %ld바이트씩 보냅니다\n", "PING %s (%s) %ld bytes of data\n"), canon, ip_str(dst), size);
    signal(SIGINT, on_int);
    long sent = 0, recvd = 0;
    double tmin = 1e9, tmax = 0, tsum = 0;
    double t_start = now_s();
    uint8_t pkt[1500], in[1600];
    for (uint16_t seq = 1; !ping_stop && (count < 0 || sent < count); seq++) {
        memset(pkt, 0, sizeof pkt);
        pkt[0] = 8;
        pkt[6] = (uint8_t)(seq >> 8);
        pkt[7] = (uint8_t)seq;
        double t0 = now_s();
        memcpy(pkt + 8, &t0, sizeof t0);
        for (long i = 8 + (long)sizeof t0; i < 8 + size; i++) pkt[i] = (uint8_t)i;
        if (sendto(s, pkt, (size_t)(8 + size), 0, (struct sockaddr *)&to, sizeof to) < 0) {
            warne(TR("보내기", "send"));
        } else {
            sent++;
        }
        double deadline = t0 + ((count >= 0 && sent >= count) ? wait : interval);
        while (!ping_stop) {
            int ms = (int)((deadline - now_s()) * 1000);
            if (ms <= 0) break;
            struct pollfd p = { s, POLLIN, 0 };
            if (poll(&p, 1, ms) <= 0) continue;
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            ssize_t n = recvfrom(s, in, sizeof in, 0, (struct sockaddr *)&from, &fl);
            if (n < 0) {
                if (!quiet) printf(TR("%s: %s\n", "%s: %s\n"), ip_str(dst), ko_strerror(errno));
                continue;
            }
            if (n < 8 + (ssize_t)sizeof(double) || in[0] != 0) continue;
            uint16_t rseq = (uint16_t)(in[6] << 8 | in[7]);
            double ts;
            memcpy(&ts, in + 8, sizeof ts);
            double ms_rtt = (now_s() - ts) * 1000;
            recvd++;
            tsum += ms_rtt;
            if (ms_rtt < tmin) tmin = ms_rtt;
            if (ms_rtt > tmax) tmax = ms_rtt;
            if (!quiet) {
                if (lang_is_korean())
                    printf("%s에서 %zd바이트: 순번=%u 시간=%.2f ms\n", ip_str(from.sin_addr.s_addr), n, rseq, ms_rtt);
                else
                    printf("%zd bytes from %s: icmp_seq=%u time=%.2f ms\n", n, ip_str(from.sin_addr.s_addr), rseq, ms_rtt);
            }
            if (rseq == seq && count >= 0 && sent >= count) break;
        }
    }
    double total = (now_s() - t_start) * 1000;
    printf(TR("\n--- %s 결과 ---\n%ld개 보냄, %ld개 받음, %ld%% 잃음, %.0f ms\n",
              "\n--- %s ping statistics ---\n%ld transmitted, %ld received, %ld%% packet loss, time %.0fms\n"),
           canon, sent, recvd, sent ? (sent - recvd) * 100 / sent : 0, total);
    if (recvd)
        printf(TR("왕복 시간 최소/평균/최대 = %.3f/%.3f/%.3f ms\n", "rtt min/avg/max = %.3f/%.3f/%.3f ms\n"),
               tmin, tsum / (double)recvd, tmax);
    return recvd ? 0 : 1;
}

/* ================================================================ */
/* host                                                             */

static int host_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "");
    if (next_opt(&o) != -1 || o.ind >= argc) usage();
    int rc = 0;
    for (; o.ind < argc; o.ind++) {
        const char *name = argv[o.ind];
        struct addrinfo hints, *res;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_CANONNAME;
        int r = getaddrinfo(name, NULL, &hints, &res);
        if (r) {
            warnx(TR("%s: 찾지 못했습니다 (%s)", "%s: not found (%s)"), name,
                  r == EAI_NONAME ? TR("그런 이름이 없습니다", "no such name") : gai_strerror(r));
            rc = 1;
            continue;
        }
        if (res->ai_canonname && strcmp(res->ai_canonname, name))
            printf(TR("%s 는 %s 의 다른 이름입니다\n", "%s is an alias for %s\n"), name, res->ai_canonname);
        for (struct addrinfo *a = res; a; a = a->ai_next) {
            char buf[INET6_ADDRSTRLEN];
            const void *p = a->ai_family == AF_INET ? (const void *)&((struct sockaddr_in *)a->ai_addr)->sin_addr
                                                    : (const void *)&((struct sockaddr_in6 *)a->ai_addr)->sin6_addr;
            inet_ntop(a->ai_family, p, buf, sizeof buf);
            if (lang_is_korean())
                printf("%s 주소: %s\n", name, buf);
            else
                printf("%s has %saddress %s\n", name, a->ai_family == AF_INET ? "" : "IPv6 ", buf);
        }
        freeaddrinfo(res);
    }
    return rc;
}

/* ================================================================ */
/* fetch                                                            */

struct url {
    bool tls;
    char host[256];
    int port;
    char path[2048];
};

static bool parse_url(const char *s, struct url *u)
{
    u->tls = false;
    if (!strncmp(s, "https://", 8)) {
        u->tls = true;
        s += 8;
    } else if (!strncmp(s, "http://", 7)) s += 7;
    else if (strstr(s, "://")) return false;
    const char *slash = strchr(s, '/');
    size_t hl = slash ? (size_t)(slash - s) : strlen(s);
    if (!hl || hl >= sizeof u->host) return false;
    memcpy(u->host, s, hl);
    u->host[hl] = 0;
    u->port = u->tls ? 443 : 80;
    char *colon = strchr(u->host, ':');
    if (colon) {
        *colon = 0;
        u->port = atoi(colon + 1);
        if (u->port <= 0 || u->port > 65535) return false;
    }
    snprintf(u->path, sizeof u->path, "%s", slash ? slash : "/");
    return true;
}

static int tcp_connect_to(const char *host, int port, int timeout_s)
{
    uint32_t ip;
    if (!resolve(host, &ip, NULL, 0)) return -1;
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct timeval tv = { timeout_s, 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = ip;
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        int e = errno == EINPROGRESS ? ETIMEDOUT : errno;
        warnx(TR("%s:%d에 연결하지 못했습니다: %s", "cannot connect to %s:%d: %s"), host, port, ko_strerror(e));
        close(s);
        return -1;
    }
    return s;
}

/* A small buffered reader over a socket, or over TLS on it. */
struct rd {
    int fd;
    struct tls *tls;
    char buf[16384];
    size_t pos, len;
};

static ssize_t rd_fill(struct rd *r)
{
    if (r->pos < r->len) return (ssize_t)(r->len - r->pos);
    ssize_t n = r->tls ? tls_read(r->tls, r->buf, sizeof r->buf) : read(r->fd, r->buf, sizeof r->buf);
    if (n < 0 && r->tls) warnx("%s", tls_error(r->tls));
    if (n <= 0) return n;
    r->pos = 0;
    r->len = (size_t)n;
    return n;
}

/* A line without its CRLF; false at the end. */
static bool rd_line(struct rd *r, char *out, size_t max)
{
    size_t k = 0;
    for (;;) {
        if (rd_fill(r) <= 0) {
            out[k] = 0;
            return k > 0;
        }
        char c = r->buf[r->pos++];
        if (c == '\n') break;
        if (c != '\r' && k + 1 < max) out[k++] = c;
    }
    out[k] = 0;
    return true;
}

static ssize_t rd_read(struct rd *r, void *dst, size_t n)
{
    ssize_t avail = rd_fill(r);
    if (avail <= 0) return avail;
    size_t k = (size_t)avail < n ? (size_t)avail : n;
    memcpy(dst, r->buf + r->pos, k);
    r->pos += k;
    return (ssize_t)k;
}

static int write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static const char *date_str(long long t)
{
    static char buf[2][32];
    static int k;
    k ^= 1;
    time_t tt = (time_t)t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    strftime(buf[k], sizeof buf[k], "%Y-%m-%d", &tm);
    return buf[k];
}

/* what the connection is, and whose certificates, to stderr */
static void tls_show(struct tls *t, const char *host)
{
    fprintf(stderr, TR("%s: %s\n", "%s: %s\n"), host, tls_info(t));
    struct tls_peer p;
    for (int i = 0; tls_peer_cert(t, i, &p); i++)
        fprintf(stderr, TR("  인증서 %d: %s (%s, %s ~ %s)\n", "  certificate %d: %s (%s, %s to %s)\n"), i, p.cn, p.key,
                date_str(p.not_before), date_str(p.not_after));
}

static int fetch_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "o:OqIt:kc:v");
    const char *out = NULL;
    bool remote_name = false, quiet = false, head = false, verbose = false;
    struct tls_config tc = { 0 };
    int timeout = 30;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'o': out = o.val; break;
        case 'O': remote_name = true; break;
        case 'q': quiet = true; break;
        case 'I': head = true; break;
        case 't': timeout = (int)parse_long(o.val, "-t"); break;
        case 'k': tc.insecure = true; break;
        case 'c': tc.ca_file = o.val; break;
        case 'v': verbose = true; break;
        default: usage();
        }
    }
    if (o.ind >= argc) usage();
    signal(SIGPIPE, SIG_IGN);
    tc.alpn = "http/1.1";
    struct url u;
    if (!parse_url(argv[o.ind], &u)) diex(2, TR("%s: 주소(URL)가 이상합니다", "%s: bad URL"), argv[o.ind]);
    char outname[256];
    if (remote_name) {
        const char *b = strrchr(u.path, '/');
        b = b && b[1] ? b + 1 : "index.html";
        snprintf(outname, sizeof outname, "%.*s", (int)strcspn(b, "?#"), b);
        out = outname;
    }
    double t0 = now_s();
    for (int hops = 0; hops < 6; hops++) {
        int s = tcp_connect_to(u.host, u.port, timeout);
        if (s < 0) return 1;
        struct tls *t = NULL;
        if (u.tls) {
            char err[300];
            t = tls_connect(s, u.host, &tc, err, sizeof err);
            if (!t) diex(1, TR("%s: 안전하게 연결하지 못했습니다: %s", "%s: TLS failed: %s"), u.host, err);
            if (verbose) tls_show(t, u.host);
            else if (tc.insecure && !quiet)
                fprintf(stderr, TR("경고: %s의 인증서를 확인하지 않았습니다 (-k)\n", "warning: %s's certificate was not checked (-k)\n"), u.host);
        }
        char req[3072];
        int rl;
        if (u.port == (u.tls ? 443 : 80)) rl = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: %s\r\n", head ? "HEAD" : "GET", u.path, u.host);
        else rl = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: %s:%d\r\n", head ? "HEAD" : "GET", u.path, u.host, u.port);
        rl += snprintf(req + rl, sizeof req - (size_t)rl,
                       "User-Agent: Ditto-fetch/1.0\r\nAccept: */*\r\nConnection: close\r\n\r\n");
        if (t ? tls_write(t, req, (size_t)rl) < 0 : write_all(s, req, (size_t)rl) < 0) {
            if (t) diex(1, TR("요청 보내기: %s", "sending the request: %s"), tls_error(t));
            diee(1, TR("요청 보내기", "sending the request"));
        }
        static struct rd r;
        memset(&r, 0, sizeof r);
        r.fd = s;
        r.tls = t;
        char line[4096];
        if (!rd_line(&r, line, sizeof line)) diex(1, TR("%s: 응답이 없습니다", "%s: no response"), u.host);
        int status = 0;
        if (sscanf(line, "HTTP/%*d.%*d %d", &status) != 1) diex(1, TR("HTTP 응답이 아닙니다: %s", "not an HTTP response: %s"), line);
        if (head) printf("%s\n", line);
        long long clen = -1;
        bool chunked = false;
        char location[2048] = "";
        while (rd_line(&r, line, sizeof line) && *line) {
            if (head) printf("%s\n", line);
            if (!strncasecmp(line, "Content-Length:", 15)) clen = atoll(line + 15);
            else if (!strncasecmp(line, "Transfer-Encoding:", 18) && strstr(line + 18, "chunked")) chunked = true;
            else if (!strncasecmp(line, "Location:", 9)) {
                const char *v = line + 9;
                while (*v == ' ') v++;
                snprintf(location, sizeof location, "%.2047s", v);
            }
        }
        if (status >= 300 && status < 400 && *location && !head) {
            tls_close(t);
            close(s);
            if (location[0] == '/') snprintf(u.path, sizeof u.path, "%s", location);
            else if (!parse_url(location, &u)) diex(1, TR("옮겨 간 주소가 이상합니다: %s", "bad redirect: %s"), location);
            if (!quiet) fprintf(stderr, TR("→ %s\n", "-> %s\n"), location);
            continue;
        }
        if (head) {
            tls_close(t);
            close(s);
            return status < 400 ? 0 : 1;
        }
        if (status >= 400) {
            tls_close(t);
            close(s);
            diex(1, TR("%s: 서버가 %d번으로 답했습니다", "%s: the server answered %d"), argv[o.ind], status);
        }
        int fd = 1;
        if (out && strcmp(out, "-")) {
            fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0) diee(1, "%s", out);
        }
        unsigned long long total = 0;
        static char buf[16384];
        bool ok = true;
        if (chunked) {
            for (;;) {
                if (!rd_line(&r, line, sizeof line)) { ok = false; break; }
                unsigned long long n = strtoull(line, NULL, 16);
                if (!n) break;
                while (n) {
                    ssize_t k = rd_read(&r, buf, n < sizeof buf ? n : sizeof buf);
                    if (k <= 0) { ok = false; break; }
                    if (write_all(fd, buf, (size_t)k) < 0) diee(1, "%s", out ? out : TR("표준 출력", "stdout"));
                    n -= (unsigned long long)k;
                    total += (unsigned long long)k;
                }
                if (!ok) break;
                rd_line(&r, line, sizeof line);    /* the CRLF after the chunk */
            }
        } else {
            for (;;) {
                if (clen >= 0 && total >= (unsigned long long)clen) break;
                size_t want = sizeof buf;
                if (clen >= 0 && (unsigned long long)clen - total < want) want = (size_t)((unsigned long long)clen - total);
                ssize_t k = rd_read(&r, buf, want);
                if (k < 0) { ok = false; break; }
                if (k == 0) {
                    if (clen >= 0) ok = false;
                    /* no length, and no close_notify: someone may have cut it short */
                    else if (t && !tls_clean_end(t) && !quiet)
                        warnx(TR("서버가 TLS를 끝맺지 않고 끊었습니다: 끝까지 받았는지 알 수 없습니다",
                                 "the server closed without ending TLS: the data may be cut short"));
                    break;
                }
                if (write_all(fd, buf, (size_t)k) < 0) diee(1, "%s", out ? out : TR("표준 출력", "stdout"));
                total += (unsigned long long)k;
            }
        }
        tls_close(t);
        close(s);
        if (fd != 1) close(fd);
        if (!ok) diex(1, TR("받다가 끊겼습니다 (%llu바이트 받음)", "the transfer was cut off (%llu bytes)"), total);
        if (!quiet && fd != 1) {
            double dt = now_s() - t0;
            char sz[16], rate[16];
            human_size(sz, sizeof sz, total);
            human_size(rate, sizeof rate, (unsigned long long)((double)total / (dt > 0.001 ? dt : 0.001)));
            fprintf(stderr, TR("%s 저장함: %sB, %.1f초 (%sB/초)\n", "saved %s: %sB in %.1f s (%sB/s)\n"), out, sz, dt, rate);
        }
        return 0;
    }
    diex(1, TR("너무 여러 번 옮겨 갔습니다", "too many redirects"));
}

/* ================================================================ */
/* tls                                                              */

static int tls_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "kc:2a:nt:s:");
    struct tls_config tc = { 0 };
    bool only_show = false;
    int timeout = 30;
    const char *name = NULL;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'k': tc.insecure = true; break;
        case 'c': tc.ca_file = o.val; break;
        case '2': tc.max_version = 0x0303; break;
        case 'a': tc.alpn = o.val; break;
        case 'n': only_show = true; break;
        case 't': timeout = (int)parse_long(o.val, "-t"); break;
        case 's': name = o.val; break;
        default: usage();
        }
    }
    if (o.ind >= argc) usage();
    signal(SIGPIPE, SIG_IGN);
    char host[256];
    snprintf(host, sizeof host, "%s", argv[o.ind]);
    int port = 443;
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon = 0;
        port = (int)parse_long(colon + 1, TR("포트", "port"));
    }
    if (o.ind + 1 < argc) port = (int)parse_long(argv[o.ind + 1], TR("포트", "port"));
    if (port <= 0 || port > 65535) usage();
    int s = tcp_connect_to(host, port, timeout);
    if (s < 0) return 1;
    char err[300];
    double t0 = now_s();
    struct tls *t = tls_connect(s, name ? name : host, &tc, err, sizeof err);
    if (!t) diex(1, TR("%s: 안전하게 연결하지 못했습니다: %s", "%s: TLS failed: %s"), host, err);
    tls_show(t, name ? name : host);
    fprintf(stderr, TR("  핸드셰이크 %.0fms\n", "  handshake %.0f ms\n"), (now_s() - t0) * 1000);
    if (only_show) {
        tls_close(t);
        close(s);
        return 0;
    }
    /* no time limit once connected: wait as long as either side does */
    struct timeval none = { 0, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &none, sizeof none);
    bool in_open = true;
    static char buf[16384];
    for (;;) {
        if (!tls_pending(t)) {
            struct pollfd p[2] = { { s, POLLIN, 0 }, { 0, POLLIN, 0 } };
            if (poll(p, in_open ? 2 : 1, -1) < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (in_open && p[1].revents) {
                ssize_t n = read(0, buf, sizeof buf);
                if (n <= 0) in_open = false;          /* keep reading the answer */
                else if (tls_write(t, buf, (size_t)n) < 0) diex(1, "%s", tls_error(t));
            }
            if (!p[0].revents) continue;
        }
        ssize_t n = tls_read(t, buf, sizeof buf);
        if (n < 0) diex(1, "%s", tls_error(t));
        if (n == 0) break;
        if (write_all(1, buf, (size_t)n) < 0) break;
    }
    tls_close(t);
    close(s);
    return 0;
}

/* ================================================================ */
/* nc                                                               */

static int nc_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "lup:w:zvk");
    bool listen_mode = false, udp = false, scan = false, verbose = false, keep = false;
    int port = -1, wait_s = 0;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'l': listen_mode = true; break;
        case 'u': udp = true; break;
        case 'p': port = (int)parse_long(o.val, "-p"); break;
        case 'w': wait_s = (int)parse_long(o.val, "-w"); break;
        case 'z': scan = true; break;
        case 'v': verbose = true; break;
        case 'k': keep = true; break;
        default: usage();
        }
    }
    signal(SIGPIPE, SIG_IGN);
    int s, l = -1;
    if (listen_mode) {
        if (o.ind < argc) port = (int)parse_long(argv[o.ind++], TR("포트", "port"));
        if (port < 0 || port > 65535) usage();
        l = socket(AF_INET, (udp ? SOCK_DGRAM : SOCK_STREAM) | SOCK_CLOEXEC, 0);
        int one = 1;
        setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        if (bind(l, (struct sockaddr *)&a, sizeof a) < 0) diee(1, TR("%d번 포트", "port %d"), port);
        if (udp) {
            /* the first datagram's sender becomes the other end */
            char buf[65536];
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            ssize_t n = recvfrom(l, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
            if (n < 0) diee(1, "recv");
            connect(l, (struct sockaddr *)&from, fl);
            write_all(1, buf, (size_t)n);
            s = l;
        } else {
            if (listen(l, 1) < 0) diee(1, "listen");
            if (verbose) fprintf(stderr, TR("%d번 포트에서 기다립니다\n", "listening on port %d\n"), port);
again:
            s = accept4(l, NULL, NULL, SOCK_CLOEXEC);
            if (s < 0) diee(1, "accept");
            if (!keep) close(l);
        }
    } else {
        if (o.ind + 2 > argc) usage();
        const char *host = argv[o.ind];
        port = (int)parse_long(argv[o.ind + 1], TR("포트", "port"));
        if (scan) {
            int fd = tcp_connect_to(host, port, wait_s ? wait_s : 3);
            if (fd < 0) return 1;
            if (verbose) fprintf(stderr, TR("%s %d번 포트: 열려 있음\n", "%s port %d: open\n"), host, port);
            close(fd);
            return 0;
        }
        if (udp) {
            uint32_t ip;
            if (!resolve(host, &ip, NULL, 0)) return 1;
            s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            struct sockaddr_in a;
            memset(&a, 0, sizeof a);
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)port);
            a.sin_addr.s_addr = ip;
            if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) diee(1, "connect");
        } else {
            s = tcp_connect_to(host, port, wait_s ? wait_s : 30);
            if (s < 0) return 1;
        }
    }
    /* pass data both ways until the other end closes */
    bool in_open = true;
    char buf[16384];
    int rc = 0;
    for (;;) {
        struct pollfd p[2] = { { s, POLLIN, 0 }, { 0, POLLIN, 0 } };
        int np = in_open ? 2 : 1;
        int t = (!in_open && udp) ? (wait_s ? wait_s * 1000 : 0) : (wait_s && !in_open ? wait_s * 1000 : -1);
        int r = poll(p, (nfds_t)np, t);
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(s, buf, sizeof buf);
            if (n <= 0) {
                if (n < 0 && errno != ECONNRESET) { warne(TR("받기", "receive")); rc = 1; }
                break;
            }
            if (write_all(1, buf, (size_t)n) < 0) break;
        }
        if (in_open && (p[1].revents & (POLLIN | POLLHUP))) {
            ssize_t n = read(0, buf, sizeof buf);
            if (n <= 0) {
                in_open = false;
                if (!udp) shutdown(s, SHUT_WR);
                else if (!wait_s) break;
                continue;
            }
            if (write_all(s, buf, (size_t)n) < 0) { warne(TR("보내기", "send")); rc = 1; break; }
        }
    }
    close(s);
    if (listen_mode && keep && !udp) {
        in_open = true;
        goto again;
    }
    return rc;
}

/* ================================================================ */
/* netstat                                                          */

static const char *const tcp_states[] = {
    "?", "ESTABLISHED", "SYN_SENT", "SYN_RECV", "FIN_WAIT1", "FIN_WAIT2", "TIME_WAIT",
    "CLOSE", "CLOSE_WAIT", "LAST_ACK", "LISTEN", "CLOSING",
};

static void inet_table(const char *file, const char *proto, bool listening, bool all)
{
    FILE *f = fopen(file, "r");
    if (!f) return;
    char line[512];
    fgets(line, sizeof line, f);
    while (fgets(line, sizeof line, f)) {
        unsigned la, lp, ra, rp, st, tx, rx;
        if (sscanf(line, " %*d: %X:%X %X:%X %X %X:%X", &la, &lp, &ra, &rp, &st, &tx, &rx) != 7) continue;
        bool is_listen = st == 10 || (!strcmp(proto, "udp") && !ra);
        if (!all && listening != is_listen) continue;
        char l[32], r[32];
        snprintf(l, sizeof l, "%s:%u", ip_str(la), lp);
        if (ra || rp) snprintf(r, sizeof r, "%s:%u", ip_str(ra), rp);
        else snprintf(r, sizeof r, "*:*");
        printf("%-5s %6u %6u %-21s %-21s %s\n", proto, rx, tx, l, r,
               !strcmp(proto, "udp") ? "" : st < 12 ? tcp_states[st] : "?");
    }
    fclose(f);
}

static void unix_table(bool listening, bool all)
{
    FILE *f = fopen("/proc/net/unix", "r");
    if (!f) return;
    char line[512];
    fgets(line, sizeof line, f);
    while (fgets(line, sizeof line, f)) {
        unsigned refs, proto, flags, type, st;
        unsigned long ino;
        char path[256] = "";
        int n = sscanf(line, "%*x: %X %X %X %X %X %lu %255s", &refs, &proto, &flags, &type, &st, &ino, path);
        if (n < 6) continue;
        bool is_listen = flags & 0x10000;
        if (!all && listening != is_listen) continue;
        const char *t = type == 1 ? "STREAM" : type == 2 ? "DGRAM" : type == 5 ? "SEQPACKET" : "?";
        printf("%-5s %-9s %-11s %s\n", "unix", t, is_listen ? "LISTEN" : st == 3 ? "CONNECTED" : "", path);
    }
    fclose(f);
}

static int netstat_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "tuxlan");
    bool t = false, u = false, x = false, l = false, a = false;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 't': t = true; break;
        case 'u': u = true; break;
        case 'x': x = true; break;
        case 'l': l = true; break;
        case 'a': a = true; break;
        case 'n': break;
        default: usage();
        }
    }
    if (!t && !u && !x) t = u = x = true;
    if (t || u) {
        col(TR("종류", "Proto"), 5);
        col(TR("받을큐", "Recv-Q"), 6);
        col(TR("보낼큐", "Send-Q"), 6);
        col(TR("이쪽 주소", "Local Address"), 21);
        col(TR("저쪽 주소", "Foreign Address"), 21);
        puts(TR("상태", "State"));
        if (t) inet_table("/proc/net/tcp", "tcp", l, a);
        if (u) inet_table("/proc/net/udp", "udp", l, a);
    }
    if (x) {
        if (t || u) putchar('\n');
        col(TR("종류", "Proto"), 5);
        col(TR("방식", "Type"), 9);
        col(TR("상태", "State"), 11);
        puts(TR("경로", "Path"));
        unix_table(l, a);
    }
    return 0;
}

/* ================================================================ */
/* httpd                                                            */

static const char *mime_type(const char *path)
{
    static const struct { const char *ext, *type; } m[] = {
        { ".html", "text/html; charset=utf-8" }, { ".htm", "text/html; charset=utf-8" },
        { ".txt", "text/plain; charset=utf-8" }, { ".md", "text/plain; charset=utf-8" },
        { ".han", "text/plain; charset=utf-8" }, { ".c", "text/plain; charset=utf-8" },
        { ".h", "text/plain; charset=utf-8" }, { ".css", "text/css" }, { ".js", "text/javascript" },
        { ".json", "application/json" }, { ".png", "image/png" }, { ".jpg", "image/jpeg" },
        { ".gif", "image/gif" }, { ".svg", "image/svg+xml" }, { ".pdf", "application/pdf" },
        { ".wasm", "application/wasm" },
    };
    const char *dot = strrchr(path, '.');
    if (dot)
        for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
            if (!strcasecmp(dot, m[i].ext)) return m[i].type;
    return "application/octet-stream";
}

static void http_reply(int c, int status, const char *reason, const char *type, long long len, bool head_only,
                       const char *body)
{
    char h[512];
    int n = snprintf(h, sizeof h, "HTTP/1.0 %d %s\r\nServer: Ditto-httpd/1.0\r\nContent-Type: %s\r\n"
                     "Content-Length: %lld\r\nConnection: close\r\n\r\n", status, reason, type, len);
    write_all(c, h, (size_t)n);
    if (body && !head_only) write_all(c, body, strlen(body));
}

static void http_error(int c, int status, const char *reason, bool head_only)
{
    char body[256];
    snprintf(body, sizeof body, "<!doctype html><meta charset=utf-8><h1>%d %s</h1>\n", status, reason);
    http_reply(c, status, reason, "text/html; charset=utf-8", (long long)strlen(body), head_only, body);
}

/* %xx in a path */
static bool url_decode(char *s)
{
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '%') {
            if (!r[1] || !r[2]) return false;
            char hex[3] = { r[1], r[2], 0 };
            char *end;
            long v = strtol(hex, &end, 16);
            if (*end || v == 0) return false;
            *w++ = (char)v;
            r += 2;
        } else {
            *w++ = *r;
        }
    }
    *w = 0;
    return true;
}

static void serve_dir(int c, const char *fs_path, const char *url, bool head_only)
{
    DIR *d = opendir(fs_path);
    if (!d) {
        http_error(c, 403, "Forbidden", head_only);
        return;
    }
    size_t cap = 4096, len = 0;
    char *b = malloc(cap);
    if (!b) {
        closedir(d);
        return;
    }
#define ADD(...) do { \
        int k_ = snprintf(b + len, cap - len, __VA_ARGS__); \
        while ((size_t)k_ >= cap - len) { cap *= 2; b = realloc(b, cap); k_ = snprintf(b + len, cap - len, __VA_ARGS__); } \
        len += (size_t)k_; \
    } while (0)
    ADD("<!doctype html><meta charset=utf-8><title>%s</title><h1>%s</h1><ul>\n", url, url);
    if (strcmp(url, "/")) ADD("<li><a href=\"..\">..</a>\n");
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        bool dir = e->d_type == DT_DIR;
        ADD("<li><a href=\"%s%s\">%s%s</a>\n", e->d_name, dir ? "/" : "", e->d_name, dir ? "/" : "");
    }
    ADD("</ul><p><small>Ditto httpd</small>\n");
#undef ADD
    closedir(d);
    http_reply(c, 200, "OK", "text/html; charset=utf-8", (long long)len, head_only, NULL);
    if (!head_only) write_all(c, b, len);
    free(b);
}

static void serve(int c, const char *root, const char *peer)
{
    struct timeval tv = { 10, 0 };
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    static struct rd r;
    memset(&r, 0, sizeof r);
    r.fd = c;
    char line[4096], method[16], target[2048];
    if (!rd_line(&r, line, sizeof line)) return;
    if (sscanf(line, "%15s %2047s", method, target) != 2) {
        http_error(c, 400, "Bad Request", false);
        return;
    }
    while (rd_line(&r, line, sizeof line) && *line) {}  /* headers: not needed */
    bool head_only = !strcmp(method, "HEAD");
    int status = 200;
    if (strcmp(method, "GET") && !head_only) {
        http_error(c, status = 501, "Not Implemented", false);
        goto log;
    }
    target[strcspn(target, "?#")] = 0;
    if (target[0] != '/' || !url_decode(target) || strstr(target, "/../") ||
        (strlen(target) >= 3 && !strcmp(target + strlen(target) - 3, "/.."))) {
        http_error(c, status = 400, "Bad Request", head_only);
        goto log;
    }
    char path[4096];
    snprintf(path, sizeof path, "%s%s", root, target);
    struct stat st;
    if (stat(path, &st) < 0) {
        http_error(c, status = 404, "Not Found", head_only);
        goto log;
    }
    if (S_ISDIR(st.st_mode)) {
        if (target[strlen(target) - 1] != '/') {
            char loc[2200];
            int n = snprintf(loc, sizeof loc, "HTTP/1.0 301 Moved Permanently\r\nLocation: %s/\r\nContent-Length: 0\r\n\r\n", target);
            write_all(c, loc, (size_t)n);
            status = 301;
            goto log;
        }
        char idx[4200];
        snprintf(idx, sizeof idx, "%sindex.html", path);
        if (stat(idx, &st) == 0 && S_ISREG(st.st_mode)) snprintf(path, sizeof path, "%.4095s", idx);
        else {
            serve_dir(c, path, target, head_only);
            goto log;
        }
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        http_error(c, status = 403, "Forbidden", head_only);
        goto log;
    }
    http_reply(c, 200, "OK", mime_type(path), (long long)st.st_size, head_only, NULL);
    if (!head_only) {
        static char buf[65536];
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0)
            if (write_all(c, buf, (size_t)n) < 0) break;
    }
    close(fd);
log:
    fprintf(stderr, "%s %s %s %d\n", peer, method, target, status);
}

static int httpd_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "p:");
    int port = 8080;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'p': port = (int)parse_long(o.val, "-p"); break;
        default: usage();
        }
    }
    char root[2048];
    if (!realpath(o.ind < argc ? argv[o.ind] : ".", root)) diee(1, "%s", o.ind < argc ? argv[o.ind] : ".");
    if (!strcmp(root, "/")) root[0] = 0;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);           /* no zombies from the connections */
    int l = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (bind(l, (struct sockaddr *)&a, sizeof a) < 0) diee(1, TR("%d번 포트", "port %d"), port);
    if (listen(l, 64) < 0) diee(1, "listen");
    fprintf(stderr, TR("httpd: %s 를 %d번 포트로 내보냅니다\n", "httpd: serving %s on port %d\n"), *root ? root : "/", port);
    for (;;) {
        struct sockaddr_in peer;
        socklen_t pl = sizeof peer;
        int c = accept4(l, (struct sockaddr *)&peer, &pl, SOCK_CLOEXEC);
        if (c < 0) {
            if (errno == EINTR) continue;
            diee(1, "accept");
        }
        pid_t pid = fork();
        if (pid == 0) {
            close(l);
            char who[32];
            snprintf(who, sizeof who, "%s", ip_str(peer.sin_addr.s_addr));
            serve(c, root, who);
            shutdown(c, SHUT_WR);
            close(c);
            _exit(0);
        }
        close(c);
    }
}

/* ================================================================ */

const struct command net_commands[] = {
    { "ifconfig", ifconfig_main, "[-l] [이름 [주소[/길이]] [netmask 마스크] [up|down] [mtu 크기]]",
      "네트워크 인터페이스를 보여 주거나 설정합니다.\n  ifconfig              모두 보기\n  ifconfig eth0 10.0.2.15/24   주소 정하고 켜기\n  ifconfig eth0 down    끄기\n  -l  이름만",
      "Show or configure network interfaces.\n  ifconfig eth0 10.0.2.15/24  set an address and bring it up\n  -l names only" },
    { "route", route_main, "[-n] | add|del [default | 주소[/길이]] [netmask 마스크] [gw 거쳐갈곳] [dev 이름]",
      "경로표를 보여 주거나 바꿉니다.\n  route add default gw 10.0.2.2\n  route add 192.168.1.0/24 dev eth0\n  route del default",
      "Show or change the routing table.\n  route add default gw 10.0.2.2\n  route del default" },
    { "dhcp", dhcp_main, "[-qn] [-t 초] [인터페이스]",
      "DHCP로 주소를 받아 인터페이스, 기본 경로, /etc/resolv.conf를 설정합니다 (기본 eth0).\n  -q  조용히    -t  기다릴 시간 (기본 10초)    -n  설정하지 않고 보기만",
      "Get an address by DHCP and configure the interface, default route and /etc/resolv.conf.\n  -q quiet  -t seconds to wait  -n show only" },
    { "ping", ping_main, "[-q] [-c 횟수] [-i 간격] [-W 대기] [-s 크기] 호스트",
      "호스트에 ICMP 에코를 보내 살아 있는지와 왕복 시간을 봅니다. Ctrl-C로 멈춥니다.\n  -c  보낼 횟수    -i  간격(초)    -W  마지막 응답을 기다릴 시간    -s  데이터 크기",
      "Send ICMP echo requests.\n  -c count  -i interval  -W wait  -s size  -q quiet" },
    { "host", host_main, "이름...", "이름을 주소로 찾아 줍니다 (DNS와 /etc/hosts).", "Look up names (DNS and /etc/hosts)." },
    { "fetch", fetch_main, "[-qIOkv] [-o 파일] [-t 초] [-c 루트파일] URL",
      "HTTP나 HTTPS로 받아 표준 출력이나 파일에 씁니다. 옮겨 간 주소도 따라갑니다.\n  -o  파일로    -O  URL의 이름으로 저장    -I  머리글만    -q  조용히    -t  기다릴 시간\n  -v  TLS 연결과 인증서 보이기    -c  믿을 루트 인증서 파일 (기본 /etc/ssl/certs/ca-certificates.crt)\n  -k  인증서를 확인하지 않기 (위험: 시험용)",
      "Download over HTTP or HTTPS (follows redirects).\n  -o file  -O name from the URL  -I headers only  -q quiet  -t timeout\n  -v show the TLS connection  -c root certificates file  -k do not check the certificate (unsafe)" },
    { "tls", tls_main, "[-kn2] [-c 루트파일] [-a 프로토콜] [-s 이름] 호스트[:포트] [포트]",
      "TLS로 연결해 버전, 암호 방식, 서버의 인증서를 보여 주고, 표준 입출력과 데이터를 주고받습니다 (기본 443번).\n  -n  보여 주기만 하고 끊기    -2  TLS 1.2까지만    -a  ALPN 프로토콜    -s  인증서에서 찾을 이름\n  -c  믿을 루트 인증서 파일    -k  인증서를 확인하지 않기",
      "Connect with TLS, show the version, cipher and certificates, then copy data both ways (port 443 by default).\n  -n show only  -2 TLS 1.2 at most  -a ALPN protocol  -s name to check\n  -c root certificates  -k do not check" },
    { "nc", nc_main, "[-uvz] [-w 초] 호스트 포트 | -l [-ukv] [-p] 포트",
      "포트에 연결하거나 포트에서 기다리며 표준 입출력과 데이터를 주고받습니다.\n  -l  기다리기    -u  UDP    -z  열렸는지만 보기    -k  연결이 끝나도 계속 기다리기    -w  시간 제한",
      "Connect to or listen on a port and copy data both ways.\n  -l listen  -u UDP  -z scan  -k keep listening  -w timeout" },
    { "netstat", netstat_main, "[-tuxlan]",
      "열린 소켓을 보여 줍니다.\n  -t  TCP    -u  UDP    -x  유닉스 소켓    -l  기다리는 것만    -a  모두",
      "Show open sockets.\n  -t TCP  -u UDP  -x unix  -l listening  -a all" },
    { "httpd", httpd_main, "[-p 포트] [디렉터리]",
      "디렉터리를 HTTP로 내보냅니다 (기본 8080번 포트, 지금 디렉터리). 연결마다 프로세스 하나.",
      "Serve a directory over HTTP (port 8080 and the current directory by default)." },
    { NULL, NULL, NULL, NULL, NULL },
};
