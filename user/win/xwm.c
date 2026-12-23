/*
 * xwm.c: dwl's X11 window manager (see xwm.h), speaking the X11 protocol
 * directly over the socket Xwayland hands its window manager.
 *
 * It selects substructure redirection on the root window, so X programs'
 * requests to map and configure their toplevels come here; it maps them,
 * keeps WM_STATE and the EWMH properties programs look for
 * (_NET_SUPPORTING_WM_CHECK, _NET_ACTIVE_WINDOW, _NET_WM_STATE for
 * fullscreen), reads their titles (_NET_WM_NAME, WM_NAME), the window
 * they are transient for, their window type and WM_PROTOCOLS, and gives
 * them the input focus when Ditto's window system does.  Xwayland's
 * WL_SURFACE_ID client message says which wl_surface shows a window;
 * dwl makes it a Ditto window (or, for a menu, part of one).
 *
 * Requests that need an answer wait for it, and while they wait the
 * Wayland connection of Xwayland itself is served (dwl_serve_xwayland),
 * so neither side can wait for the other forever.  Events that arrive
 * meanwhile are queued and handled afterwards, in order.
 *
 * SPDX-License-Identifier: MIT
 */
#include "xwm.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

void dwl_serve_xwayland(int timeout_ms);       /* dwl.c */

/* ---- the connection ---- */

static int xfd = -1;
static uint16_t seq;                    /* the last request's sequence number */
static uint32_t id_base, id_mask, id_next;
static uint32_t root, root_visual;
static int scr_w, scr_h;
static uint32_t check_win;
static uint32_t focused;

static uint8_t inbuf[65536];
static size_t inlen;

/* events that came while a request waited for its reply */
static uint8_t (*queue)[32];
static size_t nqueue, qcap;

static uint32_t new_id(void) { return id_base | (id_next++ & id_mask); }

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

struct req {
    uint8_t b[1024];
    size_t n;
};

static void r_start(struct req *r, uint8_t op, uint8_t data)
{
    r->b[0] = op;
    r->b[1] = data;
    r->b[2] = r->b[3] = 0;
    r->n = 4;
}

static void r_8(struct req *r, uint8_t v) { if (r->n < sizeof r->b) r->b[r->n++] = v; }
static void r_16(struct req *r, uint16_t v) { r_8(r, (uint8_t)v); r_8(r, (uint8_t)(v >> 8)); }
static void r_32(struct req *r, uint32_t v) { r_16(r, (uint16_t)v); r_16(r, (uint16_t)(v >> 16)); }

static void r_bytes(struct req *r, const void *p, size_t n)
{
    if (r->n + n > sizeof r->b) n = sizeof r->b - r->n;
    memcpy(r->b + r->n, p, n);
    r->n += n;
}

static void r_pad(struct req *r) { while (r->n % 4) r_8(r, 0); }

static bool write_all(const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = send(xfd, b, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EAGAIN) {
            struct pollfd pf = { xfd, POLLOUT, 0 };
            if (poll(&pf, 1, 2000) <= 0) return false;
            continue;
        }
        if (w <= 0) return false;
        b += w;
        n -= (size_t)w;
    }
    return true;
}

/* Send the request; its sequence number. */
static uint16_t r_send(struct req *r)
{
    r_pad(r);
    r->b[2] = (uint8_t)(r->n / 4);
    r->b[3] = (uint8_t)(r->n / 4 >> 8);
    if (xfd >= 0 && !write_all(r->b, r->n)) {
        close(xfd);
        xfd = -1;
    }
    return ++seq;
}

