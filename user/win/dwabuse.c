/*
 * dwabuse: programs misbehaving towards the display server, for
 * check-wayland (tools/wltest.c).  dwin must stay up through all of it:
 *
 *   - a client that sends garbage: random bytes, short messages,
 *     unknown request types, window ids it never made, a DW_CREATE with
 *     a picture too big, too small or without a file;
 *   - a client that connects and goes away before reading the greeting,
 *     and one that goes away just after sending a request;
 *   - a client that never reads what dwin sends it, while dwin sends a lot;
 *   - a client that makes a window and then cuts its picture's file down
 *     to nothing (dwin reading the picture would fault: SIGBUS);
 *   - a client that passes a dozen files with one message.
 *
 * Then a well-behaved client connects, makes a window and draws it, and
 * dwabuse prints "dwabuse: dwin still answers" (or "dwabuse: FAIL ...").
 *
 * SPDX-License-Identifier: MIT
 */
#include "proto.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int connect_dwin(void)
{
    const char *path = getenv("DWIN_SOCKET");
    if (!path || !*path) path = DWIN_SOCKET;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        close(s);
        return -1;
    }
    return s;
}

static int hello(int s)
{
    struct dw_ev_hello h;
    struct pollfd p = { s, POLLIN, 0 };
    if (poll(&p, 1, 5000) != 1) return -1;
    ssize_t n = recv(s, &h, sizeof h, 0);
    return n == (ssize_t)sizeof h && h.hd.type == DW_EV_HELLO ? 0 : -1;
}

static int send_fds(int s, const void *msg, size_t len, const int *fds, int nfd)
{
    struct iovec iov = { (void *)msg, len };
    union { struct cmsghdr h; char buf[CMSG_SPACE(16 * sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (nfd > 0) {
        m.msg_control = u.buf;
        m.msg_controllen = CMSG_SPACE((size_t)nfd * sizeof(int));
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN((size_t)nfd * sizeof(int));
        memcpy(CMSG_DATA(h), fds, (size_t)nfd * sizeof(int));
    }
    return sendmsg(s, &m, MSG_NOSIGNAL) == (ssize_t)len ? 0 : -1;
}

static int picture(int w, int h)
{
    int fd = memfd_create("dwabuse", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)w * h * 4) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void create(int s, uint32_t id, int w, int h, int fd, const char *title)
{
    struct dw_create c = { { DW_CREATE, id }, 100, 100, (uint32_t)w, (uint32_t)h, 0, { 0 } };
    snprintf(c.title, sizeof c.title, "%s", title);
    send_fds(s, &c, sizeof c, &fd, fd >= 0);
}

static void damage(int s, uint32_t id, int x, int y, int w, int h)
{
    struct dw_damage d = { { DW_DAMAGE, id }, x, y, w, h };
    send_fds(s, &d, sizeof d, NULL, 0);
}

static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&t, NULL);
}

static int alive(const char *after)
{
    int s = connect_dwin();
    if (s < 0 || hello(s) < 0) {
        fprintf(stderr, "dwabuse: FAIL dwin no longer answers after %s\n", after);
        
        return 0;
    }
    close(s);
    fprintf(stderr, "dwabuse: dwin survived %s\n", after);
    
    return 1;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    srand(1234);
    int ok = 1;

    /* garbage */
    int s = connect_dwin();
    if (s < 0) {
        fprintf(stderr, "dwabuse: FAIL no dwin to connect to\n");
        return 1;
    }
    hello(s);
    for (int i = 0; i < 2000; i++) {
        unsigned char b[256];
        size_t n = (size_t)(rand() % (int)sizeof b) + 1;
        for (size_t k = 0; k < n; k++) b[k] = (unsigned char)rand();
        if (i % 3 == 0 && n >= 8) {                     /* a known type, for a window that isn't there */
            uint32_t t = (uint32_t)(1 + rand() % 8), id = (uint32_t)rand();
            memcpy(b, &t, 4);
            memcpy(b + 4, &id, 4);
        }
        send_fds(s, b, n, NULL, 0);
        if (i % 200 == 0) sleep_ms(5);
    }
    int big = picture(1, 1);
    create(s, 1, 100000, 100000, big, "too big");
    create(s, 2, 64, 64, big, "file too small");
    create(s, 3, 64, 64, -1, "no file");
    create(s, 4, -5, 7, big, "negative");
    close(big);
    struct dw_buffer nb = { { DW_BUFFER, 77 }, 10, 10 };
    send_fds(s, &nb, sizeof nb, NULL, 0);
    close(s);
    ok &= alive("garbage");

    /* gone before the greeting, and just after a request */
    for (int i = 0; i < 20; i++) {
        s = connect_dwin();
        if (s >= 0) close(s);
    }
    s = connect_dwin();
    if (s >= 0) {
        int fd = picture(64, 64);
        create(s, 9, 64, 64, fd, "gone at once");
        close(fd);
        close(s);
    }
    ok &= alive("clients that left mid-way");

    /* a client that never reads: dwin has a lot to tell a window (it is
       moved over and over with the pointer warp), none of it read */
    s = connect_dwin();
    if (s >= 0) {
        int fd = picture(200, 150);
        create(s, 5, 200, 150, fd, "never reads");
        close(fd);
        for (int i = 0; i < 3000; i++) damage(s, 5, 0, 0, 200, 150);
        struct dw_warp w = { { DW_WARP, 5 }, 10, 10 };
        for (int i = 0; i < 500; i++) send_fds(s, &w, sizeof w, NULL, 0);
    }
    ok &= alive("a client that never reads");
    if (s >= 0) close(s);

    /* the picture's file cut down while dwin shows it */
    s = connect_dwin();
    if (s >= 0 && hello(s) == 0) {
        int fd = picture(300, 200);
        create(s, 6, 300, 200, fd, "shrinks");
        sleep_ms(300);
        if (ftruncate(fd, 0) < 0) perror("dwabuse: ftruncate");
        for (int i = 0; i < 20; i++) {
            damage(s, 6, 0, 0, 300, 200);
            sleep_ms(50);
        }
        sleep_ms(500);
        close(fd);
        ok &= alive("a picture cut down under it");
        close(s);
    }

    /* many files with one message */
    s = connect_dwin();
    if (s >= 0) {
        int fds[12];
        for (int i = 0; i < 12; i++) fds[i] = picture(32, 32);
        struct dw_create c = { { DW_CREATE, 11 }, 10, 10, 32, 32, 0, "many files" };
        send_fds(s, &c, sizeof c, fds, 12);
        for (int i = 0; i < 12; i++) close(fds[i]);
        sleep_ms(200);
        close(s);
    }
    ok &= alive("a dozen files in one message");

    /* and a good one: a window that shows */
    s = connect_dwin();
    if (s < 0 || hello(s) < 0) ok = 0;
    else {
        int fd = picture(160, 100);
        uint32_t *px = mmap(NULL, 160 * 100 * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (px != MAP_FAILED)
            for (int i = 0; i < 160 * 100; i++) px[i] = 0xff16a34a;
        create(s, 1, 160, 100, fd, "dwabuse ok");
        damage(s, 1, 0, 0, 160, 100);
        close(fd);
        sleep_ms(500);
        ok &= alive("all of it");
    }
    fprintf(stderr, ok ? "dwabuse: dwin still answers\n" : "dwabuse: FAIL\n");
    
    pause();                    /* the good window stays until dwin ends */
    return ok ? 0 : 1;
}
