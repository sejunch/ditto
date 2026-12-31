/*
 * dwl: Wayland for Ditto's window system.
 *
 *     dwl [socket path]          (default /tmp/wayland-0)
 *
 * A Wayland compositor that is itself a dwin program: every xdg_toplevel
 * a Wayland program opens becomes a dwin window, and the window's mouse
 * events, resizes and close requests go back to the program as Wayland
 * events.  Programs draw into wl_shm buffers; on each commit dwl copies
 * the damaged part into the surface's own picture, releases the buffer,
 * puts that part together again in the dwin window (each row from the
 * topmost surface its opaque region covers, what is above blended over
 * it) and tells dwin, and answers frame callbacks at most 60 times a
 * second.  Kept out of dwin itself, so a Wayland program that confuses
 * it cannot take the desktop down.
 *
 * What it speaks: wl_display, wl_registry, wl_callback, wl_compositor,
 * wl_surface, wl_region, wl_shm (ARGB8888, XRGB8888), wl_shm_pool,
 * wl_buffer, wl_output, wl_seat with a pointer, xdg_wm_base, xdg_surface,
 * xdg_toplevel and xdg_positioner, wl_data_device_manager (the clipboard;
 * GTK 3 also waits for it before it takes the seat) and KDE's
 * server decoration manager (always server-side: dwin draws the title bar).
 * The keyboard comes with the US XKB keymap in /etc/dwl-keymap.xkb; keys go
 * to the window with the focus, and dwin repeats them (repeat_info 0).
 * Subsurfaces (wl_subcompositor) and popups (menus) are drawn into their
 * toplevel's window, popups placed below their anchor and kept inside the
 * window; the pointer goes to the topmost surface under it that takes
 * input, and a click outside the open menus closes them.  Subsurface
 * commits apply at once (no synchronized mode).
 * Hangul: dwin composes it (한/영 key) and dwl hands the syllable being
 * composed and each finished one to the focused window's enabled
 * zwp_text_input_v3 as preedit and commit strings (GTK and Firefox use it).
 * Cursor shapes come by name (wp_cursor_shape_v1: text and pointer become
 * dwin's I-beam and hand); cursors drawn by the program (wl_pointer
 * .set_cursor) are not shown: dwin's arrow stays.
 * The clipboard works between Wayland programs (data sources, offers,
 * transfers through the program's own pipe); no drag and drop yet.
 * X programs: dwl listens on X's display :0 next to its Wayland socket
 * (ROOT/tmp/.X11-unix/X0 for ROOT/tmp/wayland-0) and starts ROOT's Xwayland,
 * rootless, as uid 1000, when an X program connects; xwm.c is the X window
 * manager, and each X window's wl_surface becomes a Ditto window (menus and
 * tooltips are drawn into the window they belong to).
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"
#include "xwm.h"
#include "stats.h"
#include "../lib/ulimits.h"

#include <emmintrin.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS 32
#define MAX_OBJS    4096            /* object ids a client may use: 1..MAX_OBJS-1 */
#define MAX_FDS     16
#define FRAME_NS    16666667ull

enum {
    T_NONE, T_DISPLAY, T_REGISTRY, T_CALLBACK, T_COMPOSITOR, T_SURFACE, T_REGION, T_SHM, T_POOL,
    T_BUFFER, T_OUTPUT, T_SEAT, T_POINTER, T_KEYBOARD, T_WM_BASE, T_XDG_SURFACE, T_TOPLEVEL,
    T_POSITIONER, T_DDM, T_DATA_DEVICE, T_DATA_SOURCE, T_DECO_MGR, T_DECO, T_SUBCOMPOSITOR, T_SUBSURFACE,
    T_POPUP, T_TIM, T_TI, T_CSM, T_CSD,
};

/* zwp_text_input_v3: Hangul (and any text dwin's input method commits) */
struct text_input {
    bool enabled, pending_enable, pending_disable;
    uint32_t commits;               /* commit requests so far: the serial of done */
};

#define MAX_KIDS 16

struct pool {
    int refs;
    int fd;                         /* kept for resize */
    void *map;
    size_t size;
};

struct buffer {
    struct pool *pool;
    uint32_t id;
    int32_t offset, w, h, stride;
    uint32_t format;
};

/* A region: whether anything was added (input regions: all or nothing),
 * and for opaque regions the rects added, while they are few and none was
 * subtracted (else it is not trusted, and nothing counts as opaque). */
#define MAX_OPAQUE 8
struct box { int x0, y0, x1, y1; };
struct region {
    bool empty, complex;
    int n;
    struct box b[MAX_OPAQUE];
};

struct client;

struct surface {
    struct client *c;
    uint32_t id;
    struct buffer *pending;         /* attached, not committed */
    bool attached;
    int dx0, dy0, dx1, dy1;         /* pending damage, surface coordinates; dx1 <= dx0: none */
    uint32_t frames[16];            /* pending frame callbacks */
    int nframes;
    uint32_t xdg;                   /* its xdg_surface, 0 for none */
    uint32_t toplevel;
    bool configured, entered_output;
    uint32_t serial;
    char title[DW_TITLE_MAX];
    dw_window *win;
    /* what it shows: its last committed buffer, copied (programs reuse buffers) */
    uint32_t *img;
    int iw, ih;
    /* subsurfaces and popups are drawn into their root's window */
    struct surface *parent;
    struct surface *kids[MAX_KIDS];
    int nkids;
    int sx, sy;                     /* position in the parent */
    bool input_none;                /* an empty input region: the pointer passes through */
    uint32_t popup;                 /* its xdg_popup, 0 for none */
    int gx, gy, gw, gh;             /* xdg window geometry (gw 0: all of it): shadows outside it are cut */
    int win_gx, win_gy;             /* where the window's (0, 0) is in the surface, as last shown */
    bool fitted;                    /* asked once to fit the screen */
    uint32_t xwin;                  /* the X window it shows (Xwayland), 0 for none */
    uint32_t xcolor;                /* DWL_DEBUG: the colour last reported at its middle */
    /* the opaque region: set, then in force from the next commit */
    struct box opaque[MAX_OPAQUE], opaque_next[MAX_OPAQUE];
    int nopaque, nopaque_next;
    bool opaque_set;
    bool xrgb;                      /* its picture came as XRGB8888: all opaque */
    bool shown;                     /* drawn into its root's window, at shown_x, shown_y */
    int shown_x, shown_y;
};


/* A positioner: the parts a menu needs. */
struct positioner { int w, h, ax, ay, aw, ah, ox, oy; uint32_t anchor; };

struct obj {
    uint8_t type;
    uint32_t version;
    void *p;                        /* pool, buffer, surface, or the surface id for xdg objects */
};

struct client {
    int fd;
    uint8_t in[8192];
    size_t inlen;
    int fds[MAX_FDS];
    int nfds;
    struct obj obj[MAX_OBJS];
    uint32_t pointer_focus;         /* surface id the pointer is on, 0 none */
    uint32_t key_focus;             /* surface id with the keyboard, 0 none */
    uint32_t mods_sent;
    uint32_t offer_id;              /* the clipboard offer we made it (a server id), 0 none */
    uint32_t next_server_id;
    bool dead;
    bool xwayland;                  /* the Xwayland we started: its surfaces show X windows */
};

/* The clipboard: the data source of the last set_selection. */
#define MAX_MIMES 16
struct source {
    char mime[MAX_MIMES][64];
    int nmime;
};
static struct { struct client *c; uint32_t id; struct source *src; } selection;

static struct client *clients[MAX_CLIENTS];
static int listen_fd = -1;
static uint32_t next_serial = 1;
static bool debug;                  /* DWL_DEBUG: more to stderr, for the tests */
static int screen_w = 1024, screen_h = 768;

/* The XKB keymap programs get with the keyboard (a US layout compiled by
 * tools/mkkeymap.sh): without it there is no keyboard to offer. */
#define KEYMAP_PATH "/etc/dwl-keymap.xkb"
static char *keymap;
static size_t keymap_len;          /* with its NUL */

static void load_keymap(void)
{
    FILE *f = fopen(KEYMAP_PATH, "rb");
    if (!f) return;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap = cap ? cap * 2 : 65536;
            char *n = realloc(buf, cap);
            if (!n) { free(buf); fclose(f); return; }
            buf = n;
        }
        size_t r = fread(buf + len, 1, 4096, f);
        len += r;
        if (r < 4096) break;
    }
    fclose(f);
    buf[len++] = 0;
    keymap = buf;
    keymap_len = len;
}

/* DWL_STATS=file: what SIGUSR1 reports (and then starts over): each
 * commit's time in dwl, the pixels it damaged, and how long frame
 * callbacks waited (tools/ffbench.c); each surface's first buffer too. */
static FILE *stats_f;
static bool verify;                 /* DWL_VERIFY: see verify_window() */
static uint64_t n_wrong;
static struct series sr_commit, sr_commit_kid, sr_commit_px, sr_frame_wait;
static uint64_t n_motion, n_shape, n_set_cursor, n_cursor_commit, n_requests, n_reads, n_wakeups, n_by_req[32 * 32];
static volatile sig_atomic_t report_asked;

static void on_usr1(int sig) { (void)sig; report_asked = 1; }

static void stats_dump(void)
{
    series_report(stats_f, "dwl", "commit_us", &sr_commit);
    series_report(stats_f, "dwl", "commit_kid_us", &sr_commit_kid);
    series_report(stats_f, "dwl", "commit_px", &sr_commit_px);
    series_report(stats_f, "dwl", "frame_wait_us", &sr_frame_wait);
    fprintf(stats_f, "dwl-report events motion=%llu set_shape=%llu set_cursor=%llu cursor_commits=%llu\n",
            (unsigned long long)n_motion, (unsigned long long)n_shape, (unsigned long long)n_set_cursor,
            (unsigned long long)n_cursor_commit);
    if (verify) fprintf(stats_f, "dwl-report events wrong_px=%llu\n", (unsigned long long)n_wrong);
    n_wrong = 0;
    fprintf(stats_f, "dwl-report events wakeups=%llu reads=%llu requests=%llu\n", (unsigned long long)n_wakeups,
            (unsigned long long)n_reads, (unsigned long long)n_requests);
    for (int k = 0; k < 32 * 32; k++)
        if (n_by_req[k] * 20 >= n_requests && n_by_req[k]) fprintf(stats_f, "dwl-report events type%d.op%d=%llu\n", k / 32, k % 32, (unsigned long long)n_by_req[k]);
    memset(n_by_req, 0, sizeof n_by_req);
    n_requests = n_reads = n_wakeups = 0;
    n_motion = n_shape = n_set_cursor = n_cursor_commit = 0;
    fflush(stats_f);
}

/* frame callbacks waiting for the next tick: client and callback id */
static struct { struct client *c; uint32_t id; uint64_t t; } frames[256];
static int nframes;
static uint64_t next_tick;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t now_ms(void) { return (uint32_t)(now_ns() / 1000000); }

/* ---- sending ---- */

struct msg {
    uint32_t w[256];
    int n;                          /* words so far, header included */
    int fd;
};

