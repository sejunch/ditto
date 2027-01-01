/*
 * dwin: Ditto's display server and window manager.
 *
 * It takes the screen (/dev/fb0, with the text console switched off), the
 * keyboard (/dev/tty1 as key codes) and the mouse (/dev/input/mice), and
 * shares them between programs that connect to its socket (proto.h).
 * Every window is a picture in shared memory that its program draws;
 * dwin puts the pictures together with their frames (round corners, soft
 * shadows), a task bar, the app launcher and the pointer, and only
 * redraws the parts of the screen that changed.
 *
 * The launcher finds apps as their name is typed, Hangul initials too
 * (appsearch.h): the input method types into it while it is open.
 *
 * The windows are a deck (user/lib/deck.h): the front is the window on
 * top, which also has the keyboard.  Clicking a window moves it to the
 * front; Alt+Tab sends the front window to the back, so the next one
 * comes up, and going round the deck visits them all.
 *
 * Keys:   Alt+Tab        next window          Alt+F4   close the window
 *         한/영, Right Alt, Shift+Space: Hangul (2-set) on/off
 *         Windows key    app launcher         Ctrl+Alt+Backspace  quit
 *
 * No one program can take the desktop down with it (see "when dwin
 * ends"); when dwin itself ends, the reason is on the console and in
 * /var/log/dwin.log (or /tmp/dwin.log).
 *
 * usage: dwin [-e PROGRAM]...      PROGRAM is started once the screen is up
 *
 * SPDX-License-Identifier: MIT
 */
#include "gfx.h"
#include "proto.h"
#include "../lib/deck.h"
#include "../lib/ulimits.h"
#include "appsearch.h"
#include "desktop.h"
#include "image.h"
#include "../settings/settings.h"
#include "stats.h"
#include <dirent.h>

#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <lib/hangul.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <strings.h>
#include <unistd.h>