/* Read what is there (wait up to timeout_ms for it). */
static bool fill(int timeout_ms)
{
    if (xfd < 0) return false;
    if (timeout_ms) {
        struct pollfd pf = { xfd, POLLIN, 0 };
        if (poll(&pf, 1, timeout_ms) <= 0) return true;
    }
    if (inlen == sizeof inbuf) return true;
    ssize_t n = recv(xfd, inbuf + inlen, sizeof inbuf - inlen, MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return true;
    if (n <= 0) {
        close(xfd);
        xfd = -1;
        return false;
    }
    inlen += (size_t)n;
    return true;
}

/* The length of the whole message at the start of the buffer (0: not all there). */
static size_t msg_len(void)
{
    if (inlen < 32) return 0;
    size_t len = 32;
    if (inbuf[0] == 1) len += (size_t)get32(inbuf + 4) * 4;     /* a reply */
    if (len > sizeof inbuf) {                                   /* too long to keep: drop it */
        close(xfd);
        xfd = -1;
        return 0;
    }
    return inlen >= len ? len : 0;
}

static void consume(size_t n)
{
    memmove(inbuf, inbuf + n, inlen - n);
    inlen -= n;
}

static void enqueue(const uint8_t *ev)
{
    if (nqueue == qcap) {
        size_t nc = qcap ? qcap * 2 : 64;
        void *q = realloc(queue, nc * 32);
        if (!q) return;
        queue = q;
        qcap = nc;
    }
    memcpy(queue[nqueue++], ev, 32);
}

/* Wait for the reply to request s: a malloc'd copy (NULL for an error or
 * when none came within two seconds).  Events met on the way are queued. */
static uint8_t *reply(uint16_t s)
{
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        size_t n;
        while ((n = msg_len())) {
            uint8_t *m = inbuf;
            uint16_t ms = get16(m + 2);
            if (m[0] == 1 && ms == s) {
                uint8_t *copy = malloc(n);
                if (copy) memcpy(copy, m, n);
                consume(n);
                return copy;
            }
            if (m[0] == 0) {
                if (ms == s) { consume(n); return NULL; }
                /* an error for a request that wanted no answer: ignored */
            } else if (m[0] != 1) {
                enqueue(m);
            }
            consume(n);
        }
        if (xfd < 0) return NULL;
        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        if (ms > 2000) {
            fprintf(stderr, "dwl: X 서버가 답하지 않습니다 (요청 %u)\n", s);
            return NULL;
        }
        /* Xwayland may be waiting on its Wayland connection meanwhile. */
        dwl_serve_xwayland(10);
        if (!fill(10)) return NULL;
    }
}

/* ---- atoms ---- */

enum {
    A_WM_PROTOCOLS, A_WM_DELETE_WINDOW, A_WM_TAKE_FOCUS, A_WM_STATE, A_WM_CHANGE_STATE,
    A_UTF8_STRING, A_NET_WM_NAME, A_NET_SUPPORTED, A_NET_SUPPORTING_WM_CHECK, A_NET_ACTIVE_WINDOW,
    A_NET_CLIENT_LIST, A_NET_WM_STATE, A_NET_WM_STATE_FULLSCREEN, A_NET_WM_STATE_MAXIMIZED_VERT,
    A_NET_WM_STATE_MAXIMIZED_HORZ, A_NET_WM_STATE_HIDDEN, A_NET_WM_STATE_FOCUSED,
    A_NET_WM_WINDOW_TYPE, A_NET_WM_WINDOW_TYPE_MENU,
    A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU, A_NET_WM_WINDOW_TYPE_POPUP_MENU, A_NET_WM_WINDOW_TYPE_TOOLTIP,
    A_NET_WM_WINDOW_TYPE_COMBO, A_NET_WM_WINDOW_TYPE_DND, A_NET_WM_WINDOW_TYPE_NOTIFICATION,
    A_NET_WM_PID, A_NET_WM_MOVERESIZE, A_WL_SURFACE_ID, A_WM_S0, A_NET_WM_CM_S0,
    A_COUNT
};

static const char *const atom_names[A_COUNT] = {
    "WM_PROTOCOLS", "WM_DELETE_WINDOW", "WM_TAKE_FOCUS", "WM_STATE", "WM_CHANGE_STATE",
    "UTF8_STRING", "_NET_WM_NAME", "_NET_SUPPORTED", "_NET_SUPPORTING_WM_CHECK", "_NET_ACTIVE_WINDOW",
    "_NET_CLIENT_LIST", "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_MAXIMIZED_VERT",
    "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_HIDDEN", "_NET_WM_STATE_FOCUSED",
    "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_MENU",
    "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU", "_NET_WM_WINDOW_TYPE_POPUP_MENU", "_NET_WM_WINDOW_TYPE_TOOLTIP",
    "_NET_WM_WINDOW_TYPE_COMBO", "_NET_WM_WINDOW_TYPE_DND", "_NET_WM_WINDOW_TYPE_NOTIFICATION",
    "_NET_WM_PID", "_NET_WM_MOVERESIZE", "WL_SURFACE_ID", "WM_S0", "_NET_WM_CM_S0",
};

