/*
 * window-dwin.c: hanlang's window part for Ditto, on dwin.
 *
 * Upstream's runtime/window.c draws hanlang windows ("창 640과 480을 열다.")
 * with X11 and Xft.  This file gives the same functions on Ditto's own
 * window system: the program draws into a canvas of its own, and
 * "다시그리다" or "보여주다" copies it into a dwin window.  Keys come by
 * Linux key code and get the names window.c gives them; mouse, resizing,
 * closing and the HAN_SCREENSHOT / HAN_FRAMES test mode work the same.
 *
 * Built by ports/hanlang/build.sh into runtime-window.s, together with
 * Ditto's window library and drawing code (user/win/dwin.c and gfx.c),
 * so a window program needs nothing else at link time.
 *
 * Differences from X11: text is Ditto's 16-pixel font, and "마우스를
 * 가두다" hides nothing and cannot hold the pointer inside the window
 * (dwin has no pointer grab); it reports how far the pointer moved
 * between events, which is what games use it for.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.c"
#include "gfx.c"

#include <stdio.h>

__attribute__((noreturn)) void __han_fail_msg(long line, const char *msg);
void *__han_lnew(long cap);
void __han_lpush(void *list, long v);
char *__han_strdup(const char *s);
void *__han_vnew(long dim, long x, long y, long z);

static int opened;                  /* 창을 열었나 */
static surface cv;                  /* the canvas the program draws on */
static uint32_t cur;                /* the colour */
static dw_window *win;
static int connected, font_ok;
static int closed, frames, resizable, newW, newH;
#define KEYMAX 64
static const char *keyq[KEYMAX];
static char keybuf[KEYMAX][4];
static int nkeys;
#define HELDMAX 32
static char held[HELDMAX][12];
static int nheld;
static int mousex, mousey, mousedown;
static int wantgrab, lastx, lasty, havelast;
static long reldx, reldy;

static void werr(long line, const char *msg)
{
    fflush(stdout);
    __han_fail_msg(line, msg);
}
static void need(long line)
{
    if (!opened) werr(line, "창을 먼저 열어야 함 (예: 창 640과 480을 열다.)");
}
static const char *shot_path(void)
{
    const char *sp = getenv("HAN_SCREENSHOT");
    return sp && *sp ? sp : NULL;
}

static const struct { const char *n; unsigned c; } NAMES[] = {
    {"검정", 0x000000}, {"하양", 0xFFFFFF}, {"흰색", 0xFFFFFF}, {"검은색", 0x000000},
    {"빨강", 0xE53935}, {"주황", 0xFB8C00}, {"노랑", 0xFDD835}, {"초록", 0x43A047},
    {"파랑", 0x1E88E5}, {"남색", 0x3949AB}, {"보라", 0x8E24AA}, {"분홍", 0xF06292},
    {"갈색", 0x6D4C41}, {"회색", 0x9E9E9E}, {"연회색", 0xE0E0E0}, {"하늘", 0x4FC3F7},
};

static int new_canvas(int w, int h, long line)
{
    uint32_t *px = malloc((size_t)w * h * 4);
    if (!px) werr(line, "도화지를 만들 메모리가 모자람");
    for (long i = 0; i < (long)w * h; i++) px[i] = 0xFFFFFF;
    if (cv.px) {
        int cw = cv.w < w ? cv.w : w, ch = cv.h < h ? cv.h : h;
        for (int y = 0; y < ch; y++) memcpy(px + (long)y * w, cv.px + (long)y * cv.stride, (size_t)cw * 4);
        free(cv.px);
    }
    cv = (surface){ px, w, h, w };
    return 0;
}

/* 창 가로와 세로를 [늘어나게] 열다. */
void __han_wopen(long w, long h, long line, long flag)
{
    if (w < 1 || h < 1 || w > 8000 || h > 8000) werr(line, "창 크기는 1~8000 이어야 함");
    if (opened) werr(line, "창은 하나만 열 수 있음 (보여주다 로 닫은 뒤 다시 열기)");
    closed = frames = nkeys = nheld = 0;
    mousex = mousey = mousedown = 0;
    wantgrab = havelast = 0;
    reldx = reldy = 0;
    resizable = flag != 0;
    if (!shot_path() && !connected) {
        if (dw_connect() < 0) werr(line, "창을 띄울 화면이 없음 (Ditto 의 창 시스템이 안 떠 있음 — startx 로 띄우기)");
        connected = 1;
    }
    if (!font_ok) font_ok = font_load(FONT_PATH);
    new_canvas((int)w, (int)h, line);
    newW = (int)w; newH = (int)h;
    cur = 0x000000;
    opened = 1;
}