static void end_because(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- looks ---- */

#define TITLE_H   32            /* title bar, below the 1-pixel border */
#define BORDER    1
#define RADIUS    10            /* window corners */
#define SHADOW    16            /* how far a window's shadow reaches */
#define SHADOW_DY 4             /* ... and how far below it falls */
#define BAR_H     44            /* task bar */
#define GRIP      14            /* resize corner */

/* The frame's colours: dark, or light (Settings > 화면 > 테마), with the
 * accent colour chosen there. */
struct theme {
    uint32_t accent, accent_hi;
    uint32_t title, title_off, title_text, text_dim, outline, outline_off;
    uint32_t body;                      /* where a program has not drawn yet */
    uint32_t button_hi, close_hi, icon_on, icon_off;
    uint32_t bar, bar_line, bar_text;   /* bar: 0xAARRGGBB */
    uint32_t task_on, task_up;          /* task buttons, 0xAARRGGBB */
    uint32_t panel, panel_line, search, tile_sel, sep, power, ime_off, hint, ime_text;
};
static const struct theme dark_theme = {
    0x3b82f6, 0x5b9bff, 0x2b2f37, 0x1f2227, 0xe6e9ef, 0x8a909a, 0x454b56, 0x30343b, 0x1e2127,
    0x3a3f48, 0xe5484d, 0xd0d4da, 0x6f757e, 0xE8111419, 0x2a2f38, 0xe6e9ef, 0x30ffffff, 0x12ffffff,
    0x1b1e25, 0x363b45, 0x262a33, 0x26ffffff, 0x30343c, 0x2a2f38, 0x2a2f38, 0x6f757e, 0xffffff,
};
static const struct theme light_theme = {
    0x3b82f6, 0x5b9bff, 0xe4e7ec, 0xf1f3f6, 0x1f2328, 0x6b7280, 0xc3c9d2, 0xd8dce2, 0xffffff,
    0xd2d7de, 0xe5484d, 0x374151, 0x9ca3af, 0xEEf3f4f6, 0xd1d5db, 0x1f2328, 0x1c000000, 0x0c000000,
    0xf8f9fb, 0xd1d5db, 0xffffff, 0x14000000, 0xe5e7eb, 0xe8eaee, 0xd1d5db, 0x9ca3af, 0x374151,
};
static struct theme th;

/* What Settings says (user/settings), read at start and again whenever a
 * settings file changes (apply_settings). */
static struct {
    bool h24, seconds;
    const char *keys_plain, *keys_shifted;      /* the keyboard layout's letters */
    bool key_hangeul, key_ralt, key_shift_space;
    int speed;                                  /* 1..10, 5 as the mouse says */
    bool natural, left_handed;
    int blank_min;                              /* 0: never */
    char pinned[512], hidden[512];
    int night, night_strength;                  /* 0 off, 1 on, 2 in the evening */
    char wallpaper[16], wp_color[16], wp_file[512], wp_fit[16];
    int mode_w, mode_h, scale;
    char zone[64];
} cfg = { .key_hangeul = true, .key_ralt = true, .key_shift_space = true, .speed = 5, .scale = 1 };
static int list_index(const char *list, const char *name);

#define C_ACCENT       (th.accent)
#define C_ACCENT_HI    (th.accent_hi)
#define C_TITLE        (th.title)
#define C_TITLE_OFF    (th.title_off)
#define C_TITLE_TEXT   (th.title_text)
#define C_TEXT_DIM     (th.text_dim)
#define C_OUTLINE      (th.outline)
#define C_OUTLINE_OFF  (th.outline_off)
#define C_BODY         (th.body)
#define C_BUTTON_HI    (th.button_hi)
#define C_CLOSE_HI     (th.close_hi)
#define C_BAR_TEXT     (th.bar_text)

static int put_utf8(char *o, uint32_t cp)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    o[0] = (char)(0xE0 | cp >> 12);
    o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

/* ---- the screen ---- */

static int W, H;
static uint32_t *fb;            /* /dev/fb0, mapped */
static int fb_stride;           /* pixels (32-bit screens) */
static size_t fb_len;
/* Screens that are not 0x00RRGGBB in 32 bits (a VESA BIOS may only offer
 * 24 or 16 bits a pixel) get each pixel converted on the way out. */
static bool fb_native;
/* Settings (user/settings): the screen drawn twice as big (display.scale)
 * and warmer at night (display.night_light) go through convert_rect; the
 * screen is written directly only when neither is on. */
static int FW, FH;              /* the screen in pixels; W and H are what windows see */
static int scale = 1;
static bool tint_on;
static uint8_t tint_g[256], tint_b[256];
static bool fb_direct;
static uint8_t *fb_bytes;       /* the same mapping, byte-addressed */
static int fb_line, fb_bpp;     /* bytes a line, bytes a pixel */
static struct fb_bitfield fb_r, fb_g, fb_b;
static surface back;            /* the picture being put together */
static surface wallpaper;

#define MAX_DAMAGE 24
static rect damage[MAX_DAMAGE];
static int ndamage;

static void damage_add(rect r)
{
    r = rect_and(r, mkrect(0, 0, W, H));
    if (rect_empty(r)) return;
    for (int i = 0; i < ndamage; i++) {
        rect u = rect_or(damage[i], r);
        long ua = (long)u.w * u.h, sum = (long)damage[i].w * damage[i].h + (long)r.w * r.h;
        if (ua <= sum + sum / 4) {              /* close enough: one rect */
            damage[i] = u;
            return;
        }
    }
    if (ndamage == MAX_DAMAGE) {
        for (int i = 1; i < ndamage; i++) damage[0] = rect_or(damage[0], damage[i]);
        ndamage = 1;
        damage[0] = rect_or(damage[0], r);
        return;
    }
    damage[ndamage++] = r;
}

/* ---- clients and windows ---- */

struct client {
    struct deck_node node;
    int fd;
    pid_t pid;                  /* its process (SO_PEERCRED), or 0 */
    uint64_t since;             /* when it connected (mono_ns) */
};

struct window {
    struct deck_node node;      /* in `windows`: front is on top */
    struct client *c;
    bool broken;                /* its picture's file shrank under it (on_bus): dropped soon */
    uint32_t id;
    int x, y, w, h;             /* the picture, on the screen */
    surface pic;
    void *map;
    size_t map_len;
    uint32_t flags;
    char title[DW_TITLE_MAX];
    bool minimized, maximized;
    rect saved;                 /* where it was before maximizing */
    uint32_t cursor;            /* DW_CURSOR_* over its picture */
    uint32_t ptr_mode;          /* DW_PTR_*: what a game asked of the pointer */
    rect confine;               /* DW_PTR_CONFINE's rectangle, in the picture */
};

static struct deck clients = DECK_INIT(clients);
static struct deck windows = DECK_INIT(windows);
static int listen_fd = -1;

static struct window *top(void)
{
    return deck_empty(&windows) ? NULL : deck_entry(deck_front(&windows), struct window, node);
}

/* The window with the keyboard: the top one, unless it is minimized. */
static struct window *focused(void)
{
    struct window *w = top();
    return w && !w->minimized ? w : NULL;
}

static rect frame_of(const struct window *w)
{
    return mkrect(w->x - BORDER, w->y - TITLE_H - BORDER, w->w + 2 * BORDER, w->h + TITLE_H + 2 * BORDER);
}

static rect extent_of(const struct window *w)          /* frame and shadow */
{
    rect f = frame_of(w);
    return mkrect(f.x - SHADOW, f.y - SHADOW, f.w + 2 * SHADOW, f.h + 2 * SHADOW + SHADOW_DY);
}

static rect title_of(const struct window *w)
{
    return mkrect(w->x, w->y - TITLE_H, w->w, TITLE_H);
}

enum { B_CLOSE, B_MAX, B_MIN, NBUTTONS };

static rect button_of(const struct window *w, int which)
{
    return mkrect(w->x + w->w - 36 - 32 * which, w->y - TITLE_H + 4, 30, TITLE_H - 8);
}

static rect grip_of(const struct window *w)
{
    return mkrect(w->x + w->w - GRIP, w->y + w->h - GRIP, GRIP + BORDER, GRIP + BORDER);
}

static void damage_window(struct window *w) { damage_add(extent_of(w)); }

static void send_to(struct client *c, const void *msg, size_t len)
{
    /* Never wait on a program: a slow one loses events, not the screen. */
    send(c->fd, msg, len, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static void send_focus(struct window *w, bool on)
{
    if (!w) return;
    struct dw_ev_focus f = { { DW_EV_FOCUS, w->id }, on };
    send_to(w->c, &f, sizeof f);
}

static void set_preedit(uint32_t cp);

/* Bring w to the front of the deck: on top, with the keyboard. */
static void raise_window(struct window *w)
{
    struct window *old = focused();
    if (top() != w) {
        deck_remove(&windows, &w->node);
        deck_push_front(&windows, &w->node);
    }
    w->minimized = false;
    damage_window(w);
    if (old != w) {
        set_preedit(0);
        if (old) { send_focus(old, false); damage_window(old); }
        send_focus(w, true);
    }
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

static void unmap_window(struct window *w)
{
    if (w->map) munmap(w->map, w->map_len);
    w->map = NULL;
    w->pic = (surface){ 0 };
}

static void destroy_window(struct window *w)
{
    bool was_top = top() == w;
    damage_window(w);
    deck_remove(&windows, &w->node);
    unmap_window(w);
    free(w);
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
    if (was_top) {
        set_preedit(0);
        /* The next window that is not minimized gets the keyboard. */
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &windows) {
            struct window *n = deck_entry(pos, struct window, node);
            if (!n->minimized) { raise_window(n); break; }
        }
    }
}

static void drop_client(struct client *c)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {
        struct window *w = deck_entry(pos, struct window, node);
        if (w->c == c) destroy_window(w);
    }
    deck_remove(&clients, &c->node);
    close(c->fd);
    free(c);
}

/* ---- drawing ---- */

/* A view of the back buffer over r: drawing at screen coordinates minus
 * (r.x, r.y) lands inside r and nowhere else. */
static surface view_of(rect r)
{
    return (surface){ back.px + (long)r.y * back.stride + r.x, r.w, r.h, back.stride };
}

static rect shift(rect r, int ox, int oy) { return mkrect(r.x - ox, r.y - oy, r.w, r.h); }

/* The desktop: a dark diagonal gradient with soft glows of colour, worked
 * out once, dithered so the slow changes of shade show no bands. */
static void gradient_wallpaper(void)
{
    static const struct { float x, y, r; uint32_t c; float k; } glow[] = {
        { 0.16f, 0.20f, 0.60f, 0x5b3fd9, 0.42f },     /* violet, top left */
        { 0.90f, 0.88f, 0.62f, 0x0fa3a3, 0.32f },     /* teal, bottom right */
        { 0.74f, 0.08f, 0.42f, 0x2f6fed, 0.30f },     /* blue, top right */
        { 0.42f, 1.00f, 0.46f, 0x8a2f9e, 0.20f },     /* plum, bottom */
    };
    static const uint8_t bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    const float top[3] = { 0x16, 0x1a, 0x30 }, bottom[3] = { 0x0a, 0x1c, 0x26 };
    float scale = (float)(W > H ? W : H);
    for (int y = 0; y < H; y++) {
        uint32_t *row = wallpaper.px + (long)y * W;
        for (int x = 0; x < W; x++) {
            float t = 0.55f * x / W + 0.45f * y / H, c[3];
            for (int i = 0; i < 3; i++) c[i] = top[i] + (bottom[i] - top[i]) * t;
            for (unsigned g = 0; g < sizeof glow / sizeof glow[0]; g++) {
                float dx = (x - glow[g].x * W) / scale, dy = (y - glow[g].y * H) / scale;
                float d = (dx * dx + dy * dy) / (glow[g].r * glow[g].r);
                if (d >= 1) continue;
                float k = (1 - d) * (1 - d) * glow[g].k;
                for (int i = 0; i < 3; i++) {
                    float to = (float)((glow[g].c >> (16 - 8 * i)) & 255);
                    c[i] += (to - c[i]) * k;
                }
            }
            float off = (bayer[y & 3][x & 3] + 0.5f) / 16.0f;
            uint32_t px = 0;
            for (int i = 0; i < 3; i++) {
                int v = (int)(c[i] + off);
                px |= (uint32_t)(v > 255 ? 255 : v < 0 ? 0 : v) << (16 - 8 * i);
            }
            row[x] = px;
        }
    }
}

/* The desktop as Settings says: the gradient, one colour, or a picture. */
static void make_wallpaper(void)
{
    free(wallpaper.px);
    wallpaper = (surface){ calloc((size_t)W * H, 4), W, H, W };
    if (!wallpaper.px) { perror("dwin"); exit(1); }
    if (!strcmp(cfg.wallpaper, "color")) {
        const char *c = cfg.wp_color[0] == '#' ? cfg.wp_color + 1 : cfg.wp_color;
        fill(&wallpaper, surface_rect(&wallpaper), (uint32_t)strtoul(c, NULL, 16) & 0xffffff);
        return;
    }
    if (!strcmp(cfg.wallpaper, "image") && cfg.wp_file[0]) {
        surface pic;
        char err[160];
        if (image_load(cfg.wp_file, &pic, err, sizeof err)) {
            enum image_fit fit = !strcmp(cfg.wp_fit, "fit") ? FIT_FIT : !strcmp(cfg.wp_fit, "stretch") ? FIT_STRETCH
                               : !strcmp(cfg.wp_fit, "center") ? FIT_CENTER : FIT_FILL;
            fill(&wallpaper, surface_rect(&wallpaper), 0x101418);
            image_draw_fit(&wallpaper, &pic, fit);
            free(pic.px);
            return;
        }
        fprintf(stderr, "dwin: 배경 그림 %s: %s\n", cfg.wp_file, err);
    }
    gradient_wallpaper();
}

static int hover_button = -1;   /* title-bar button under the pointer, of the top window */

static void draw_button(surface *v, const struct window *w, int which, bool on, int ox, int oy)
{
    rect r = shift(button_of(w, which), ox, oy);
    bool hot = on && hover_button == which;
    if (hot) fill_round(v, r, 6, 0xFF000000 | (which == B_CLOSE ? C_CLOSE_HI : C_BUTTON_HI), CORNERS_ALL);
    uint32_t c = hot && which == B_CLOSE ? 0xffffff : on ? th.icon_on : th.icon_off;
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    switch (which) {
    case B_CLOSE:
        line(v, cx - 4, cy - 4, cx + 4, cy + 4, c, 1);
        line(v, cx - 4, cy + 4, cx + 4, cy - 4, c, 1);
        line(v, cx - 3, cy - 4, cx + 4, cy + 3, c, 1);      /* a little bolder */
        line(v, cx - 4, cy + 3, cx + 3, cy - 4, c, 1);
        break;
    case B_MAX:
        if (w->maximized) {                                 /* two windows: restore */
            frame(v, mkrect(cx - 5, cy - 2, 8, 8), c);
            hline(v, cx - 2, cy - 5, 8, c);
            vline(v, cx + 5, cy - 5, 8, c);
        } else {
            frame(v, mkrect(cx - 5, cy - 5, 10, 10), c);
        }
        break;
    default:
        hline(v, cx - 5, cy, 10, c);
        break;
    }
}

static void draw_window(surface *v, struct window *w, int ox, int oy)
{
    bool on = focused() == w;
    rect f = shift(frame_of(w), ox, oy);
    rect all = surface_rect(v);
    int rad = w->maximized ? 0 : RADIUS;
    if (!w->maximized)
        shadow_round(v, mkrect(f.x, f.y + SHADOW_DY, f.w, f.h), rad, SHADOW, on ? 0x78 : 0x50);

    /* The title bar, rounded on top. */
    fill_round(v, mkrect(f.x, f.y, f.w, TITLE_H + BORDER), rad, 0xFF000000 | (on ? C_TITLE : C_TITLE_OFF),
               CORNER_TL | CORNER_TR);
    rect t = shift(title_of(w), ox, oy);
    int nb = (w->flags & DW_NORESIZE) ? 1 : NBUTTONS;
    char title[DW_TITLE_MAX + 4];
    int room = w->w - nb * 32 - 30;
    text_fit(w->title, room > 0 ? room : 0, title, sizeof title);
    draw_text(v, t.x + 13, t.y + (TITLE_H - FONT_H) / 2, title, on ? C_TITLE_TEXT : C_TEXT_DIM, all);
    for (int b = 0; b < nb; b++) draw_button(v, w, b, on, ox, oy);

    /* The picture, rounded below; plain where the program has not drawn. */
    rect body = shift(mkrect(w->x, w->y, w->w, w->h), ox, oy);
    int brad = rad ? rad - BORDER : 0;
    bool full = w->pic.px && w->pic.w >= w->w && w->pic.h >= w->h;
    if (!full) fill_round(v, body, brad, 0xFF000000 | C_BODY, CORNER_BL | CORNER_BR);
    if (w->pic.px) {
        /* Never past the window: after a shrink the old, larger picture
           stays until the program sends a new one. */
        rect src = mkrect(0, 0, w->pic.w < w->w ? w->pic.w : w->w, w->pic.h < w->h ? w->pic.h : w->h);
        int corners = w->pic.h >= w->h ? (w->pic.w >= w->w ? CORNER_BL | CORNER_BR : CORNER_BL) : 0;
        blit_round(v, body.x, body.y, &w->pic, src, all, brad, corners);
    }
    frame_round(v, f, rad, 0xFF000000 | (on ? C_OUTLINE : C_OUTLINE_OFF), CORNERS_ALL);
}

/* ---- the task bar and the launcher ---- */

static bool menu_open;          /* the launcher */
/* DWIN_DEBUG=file: where the pointer is after every mouse packet, and
 * what the clicks did, so a test driving the mouse from outside
 * (tools/wintest.c) can aim and follow. */
static int debug_fd = -1;
static bool hangul_on;
static char clock_text[32];

/* The apps the launcher offers.  Each shows only if its program is there.
 * `keys` are more words it is found by (English names, what it does). */
struct app {
    const char *name, *keys, *icon;
    uint32_t color;
    const char *program;
    const char *arg1, *arg2;        /* for installed Linux programs: how to run it */
    bool live_only;                 /* shown only when Ditto runs from its USB stick */
};
static const struct app apps[] = {
    { "터미널", "terminal shell dterm 명령 셸", ">_", 0x374151, "/bin/dterm", NULL, NULL, false },
    { "시계", "clock time dclock 시간", "시", 0xf59e0b, "/bin/dclock", NULL, NULL, false },
    { "시스템 정보", "system monitor info dmon cpu 메모리", "정", 0x10b981, "/bin/dmon", NULL, NULL, false },
    { "그림판", "paint draw dpaint 그림", "그", 0xec4899, "/bin/dpaint", NULL, NULL, false },
    { "파일", "파일 관리자 file manager files dfiles 폴더 탐색기 explorer", "파", 0xca8a04, "/bin/dfiles", NULL, NULL, false },
    { "텍스트 편집기", "텍스트 편집기 메모장 text editor notepad dedit 글", "글", 0x3b82f6, "/bin/dedit", NULL, NULL, false },
    { "Firefox", "firefox 파이어폭스 웹 브라우저 browser 인터넷 internet web", "웹", 0xea580c,
      "/usr/lib/ditto/bin/firefox", NULL, NULL, false },   /* Ditto's, not the Linux /usr/bin/firefox it starts */
    { "빛 동굴", "빛 동굴 3D 게임 cave game dcave", "빛", 0x8b5cf6, "/bin/dcave", NULL, NULL, false },
    { "동굴 .exe", "빛 동굴 윈도우판 Windows 게임 cave game exe", "W", 0x6366f1, "/bin/dcave.exe", NULL, NULL, false },
    { "동굴 OpenGL", "빛 동굴 OpenGL판 게임 cave game gl", "GL", 0x0ea5e9, "/bin/dcave_gl.exe", NULL, NULL, false },
    { "광선추적", "한랭 hanlang 레이 트레이싱 ray tracer GPU 광선 추적 3D", "광", 0x0d9488, "/bin/hanray", NULL, NULL, false },
    { "설정", "설정 settings 제어판 control panel 환경 설정 dsettings 시스템 화면 네트워크 소리", "설", 0x64748b, "/bin/dsettings", NULL, NULL, false },
    { "Ditto 설치", "Ditto 설치 install 디스크에 설치 installer 하드 디스크 SSD", "D", 0x0f766e, "/bin/dinstall", NULL, NULL, true },
};
#define NSTATIC ((int)(sizeof apps / sizeof apps[0]))

/* Linux programs installed with pkg: their .desktop files, where Linux
 * keeps them (one tree: the root on the disk is theirs too), read each
 * time the launcher opens, run through /lib/ditto/linux-app.  As the XDG
 * menu does, the desktop user's own entries come first
 * (~/.local/share/applications: AppImages that pkg or appimage put in the
 * launcher, and what other programs leave there), then Flatpak's exports
 * (the user's and the system's), then the system's; a name (its desktop
 * file id) found once is not taken again, so the user's entry, a hidden
 * one too (Hidden=true), stands in for the system's. */
#define MAX_LINUX_APPS 64
#define NAPPS (NSTATIC + MAX_LINUX_APPS)
#define LINUX_ROOT ""
#define ARCH_SUBDIR "/.arch"         /* the Arch root (rootfs/lib/ditto/pkg-arch): linux-app's arch- kinds */
static struct app linux_apps[MAX_LINUX_APPS];
static char linux_text[MAX_LINUX_APPS][4][256];   /* name, keys, icon, exec */
static int nlinux;

static const struct app *app_at(int i) { return i < NSTATIC ? &apps[i] : &linux_apps[i - NSTATIC]; }

static void read_windows_apps(void);

/* The desktop user's home: uid 1000's (the apps run as it, become_user),
 * or HOME when dwin keeps them as itself. */
static const char *desktop_home(void)
{
    const char *want = getenv("DWIN_USER");
    if (geteuid() == 0 && !(want && !strcmp(want, "root"))) {
        struct passwd *pw = getpwuid(1000);
        if (pw && pw->pw_dir && pw->pw_dir[0]) return pw->pw_dir;
    }
    const char *h = getenv("HOME");
    return h && *h ? h : NULL;
}

static void read_linux_apps(void)
{
    static const uint32_t colors[] = { 0x2563eb, 0x16a34a, 0xdc2626, 0x9333ea, 0x0891b2, 0xd97706, 0xdb2777, 0x4f46e5 };
    const char *home = desktop_home();
    struct { char path[512]; bool arch; } dirs[8];
    int nd = 0;
    if (home) {
        snprintf(dirs[nd].path, sizeof dirs[nd].path, "%s/.local/share/applications", home), dirs[nd++].arch = false;
        snprintf(dirs[nd].path, sizeof dirs[nd].path, "%s/.local/share/flatpak/exports/share/applications", home);
        dirs[nd++].arch = false;
    }
    static const char *const sys[] = { "/var/lib/flatpak/exports/share/applications",
                                       LINUX_ROOT "/usr/local/share/applications", LINUX_ROOT "/usr/share/applications" };
    for (size_t i = 0; i < sizeof sys / sizeof *sys; i++)
        snprintf(dirs[nd].path, sizeof dirs[nd].path, "%s", sys[i]), dirs[nd++].arch = false;
    snprintf(dirs[nd].path, sizeof dirs[nd].path, "%s", LINUX_ROOT ARCH_SUBDIR "/usr/local/share/applications");
    dirs[nd++].arch = true;
    snprintf(dirs[nd].path, sizeof dirs[nd].path, "%s", LINUX_ROOT ARCH_SUBDIR "/usr/share/applications");
    dirs[nd++].arch = true;
    /* the ids seen, the Arch root's apart (it is another system) */
    static char seen[2 * MAX_LINUX_APPS + 64][128];
    int nseen = 0;
    nlinux = 0;
    for (int d = 0; d < nd; d++) {
        DIR *dp = opendir(dirs[d].path);
        if (!dp) continue;
        struct dirent *de;
        while ((de = readdir(dp)) && nlinux < MAX_LINUX_APPS) {
            size_t l = strlen(de->d_name);
            if (l < 9 || strcmp(de->d_name + l - 8, ".desktop")) continue;
            char id[128];
            snprintf(id, sizeof id, "%s%s", dirs[d].arch ? "arch:" : "", de->d_name);
            bool dup = false;
            for (int s = 0; s < nseen && !dup; s++) dup = !strcmp(seen[s], id);
            if (dup) continue;
            if (nseen < (int)(sizeof seen / sizeof *seen)) snprintf(seen[nseen++], sizeof seen[0], "%s", id);
            char path[800], text[8192];
            if (snprintf(path, sizeof path, "%s/%s", dirs[d].path, de->d_name) >= (int)sizeof path) continue;
            FILE *f = fopen(path, "re");
            if (!f) continue;
            size_t n = fread(text, 1, sizeof text - 1, f);
            fclose(f);
            text[n] = 0;
            struct desktop_entry e;
            if (!desktop_parse(text, &e)) continue;
            char (*t)[256] = linux_text[nlinux];
            snprintf(t[0], 256, "%s", e.name);
            snprintf(t[1], 256, "%s 리눅스 linux", e.keys);
            /* the tile's letter: the name's first character */
            const unsigned char *c = (const unsigned char *)e.name;
            int len = *c >= 0xF0 ? 4 : *c >= 0xE0 ? 3 : *c >= 0xC0 ? 2 : 1;
            snprintf(t[2], 256, "%.*s", len, e.name);
            if (len == 1 && t[2][0] >= 'a' && t[2][0] <= 'z') t[2][0] = (char)(t[2][0] - 'a' + 'A');
            snprintf(t[3], 256, "%s", e.exec);
            uint32_t h = 2166136261u;
            for (const char *q = e.name; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
            linux_apps[nlinux] = (struct app){ t[0], t[1], t[2], colors[h % 8], "/lib/ditto/linux-app",
                                               dirs[d].arch ? (e.terminal ? "arch-terminal" : "arch-window")
                                                            : (e.terminal ? "terminal" : "window"), t[3], false };
            nlinux++;
        }
        closedir(dp);
    }
    read_windows_apps();
}

/* Windows programs installed with their own setup.exe: the uninstall
 * entries the installers left in winrun's registry (user/w64/registry.c),
 * each a DisplayName and the program in DisplayIcon.  The machine's hive
 * and the user's are text files: "K path" lines for keys, "V name type
 * hexbytes" for values, text in UTF-16. */
#define WIN_REG_MACHINE "/Windows/System32/config/ditto.reg"
#define UNINSTALL_KEY "software\\microsoft\\windows\\currentversion\\uninstall\\"

static void reg_unescape(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    if (s[0] == '@' && !s[1]) { out[0] = 0; return; }
    for (; *s && o + 1 < cap; s++) {
        unsigned v;
        if (*s == '%' && s[1] && s[2] && sscanf(s + 1, "%2x", &v) == 1) {
            out[o++] = (char)v;
            s += 2;
        } else out[o++] = *s;
    }
    out[o] = 0;
}

/* a REG_SZ's hex UTF-16 bytes as UTF-8 */
static void reg_text(const char *hex, char *out, size_t cap)
{
    size_t o = 0, n = strlen(hex);
    for (size_t i = 0; i + 4 <= n && o + 4 < cap; i += 4) {
        unsigned lo, hi;
        if (sscanf(hex + i, "%2x%2x", &lo, &hi) != 2) break;
        unsigned c = lo | hi << 8;
        if (c >= 0xd800 && c < 0xdc00 && i + 8 <= n) {
            unsigned lo2, hi2;
            if (sscanf(hex + i + 4, "%2x%2x", &lo2, &hi2) == 2) {
                unsigned c2 = lo2 | hi2 << 8;
                if (c2 >= 0xdc00 && c2 < 0xe000) {
                    c = 0x10000 + ((c - 0xd800) << 10) + (c2 - 0xdc00);
                    i += 4;
                }
            }
        }
        if (!c) break;
        if (c < 0x80) out[o++] = (char)c;
        else if (c < 0x800) { out[o++] = (char)(0xc0 | c >> 6); out[o++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) {
            out[o++] = (char)(0xe0 | c >> 12); out[o++] = (char)(0x80 | ((c >> 6) & 63)); out[o++] = (char)(0x80 | (c & 63));
        } else {
            out[o++] = (char)(0xf0 | c >> 18); out[o++] = (char)(0x80 | ((c >> 12) & 63));
            out[o++] = (char)(0x80 | ((c >> 6) & 63)); out[o++] = (char)(0x80 | (c & 63));
        }
    }
    out[o] = 0;
}

/* "C:\Program Files\X\x.exe",0 -> /Program Files/X/x.exe (winrun's drives) */
static bool win_program(const char *icon, char *out, size_t cap)
{
    char p[512];
    snprintf(p, sizeof p, "%s", icon);
    char *s = p;
    if (*s == '"') {
        s++;
        char *q = strchr(s, '"');
        if (q) *q = 0;
    } else {
        char *comma = strrchr(s, ',');
        if (comma) *comma = 0;
    }
    size_t l = strlen(s);
    if (l < 7 || strcasecmp(s + l - 4, ".exe") || s[1] != ':' || (s[2] != '\\' && s[2] != '/')) return false;
    char d = (char)(s[0] | 32);
    size_t o = d == 'c' ? 0 : (size_t)snprintf(out, cap, "/mnt/%c", d);
    for (const char *c = s + 2; *c && o + 1 < cap; c++) out[o++] = *c == '\\' ? '/' : *c;
    out[o] = 0;
    return access(out, R_OK) == 0;
}

static void read_reg_apps(const char *file, uint32_t const *colors)
{
    FILE *f = fopen(file, "re");
    if (!f) return;
    char line[2048], key[600] = "", name[256] = "", icon[512] = "";
    bool system = false;
    for (;;) {
        bool more = fgets(line, sizeof line, f) != NULL;
        if (more) line[strcspn(line, "\n")] = 0;
        bool newkey = !more || !strncmp(line, "K ", 2);
        if (newkey && key[0] && name[0] && icon[0] && !system && nlinux < MAX_LINUX_APPS) {
            char prog[256];
            if (win_program(icon, prog, sizeof prog)) {
                bool dup = false;
                for (int i = 0; i < nlinux; i++)
                    if (!strcmp(linux_text[i][3], prog)) dup = true;
                if (!dup) {
                    char (*t)[256] = linux_text[nlinux];
                    snprintf(t[0], 256, "%s", name);
                    snprintf(t[1], 256, "%s 윈도우 windows", name);
                    const unsigned char *c = (const unsigned char *)name;
                    int len = *c >= 0xF0 ? 4 : *c >= 0xE0 ? 3 : *c >= 0xC0 ? 2 : 1;
                    snprintf(t[2], 256, "%.*s", len, name);
                    if (len == 1 && t[2][0] >= 'a' && t[2][0] <= 'z') t[2][0] = (char)(t[2][0] - 'a' + 'A');
                    snprintf(t[3], 256, "%s", prog);
                    uint32_t h = 2166136261u;
                    for (const char *q = name; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
                    linux_apps[nlinux] = (struct app){ t[0], t[1], t[2], colors[h % 8], "/lib/ditto/windows-app",
                                                       "window", t[3], false };
                    nlinux++;
                }
            }
        }
        if (!more) break;
        if (newkey) {
            char path[600];
            reg_unescape(line + 2, path, sizeof path);
            size_t ul = strlen(UNINSTALL_KEY);
            key[0] = name[0] = icon[0] = 0;
            system = false;
            if (strlen(path) > ul && !strncasecmp(path, UNINSTALL_KEY, ul) && !strchr(path + ul, '\\'))
                snprintf(key, sizeof key, "%s", path + ul);
            continue;
        }
        if (!key[0] || strncmp(line, "V ", 2)) continue;
        char *a = line + 2, *b = strchr(a, ' ');
        if (!b) continue;
        *b = 0;
        char *c = strchr(b + 1, ' ');
        if (!c) continue;
        *c = 0;
        char vname[128];
        reg_unescape(a, vname, sizeof vname);
        unsigned type = (unsigned)strtoul(b + 1, NULL, 16);
        if (!strcasecmp(vname, "DisplayName") && (type == 1 || type == 2)) reg_text(c + 1, name, sizeof name);
        else if (!strcasecmp(vname, "DisplayIcon") && (type == 1 || type == 2)) reg_text(c + 1, icon, sizeof icon);
        else if (!strcasecmp(vname, "SystemComponent") && type == 4 && strncmp(c + 1, "00000000", 8)) system = true;
    }
    fclose(f);
}

static void read_windows_apps(void)
{
    static const uint32_t colors[] = { 0x2563eb, 0x16a34a, 0xdc2626, 0x9333ea, 0x0891b2, 0xd97706, 0xdb2777, 0x4f46e5 };
    read_reg_apps(WIN_REG_MACHINE, colors);
    const char *home = getenv("HOME");
    char user[512];
    snprintf(user, sizeof user, "%s/ntuser.reg", home && *home ? home : "");
    read_reg_apps(user, colors);
}

#define LP_W     600            /* the launcher's panel */
#define LP_H     440
#define LP_RAD   16
#define LP_COLS  5
#define TILE_W   112
#define TILE_H   104
#define LP_ROWS  3

static bool app_there[NAPPS];
static char query[128];         /* what was typed into the search */
static uint32_t query_preedit;  /* the syllable being typed into it */
static int sel;                 /* the chosen one among those shown */

static rect launcher_rect(void) { return mkrect((W - LP_W) / 2, (H - BAR_H - LP_H) / 2, LP_W, LP_H); }
static rect launcher_extent(void)
{
    rect r = launcher_rect();
    return mkrect(r.x - 24, r.y - 24, r.w + 48, r.h + 48 + 6);
}
static rect search_rect(void) { rect p = launcher_rect(); return mkrect(p.x + 20, p.y + 20, p.w - 40, 40); }
static rect tile_rect(int i)
{
    rect p = launcher_rect();
    return mkrect(p.x + 20 + (i % LP_COLS) * TILE_W, p.y + 80 + (i / LP_COLS) * TILE_H, TILE_W, TILE_H);
}
static rect power_rect(void) { rect p = launcher_rect(); return mkrect(p.x + p.w - 20 - 168, p.y + p.h - 46, 168, 32); }
static rect start_rect(void) { return mkrect(8, H - BAR_H + 6, 36, 32); }

/* The search as typed so far, with the syllable still being typed. */
static void query_text(char *out, size_t len)
{
    snprintf(out, len, "%s", query);
    if (query_preedit) {
        size_t n = strlen(out);
        if (n + 4 < len) out[n + put_utf8(out + n, query_preedit)] = 0;
    }
}

/* The apps that match the search, in order: indexes into apps[]. */
static int shown_apps(int *out)
{
    char q[160];
    query_text(q, sizeof q);
    /* Settings: the pinned ones first, in their order; hidden ones only
     * when searched for. */
    int order[NAPPS], rank[NAPPS], total = NSTATIC + nlinux;
    for (int i = 0; i < total; i++) {
        int p = list_index(cfg.pinned, app_at(i)->name);
        rank[i] = p >= 0 ? p : 1000 + i;
        int k = i;
        while (k > 0 && rank[order[k - 1]] > rank[i]) { order[k] = order[k - 1]; k--; }
        order[k] = i;
    }
    int n = 0;
    for (int j = 0; j < total && n < LP_COLS * LP_ROWS; j++) {
        int i = order[j];
        if (!q[0] && list_index(cfg.hidden, app_at(i)->name) >= 0) continue;
        if (app_there[i] && (appsearch_match(q, app_at(i)->name) || appsearch_match(q, app_at(i)->keys))) out[n++] = i;
    }
    return n;
}

/* The task bar's buttons, one per window, oldest first. */
#define MAX_TASKS 16
static int started_pending(void);

/* where the task bar's buttons go: from x0, bw apart, for the windows
 * and then the programs still starting */
static void bar_geometry(int nwin, int *x0, int *bw)
{
    int tot = nwin + started_pending(), avail = W - 54 - 190;
    *x0 = 54;
    *bw = tot ? avail / tot : 0;
    if (*bw > 200) *bw = 200;
}

static int task_buttons(struct window **ws, rect *rs)
{
    int n = 0;
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &windows) {
        if (n == MAX_TASKS) break;
        ws[n++] = deck_entry(pos, struct window, node);
    }
    /* Stable order: by id, so the buttons do not jump when focus moves. */
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && ws[j - 1]->id > ws[j]->id; j--) {
            struct window *t = ws[j]; ws[j] = ws[j - 1]; ws[j - 1] = t;
        }
    int x, bw;
    bar_geometry(n, &x, &bw);
    for (int i = 0; i < n; i++) rs[i] = mkrect(x + i * bw, H - BAR_H + 6, bw - 6, 32);
    return n;
}

/* ---- programs starting ----
 *
 * A program started from the launcher (or with -e) gets a tile on the
 * task bar at once, "이름 · 시작 중…", until its first window shows.  The
 * window is matched to it by its connection's process (the program or
 * one it started), else by its title holding the program's name (a
 * Wayland program's windows come through dwl's connection), else as the
 * first window of a connection made after the program started.
 *
 * Its stderr passes through dwin to dwin's own stderr, as before, and
 * dwin keeps the last 4 KiB.  A program that ends with a failure before
 * any window of its own showed - at once or after a long time - is
 * named on the task bar with the reason (exit status or signal), and
 * that tail goes to /tmp/dwin-start-NAME.log with the reason, which a
 * click on the notice opens in the text editor; the console gets the
 * line too.  One still without a window after 60 s is called slow, and
 * its tile goes after 120 s.  dwin itself goes on, whatever its programs
 * do. */

static uint64_t mono_ns(void);

#define NOTICE_NS 8000000000ull
#define SLOW_NS 60000000000ull
#define GIVE_UP_NS 120000000000ull
#define TAIL_MAX 4096

static struct started {
    pid_t pid;                  /* 0: a free slot */
    uint64_t at;
    char name[48];
    int err;                    /* the read end of its stderr, or -1 */
    char tail[TAIL_MAX];        /* the last of what it wrote there */
    size_t tail_len;
    bool pending;               /* no window yet: the tile shows */
    bool slow_said;
} started[16];
static char notice[200];
static char notice_log[160];    /* what a click on the notice opens, or "" */
static uint64_t notice_until;

/* SIGCHLD only wakes the loop (its poll returns early) */
static void on_child(int sig) { (void)sig; }

static rect notice_rect(void)
{
    int cw = text_width(clock_text);
    int right = W - cw - 16 - 14 - 30 - 12;             /* left of 한/A */
    int w = text_width(notice) + 24;
    return mkrect(right - w, H - BAR_H + 8, w, 28);
}

static void show_notice(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(notice, sizeof notice, fmt, ap);
    va_end(ap);
    notice_log[0] = 0;
    notice_until = mono_ns() + NOTICE_NS;
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

static void draw_notice(surface *v, int ox, int oy)
{
    if (!notice[0]) return;
    rect r = shift(notice_rect(), ox, oy);
    fill_round(v, r, 8, 0xFFb3412f, CORNERS_ALL);
    draw_text(v, r.x + 12, r.y + 6, notice, 0xffffff, surface_rect(v));
}

static int started_pending(void)
{
    int n = 0;
    for (int i = 0; i < (int)(sizeof started / sizeof started[0]); i++) n += started[i].pid && started[i].pending;
    return n;
}

static void remember_start(pid_t pid, const char *name, int err)
{
    int slot = 0;
    for (int i = 0; i < (int)(sizeof started / sizeof started[0]); i++) {
        if (!started[i].pid) { slot = i; break; }
        if (started[i].at < started[slot].at) slot = i;     /* else the oldest goes */
    }
    struct started *s = &started[slot];
    if (s->err >= 0 && s->pid) close(s->err);
    s->pid = pid;
    s->at = mono_ns();
    snprintf(s->name, sizeof s->name, "%s", name);
    s->err = err;
    s->tail_len = 0;
    s->pending = true;
    s->slow_said = false;
    if (debug_fd >= 0) dprintf(debug_fd, "dwin: starting %s (pid %d)\n", name, (int)pid);
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

/* what a started program wrote to stderr: on to dwin's, the tail kept */
static void read_started(struct started *s)
{
    char b[2048];
    for (;;) {
        ssize_t n = read(s->err, b, sizeof b);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n == 0 || errno != EAGAIN) {
                close(s->err);
                s->err = -1;
            }
            return;
        }
        if (write(2, b, (size_t)n) < 0) { /* the console is gone: the tail is still kept */ }
        size_t k = (size_t)n;                   /* below TAIL_MAX: b is smaller */
        if (s->tail_len + k > TAIL_MAX) {
            size_t drop = s->tail_len + k - TAIL_MAX;
            memmove(s->tail, s->tail + drop, s->tail_len - drop);
            s->tail_len -= drop;
        }
        memcpy(s->tail + s->tail_len, b, k);
        s->tail_len += k;
    }
}

/* the parent of a process, from /proc (0 if gone) */
static pid_t parent_of(pid_t p)
{
    char path[64], b[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)p);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    char *e = strrchr(b, ')');                  /* the name may hold spaces and parentheses */
    int pp = 0;
    if (!e || sscanf(e + 1, " %*c %d", &pp) != 1) return 0;
    return (pid_t)pp;
}

static bool descends(pid_t p, pid_t from)
{
    for (int i = 0; p > 1 && i < 16; i++, p = parent_of(p))
        if (p == from) return true;
    return false;
}

static bool name_in(const char *title, const char *name)
{
    char n[48];
    size_t k = 0;
    for (; name[k] && k + 1 < sizeof n && name[k] != '.'; k++) n[k] = name[k];     /* "late.sh": late */
    n[k] = 0;
    return k >= 3 && strcasestr(title, n) != NULL;
}

/* a started program is up: its window showed */
static void mark_up(struct started *s, const struct window *w)
{
    s->pending = false;
    if (debug_fd >= 0)
        dprintf(debug_fd, "dwin: %s is up: window %u '%s' after %.1f s\n", s->name, w->id, w->title,
                (double)(mono_ns() - s->at) / 1e9);
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

/* A window appeared: every program starting it belongs to is up (by the
 * connection's process: dwl for a Wayland program; by the title: the
 * Wayland program itself), else, for a connection of no program dwin
 * started, the oldest one started before this connection was made. */
static void started_window(struct client *c, const struct window *w)
{
    int n = (int)(sizeof started / sizeof started[0]), hits = 0;
    for (int i = 0; i < n; i++) {
        struct started *s = &started[i];
        if (!s->pid || !s->pending) continue;
        if ((c->pid > 0 && descends(c->pid, s->pid)) || name_in(w->title, s->name)) mark_up(s, w), hits++;
    }
    if (hits) return;
    /* a connection of a program dwin started (up already, as dwabuse's
       or dwl's) is that program's, not a newer one's */
    for (int i = 0; i < n; i++)
        if (started[i].pid && c->pid > 0 && descends(c->pid, started[i].pid)) return;
    struct started *old = NULL;
    for (int i = 0; i < n; i++)
        if (started[i].pid && started[i].pending && started[i].at <= c->since && (!old || started[i].at < old->at))
            old = &started[i];
    if (old) mark_up(old, w);
}

/* the reason a program ended, in words */
static void how_it_ended(int st, char *how, size_t n)
{
    if (WIFSIGNALED(st))
        snprintf(how, n, "시그널 %d: %s", WTERMSIG(st), strsignal(WTERMSIG(st)));
    else if (WEXITSTATUS(st) == 127)
        snprintf(how, n, "실행할 수 없음");
    else if (WEXITSTATUS(st) > 128 && WEXITSTATUS(st) < 160)       /* a shell's way of saying a signal */
        snprintf(how, n, "끝 상태 %d, 시그널 %d: %s", WEXITSTATUS(st), WEXITSTATUS(st) - 128,
                 strsignal(WEXITSTATUS(st) - 128));
    else
        snprintf(how, n, "끝 상태 %d", WEXITSTATUS(st));
}

/* /tmp/dwin-start-NAME.log: who, how it ended and the tail of its stderr */
static void write_start_log(const struct started *s, const char *how, char *path, size_t n)
{
    char safe[48];
    size_t k = 0;
    for (; s->name[k] && k + 1 < sizeof safe; k++) {
        unsigned char ch = (unsigned char)s->name[k];
        safe[k] = ch == '/' || ch == ' ' ? '_' : (char)ch;
    }
    safe[k] = 0;
    snprintf(path, n, "/tmp/dwin-start-%s.log", safe);
    unlink(path);                           /* not through a link someone left there */
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) { path[0] = 0; return; }
    dprintf(fd, "%s: 창을 띄우기 전에 끝났습니다 (%s), 시작하고 %.1f초 뒤\n\n--- stderr의 마지막 부분 ---\n", s->name, how,
            (double)(mono_ns() - s->at) / 1e9);
    if (s->tail_len && write(fd, s->tail, s->tail_len) < 0) { /* what was written is enough */ }
    if (!s->tail_len) dprintf(fd, "(아무것도 쓰지 않았습니다)\n");
    close(fd);
}

/* Children that ended (dwin's own are reaped here, one place); a started
 * program that failed before any window gets the notice. */
static void reap_children(void)
{
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
        for (int i = 0; i < (int)(sizeof started / sizeof started[0]); i++) {
            struct started *s = &started[i];
            if (s->pid != pid) continue;
            if (s->err >= 0) read_started(s);          /* what is left in the pipe */
            if (s->err >= 0) { close(s->err); s->err = -1; }
            bool was_pending = s->pending;
            s->pid = 0;
            s->pending = false;
            damage_add(mkrect(0, H - BAR_H, W, BAR_H));
            bool failed = WIFSIGNALED(st) || (WIFEXITED(st) && WEXITSTATUS(st) != 0);
            if (!failed || !was_pending) break;
            char how[96], path[160];
            how_it_ended(st, how, sizeof how);
            write_start_log(s, how, path, sizeof path);
            fprintf(stderr, "dwin: %s: 창을 띄우기 전에 끝났습니다 (%s)%s%s\n", s->name, how, *path ? ", 기록 " : "", path);
            if (debug_fd >= 0)
                dprintf(debug_fd, "dwin: failed to start %s (%s): ended before a window, log %s\n", s->name, how, path);
            show_notice("'%s'이(가) 창을 띄우기 전에 끝났습니다 (%s)%s", s->name, how, *path ? " · 눌러서 기록 보기" : "");
            if (*path) snprintf(notice_log, sizeof notice_log, "%s", path);
            notice_until = mono_ns() + 3 * NOTICE_NS;   /* longer: it has something to open */
            break;
        }
    }
    uint64_t now = mono_ns();
    for (int i = 0; i < (int)(sizeof started / sizeof started[0]); i++) {
        struct started *s = &started[i];
        if (!s->pid || !s->pending) continue;
        if (!s->slow_said && now - s->at > SLOW_NS) {
            s->slow_said = true;
            if (debug_fd >= 0) dprintf(debug_fd, "dwin: %s has shown no window for 60 s\n", s->name);
            show_notice("'%s'이(가) 60초가 지나도 창을 띄우지 않았습니다", s->name);
        }
        if (now - s->at > GIVE_UP_NS) {
            s->pending = false;
            damage_add(mkrect(0, H - BAR_H, W, BAR_H));
        }
    }
    if (notice[0] && now > notice_until) {
        notice[0] = 0;
        notice_log[0] = 0;
        damage_add(mkrect(0, H - BAR_H, W, BAR_H));
    }
}

static void draw_bar(surface *v, int ox, int oy)
{
    rect all = surface_rect(v);
    int y0 = H - BAR_H - oy;
    fill_blend(v, mkrect(-ox, y0, W, BAR_H), th.bar);
    hline(v, -ox, y0, W, th.bar_line);

    /* The launcher button: a square of dots. */
    rect s = shift(start_rect(), ox, oy);
    fill_round(v, s, 8, 0xFF000000 | (menu_open ? C_ACCENT_HI : C_ACCENT), CORNERS_ALL);
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
            fill_round(v, mkrect(s.x + s.w / 2 - 9 + 7 * i, s.y + s.h / 2 - 9 + 7 * j, 4, 4), 1, 0xFFffffff,
                       CORNERS_ALL);

    struct window *ws[MAX_TASKS];
    rect rs[MAX_TASKS];
    int n = task_buttons(ws, rs);
    for (int i = 0; i < n; i++) {
        rect r = shift(rs[i], ox, oy);
        bool on = focused() == ws[i];
        if (on) fill_round(v, r, 8, th.task_on, CORNERS_ALL);
        else if (!ws[i]->minimized) fill_round(v, r, 8, th.task_up, CORNERS_ALL);
        /* Under it: a long bar for the window with the keyboard, a dot
           for the others that are up. */
        if (on) fill_round(v, mkrect(r.x + r.w / 2 - 10, r.y + r.h - 3, 20, 3), 1, 0xFF000000 | C_ACCENT_HI, CORNERS_ALL);
        else if (!ws[i]->minimized) fill_round(v, mkrect(r.x + r.w / 2 - 3, r.y + r.h - 3, 6, 3), 1, 0xFF8a909a, CORNERS_ALL);
        char t[DW_TITLE_MAX + 4];
        text_fit(ws[i]->title, r.w - 20, t, sizeof t);
        draw_text(v, r.x + 10, r.y + 7, t, ws[i]->minimized ? C_TEXT_DIM : C_BAR_TEXT, all);
    }
    /* then the programs starting, their dots counting */
    int x0, bw, np = 0;
    bar_geometry(n, &x0, &bw);
    for (int i = 0; i < (int)(sizeof started / sizeof started[0]); i++) {
        if (!started[i].pid || !started[i].pending) continue;
        rect r = shift(mkrect(x0 + (n + np++) * bw, H - BAR_H + 6, bw - 6, 32), ox, oy);
        fill_round(v, r, 8, th.task_up, CORNERS_ALL);
        char label[96], t[DW_TITLE_MAX + 4];
        int dots = 1 + (int)((mono_ns() / 400000000ull) % 3);
        snprintf(label, sizeof label, "%s · 시작 중%.*s", started[i].name, dots, "...");
        text_fit(label, r.w - 20, t, sizeof t);
        draw_text(v, r.x + 10, r.y + 7, t, C_TEXT_DIM, all);
    }
    /* 한/A and the clock on the right. */
    int cw = text_width(clock_text);
    draw_text(v, W - cw - 16 - ox, H - BAR_H + 14 - oy, clock_text, C_BAR_TEXT, all);
    rect ime = shift(mkrect(W - cw - 16 - 14 - 30, H - BAR_H + 10, 30, 24), ox, oy);
    fill_round(v, ime, 6, 0xFF000000 | (hangul_on ? C_ACCENT : th.ime_off), CORNERS_ALL);
    const char *m = hangul_on ? "한" : "A";
    draw_text(v, ime.x + (ime.w - text_width(m)) / 2, ime.y + 4, m, hangul_on ? 0xffffff : th.ime_text, all);
    draw_notice(v, ox, oy);
}

static void draw_launcher(surface *v, int ox, int oy)
{
    rect all = surface_rect(v);
    rect p = shift(launcher_rect(), ox, oy);
    shadow_round(v, mkrect(p.x, p.y + 6, p.w, p.h), LP_RAD, 24, 0x90);
    fill_round(v, p, LP_RAD, 0xFF000000 | th.panel, CORNERS_ALL);
    frame_round(v, p, LP_RAD, 0xFF000000 | th.panel_line, CORNERS_ALL);

    /* The search box. */
    rect s = shift(search_rect(), ox, oy);
    fill_round(v, s, 10, 0xFF000000 | th.search, CORNERS_ALL);
    frame_round(v, s, 10, 0xFF000000 | C_ACCENT, CORNERS_ALL);
    frame_round(v, mkrect(s.x + 14, s.y + 11, 13, 13), 6, 0xFF9aa1ab, CORNERS_ALL);       /* a lens */
    line(v, s.x + 25, s.y + 22, s.x + 30, s.y + 27, 0x9aa1ab, 2);
    int tx = s.x + 42, ty = s.y + (s.h - FONT_H) / 2;
    if (!query[0] && !query_preedit) {
        draw_text(v, tx, ty, "앱 이름이나 초성으로 찾기", th.hint, all);
        fill(v, mkrect(tx, ty, 2, FONT_H), C_ACCENT_HI);
    } else {
        int x = draw_text(v, tx, ty, query, C_TITLE_TEXT, all);
        if (query_preedit) {
            char pe[8] = { 0 };
            put_utf8(pe, query_preedit);
            int x2 = draw_text(v, x, ty, pe, C_TITLE_TEXT, all);
            hline(v, x, ty + FONT_H + 1, x2 - x, C_ACCENT_HI);
            x = x2;
        }
        fill(v, mkrect(x + 1, ty, 2, FONT_H), C_ACCENT_HI);
    }

    /* The apps. */
    int shown[NAPPS];
    int n = shown_apps(shown);
    if (sel >= n) sel = n ? n - 1 : 0;
    for (int k = 0; k < n; k++) {
        const struct app *a = app_at(shown[k]);
        rect t = shift(tile_rect(k), ox, oy);
        if (k == sel) fill_round(v, mkrect(t.x + 4, t.y + 2, t.w - 8, t.h - 4), 12, th.tile_sel, CORNERS_ALL);
        rect ic = mkrect(t.x + (t.w - 56) / 2, t.y + 10, 56, 56);
        fill_round(v, ic, 14, 0xFF000000 | a->color, CORNERS_ALL);
        fill_round(v, mkrect(ic.x, ic.y, ic.w, ic.h / 2), 14, 0x1effffff, CORNER_TL | CORNER_TR);   /* sheen */
        int gw = text_width(a->icon) * 2;
        draw_text_scaled(v, ic.x + (ic.w - gw) / 2, ic.y + (ic.h - 2 * FONT_H) / 2, a->icon, 0xffffff, 2, all);
        char label[64];
        text_fit(a->name, t.w - 8, label, sizeof label);
        draw_text(v, t.x + (t.w - text_width(label)) / 2, t.y + 76, label, C_TITLE_TEXT, all);
    }
    if (!n) {
        const char *none = "찾는 앱이 없어요";
        draw_text(v, p.x + (p.w - text_width(none)) / 2, p.y + 200, none, C_TEXT_DIM, all);
    }

    /* Below: the keys, and leaving the window system. */
    hline(v, p.x + 20, p.y + p.h - 58, p.w - 40, th.sep);
    draw_text(v, p.x + 22, p.y + p.h - 38, "Enter 실행 · 화살표 고르기 · Esc 닫기", C_TEXT_DIM, all);
    rect pw = shift(power_rect(), ox, oy);
    fill_round(v, pw, 8, 0xFF000000 | th.power, CORNERS_ALL);
    int px = pw.x + 14, py = pw.y + pw.h / 2;
    frame_round(v, mkrect(px - 1, py - 6, 13, 13), 6, 0xFFf07178, CORNERS_ALL);        /* ⏻ */
    fill(v, mkrect(px + 4, py - 9, 3, 8), th.power);
    vline(v, px + 5, py - 8, 7, 0xf07178);
    draw_text(v, px + 22, pw.y + (pw.h - FONT_H) / 2, "창 시스템 끝내기", C_TITLE_TEXT, all);
}

/* ---- moving and resizing ---- */

enum { NONE, MOVING, RESIZING, PRESSING } drag_mode;
static struct window *drag_win;
static int drag_dx, drag_dy;    /* pointer minus window position (moving) */
static rect rubber;             /* the outline while resizing */
static int press_button = -1;   /* title-bar button being pressed */

static void damage_outline(rect r)
{
    damage_add(mkrect(r.x - 1, r.y - 1, r.w + 2, 3));
    damage_add(mkrect(r.x - 1, r.y + r.h - 2, r.w + 2, 3));
    damage_add(mkrect(r.x - 1, r.y - 1, 3, r.h + 2));
    damage_add(mkrect(r.x + r.w - 2, r.y - 1, 3, r.h + 2));
}

static void draw_rubber(surface *v, int ox, int oy)
{
    rect r = mkrect(rubber.x - ox, rubber.y - oy, rubber.w, rubber.h);
    fill_blend(v, mkrect(r.x + 2, r.y + 2, r.w - 4, r.h - 4), 0x183b82f6);
    frame_round(v, r, RADIUS, 0xFF000000 | C_ACCENT_HI, CORNERS_ALL);
    frame_round(v, mkrect(r.x + 1, r.y + 1, r.w - 2, r.h - 2), RADIUS - 1, 0x80000000 | C_ACCENT_HI, CORNERS_ALL);
}

/* ---- the pointer ---- */

static int px_, py_;            /* where it points */
static uint32_t buttons_held;

static const char *const arrow[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ",
    "X....X      ", "X.....X     ", "X......X    ", "X.......X   ", "X........X  ",
    "X.........X ", "X......XXXXX", "X...X..X    ", "X..XX..X    ", "X.X  X..X   ",
    "XX   X..X   ", "X     X..X  ", "      X..X  ", "       XX   ",
};
#define ARROW_W 12
#define ARROW_H 19

static const char *const ibeam[] = {
    "XXX XXX", "X..X..X", "XXX.XXX", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ",
    "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "XXX.XXX", "X..X..X", "XXX XXX",
};

static const char *const hand[] = {
    "    XX      ", "   X..X     ", "   X..X     ", "   X..X     ", "   X..XXX   ", "   X..X..XX ",
    "XX X..X..X.X", "X..X.......X", " X.........X", "  X........X", "  X.......X ", "   X......X ",
    "   X......X ", "    X....X  ", "    XXXXXX  ",
};

static const struct shape {
    const char *const *rows;
    int w, h, hx, hy;           /* size and the point that points */
} shapes[] = {
    [DW_CURSOR_ARROW] = { arrow, ARROW_W, ARROW_H, 0, 0 },
    [DW_CURSOR_TEXT] = { ibeam, 7, 17, 3, 8 },
    [DW_CURSOR_HAND] = { hand, 12, 15, 4, 0 },
};
static uint32_t shape_now;      /* DW_CURSOR_* drawn now */

static rect pointer_rect(void)
{
    const struct shape *s = &shapes[shape_now];
    return mkrect(px_ - s->hx, py_ - s->hy, s->w, s->h);
}

/* 0x00RRGGBB in the screen's own layout. */
static uint32_t to_screen(uint32_t c)
{
    uint32_t r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;
    return (r >> (8 - fb_r.length)) << fb_r.offset | (g >> (8 - fb_g.length)) << fb_g.offset |
           (b >> (8 - fb_b.length)) << fb_b.offset;
}

/* Copy r of the back picture to a screen of another format, or scaled, or
 * with the night light's warmer colours. */
static void convert_rect(rect r)
{
    r = rect_and(r, surface_rect(&back));
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t *s = back.px + (long)y * back.stride + r.x;
        for (int sy = 0; sy < scale; sy++) {
            uint8_t *d = fb_bytes + (long)(y * scale + sy) * fb_line + (long)r.x * scale * fb_bpp;
            for (int x = 0; x < r.w; x++) {
                uint32_t c = s[x];
                if (tint_on) c = (c & 0xff0000) | (uint32_t)tint_g[c >> 8 & 255] << 8 | tint_b[c & 255];
                uint32_t v = to_screen(c);
                for (int sx = 0; sx < scale; sx++, d += fb_bpp) {
                    if (fb_bpp == 4) { *(uint32_t *)d = v; continue; }
                    d[0] = (uint8_t)v;
                    d[1] = (uint8_t)(v >> 8);
                    if (fb_bpp > 2) d[2] = (uint8_t)(v >> 16);
                }
            }
        }
    }
}