static void msg_start(struct msg *m, uint32_t obj, uint16_t op)
{
    m->w[0] = obj;
    m->w[1] = op;
    m->n = 2;
    m->fd = -1;
}

static void put_u(struct msg *m, uint32_t v) { if (m->n < 256) m->w[m->n++] = v; }
static void put_i(struct msg *m, int32_t v) { put_u(m, (uint32_t)v); }

static void put_s(struct msg *m, const char *s)
{
    size_t len = strlen(s) + 1, words = (len + 3) / 4;
    if (m->n + 1 + (int)words > 256) return;
    put_u(m, (uint32_t)len);
    memset(&m->w[m->n], 0, words * 4);
    memcpy(&m->w[m->n], s, len);
    m->n += (int)words;
}

static void put_array(struct msg *m, const void *p, size_t len)
{
    size_t words = (len + 3) / 4;
    if (m->n + 1 + (int)words > 256) return;
    put_u(m, (uint32_t)len);
    memset(&m->w[m->n], 0, words * 4);
    if (len) memcpy(&m->w[m->n], p, len);
    m->n += (int)words;
}

static void msg_send(struct client *c, struct msg *m)
{
    if (c->dead) return;
    m->w[1] |= (uint32_t)(m->n * 4) << 16;
    struct iovec iov = { m->w, (size_t)m->n * 4 };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (m->fd >= 0) {
        mh.msg_control = u.b;
        mh.msg_controllen = sizeof u.b;
        struct cmsghdr *h = CMSG_FIRSTHDR(&mh);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &m->fd, sizeof(int));
    }
    /* A program that does not read its events is let go, not waited for. */
    if (sendmsg(c->fd, &mh, MSG_DONTWAIT | MSG_NOSIGNAL) != (ssize_t)iov.iov_len) c->dead = true;
}

static void delete_id(struct client *c, uint32_t id)
{
    struct msg m;
    msg_start(&m, 1, 1);            /* wl_display.delete_id */
    put_u(&m, id);
    msg_send(c, &m);
}

static void post_error(struct client *c, uint32_t obj, uint32_t code, const char *text)
{
    struct msg m;
    msg_start(&m, 1, 0);            /* wl_display.error */
    put_u(&m, obj);
    put_u(&m, code);
    put_s(&m, text);
    msg_send(c, &m);
    fprintf(stderr, "dwl: 프로그램 오류 (객체 %u): %s\n", obj, text);
    c->dead = true;
}

/* ---- objects ---- */

static struct obj *get(struct client *c, uint32_t id, uint8_t type)
{
    if (!id || id >= MAX_OBJS || c->obj[id].type != type) return NULL;
    return &c->obj[id];
}

static bool new_obj(struct client *c, uint32_t id, uint8_t type, uint32_t version, void *p)
{
    if (!id || id >= MAX_OBJS || c->obj[id].type != T_NONE) {
        post_error(c, 1, 0, "invalid new object id");
        return false;
    }
    c->obj[id] = (struct obj){ type, version, p };
    return true;
}

static void pool_put(struct pool *p)
{
    if (--p->refs > 0) return;
    if (p->map) munmap(p->map, p->size);
    close(p->fd);
    free(p);
}

static void present(struct surface *root, int x0, int y0, int x1, int y1);
static void origin(struct surface *k, int *x, int *y);

static struct surface *find_surface(struct client *c, uint32_t id);

static struct surface *root_of(struct surface *s)
{
    while (s->parent) s = s->parent;
    return s;
}

/* Take a subsurface or popup out of its parent's window. */
static void unparent(struct surface *s)
{
    struct surface *p = s->parent;
    if (!p) return;
    for (int i = 0; i < p->nkids; i++)
        if (p->kids[i] == s) {
            memmove(&p->kids[i], &p->kids[i + 1], (size_t)(p->nkids - i - 1) * sizeof p->kids[0]);
            p->nkids--;
            break;
        }
    s->parent = NULL;
    struct surface *r = root_of(p);
    present(r, 0, 0, r->iw, r->ih);
}

static void surface_free(struct client *c, struct surface *s)
{
    unparent(s);
    for (int i = 0; i < s->nkids; i++) s->kids[i]->parent = NULL;
    s->nkids = 0;
    free(s->img);
    for (uint32_t i = 1; i < MAX_OBJS; i++)     /* its subsurface or popup object forgets it */
        if ((c->obj[i].type == T_SUBSURFACE || c->obj[i].type == T_POPUP) && c->obj[i].p == s) c->obj[i].p = NULL;
    if (s->win) dw_destroy(s->win);
    if (c->pointer_focus == s->id) c->pointer_focus = 0;
    if (c->key_focus == s->id) c->key_focus = 0;
    free(s);
}

/* Free an object the client destroyed and give its id back. */
static void destroy_obj(struct client *c, uint32_t id)
{
    struct obj *o = &c->obj[id];
    switch (o->type) {
    case T_POOL: pool_put(o->p); break;
    case T_BUFFER: {
        struct buffer *b = o->p;
        /* surfaces that still have it attached forget it */
        for (uint32_t i = 1; i < MAX_OBJS; i++)
            if (c->obj[i].type == T_SURFACE && ((struct surface *)c->obj[i].p)->pending == b)
                ((struct surface *)c->obj[i].p)->pending = NULL;
        pool_put(b->pool);
        free(b);
        break;
    }
    case T_SURFACE: surface_free(c, o->p); break;
    case T_REGION: case T_POSITIONER: case T_TI: free(o->p); break;
    case T_DATA_SOURCE:
        if (selection.src == o->p) { selection.src = NULL; selection.c = NULL; selection.id = 0; }
        free(o->p);
        break;
    case T_SUBSURFACE: case T_POPUP:
        if (o->p) unparent(o->p);
        break;
    default: break;
    }
    *o = (struct obj){ 0 };
    delete_id(c, id);
}

/* ---- globals ---- */

static const struct global {
    const char *name;
    uint8_t type;
    uint32_t version;
} globals[] = {
    { "wl_compositor", T_COMPOSITOR, 4 },
    { "wl_shm", T_SHM, 1 },
    { "xdg_wm_base", T_WM_BASE, 2 },
    { "wl_seat", T_SEAT, 5 },
    { "wl_output", T_OUTPUT, 2 },
    /* GTK 3 adds seats only once there is a data device manager */
    { "wl_data_device_manager", T_DDM, 3 },
    /* KDE's protocol for server-side decorations, the one GTK 3 knows:
     * dwin draws the title bar, so programs leave theirs out */
    { "org_kde_kwin_server_decoration_manager", T_DECO_MGR, 1 },
    /* Firefox draws its content in a subsurface */
    { "wl_subcompositor", T_SUBCOMPOSITOR, 1 },
    /* dwin composes Hangul; programs get the syllables as text */
    { "zwp_text_input_manager_v3", T_TIM, 1 },
    /* cursor shapes by name (Firefox): text, pointer; dwin draws them */
    { "wp_cursor_shape_manager_v1", T_CSM, 1 },
};
#define NGLOBALS (int)(sizeof globals / sizeof globals[0])

static void send_output(struct client *c, uint32_t id, uint32_t version)
{
    struct msg m;
    msg_start(&m, id, 0);           /* geometry */
    put_i(&m, 0); put_i(&m, 0); put_i(&m, screen_w * 254 / 960); put_i(&m, screen_h * 254 / 960);
    put_i(&m, 0);
    put_s(&m, "Ditto");
    put_s(&m, "dwin");
    put_i(&m, 0);
    msg_send(c, &m);
    msg_start(&m, id, 1);           /* mode: current | preferred */
    put_u(&m, 3); put_i(&m, screen_w); put_i(&m, screen_h); put_i(&m, 60000);
    msg_send(c, &m);
    if (version >= 2) {
        msg_start(&m, id, 3);       /* scale */
        put_i(&m, 1);
        msg_send(c, &m);
        msg_start(&m, id, 2);       /* done */
        msg_send(c, &m);
    }
}

static void bind_global(struct client *c, uint32_t name, const char *iface, uint32_t version, uint32_t id)
{
    if (name < 1 || name > NGLOBALS || strcmp(iface, globals[name - 1].name) || !version) {
        post_error(c, 1, 0, "bind: no such global");
        return;
    }
    const struct global *g = &globals[name - 1];
    if (version > g->version) version = g->version;
    if (!new_obj(c, id, g->type, version, NULL)) return;
    struct msg m;
    if (g->type == T_SHM) {
        msg_start(&m, id, 0);       /* format */
        put_u(&m, 0);               /* ARGB8888 */
        msg_send(c, &m);
        msg_start(&m, id, 0);
        put_u(&m, 1);               /* XRGB8888 */
        msg_send(c, &m);
    } else if (g->type == T_SEAT) {
        msg_start(&m, id, 0);       /* capabilities: pointer, keyboard if there is a keymap */
        put_u(&m, keymap ? 3 : 1);
        msg_send(c, &m);
        if (version >= 2) {
            msg_start(&m, id, 1);
            put_s(&m, "seat0");
            msg_send(c, &m);
        }
    } else if (g->type == T_OUTPUT) {
        send_output(c, id, version);
    } else if (g->type == T_DECO_MGR) {
        msg_start(&m, id, 0);       /* default_mode: server */
        put_u(&m, 2);
        msg_send(c, &m);
    }
}

/* ---- surfaces and windows ---- */

static uint32_t find_output(struct client *c)
{
    for (uint32_t i = 1; i < MAX_OBJS; i++)
        if (c->obj[i].type == T_OUTPUT) return i;
    return 0;
}

static void send_configure(struct surface *s, int w, int h, bool active)
{
    struct client *c = s->c;
    struct msg m;
    if (s->toplevel) {
        msg_start(&m, s->toplevel, 0);  /* xdg_toplevel.configure */
        put_i(&m, w);
        put_i(&m, h);
        uint32_t states[1] = { 4 };     /* activated */
        put_array(&m, states, active ? sizeof states : 0);
        msg_send(c, &m);
    }
    s->serial = next_serial++;
    msg_start(&m, s->xdg, 0);           /* xdg_surface.configure */
    put_u(&m, s->serial);
    msg_send(c, &m);
}

/* The size Ditto wants a toplevel at: a configure for Wayland, ConfigureWindow for X. */
static void ask_size(struct surface *s, int w, int h)
{
    if (s->xwin) xwm_resize(s->xwin, w, h);
    else send_configure(s, w, h, true);
}

