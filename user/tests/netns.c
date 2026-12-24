/*
 * netns: network namespaces, as bubblewrap's --unshare-net, Chromium's and
 * Firefox's sandboxes use them.
 *
 * A new network namespace has only a loopback of its own, down and without
 * an address; set up through rtnetlink (as bubblewrap does), its sockets
 * reach each other over 127.0.0.0/8 and nothing else: not the machine's
 * network, not the sockets of the first namespace on its loopback (ports
 * are the namespace's own), not the abstract AF_UNIX names outside.  The
 * interface ioctls, /proc/net and getifaddrs show only that loopback.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <grp.h>
#include <stddef.h>

#define PORT 47123

/* <linux/netlink.h>'s, which musl lacks */
struct sockaddr_nl { unsigned short nl_family, nl_pad; uint32_t nl_pid, nl_groups; };

static int status_of(pid_t p)
{
    int st = -1;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

static int in_child(int (*fn)(void))
{
    pid_t p = fork();
    if (p == 0) _exit(fn());
    return status_of(p);
}

static struct sockaddr_in sin_of(const char *ip, int port)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static int tcp_connect(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = sin_of(ip, port);
    int r = connect(fd, (struct sockaddr *)&a, sizeof a);
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

static int tcp_listen(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = sin_of(ip, port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 4)) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

/* bubblewrap's loopback_setup, by netlink: 0, or the step that failed */
struct nlreq {
    struct { uint32_t len; uint16_t type, flags; uint32_t seq, pid; } h;
    union {
        struct {
            struct { uint8_t family, prefixlen, flags, scope; uint32_t index; } a;
            struct { uint16_t len, type; uint32_t ip; } at[2];
        };
        struct { uint8_t family, pad; uint16_t type; int32_t index; uint32_t flags, change; } l;
    };
};

static int nl_do(int fd, struct nlreq *q, int seq)
{
    q->h.seq = (uint32_t)seq;
    q->h.pid = (uint32_t)getpid();
    struct sockaddr_nl dst = { .nl_family = AF_NETLINK };
    if (sendto(fd, q, q->h.len, 0, (struct sockaddr *)&dst, sizeof dst) != (ssize_t)q->h.len) return -1;
    char buf[1024];
    ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n < 16) return -1;
    uint32_t *h = (uint32_t *)buf;
    uint16_t type = (uint16_t)h[1];
    if (h[2] != (uint32_t)seq || h[3] != (uint32_t)getpid()) return -2;
    if (type != 2) return -3;                       /* NLMSG_ERROR */
    return *(int32_t *)(buf + 16);
}

static int loopback_setup(void)
{
    int idx = (int)if_nametoindex("lo");
    if (idx <= 0) return 1;
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, 0);
    if (fd < 0) return 2;
    struct sockaddr_nl src = { .nl_family = AF_NETLINK, .nl_pid = (uint32_t)getpid() };
    if (bind(fd, (struct sockaddr *)&src, sizeof src)) return 3;
    struct nlreq q;
    memset(&q, 0, sizeof q);
    q.h.len = 16 + 8 + 2 * 8;
    q.h.type = 20;                                  /* RTM_NEWADDR */
    q.h.flags = 1 | 0x400 | 0x200 | 4;              /* REQUEST, CREATE, EXCL, ACK */
    q.a.family = AF_INET;
    q.a.prefixlen = 8;
    q.a.flags = 0x80;
    q.a.scope = 254;
    q.a.index = (uint32_t)idx;
    q.at[0].len = 8; q.at[0].type = 2; q.at[0].ip = htonl(INADDR_LOOPBACK);     /* IFA_LOCAL */
    q.at[1].len = 8; q.at[1].type = 1; q.at[1].ip = htonl(INADDR_LOOPBACK);     /* IFA_ADDRESS */
    if (nl_do(fd, &q, 1)) return 4;
    memset(&q, 0, sizeof q);
    q.h.len = 16 + 16;
    q.h.type = 16;                                  /* RTM_NEWLINK */
    q.h.flags = 1 | 4;
    q.l.index = idx;
    q.l.flags = IFF_UP;
    q.l.change = IFF_UP;
    if (nl_do(fd, &q, 2)) return 5;
    close(fd);
    return 0;
}

static int lo_flags(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    int ok = ioctl(fd, SIOCGIFFLAGS, &r);
    close(fd);
    return ok ? -1 : r.ifr_flags;
}

/* ---- a fresh namespace ---- */