static bool pointer_hidden(void);

/* Draw the pointer into the back picture, within r (at most 32x32). */
static void draw_pointer(rect r)
{
    if (pointer_hidden()) return;
    const struct shape *s = &shapes[shape_now];
    rect all = pointer_rect();
    rect p = rect_and(all, r);
    for (int y = p.y; y < p.y + p.h; y++)
        for (int x = p.x; x < p.x + p.w; x++) {
            const char *row = s->rows[y - all.y];
            int i = x - all.x;
            char c = i < (int)strlen(row) ? row[i] : ' ';
            if (c == 'X') back.px[(long)y * back.stride + x] = 0x000000;
            else if (c == '.') back.px[(long)y * back.stride + x] = 0xffffff;
        }
}

/* ---- putting the screen together ---- */

/* DWIN_STATS=file: every 2 s, how many screen updates there were, how
 * many pixels they covered and how long putting them together took, for
 * measuring the window system's own cost (tools/dwinbench.c). */
static int stats_fd = -1;

static uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t st_flushes, st_pixels, st_compose_ns, st_copy_ns, st_since, st_fast;
/* Key to screen: from the key going to a window until the update with
 * that window's answer is on the screen. */
static uint64_t key_t0, key_n, key_sum_ns, key_worst_ns;
static uint32_t key_win;
static bool key_drawn;
/* What SIGUSR1 reports (and then starts over): pointer move to screen,
 * wheel to the window's answer on screen, a program's damage to screen,
 * and each update's time and size (tools/ffbench.c). */
