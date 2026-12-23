/*
 * xclient: a small X11 program for the Xwayland test (tools/xwltest.c),
 * speaking the X11 protocol itself so it needs no library.
 *
 *     DISPLAY=:0 xclient
 *
 * It connects to display :0 (in Ditto, dwl starts Xwayland for it), looks
 * for the window manager (_NET_SUPPORTING_WM_CHECK), opens a 320x200 blue
 * window titled "X 시험" that takes WM_DELETE_WINDOW, and reports on
 * standard output, one line each, what happens: mapped (by the window
 * manager, with WM_STATE), exposed, given the focus, an orange
 * override-redirect popup at (50, 60) in it mapped, resized to 400x240
 * at its own request, a key or button that reaches it, and closed by the
 * window manager.  It exits after closing, 3 seconds after a key, or
 * after 60 seconds.
 *
 * Built on the build host (gcc -static) and run inside Ditto's Linux disk.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int fd = -1;
static uint16_t seq;
static uint32_t id_base, root, visual;
static uint8_t buf[65536];
static size_t len;

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

struct req { uint8_t b[512]; size_t n; };
static void rs(struct req *r, uint8_t op, uint8_t d) { r->b[0] = op; r->b[1] = d; r->n = 4; }
static void r8(struct req *r, uint8_t v) { r->b[r->n++] = v; }
static void r16(struct req *r, uint16_t v) { r8(r, (uint8_t)v); r8(r, (uint8_t)(v >> 8)); }
static void r32(struct req *r, uint32_t v) { r16(r, (uint16_t)v); r16(r, (uint16_t)(v >> 16)); }
static void rb(struct req *r, const void *p, size_t n) { memcpy(r->b + r->n, p, n); r->n += n; }

static uint16_t send_req(struct req *r)
{
    while (r->n % 4) r8(r, 0);
    r->b[2] = (uint8_t)(r->n / 4);
    r->b[3] = (uint8_t)(r->n / 4 >> 8);
    if (write(fd, r->b, r->n) != (ssize_t)r->n) { printf("xclient: write failed\n"); exit(1); }
    return ++seq;
}

static bool fill(double timeout)
{
    struct pollfd p = { fd, POLLIN, 0 };
    if (poll(&p, 1, (int)(timeout * 1000)) <= 0) return false;
    ssize_t n = read(fd, buf + len, sizeof buf - len);
    if (n <= 0) { printf("xclient: the X server closed the connection\n"); exit(1); }
    len += (size_t)n;
    return true;
}

/* The next message (32 bytes, or a reply with its data): copied into m. */
static bool next(uint8_t *m, size_t cap, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        if (len >= 32) {
            size_t n = 32 + (buf[0] == 1 ? (size_t)g32(buf + 4) * 4 : 0);
            if (len >= n) {
                memcpy(m, buf, n < cap ? n : cap);
                memmove(buf, buf + n, len - n);
                len -= n;
                return true;
            }
        }
        double left = end - now();
        if (left <= 0 || !fill(left)) return false;
    }
}

/* Events that come while a reply is awaited wait here. */
static uint8_t evq[256][32];
static int nevq;

static bool reply(uint16_t s, uint8_t *m, size_t cap)
{
    uint8_t t[8192];
    while (next(t, sizeof t, 10)) {
        if ((t[0] == 1 || t[0] == 0) && g16(t + 2) == s) {
            memcpy(m, t, cap < sizeof t ? cap : sizeof t);
            return t[0] == 1;
        }
        if (t[0] > 1 && nevq < 256) memcpy(evq[nevq++], t, 32);
    }
    return false;
}

static bool event(uint8_t *e, double timeout)
{
    if (nevq) {
        memcpy(e, evq[0], 32);
        memmove(evq, evq + 1, (size_t)(--nevq) * 32);
        return true;
    }
    uint8_t t[8192];
    double end = now() + timeout;
    while (now() < end) {
        if (!next(t, sizeof t, end - now())) return false;
        if (t[0] > 1) { memcpy(e, t, 32); return true; }
    }
    return false;
}

static uint32_t intern(const char *name)
{
    struct req r;
    rs(&r, 16, 0);
    r16(&r, (uint16_t)strlen(name));
    r16(&r, 0);
    rb(&r, name, strlen(name));
    uint8_t m[64];
    return reply(send_req(&r), m, sizeof m) ? g32(m + 8) : 0;
}

static void prop(uint32_t w, uint32_t p, uint32_t type, int fmt, const void *d, uint32_t n)
{
    struct req r;
    rs(&r, 18, 0);
    r32(&r, w); r32(&r, p); r32(&r, type);
    r8(&r, (uint8_t)fmt); r8(&r, 0); r8(&r, 0); r8(&r, 0);
    r32(&r, n);
    rb(&r, d, n * (uint32_t)fmt / 8);
    send_req(&r);
}

/* The first 32-bit value of a property, or -1 when it is not there. */
static long get_prop32(uint32_t w, uint32_t p)
{
    struct req r;
    rs(&r, 20, 0);
    r32(&r, w); r32(&r, p); r32(&r, 0); r32(&r, 0); r32(&r, 16);
    uint8_t m[256];
    if (!reply(send_req(&r), m, sizeof m)) return -1;
    if (m[1] != 32 || g32(m + 16) < 1) return -1;
    return (long)g32(m + 32);
}