/* Copy the damaged part of the buffer into the surface's own picture. */
static void store(struct surface *s, struct buffer *b, int x0, int y0, int x1, int y1)
{
    if (s->img && s->xrgb != (b->format == 1)) { x0 = 0; y0 = 0; x1 = b->w; y1 = b->h; }
    s->xrgb = b->format == 1;
    if (s->iw != b->w || s->ih != b->h || !s->img) {
        uint32_t *n = malloc((size_t)b->w * (size_t)b->h * 4);
        if (!n) return;
        free(s->img);
        s->img = n;
        s->iw = b->w;
        s->ih = b->h;
        x0 = 0; y0 = 0; x1 = b->w; y1 = b->h;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > b->w) x1 = b->w;
    if (y1 > b->h) y1 = b->h;
    const uint8_t *base = (const uint8_t *)b->pool->map + b->offset;
    for (int y = y0; y < y1; y++) {
        const uint32_t *src = (const uint32_t *)(base + (size_t)y * (size_t)b->stride) + x0;
        uint32_t *dst = s->img + (size_t)y * (size_t)s->iw + x0;
        if (b->format == 1)
            for (int x = 0; x < x1 - x0; x++) dst[x] = src[x] | 0xFF000000u;
        else
            memcpy(dst, src, (size_t)(x1 - x0) * 4);
    }
}

/* src over dst for one premultiplied ARGB pixel */
static inline uint32_t over(uint32_t sp, uint32_t dp)
{
    uint32_t a = sp >> 24, na = 255 - a;
    if (a == 0xFF) return sp;
    if (!a) return dp;
    uint32_t r = ((sp >> 16 & 255) * 255 + (dp >> 16 & 255) * na) / 255;
    uint32_t g = ((sp >> 8 & 255) * 255 + (dp >> 8 & 255) * na) / 255;
    uint32_t bl = ((sp & 255) * 255 + (dp & 255) * na) / 255;
    return 0xFF000000u | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (bl > 255 ? 255 : bl);
}

/* A row src over dst, four pixels at a time where they are all opaque or
 * all clear (most of a page or a menu), one by one where they are not. */
static void blend_row(uint32_t *d, const uint32_t *s, int n)
{
    int i = 0;
    const __m128i ff = _mm_set1_epi32(255), zero = _mm_setzero_si128();
    for (; i + 4 <= n; i += 4) {
        __m128i v = _mm_loadu_si128((const __m128i *)(s + i));
        __m128i a = _mm_srli_epi32(v, 24);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, ff)) == 0xFFFF) {
            _mm_storeu_si128((__m128i *)(d + i), v);
            continue;
        }
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, zero)) == 0xFFFF) continue;
        for (int k = i; k < i + 4; k++) d[k] = over(s[k], d[k]);
    }
    for (; i < n; i++) d[i] = over(s[i], d[i]);
}

/* What a toplevel's window shows, bottom to top: the toplevel, then its
 * subsurfaces and popups (each followed by its own), with where each one's
 * (0, 0) is in the toplevel. */
#define MAX_LAYERS 64
struct layer { struct surface *s; int ox, oy; };

static void flatten(struct surface *s, int ox, int oy, struct layer *l, int *n)
{
    for (int i = 0; i < s->nkids && *n < MAX_LAYERS; i++) {
        struct surface *k = s->kids[i];
        if (!k->img) continue;
        int kx = ox + k->sx, ky = oy + k->sy;
        l[(*n)++] = (struct layer){ k, kx, ky };
        flatten(k, kx, ky, l, n);
    }
}

/* Whether row y of s is opaque from x0 to x1 (its own coordinates). */
static bool opaque_run(const struct surface *s, int y, int x0, int x1)
{
    if (s->xrgb) return true;
    for (int i = 0; i < s->nopaque; i++) {
        const struct box *b = &s->opaque[i];
        if (y >= b->y0 && y < b->y1 && x0 >= b->x0 && x1 <= b->x1) return true;
    }
    return false;
}

/* Compose x0..x1, y0..y1 of the layers (toplevel coordinates) into the
 * picture `px` (rows of `stride` pixels, its (0, 0) at gx, gy). */
static void compose_rows(const struct layer *l, int n, uint32_t *px, int stride, int gx, int gy, int x0, int y0, int x1,
                         int y1)
{
    for (int y = y0; y < y1; y++) {
        uint32_t *row = px + (size_t)(y - gy) * (size_t)stride - gx;      /* indexed by toplevel x */
        int base = 0;
        for (int i = n - 1; i > 0 && !base; i--) {
            const struct surface *k = l[i].s;
            int ky = y - l[i].oy, kx0 = x0 - l[i].ox, kx1 = x1 - l[i].ox;
            if (ky >= 0 && ky < k->ih && kx0 >= 0 && kx1 <= k->iw && opaque_run(k, ky, kx0, kx1)) base = i;
        }
        for (int i = base; i < n; i++) {
            const struct surface *k = l[i].s;
            int ky = y - l[i].oy;
            if (ky < 0 || ky >= k->ih) continue;
            int a = x0 > l[i].ox ? x0 : l[i].ox, b = x1 < l[i].ox + k->iw ? x1 : l[i].ox + k->iw;
            if (b <= a) continue;
            const uint32_t *src = k->img + (size_t)ky * (size_t)k->iw + (a - l[i].ox);
            if (i == base) memcpy(row + a, src, (size_t)(b - a) * 4);
            else blend_row(row + a, src, b - a);
        }
    }
}

/* DWL_VERIFY=1 (with DWL_STATS): after each update, the whole window put
 * together again from nothing; the pixels where the window differs count
 * as wrong (an update that missed something) and the window is mended. */
static void verify_window(struct surface *s, const struct layer *l, int n, int gx, int gy)
{
    surface *pic = &s->win->pic;
    size_t len = (size_t)pic->w * (size_t)pic->h;
    uint32_t *full = malloc(len * 4);
    if (!full) return;
    compose_rows(l, n, full, pic->w, gx, gy, gx, gy, gx + pic->w, gy + pic->h);
    uint64_t wrong = 0;
    for (int y = 0; y < pic->h; y++)
        for (int x = 0; x < pic->w; x++)
            if ((full[(size_t)y * pic->w + x] ^ pic->px[(size_t)y * pic->stride + x]) & 0xFFFFFF) wrong++;
    if (wrong) {
        n_wrong += wrong;
        for (int y = 0; y < pic->h; y++)
            memcpy(pic->px + (size_t)y * pic->stride, full + (size_t)y * pic->w, (size_t)pic->w * 4);
        dw_damage(s->win, surface_rect(pic));
    }
    free(full);
}

/* Put x0..x1, y0..y1 of a toplevel (its own coordinates) on the screen:
 * each row from the topmost surface that is opaque all along it, and what
 * is above that blended over it.  Firefox's page is an opaque subsurface
 * over all of its window, so a frame of it is one copy, not a copy of the
 * toplevel and the page blended over that pixel by pixel. */
static void present(struct surface *s, int x0, int y0, int x1, int y1)
{
    struct client *c = s->c;
    if (!s->toplevel && !s->xwin) return;
    if (!s->img) {
        if (s->win) { dw_destroy(s->win); s->win = NULL; }
        return;
    }
    /* The window is the window geometry: a program's own shadows around it stay out. */
    int gx = 0, gy = 0, ww = s->iw, wh = s->ih;
    if (s->gw > 0 && s->gh > 0) {
        gx = s->gx < 0 ? 0 : s->gx;
        gy = s->gy < 0 ? 0 : s->gy;
        ww = s->gw;
        wh = s->gh;
        if (gx + ww > s->iw) ww = s->iw - gx;
        if (gy + wh > s->ih) wh = s->ih - gy;
        if (ww <= 0 || wh <= 0) { gx = gy = 0; ww = s->iw; wh = s->ih; }
    }
    if (s->win && (s->win->pic.w != ww || s->win->pic.h != wh)) {
        /* a size of its own choosing: a new window (dwin sizes windows) */
        dw_destroy(s->win);
        s->win = NULL;
    }
    bool all = gx != s->win_gx || gy != s->win_gy;
    if (!s->win) {
        const char *name = s->title[0] ? s->title : s->xwin ? "X" : "Wayland";
        struct xwm_info xi;
        /* an X window of its own place (a splash, a menu with no owner): there */
        if (s->xwin && xwm_info(s->xwin, &xi) && xi.popup)
            s->win = dw_create_at(xi.x, xi.y, ww, wh, name, 0);
        else
            s->win = dw_create(ww, wh, name, 0);
        if (!s->win) {
            post_error(c, s->id, 0, "dwl: no window");
            return;
        }
        s->win->user = s;
        all = true;
        fprintf(stderr, s->xwin ? "dwl: X 창 \"%s\" %dx%d\n" : "dwl: 창 \"%s\" %dx%d\n", name, ww, wh);
        /* Bigger than the screen (Firefox's first guess on a small one): ask for a size that fits. */
        int fw = screen_w - 40, fh = screen_h - 44 - 32 - 40;
        if (!s->fitted && (ww > fw || wh > fh)) {
            s->fitted = true;
            ask_size(s, ww > fw ? fw : ww, wh > fh ? fh : wh);
        }
        uint32_t out = find_output(c);
        if (out && !s->entered_output) {
            struct msg m;
            msg_start(&m, s->id, 0);        /* wl_surface.enter */
            put_u(&m, out);
            msg_send(c, &m);
            s->entered_output = true;
        }
    }
    s->win_gx = gx;
    s->win_gy = gy;
    struct layer l[MAX_LAYERS];
    int n = 0;
    l[n++] = (struct layer){ s, 0, 0 };
    flatten(s, 0, 0, l, &n);
    /* a subsurface that moved, or is new, leaves and takes a place of its own */
    for (int i = 1; i < n; i++)
        if (!l[i].s->shown || l[i].s->shown_x != l[i].ox || l[i].s->shown_y != l[i].oy) all = true;
    if (all) { x0 = gx; y0 = gy; x1 = gx + ww; y1 = gy + wh; }
    if (x0 < gx) x0 = gx;
    if (y0 < gy) y0 = gy;
    if (x1 > gx + ww) x1 = gx + ww;
    if (y1 > gy + wh) y1 = gy + wh;
    for (int i = 0; i < n; i++) {
        l[i].s->shown = true;
        l[i].s->shown_x = l[i].ox;
        l[i].s->shown_y = l[i].oy;
    }
    if (x1 <= x0 || y1 <= y0) return;
    surface *pic = &s->win->pic;
    compose_rows(l, n, pic->px, pic->stride, gx, gy, x0, y0, x1, y1);
    dw_damage(s->win, mkrect(x0 - gx, y0 - gy, x1 - x0, y1 - y0));
    if (verify) verify_window(s, l, n, gx, gy);
    if (debug && s->xwin) {
        /* for the tests: what the middle of an X window shows */
        uint32_t mid = pic->px[(size_t)(pic->h / 2) * (size_t)pic->stride + (size_t)(pic->w / 2)] & 0xFFFFFF;
        if (mid != s->xcolor) {
            s->xcolor = mid;
            fprintf(stderr, "dwl: X 창 \"%s\" 가운데 %06x\n", s->title, mid);
        }
    }
}

static void commit_now(struct surface *s);