static uint32_t atom[A_COUNT];

#define XA_ATOM 4
#define XA_CARDINAL 6
#define XA_STRING 31
#define XA_WINDOW 33
#define XA_WM_HINTS 35
#define XA_WM_NAME 39
#define XA_WM_TRANSIENT_FOR 68

/* ---- requests ---- */

static void change_property(uint32_t win, uint32_t prop, uint32_t type, int format, const void *data, uint32_t n)
{
    struct req r;
    r_start(&r, 18, 0);                 /* ChangeProperty, Replace */
    r_32(&r, win);
    r_32(&r, prop);
    r_32(&r, type);
    r_8(&r, (uint8_t)format);
    r_8(&r, 0); r_8(&r, 0); r_8(&r, 0);
    r_32(&r, n);
    r_bytes(&r, data, n * (uint32_t)format / 8);
    r_send(&r);
}

/* GetProperty: the value (malloc'd, NUL-terminated past its end) and its
 * length in units of its format; NULL when there is none. */
static uint8_t *get_property(uint32_t win, uint32_t prop, uint32_t *type, uint32_t *n, int *format)
{
    struct req r;
    r_start(&r, 20, 0);
    r_32(&r, win);
    r_32(&r, prop);
    r_32(&r, 0);                        /* AnyPropertyType */
    r_32(&r, 0);
    r_32(&r, 2048);                     /* up to 8 KiB */
    uint8_t *rep = reply(r_send(&r));
    if (!rep) return NULL;
    int fmt = rep[1];
    uint32_t len = get32(rep + 16);
    uint32_t bytes = fmt == 32 ? len * 4 : fmt == 16 ? len * 2 : len;
    if (!get32(rep + 8) || !fmt || 32 + bytes > 32 + get32(rep + 4) * 4) { free(rep); return NULL; }
    uint8_t *v = malloc(bytes + 1);
    if (v) {
        memcpy(v, rep + 32, bytes);
        v[bytes] = 0;
    }
    if (type) *type = get32(rep + 8);
    if (n) *n = len;
    if (format) *format = fmt;
    free(rep);
    return v;
}

static void configure(uint32_t win, uint16_t mask, const uint32_t *vals, int nvals)
{
    struct req r;
    r_start(&r, 12, 0);                 /* ConfigureWindow */
    r_32(&r, win);
    r_16(&r, mask);
    r_16(&r, 0);
    for (int i = 0; i < nvals; i++) r_32(&r, vals[i]);
    r_send(&r);
}

static void send_client_message(uint32_t win, uint32_t type, const uint32_t data[5])
{
    struct req r;
    r_start(&r, 25, 0);                 /* SendEvent, no propagation */
    r_32(&r, win);
    r_32(&r, 0);                        /* no event mask: to the window's owner */
    uint8_t ev[32] = { 33, 32 };        /* ClientMessage, format 32 */
    memcpy(ev + 4, &win, 4);
    memcpy(ev + 8, &type, 4);
    memcpy(ev + 12, data, 20);
    r_bytes(&r, ev, 32);
    r_send(&r);
}

/* ---- windows ---- */

struct xwin {
    uint32_t id;
    bool override, mapped, managed;
    int x, y, w, h;
    uint32_t transient_for;
    uint32_t map_serial;                /* when it was last mapped, for owner_of */
    bool popup_type;                    /* menu, tooltip... */
    bool delete_ok, take_focus, no_input;
    bool fullscreen;
    int saved[4];                       /* the size before fullscreen */
    char title[96];
};

static struct xwin *wins;
static size_t nwins, wcap;

static struct xwin *find(uint32_t id)
{
    for (size_t i = 0; i < nwins; i++)
        if (wins[i].id == id) return &wins[i];
    return NULL;
}

static struct xwin *add(uint32_t id)
{
    struct xwin *w = find(id);
    if (w) return w;
    if (nwins == wcap) {
        size_t nc = wcap ? wcap * 2 : 64;
        struct xwin *n = realloc(wins, nc * sizeof *n);
        if (!n) return NULL;
        wins = n;
        wcap = nc;
    }
    w = &wins[nwins++];
    memset(w, 0, sizeof *w);
    w->id = id;
    return w;
}

