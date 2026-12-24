/*
 * net.c: sockets, on this machine (loopback and AF_UNIX).
 *
 * Each case checks what a Linux program relies on: the errors, the
 * blocking rules, poll, and the data arriving whole and in order.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../lib/t.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <stddef.h>
#include <time.h>

static struct sockaddr_in lo(int port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

/* A listening TCP socket on 127.0.0.1 and a free port; returns the fd. */
static int tcp_server(int *port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(s >= 0);
    int one = 1;
    CHECK(setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == 0);
    struct sockaddr_in a = lo(0);
    CHECK(bind(s, (struct sockaddr *)&a, sizeof a) == 0);
    CHECK(listen(s, 8) == 0);
    socklen_t l = sizeof a;
    CHECK(getsockname(s, (struct sockaddr *)&a, &l) == 0);
    *port = ntohs(a.sin_port);
    return s;
}

static int tcp_client(int port)
{
    int c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = lo(port);
    CHECK(connect(c, (struct sockaddr *)&a, sizeof a) == 0);
    return c;
}

static ssize_t read_all(int fd, void *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r <= 0) return got ? (ssize_t)got : r;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

T(loopback_interface_is_up)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(s >= 0);
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    strcpy(ifr.ifr_name, "lo");
    CHECK(ioctl(s, SIOCGIFFLAGS, &ifr) == 0);
    CHECK(ifr.ifr_flags & IFF_UP);
    CHECK(ifr.ifr_flags & IFF_LOOPBACK);
    CHECK(ioctl(s, SIOCGIFADDR, &ifr) == 0);
    CHECK(((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    strcpy(ifr.ifr_name, "nope0");
    CHECK_ERR(ioctl(s, SIOCGIFFLAGS, &ifr), ENODEV);
    close(s);
}

T(udp_round_trip)
{
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = lo(0);
    CHECK(bind(a, (struct sockaddr *)&sa, sizeof sa) == 0);
    socklen_t l = sizeof sa;
    CHECK(getsockname(a, (struct sockaddr *)&sa, &l) == 0);
    CHECK(sa.sin_port != 0);
    CHECK_EQ(sendto(b, "안녕", strlen("안녕"), 0, (struct sockaddr *)&sa, sizeof sa), strlen("안녕"));
    char buf[64];
    struct sockaddr_in from;
    l = sizeof from;
    ssize_t n = recvfrom(a, buf, sizeof buf, 0, (struct sockaddr *)&from, &l);
    CHECK_EQ(n, strlen("안녕"));
    CHECK(memcmp(buf, "안녕", (size_t)n) == 0);
    CHECK(from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    /* the reply goes back to where it came from */
    CHECK_EQ(sendto(a, "ok", 2, 0, (struct sockaddr *)&from, l), 2);
    CHECK_EQ(recv(b, buf, sizeof buf, 0), 2);
    /* a datagram too big for the buffer is cut, and the rest is gone */
    CHECK_EQ(sendto(b, "abcdef", 6, 0, (struct sockaddr *)&sa, sizeof sa), 6);
    CHECK_EQ(recv(a, buf, 3, MSG_TRUNC), 6);
    CHECK_ERR(recv(a, buf, sizeof buf, MSG_DONTWAIT), EAGAIN);
    close(a);
    close(b);
}

T(udp_to_a_closed_port_is_refused)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = lo(9);      /* discard: nobody listens */
    CHECK(connect(s, (struct sockaddr *)&sa, sizeof sa) == 0);
    CHECK_EQ(send(s, "x", 1, 0), 1);
    char c;
    /* the ICMP port-unreachable arrives as ECONNREFUSED on the next call */
    struct pollfd p = { s, POLLIN, 0 };
    poll(&p, 1, 1000);
    CHECK_ERR(recv(s, &c, 1, 0), ECONNREFUSED);
    close(s);
}

T(tcp_connect_and_echo)
{
    int port;
    int srv = tcp_server(&port);
    int c = tcp_client(port);
    struct sockaddr_in peer;
    socklen_t l = sizeof peer;
    int a = accept(srv, (struct sockaddr *)&peer, &l);
    CHECK(a >= 0);
    CHECK(peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    struct sockaddr_in me;
    l = sizeof me;
    CHECK(getsockname(c, (struct sockaddr *)&me, &l) == 0);
    CHECK(me.sin_port == peer.sin_port);
    CHECK_EQ(write(c, "hello", 5), 5);
    char buf[16];
    CHECK_EQ(read(a, buf, sizeof buf), 5);
    CHECK(memcmp(buf, "hello", 5) == 0);
    CHECK_EQ(write(a, "world!", 6), 6);
    CHECK_EQ(read_all(c, buf, 6), 6);
    CHECK(memcmp(buf, "world!", 6) == 0);
    /* close: the other end reads end of file */
    close(c);
    CHECK_EQ(read(a, buf, sizeof buf), 0);
    close(a);
    close(srv);
}

T(tcp_connect_to_a_closed_port_is_refused)
{
    int port;
    int srv = tcp_server(&port);
    close(srv);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = lo(port);
    CHECK_ERR(connect(c, (struct sockaddr *)&a, sizeof a), ECONNREFUSED);
    close(c);
}

/* A megabyte through, both ways at once, from two threads. */
static int bulk_fd;
static void *bulk_writer(void *arg)
{
    (void)arg;
    static unsigned char buf[65536];
    for (int i = 0; i < 16; i++) {
        for (size_t j = 0; j < sizeof buf; j++) buf[j] = (unsigned char)(i * 7 + j * 13);
        if (write(bulk_fd, buf, sizeof buf) != (ssize_t)sizeof buf) return (void *)1;
    }
    shutdown(bulk_fd, SHUT_WR);
    return NULL;
}

T(tcp_carries_a_megabyte_intact)
{
    int port;
    int srv = tcp_server(&port);
    int c = tcp_client(port);
    int a = accept(srv, NULL, NULL);
    bulk_fd = c;
    pthread_t th;
    double t0 = now();
    CHECK(pthread_create(&th, NULL, bulk_writer, NULL) == 0);
    static unsigned char got[65536];
    bool same = true;
    size_t total = 0;
    for (int i = 0; i < 16; i++) {
        ssize_t n = read_all(a, got, sizeof got);
        if (n != (ssize_t)sizeof got) { same = false; break; }
        for (size_t j = 0; j < sizeof got; j++)
            if (got[j] != (unsigned char)(i * 7 + j * 13)) { same = false; break; }
        total += (size_t)n;
    }
    char x;
    CHECK_EQ(read(a, &x, 1), 0);        /* the writer shut down its side */
    void *ret;
    pthread_join(th, &ret);
    CHECK(ret == NULL);
    CHECK(same);
    CHECK_EQ(total, 16 * 65536);
    double secs = now() - t0;
    printf("    1 MiB in %.0f ms\n", secs * 1000);
    CHECK(secs < 10);
    close(a);
    close(c);
    close(srv);
}

T(tcp_nonblocking_connect_and_poll)
{
    int port;
    int srv = tcp_server(&port);
    int c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_in a = lo(port);
    int r = connect(c, (struct sockaddr *)&a, sizeof a);
    CHECK(r == 0 || errno == EINPROGRESS);
    struct pollfd p = { c, POLLOUT, 0 };
    CHECK_EQ(poll(&p, 1, 2000), 1);
    CHECK(p.revents & POLLOUT);
    int err = -1;
    socklen_t l = sizeof err;
    CHECK(getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &l) == 0);
    CHECK_EQ(err, 0);
    /* nothing to read yet */
    char b;
    CHECK_ERR(read(c, &b, 1), EAGAIN);
    struct pollfd ps = { srv, POLLIN, 0 };
    CHECK_EQ(poll(&ps, 1, 2000), 1);
    int s = accept4(srv, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    CHECK(s >= 0);
    CHECK(fcntl(s, F_GETFD) & FD_CLOEXEC);
    CHECK(fcntl(s, F_GETFL) & O_NONBLOCK);
    fcntl(srv, F_SETFL, O_NONBLOCK);
    CHECK_ERR(accept(srv, NULL, NULL), EAGAIN);
    close(s);
    close(c);
    close(srv);
}

T(tcp_peer_closing_gives_hangup_and_epipe)
{
    signal(SIGPIPE, SIG_IGN);
    int port;
    int srv = tcp_server(&port);
    int c = tcp_client(port);
    int a = accept(srv, NULL, NULL);
    close(a);
    struct pollfd p = { c, POLLIN | POLLRDHUP, 0 };
    CHECK_EQ(poll(&p, 1, 2000), 1);
    CHECK(p.revents & POLLRDHUP);
    char b;
    CHECK_EQ(read(c, &b, 1), 0);
    /* the first write draws a reset; writes after it fail */
    write(c, "x", 1);
    usleep(100000);
    errno = 0;
    ssize_t r = write(c, "y", 1);
    CHECK(r == -1 && (errno == EPIPE || errno == ECONNRESET));
    close(c);
    close(srv);
    signal(SIGPIPE, SIG_DFL);
}

T(tcp_address_in_use)
{
    int port;
    int srv = tcp_server(&port);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = lo(port);
    CHECK_ERR(bind(s, (struct sockaddr *)&a, sizeof a), EADDRINUSE);
    close(s);
    close(srv);
}

T(tcp_options)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1, v = 0;
    socklen_t l = sizeof v;
    CHECK(setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) == 0);
    CHECK(getsockopt(s, IPPROTO_TCP, TCP_NODELAY, &v, &l) == 0);
    CHECK_EQ(v, 1);
    l = sizeof v;
    CHECK(getsockopt(s, SOL_SOCKET, SO_TYPE, &v, &l) == 0);
    CHECK_EQ(v, SOCK_STREAM);
    struct timeval tv = { 0, 200000 };
    CHECK(setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == 0);
    struct stat st;
    CHECK(fstat(s, &st) == 0);
    CHECK(S_ISSOCK(st.st_mode));
    CHECK_ERR(setsockopt(s, SOL_SOCKET, 9999, &one, sizeof one), ENOPROTOOPT);
    close(s);
}

T(recv_timeout_expires)
{
    int port;
    int srv = tcp_server(&port);
    int c = tcp_client(port);
    int a = accept(srv, NULL, NULL);
    struct timeval tv = { 0, 300000 };
    CHECK(setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == 0);
    double t0 = now();
    char b;
    CHECK_ERR(read(a, &b, 1), EAGAIN);
    double dt = now() - t0;
    CHECK(dt > 0.25 && dt < 2);
    close(a);
    close(c);
    close(srv);
}

T(many_connections)
{
    int port;
    int srv = tcp_server(&port);
    enum { N = 20 };
    int c[N], a[N];
    for (int i = 0; i < N; i++) {
        c[i] = tcp_client(port);
        a[i] = accept(srv, NULL, NULL);
        CHECK(a[i] >= 0);
    }
    for (int i = 0; i < N; i++) {
        char m = (char)('A' + i), r = 0;
        CHECK_EQ(write(c[i], &m, 1), 1);
        CHECK_EQ(read(a[i], &r, 1), 1);
        CHECK_EQ(r, m);
    }
    for (int i = 0; i < N; i++) {
        close(c[i]);
        close(a[i]);
    }
    close(srv);
}

/* ---- AF_UNIX ---- */

T(unix_socketpair_stream)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK_EQ(write(sv[0], "abc", 3), 3);
    CHECK_EQ(write(sv[0], "def", 3), 3);
    char buf[16];
    CHECK_EQ(read_all(sv[1], buf, 6), 6);
    CHECK(memcmp(buf, "abcdef", 6) == 0);
    close(sv[0]);
    CHECK_EQ(read(sv[1], buf, sizeof buf), 0);
    close(sv[1]);
}