void __han_wcolor(const char *name, long line)
{
    need(line);
    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++)
        if (strcmp(name, NAMES[i].n) == 0) { cur = NAMES[i].c; return; }
    if (name[0] == '#' && strlen(name) == 7) {
        char *end;
        unsigned long v = strtoul(name + 1, &end, 16);
        if (*end == 0) { cur = (uint32_t)v; return; }
    }
    char m[300];
    snprintf(m, sizeof m, "'%s' 는 모르는 색 (검정 하양 빨강 주황 노랑 초록 파랑 남색 보라 분홍 갈색 회색 연회색 하늘, 또는 \"#ff8800\")", name);
    werr(line, m);
}

static int clampi(long v, long lo, long hi) { return (int)(v < lo ? lo : v > hi ? hi : v); }

void __han_wrect(long x, long y, long w, long h, long line)
{
    need(line);
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    int x0 = clampi(x, 0, cv.w), y0 = clampi(y, 0, cv.h);
    int x1 = clampi(x + w, 0, cv.w), y1 = clampi(y + h, 0, cv.h);
    fill(&cv, mkrect(x0, y0, x1 - x0, y1 - y0), cur);
}

static void plot(long x, long y)
{
    if (x >= 0 && y >= 0 && x < cv.w && y < cv.h) cv.px[y * cv.stride + x] = cur;
}

void __han_wline(long x1, long y1, long x2, long y2, long line)
{
    need(line);
    /* Bresenham, with X11's ends (both drawn). */
    long dx = x2 > x1 ? x2 - x1 : x1 - x2, dy = y2 > y1 ? y1 - y2 : y2 - y1;
    long sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1, err = dx + dy;
    if (dx > 100000 || -dy > 100000) return;
    for (;;) {
        plot(x1, y1);
        if (x1 == x2 && y1 == y2) break;
        long e2 = 2 * err;
        if (e2 >= dy) { err += dy; x1 += sx; }
        if (e2 <= dx) { err += dx; y1 += sy; }
    }
}

void __han_wpoint(long x, long y, long line)
{
    need(line);
    plot(x, y);
}

/* A filled triangle: each row from its left edge to its right. */
void __han_wtri(long x1, long y1, long x2, long y2, long x3, long y3)
{
    need(0);
    long ys[3] = { y1, y2, y3 }, xs[3] = { x1, x2, x3 };
    long ymin = ys[0], ymax = ys[0];
    for (int i = 1; i < 3; i++) { if (ys[i] < ymin) ymin = ys[i]; if (ys[i] > ymax) ymax = ys[i]; }
    if (ymin < 0) ymin = 0;
    if (ymax > cv.h - 1) ymax = cv.h - 1;
    for (long y = ymin; y <= ymax; y++) {
        double lo = 1e18, hi = -1e18;
        double yc = (double)y + 0.5;
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3;
            double ya = (double)ys[i], yb = (double)ys[j];
            if (ya == yb) {
                if (ys[i] == y) {
                    if (xs[i] < lo) lo = (double)xs[i];
                    if (xs[i] > hi) hi = (double)xs[i];
                    if (xs[j] < lo) lo = (double)xs[j];
                    if (xs[j] > hi) hi = (double)xs[j];
                }
                continue;
            }
            if ((yc < ya && yc < yb) || (yc > ya && yc > yb)) continue;
            double x = (double)xs[i] + ((double)xs[j] - xs[i]) * (yc - ya) / (yb - ya);
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (lo > hi) continue;
        long a = (long)(lo + 0.5), b = (long)(hi + 0.5);
        if (a < 0) a = 0;
        if (b > cv.w) b = cv.w;
        for (long x = a; x < b; x++) cv.px[y * cv.stride + x] = cur;
    }
}

/* 격자를 그림으로그리다: 칸마다 0xRRGGBB 인 격자를 (0, 0) 부터. */
void __han_wimage(long *grid, long line)
{
    need(line);
    long cols = grid[3];
    if (cols == 0) werr(line, "'그림으로그리다' 에는 격자를 줘야 함 (예: (480행 640열을 0으로 채우다))");
    long rows = grid[0] / cols;
    long *cells = (long *)grid[2];
    int w = cols < cv.w ? (int)cols : cv.w, h = rows < cv.h ? (int)rows : cv.h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) cv.px[y * cv.stride + x] = (uint32_t)(cells[y * cols + x] & 0xFFFFFF);
}