static void commit(struct surface *s)
{
    if (!stats_f) { commit_now(s); return; }
    uint64_t t0 = stats_now_ns();
    bool kid = s->parent != NULL, had = s->attached && s->pending;
    int px = s->dx1 > s->dx0 ? (s->dx1 - s->dx0) * (s->dy1 - s->dy0) : 0;
    if (!s->toplevel && !s->parent && !s->popup && s->attached) n_cursor_commit++;
    if (had && !s->img) {
        struct buffer *b = s->pending;
        fprintf(stats_f, "dwl-surface %u %s format=%u %dx%d stride=%d damage=%d,%d %dx%d at %d,%d\n", s->id,
                s->toplevel ? "toplevel" : s->popup ? "popup" : s->parent ? "subsurface" : "none", b->format, b->w, b->h,
                b->stride, s->dx0, s->dy0, s->dx1 - s->dx0, s->dy1 - s->dy0, s->sx, s->sy);
        fflush(stats_f);
    }
    commit_now(s);
    if (!had) return;
    uint64_t us = (stats_now_ns() - t0) / 1000;
    series_add(kid ? &sr_commit_kid : &sr_commit, us);
    series_add(&sr_commit_px, (uint64_t)px);
}

static void commit_now(struct surface *s)
{
    struct client *c = s->c;
    uint64_t queued = stats_f ? stats_now_ns() : 0;
    for (int i = 0; i < s->nframes && nframes < (int)(sizeof frames / sizeof frames[0]); i++)
        frames[nframes++] = (typeof(frames[0])){ c, s->frames[i], queued };
    s->nframes = 0;

    if ((s->toplevel || s->popup) && !s->configured) {
        /* the first commit, without a buffer: the program waits to be told its size */
        s->configured = true;
        if (s->toplevel) send_configure(s, 0, 0, true);
    }
    if (s->opaque_set) {
        memcpy(s->opaque, s->opaque_next, sizeof s->opaque);
        s->nopaque = s->nopaque_next;
        s->opaque_set = false;
    }
    if (!s->attached) {
        s->dx1 = s->dx0;
        /* its subsurfaces' new places (set_position) apply now */
        if (s->toplevel && s->nkids) present(s, 0, 0, 0, 0);
        return;
    }
    s->attached = false;
    struct buffer *b = s->pending;
    int x0 = s->dx0, y0 = s->dy0, x1 = s->dx1, y1 = s->dy1;
    s->dx1 = s->dx0;
    bool whole = false;
    if (b) {
        bool fresh = !s->img || s->iw != b->w || s->ih != b->h;
        store(s, b, x0, y0, x1, y1);
        if (fresh) { x0 = 0; y0 = 0; x1 = b->w; y1 = b->h; whole = true; }
        struct msg m;
        msg_start(&m, b->id, 0);            /* wl_buffer.release: copied */
        msg_send(c, &m);
    } else {                                /* a null buffer unmaps it */
        free(s->img);
        s->img = NULL;
        s->iw = s->ih = 0;
        s->shown = false;
        whole = true;
    }
    struct surface *r = root_of(s);
    if (r == s) { present(s, x0, y0, x1, y1); return; }
    /* a subsurface or popup: only what it damaged, unless it came, went or grew */
    if (whole) { present(r, 0, 0, r->iw, r->ih); return; }
    int ox, oy;
    origin(s, &ox, &oy);
    present(r, x0 + ox, y0 + oy, x1 + ox, y1 + oy);
}

/* ---- the clipboard ---- */

/* Tell a client what is on the clipboard: a new data offer (a server id)
 * on each of its data devices, with the source's types, then selection. */
static void send_selection(struct client *c)
{
    for (uint32_t i = 1; i < MAX_OBJS; i++) {
        if (c->obj[i].type != T_DATA_DEVICE) continue;
        struct msg m;
        uint32_t offer = 0;
        if (selection.src) {
            offer = 0xFF000000u + c->next_server_id++;   /* libwayland: from 0xFF000000, no gaps */
            msg_start(&m, i, 0);            /* data_offer(new id) */
            put_u(&m, offer);
            msg_send(c, &m);
            for (int k = 0; k < selection.src->nmime; k++) {
                msg_start(&m, offer, 0);    /* wl_data_offer.offer(mime) */
                put_s(&m, selection.src->mime[k]);
                msg_send(c, &m);
            }
            c->offer_id = offer;
        }
        msg_start(&m, i, 5);                /* selection(offer or null) */
        put_u(&m, offer);
        msg_send(c, &m);
    }
}

static void set_selection(struct client *c, uint32_t id, struct source *src)
{
    if (selection.c && selection.src && (selection.c != c || selection.id != id) && !selection.c->dead) {
        struct msg m;
        msg_start(&m, selection.id, 2);     /* the old source: cancelled */
        msg_send(selection.c, &m);
    }
    selection.c = c;
    selection.id = id;
    selection.src = src;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i] && clients[i]->key_focus) send_selection(clients[i]);
}

/* ---- the keyboard ---- */

static void send_keymap(struct client *c, uint32_t kid, uint32_t version)
{
    struct msg m;
    int fd = keymap ? memfd_create("dwl keymap", MFD_CLOEXEC) : -1;
    if (fd >= 0 && write(fd, keymap, keymap_len) == (ssize_t)keymap_len) {
        msg_start(&m, kid, 0);              /* keymap(xkb_v1, fd, size) */
        put_u(&m, 1);
        m.fd = fd;
        put_u(&m, (uint32_t)keymap_len);
        msg_send(c, &m);
    }
    if (fd >= 0) close(fd);
    if (version >= 4) {
        msg_start(&m, kid, 5);              /* repeat_info: dwin repeats keys itself */
        put_i(&m, 0);
        put_i(&m, 0);
        msg_send(c, &m);
    }
}

static void keyboard_send(struct client *c, uint16_t op, const uint32_t *v, int n, const void *arr, size_t alen)
{
    for (uint32_t i = 1; i < MAX_OBJS; i++) {
        if (c->obj[i].type != T_KEYBOARD) continue;
        struct msg m;
        msg_start(&m, i, op);
        for (int k = 0; k < n; k++) put_u(&m, v[k]);
        if (arr) put_array(&m, arr, alen);
        msg_send(c, &m);
    }
}

/* XKB's modifier bits in the compiled keymap: Shift 0, Control 2, Mod1 (Alt) 3, Mod4 (Super) 6 */
static uint32_t xkb_mods(uint32_t dw)
{
    return (dw & DW_MOD_SHIFT ? 1u : 0) | (dw & DW_MOD_CTRL ? 4u : 0) | (dw & DW_MOD_ALT ? 8u : 0) |
           (dw & DW_MOD_SUPER ? 64u : 0);
}

static void send_mods(struct client *c, uint32_t mods)
{
    uint32_t v[5] = { next_serial++, mods, 0, 0, 0 };
    keyboard_send(c, 4, v, 5, NULL, 0);
    c->mods_sent = mods;
}

static void ti_focus(struct client *c, uint32_t surface, bool on)
{
    for (uint32_t i = 1; i < MAX_OBJS; i++) {
        if (c->obj[i].type != T_TI) continue;
        if (!on) ((struct text_input *)c->obj[i].p)->enabled = false;
        struct msg m;
        msg_start(&m, i, on ? 0 : 1);       /* enter / leave */
        put_u(&m, surface);
        msg_send(c, &m);
    }
}

/* Text for the focused window's enabled text inputs: preedit (the syllable
 * being composed, NULL for none) and/or commit.  True if one took it. */
static bool ti_text(struct client *c, const char *preedit, const char *commit_text)
{
    bool took = false;
    for (uint32_t i = 1; i < MAX_OBJS; i++) {
        if (c->obj[i].type != T_TI) continue;
        struct text_input *t = c->obj[i].p;
        if (!t->enabled) continue;
        struct msg m;
        msg_start(&m, i, 2);                /* preedit_string(text, cursor_begin, cursor_end) */
        int len = preedit ? (int)strlen(preedit) : 0;
        if (preedit && *preedit) put_s(&m, preedit);
        else put_u(&m, 0);                  /* null */
        put_i(&m, len);
        put_i(&m, len);
        msg_send(c, &m);
        if (commit_text) {
            msg_start(&m, i, 3);            /* commit_string */
            put_s(&m, commit_text);
            msg_send(c, &m);
        }
        msg_start(&m, i, 5);                /* done(serial) */
        put_u(&m, t->commits);
        msg_send(c, &m);
        took = true;
    }
    return took;
}

static void put_utf8_cp(char *out, uint32_t cp)
{
    if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; }
    else if (cp < 0x800) { out[0] = (char)(0xC0 | cp >> 6); out[1] = (char)(0x80 | (cp & 63)); out[2] = 0; }
    else { out[0] = (char)(0xE0 | cp >> 12); out[1] = (char)(0x80 | (cp >> 6 & 63)); out[2] = (char)(0x80 | (cp & 63)); out[3] = 0; }
}

static void key_focus(struct surface *s, bool on)
{
    struct client *c = s->c;
    if (on && c->key_focus != s->id) {
        uint32_t v[2] = { next_serial++, s->id };
        keyboard_send(c, 1, v, 2, "", 0);   /* enter, with no keys held */
        c->key_focus = s->id;
        send_mods(c, 0);
        ti_focus(c, s->id, true);
        send_selection(c);
    } else if (!on && c->key_focus == s->id) {
        uint32_t v[2] = { next_serial++, s->id };
        keyboard_send(c, 2, v, 2, NULL, 0);
        ti_focus(c, s->id, false);
        c->key_focus = 0;
    }
}

static void key_event(struct surface *s, const struct dw_ev_key *k)
{
    struct client *c = s->c;
    if (c->key_focus != s->id) key_focus(s, true);
    if (!k->code) {                         /* text dwin's input method committed (a Hangul syllable) */
        if (k->down && k->text[0]) ti_text(c, NULL, k->text);
        return;
    }
    if (k->code > 255) return;
    uint32_t mods = xkb_mods(k->mods);
    if (mods != c->mods_sent) send_mods(c, mods);
    uint32_t v[4] = { next_serial++, now_ms(), k->code, k->down ? 1u : 0u };
    keyboard_send(c, 3, v, 4, NULL, 0);
}

/* ---- requests ---- */

struct args {
    const uint32_t *w;
    int n, i;
    bool bad;
};

static uint32_t a_u(struct args *a)
{
    if (a->i >= a->n) { a->bad = true; return 0; }
    return a->w[a->i++];
}

static int32_t a_i(struct args *a) { return (int32_t)a_u(a); }

static const char *a_s(struct args *a)
{
    uint32_t len = a_u(a);
    uint32_t words = (len + 3) / 4;
    if (a->bad || a->i + (int)words > a->n || (len && ((const char *)&a->w[a->i])[len - 1])) {
        a->bad = true;
        return "";
    }
    const char *s = len ? (const char *)&a->w[a->i] : "";
    a->i += (int)words;
    return s;
}

static int take_fd(struct client *c)
{
    if (!c->nfds) return -1;
    int fd = c->fds[0];
    memmove(c->fds, c->fds + 1, (size_t)(c->nfds - 1) * sizeof(int));
    c->nfds--;
    return fd;
}

