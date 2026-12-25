/*
 * dwin.c: the client side of the display server's protocol (proto.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_WINDOWS 32

static int sock = -1;
static int scr_w, scr_h;
static uint32_t next_id = 1;
static dw_window *windows[MAX_WINDOWS];

int dw_fd(void) { return sock; }

void dw_screen_size(int *w, int *h)
{
    *w = scr_w;
    *h = scr_h;
}

static int send_with_fd(const void *msg, size_t len, int fd)
{
    struct iovec iov = { (void *)msg, len };
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (fd >= 0) {
        m.msg_control = u.buf;
        m.msg_controllen = sizeof u.buf;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &fd, sizeof fd);
    }
    ssize_t n;
    do n = sendmsg(sock, &m, MSG_NOSIGNAL); while (n < 0 && errno == EINTR);
    return n == (ssize_t)len ? 0 : -1;
}

int dw_connect(void)
{
    if (sock >= 0) return 0;
    const char *path = getenv("DWIN_SOCKET");
    if (!path || !*path) path = DWIN_SOCKET;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    sock = s;
    struct dw_ev_hello h;
    ssize_t n;
    do n = recv(sock, &h, sizeof h, 0); while (n < 0 && errno == EINTR);
    if (n != (ssize_t)sizeof h || h.hd.type != DW_EV_HELLO) {
        close(sock);
        sock = -1;
        errno = EPROTO;
        return -1;
    }
    scr_w = (int)h.screen_w;
    scr_h = (int)h.screen_h;
    if (!font_load(FONT_PATH)) { /* text just will not show */ }
    return 0;
}

/* A memfd with a w x h picture, mapped. */
static int new_picture(dw_window *win, int w, int h)
{
    size_t len = (size_t)w * (size_t)h * 4;
    int fd = memfd_create("dwin 창", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)len) < 0) { close(fd); return -1; }
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return -1; }
    if (win->pic.px) munmap(win->pic.px, win->map_len);
    if (win->memfd >= 0) close(win->memfd);
    win->pic = (surface){ p, w, h, w };
    win->memfd = fd;
    win->map_len = len;
    return 0;
}

dw_window *dw_create_at(int x, int y, int w, int h, const char *title, uint32_t flags)
{
    if (sock < 0 || w <= 0 || h <= 0) return NULL;
    int slot = -1;
    for (int i = 0; i < MAX_WINDOWS && slot < 0; i++)
        if (!windows[i]) slot = i;
    if (slot < 0) return NULL;
    dw_window *win = calloc(1, sizeof *win);
    if (!win) return NULL;
    win->memfd = -1;
    win->id = next_id++;
    if (new_picture(win, w, h) < 0) { free(win); return NULL; }
    struct dw_create c = { { DW_CREATE, win->id }, x, y, (uint32_t)w, (uint32_t)h, flags, {0} };
    strncpy(c.title, title ? title : "", sizeof c.title - 1);
    if (send_with_fd(&c, sizeof c, win->memfd) < 0) {
        munmap(win->pic.px, win->map_len);
        close(win->memfd);
        free(win);
        return NULL;
    }
    windows[slot] = win;
    return win;
}

dw_window *dw_create(int w, int h, const char *title, uint32_t flags)
{
    return dw_create_at(-1, -1, w, h, title, flags);
}

void dw_damage(dw_window *w, rect r)
{
    r = rect_and(r, surface_rect(&w->pic));
    if (rect_empty(r)) return;
    struct dw_damage d = { { DW_DAMAGE, w->id }, r.x, r.y, r.w, r.h };
    send_with_fd(&d, sizeof d, -1);
}

void dw_set_title(dw_window *w, const char *title)
{
    struct dw_title t = { { DW_TITLE, w->id }, {0} };
    strncpy(t.title, title, sizeof t.title - 1);
    send_with_fd(&t, sizeof t, -1);
}

void dw_set_cursor(dw_window *w, uint32_t shape)
{
    struct dw_cursor m = { { DW_CURSOR, w->id }, shape };
    send_with_fd(&m, sizeof m, -1);
}

void dw_destroy(dw_window *w)
{
    struct dw_head d = { DW_DESTROY, w->id };
    send_with_fd(&d, sizeof d, -1);
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i] == w) windows[i] = NULL;
    munmap(w->pic.px, w->map_len);
    close(w->memfd);
    free(w);
}

static dw_window *find(uint32_t id)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i] && windows[i]->id == id) return windows[i];
    return NULL;
}

/* Read one event; 1 got it, 0 nothing (nonblocking), -1 gone. */
static int read_event(dw_event *ev, int flags)
{
    union {
        struct dw_head h;
        struct dw_ev_key key;
        struct dw_ev_preedit preedit;
        struct dw_ev_mouse mouse;
        struct dw_ev_focus focus;
        struct dw_ev_resize resize;
        struct dw_ev_hello hello;
    } m;
    for (;;) {
        ssize_t n = recv(sock, &m, sizeof m, flags);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (n <= 0) return -1;
        if ((size_t)n < sizeof m.h) continue;
        dw_window *w = find(m.h.id);
        if (m.h.id && !w) continue;             /* a window already gone */
        memset(ev, 0, sizeof *ev);
        ev->type = m.h.type;
        ev->win = w;
        memcpy(&ev->u, &m, (size_t)n < sizeof ev->u ? (size_t)n : sizeof ev->u);
        if (m.h.type == DW_EV_RESIZE && w) {
            int nw = (int)m.resize.w, nh = (int)m.resize.h;
            if (nw > 0 && nh > 0 && nw <= 4096 && nh <= 4096 && new_picture(w, nw, nh) == 0) {
                struct dw_buffer b = { { DW_BUFFER, w->id }, (uint32_t)nw, (uint32_t)nh };
                send_with_fd(&b, sizeof b, w->memfd);
            }
        }
        return 1;
    }
}

int dw_poll(dw_event *ev)
{
    if (sock < 0) return -1;
    return read_event(ev, MSG_DONTWAIT);
}

int dw_next(dw_event *ev, int timeout_ms)
{
    if (sock < 0) return -1;
    int r = read_event(ev, MSG_DONTWAIT);
    if (r) return r;
    struct pollfd p = { sock, POLLIN, 0 };
    for (;;) {
        int n = poll(&p, 1, timeout_ms);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -1 : 0;
        r = read_event(ev, MSG_DONTWAIT);
        if (r) return r;
        if (p.revents & (POLLHUP | POLLERR)) return -1;
    }
}

void dw_set_pointer(dw_window *w, uint32_t mode, int x, int y, int ww, int wh)
{
    struct dw_pointer m = { { DW_POINTER, w->id }, mode, x, y, ww, wh };
    send_with_fd(&m, sizeof m, -1);
}

void dw_warp(dw_window *w, int x, int y)
{
    struct dw_warp m = { { DW_WARP, w->id }, x, y };
    send_with_fd(&m, sizeof m, -1);
}