T(unix_seqpacket_keeps_boundaries)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0);
    CHECK_EQ(write(sv[0], "one", 3), 3);
    CHECK_EQ(write(sv[0], "three", 5), 5);
    char buf[16];
    CHECK_EQ(read(sv[1], buf, sizeof buf), 3);
    CHECK_EQ(read(sv[1], buf, sizeof buf), 5);
    close(sv[0]);
    close(sv[1]);
}

/* shutdown(SHUT_RD) from another thread ends a recv blocked on the socket
 * with end of file (Firefox stops its sandbox reporter thread so). */
static void *blocked_reader(void *arg)
{
    char c;
    return (void *)(intptr_t)recv(*(int *)arg, &c, 1, 0);
}

T(unix_shutdown_wakes_a_blocked_reader)
{
    int types[] = { SOCK_SEQPACKET, SOCK_STREAM };
    for (int i = 0; i < 2; i++) {
        int sv[2];
        CHECK(socketpair(AF_UNIX, types[i], 0, sv) == 0);
        pthread_t th;
        CHECK(pthread_create(&th, NULL, blocked_reader, &sv[1]) == 0);
        usleep(100000);
        CHECK_EQ(shutdown(sv[1], SHUT_RD), 0);
        void *got;
        CHECK(pthread_join(th, &got) == 0);
        CHECK_EQ((intptr_t)got, 0);
        close(sv[0]);
        close(sv[1]);
    }
}