static void damage_union(struct surface *s, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w > 16384) w = 16384;
    if (h > 16384) h = 16384;
    if (s->dx1 <= s->dx0) {
        s->dx0 = x; s->dy0 = y; s->dx1 = x + w; s->dy1 = y + h;
        return;
    }
    if (x < s->dx0) s->dx0 = x;
    if (y < s->dy0) s->dy0 = y;
    if (x + w > s->dx1) s->dx1 = x + w;
    if (y + h > s->dy1) s->dy1 = y + h;
}

/* A request to the offer we made: receive(mime, fd) asks the source's
 * program to write that type into the pipe. */
static void offer_request(struct client *c, uint16_t op, struct args *a)
{
    if (op == 1) {
        const char *mt = a_s(a);
        int fd = take_fd(c);
        if (!a->bad && fd >= 0 && selection.src && !selection.c->dead) {
            struct msg m;
            msg_start(&m, selection.id, 1); /* wl_data_source.send(mime, fd) */
            put_s(&m, mt);
            m.fd = fd;
            msg_send(selection.c, &m);
        }
        if (fd >= 0) close(fd);
    } else if (op == 2) {
        c->offer_id = 0;                    /* destroy: server ids need no delete_id */
    }
}

static void request(struct client *c, uint32_t id, uint16_t op, struct args *a)
{
    struct obj *o = &c->obj[id];
    struct msg m;
    switch (o->type) {
    case T_DISPLAY:
        if (op == 0) {                      /* sync */
            uint32_t cb = a_u(a);
            if (a->bad || !new_obj(c, cb, T_CALLBACK, 1, NULL)) return;
            msg_start(&m, cb, 0);
            put_u(&m, next_serial++);
            msg_send(c, &m);
            c->obj[cb] = (struct obj){ 0 };
            delete_id(c, cb);
        } else if (op == 1) {               /* get_registry */
            uint32_t r = a_u(a);
            if (a->bad || !new_obj(c, r, T_REGISTRY, 1, NULL)) return;
            for (int g = 0; g < NGLOBALS; g++) {
                msg_start(&m, r, 0);
                put_u(&m, (uint32_t)g + 1);
                put_s(&m, globals[g].name);
                put_u(&m, globals[g].version);
                msg_send(c, &m);
            }
        }
        return;
    case T_REGISTRY:
        if (op == 0) {
            uint32_t name = a_u(a);
            const char *iface = a_s(a);
            uint32_t version = a_u(a), nid = a_u(a);
            if (!a->bad) bind_global(c, name, iface, version, nid);
        }
        return;
    case T_COMPOSITOR:
        if (op == 0) {                      /* create_surface */
            uint32_t sid = a_u(a);
            struct surface *s = calloc(1, sizeof *s);
            if (!s || a->bad || !new_obj(c, sid, T_SURFACE, o->version, s)) { free(s); return; }
            s->c = c;
            s->id = sid;
            if (debug && c->xwayland) fprintf(stderr, "dwl: Xwayland 표면 %u\n", sid);
        } else if (op == 1) {               /* create_region */
            struct region *r = calloc(1, sizeof *r);
            if (!r) return;
            r->empty = true;
            if (!new_obj(c, a_u(a), T_REGION, 1, r)) free(r);
        }
        return;
    case T_REGION:
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) {                 /* add */
            int rx = a_i(a), ry = a_i(a);
            int w = a_i(a), h = a_i(a);
            struct region *rg = o->p;
            if (w > 0 && h > 0) {
                rg->empty = false;
                if (rg->n < MAX_OPAQUE) rg->b[rg->n++] = (struct box){ rx, ry, rx + w, ry + h };
                else rg->complex = true;
            }
        } else if (op == 2) {               /* subtract */
            ((struct region *)o->p)->complex = true;
        }
        return;
    case T_SURFACE: {
        struct surface *s = o->p;
        switch (op) {
        case 0: destroy_obj(c, id); break;
        case 1: {                           /* attach */
            uint32_t bid = a_u(a);
            a_i(a); a_i(a);
            struct obj *bo = bid ? get(c, bid, T_BUFFER) : NULL;
            if (bid && !bo) { post_error(c, id, 0, "attach: not a buffer"); break; }
            s->pending = bo ? bo->p : NULL;
            s->attached = true;
            break;
        }
        case 2: case 9: {                   /* damage, damage_buffer (scale 1: the same) */
            int x = a_i(a), y = a_i(a), w = a_i(a), h = a_i(a);
            if (!a->bad) damage_union(s, x, y, w, h);
            break;
        }
        case 3: {                           /* frame */
            uint32_t cb = a_u(a);
            if (a->bad || !new_obj(c, cb, T_CALLBACK, 1, NULL)) break;
            if (s->nframes < 16) s->frames[s->nframes++] = cb;
            break;
        }
        case 4: {                           /* set_opaque_region */
            struct obj *ro = get(c, a_u(a), T_REGION);
            struct region *rg = ro ? ro->p : NULL;
            /* copied now (the region may change or go), in force at commit */
            s->nopaque_next = rg && !rg->complex ? rg->n : 0;
            if (s->nopaque_next) memcpy(s->opaque_next, rg->b, sizeof rg->b);
            s->opaque_set = true;
            if (stats_f)
                fprintf(stats_f, "dwl-opaque %u rects=%d%s\n", s->id, rg ? rg->n : 0, rg && rg->complex ? " (not used)" : "");
            break;
        }
        case 5: {                           /* set_input_region */
            struct obj *ro = get(c, a_u(a), T_REGION);
            s->input_none = ro && ((struct region *)ro->p)->empty;
            break;
        }
        case 6: commit(s); break;
        default: break;                     /* opaque region, transform, scale, offset: accepted */
        }
        return;
    }
    case T_SHM:
        if (op == 0) {                      /* create_pool */
            uint32_t pid = a_u(a);
            int fd = take_fd(c);
            int32_t size = a_i(a);
            if (a->bad || fd < 0 || size <= 0) {
                if (fd >= 0) close(fd);
                post_error(c, id, 0, "create_pool: bad arguments");
                return;
            }
            struct pool *p = calloc(1, sizeof *p);
            void *map = mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, fd, 0);
            if (!p || map == MAP_FAILED) {
                free(p);
                close(fd);
                post_error(c, id, 0, "create_pool: cannot map");
                return;
            }
            p->refs = 1;
            p->fd = fd;
            p->map = map;
            p->size = (size_t)size;
            if (!new_obj(c, pid, T_POOL, 1, p)) pool_put(p);
        }
        return;
    case T_POOL: {
        struct pool *p = o->p;
        if (op == 0) {                      /* create_buffer */
            uint32_t bid = a_u(a);
            int32_t off = a_i(a), w = a_i(a), h = a_i(a), stride = a_i(a);
            uint32_t fmt = a_u(a);
            if (a->bad || w <= 0 || h <= 0 || w > 4096 || h > 4096 || off < 0 || stride < w * 4 ||
                (uint64_t)off + (uint64_t)stride * (uint64_t)h > p->size || fmt > 1) {
                post_error(c, id, 0, "create_buffer: bad size or format");
                return;
            }
            struct buffer *b = calloc(1, sizeof *b);
            if (!b) return;
            *b = (struct buffer){ p, bid, off, w, h, stride, fmt };
            p->refs++;
            if (!new_obj(c, bid, T_BUFFER, 1, b)) { pool_put(p); free(b); }
        } else if (op == 1) {
            destroy_obj(c, id);
        } else if (op == 2) {               /* resize: map it again, larger */
            int32_t size = a_i(a);
            if (a->bad || (size_t)size < p->size) { post_error(c, id, 0, "resize: smaller"); return; }
            void *nm = mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, p->fd, 0);
            if (nm == MAP_FAILED) { post_error(c, id, 0, "resize: cannot map"); return; }
            munmap(p->map, p->size);
            p->map = nm;
            p->size = (size_t)size;
        }
        return;
    }
    case T_BUFFER:
        if (op == 0) destroy_obj(c, id);
        return;
    case T_OUTPUT:
        if (op == 0) destroy_obj(c, id);   /* release */
        return;
    case T_SEAT:
        if (op == 0) {                      /* get_pointer */
            new_obj(c, a_u(a), T_POINTER, o->version, NULL);
        } else if (op == 1) {               /* get_keyboard */
            uint32_t kid = a_u(a);
            if (a->bad || !new_obj(c, kid, T_KEYBOARD, o->version, NULL)) return;
            send_keymap(c, kid, o->version);
        } else if (op == 3) {
            destroy_obj(c, id);
        }
        return;
    case T_POINTER: case T_KEYBOARD:
        if (o->type == T_POINTER && op == 0) n_set_cursor++;
        if ((o->type == T_POINTER && op == 1) || (o->type == T_KEYBOARD && op == 0)) destroy_obj(c, id);
        return;                             /* set_cursor: Ditto's pointer stays */
    case T_WM_BASE:
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) {
            struct positioner *ps = calloc(1, sizeof *ps);
            if (ps && !new_obj(c, a_u(a), T_POSITIONER, 1, ps)) free(ps);
        }
        else if (op == 2) {                 /* get_xdg_surface */
            uint32_t xid = a_u(a), sid = a_u(a);
            struct obj *so = get(c, sid, T_SURFACE);
            if (a->bad || !so) { post_error(c, id, 0, "get_xdg_surface: not a surface"); return; }
            if (!new_obj(c, xid, T_XDG_SURFACE, o->version, so->p)) return;
            ((struct surface *)so->p)->xdg = xid;
        }
        return;                             /* pong */
    case T_POSITIONER: {
        struct positioner *ps = o->p;
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) { ps->w = a_i(a); ps->h = a_i(a); }
        else if (op == 2) { ps->ax = a_i(a); ps->ay = a_i(a); ps->aw = a_i(a); ps->ah = a_i(a); }
        else if (op == 3) ps->anchor = a_u(a);
        else if (op == 6) { ps->ox = a_i(a); ps->oy = a_i(a); }
        return;
    }
    case T_SUBCOMPOSITOR:
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) {                 /* get_subsurface(id, surface, parent) */
            uint32_t nid = a_u(a);
            struct obj *so = get(c, a_u(a), T_SURFACE), *po = get(c, a_u(a), T_SURFACE);
            if (a->bad || !so || !po || so == po) { post_error(c, id, 0, "get_subsurface: bad surfaces"); return; }
            struct surface *k = so->p, *par = po->p;
            if (k->parent || par->nkids >= MAX_KIDS || root_of(par) == k) {
                post_error(c, id, 0, "get_subsurface: already a subsurface");
                return;
            }
            if (!new_obj(c, nid, T_SUBSURFACE, 1, k)) return;
            k->parent = par;
            k->sx = k->sy = 0;
            par->kids[par->nkids++] = k;
        }
        return;
    case T_SUBSURFACE: {
        struct surface *k = o->p;
        if (op == 0) destroy_obj(c, id);
        else if (op == 1 && k) {            /* set_position: kept for the parent's next commit */
            k->sx = a_i(a);
            k->sy = a_i(a);
        } else if ((op == 2 || op == 3) && k && k->parent) {
            /* place_above / place_below a sibling or the parent: kids are drawn in order */
            struct obj *sib = get(c, a_u(a), T_SURFACE);
            struct surface *par = k->parent;
            if (!sib) return;
            int at = -1, me = -1;
            for (int i = 0; i < par->nkids; i++) {
                if (par->kids[i] == sib->p) at = i;
                if (par->kids[i] == k) me = i;
            }
            if (me < 0) return;
            memmove(&par->kids[me], &par->kids[me + 1], (size_t)(par->nkids - me - 1) * sizeof par->kids[0]);
            par->nkids--;
            if (at > me) at--;
            int pos = sib->p == par ? 0 : at < 0 ? par->nkids : op == 2 ? at + 1 : at;
            memmove(&par->kids[pos + 1], &par->kids[pos], (size_t)(par->nkids - pos) * sizeof par->kids[0]);
            par->kids[pos] = k;
            par->nkids++;
        }
        return;                             /* set_sync, set_desync: commits apply at once either way */
    }
    case T_CSM:
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) {                 /* get_pointer(id, wl_pointer) */
            uint32_t did = a_u(a);
            a_u(a);
            if (!a->bad) new_obj(c, did, T_CSD, 1, NULL);
        }
        return;                             /* get_tablet_tool_v2: no tablets */
    case T_CSD:
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) {                 /* set_shape(serial, shape) */
            n_shape++;
            a_u(a);
            uint32_t shape = a_u(a);
            struct surface *f = find_surface(c, c->pointer_focus);
            struct surface *r = f ? root_of(f) : NULL;
            /* cursor-shape-v1: pointer 4, text 9, vertical_text 10; the rest is the arrow */
            uint32_t dw = shape == 9 || shape == 10 ? DW_CURSOR_TEXT : shape == 4 ? DW_CURSOR_HAND : DW_CURSOR_ARROW;
            if (r && r->win) dw_set_cursor(r->win, dw);
        }
        return;
    case T_TIM:
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) {                 /* get_text_input(id, seat) */
            uint32_t tid = a_u(a);
            a_u(a);
            struct text_input *t = calloc(1, sizeof *t);
            if (!t || a->bad || !new_obj(c, tid, T_TI, 1, t)) { free(t); return; }
            if (c->key_focus) {
                msg_start(&m, tid, 0);      /* enter */
                put_u(&m, c->key_focus);
                msg_send(c, &m);
            }
        }
        return;
    case T_TI: {
        struct text_input *t = o->p;
        if (op == 0) destroy_obj(c, id);
        else if (op == 1) { t->pending_enable = true; t->pending_disable = false; }
        else if (op == 2) { t->pending_disable = true; t->pending_enable = false; }
        else if (op == 7) {                 /* commit */
            t->commits++;
            if (t->pending_enable) t->enabled = true;
            if (t->pending_disable) t->enabled = false;
            t->pending_enable = t->pending_disable = false;
        }
        return;                             /* surrounding text, content type, cursor rectangle */
    }
    case T_POPUP: {
        struct surface *k = o->p;
        if (op == 0) {
            if (k) k->popup = 0;
            destroy_obj(c, id);
        }
        return;                             /* grab, reposition */
    }
    case T_DDM:                             /* the clipboard */
        if (op == 0) {
            struct source *src = calloc(1, sizeof *src);
            if (src && !new_obj(c, a_u(a), T_DATA_SOURCE, o->version, src)) free(src);
        } else if (op == 1) {
            uint32_t did = a_u(a);
            a_u(a);
            if (a->bad || !new_obj(c, did, T_DATA_DEVICE, o->version, NULL)) return;
            if (c->key_focus) send_selection(c);
        }
        return;
    case T_DATA_SOURCE: {
        struct source *src = o->p;
        if (op == 1) {
            if (selection.c == c && selection.id == id) set_selection(NULL, 0, NULL);
            destroy_obj(c, id);
        } else if (op == 0) {               /* offer(mime) */
            const char *mt = a_s(a);
            if (!a->bad && src->nmime < MAX_MIMES) snprintf(src->mime[src->nmime++], 64, "%s", mt);
        }
        return;                             /* set_actions */
    }
    case T_DATA_DEVICE:
        if (op == 1) {                      /* set_selection(source or null, serial) */
            uint32_t sid = a_u(a);
            a_u(a);
            struct obj *so = sid ? get(c, sid, T_DATA_SOURCE) : NULL;
            if (sid && !so) return;
            set_selection(so ? c : NULL, sid, so ? so->p : NULL);
        } else if (op == 2) {
            destroy_obj(c, id);
        }
        return;                             /* start_drag: no dragging yet */
    case T_DECO_MGR:
        if (op == 0) {                      /* create(id, surface) */
            uint32_t did = a_u(a);
            a_u(a);
            if (a->bad || !new_obj(c, did, T_DECO, 1, NULL)) return;
            msg_start(&m, did, 0);          /* mode: server */
            put_u(&m, 2);
            msg_send(c, &m);
        }
        return;
    case T_DECO:
        if (op == 0) destroy_obj(c, id);
        /* request_mode: it stays server-side, as the mode event sent at
         * create said.  No answer: GTK asks again on every mode event, and
         * answering each request kept Firefox and dwl trading the two some
         * two thousand times a second, a CPU's worth of work for nothing. */
        return;
    case T_XDG_SURFACE: {
        struct surface *s = o->p;
        if (op == 0) {
            if (s && s->xdg == id) s->xdg = 0;
            o->p = NULL;
            destroy_obj(c, id);
        } else if (op == 1) {               /* get_toplevel */
            uint32_t tid = a_u(a);
            if (a->bad || !s || !new_obj(c, tid, T_TOPLEVEL, o->version, s)) return;
            s->toplevel = tid;
        } else if (op == 2) {               /* get_popup(id, parent xdg_surface, positioner) */
            uint32_t pid = a_u(a);
            struct obj *xo = get(c, a_u(a), T_XDG_SURFACE), *po = get(c, a_u(a), T_POSITIONER);
            if (a->bad || !s || !po || !xo || !xo->p) { post_error(c, id, 0, "get_popup: no parent"); return; }
            struct surface *par = xo->p;
            struct positioner *ps = po->p;
            if (s->parent || par->nkids >= MAX_KIDS || !new_obj(c, pid, T_POPUP, o->version, s)) return;
            /* Below the anchor rectangle by default, as menus open; then kept inside the window. */
            int x = ps->ax + ps->ox, y = ps->ay + ps->ah + ps->oy;
            if (ps->anchor == 1) y = ps->ay - ps->h + ps->oy;                         /* top */
            struct surface *r = root_of(par);
            int rx = 0, ry = 0;
            for (struct surface *q = par; q && q != r; q = q->parent) { rx += q->sx; ry += q->sy; }
            if (rx + x + ps->w > r->iw) x = r->iw - rx - ps->w;
            if (ry + y + ps->h > r->ih) y = r->ih - ry - ps->h;
            if (rx + x < 0) x = -rx;
            if (ry + y < 0) y = -ry;
            s->popup = pid;
            s->parent = par;
            /* the positioner speaks of the parent's window geometry */
            s->sx = x + (par->gw > 0 ? par->gx : 0);
            s->sy = y + (par->gw > 0 ? par->gy : 0);
            par->kids[par->nkids++] = s;
            struct msg m;
            msg_start(&m, pid, 0);          /* xdg_popup.configure */
            put_i(&m, x); put_i(&m, y); put_i(&m, ps->w > 0 ? ps->w : 1); put_i(&m, ps->h > 0 ? ps->h : 1);
            msg_send(c, &m);
            s->serial = next_serial++;
            msg_start(&m, id, 0);           /* xdg_surface.configure */
            put_u(&m, s->serial);
            msg_send(c, &m);
        }
        if (op == 3 && s) {                 /* set_window_geometry: applies with the next commit */
            s->gx = a_i(a); s->gy = a_i(a); s->gw = a_i(a); s->gh = a_i(a);
        }
        return;                             /* ack_configure */
    }
    case T_TOPLEVEL: {
        struct surface *s = o->p;
        if (op == 0) {
            if (s) {
                if (s->win) { dw_destroy(s->win); s->win = NULL; }
                s->toplevel = 0;
                s->configured = false;
            }
            o->p = NULL;
            destroy_obj(c, id);
        } else if (op == 2 && s) {          /* set_title */
            const char *t = a_s(a);
            if (a->bad) return;
            snprintf(s->title, sizeof s->title, "%s", t);
            if (s->win) dw_set_title(s->win, s->title);
        }
        return;
    }
    default:
        post_error(c, id, 0, "no such object");
        return;
    }
}