static void forget(uint32_t id)
{
    for (size_t i = 0; i < nwins; i++)
        if (wins[i].id == id) {
            wins[i] = wins[--nwins];
            return;
        }
}

static void read_title(struct xwin *w)
{
    uint32_t type, n;
    int fmt;
    uint8_t *v = get_property(w->id, atom[A_NET_WM_NAME], &type, &n, &fmt);
    if (!v) v = get_property(w->id, XA_WM_NAME, &type, &n, &fmt);
    if (!v) return;
    if (fmt == 8) snprintf(w->title, sizeof w->title, "%s", (char *)v);
    /* not cut inside a UTF-8 sequence */
    size_t len = strlen(w->title);
    if (len == sizeof w->title - 1) {
        while (len && ((unsigned char)w->title[len - 1] & 0xC0) == 0x80) len--;
        if (len && ((unsigned char)w->title[len - 1] & 0xC0) == 0xC0) len--;
        w->title[len] = 0;
    }
    free(v);
}

static void read_hints(struct xwin *w)
{
    uint32_t type, n;
    int fmt;
    uint8_t *v = get_property(w->id, XA_WM_TRANSIENT_FOR, &type, &n, &fmt);
    w->transient_for = v && fmt == 32 && n >= 1 ? get32(v) : 0;
    free(v);
    w->delete_ok = w->take_focus = false;
    v = get_property(w->id, atom[A_WM_PROTOCOLS], &type, &n, &fmt);
    for (uint32_t i = 0; v && fmt == 32 && i < n; i++) {
        uint32_t a = get32(v + i * 4);
        if (a == atom[A_WM_DELETE_WINDOW]) w->delete_ok = true;
        if (a == atom[A_WM_TAKE_FOCUS]) w->take_focus = true;
    }
    free(v);
    w->popup_type = false;
    v = get_property(w->id, atom[A_NET_WM_WINDOW_TYPE], &type, &n, &fmt);
    for (uint32_t i = 0; v && fmt == 32 && i < n; i++) {
        uint32_t a = get32(v + i * 4);
        if (a == atom[A_NET_WM_WINDOW_TYPE_MENU] || a == atom[A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU] ||
            a == atom[A_NET_WM_WINDOW_TYPE_POPUP_MENU] || a == atom[A_NET_WM_WINDOW_TYPE_TOOLTIP] ||
            a == atom[A_NET_WM_WINDOW_TYPE_COMBO] || a == atom[A_NET_WM_WINDOW_TYPE_DND])
            w->popup_type = true;
    }
    free(v);
    /* WM_HINTS: input false means the window takes no focus of its own */
    v = get_property(w->id, XA_WM_HINTS, &type, &n, &fmt);
    w->no_input = v && fmt == 32 && n >= 2 && (get32(v) & 1) && !get32(v + 4);
    free(v);
    v = get_property(w->id, atom[A_NET_WM_STATE], &type, &n, &fmt);
    for (uint32_t i = 0; v && fmt == 32 && i < n; i++)
        if (get32(v + i * 4) == atom[A_NET_WM_STATE_FULLSCREEN]) w->fullscreen = true;
    free(v);
}

static void set_wm_state(uint32_t win, uint32_t state)
{
    uint32_t v[2] = { state, 0 };
    change_property(win, atom[A_WM_STATE], atom[A_WM_STATE], 32, v, 2);
}

static void update_client_list(void)
{
    uint32_t list[256];
    uint32_t n = 0;
    for (size_t i = 0; i < nwins && n < 256; i++)
        if (wins[i].managed && wins[i].mapped) list[n++] = wins[i].id;
    change_property(root, atom[A_NET_CLIENT_LIST], XA_WINDOW, 32, list, n);
}

static void set_net_state(struct xwin *w)
{
    uint32_t v[2];
    uint32_t n = 0;
    if (w->fullscreen) v[n++] = atom[A_NET_WM_STATE_FULLSCREEN];
    if (w->id == focused) v[n++] = atom[A_NET_WM_STATE_FOCUSED];
    change_property(w->id, atom[A_NET_WM_STATE], XA_ATOM, 32, v, n);
}