T(unix_path_listen_and_connect)
{
    const char *path = "/tmp/net-test.sock";
    unlink(path);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    CHECK(bind(s, (struct sockaddr *)&a, sizeof a) == 0);
    struct stat st;
    CHECK(stat(path, &st) == 0 && S_ISSOCK(st.st_mode));
    CHECK(listen(s, 4) == 0);
    /* the address is taken while the node exists */
    int s2 = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK_ERR(bind(s2, (struct sockaddr *)&a, sizeof a), EADDRINUSE);
    close(s2);
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(c, (struct sockaddr *)&a, sizeof a) == 0);
    int x = accept(s, NULL, NULL);
    CHECK(x >= 0);
    struct ucred cr;
    socklen_t l = sizeof cr;
    CHECK(getsockopt(x, SOL_SOCKET, SO_PEERCRED, &cr, &l) == 0);
    CHECK_EQ(cr.pid, getpid());
    struct sockaddr_un got;
    l = sizeof got;
    CHECK(getsockname(x, (struct sockaddr *)&got, &l) == 0);
    CHECK(strcmp(got.sun_path, path) == 0);
    CHECK_EQ(write(c, "ping", 4), 4);
    char buf[8];
    CHECK_EQ(read(x, buf, sizeof buf), 4);
    close(x);
    close(c);
    close(s);
    /* nobody listening now */
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK_ERR(connect(c, (struct sockaddr *)&a, sizeof a), ECONNREFUSED);
    close(c);
    unlink(path);
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK_ERR(connect(c, (struct sockaddr *)&a, sizeof a), ENOENT);
    close(c);
}