static struct series sr_ptr, sr_wheel, sr_dmg, sr_flush, sr_flush_px;
static uint64_t ptr_t0, wheel_t0, dmg_t0;
static uint32_t wheel_win;
static bool wheel_drawn;
static volatile sig_atomic_t report_asked;

static void on_usr1(int sig) { (void)sig; report_asked = 1; }

static void stats_dump(void)
{
    FILE *f = fdopen(dup(stats_fd), "w");
    if (!f) return;
    series_report(f, "dwin", "pointer_to_screen_us", &sr_ptr);
    series_report(f, "dwin", "wheel_to_screen_us", &sr_wheel);
    series_report(f, "dwin", "damage_to_screen_us", &sr_dmg);
    series_report(f, "dwin", "update_us", &sr_flush);
    series_report(f, "dwin", "update_px", &sr_flush_px);
    fclose(f);
}

/* DWIN_VERIFY=1 (with DWIN_STATS): put every fast update together the slow
 * way too and count the pixels that differ, so a test can show the fast
 * way draws exactly the same picture. */
static bool verify_fast;
static bool compose_fast(rect r, rect *rest, int *nrest, surface *to);
static uint64_t st_wrong;
static void compose_slow(rect r);

static void check_fast(rect r)
{
    static uint32_t *saved;
    static size_t saved_len;
    size_t need = (size_t)r.w * r.h;
    if (need > saved_len) {
        free(saved);
        saved = malloc(need * 4);
        saved_len = saved ? need : 0;
        if (!saved) return;
    }
    for (int y = 0; y < r.h; y++)
        memcpy(saved + (size_t)y * r.w, back.px + (long)(r.y + y) * back.stride + r.x, (size_t)r.w * 4);
    compose_slow(r);
    uint64_t wrong = 0;
    for (int y = 0; y < r.h; y++)
        for (int x = 0; x < r.w; x++)
            if (saved[(size_t)y * r.w + x] != back.px[(long)(r.y + y) * back.stride + r.x + x]) wrong++;
    if (!wrong) return;
    /* The program may have drawn its next frame in between (its picture is
     * shared memory): keep the slow picture and do the fast way once more
     * right after it; only what still differs counts. */
    for (int y = 0; y < r.h; y++)
        memcpy(saved + (size_t)y * r.w, back.px + (long)(r.y + y) * back.stride + r.x, (size_t)r.w * 4);
    rect rest[2];
    int nrest;
    if (!compose_fast(r, rest, &nrest, &back)) return;
    for (int i = 0; i < nrest; i++) compose_slow(rest[i]);
    for (int y = 0; y < r.h; y++)
        for (int x = 0; x < r.w; x++)
            if (saved[(size_t)y * r.w + x] != back.px[(long)(r.y + y) * back.stride + r.x + x]) st_wrong++;
}

/* The fast way for the common case of a program redrawing its picture
 * (a game, a video): when nothing but one window's own picture shows in r,
 * copy that picture and skip the wallpaper, the shadows and the windows
 * below it.  `to` is the back picture or the screen itself (both at screen
 * coordinates); the corners in `rest` are left to the caller. */
static bool compose_fast(rect r, rect *rest, int *nrest, surface *to)
{
    *nrest = 0;
    if (drag_mode == RESIZING || r.y + r.h > H - BAR_H) return false;
    if (menu_open && !rect_empty(rect_and(launcher_extent(), r))) return false;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {                 /* front to back */
        struct window *w = deck_entry(pos, struct window, node);
        if (w->minimized || rect_empty(rect_and(extent_of(w), r))) continue;
        /* The topmost window reaching r: r must lie in its picture, and
         * the picture must be whole. */
        rect body = mkrect(w->x, w->y, w->w, w->h);
        if (!w->pic.px || w->pic.w < w->w || w->pic.h < w->h) return false;
        if (rect_and(r, body).w != r.w || rect_and(r, body).h != r.h) return false;
        int brad = w->maximized ? 0 : RADIUS - BORDER;
        /* The rounded bottom corners show what is below, so those two
           small squares go the slow way and the rest is copied. */
        int n = 0;
        int cut = body.y + body.h - brad;
        rect corner[2] = { mkrect(body.x, cut, brad, brad),
                           mkrect(body.x + body.w - brad, cut, brad, brad) };
        rect hit[2];
        for (int i = 0; i < 2; i++) {
            hit[i] = rect_and(corner[i], r);
            if (!rect_empty(hit[i])) rest[n++] = hit[i];
        }
        rect band[2] = { r, { 0 } };
        int nb = 1;
        if (n) {
            /* Above the corners, then the bottom rows minus the corners. */
            int top_h = cut > r.y ? cut - r.y : 0;
            if (top_h > r.h) top_h = r.h;
            nb = 0;
            if (top_h) band[nb++] = mkrect(r.x, r.y, r.w, top_h);
            int y0 = r.y + top_h, h = r.y + r.h - y0;
            int x0 = r.x, x1 = r.x + r.w;
            int lx = body.x + brad, rx = body.x + body.w - brad;
            if (h > 0) {
                int a = x0 > lx ? x0 : lx, b = x1 < rx ? x1 : rx;
                if (b > a) band[nb++] = mkrect(a, y0, b - a, h);
            }
        }
        for (int i = 0; i < nb; i++) {
            blit(to, band[i].x, band[i].y, &w->pic, mkrect(band[i].x - w->x, band[i].y - w->y, band[i].w, band[i].h),
                 band[i]);
        }
        *nrest = n;
        return true;
    }
    return false;
}

static void compose(rect r)
{
    rect rest[2];
    int nrest;
    if (compose_fast(r, rest, &nrest, &back)) {
        st_fast++;
        for (int i = 0; i < nrest; i++) compose_slow(rest[i]);
        if (verify_fast) check_fast(r);
        return;
    }
    compose_slow(r);
}

static void to_screen_rect(rect r)
{
    if (fb_direct) copy_rect(fb, fb_stride, &back, r);
    else convert_rect(r);
}

/* Put r on the screen.  The pointer is drawn into the back picture before
 * anything is copied and taken out again after, so the screen never holds
 * r without it: a pointer drawn onto the screen after the copy was missing
 * from it in between, and a window redrawn under it all the time (Firefox,
 * a game) made it flicker.  When one window's picture is all r shows and
 * the pointer is not in r, the picture goes to the screen directly, one
 * copy fewer than through the back picture. */