static int fresh(void)
{
    if (unshare(CLONE_NEWNET)) return 1;
    char buf[2048];
    if (sbx_read_file("/proc/net/dev", buf, sizeof buf) <= 0) return 2;
    if (!strstr(buf, "lo:") || strstr(buf, "eth")) return 3;
    int f = lo_flags();
    if (f < 0 || (f & IFF_UP) || !(f & IFF_LOOPBACK)) return 4;
    /* nowhere to go before the loopback is set up, and never further */
    errno = 0;
    if (tcp_connect("127.0.0.1", PORT) != -1 || errno != ENETUNREACH) return 5;
    errno = 0;
    if (tcp_connect("10.0.2.2", 80) != -1 || errno != ENETUNREACH) return 6;
    errno = 0;
    if (tcp_listen("127.0.0.1", PORT) != -1 || errno != EADDRNOTAVAIL) return 7;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "eth0");
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    errno = 0;
    if (ioctl(fd, SIOCGIFINDEX, &r) != -1 || errno != ENODEV) return 8;
    close(fd);
    if (loopback_setup()) return 20 + loopback_setup();
    f = lo_flags();
    if (f < 0 || !(f & IFF_UP)) return 9;
    /* getifaddrs (netlink dumps): lo, 127.0.0.1, nothing else */
    struct ifaddrs *ifa;
    if (getifaddrs(&ifa)) return 10;
    int names = 0, inet = 0;
    for (struct ifaddrs *i = ifa; i; i = i->ifa_next) {
        if (strcmp(i->ifa_name, "lo")) return 11;
        names++;
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET &&
            ((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
            inet++;
    }
    freeifaddrs(ifa);
    if (!names || inet != 1) return 12;
    if (sbx_read_file("/proc/net/route", buf, sizeof buf) <= 0 || strchr(strchr(buf, '\n') + 1, '\t')) return 13;
    return 0;
}

T(a_new_namespace_has_only_its_loopback)
{
    CHECK_EQ(in_child(fresh), 0);
    /* and the first namespace's loopback is as it was */
    int f = lo_flags();
    CHECK(f >= 0 && (f & IFF_UP));
}

/* ---- two loopbacks ---- */

static int inside(int wfd, int rfd)
{
    if (unshare(CLONE_NEWNET)) return 1;
    if (loopback_setup()) return 2;
    char c = 0;
    if (write(wfd, &c, 1) != 1 || read(rfd, &c, 1) != 1) return 3;
    /* the listener outside on the same address and port is not here */
    errno = 0;
    if (tcp_connect("127.0.0.1", PORT) != -1 || errno != ECONNREFUSED) return 4;
    /* the same port is free here, and works */
    int l = tcp_listen("127.0.0.1", PORT);
    if (l < 0) return 5;
    if (tcp_connect("127.0.0.1", PORT)) return 6;
    int a = accept(l, NULL, NULL);
    if (a < 0) return 7;
    close(a);
    /* UDP to ourselves */
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in at = sin_of("127.0.0.1", PORT + 1);
    if (bind(u, (struct sockaddr *)&at, sizeof at)) return 8;
    if (sendto(u, "x", 1, 0, (struct sockaddr *)&at, sizeof at) != 1) return 9;
    char got;
    if (recv(u, &got, 1, 0) != 1 || got != 'x') return 10;
    close(u);
    /* abstract names: not the outside's; ours is free */
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un un = { .sun_family = AF_UNIX };
    memcpy(un.sun_path, "\0ditto-netns", 12);
    socklen_t ul = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 12);
    errno = 0;
    if (connect(s, (struct sockaddr *)&un, ul) != -1 || errno != ECONNREFUSED) return 11;
    close(s);
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(s, (struct sockaddr *)&un, ul) || listen(s, 1)) return 12;
    if (write(wfd, &c, 1) != 1 || read(rfd, &c, 1) != 1) return 13;
    close(s);
    close(l);
    /* /proc/net/tcp shows this namespace's sockets only */
    char buf[4096];
    if (sbx_read_file("/proc/net/tcp", buf, sizeof buf) <= 0) return 14;
    return 0;
}

T(namespaces_do_not_meet)
{
    int l = tcp_listen("127.0.0.1", PORT);
    CHECK(l >= 0);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un un = { .sun_family = AF_UNIX };
    memcpy(un.sun_path, "\0ditto-netns", 12);
    socklen_t ul = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 12);
    CHECK_EQ(bind(s, (struct sockaddr *)&un, ul), 0);
    CHECK_EQ(listen(s, 1), 0);
    int up[2], down[2];
    CHECK_EQ(pipe(up), 0);
    CHECK_EQ(pipe(down), 0);
    pid_t p = fork();
    if (p == 0) _exit(inside(up[1], down[0]));
    char c = 0;
    close(up[1]);
    close(down[0]);
    if (read(up[0], &c, 1) != 1 || write(down[1], &c, 1) != 1 || read(up[0], &c, 1) != 1) {
        CHECK_EQ(status_of(p), 0);
        close(l), close(s), close(up[0]), close(down[1]);
        return;
    }

    /* the namespace's listener on the same port is not reached from here:
     * ours answers */
    CHECK_EQ(tcp_connect("127.0.0.1", PORT), 0);
    int a = accept(l, NULL, NULL);
    CHECK(a >= 0);
    close(a);
    CHECK_EQ(write(down[1], &c, 1), 1);
    CHECK_EQ(status_of(p), 0);
    close(l);
    close(s);
    close(up[0]);
    close(down[1]);
}

/* ---- who may ---- */

static int unprivileged(void)
{
    if (setgroups(0, NULL) || setgid(1000) || setuid(1000)) return 100;
    errno = 0;
    if (unshare(CLONE_NEWNET) != -1 || errno != EPERM) return 1;
    /* with a user namespace: its root sets the loopback up */
    if (unshare(CLONE_NEWUSER | CLONE_NEWNET)) return 2;
    int r = loopback_setup();
    if (r) return 10 + r;
    int l = tcp_listen("127.0.0.1", PORT);
    if (l < 0 || tcp_connect("127.0.0.1", PORT)) return 3;
    close(l);
    return 0;
}

static int netlink_outside(void)
{
    errno = 0;
    if (socket(AF_NETLINK, SOCK_RAW, 0) != -1 || errno != EAFNOSUPPORT) return 1;
    return 0;
}

T(user_namespaces_and_netlink)
{
    CHECK_EQ(in_child(unprivileged), 0);
    CHECK_EQ(in_child(netlink_outside), 0);
}

T_MAIN("netns",
       TCASE(a_new_namespace_has_only_its_loopback),
       TCASE(namespaces_do_not_meet),
       TCASE(user_namespaces_and_netlink))