/* ---- clients ---- */

static void client_free(struct client *c)
{
    if (selection.c == c) set_selection(NULL, 0, NULL);
    for (uint32_t i = 1; i < MAX_OBJS; i++) {
        struct obj *o = &c->obj[i];
        if (o->type == T_SURFACE) surface_free(c, o->p);
        else if (o->type == T_POOL) pool_put(o->p);
        else if (o->type == T_BUFFER) { pool_put(((struct buffer *)o->p)->pool); free(o->p); }
    }
    for (int i = 0; i < c->nfds; i++) close(c->fds[i]);
    int k = 0;
    for (int i = 0; i < nframes; i++)
        if (frames[i].c != c) frames[k++] = frames[i];
    nframes = k;
    close(c->fd);
    free(c);
}

static void read_client(struct client *c)
{
    union { struct cmsghdr h; char b[CMSG_SPACE(MAX_FDS * sizeof(int))]; } u;
    struct iovec iov = { c->in + c->inlen, sizeof c->in - c->inlen };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
    ssize_t n = recvmsg(c->fd, &mh, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    n_reads++;
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) { c->dead = true; return; }
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&mh); h; h = CMSG_NXTHDR(&mh, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        int nfd = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < nfd; i++) {
            int f;
            memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
            if (c->nfds < MAX_FDS) c->fds[c->nfds++] = f;
            else close(f);
        }
    }
    c->inlen += (size_t)n;
    size_t pos = 0;
    while (!c->dead && c->inlen - pos >= 8) {
        uint32_t hdr[2];
        memcpy(hdr, c->in + pos, 8);
        uint32_t size = hdr[1] >> 16;
        if (size < 8 || size % 4 || size > sizeof c->in) { post_error(c, 1, 1, "bad message size"); break; }
        if (c->inlen - pos < size) break;
        uint32_t words[2048];
        memcpy(words, c->in + pos + 8, size - 8);
        struct args a = { words, (int)(size - 8) / 4, 0, false };
        if (hdr[0] >= 0xFF000000u) {
            if (hdr[0] == c->offer_id) offer_request(c, (uint16_t)(hdr[1] & 0xFFFF), &a);
        } else if (!hdr[0] || hdr[0] >= MAX_OBJS || c->obj[hdr[0]].type == T_NONE) {
            /* a request to an object already destroyed on our side: ignore */
        } else {
            if (stats_f) {
                n_requests++;
                uint32_t k = (uint32_t)c->obj[hdr[0]].type * 32 + (hdr[1] & 31);
                if (k < sizeof n_by_req / sizeof n_by_req[0]) n_by_req[k]++;
            }
            request(c, hdr[0], (uint16_t)(hdr[1] & 0xFFFF), &a);
            if (a.bad) post_error(c, hdr[0], 1, "bad arguments");
        }
        pos += size;
    }
    memmove(c->in, c->in + pos, c->inlen - pos);
    c->inlen -= pos;
}