static void show_rect(rect r)
{
    rect pr = rect_and(pointer_rect(), r);
    rect rest[2];
    int nrest;
    if (rect_empty(pr) && fb_direct && !verify_fast) {
        surface screen = { fb, W, H, fb_stride };
        if (compose_fast(r, rest, &nrest, &screen)) {
            st_fast++;
            for (int i = 0; i < nrest; i++) {
                compose_slow(rest[i]);
                to_screen_rect(rest[i]);
            }
            return;
        }
    }
    if (!rect_empty(pr) && fb_direct && !verify_fast && (pr.w < r.w || pr.h < r.h)) {
        /* Around the pointer by itself (the direct way, if it can), then
         * the pointer's square through the back picture. */
        rect around[4] = {
            mkrect(r.x, r.y, r.w, pr.y - r.y),
            mkrect(r.x, pr.y + pr.h, r.w, r.y + r.h - pr.y - pr.h),
            mkrect(r.x, pr.y, pr.x - r.x, pr.h),
            mkrect(pr.x + pr.w, pr.y, r.x + r.w - pr.x - pr.w, pr.h),
        };
        for (int i = 0; i < 4; i++)
            if (!rect_empty(around[i])) show_rect(around[i]);
        r = pr;
    }
    compose(r);
    if (rect_empty(pr)) {
        to_screen_rect(r);
        return;
    }
    static uint32_t saved[32 * 32];
    for (int y = 0; y < pr.h; y++)
        memcpy(saved + y * pr.w, back.px + (long)(pr.y + y) * back.stride + pr.x, (size_t)pr.w * 4);
    draw_pointer(pr);
    to_screen_rect(r);
    for (int y = 0; y < pr.h; y++)
        memcpy(back.px + (long)(pr.y + y) * back.stride + pr.x, saved + y * pr.w, (size_t)pr.w * 4);
}

static void compose_slow(rect r)
{
    surface v = view_of(r);
    blit(&v, 0, 0, &wallpaper, r, surface_rect(&v));
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &windows) {         /* back to front */
        struct window *w = deck_entry(pos, struct window, node);
        if (w->minimized || rect_empty(rect_and(extent_of(w), r))) continue;
        draw_window(&v, w, r.x, r.y);
    }
    if (drag_mode == RESIZING) draw_rubber(&v, r.x, r.y);
    if (r.y + r.h > H - BAR_H) draw_bar(&v, r.x, r.y);
    if (menu_open && !rect_empty(rect_and(launcher_extent(), r))) draw_launcher(&v, r.x, r.y);
}

static void stats_report(uint64_t now)
{
    if (!st_since) { st_since = now; return; }
    if (now - st_since < 2000000000ull) return;
    if (st_flushes) {
        char line[200];
        int n = snprintf(line, sizeof line,
                         "dwin-stats: %llu updates in %llu ms, %llu px each, compose %llu us, copy %llu us, fast %llu, wrong %llu\n",
                         (unsigned long long)st_flushes, (unsigned long long)((now - st_since) / 1000000),
                         (unsigned long long)(st_pixels / st_flushes),
                         (unsigned long long)(st_compose_ns / st_flushes / 1000),
                         (unsigned long long)(st_copy_ns / st_flushes / 1000), (unsigned long long)st_fast, (unsigned long long)st_wrong);
        if (n > 0 && write(stats_fd, line, (size_t)n) < 0) stats_fd = -1;
    }
    if (key_n && stats_fd >= 0) {
        char line[160];
        int n = snprintf(line, sizeof line, "dwin-keys: %llu keys, key to screen %llu us, worst %llu us\n",
                         (unsigned long long)key_n, (unsigned long long)(key_sum_ns / key_n / 1000),
                         (unsigned long long)(key_worst_ns / 1000));
        if (n > 0 && write(stats_fd, line, (size_t)n) < 0) stats_fd = -1;
        key_n = key_sum_ns = key_worst_ns = 0;
    }
    st_flushes = st_pixels = st_compose_ns = st_copy_ns = st_fast = 0;
    st_since = now;
}

static void flush_screen(void)
{
    if (!ndamage) return;
    uint64_t t0 = stats_fd >= 0 ? mono_ns() : 0, tc = 0;
    uint64_t px = 0;
    for (int i = 0; i < ndamage; i++) {
        rect r = damage[i];
        uint64_t a = stats_fd >= 0 ? mono_ns() : 0;
        show_rect(r);
        if (stats_fd >= 0) { tc += mono_ns() - a; st_pixels += (uint64_t)r.w * r.h; px += (uint64_t)r.w * r.h; }
    }
    ndamage = 0;
    if (stats_fd >= 0) {
        uint64_t t1 = mono_ns();
        if (key_drawn) {
            uint64_t d = t1 - key_t0;
            key_n++;
            key_sum_ns += d;
            if (d > key_worst_ns) key_worst_ns = d;
            key_t0 = 0;
            key_drawn = false;
        }
        if (ptr_t0) { series_add(&sr_ptr, (t1 - ptr_t0) / 1000); ptr_t0 = 0; }
        if (dmg_t0) { series_add(&sr_dmg, (t1 - dmg_t0) / 1000); dmg_t0 = 0; }
        if (wheel_drawn) { series_add(&sr_wheel, (t1 - wheel_t0) / 1000); wheel_t0 = 0; wheel_drawn = false; }
        series_add(&sr_flush, (t1 - t0) / 1000);
        series_add(&sr_flush_px, px);
        st_flushes++;
        st_compose_ns += tc;
        st_copy_ns += (t1 - t0) - tc;
        stats_report(t1);
    }
}

static void move_pointer(int x, int y)
{
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > W - 1) x = W - 1;
    if (y > H - 1) y = H - 1;
    if (x == px_ && y == py_) return;
    if (stats_fd >= 0 && !ptr_t0) ptr_t0 = mono_ns();
    damage_add(pointer_rect());
    px_ = x;
    py_ = y;
    damage_add(pointer_rect());
}

/* ---- the keyboard ---- */

static int tty_fd = -1;
static struct termios tty_saved;
static bool tty_saved_ok;
static int saved_kbmode = K_UNICODE;
static bool shift_l, shift_r, ctrl_l, ctrl_r, alt_l, alt_r, meta, caps;
static struct hangul_ime ime;
static uint32_t preedit_shown;

/* US layout: what keys 2..57 type, plain and with Shift. */
static const char plain[58] = {
    0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
    'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
    'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
};
static const char shifted[58] = {
    0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
    'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
    'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ',
};
/* The keypad (Num Lock on), keys 71..83. */
static const char keypad[13] = { '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.' };
/* Other layouts (Settings > 입력 > 키보드 배열): the same keys typing other
 * letters.  Hangul stays where the keys are (2-set goes by position). */
static const char dvorak_plain[58] = {
    0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '[', ']', 0, 0,
    '\'', ',', '.', 'p', 'y', 'f', 'g', 'c', 'r', 'l', '/', '=', 0, 0,
    'a', 'o', 'e', 'u', 'i', 'd', 'h', 't', 'n', 's', '-', '`', 0, '\\',
    ';', 'q', 'j', 'k', 'x', 'b', 'm', 'w', 'v', 'z', 0, '*', 0, ' ',
};
static const char dvorak_shifted[58] = {
    0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '{', '}', 0, 0,
    '"', '<', '>', 'P', 'Y', 'F', 'G', 'C', 'R', 'L', '?', '+', 0, 0,
    'A', 'O', 'E', 'U', 'I', 'D', 'H', 'T', 'N', 'S', '_', '~', 0, '|',
    ':', 'Q', 'J', 'K', 'X', 'B', 'M', 'W', 'V', 'Z', 0, '*', 0, ' ',
};
static const char colemak_plain[58] = {
    0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
    'q', 'w', 'f', 'p', 'g', 'j', 'l', 'u', 'y', ';', '[', ']', 0, 0,
    'a', 'r', 's', 't', 'd', 'h', 'n', 'e', 'i', 'o', '\'', '`', 0, '\\',
    'z', 'x', 'c', 'v', 'b', 'k', 'm', ',', '.', '/', 0, '*', 0, ' ',
};
static const char colemak_shifted[58] = {
    0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
    'Q', 'W', 'F', 'P', 'G', 'J', 'L', 'U', 'Y', ':', '{', '}', 0, 0,
    'A', 'R', 'S', 'T', 'D', 'H', 'N', 'E', 'I', 'O', '"', '~', 0, '|',
    'Z', 'X', 'C', 'V', 'B', 'K', 'M', '<', '>', '?', 0, '*', 0, ' ',
};
/* ---- following Settings ---- */

static void open_screen(int want_w, int want_h, int want_scale);
static void place(struct window *w, int x, int y, int ww, int wh);

/* Input and the screen going dark after a while (Settings > 전원). */
static uint64_t last_input_ns;
static bool blanked;

static uint64_t mono_ns(void);

static void note_input(void)
{
    last_input_ns = mono_ns();
    if (blanked) {
        blanked = false;
        damage_add(mkrect(0, 0, W, H));
    }
}

static void blank_screen(void)
{
    blanked = true;
    for (int y = 0; y < FH; y++) memset(fb_bytes + (long)y * fb_line, 0, (size_t)FW * fb_bpp);
}

/* The night light: green a little and blue more taken away. */
static void set_tint(bool on)
{
    for (int i = 0; i < 256; i++) {
        tint_g[i] = (uint8_t)(i * (1000 - 3 * cfg.night_strength) / 1000);
        tint_b[i] = (uint8_t)(i * (1000 - 7 * cfg.night_strength) / 1000);
    }
    tint_on = on;
    fb_direct = fb_native && scale == 1 && !tint_on;
    damage_add(mkrect(0, 0, W, H));
}

static uint32_t accent_of(const char *name, bool hi)
{
    static const struct { const char *name; uint32_t c, hi; } acc[] = {
        { "blue", 0x3b82f6, 0x5b9bff }, { "violet", 0x8b5cf6, 0xa78bfa }, { "green", 0x10b981, 0x34d399 },
        { "orange", 0xf97316, 0xfb923c }, { "pink", 0xec4899, 0xf472b6 }, { "teal", 0x14b8a6, 0x2dd4bf },
    };
    for (size_t i = 0; i < sizeof acc / sizeof acc[0]; i++)
        if (!strcmp(name, acc[i].name)) return hi ? acc[i].hi : acc[i].c;
    return hi ? acc[0].hi : acc[0].c;
}

/* The screen changed size: windows that no longer fit come back in,
 * maximized ones fill the new screen. */
static void fit_windows(void)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {
        struct window *w = deck_entry(pos, struct window, node);
        if (w->maximized) {
            place(w, BORDER, TITLE_H + BORDER, W - 2 * BORDER, H - BAR_H - TITLE_H - 2 * BORDER);
            continue;
        }
        int x = w->x, y = w->y, ww = w->w, wh = w->h;
        if (ww > W - 2 * BORDER) ww = W - 2 * BORDER;
        if (wh > H - BAR_H - TITLE_H - 2 * BORDER) wh = H - BAR_H - TITLE_H - 2 * BORDER;
        if (x + ww > W) x = W - ww - BORDER;
        if (y + wh > H - BAR_H) y = H - BAR_H - wh;
        if (x < BORDER) x = BORDER;
        if (y < TITLE_H + BORDER) y = TITLE_H + BORDER;
        if (x != w->x || y != w->y || ww != w->w || wh != w->h) place(w, x, y, ww, wh);
    }
    if (px_ >= W) px_ = W - 1;
    if (py_ >= H) py_ = H - 1;
}

static uint64_t settings_stamp, settings_seen_ns;

/* Read the settings; `first` at start.  Only what changed is redone. */
static void apply_settings(bool first)
{
    char v[512];
    st_reload();
    settings_stamp = st_stamp();

    st_get("display.theme", v, sizeof v);
    th = !strcmp(v, "light") ? light_theme : dark_theme;
    st_get("display.accent", v, sizeof v);
    th.accent = accent_of(v, false);
    th.accent_hi = accent_of(v, true);

    cfg.h24 = st_get_bool("time.24h");
    cfg.seconds = st_get_bool("time.seconds");
    st_get("input.layout", v, sizeof v);
    cfg.keys_plain = !strcmp(v, "dvorak") ? dvorak_plain : !strcmp(v, "colemak") ? colemak_plain : plain;
    cfg.keys_shifted = !strcmp(v, "dvorak") ? dvorak_shifted : !strcmp(v, "colemak") ? colemak_shifted : shifted;
    cfg.key_hangeul = st_get_bool("input.hangul_key");
    cfg.key_ralt = st_get_bool("input.hangul_ralt");
    cfg.key_shift_space = st_get_bool("input.hangul_shift_space");
    cfg.speed = st_get_int("input.pointer_speed");
    if (cfg.speed < 1 || cfg.speed > 10) cfg.speed = 5;
    cfg.natural = st_get_bool("input.natural_scroll");
    cfg.left_handed = st_get_bool("input.left_handed");
    cfg.blank_min = st_get_int("power.blank");
    st_get("launcher.pinned", cfg.pinned, sizeof cfg.pinned);
    st_get("launcher.hidden", cfg.hidden, sizeof cfg.hidden);
    if (first && st_get_bool("input.start_hangul")) hangul_on = true;

    /* The time zone: programs started from here get it too. */
    st_get("time.zone", v, sizeof v);
    if (strcmp(v, cfg.zone)) {
        st_copy(cfg.zone, sizeof cfg.zone, v);
        char z[128], p[160];
        snprintf(z, sizeof z, "/usr/share/zoneinfo/%.60s", v);
        if (access(st_path(z, p, sizeof p), R_OK) == 0) {
            snprintf(z, sizeof z, ":%.60s", v);
            setenv("TZ", z, 1);
        } else if (!strcmp(v, "Asia/Seoul")) {
            setenv("TZ", "KST-9", 1);
        }
        tzset();
        clock_text[0] = 0;
    }

    /* The screen's mode and scale. */
    st_get("display.resolution", v, sizeof v);
    int mw = 0, mh = 0;
    if (sscanf(v, "%dx%d", &mw, &mh) != 2) mw = mh = 0;
    st_get("display.scale", v, sizeof v);
    int sc = !strcmp(v, "200") ? 2 : 1;
    bool screen_changed = false;
    if (first) {
        cfg.mode_w = mw, cfg.mode_h = mh, cfg.scale = sc;
    } else if (mw != cfg.mode_w || mh != cfg.mode_h || sc != cfg.scale) {
        cfg.mode_w = mw, cfg.mode_h = mh, cfg.scale = sc;
        open_screen(mw, mh, sc);
        screen_changed = true;
        fit_windows();
    }

    /* The night light. */
    st_get("display.night_light", v, sizeof v);
    cfg.night = !strcmp(v, "on") ? 1 : !strcmp(v, "evening") ? 2 : 0;
    cfg.night_strength = st_get_int("display.night_strength");
    if (cfg.night_strength < 10 || cfg.night_strength > 90) cfg.night_strength = 50;
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    set_tint(cfg.night == 1 || (cfg.night == 2 && (tm.tm_hour >= 19 || tm.tm_hour < 7)));

    /* The wallpaper, made again only when it changed. */
    char wp[16], col[16], file[512], fit[16];
    st_get("display.wallpaper", wp, sizeof wp);
    st_get("display.wallpaper_color", col, sizeof col);
    st_get("display.wallpaper_file", file, sizeof file);
    st_get("display.wallpaper_fit", fit, sizeof fit);
    if (first || screen_changed || strcmp(wp, cfg.wallpaper) || strcmp(col, cfg.wp_color) || strcmp(file, cfg.wp_file) ||
        strcmp(fit, cfg.wp_fit)) {
        st_copy(cfg.wallpaper, sizeof cfg.wallpaper, wp);
        st_copy(cfg.wp_color, sizeof cfg.wp_color, col);
        st_copy(cfg.wp_file, sizeof cfg.wp_file, file);
        st_copy(cfg.wp_fit, sizeof cfg.wp_fit, fit);
        if (!first) make_wallpaper();
    }
    clock_text[0] = 0;
    damage_add(mkrect(0, 0, W, H));
}

/* Every half second at most: did a settings file change? */
static void check_settings(void)
{
    uint64_t now = mono_ns();
    if (now - settings_seen_ns < 500000000ull) return;
    settings_seen_ns = now;
    if (st_stamp() != settings_stamp) apply_settings(false);
    if (cfg.blank_min > 0 && !blanked && now - last_input_ns > (uint64_t)cfg.blank_min * 60000000000ull) blank_screen();
}

/* Is name in the comma-separated list? */
static int list_index(const char *list, const char *name)
{
    int i = 0;
    const char *p = list;
    size_t n = strlen(name);
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        const char *e = strchr(p, ',');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        while (l && p[l - 1] == ' ') l--;
        if (l && l == n && !strncmp(p, name, n)) return i;
        if (l) i++;
        p += l;
        while (*p && *p != ',') p++;
    }
    return -1;
}


static uint32_t mods(void)
{
    return (shift_l || shift_r ? DW_MOD_SHIFT : 0) | (ctrl_l || ctrl_r ? DW_MOD_CTRL : 0) |
           (alt_l || alt_r ? DW_MOD_ALT : 0) | (meta ? DW_MOD_SUPER : 0);
}