/* GPU 의 그려내다: the canvas size, width << 32 | height. */
long __han_wdims(long line)
{
    need(line);
    return ((long)cv.w << 32) | (long)cv.h;
}

void __han_wblit64(const int64_t *vals, long n, long line)
{
    need(line);
    long cnt = (long)cv.w * cv.h;
    if (n < cnt) cnt = n;
    for (long i = 0; i < cnt; i++) cv.px[i] = (uint32_t)(vals[i] & 0xFFFFFF);
}

/* y is the text's top, as in window.c. */
void __han_wtext(const char *s, long x, long y, long line)
{
    need(line);
    if (font_ok) draw_text(&cv, (int)x, (int)y, s, cur, surface_rect(&cv));
}

static void shot(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { printf("[실행 오류] 그림을 '%s' 에 저장할 수 없음\n", path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", cv.w, cv.h);
    unsigned char *row = malloc((size_t)cv.w * 3);
    for (int y = 0; y < cv.h; y++) {
        for (int x = 0; x < cv.w; x++) {
            uint32_t p = cv.px[y * cv.stride + x];
            row[x * 3] = (unsigned char)(p >> 16);
            row[x * 3 + 1] = (unsigned char)(p >> 8);
            row[x * 3 + 2] = (unsigned char)p;
        }
        fwrite(row, 1, (size_t)cv.w * 3, f);
    }
    free(row);
    fclose(f);
}

static void close_all(void)
{
    if (win) { dw_destroy(win); win = NULL; }
    free(cv.px);
    cv.px = NULL;
    opened = 0;
}

/* The canvas into the window (the part that fits; the rest white). */
static void copy_out(void)
{
    if (!win) return;
    surface *p = &win->pic;
    int cw = cv.w < p->w ? cv.w : p->w, ch = cv.h < p->h ? cv.h : p->h;
    for (int y = 0; y < p->h; y++) {
        uint32_t *d = p->px + (long)y * p->stride;
        if (y < ch) {
            memcpy(d, cv.px + (long)y * cv.stride, (size_t)cw * 4);
            for (int x = cw; x < p->w; x++) d[x] = 0xFFFFFF;
        } else for (int x = 0; x < p->w; x++) d[x] = 0xFFFFFF;
    }
    dw_damage(win, surface_rect(p));
}

static void map_win(long line)
{
    if (win) return;
    win = dw_create(cv.w, cv.h, "한랭", resizable ? 0 : DW_NORESIZE);
    if (!win) werr(line, "창을 만들 수 없음");
    newW = cv.w; newH = cv.h;
}

/* Linux key code -> window.c's key name, or NULL. */
static const char *key_name(uint32_t code, char *buf)
{
    static const char row1[] = "1234567890";        /* codes 2..11 */
    static const char row2[] = "qwertyuiop";        /* 16..25 */
    static const char row3[] = "asdfghjkl";         /* 30..38 */
    static const char row4[] = "zxcvbnm";           /* 44..50 */
    switch (code) {
    case KEY_LEFT: return "왼쪽";
    case KEY_RIGHT: return "오른쪽";
    case KEY_UP: return "위";
    case KEY_DOWN: return "아래";
    case KEY_SPACE: return "스페이스";
    case KEY_ENTER: case KEY_KPENTER: return "엔터";
    case KEY_ESC: return "esc";
    case KEY_BACKSPACE: return "지우기";
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: return "시프트";
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL: return "컨트롤";
    case KEY_TAB: return "탭";
    }
    char c = 0;
    if (code >= 2 && code <= 11) c = row1[code - 2];
    else if (code >= 16 && code <= 25) c = row2[code - 16];
    else if (code >= 30 && code <= 38) c = row3[code - 30];
    else if (code >= 44 && code <= 50) c = row4[code - 44];
    if (!c) return NULL;
    buf[0] = c;
    buf[1] = 0;
    return buf;
}

static void key_down(uint32_t code)
{
    char tmp[2];
    const char *n = key_name(code, tmp);
    if (!n) return;
    int i;
    for (i = 0; i < nheld; i++) if (strcmp(held[i], n) == 0) break;
    if (i == nheld && nheld < HELDMAX) strcpy(held[nheld++], n);
    if (nkeys >= KEYMAX) return;              /* a held key repeats, as in X */
    if (n == tmp) { strcpy(keybuf[nkeys], tmp); n = keybuf[nkeys]; }
    keyq[nkeys++] = n;
}

static void key_up(uint32_t code)
{
    char tmp[2];
    const char *n = key_name(code, tmp);
    if (!n) return;
    for (int i = 0; i < nheld; i++)
        if (strcmp(held[i], n) == 0) { if (i != --nheld) strcpy(held[i], held[nheld]); break; }
}

static void handle(const dw_event *ev)
{
    switch (ev->type) {
    case DW_EV_KEY:
        if (ev->u.key.down) key_down(ev->u.key.code);
        else key_up(ev->u.key.code);
        break;
    case DW_EV_MOUSE: {
        const struct dw_ev_mouse *m = &ev->u.mouse;
        if (m->kind == DW_MOUSE_LEAVE) { havelast = 0; break; }
        if (m->kind == DW_MOUSE_WHEEL) break;
        mousex = m->x; mousey = m->y;
        mousedown = (m->buttons & DW_BUTTON_LEFT) != 0;
        if (wantgrab) {
            if (havelast) { reldx += m->x - lastx; reldy += m->y - lasty; }
            lastx = m->x; lasty = m->y; havelast = 1;
        }
        break;
    }
    case DW_EV_FOCUS:
        if (!ev->u.focus.focused) { nheld = 0; mousedown = 0; havelast = 0; }
        break;
    case DW_EV_RESIZE:
        if (win) { newW = win->pic.w; newH = win->pic.h; copy_out(); }
        break;
    case DW_EV_CLOSE:
        closed = 1;
        break;
    }
}

static void pump(void)
{
    if (!win) return;
    dw_event ev;
    int r;
    while ((r = dw_poll(&ev)) > 0) handle(&ev);
    if (r < 0) closed = 1;                     /* the window system went away */
}

/* 다시그리다: show what is drawn so far and go on. */
void __han_wpresent(long line)
{
    need(line);
    fflush(stdout);
    const char *sp = shot_path();
    if (sp) {
        const char *fe = getenv("HAN_FRAMES");
        long limit = fe ? atol(fe) : 1;
        if (closed) return;
        if (++frames >= limit) { shot(sp); closed = 1; }
        return;
    }
    if (closed) return;
    map_win(line);
    copy_out();
    pump();
}

long __han_wclosed(void)
{
    pump();
    return closed;
}

void *__han_wkeys(void)
{
    pump();
    void *l = __han_lnew(nkeys > 0 ? nkeys : 1);
    for (int i = 0; i < nkeys; i++) __han_lpush(l, (long)__han_strdup(keyq[i]));
    nkeys = 0;
    return l;
}

static void *vec2(double x, double y)
{
    long xb, yb;
    memcpy(&xb, &x, 8);
    memcpy(&yb, &y, 8);
    return __han_vnew(2, xb, yb, 0);
}

void *__han_wmouse(void)
{
    pump();
    return vec2(mousex, mousey);
}

/* (창크기): the canvas follows a resized window here, when asked. */
void *__han_wsize(long line)
{
    need(line);
    pump();
    if (resizable && newW > 0 && newH > 0 && (newW != cv.w || newH != cv.h)) new_canvas(newW, newH, line);
    return vec2(cv.w, cv.h);
}

void __han_wgrab(long line)
{
    need(line);
    if (shot_path()) return;
    wantgrab = 1;
    havelast = 0;
}

void __han_wungrab(long line)
{
    need(line);
    wantgrab = 0;
}

void *__han_wrel(void)
{
    pump();
    double x = (double)reldx, y = (double)reldy;
    reldx = reldy = 0;
    return vec2(x, y);
}

long __han_wmousedown(void)
{
    pump();
    return mousedown;
}

void *__han_wheld(void)
{
    pump();
    void *l = __han_lnew(nheld > 0 ? nheld : 1);
    for (int i = 0; i < nheld; i++) __han_lpush(l, (long)__han_strdup(held[i]));
    return l;
}

long __han_wisheld(const char *name, long line)
{
    need(line);
    pump();
    for (int i = 0; i < nheld; i++) if (strcmp(held[i], name) == 0) return 1;
    return 0;
}

/* 보여주다: show the window and wait until it is closed (its X, Esc or q). */
void __han_wshow(long line)
{
    need(line);
    fflush(stdout);
    const char *sp = shot_path();
    if (sp) { shot(sp); close_all(); return; }
    if (closed) { close_all(); return; }
    map_win(line);
    copy_out();
    dw_event ev;
    for (;;) {
        int r = dw_next(&ev, -1);
        if (r < 0) break;
        if (r == 0) continue;
        if (ev.type == DW_EV_CLOSE) break;
        if (ev.type == DW_EV_KEY && ev.u.key.down && (ev.u.key.code == KEY_ESC || ev.u.key.code == 16)) break;
        if (ev.type == DW_EV_RESIZE) copy_out();
    }
    close_all();
}