static struct client *add_client(int fd)
{
    int slot = -1;
    for (int i = 0; i < MAX_CLIENTS && slot < 0; i++)
        if (!clients[i]) slot = i;
    struct client *c = slot >= 0 ? calloc(1, sizeof *c) : NULL;
    if (!c) { close(fd); return NULL; }
    int big = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    c->fd = fd;
    c->obj[1] = (struct obj){ T_DISPLAY, 1, NULL };
    clients[slot] = c;
    return c;
}

static void accept_client(void)
{
    int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd >= 0) add_client(fd);
}

/* ---- dwin's events ---- */

static struct surface *surface_of(dw_window *w) { return w ? w->user : NULL; }

static void pointer_send(struct client *c, uint16_t op, const uint32_t *v, int n)
{
    for (uint32_t i = 1; i < MAX_OBJS; i++) {
        if (c->obj[i].type != T_POINTER) continue;
        struct msg m;
        msg_start(&m, i, op);
        for (int k = 0; k < n; k++) put_u(&m, v[k]);
        msg_send(c, &m);
        if (c->obj[i].version >= 5) {
            msg_start(&m, i, 5);            /* frame */
            msg_send(c, &m);
        }
    }
}

/* Where a surface's (0, 0) is in its root's picture. */
static void origin(struct surface *k, int *x, int *y)
{
    *x = *y = 0;
    for (; k && k->parent; k = k->parent) { *x += k->sx; *y += k->sy; }
}

/* The surface under (x, y) of s: the topmost subsurface or popup there that
 * takes the pointer, or s itself. */
static struct surface *hit(struct surface *s, int x, int y)
{
    for (int i = s->nkids - 1; i >= 0; i--) {
        struct surface *k = s->kids[i];
        int lx = x - k->sx, ly = y - k->sy;
        if (!k->img || lx < 0 || ly < 0 || lx >= k->iw || ly >= k->ih) continue;
        struct surface *h = hit(k, lx, ly);
        if (h != k || !k->input_none) return h;
    }
    return s;
}

static bool in_popup(struct surface *k)
{
    for (; k; k = k->parent)
        if (k->popup) return true;
    return false;
}

/* A click outside the open menus closes them (xdg_popup.popup_done). */
static void dismiss_popups(struct surface *s)
{
    for (int i = s->nkids - 1; i >= 0; i--) {
        struct surface *k = s->kids[i];
        dismiss_popups(k);
        if (k->popup) {
            struct msg m;
            msg_start(&m, k->popup, 1);
            msg_send(k->c, &m);
        }
    }
}

static struct surface *find_surface(struct client *c, uint32_t id)
{
    struct obj *o = get(c, id, T_SURFACE);
    return o ? o->p : NULL;
}

static void mouse_event(struct surface *root, const struct dw_ev_mouse *e)
{
    struct client *c = root->c;
    if (e->kind == DW_MOUSE_LEAVE) {
        if (c->pointer_focus) {
            uint32_t v[2] = { next_serial++, c->pointer_focus };
            pointer_send(c, 1, v, 2);
            c->pointer_focus = 0;
        }
        return;
    }
    /* While a button is held the surface that got the press keeps the pointer. */
    struct surface *s = NULL;
    int ex = e->x + root->win_gx, ey = e->y + root->win_gy;     /* in the root surface */
    struct surface *held = e->buttons && e->kind != DW_MOUSE_DOWN ? find_surface(c, c->pointer_focus) : NULL;
    if (held && root_of(held) == root) s = held;
    else s = hit(root, ex, ey);
    int ox, oy;
    origin(s, &ox, &oy);
    uint32_t fx = (uint32_t)((ex - ox) * 256), fy = (uint32_t)((ey - oy) * 256);
    if (e->kind == DW_MOUSE_DOWN && !in_popup(s)) dismiss_popups(root);
    if (c->pointer_focus != s->id) {
        if (c->pointer_focus) {
            uint32_t v[2] = { next_serial++, c->pointer_focus };
            pointer_send(c, 1, v, 2);
        }
        uint32_t v[4] = { next_serial++, s->id, fx, fy };
        pointer_send(c, 0, v, 4);
        c->pointer_focus = s->id;
    }
    uint32_t t = now_ms();
    if (e->kind == DW_MOUSE_MOVE) {
        n_motion++;
        uint32_t v[3] = { t, fx, fy };
        pointer_send(c, 2, v, 3);
    } else if (e->kind == DW_MOUSE_DOWN || e->kind == DW_MOUSE_UP) {
        uint32_t btn = e->button == DW_BUTTON_RIGHT ? 0x111 : e->button == DW_BUTTON_MIDDLE ? 0x112 : 0x110;
        uint32_t v[4] = { next_serial++, t, btn, e->kind == DW_MOUSE_DOWN };
        pointer_send(c, 3, v, 4);
    } else if (e->kind == DW_MOUSE_WHEEL) {
        uint32_t v[3] = { t, 0, (uint32_t)(-e->wheel * 10 * 256) };
        pointer_send(c, 4, v, 3);
    }
}

static void dwin_event(const dw_event *ev)
{
    struct surface *s = surface_of(ev->win);
    if (!s) return;
    struct msg m;
    switch (ev->type) {
    case DW_EV_MOUSE: mouse_event(s, &ev->u.mouse); break;
    case DW_EV_KEY: key_event(s, &ev->u.key); break;
    case DW_EV_PREEDIT: {
        char t[8] = { 0 };
        if (ev->u.preedit.cp) put_utf8_cp(t, ev->u.preedit.cp);
        if (s->c->key_focus != s->id) key_focus(s, true);
        ti_text(s->c, t, NULL);
        break;
    }
    case DW_EV_FOCUS:
        key_focus(s, ev->u.focus.focused);
        if (s->xwin) xwm_focus(s->xwin, ev->u.focus.focused);
        break;
    case DW_EV_RESIZE:
        /* the window's picture is already the new size (dwin.c); ask for a matching buffer */
        ask_size(s, (int)ev->u.resize.w, (int)ev->u.resize.h);
        break;
    case DW_EV_CLOSE:
        if (s->xwin) {
            xwm_close(s->xwin);
        } else if (s->toplevel) {
            msg_start(&m, s->toplevel, 1);
            msg_send(s->c, &m);
        }
        break;
    default: break;
    }
}

/* ---- X programs: Xwayland, started when one connects ----
 *
 * dwl listens on X's socket for display :0 in the Linux programs' root
 * (ROOT/tmp/.X11-unix/X0, the root being where the Wayland socket's /tmp
 * is).  When an X program connects, dwl starts ROOT/usr/bin/Xwayland
 * there, as the disk's user (uid 1000), rootless, with that listening
 * socket, a Wayland connection of its own (WAYLAND_SOCKET) and a second
 * socket for its window manager, xwm.c.  Xwayland then takes the
 * program's connection.  Each X window Xwayland maps gets a wl_surface on
 * that Wayland connection; xwm.c says which window it shows, and the
 * surface becomes a Ditto window (a menu or tooltip is drawn into the
 * window it belongs to, like a Wayland popup).  Xwayland draws into
 * wl_shm buffers (-shm).  When Xwayland ends, the next X program starts
 * another. */

static char xroot[PATH_MAX];               /* where Xwayland runs ("" for none) */
static int x_listen = -1;
static pid_t x_pid;
static struct client *xw;                  /* Xwayland's Wayland connection */
static bool x_missing_said;
/* WL_SURFACE_ID messages whose surface was not yet created */
static struct { uint32_t win, sid; } x_pending[64];
static int n_pending;

static struct surface *x_surface_of(uint32_t win)
{
    if (!xw || !win) return NULL;
    for (uint32_t i = 1; i < MAX_OBJS; i++)
        if (xw->obj[i].type == T_SURFACE && ((struct surface *)xw->obj[i].p)->xwin == win) return xw->obj[i].p;
    return NULL;
}

/* Where an X popup goes in the window of its owner: its place in X's
 * coordinates less the owner's. */
static void x_place(struct surface *s)
{
    struct xwm_info xi, pi;
    struct surface *p = s->parent;
    if (!p || !p->xwin || !xwm_info(s->xwin, &xi) || !xwm_info(p->xwin, &pi)) return;
    s->sx = xi.x - pi.x;
    s->sy = xi.y - pi.y;
}

static void x_attach(struct surface *s, uint32_t win)
{
    struct xwm_info xi;
    if (!xwm_info(win, &xi)) return;
    s->xwin = win;
    snprintf(s->title, sizeof s->title, "%s", xi.title);
    if (xi.popup) {
        struct surface *p = x_surface_of(xi.parent);
        while (p && p->parent) p = p->parent;
        if (p && p != s && !s->parent && p->nkids < MAX_KIDS) {
            s->parent = p;
            p->kids[p->nkids++] = s;
            x_place(s);
            if (debug) fprintf(stderr, "dwl: X 팝업 0x%x, 0x%x 창의 (%d, %d)에\n", win, p->xwin, s->sx, s->sy);
        }
    }
    struct surface *r = root_of(s);
    if (r->img) present(r, 0, 0, r->iw, r->ih);
}

void dwl_x_surface(uint32_t win, uint32_t sid)
{
    struct obj *o = xw ? get(xw, sid, T_SURFACE) : NULL;
    if (debug) fprintf(stderr, "dwl: X 창 0x%x은 표면 %u%s\n", win, sid, o ? "" : " (아직 없음)");
    if (o) {
        struct surface *old = x_surface_of(win);
        if (old && old != o->p) old->xwin = 0;     /* mapped again: a new surface */
        x_attach(o->p, win);
        return;
    }
    if (n_pending < (int)(sizeof x_pending / sizeof x_pending[0]))
        x_pending[n_pending++] = (typeof(x_pending[0])){ win, sid };
}

/* After Xwayland's requests: surfaces that were announced early. */
static void x_retry_pending(void)
{
    int k = 0;
    for (int i = 0; i < n_pending; i++) {
        struct obj *o = xw ? get(xw, x_pending[i].sid, T_SURFACE) : NULL;
        if (o && !((struct surface *)o->p)->xwin) x_attach(o->p, x_pending[i].win);
        else if (xw) x_pending[k++] = x_pending[i];
    }
    n_pending = k;
}

void dwl_x_changed(uint32_t win)
{
    struct surface *s = x_surface_of(win);
    struct xwm_info xi;
    if (!s || !xwm_info(win, &xi)) return;
    if (strcmp(s->title, xi.title)) {
        snprintf(s->title, sizeof s->title, "%s", xi.title);
        if (s->win) dw_set_title(s->win, s->title);
    }
    if (s->parent) x_place(s);
    for (int i = 0; i < s->nkids; i++) x_place(s->kids[i]);
    struct surface *r = root_of(s);
    if (r->img && (s->parent || s->nkids)) present(r, 0, 0, r->iw, r->ih);
}