static void set_fullscreen(struct xwin *w, bool on)
{
    if (on == w->fullscreen && on) return;
    if (on) {
        w->saved[0] = w->x; w->saved[1] = w->y; w->saved[2] = w->w; w->saved[3] = w->h;
        uint32_t v[4] = { 0, 0, (uint32_t)scr_w, (uint32_t)scr_h };
        configure(w->id, 1 | 2 | 4 | 8, v, 4);
    } else if (w->fullscreen && w->saved[2] > 0) {
        uint32_t v[4] = { (uint32_t)w->saved[0], (uint32_t)w->saved[1], (uint32_t)w->saved[2], (uint32_t)w->saved[3] };
        configure(w->id, 1 | 2 | 4 | 8, v, 4);
    }
    w->fullscreen = on;
    set_net_state(w);
}

/* ---- events ---- */

static void map_request(uint32_t id)
{
    struct xwin *w = add(id);
    if (!w) return;
    w->managed = true;
    static uint32_t maps;
    w->map_serial = ++maps;
    /* what Ditto's window system shows: the title, and for a menu its owner */
    read_title(w);
    read_hints(w);
    struct req r;
    r_start(&r, 2, 0);                  /* ChangeWindowAttributes: we follow its properties */
    r_32(&r, id);
    r_32(&r, 0x800);                    /* CWEventMask */
    r_32(&r, 0x400000);                 /* PropertyChangeMask */
    r_send(&r);
    if (w->fullscreen) {
        w->fullscreen = false;
        set_fullscreen(w, true);
    }
    set_wm_state(id, 1);                /* NormalState */
    r_start(&r, 8, 0);                  /* MapWindow */
    r_32(&r, id);
    r_send(&r);
}

static void configure_request(const uint8_t *e)
{
    uint32_t id = get32(e + 8);
    uint16_t mask = get16(e + 26);
    struct xwin *w = find(id);
    /* A fullscreen window keeps the screen's size. */
    if (w && w->fullscreen) mask &= (uint16_t)~(1 | 2 | 4 | 8);
    uint32_t v[7];
    int n = 0;
    uint16_t m = 0;
    if (mask & 1) { v[n++] = (uint32_t)(int32_t)(int16_t)get16(e + 16); m |= 1; }
    if (mask & 2) { v[n++] = (uint32_t)(int32_t)(int16_t)get16(e + 18); m |= 2; }
    if (mask & 4) { v[n++] = get16(e + 20); m |= 4; }
    if (mask & 8) { v[n++] = get16(e + 22); m |= 8; }
    if (mask & 16) { v[n++] = get16(e + 24); m |= 16; }
    if (mask & 32) { v[n++] = get32(e + 12); m |= 32; }
    if (mask & 64) { v[n++] = e[1]; m |= 64; }
    if (m) configure(id, m, v, n);
}

static void client_message(const uint8_t *e)
{
    uint32_t win = get32(e + 4), type = get32(e + 8);
    uint32_t l0 = get32(e + 12), l1 = get32(e + 16), l2 = get32(e + 20);
    if (type == atom[A_WL_SURFACE_ID]) {
        struct xwin *w = add(win);
        if (w) dwl_x_surface(win, l0);
    } else if (type == atom[A_NET_WM_STATE]) {
        struct xwin *w = find(win);
        if (!w) return;
        /* action: 0 remove, 1 add, 2 toggle */
        if (l1 == atom[A_NET_WM_STATE_FULLSCREEN] || l2 == atom[A_NET_WM_STATE_FULLSCREEN]) {
            bool on = l0 == 1 ? true : l0 == 0 ? false : !w->fullscreen;
            set_fullscreen(w, on);
        }
    }
}