static void send_key(uint32_t code, bool down, const char *text)
{
    struct window *w = focused();
    if (!w) return;
    /* Committed text (code 0) is plain text, whatever keys are held:
     * the syllable a Ctrl+S finishes must not read as a shortcut. */
    struct dw_ev_key k = { { DW_EV_KEY, w->id }, code, code ? mods() : 0, down, {0} };
    if (text) strncpy(k.text, text, sizeof k.text - 1);
    if (stats_fd >= 0 && down && !key_t0) {
        key_t0 = mono_ns();
        key_win = w->id;
        key_drawn = false;
    }
    send_to(w->c, &k, sizeof k);
}

static void set_preedit(uint32_t cp)
{
    if (menu_open) {                            /* typing into the launcher's search */
        if (cp != query_preedit) {
            query_preedit = cp;
            sel = 0;
            damage_add(launcher_rect());
        }
        return;
    }
    if (cp == preedit_shown) return;
    preedit_shown = cp;
    struct window *w = focused();
    if (!w) return;
    struct dw_ev_preedit p = { { DW_EV_PREEDIT, w->id }, cp };
    send_to(w->c, &p, sizeof p);
}

static void commit_cp(uint32_t cp)
{
    char t[8] = {0};
    put_utf8(t, cp);
    if (menu_open) {
        size_t n = strlen(query);
        if (n + strlen(t) < sizeof query) strcat(query, t);
        sel = 0;
        damage_add(launcher_rect());
        return;
    }
    send_key(0, true, t);
}

/* Finish the syllable being typed, if any. */
static void commit_preedit(void)
{
    uint32_t c = hangul_flush(&ime);
    if (c) commit_cp(c);
    set_preedit(0);
}

static void toggle_hangul(void)
{
    commit_preedit();
    hangul_on = !hangul_on;
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

static bool running = true;
static void focus_next(void);
static void toggle_menu(void);
static bool launcher_key(uint32_t code);
static void close_request(struct window *w);

static void key(uint8_t byte)
{
    note_input();
    uint32_t code = byte & 0x7F;
    bool down = !(byte & 0x80);
    switch (code) {
    case KEY_LEFTSHIFT: shift_l = down; send_key(code, down, NULL); return;
    case KEY_RIGHTSHIFT: shift_r = down; send_key(code, down, NULL); return;
    case KEY_LEFTCTRL: ctrl_l = down; send_key(code, down, NULL); return;
    case KEY_RIGHTCTRL: ctrl_r = down; send_key(code, down, NULL); return;
    case KEY_LEFTALT: alt_l = down; send_key(code, down, NULL); return;
    case KEY_RIGHTALT:                          /* where 한/영 sits on Korean laptops */
        if (cfg.key_ralt) {
            if (down && !alt_r) toggle_hangul();
            alt_r = down;
            return;
        }
        alt_r = down;
        send_key(code, down, NULL);
        return;
    case KEY_HANGEUL: if (down && cfg.key_hangeul) toggle_hangul(); return;
    case KEY_HANJA: return;
    case KEY_LEFTMETA: case KEY_RIGHTMETA:
        if (!down && meta) toggle_menu();
        meta = down;
        return;
    case KEY_CAPSLOCK: if (down) caps = !caps; return;
    }
    if (!down) { send_key(code, false, NULL); return; }
    uint32_t m = mods();
    /* The server's own keys. */
    if ((m & DW_MOD_ALT) && code == KEY_TAB) { commit_preedit(); focus_next(); return; }
    if ((m & DW_MOD_ALT) && code == KEY_F4) { if (focused()) close_request(focused()); return; }
    if ((m & (DW_MOD_CTRL | DW_MOD_ALT)) == (DW_MOD_CTRL | DW_MOD_ALT) && code == KEY_BACKSPACE) {
        end_because("Ctrl+Alt+Backspace");
        running = false;
        return;
    }
    if (code == KEY_SPACE && cfg.key_shift_space && (m & DW_MOD_SHIFT) && !(m & (DW_MOD_CTRL | DW_MOD_ALT))) {
        toggle_hangul();
        return;
    }
    if (menu_open && launcher_key(code)) return;

    bool shift = m & DW_MOD_SHIFT;
    char ch = 0;
    if (code < 58) ch = shift ? cfg.keys_shifted[code] : cfg.keys_plain[code];
    if (ch >= 'a' && ch <= 'z' && caps) ch = (char)(ch - 'a' + 'A');
    else if (ch >= 'A' && ch <= 'Z' && caps) ch = (char)(ch - 'A' + 'a');
    if (code >= 71 && code <= 83) ch = keypad[code - 71];
    if (code == 98) ch = '/';                   /* keypad / */

    /* A shortcut (Ctrl+S, Alt+F...) first finishes the syllable being
     * typed, so what the program does next includes it. */
    if (hangul_on && (m & (DW_MOD_CTRL | DW_MOD_ALT))) commit_preedit();
    /* Hangul: letters go through the input method. */
    if (hangul_on && !(m & (DW_MOD_CTRL | DW_MOD_ALT))) {
        char k = 0;
        if (code < 58 && plain[code] >= 'a' && plain[code] <= 'z')
            k = shift ? (char)(plain[code] - 'a' + 'A') : plain[code];
        uint32_t out[2];
        int n = 0;
        if (k && hangul_key(&ime, k, out, &n)) {
            for (int i = 0; i < n; i++) commit_cp(out[i]);
            set_preedit(hangul_preedit(&ime));
            return;
        }
        if (code == KEY_BACKSPACE && hangul_backspace(&ime)) {
            set_preedit(hangul_preedit(&ime));
            return;
        }
        commit_preedit();
    }
    if (menu_open) {                            /* the rest goes into the search */
        if (code == KEY_BACKSPACE) {
            size_t n = strlen(query);
            while (n && (query[n - 1] & 0xC0) == 0x80) n--;     /* a whole character */
            if (n) query[n - 1] = 0;
            sel = 0;
            damage_add(launcher_rect());
        } else if (ch && ch != '\t' && !(m & (DW_MOD_CTRL | DW_MOD_ALT))) {
            char t[2] = { ch, 0 };
            if (strlen(query) + 1 < sizeof query) strcat(query, t);
            sel = 0;
            damage_add(launcher_rect());
        }
        return;
    }
    char text[8] = {0};
    if (ch && !(m & (DW_MOD_CTRL | DW_MOD_ALT))) text[0] = ch;
    else if (ch) text[0] = ch;                  /* the program sees Ctrl/Alt in mods */
    switch (code) {
    case KEY_ENTER: case KEY_KPENTER: text[0] = '\r'; break;
    case KEY_TAB: text[0] = '\t'; break;
    case KEY_BACKSPACE: text[0] = 0x7f; break;
    case KEY_ESC: text[0] = 0x1b; break;
    }
    send_key(code, true, text);
}

/* ---- the mouse ---- */

static int mouse_fd = -1;
static uint8_t mbuf[4];
static int mlen;
static struct window *grab;     /* gets the mouse while a button is held */
static struct window *hover;    /* the window the pointer was last over */

static struct window *window_at(int x, int y)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {
        struct window *w = deck_entry(pos, struct window, node);
        if (!w->minimized && rect_has(frame_of(w), x, y)) return w;
    }
    return NULL;
}

static bool in_picture(struct window *w, int x, int y)
{
    return rect_has(mkrect(w->x, w->y, w->w, w->h), x, y);
}

/* the focused window, when it has asked something of the pointer and the
 * pointer is over its picture */
static struct window *game_window(uint32_t mode)
{
    struct window *f = focused();
    if (!f || !(f->ptr_mode & mode) || drag_mode != NONE || menu_open || !in_picture(f, px_, py_)) return NULL;
    return f;
}

static bool pointer_hidden(void) { return game_window(DW_PTR_HIDE | DW_PTR_LOCK) != NULL; }

static int mouse_dx, mouse_dy;  /* the movement being passed on (DW_MOUSE_MOVE's dx, dy) */

static void send_mouse(struct window *w, uint32_t kind, uint32_t button, int wheel)
{
    struct dw_ev_mouse e = { { DW_EV_MOUSE, w->id }, kind, px_ - w->x, py_ - w->y, buttons_held,
                             button, wheel, kind == DW_MOUSE_MOVE ? mouse_dx : 0, kind == DW_MOUSE_MOVE ? mouse_dy : 0 };
    send_to(w->c, &e, sizeof e);
}

static void close_request(struct window *w)
{
    struct dw_head h = { DW_EV_CLOSE, w->id };
    send_to(w->c, &h, sizeof h);
}

static void send_resize(struct window *w)
{
    struct dw_ev_resize e = { { DW_EV_RESIZE, w->id }, (uint32_t)w->w, (uint32_t)w->h };
    send_to(w->c, &e, sizeof e);
}

static void place(struct window *w, int x, int y, int ww, int wh)
{
    damage_window(w);
    bool resized = ww != w->w || wh != w->h;
    w->x = x;
    w->y = y;
    w->w = ww;
    w->h = wh;
    damage_window(w);
    if (resized) send_resize(w);
}

static void toggle_maximize(struct window *w)
{
    if (w->flags & DW_NORESIZE) return;
    if (w->maximized) {
        w->maximized = false;
        place(w, w->saved.x, w->saved.y, w->saved.w, w->saved.h);
    } else {
        w->saved = mkrect(w->x, w->y, w->w, w->h);
        w->maximized = true;
        place(w, BORDER, TITLE_H + BORDER, W - 2 * BORDER, H - BAR_H - TITLE_H - 2 * BORDER);
    }
}