static uint32_t window(uint32_t id, int x, int y, int w, int h, uint32_t bg, bool override)
{
    struct req r;
    rs(&r, 1, 0);                       /* CreateWindow, depth of the parent */
    r32(&r, id); r32(&r, root);
    r16(&r, (uint16_t)x); r16(&r, (uint16_t)y); r16(&r, (uint16_t)w); r16(&r, (uint16_t)h);
    r16(&r, 0); r16(&r, 1);             /* no border, InputOutput */
    r32(&r, 0);                         /* CopyFromParent */
    uint32_t mask = 0x2 | 0x800 | (override ? 0x200 : 0);   /* BackPixel, EventMask, OverrideRedirect */
    r32(&r, mask);
    r32(&r, bg);
    if (override) r32(&r, 1);
    /* StructureNotify, Exposure, FocusChange, KeyPress, ButtonPress, PropertyChange */
    r32(&r, 0x20000 | 0x8000 | 0x200000 | 0x1 | 0x4 | 0x400000);
    send_req(&r);
    return id;
}

static void map(uint32_t w)
{
    struct req r;
    rs(&r, 8, 0);
    r32(&r, w);
    send_req(&r);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *d = getenv("DISPLAY");
    int disp = d && d[0] == ':' ? atoi(d + 1) : 0;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "/tmp/.X11-unix/X%d", disp);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        printf("xclient: cannot connect to %s: %s\n", a.sun_path, strerror(errno));
        return 1;
    }
    uint8_t setup[12] = { 'l', 0, 11, 0 };
    if (write(fd, setup, 12) != 12) return 1;
    /* the server may only now be starting (dwl starts Xwayland for us) */
    while (len < 8 || len < 8 + (size_t)g16(buf + 6) * 4)
        if (!fill(90)) { printf("xclient: no answer from the X server\n"); return 1; }
    if (buf[0] != 1) { printf("xclient: refused by the X server\n"); return 1; }
    size_t total = 8 + (size_t)g16(buf + 6) * 4;
    id_base = g32(buf + 12);
    size_t off = 40 + ((g16(buf + 24) + 3u) & ~3u) + (size_t)buf[29] * 8;
    root = g32(buf + off);
    visual = g32(buf + off + 32);
    printf("xclient: connected, screen %ux%u\n", g16(buf + off + 20), g16(buf + off + 22));
    memmove(buf, buf + total, len - total);
    len -= total;

    uint32_t A_WM_STATE = intern("WM_STATE"), A_PROTOCOLS = intern("WM_PROTOCOLS"),
             A_DELETE = intern("WM_DELETE_WINDOW"), A_NAME = intern("_NET_WM_NAME"),
             A_UTF8 = intern("UTF8_STRING"), A_CHECK = intern("_NET_SUPPORTING_WM_CHECK");
    long check = get_prop32(root, A_CHECK);
    printf("xclient: window manager %s\n", check > 0 ? "found" : "missing");

    uint32_t win = window(id_base | 1, 40, 40, 320, 200, 0x2563EB, false);
    const char *title = "X 시험";
    prop(win, A_NAME, A_UTF8, 8, title, (uint32_t)strlen(title));
    prop(win, 39, 31, 8, "X test", 6);                  /* WM_NAME, STRING */
    prop(win, A_PROTOCOLS, 4, 32, &A_DELETE, 1);
    map(win);
    bool mapped = false, popped = false, resized = false;
    uint32_t pop = 0;
    double end = now() + 60;
    uint8_t e[32];
    while (now() < end && event(e, end - now())) {
        switch (e[0] & 0x7F) {
        case 19:                        /* MapNotify */
            if (g32(e + 8) == win && !mapped) {
                mapped = true;
                printf("xclient: mapped, WM_STATE %ld\n", get_prop32(win, A_WM_STATE));
                pop = window(id_base | 2, 40 + 50, 40 + 60, 80, 40, 0xF97316, true);
                map(pop);
            } else if (g32(e + 8) == pop && !popped) {
                popped = true;
                printf("xclient: popup mapped\n");
                struct req r;
                rs(&r, 12, 0);          /* ConfigureWindow: 400x240 */
                r32(&r, win);
                r16(&r, 4 | 8);
                r16(&r, 0);
                r32(&r, 400);
                r32(&r, 240);
                send_req(&r);
            }
            break;
        case 12:                        /* Expose */
            if (g32(e + 4) == win && g16(e + 16) == 0) printf("xclient: exposed\n");
            break;
        case 9:                         /* FocusIn */
            if (g32(e + 4) == win) printf("xclient: focus in\n");
            break;
        case 22:                        /* ConfigureNotify */
            if (g32(e + 8) == win && g16(e + 20) == 400 && g16(e + 22) == 240 && !resized) {
                resized = true;
                printf("xclient: resized to 400x240\n");
            }
            break;
        case 2:                         /* KeyPress */
            printf("xclient: key %u\n", e[1]);
            if (end > now() + 3) end = now() + 3;  /* the test is over: a little more, then exit */
            break;
        case 4:                         /* ButtonPress */
            printf("xclient: button %u at %d,%d\n", e[1], (int16_t)g16(e + 24), (int16_t)g16(e + 26));
            break;
        case 33:                        /* ClientMessage */
            if (g32(e + 8) == A_PROTOCOLS && g32(e + 12) == A_DELETE) {
                printf("xclient: closed by the window manager\n");
                return 0;
            }
            break;
        default:
            break;
        }
    }
    printf("xclient: done\n");
    return 0;
}