static void handle(const uint8_t *e)
{
    /* our own window (for _NET_SUPPORTING_WM_CHECK) is not managed */
    uint8_t code = e[0] & 0x7F;
    if ((code == 16 || code == 19 || code == 22) && get32(e + 8) == check_win) return;
    switch (e[0] & 0x7F) {
    case 16: {                          /* CreateNotify */
        struct xwin *w = add(get32(e + 8));
        if (!w) break;
        w->x = (int16_t)get16(e + 12);
        w->y = (int16_t)get16(e + 14);
        w->w = get16(e + 16);
        w->h = get16(e + 18);
        w->override = e[22] != 0;
        break;
    }
    case 17: {                          /* DestroyNotify */
        uint32_t id = get32(e + 8);
        if (id == focused) focused = 0;
        if (find(id)) dwl_x_gone(id);
        forget(id);
        update_client_list();
        break;
    }
    case 18: {                          /* UnmapNotify */
        struct xwin *w = find(get32(e + 8));
        if (!w) break;
        w->mapped = false;
        if (w->managed) set_wm_state(w->id, 0);     /* WithdrawnState */
        if (w->id == focused) focused = 0;
        dwl_x_gone(w->id);
        update_client_list();
        break;
    }
    case 19: {                          /* MapNotify */
        struct xwin *w = add(get32(e + 8));
        if (!w) break;
        w->mapped = true;
        w->override = e[12] != 0;
        if (w->override) {
            read_hints(w);              /* a menu's owner, for where it is drawn */
            read_title(w);
        }
        update_client_list();
        dwl_x_changed(w->id);
        break;
    }
    case 20:                            /* MapRequest */
        map_request(get32(e + 8));
        break;
    case 22: {                          /* ConfigureNotify */
        struct xwin *w = find(get32(e + 8));
        if (!w) break;
        w->x = (int16_t)get16(e + 16);
        w->y = (int16_t)get16(e + 18);
        w->w = get16(e + 20);
        w->h = get16(e + 22);
        w->override = e[26] != 0;
        dwl_x_changed(w->id);
        break;
    }
    case 23:                            /* ConfigureRequest */
        configure_request(e);
        break;
    case 28: {                          /* PropertyNotify */
        struct xwin *w = find(get32(e + 4));
        uint32_t a = get32(e + 8);
        if (!w) break;
        if (a == XA_WM_NAME || a == atom[A_NET_WM_NAME]) {
            read_title(w);
            dwl_x_changed(w->id);
        } else if (a == atom[A_WM_PROTOCOLS] || a == XA_WM_TRANSIENT_FOR || a == XA_WM_HINTS) {
            read_hints(w);
        }
        break;
    }
    case 33:                            /* ClientMessage */
        client_message(e);
        break;
    default:
        break;
    }
}

/* ---- starting ---- */

static uint32_t intern(const char *name)
{
    struct req r;
    r_start(&r, 16, 0);                 /* InternAtom, create */
    r_16(&r, (uint16_t)strlen(name));
    r_16(&r, 0);
    r_bytes(&r, name, strlen(name));
    uint8_t *rep = reply(r_send(&r));
    uint32_t a = rep ? get32(rep + 8) : 0;
    free(rep);
    return a;
}