static void minimize(struct window *w)
{
    damage_window(w);
    w->minimized = true;
    if (top() == w) {
        set_preedit(0);
        send_focus(w, false);
        /* Send it to the back: the next window comes up. */
        deck_remove(&windows, &w->node);
        deck_push_back(&windows, &w->node);
        struct window *n = top();
        if (n && !n->minimized) raise_window(n);
    }
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

/* Alt+Tab: the front window goes to the back of the deck. */
static void focus_next(void)
{
    size_t n = deck_count(&windows);
    if (n < 2) return;
    struct window *w = top();
    deck_remove(&windows, &w->node);
    deck_push_back(&windows, &w->node);
    send_focus(w, false);
    damage_window(w);
    struct window *nw = top();
    for (size_t i = 0; i < n && nw->minimized; i++) {   /* skip minimized ones */
        deck_remove(&windows, &nw->node);
        deck_push_back(&windows, &nw->node);
        nw = top();
    }
    if (!nw->minimized) {
        damage_window(nw);
        send_focus(nw, true);
    }
    preedit_shown = 0;
    damage_add(mkrect(0, H - BAR_H, W, BAR_H));
}

#define DSH "/usr/lib/ditto/bin/dsh"

/* The apps run as the desktop's user (uid 1000, /home/user), as on a
 * Linux desktop; dwin itself stays root, for the screen and the input.
 * DWIN_USER=root keeps them root. */
static void become_user(void)
{
    const char *want = getenv("DWIN_USER");
    if (geteuid() != 0 || (want && !strcmp(want, "root"))) return;
    struct passwd *pw = getpwuid(1000);
    if (!pw) return;
    apply_user_limits_for(pw->pw_name, pw->pw_gid);     /* /etc/security/limits.d: the audio group's real-time priority */
    if (initgroups(pw->pw_name, pw->pw_gid) < 0 || setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0) _exit(126);
    setenv("HOME", pw->pw_dir, 1);
    setenv("USER", pw->pw_name, 1);
    setenv("LOGNAME", pw->pw_name, 1);
    setenv("SHELL", pw->pw_shell && pw->pw_shell[0] ? pw->pw_shell : "/bin/sh", 1);
    setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
    /* PWD too: a shell shows it as the folder it is in */
    if (chdir(pw->pw_dir) == 0) setenv("PWD", pw->pw_dir, 1);
    else if (chdir("/") == 0) setenv("PWD", "/", 1);
}

/* the child's side of starting a program: a session of its own, signals
 * as a new program has them, the desktop's user */
static void child_setup(void)
{
    setsid();
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    /* dwin's own handlers (on_crash, on_bus) are not the program's */
    int dfl[] = { SIGPIPE, SIGSEGV, SIGILL, SIGFPE, SIGABRT, SIGBUS, SIGINT, SIGTERM, SIGHUP };
    for (size_t i = 0; i < sizeof dfl / sizeof *dfl; i++) signal(dfl[i], SIG_DFL);
    /* An ignored SIGCHLD survives execve, and a program started with
     * it gets no exit status from its own children (Xvfb then thinks
     * its keymap compiler failed). */
    signal(SIGCHLD, SIG_DFL);
    become_user();
}

/* Start a program: its stderr comes through a pipe (read_started), and
 * DWIN_LAUNCH (the program's own pid) tells a wrapper such as linux-run
 * that it is the one started, to stay in front, so
 * that its status is the program's. */
static void launch(const char *name, const char *program, const char *arg1, const char *arg2)
{
    int pe[2];
    if (pipe2(pe, O_CLOEXEC) < 0) pe[0] = pe[1] = -1;
    pid_t p = fork();
    if (p < 0) {
        if (pe[0] >= 0) close(pe[0]), close(pe[1]);
        show_notice("'%s'을(를) 시작하지 못했습니다 (%s)", name, strerror(errno));
        return;
    }
    if (p == 0) {
        child_setup();
        if (pe[1] >= 0) dup2(pe[1], 2);             /* the copy keeps no close-on-exec */
        char me[16];
        snprintf(me, sizeof me, "%d", (int)getpid());
        setenv("DWIN_LAUNCH", me, 1);          /* its own pid: a wrapper knows it was the one started */
        if (arg1 && access(DSH, X_OK) == 0) execl(DSH, "sh", program, arg1, arg2, (char *)NULL);
        if (arg1) execl("/bin/sh", "sh", program, arg1, arg2, (char *)NULL);
        else execl(program, program, (char *)NULL);
        _exit(127);
    }
    if (pe[1] >= 0) close(pe[1]);
    if (pe[0] >= 0) fcntl(pe[0], F_SETFL, O_NONBLOCK);
    remember_start(p, name, pe[0]);
}

/* a file in the text editor (a click on a notice with a log) */
static void open_in_editor(const char *path)
{
    pid_t p = fork();
    if (p == 0) {
        child_setup();
        execl("/bin/dedit", "dedit", path, (char *)NULL);
        _exit(127);
    }
}

/* Running from the USB stick: init leaves /run/ditto/live-usb when the
 * root's disk carries the stick's boot record.  DWIN_LIVE_USB=1 or 0
 * says so instead (tests, and a person trying the installer's tile). */
static bool live_usb(void)
{
    const char *e = getenv("DWIN_LIVE_USB");
    if (e && *e) return *e == '1';
    return access("/run/ditto/live-usb", F_OK) == 0;
}

static void toggle_menu(void)
{
    if (!menu_open) commit_preedit();           /* the window gets what was typed */
    else { hangul_flush(&ime); query_preedit = 0; }
    menu_open = !menu_open;
    if (debug_fd >= 0) dprintf(debug_fd, "dwin: menu %s\n", menu_open ? "open" : "closed");
    if (menu_open) {
        query[0] = 0;
        query_preedit = 0;
        sel = 0;
        read_linux_apps();
        bool live = live_usb();
        for (int i = 0; i < NSTATIC + nlinux; i++)
            app_there[i] = access(app_at(i)->program, X_OK) == 0 && (!app_at(i)->live_only || live);
        if (debug_fd >= 0) {
            int shown[NAPPS], n = shown_apps(shown);
            dprintf(debug_fd, "dwin: tiles");
            for (int k = 0; k < n; k++) dprintf(debug_fd, "%s%s", k ? "|" : " ", app_at(shown[k])->name);
            dprintf(debug_fd, "\n");
        }
    }
    damage_add(launcher_extent());
    damage_add(start_rect());
}

/* Which shown app (its place among those shown) is at (x, y), or -1. */
static int tile_at(int x, int y)
{
    int shown[NAPPS], n = shown_apps(shown);
    for (int k = 0; k < n; k++)
        if (rect_has(tile_rect(k), x, y)) return k;
    return -1;
}

static void launch_shown(int k)
{
    int shown[NAPPS], n = shown_apps(shown);
    if (k < 0 || k >= n) return;
    const struct app *a = app_at(shown[k]);
    if (debug_fd >= 0) dprintf(debug_fd, "dwin: launch %s%s%s\n", a->program, a->arg2 ? " " : "", a->arg2 ? a->arg2 : "");
    launch(a->name, a->program, a->arg1, a->arg2);
    toggle_menu();
}

/* Keys the launcher takes for itself; true if it took this one. */
static bool launcher_key(uint32_t code)
{
    int shown[NAPPS], n = shown_apps(shown), old = sel;
    switch (code) {
    case KEY_ESC: toggle_menu(); return true;
    case KEY_ENTER: case KEY_KPENTER:
        commit_preedit();
        n = shown_apps(shown);
        if (n) launch_shown(sel < n ? sel : 0);
        return true;
    case KEY_LEFT: if (sel > 0) sel--; break;
    case KEY_RIGHT: if (sel + 1 < n) sel++; break;
    case KEY_UP: if (sel >= LP_COLS) sel -= LP_COLS; break;
    case KEY_DOWN: if (sel + LP_COLS < n) sel += LP_COLS; else if (n) sel = n - 1; break;
    case KEY_HOME: sel = 0; break;
    case KEY_END: sel = n ? n - 1 : 0; break;
    default: return false;
    }
    if (sel != old) damage_add(launcher_rect());
    return true;
}

static void button_down(uint32_t b)
{
    int x = px_, y = py_;
    if (debug_fd >= 0) dprintf(debug_fd, "dwin: button %u down at %d %d\n", b, x, y);
    if (menu_open && !rect_has(start_rect(), x, y)) {
        if (b != DW_BUTTON_LEFT) return;
        if (rect_has(power_rect(), x, y)) { end_because("시작 메뉴의 '창 시스템 끝내기'"); running = false; return; }
        int k = tile_at(x, y);
        if (k >= 0) launch_shown(k);
        else if (!rect_has(launcher_rect(), x, y)) toggle_menu();   /* a click outside closes it */
        return;
    }
    if (y >= H - BAR_H) {                       /* the task bar */
        if (b != DW_BUTTON_LEFT) return;
        if (rect_has(start_rect(), x, y)) { toggle_menu(); return; }
        if (notice[0] && notice_log[0] && rect_has(notice_rect(), x, y)) {
            if (debug_fd >= 0) dprintf(debug_fd, "dwin: opening %s\n", notice_log);
            open_in_editor(notice_log);
            notice[0] = 0;
            notice_log[0] = 0;
            damage_add(mkrect(0, H - BAR_H, W, BAR_H));
            return;
        }
        struct window *ws[MAX_TASKS];
        rect rs[MAX_TASKS];
        int n = task_buttons(ws, rs);
        for (int i = 0; i < n; i++) {
            if (!rect_has(rs[i], x, y)) continue;
            if (focused() == ws[i]) minimize(ws[i]);
            else raise_window(ws[i]);
            return;
        }
        return;
    }
    struct window *w = window_at(x, y);
    if (!w) return;
    raise_window(w);
    if (in_picture(w, x, y) && !(b == DW_BUTTON_LEFT && !(w->flags & DW_NORESIZE) && !w->maximized &&
                                 rect_has(grip_of(w), x, y))) {
        grab = w;
        send_mouse(w, DW_MOUSE_DOWN, b, 0);
        return;
    }
    if (b != DW_BUTTON_LEFT) return;
    for (int i = 0; i < NBUTTONS; i++) {
        if (i != B_CLOSE && (w->flags & DW_NORESIZE)) continue;
        if (rect_has(button_of(w, i), x, y)) {
            drag_mode = PRESSING;
            drag_win = w;
            press_button = i;
            return;
        }
    }
    if (!(w->flags & DW_NORESIZE) && !w->maximized &&
        (rect_has(grip_of(w), x, y) || x >= w->x + w->w || y >= w->y + w->h)) {
        drag_mode = RESIZING;
        drag_win = w;
        rubber = frame_of(w);
        damage_outline(rubber);
        return;
    }
    if (y < w->y) {                             /* the title bar */
        static struct timespec last;
        static struct window *last_w;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long ms = (now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000;
        last = now;
        if (last_w == w && ms < 400) {          /* double click */
            last_w = NULL;
            toggle_maximize(w);
            return;
        }
        last_w = w;
        if (w->maximized) return;
        drag_mode = MOVING;
        drag_win = w;
        drag_dx = x - w->x;
        drag_dy = y - w->y;
    }
}

static void button_up(uint32_t b)
{
    if (drag_mode == PRESSING && b == DW_BUTTON_LEFT) {
        struct window *w = drag_win;
        drag_mode = NONE;
        damage_window(w);
        if (rect_has(button_of(w, press_button), px_, py_)) {
            if (press_button == B_CLOSE) close_request(w);
            else if (press_button == B_MAX) toggle_maximize(w);
            else minimize(w);
        }
        return;
    }
    if (drag_mode == MOVING && b == DW_BUTTON_LEFT) { drag_mode = NONE; return; }
    if (drag_mode == RESIZING && b == DW_BUTTON_LEFT) {
        drag_mode = NONE;
        damage_outline(rubber);
        struct window *w = drag_win;
        int nw = rubber.w - 2 * BORDER, nh = rubber.h - TITLE_H - 2 * BORDER;
        place(w, w->x, w->y, nw, nh);
        return;
    }
    if (grab) {
        send_mouse(grab, DW_MOUSE_UP, b, 0);
        if (!buttons_held) grab = NULL;
    }
}

static void pointer_moved(void)
{
    if (drag_mode == MOVING) {
        struct window *w = drag_win;
        int nx = px_ - drag_dx, ny = py_ - drag_dy;
        if (ny < TITLE_H + BORDER) ny = TITLE_H + BORDER;           /* keep the title reachable */
        if (ny > H - BAR_H - 4) ny = H - BAR_H - 4;
        place(w, nx, ny, w->w, w->h);
        return;
    }
    if (drag_mode == RESIZING) {
        struct window *w = drag_win;
        rect f = frame_of(w);
        int ww = px_ - f.x + 1, hh = py_ - f.y + 1;
        if (ww < 120) ww = 120;
        if (hh < TITLE_H + 60) hh = TITLE_H + 60;
        damage_outline(rubber);
        rubber = mkrect(f.x, f.y, ww, hh);
        damage_outline(rubber);
        return;
    }
    if (drag_mode == PRESSING) return;
    if (menu_open) {
        int k = tile_at(px_, py_);
        if (k >= 0 && k != sel) {
            sel = k;
            damage_add(launcher_rect());
        }
    }
    struct window *t = focused();
    int hb = -1;
    if (t)
        for (int i = 0; i < NBUTTONS; i++)
            if (rect_has(button_of(t, i), px_, py_) && window_at(px_, py_) == t) hb = i;
    if (hb != hover_button) {
        hover_button = hb;
        if (t) damage_add(title_of(t));
    }
    if (grab) { send_mouse(grab, DW_MOUSE_MOVE, 0, 0); return; }
    struct window *w = window_at(px_, py_);
    if (w && !in_picture(w, px_, py_)) w = NULL;
    if (hover && hover != w) send_mouse(hover, DW_MOUSE_LEAVE, 0, 0);
    hover = w;
    if (w) send_mouse(w, DW_MOUSE_MOVE, 0, 0);
}

static void mouse_packet(const uint8_t *p)
{
    /* Acceleration is the mouse's 2:1 scaling, asked for at open: the kernel
     * leaves a tablet's movements alone, so its pointer stays under the
     * host's. */
    int dx = (int8_t)p[1], dy = -(int8_t)p[2];
    int dz = (int8_t)(uint8_t)(p[3] << 4) >> 4;
    note_input();
    /* Settings: the speed (5 is as the mouse moves; half when the screen
     * is drawn twice as big), the wheel's direction and the buttons. */
    if (cfg.speed != 5 || scale != 1) {
        static int fx, fy;                      /* what is left over, in tenths */
        fx += dx * cfg.speed * 2 / scale;
        fy += dy * cfg.speed * 2 / scale;
        dx = fx / 10;
        dy = fy / 10;
        fx -= dx * 10;
        fy -= dy * 10;
    }
    if (cfg.natural) dz = -dz;
    mouse_dx = dx;
    mouse_dy = dy;
    struct window *lk = game_window(DW_PTR_LOCK), *cf = lk ? NULL : game_window(DW_PTR_CONFINE);
    int ox = px_, oy = py_;
    if (lk) {                                   /* the pointer stays; the game gets the movement */
        if (dx || dy) send_mouse(grab ? grab : lk, DW_MOUSE_MOVE, 0, 0);
    } else if (cf) {                            /* inside the rectangle the game keeps it in */
        rect c = rect_and(mkrect(cf->x + cf->confine.x, cf->y + cf->confine.y, cf->confine.w, cf->confine.h),
                          mkrect(cf->x, cf->y, cf->w, cf->h));
        int nx = px_ + dx, ny = py_ + dy;
        if (!rect_empty(c)) {
            if (nx < c.x) nx = c.x;
            if (ny < c.y) ny = c.y;
            if (nx > c.x + c.w - 1) nx = c.x + c.w - 1;
            if (ny > c.y + c.h - 1) ny = c.y + c.h - 1;
        }
        move_pointer(nx, ny);
        if (px_ != ox || py_ != oy || dx || dy) pointer_moved();
    } else {
        move_pointer(px_ + dx, py_ + dy);
        if (px_ != ox || py_ != oy) pointer_moved();
    }
    mouse_dx = mouse_dy = 0;
    uint32_t now = p[0] & 7, was = buttons_held;
    if (cfg.left_handed) now = (now & 4) | (now & 1) << 1 | (now & 2) >> 1;
    for (uint32_t b = 1; b <= 4; b <<= 1) {
        if ((now & b) && !(was & b)) { buttons_held |= b; button_down(b); }
        else if (!(now & b) && (was & b)) { buttons_held &= ~b; button_up(b); }
    }
    if (debug_fd >= 0) dprintf(debug_fd, "dwin: pointer %d %d\n", px_, py_);
    if (dz) {
        struct window *w = grab ? grab : window_at(px_, py_);
        if (w && in_picture(w, px_, py_)) {
            send_mouse(w, DW_MOUSE_WHEEL, 0, -dz);
            if (stats_fd >= 0 && !wheel_t0) { wheel_t0 = mono_ns(); wheel_win = w->id; wheel_drawn = false; }
        }
    }
}

static void read_mouse(void)
{
    uint8_t b[64];
    ssize_t n = read(mouse_fd, b, sizeof b);
    for (ssize_t i = 0; i < n; i++) {
        if (mlen == 0 && !(b[i] & 0x08)) continue;          /* resync */
        mbuf[mlen++] = b[i];
        if (mlen == 4) { mouse_packet(mbuf); mlen = 0; }
    }
}

/* ---- requests from programs ---- */

static int next_x = 60, next_y = 60;

static bool map_picture(struct window *w, int fd, int pw, int ph)
{
    if (pw <= 0 || ph <= 0 || pw > 4096 || ph > 4096) return false;
    size_t len = (size_t)pw * ph * 4;
    struct stat st;
    if (fstat(fd, &st) < 0 || (size_t)st.st_size < len) return false;
    void *m = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) return false;
    unmap_window(w);
    w->map = m;
    w->map_len = len;
    w->pic = (surface){ m, pw, ph, pw };
    return true;
}

static struct window *find_window(struct client *c, uint32_t id)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {
        struct window *w = deck_entry(pos, struct window, node);
        if (w->c == c && w->id == id) return w;
    }
    return NULL;
}

/* a coordinate from a program, kept where adding it to another can't overflow */
#define SANE(v) ((v) < -65536 ? -65536 : (v) > 65536 ? 65536 : (int)(v))

static void request(struct client *c, const void *buf, size_t n, int fd)
{
    const struct dw_head *h = buf;
    struct window *w = find_window(c, h->id);
    switch (h->type) {
    case DW_CREATE: {
        const struct dw_create *m = buf;
        if (n < sizeof *m || fd < 0 || w || deck_count(&windows) >= 64) break;
        w = calloc(1, sizeof *w);
        if (!w) break;
        if (!map_picture(w, fd, (int)m->w, (int)m->h)) { free(w); break; }
        w->c = c;
        w->id = h->id;
        w->flags = m->flags;
        memcpy(w->title, m->title, sizeof w->title);
        w->title[sizeof w->title - 1] = 0;
        w->w = (int)m->w;
        w->h = (int)m->h;
        if (m->flags & DW_CENTER) {
            w->x = (W - w->w) / 2;
            w->y = (H - BAR_H - w->h) / 2 + TITLE_H / 2;
        } else if (m->x >= 0 && m->y >= 0) {
            w->x = m->x;
            w->y = m->y;
        } else {
            w->x = next_x;
            w->y = next_y;
            next_x += 32;
            next_y += 28;
            if (next_x + w->w > W || next_y + w->h > H - BAR_H) { next_x = 60; next_y = 60; }
            /* A window wider or taller than what is left of the screen
             * moves in so that all of it shows, as far as it fits. */
            if (w->x + w->w + BORDER > W) w->x = W - w->w - BORDER;
            if (w->x < BORDER) w->x = BORDER;
            if (w->y + w->h + BORDER > H - BAR_H) w->y = H - BAR_H - w->h - BORDER;
        }
        if (w->y < TITLE_H + BORDER) w->y = TITLE_H + BORDER;
        if (debug_fd >= 0) dprintf(debug_fd, "dwin: window %u at %d %d %dx%d %s\n", w->id, w->x, w->y, w->w, w->h, w->title);
        struct window *before = focused();
        deck_node_init(&w->node);
        deck_push_back(&windows, &w->node);
        raise_window(w);
        /* The first window on an empty desk is already on top, so raising it
           sends nothing: tell it that it has the keyboard. */
        if (!before) send_focus(w, true);
        started_window(c, w);
        break;
    }
    case DW_BUFFER: {
        const struct dw_buffer *m = buf;
        if (n < sizeof *m || fd < 0 || !w) break;
        if (map_picture(w, fd, (int)m->w, (int)m->h)) damage_window(w);
        break;
    }
    case DW_DAMAGE: {
        const struct dw_damage *m = buf;
        if (n < sizeof *m || !w || w->minimized) break;
        rect r = rect_and(mkrect(SANE(m->x), SANE(m->y), SANE(m->w), SANE(m->h)), mkrect(0, 0, w->w, w->h));
        r.x += w->x;
        r.y += w->y;
        damage_add(r);
        if (key_t0 && w->id == key_win) key_drawn = true;
        if (wheel_t0 && w->id == wheel_win) wheel_drawn = true;
        if (stats_fd >= 0 && !dmg_t0) dmg_t0 = mono_ns();
        break;
    }
    case DW_TITLE: {
        const struct dw_title *m = buf;
        if (n < sizeof *m || !w) break;
        memcpy(w->title, m->title, sizeof w->title);
        w->title[sizeof w->title - 1] = 0;
        damage_add(title_of(w));
        damage_add(mkrect(0, H - BAR_H, W, BAR_H));
        break;
    }
    case DW_POINTER: {
        const struct dw_pointer *m = buf;
        if (n < sizeof *m || !w) break;
        w->ptr_mode = m->mode;
        w->confine = mkrect(SANE(m->x), SANE(m->y), SANE(m->w), SANE(m->h));
        damage_add(pointer_rect());
        break;
    }
    case DW_WARP: {
        const struct dw_warp *m = buf;
        if (n < sizeof *m || !w || w != focused()) break;
        move_pointer(w->x + SANE(m->x), w->y + SANE(m->y));
        break;
    }
    case DW_CURSOR: {
        const struct dw_cursor *m = buf;
        if (n < sizeof *m || !w) break;
        w->cursor = m->shape;
        break;
    }
    case DW_DESTROY:
        if (w) {
            if (grab == w) grab = NULL;
            if (hover == w) hover = NULL;
            if (drag_win == w) drag_mode = NONE;
            destroy_window(w);
        }
        break;
    }
    if (fd >= 0) close(fd);                     /* mapped (or refused): the file is not needed */
}


/* ---- when dwin ends, and when a program breaks the rules ----
 *
 * dwin must outlive any one program: a client that sends garbage, goes
 * away in the middle, never reads, or cuts its picture's file short
 * under dwin (reading it then faults with SIGBUS: the picture is
 * replaced by zeros and the program is dropped).  When dwin itself ends,
 * it says why on the console and in its log (/var/log/dwin.log, or
 * /tmp/dwin.log where /var/log can't be written): the menu, the keys, a
 * signal and who sent it, or a crash and where. */
static char end_reason[256];
static volatile sig_atomic_t end_signal, end_sender;
static volatile sig_atomic_t bus_broken;   /* a client's picture shrank under it */

static const char *log_path(void) { return access("/var/log", W_OK) == 0 ? "/var/log/dwin.log" : "/tmp/dwin.log"; }