void dwl_x_gone(uint32_t win)
{
    int k = 0;
    for (int i = 0; i < n_pending; i++)
        if (x_pending[i].win != win) x_pending[k++] = x_pending[i];
    n_pending = k;
    struct surface *s = x_surface_of(win);
    if (!s) return;
    unparent(s);
    if (s->win) { dw_destroy(s->win); s->win = NULL; }
    if (xw && xw->key_focus == s->id) key_focus(s, false);
    s->xwin = 0;
}

/* xwm.c waits for X's answers; meanwhile Xwayland's Wayland requests are
 * served, which is what it may be waiting for. */
void dwl_serve_xwayland(int timeout_ms)
{
    if (!xw || xw->dead) return;
    struct pollfd p = { xw->fd, POLLIN, 0 };
    if (poll(&p, 1, timeout_ms) > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR))) {
        read_client(xw);
        x_retry_pending();
    }
}

static void x_socket(const char *wl_path)
{
    /* ROOT/tmp/wayland-0: X's socket goes in ROOT/tmp too */
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", wl_path);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = 0;                                 /* ROOT/tmp */
    char *t = strrchr(dir, '/');
    if (!t || strcmp(t, "/tmp")) return;
    snprintf(xroot, sizeof xroot, "%.*s", (int)(t - dir), dir);
    char xdir[PATH_MAX + 16], sock[PATH_MAX + 32], lock[PATH_MAX + 16];
    snprintf(xdir, sizeof xdir, "%s/.X11-unix", dir);
    snprintf(sock, sizeof sock, "%s/X0", xdir);
    snprintf(lock, sizeof lock, "%s/.X0-lock", dir);
    mkdir(xdir, 01777);
    chmod(xdir, 01777);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(sock) >= sizeof a.sun_path) { xroot[0] = 0; return; }
    strcpy(a.sun_path, sock);
    /* another X server on :0 keeps it */
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof a) == 0) {
        close(probe);
        fprintf(stderr, "dwl: X 디스플레이 :0은 다른 X 서버가 씁니다\n");
        xroot[0] = 0;
        return;
    }
    if (probe >= 0) close(probe);
    unlink(sock);
    x_listen = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (x_listen < 0 || bind(x_listen, (struct sockaddr *)&a, sizeof a) < 0 || listen(x_listen, 16) < 0) {
        perror(sock);
        if (x_listen >= 0) close(x_listen);
        x_listen = -1;
        xroot[0] = 0;
        return;
    }
    chmod(sock, 0777);
    /* the lock other X servers look at before they take :0 */
    FILE *f = fopen(lock, "w");
    if (f) {
        fprintf(f, "%10d\n", (int)getpid());
        fclose(f);
        chmod(lock, 0444);
    }
    fprintf(stderr, "dwl: X 디스플레이 :0 준비됨 (%s, Xwayland는 X 프로그램이 오면)\n", sock);
}

static void x_start(void)
{
    char exe[PATH_MAX + 32];
    snprintf(exe, sizeof exe, "%s/usr/bin/Xwayland", xroot);
    if (access(exe, X_OK) != 0) {
        /* no X server to give it: the program hears so at once */
        int fd = accept4(x_listen, NULL, NULL, SOCK_CLOEXEC);
        if (fd >= 0) close(fd);
        if (!x_missing_said) {
            fprintf(stderr, "dwl: X 프로그램이 왔지만 Xwayland가 없습니다 (pkg install xwayland)\n");
            x_missing_said = true;
        }
        return;
    }
    int wl[2], wm[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wl) < 0) return;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wm) < 0) { close(wl[0]); close(wl[1]); return; }
    pid_t pid = fork();
    if (pid < 0) {
        close(wl[0]); close(wl[1]); close(wm[0]); close(wm[1]);
        return;
    }
    if (pid == 0) {
        setsid();
        fcntl(wl[1], F_SETFD, 0);
        fcntl(wm[1], F_SETFD, 0);
        fcntl(x_listen, F_SETFD, 0);
        int fl = fcntl(x_listen, F_GETFL);
        fcntl(x_listen, F_SETFL, fl & ~O_NONBLOCK);
        if (xroot[0] && (chroot(xroot) < 0 || chdir("/") < 0)) _exit(126);
        /* the disk's user, as the programs it serves */
        struct passwd *pw = getpwuid(1000);
        const char *home = "/", *rt = "/tmp";
        if (pw) {
            apply_user_limits_for(pw->pw_name, pw->pw_gid);
            if (initgroups(pw->pw_name, pw->pw_gid) < 0 || setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0) _exit(126);
            home = pw->pw_dir;
            if (access("/run/user/1000", W_OK) == 0) rt = "/run/user/1000";
        }
        char ws[16], lf[16], wf[16];
        snprintf(ws, sizeof ws, "%d", wl[1]);
        snprintf(lf, sizeof lf, "%d", x_listen);
        snprintf(wf, sizeof wf, "%d", wm[1]);
        clearenv();
        setenv("PATH", "/usr/local/bin:/usr/bin:/bin", 1);
        setenv("HOME", home, 1);
        setenv("XDG_RUNTIME_DIR", rt, 1);
        setenv("WAYLAND_SOCKET", ws, 1);
        execl("/usr/bin/Xwayland", "Xwayland", ":0", "-rootless", "-shm", "-nolock", "-listenfd", lf,
              "-wm", wf, (char *)NULL);
        _exit(127);
    }
    close(wl[1]);
    close(wm[1]);
    fcntl(wl[0], F_SETFL, fcntl(wl[0], F_GETFL) | O_NONBLOCK);
    xw = add_client(wl[0]);
    if (!xw) { close(wm[0]); kill(pid, SIGTERM); return; }
    xw->xwayland = true;
    x_pid = pid;
    fprintf(stderr, "dwl: Xwayland를 켭니다 (pid %d)\n", (int)pid);
    if (!xwm_start(wm[0], screen_w, screen_h)) {
        kill(pid, SIGTERM);
        xw->dead = true;
    }
}

/* Xwayland ended (or its connections did): ready for the next X program. */
static void x_stopped(void)
{
    int st;
    if (x_pid > 0 && waitpid(x_pid, &st, WNOHANG) == 0) {
        kill(x_pid, SIGTERM);
        waitpid(x_pid, &st, 0);
    }
    if (x_pid) fprintf(stderr, "dwl: Xwayland가 끝났습니다\n");
    x_pid = 0;
    xwm_stop();
    if (xw) xw->dead = true;
    n_pending = 0;
}

/* ---- main ---- */

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/tmp/wayland-0";
    if (!strcmp(path, "-h") || !strcmp(path, "--help")) {
        printf("사용법: dwl [소켓 경로]\n"
               "Wayland 프로그램을 Ditto 창에 띄웁니다 (기본 소켓 /tmp/wayland-0).\n"
               "프로그램 쪽: WAYLAND_DISPLAY=소켓 경로\n");
        return 0;
    }
    debug = getenv("DWL_DEBUG") != NULL;
    signal(SIGPIPE, SIG_IGN);
    if (dw_connect() < 0) {
        fprintf(stderr, "dwl: 창 시스템(dwin)에 연결하지 못했습니다\n");
        return 1;
    }
    dw_screen_size(&screen_w, &screen_h);
    load_keymap();
    if (getenv("DWL_STATS")) {
        stats_f = fopen(getenv("DWL_STATS"), "a");
        if (stats_f) signal(SIGUSR1, on_usr1);
        verify = stats_f && getenv("DWL_VERIFY");
    }
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof a.sun_path) {
        fprintf(stderr, "dwl: 소켓 경로가 너무 깁니다\n");
        return 1;
    }
    strcpy(a.sun_path, path);
    listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(path);
    if (listen_fd < 0 || bind(listen_fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(listen_fd, 16) < 0) {
        perror(path);
        return 1;
    }
    chmod(path, 0777);                  /* the disk's user connects too */
    fprintf(stderr, "dwl: Wayland 준비됨 (%s)\n", path);
    x_socket(path);

    for (;;) {
        struct pollfd p[4 + MAX_CLIENTS];
        int idx[MAX_CLIENTS];
        int n = 0;
        p[n++] = (struct pollfd){ listen_fd, POLLIN, 0 };
        p[n++] = (struct pollfd){ dw_fd(), POLLIN, 0 };
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i]) {
                idx[n - 2] = i;
                p[n++] = (struct pollfd){ clients[i]->fd, POLLIN, 0 };
            }
        int nc = n, px = -1, pw = -1;
        if (x_listen >= 0 && !x_pid) { px = n; p[n++] = (struct pollfd){ x_listen, POLLIN, 0 }; }
        if (xwm_fd() >= 0) { pw = n; p[n++] = (struct pollfd){ xwm_fd(), POLLIN, 0 }; }
        int timeout = -1;
        uint64_t now = now_ns();
        if (nframes) {
            if (!next_tick || next_tick < now) next_tick = now + FRAME_NS;
            timeout = (int)((next_tick - now + 999999) / 1000000);
        }
        if (poll(p, (nfds_t)n, timeout) < 0 && errno != EINTR) break;
        n_wakeups++;
        if (p[0].revents & POLLIN) accept_client();
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            dw_event ev;
            int r;
            while ((r = dw_poll(&ev)) > 0) dwin_event(&ev);
            if (r < 0) break;                       /* dwin is gone */
        }
        for (int k = 2; k < nc; k++) {
            struct client *c = clients[idx[k - 2]];
            if (p[k].revents & (POLLIN | POLLHUP | POLLERR)) read_client(c);
        }
        if (xw) x_retry_pending();
        if (pw >= 0 && (p[pw].revents & (POLLIN | POLLHUP | POLLERR)) && !xwm_dispatch()) x_stopped();
        if (px >= 0 && (p[px].revents & POLLIN)) x_start();
        if (x_pid > 0) {
            int st;
            if (waitpid(x_pid, &st, WNOHANG) == x_pid) { x_pid = -1; x_stopped(); }
        }
        if (report_asked) { report_asked = 0; stats_dump(); }
        now = now_ns();
        if (nframes && now >= next_tick) {
            uint32_t t = now_ms();
            for (int i = 0; i < nframes; i++) {
                struct msg m;
                if (stats_f) series_add(&sr_frame_wait, (now - frames[i].t) / 1000);
                msg_start(&m, frames[i].id, 0);    /* wl_callback.done */
                put_u(&m, t);
                msg_send(frames[i].c, &m);
                if (frames[i].id < MAX_OBJS) frames[i].c->obj[frames[i].id] = (struct obj){ 0 };
                delete_id(frames[i].c, frames[i].id);
            }
            nframes = 0;
            next_tick = now + FRAME_NS;
        }
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i] && clients[i]->dead) {
                if (clients[i] == xw) {
                    if (x_pid) x_stopped();
                    xw = NULL;
                }
                client_free(clients[i]);
                clients[i] = NULL;
            }
    }
    return 0;
}