bool xwm_start(int fd, int screen_w, int screen_h)
{
    xfd = fd;
    seq = 0;
    inlen = 0;
    nqueue = 0;
    nwins = 0;
    focused = 0;
    scr_w = screen_w;
    scr_h = screen_h;
    /* Connection setup: little-endian, protocol 11.0, no authorization. */
    uint8_t setup[12] = { 'l', 0, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (!write_all(setup, sizeof setup)) goto fail;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        if (inlen >= 8 && inlen >= 8 + (size_t)get16(inbuf + 6) * 4) break;
        dwl_serve_xwayland(10);
        if (!fill(10)) goto fail;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (t1.tv_sec - t0.tv_sec > 20) goto fail;
    }
    if (inbuf[0] != 1) {
        fprintf(stderr, "dwl: X 서버가 연결을 받지 않았습니다\n");
        goto fail;
    }
    size_t total = 8 + (size_t)get16(inbuf + 6) * 4;
    const uint8_t *s = inbuf;
    id_base = get32(s + 12);
    id_mask = get32(s + 16);
    id_next = 1;
    uint16_t vlen = get16(s + 24);
    uint8_t nformats = s[29];
    size_t off = 40 + ((vlen + 3u) & ~3u) + (size_t)nformats * 8;
    if (off + 40 > total) goto fail;
    root = get32(s + off);
    root_visual = get32(s + off + 32);
    consume(total);

    for (int i = 0; i < A_COUNT; i++) atom[i] = intern(atom_names[i]);
    if (xfd < 0) goto fail;

    /* Be the window manager: the root's substructure comes here. */
    struct req r;
    r_start(&r, 2, 0);
    r_32(&r, root);
    r_32(&r, 0x800);                    /* CWEventMask */
    r_32(&r, 0x100000 | 0x80000 | 0x400000);    /* SubstructureRedirect | SubstructureNotify | PropertyChange */
    uint16_t sel = r_send(&r);
    /* Rootless Xwayland gives a toplevel a wl_surface only when it is
     * redirected (Composite, manual): the compositor shows it, not X. */
    r_start(&r, 98, 0);                 /* QueryExtension */
    r_16(&r, 9);
    r_16(&r, 0);
    r_bytes(&r, "Composite", 9);
    uint8_t *ext = reply(r_send(&r));
    if (!ext || !ext[8]) {
        free(ext);
        fprintf(stderr, "dwl: X 서버에 Composite가 없습니다\n");
        goto fail;
    }
    uint8_t composite = ext[9];
    free(ext);
    r_start(&r, composite, 0);          /* CompositeQueryVersion 0.4 */
    r_32(&r, 0);
    r_32(&r, 4);
    free(reply(r_send(&r)));
    r_start(&r, composite, 2);          /* CompositeRedirectSubwindows(root, Manual) */
    r_32(&r, root);
    r_8(&r, 1);
    r_8(&r, 0); r_8(&r, 0); r_8(&r, 0);
    r_send(&r);
    /* A small window of our own, named, for _NET_SUPPORTING_WM_CHECK. */
    check_win = new_id();
    r_start(&r, 1, 0);                  /* CreateWindow, depth from parent */
    r_32(&r, check_win);
    r_32(&r, root);
    r_16(&r, (uint16_t)-100); r_16(&r, (uint16_t)-100);
    r_16(&r, 1); r_16(&r, 1);
    r_16(&r, 0);
    r_16(&r, 2);                        /* InputOnly */
    r_32(&r, 0);                        /* CopyFromParent visual */
    r_32(&r, 0x200);                    /* CWOverrideRedirect */
    r_32(&r, 1);
    r_send(&r);
    change_property(check_win, atom[A_NET_SUPPORTING_WM_CHECK], XA_WINDOW, 32, &check_win, 1);
    change_property(check_win, atom[A_NET_WM_NAME], atom[A_UTF8_STRING], 8, "dwl", 3);
    change_property(root, atom[A_NET_SUPPORTING_WM_CHECK], XA_WINDOW, 32, &check_win, 1);
    uint32_t supported[] = {
        atom[A_NET_SUPPORTED], atom[A_NET_SUPPORTING_WM_CHECK], atom[A_NET_ACTIVE_WINDOW],
        atom[A_NET_CLIENT_LIST], atom[A_NET_WM_NAME], atom[A_NET_WM_STATE], atom[A_NET_WM_STATE_FULLSCREEN],
        atom[A_NET_WM_STATE_FOCUSED], atom[A_NET_WM_WINDOW_TYPE],
    };
    change_property(root, atom[A_NET_SUPPORTED], XA_ATOM, 32, supported, sizeof supported / 4);
    uint32_t none = 0;
    change_property(root, atom[A_NET_ACTIVE_WINDOW], XA_WINDOW, 32, &none, 1);
    /* The ICCCM manager selections: there is a window manager (and a compositor). */
    for (int a = A_WM_S0; a <= A_NET_WM_CM_S0; a++) {
        r_start(&r, 22, 0);             /* SetSelectionOwner */
        r_32(&r, check_win);
        r_32(&r, atom[a]);
        r_32(&r, 0);
        r_send(&r);
    }
    /* Ask something answered, to learn whether the redirection was refused
     * (another window manager): its error comes first. */
    r_start(&r, 43, 0);                 /* GetInputFocus */
    uint16_t probe = r_send(&r);
    (void)sel;
    uint8_t *rep = reply(probe);
    if (!rep) goto fail;
    free(rep);
    fprintf(stderr, "dwl: X 창 관리자 준비됨 (뿌리 창 0x%x)\n", root);
    return true;
fail:
    fprintf(stderr, "dwl: X 창 관리자를 시작하지 못했습니다\n");
    if (xfd >= 0) close(xfd);
    xfd = -1;
    return false;
}

int xwm_fd(void) { return xfd; }