T(unix_abstract_dgram)
{
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, "\0ditto-test", 11);
    socklen_t al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 11);
    CHECK(bind(s, (struct sockaddr *)&a, al) == 0);
    int c = socket(AF_UNIX, SOCK_DGRAM, 0);
    CHECK_EQ(sendto(c, "hi", 2, 0, (struct sockaddr *)&a, al), 2);
    char buf[8];
    CHECK_EQ(recv(s, buf, sizeof buf, 0), 2);
    close(c);
    close(s);
}

T(unix_passes_a_file_descriptor)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    int p[2];
    CHECK(pipe(p) == 0);
    char dummy = 'x';
    struct iovec iov = { &dummy, 1 };
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    memset(&u, 0, sizeof u);
    struct msghdr m = { 0 };
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = u.buf;
    m.msg_controllen = sizeof u.buf;
    struct cmsghdr *cm = CMSG_FIRSTHDR(&m);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &p[1], sizeof(int));
    CHECK_EQ(sendmsg(sv[0], &m, 0), 1);
    close(p[1]);

    memset(&u, 0, sizeof u);
    struct msghdr r = { 0 };
    char got;
    struct iovec riov = { &got, 1 };
    r.msg_iov = &riov;
    r.msg_iovlen = 1;
    r.msg_control = u.buf;
    r.msg_controllen = sizeof u.buf;
    CHECK_EQ(recvmsg(sv[1], &r, MSG_CMSG_CLOEXEC), 1);
    cm = CMSG_FIRSTHDR(&r);
    CHECK(cm && cm->cmsg_type == SCM_RIGHTS);
    int fd = -1;
    if (cm) memcpy(&fd, CMSG_DATA(cm), sizeof fd);
    CHECK(fd >= 0);
    CHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC);
    /* the passed write end works */
    CHECK_EQ(write(fd, "z", 1), 1);
    char z;
    CHECK_EQ(read(p[0], &z, 1), 1);
    CHECK_EQ(z, 'z');
    close(fd);
    close(p[0]);
    close(sv[0]);
    close(sv[1]);
}