/* a line in the log, with the time: safe in a signal handler but for the time's formatting */
static void log_line(const char *s)
{
    int fd = open(log_path(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOCTTY, 0644);
    if (fd < 0) return;
    char b[512];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    size_t n = strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S ", &tm);
    int k = snprintf(b + n, sizeof b - n, "[%d] %s\n", (int)getpid(), s);
    if (k > 0) n += (size_t)k < sizeof b - n ? (size_t)k : sizeof b - n - 1;
    if (write(fd, b, n) < 0) { /* nowhere left to say it */ }
    close(fd);
}

static void end_because(const char *fmt, ...)
{
    if (end_reason[0]) return;              /* the first reason is the one */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(end_reason, sizeof end_reason, fmt, ap);
    va_end(ap);
}

/* the last word, after restore(): the console can show text again */
static void say_end(void)
{
    if (!end_reason[0] && end_signal) {
        char who[64] = "";
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/comm", (int)end_sender);
        FILE *f = end_sender > 0 ? fopen(path, "r") : NULL;
        if (f) {
            if (fgets(who, sizeof who, f)) who[strcspn(who, "\n")] = 0;
            fclose(f);
        }
        end_because("시그널 %d(%s)을 받음, 보낸 프로세스 %d%s%s%s", (int)end_signal, strsignal((int)end_signal),
                    (int)end_sender, *who ? " (" : "", who, *who ? ")" : "");
    }
    if (!end_reason[0]) end_because("끝냄");
    fprintf(stderr, "dwin: 끝났습니다: %s (기록: %s)\n", end_reason, log_path());
    char l[300];
    snprintf(l, sizeof l, "dwin ended: %s", end_reason);
    log_line(l);
}

/* A fault in dwin itself: where, on the console and in the log; the
 * screen goes back to text; then the signal's own end (a core, if any). */
static void restore(void);
static void on_crash(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    char b[200];
    int n = snprintf(b, sizeof b, "dwin: 멈췄습니다: 시그널 %d(%s), 주소 %p\n", sig, strsignal(sig), si ? si->si_addr : NULL);
    restore();
    if (n > 0 && write(2, b, (size_t)n) < 0) { /* nothing to be done */ }
    snprintf(b, sizeof b, "dwin crashed: signal %d (%s), address %p", sig, strsignal(sig), si ? si->si_addr : NULL);
    log_line(b);
    signal(sig, SIG_DFL);
    raise(sig);
}

/* SIGBUS reading a picture whose file a program made shorter than the
 * picture: zeros in its place, the program dropped in the main loop */
static void on_bus(int sig, siginfo_t *si, void *uc)
{
    uintptr_t a = (uintptr_t)si->si_addr;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {
        struct window *w = deck_entry(pos, struct window, node);
        if (w->map && a >= (uintptr_t)w->map && a - (uintptr_t)w->map < w->map_len) {
            if (mmap(w->map, w->map_len, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) break;
            w->broken = true;
            bus_broken = 1;
            return;
        }
    }
    on_crash(sig, si, uc);
}

static void drop_broken(void)
{
    bus_broken = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &windows) {
        struct window *w = deck_entry(pos, struct window, node);
        if (!w->broken) continue;
        char l[200];
        snprintf(l, sizeof l, "dropped a program: the file of its window '%s' became shorter than its picture", w->title);
        log_line(l);
        if (debug_fd >= 0) dprintf(debug_fd, "dwin: %s\n", l);
        struct client *c = w->c;
        if (grab && grab->c == c) grab = NULL;
        if (hover && hover->c == c) hover = NULL;
        if (drag_mode != NONE && drag_win && drag_win->c == c) drag_mode = NONE;
        drop_client(c);
        drop_broken();                      /* the list changed under us: start again */
        return;
    }
}

static void catch_signals(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    int fatal[] = { SIGSEGV, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof fatal / sizeof *fatal; i++) sigaction(fatal[i], &sa, NULL);
    sa.sa_sigaction = on_bus;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGBUS, &sa, NULL);
    /* the kernel's last resort for memory picks dwin last, where it can */
    int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (write(fd, "-1000", 5) < 0) { /* not everywhere */ }
        close(fd);
    }
}
static void read_client(struct client *c)
{
    for (int k = 0; k < 64; k++) {
        union { struct dw_create c; struct dw_damage d; struct dw_title t; char raw[256]; } buf;
        union { struct cmsghdr h; char b[CMSG_SPACE(4 * sizeof(int))]; } u;
        struct iovec iov = { &buf, sizeof buf };
        struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
        ssize_t n = recvmsg(c->fd, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n <= 0) {
            if (grab && grab->c == c) grab = NULL;
            if (hover && hover->c == c) hover = NULL;
            if (drag_mode != NONE && drag_win && drag_win->c == c) drag_mode = NONE;
            drop_client(c);
            return;
        }
        int fd = -1;
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
            if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
            int nfd = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < nfd; i++) {
                int f;
                memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
                if (fd < 0) fd = f;
                else close(f);
            }
        }
        if ((size_t)n >= sizeof(struct dw_head)) request(c, &buf, (size_t)n, fd);
        else if (fd >= 0) close(fd);
    }
}

static void accept_client(void)
{
    int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0) return;
    struct client *c = calloc(1, sizeof *c);
    if (!c) { close(fd); return; }
    c->fd = fd;
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0) c->pid = cr.pid;
    c->since = mono_ns();
    deck_node_init(&c->node);
    deck_push_back(&clients, &c->node);
    struct dw_ev_hello h = { { DW_EV_HELLO, 0 }, (uint32_t)W, (uint32_t)H };
    send_to(c, &h, sizeof h);
}

/* ---- the clock ---- */

static void update_clock(void)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char s[32];
    int h12 = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
    char sec[8] = "";
    if (cfg.seconds) snprintf(sec, sizeof sec, ":%02d", tm.tm_sec % 60);
    if (cfg.h24) snprintf(s, sizeof s, "%d:%02d%s", tm.tm_hour, tm.tm_min, sec);
    else snprintf(s, sizeof s, "%s %d:%02d%s", tm.tm_hour < 12 ? "오전" : "오후", h12, tm.tm_min, sec);
    /* the night light in the evening: on from 7 pm to 7 am */
    bool evening = tm.tm_hour >= 19 || tm.tm_hour < 7;
    if (cfg.night == 2 && evening != tint_on) set_tint(evening);
    if (strcmp(s, clock_text)) {
        strcpy(clock_text, s);
        damage_add(mkrect(W - 200, H - BAR_H, 200, BAR_H));
    }
}

/* ---- start and stop ---- */

/* The pointer takes the shape the window under it asked for (DW_CURSOR),
 * over its picture only; the arrow anywhere else and while dragging. */
static void update_shape(void)
{
    struct window *w = window_at(px_, py_);
    uint32_t want = DW_CURSOR_ARROW;
    if (w && drag_mode == NONE && in_picture(w, px_, py_) && w->cursor < sizeof shapes / sizeof shapes[0] &&
        !(menu_open && rect_has(launcher_extent(), px_, py_)))
        want = w->cursor;
    if (want == shape_now) return;
    damage_add(pointer_rect());
    shape_now = want;
    damage_add(pointer_rect());
}

static void restore(void)
{
    if (tty_fd >= 0) {
        ioctl(tty_fd, KDSKBMODE, saved_kbmode == K_MEDIUMRAW ? K_UNICODE : saved_kbmode);
        ioctl(tty_fd, KDSETMODE, KD_TEXT);
        if (tty_saved_ok) tcsetattr(tty_fd, TCSANOW, &tty_saved);
    }
    if (listen_fd >= 0) unlink(getenv("DWIN_SOCKET"));
}

static void on_quit(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    end_signal = sig;
    end_sender = si ? si->si_pid : 0;
    running = false;
}

static void die(const char *what)
{
    end_because("%s: %s", what, strerror(errno));
    restore();
    say_end();
    exit(1);
}

/* Take the screen, in the mode Settings asks for (want_w x want_h, 0 for
 * the one there is) and at the scale it asks for.  Again when either
 * changes: the old mapping goes, windows stay where they fit. */
static void open_screen(int want_w, int want_h, int want_scale)
{
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) die("/dev/fb0 (그래픽 화면이 없습니다)");
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) < 0) die("/dev/fb0");
    if (want_w > 0 && want_h > 0 && ((int)v.xres != want_w || (int)v.yres != want_h)) {
        struct fb_var_screeninfo nv = v;
        nv.xres = nv.xres_virtual = (uint32_t)want_w;
        nv.yres = nv.yres_virtual = (uint32_t)want_h;
        if (ioctl(fd, FBIOPUT_VSCREENINFO, &nv) < 0)
            fprintf(stderr, "dwin: 화면을 %dx%d로 바꾸지 못했습니다\n", want_w, want_h);
        ioctl(fd, FBIOGET_VSCREENINFO, &v);
    }
    if (ioctl(fd, FBIOGET_FSCREENINFO, &x) < 0) die("/dev/fb0");
    if (fb) munmap(fb, fb_len);
    if (v.bits_per_pixel != 32 && v.bits_per_pixel != 24 && v.bits_per_pixel != 16) {
        errno = ENOTSUP;
        die("16, 24, 32비트 화면만 됩니다");
    }
    FW = (int)v.xres;
    FH = (int)v.yres;
    /* Twice as big only where half the screen is still room enough. */
    scale = want_scale == 2 && FW >= 1920 && FH >= 1080 ? 2 : 1;
    W = FW / scale;
    H = FH / scale;
    fb_line = (int)x.line_length;
    fb_bpp = (int)v.bits_per_pixel / 8;
    fb_stride = fb_line / 4;
    fb_r = v.red;
    fb_g = v.green;
    fb_b = v.blue;
    if (fb_r.length == 0 || fb_r.length > 8) fb_r = (struct fb_bitfield){ .offset = 16, .length = 8 };
    if (fb_g.length == 0 || fb_g.length > 8) fb_g = (struct fb_bitfield){ .offset = 8, .length = 8 };
    if (fb_b.length == 0 || fb_b.length > 8) fb_b = (struct fb_bitfield){ .offset = 0, .length = 8 };
    fb_native = fb_bpp == 4 && fb_r.offset == 16 && fb_g.offset == 8 && fb_b.offset == 0 &&
                fb_r.length == 8 && fb_g.length == 8 && fb_b.length == 8;
    fb_len = x.smem_len;
    fb = mmap(NULL, fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fb == MAP_FAILED) die("mmap /dev/fb0");
    fb_bytes = (uint8_t *)fb;
    /* The mapping keeps the device open; when dwin ends in any way the
     * kernel gives the screen back to the text console. */
    close(fd);
    free(back.px);
    back = (surface){ calloc((size_t)W * H, 4), W, H, W };
    if (!back.px) die("메모리");
    fb_direct = fb_native && scale == 1 && !tint_on;
}

static void open_input(void)
{
    tty_fd = open("/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
    if (tty_fd < 0) die("/dev/tty1");
    if (tcgetattr(tty_fd, &tty_saved) == 0) tty_saved_ok = true;
    ioctl(tty_fd, KDGKBMODE, &saved_kbmode);
    struct termios t = tty_saved;
    cfmakeraw(&t);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(tty_fd, TCSAFLUSH, &t);
    if (ioctl(tty_fd, KDSKBMODE, K_MEDIUMRAW) < 0) die("KDSKBMODE");
    if (ioctl(tty_fd, KDSETMODE, KD_GRAPHICS) < 0) die("KDSETMODE");

    mouse_fd = open("/dev/input/mice", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (mouse_fd >= 0) {
        /* the IntelliMouse knock and its id (the wheel), then 2:1 scaling */
        static const uint8_t knock[] = { 0xF3, 200, 0xF3, 100, 0xF3, 80, 0xF2, 0xE7 };
        uint8_t ack[16];
        if (write(mouse_fd, knock, sizeof knock) == (ssize_t)sizeof knock) {
            ssize_t n = read(mouse_fd, ack, sizeof ack);
            if (n < 8 || ack[7] != 3) {
                fprintf(stderr, "dwin: 휠 마우스가 아닙니다\n");
            }
        }
    } else {
        fprintf(stderr, "dwin: 마우스가 없습니다 (키보드만 씁니다)\n");
    }
}

static void open_socket(void)
{
    const char *path = getenv("DWIN_SOCKET");
    if (!path || !*path) setenv("DWIN_SOCKET", DWIN_SOCKET, 1);
    path = getenv("DWIN_SOCKET");
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listen_fd < 0) die("socket");
    /* Another dwin still answering means the screen is taken. */
    int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof a) == 0) {
        fprintf(stderr, "dwin: 이미 실행 중입니다 (%s)\n", path);
        exit(1);
    }
    if (probe >= 0) close(probe);
    unlink(path);
    if (bind(listen_fd, (struct sockaddr *)&a, sizeof a) < 0) die(path);
    chmod(path, 0666);                  /* the apps run as the desktop's user */
    if (listen(listen_fd, 16) < 0) die("listen");
}

int main(int argc, char **argv)
{
    const char *start[8];
    int nstart = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-e") && i + 1 < argc && nstart < 8) start[nstart++] = argv[++i];
        else if (!strcmp(argv[i], "--apps")) {
            /* The launcher's list, as text: what each tile runs. */
            if (system("sh /lib/ditto/linux-disk >/dev/null 2>&1")) {}
            read_linux_apps();
            for (int k = 0; k < NSTATIC + nlinux; k++) {
                const struct app *a = app_at(k);
                if (access(a->program, X_OK)) continue;
                const char *kind = !a->arg2 ? "" : strstr(a->arg1, "terminal") ? "터미널: " : "창: ";
                printf("%s\t%s%s%s\n", a->name, kind, a->arg2 ? a->arg2 : a->program,
                       a->arg2 && !strncmp(a->arg1, "arch-", 5) ? " (아치)" : "");
            }
            return 0;
        }
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("사용법: dwin [-e 프로그램]... | dwin --apps\n"
                   "Ditto 그래픽 창 시스템을 켭니다. -e로 준 프로그램을 처음에 띄웁니다.\n"
                   "--apps: 시작 메뉴에 뜨는 앱과 각각 실행하는 것을 보여 줍니다.\n"
                   "끝내기: 시작 메뉴의 '창 시스템 끝내기' 또는 Ctrl+Alt+Backspace\n");
            return 0;
        } else {
            fprintf(stderr, "사용법: dwin [-e 프로그램]...\n");
            return 2;
        }
    }
    /* The Linux programs' files, for the launcher's tiles of installed
     * programs: mounted in the background, quietly (linux-disk). */
    if (access("/lib/ditto/linux-disk", R_OK) == 0 && fork() == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        execl("/bin/sh", "sh", "/lib/ditto/linux-disk", (char *)NULL);
        _exit(127);
    }
    if (!font_load(FONT_PATH)) {
        fprintf(stderr, "dwin: %s를 읽을 수 없습니다\n", FONT_PATH);
        return 1;
    }
    open_socket();
    {
        /* the mode and scale Settings asks for, before anything is drawn */
        char v[64];
        int mw = 0, mh = 0;
        st_get("display.resolution", v, sizeof v);
        if (sscanf(v, "%dx%d", &mw, &mh) != 2) mw = mh = 0;
        st_get("display.scale", v, sizeof v);
        open_screen(mw, mh, !strcmp(v, "200") ? 2 : 1);
    }
    open_input();
    signal(SIGPIPE, SIG_IGN);
    {
        struct sigaction sa = { 0 };
        sa.sa_sigaction = on_quit;
        sa.sa_flags = SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
    }
    catch_signals();
    signal(SIGCHLD, on_child);                  /* reaped in the loop: reap_children */

    if (getenv("DWIN_DEBUG")) debug_fd = open(getenv("DWIN_DEBUG"), O_WRONLY | O_CLOEXEC | O_NOCTTY);
    if (getenv("DWIN_STATS")) stats_fd = open(getenv("DWIN_STATS"), O_WRONLY | O_APPEND | O_CLOEXEC | O_NOCTTY);
    verify_fast = stats_fd >= 0 && getenv("DWIN_VERIFY");
    if (stats_fd >= 0) signal(SIGUSR1, on_usr1);
    apply_settings(true);
    make_wallpaper();
    last_input_ns = mono_ns();
    px_ = W / 2;
    py_ = H / 2;
    update_clock();
    damage_add(mkrect(0, 0, W, H));
    flush_screen();
    for (int i = 0; i < nstart; i++) launch(strrchr(start[i], '/') ? strrchr(start[i], '/') + 1 : start[i], start[i], NULL, NULL);

    int poll_errors = 0;
    while (running) {
        struct pollfd p[3 + 64 + 16];
        struct client *cs[64];
        int n = 0;
        p[n++] = (struct pollfd){ tty_fd, POLLIN, 0 };
        p[n++] = (struct pollfd){ mouse_fd, POLLIN, 0 };
        p[n++] = (struct pollfd){ listen_fd, POLLIN, 0 };
        struct deck_node *pos, *tmp;
        int nc = 0;
        deck_for_each(pos, tmp, &clients) {
            if (nc == 64) break;
            cs[nc] = deck_entry(pos, struct client, node);
            p[n++] = (struct pollfd){ cs[nc]->fd, POLLIN, 0 };
            nc++;
        }
        struct started *ss[16];
        int nss = 0, ss0 = n;
        for (int i = 0; i < (int)(sizeof started / sizeof started[0]) && nss < 16; i++)
            if (started[i].pid && started[i].err >= 0) {
                ss[nss++] = &started[i];
                p[n++] = (struct pollfd){ started[i].err, POLLIN, 0 };
            }
        bool starting = started_pending() > 0;
        int r = poll(p, (nfds_t)n, starting ? 400 : 1000);
        if (r < 0 && errno != EINTR) {
            char l[120];
            snprintf(l, sizeof l, "poll failed: %s", strerror(errno));
            if (++poll_errors == 1 || poll_errors % 100 == 0) log_line(l);
            if (poll_errors >= 600) {               /* a minute of nothing but failures */
                end_because("poll이 계속 실패함: %s", strerror(errno));
                break;
            }
            usleep(100000);
            continue;
        }
        poll_errors = 0;
        if (p[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            log_line("the mouse went away; keyboard only");
            close(mouse_fd);
            mouse_fd = -1;
        }
        if (r > 0) {
            if (p[0].revents & POLLIN) {
                uint8_t b[64];
                ssize_t k = read(tty_fd, b, sizeof b);
                for (ssize_t i = 0; i < k; i++) key(b[i]);
            }
            if (p[1].revents & POLLIN) read_mouse();
            if (p[2].revents & POLLIN) accept_client();
            for (int i = 0; i < nc; i++)
                if (p[3 + i].revents) read_client(cs[i]);
            for (int i = 0; i < nss; i++)
                if (p[ss0 + i].revents && ss[i]->err >= 0) read_started(ss[i]);
        }
        if (bus_broken) drop_broken();
        if (starting) damage_add(mkrect(0, H - BAR_H, W, BAR_H));   /* the dots of "시작 중..." */
        reap_children();
        check_settings();
        update_clock();
        update_shape();
        if (blanked) ndamage = 0;              /* dark until the next key or move */
        else flush_screen();
        if (report_asked) { report_asked = 0; stats_dump(); }
    }
    restore();
    say_end();
    /* Tell the programs: their connection ends with us. */
    return 0;
}