bool xwm_dispatch(void)
{
    if (xfd < 0) return false;
    bool alive = fill(0);
    for (;;) {
        /* first what was queued while waiting, then what is in the buffer */
        while (nqueue) {
            uint8_t e[32];
            memcpy(e, queue[0], 32);
            memmove(queue, queue + 1, (nqueue - 1) * 32);
            nqueue--;
            handle(e);
        }
        size_t n = msg_len();
        if (!n) break;
        uint8_t e[32];
        memcpy(e, inbuf, 32);
        bool is_event = inbuf[0] > 1;
        consume(n);
        if (is_event) handle(e);
    }
    return alive && xfd >= 0;
}

void xwm_stop(void)
{
    if (xfd >= 0) close(xfd);
    xfd = -1;
    nwins = 0;
    nqueue = 0;
    inlen = 0;
}

/* The toplevel a popup that names none belongs to: the focused one, else
 * the newest mapped toplevel that holds its corner, else the newest. */
static uint32_t owner_of(const struct xwin *w)
{
    if (focused && find(focused)) return focused;
    uint32_t best = 0, key = 0;
    for (size_t i = 0; i < nwins; i++) {
        const struct xwin *t = &wins[i];
        if (!t->managed || !t->mapped || t->override || t->popup_type || t == w) continue;
        bool inside = w->x >= t->x && w->y >= t->y && w->x < t->x + t->w && w->y < t->y + t->h;
        uint32_t k = (t->map_serial & 0x7FFFFFFF) | (inside ? 0x80000000u : 0);
        if (k > key) { key = k; best = t->id; }
    }
    return best;
}

bool xwm_info(uint32_t id, struct xwm_info *out)
{
    struct xwin *w = find(id);
    if (!w) return false;
    out->popup = w->override || w->popup_type;
    out->parent = w->transient_for;
    if (out->popup && (!out->parent || !find(out->parent))) out->parent = owner_of(w);
    /* a parent that is itself a popup: its own parent */
    for (int depth = 0; depth < 8 && out->parent; depth++) {
        struct xwin *p = find(out->parent);
        if (!p || !(p->override || p->popup_type)) break;
        out->parent = p->transient_for ? p->transient_for : owner_of(p);
        if (out->parent == p->id) break;
    }
    out->x = w->x;
    out->y = w->y;
    out->w = w->w;
    out->h = w->h;
    out->title = w->title;
    return true;
}

void xwm_focus(uint32_t id, bool on)
{
    struct xwin *w = find(id);
    if (xfd < 0 || !w) return;
    uint32_t prev = focused;
    if (!on) {
        if (focused == id) focused = 0;
        set_net_state(w);
        return;
    }
    focused = id;
    struct req r;
    if (!w->no_input) {
        r_start(&r, 42, 1);             /* SetInputFocus, RevertToPointerRoot */
        r_32(&r, id);
        r_32(&r, 0);                    /* CurrentTime */
        r_send(&r);
    }
    if (w->take_focus) {
        uint32_t d[5] = { atom[A_WM_TAKE_FOCUS], 0, 0, 0, 0 };
        send_client_message(id, atom[A_WM_PROTOCOLS], d);
    }
    uint32_t above[1] = { 0 };          /* Above */
    configure(id, 64, above, 1);
    change_property(root, atom[A_NET_ACTIVE_WINDOW], XA_WINDOW, 32, &id, 1);
    set_net_state(w);
    struct xwin *p = prev && prev != id ? find(prev) : NULL;
    if (p) set_net_state(p);
}

void xwm_resize(uint32_t id, int w, int h)
{
    struct xwin *x = find(id);
    if (xfd < 0 || !x || w <= 0 || h <= 0) return;
    if (x->w == w && x->h == h) return;
    uint32_t v[2] = { (uint32_t)w, (uint32_t)h };
    configure(id, 4 | 8, v, 2);
}

void xwm_close(uint32_t id)
{
    struct xwin *w = find(id);
    if (xfd < 0 || !w) return;
    struct req r;
    if (w->delete_ok) {
        uint32_t d[5] = { atom[A_WM_DELETE_WINDOW], 0, 0, 0, 0 };
        send_client_message(id, atom[A_WM_PROTOCOLS], d);
    } else {
        r_start(&r, 113, 0);            /* KillClient */
        r_32(&r, id);
        r_send(&r);
    }
}