T(proc_net_lists_sockets)
{
    int port;
    int srv = tcp_server(&port);
    FILE *f = fopen("/proc/net/tcp", "r");
    CHECK(f != NULL);
    char line[256], want[16];
    snprintf(want, sizeof want, ":%04X", port);
    bool found = false;
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, want) && strstr(line, " 0A ")) found = true;
    if (f) fclose(f);
    CHECK(found);
    f = fopen("/proc/net/dev", "r");
    CHECK(f != NULL);
    found = false;
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, "lo:")) found = true;
    if (f) fclose(f);
    CHECK(found);
    close(srv);
}

T(sockets_across_fork)
{
    int port;
    int srv = tcp_server(&port);
    pid_t pid = fork();
    if (pid == 0) {
        int c = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = lo(port);
        if (connect(c, (struct sockaddr *)&a, sizeof a)) _exit(1);
        char buf[32];
        ssize_t n = read_all(c, buf, 5);
        _exit(n == 5 && !memcmp(buf, "Ditto", 5) ? 0 : 2);
    }
    int a = accept(srv, NULL, NULL);
    CHECK_EQ(write(a, "Ditto", 5), 5);
    int st;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    close(a);
    close(srv);
}

T_MAIN("net",
       TCASE(loopback_interface_is_up),
       TCASE(udp_round_trip),
       TCASE(udp_to_a_closed_port_is_refused),
       TCASE(tcp_connect_and_echo),
       TCASE(tcp_connect_to_a_closed_port_is_refused),
       TCASE(tcp_carries_a_megabyte_intact),
       TCASE(tcp_nonblocking_connect_and_poll),
       TCASE(tcp_peer_closing_gives_hangup_and_epipe),
       TCASE(tcp_address_in_use),
       TCASE(tcp_options),
       TCASE(recv_timeout_expires),
       TCASE(many_connections),
       TCASE(unix_socketpair_stream),
       TCASE(unix_seqpacket_keeps_boundaries),
       TCASE(unix_shutdown_wakes_a_blocked_reader),
       TCASE(unix_path_listen_and_connect),
       TCASE(unix_abstract_dgram),
       TCASE(unix_passes_a_file_descriptor),
       TCASE(proc_net_lists_sockets),
       TCASE(sockets_across_fork))
