/*
 * gui.c: user32's windows: classes, windows, the message queue, the
 * keyboard and mouse, timers and painting.  See gui.h.
 *
 * Each thread that makes a window or asks for a message has a queue.
 * Input from the window system (and from SendInput) is posted to the
 * queue of the thread that owns the window it is for; GetMessage takes
 * posted messages first, then makes WM_PAINT for windows that need
 * painting, then WM_TIMER, as Windows does.  SendMessage calls the
 * window procedure directly.
 *
 * Window procedures are always called without the lock held, so they
 * may call back into anything here.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <wctype.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "dwin.h"
#include "gameinput.h"
#include "gui.h"

/* ---- constants (winuser.h) ---- */

#define WM_NULL 0x0000
#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_ENABLE 0x000A
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_GETTEXTLENGTH 0x000E
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_ACTIVATEAPP 0x001C
#define WM_SETCURSOR 0x0020
#define WM_MOUSEACTIVATE 0x0021
#define WM_GETMINMAXINFO 0x0024
#define WM_SETFONT 0x0030
#define WM_GETFONT 0x0031
#define WM_WINDOWPOSCHANGED 0x0047
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCCALCSIZE 0x0083
#define WM_NCHITTEST 0x0084
#define WM_NCPAINT 0x0085
#define WM_NCACTIVATE 0x0086
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_SYSCHAR 0x0106
#define WM_COMMAND 0x0111
#define WM_SYSCOMMAND 0x0112
#define WM_TIMER 0x0113
#define WM_CTLCOLORBTN 0x0135
#define WM_CTLCOLORSTATIC 0x0138
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_RBUTTONDOWN 0x0204
#define WM_RBUTTONUP 0x0205
#define WM_MBUTTONDOWN 0x0207
#define WM_MBUTTONUP 0x0208
#define WM_MOUSEWHEEL 0x020A
#define WM_CAPTURECHANGED 0x0215
#define WM_MOUSELEAVE 0x02A3

#define SC_CLOSE 0xF060
#define HTCLIENT 1
#define MA_ACTIVATE 1

#define WS_POPUP 0x80000000u
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_DISABLED 0x08000000u
#define WS_CAPTION 0x00C00000u
#define WS_BORDER 0x00800000u
#define WS_DLGFRAME 0x00400000u
#define WS_THICKFRAME 0x00040000u
#define WS_EX_CLIENTEDGE 0x00000200u
#define CW_USEDEFAULT ((int)0x80000000)

#define CS_DBLCLKS 0x0008

#define SW_HIDE 0
#define SW_SHOWMINIMIZED 2
#define SW_SHOWNOACTIVATE 4
#define SW_MINIMIZE 6
#define SW_SHOWMINNOACTIVE 7
#define SW_SHOWNA 8

#define SWP_NOSIZE 0x0001
#define SWP_NOMOVE 0x0002
#define SWP_NOACTIVATE 0x0010
#define SWP_SHOWWINDOW 0x0040
#define SWP_HIDEWINDOW 0x0080
#define SWP_FRAMECHANGED 0x0020
#define SWP_NOCLIENTSIZE 0x0800
#define SWP_NOCLIENTMOVE 0x1000
#define WM_WINDOWPOSCHANGING 0x0046

#define PM_REMOVE 0x0001

#define GWLP_WNDPROC (-4)
#define GWLP_HINSTANCE (-6)
#define GWLP_HWNDPARENT (-8)
#define GWLP_ID (-12)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWLP_USERDATA (-21)
#define GCLP_HBRBACKGROUND (-10)
#define GCLP_HCURSOR (-12)
#define GCLP_HICON (-14)
#define GCLP_WNDPROC (-24)
#define GCL_STYLE (-26)

#define MK_LBUTTON 0x01
#define MK_RBUTTON 0x02
#define MK_SHIFT 0x04
#define MK_CONTROL 0x08
#define MK_MBUTTON 0x10

#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_F4 0x73
#define VK_F10 0x79
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5

#define ERROR_INVALID_WINDOW_HANDLE 1400
#define ERROR_CLASS_ALREADY_EXISTS 1410
#define ERROR_CLASS_DOES_NOT_EXIST 1411
#define ERROR_CANNOT_FIND_WND_CLASS 1407

/* non-client sizes, as Windows' classic look has them */
#define CAPTION_H 23
#define FRAME_W 4
#define DLGFRAME_W 3

/* ---- the lock ---- */

static pthread_mutex_t lock_m;
static pthread_once_t lock_once = PTHREAD_ONCE_INIT;

static void lock_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&lock_m, &a);
}

void gui_lock(void)
{
    pthread_once(&lock_once, lock_init);
    pthread_mutex_lock(&lock_m);
}

void gui_unlock(void) { pthread_mutex_unlock(&lock_m); }

static DWORD ms_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (DWORD)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* ---- classes ---- */

typedef struct {
    UINT cbSize, style;
    WNDPROC lpfnWndProc;
    int cbClsExtra, cbWndExtra;
    HANDLE hInstance, hIcon, hCursor, hbrBackground;
    const void *lpszMenuName, *lpszClassName;
    HANDLE hIconSm;
} WNDCLASSEXW;

typedef struct {
    UINT style;
    WNDPROC lpfnWndProc;
    int cbClsExtra, cbWndExtra;
    HANDLE hInstance, hIcon, hCursor, hbrBackground;
    const void *lpszMenuName, *lpszClassName;
} WNDCLASSW;

#define MAX_CLASSES 128
typedef struct {
    int used;
    WCHAR name[80];
    ATOM atom;
    UINT style;
    WNDPROC proc;
    int unicode;
    int wnd_extra;
    HANDLE inst, icon, cursor, brush, icon_sm;
    int builtin;
} wclass;

static wclass classes[MAX_CLASSES];
static ATOM next_atom = 0xC000;

/* names compared without case; a NULL name is only the same as NULL */
static int wcieq(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b) return a == b;
    for (;; a++, b++) {
        if (wupper(*a) != wupper(*b)) return 0;
        if (!*a) return 1;
    }
}

/* a name, any case, against an ASCII one */
static int same_ascii(const WCHAR *a, const char *b)
{
    for (;; a++, b++) {
        if (wupper(*a) != wupper((WCHAR)(unsigned char)*b)) return 0;
        if (!*a) return 1;
    }
}

/* a class name, or an atom in the low word of the pointer */
static int is_atom(const void *name) { return (uintptr_t)name < 0x10000; }

static wclass *class_find_w(const WCHAR *name)
{
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (!classes[i].used) continue;
        if (is_atom(name) ? classes[i].atom == (ATOM)(uintptr_t)name : wcieq(classes[i].name, name)) return &classes[i];
    }
    return NULL;
}

/* "A" names: UTF-8 (winrun's ANSI code page) to a WCHAR buffer */
static const WCHAR *name_a2w(const void *name, WCHAR *buf, size_t cap)
{
    if (!name || is_atom(name)) return name;
    int bad;
    size_t n = utf8_to_utf16(name, strlen(name), buf, cap - 1, &bad);
    buf[n] = 0;
    return buf;
}

static LRESULT WINAPI button_proc(HANDLE, UINT, WPARAM, LPARAM);
WINAPI BOOL user32_DestroyWindow(HANDLE hwnd);
WINAPI BOOL user32_ShowWindow(HANDLE hwnd, int cmd);
static LRESULT WINAPI static_proc(HANDLE, UINT, WPARAM, LPARAM);
static LRESULT WINAPI msgbox_proc(HANDLE, UINT, WPARAM, LPARAM);
static LRESULT WINAPI progress_proc(HANDLE, UINT, WPARAM, LPARAM);
WINAPI DWORD user32_GetSysColor(int i);
extern WINAPI COLORREF gdi32_SetTextColor(HANDLE, COLORREF);
extern WINAPI COLORREF gdi32_SetBkColor(HANDLE, COLORREF);

static ATOM class_add(const WNDCLASSEXW *wc, int unicode)
{
    WCHAR buf[80];
    const WCHAR *name = unicode ? wc->lpszClassName : name_a2w(wc->lpszClassName, buf, 80);
    if (!name || is_atom(name)) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    gui_lock();
    wclass *c = class_find_w(name);
    if (c && !c->builtin) {
        gui_unlock();
        set_error(ERROR_CLASS_ALREADY_EXISTS);
        return 0;
    }
    if (!c) {
        for (int i = 0; i < MAX_CLASSES && !c; i++)
            if (!classes[i].used) c = &classes[i];
    }
    if (!c) {
        gui_unlock();
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    memset(c, 0, sizeof *c);
    c->used = 1;
    size_t n = wlen(name);
    if (n > 79) n = 79;
    memcpy(c->name, name, n * 2);
    c->atom = next_atom++;
    c->style = wc->style;
    c->proc = wc->lpfnWndProc;
    c->unicode = unicode;
    c->wnd_extra = wc->cbWndExtra > 0 ? wc->cbWndExtra : 0;
    c->inst = wc->hInstance;
    c->icon = wc->hIcon;
    c->cursor = wc->hCursor;
    c->brush = wc->hbrBackground;
    c->icon_sm = wc->hIconSm;
    ATOM a = c->atom;
    gui_unlock();
    return a;
}

static void builtin_class(const char *name, WNDPROC proc, int brush_sys)
{
    gui_builtin_class(name, proc, brush_sys, 0);
}

/* a control class of winrun's own (controls.c); style: CS_DBLCLKS and the like */
void gui_builtin_class(const char *name, WNDPROC proc, int brush_sys, UINT style)
{
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (classes[i].used) continue;
        wclass *c = &classes[i];
        c->used = c->builtin = 1;
        for (int k = 0; name[k] && k < 79; k++) c->name[k] = (WCHAR)name[k];
        c->atom = next_atom++;
        c->proc = proc;
        c->unicode = 1;
        c->wnd_extra = 0;
        c->brush = (HANDLE)(uintptr_t)(brush_sys + 1);
        c->style = style;
        return;
    }
}

static void builtins(void)
{
    static int done;
    if (done) return;
    done = 1;
    builtin_class("BUTTON", button_proc, 15);   /* COLOR_BTNFACE */
    builtin_class("STATIC", static_proc, 15);
    builtin_class("#32770", msgbox_proc, 15);   /* the dialog class: MessageBox and dialogs */
    builtin_class("msctls_progress32", progress_proc, 15);
    ctl_register();
}

WINAPI ATOM user32_RegisterClassExW(const WNDCLASSEXW *wc)
{
    gui_lock();
    builtins();
    gui_unlock();
    return class_add(wc, 1);
}

WINAPI ATOM user32_RegisterClassExA(const WNDCLASSEXW *wc)
{
    gui_lock();
    builtins();
    gui_unlock();
    return class_add(wc, 0);
}

static WNDCLASSEXW ex_of(const WNDCLASSW *w)
{
    WNDCLASSEXW e = { sizeof e, w->style, w->lpfnWndProc, w->cbClsExtra, w->cbWndExtra, w->hInstance, w->hIcon,
                      w->hCursor, w->hbrBackground, w->lpszMenuName, w->lpszClassName, NULL };
    return e;
}

WINAPI ATOM user32_RegisterClassW(const WNDCLASSW *wc)
{
    WNDCLASSEXW e = ex_of(wc);
    return user32_RegisterClassExW(&e);
}

WINAPI ATOM user32_RegisterClassA(const WNDCLASSW *wc)
{
    WNDCLASSEXW e = ex_of(wc);
    return user32_RegisterClassExA(&e);
}

WINAPI BOOL user32_UnregisterClassW(const WCHAR *name, HANDLE inst)
{
    gui_lock();
    wclass *c = class_find_w(name);
    if (c && !c->builtin) c->used = 0;
    gui_unlock();
    if (!c) set_error(ERROR_CLASS_DOES_NOT_EXIST);
    return c != NULL;
}

WINAPI BOOL user32_UnregisterClassA(const char *name, HANDLE inst)
{
    WCHAR buf[80];
    return user32_UnregisterClassW(name_a2w(name, buf, 80), inst);
}

static BOOL class_info(const WCHAR *name, WNDCLASSEXW *out)
{
    gui_lock();
    builtins();
    wclass *c = class_find_w(name);
    if (c) {
        out->style = c->style;
        out->lpfnWndProc = c->proc;
        out->cbClsExtra = 0;
        out->cbWndExtra = c->wnd_extra;
        out->hInstance = c->inst;
        out->hIcon = c->icon;
        out->hCursor = c->cursor;
        out->hbrBackground = c->brush;
        out->lpszMenuName = NULL;
        out->hIconSm = c->icon_sm;
    }
    gui_unlock();
    if (!c) set_error(ERROR_CLASS_DOES_NOT_EXIST);
    return c != NULL;
}

WINAPI BOOL user32_GetClassInfoExW(HANDLE inst, const WCHAR *name, WNDCLASSEXW *out)
{
    return class_info(name, out);
}

WINAPI BOOL user32_GetClassInfoExA(HANDLE inst, const char *name, WNDCLASSEXW *out)
{
    WCHAR buf[80];
    return class_info(name_a2w(name, buf, 80), out);
}

WINAPI BOOL user32_GetClassInfoW(HANDLE inst, const WCHAR *name, WNDCLASSW *out)
{
    WNDCLASSEXW e;
    if (!class_info(name, &e)) return FALSE;
    out->style = e.style;
    out->lpfnWndProc = e.lpfnWndProc;
    out->cbClsExtra = 0;
    out->cbWndExtra = e.cbWndExtra;
    out->hInstance = e.hInstance;
    out->hIcon = e.hIcon;
    out->hCursor = e.hCursor;
    out->hbrBackground = e.hbrBackground;
    out->lpszMenuName = NULL;
    out->lpszClassName = name;
    return TRUE;
}

/* ---- windows ---- */

struct queue;

#define MAX_WINDOWS 512
typedef struct wnd {
    HANDLE h;
    wclass *cls;
    WNDPROC proc;
    int unicode;
    DWORD style, exstyle;
    HANDLE parent, owner;
    uintptr_t id;
    HANDLE inst;
    int x, y, w, ht;                     /* the window, in its parent's client area (or the screen) */
    int cw, ch;                         /* the client area */
    WCHAR *title;
    LONG_PTR userdata;
    uint8_t *extra;
    int nextra;
    struct queue *q;
    int visible, destroying, created;
    /* the frame around the client area, as WM_NCCALCSIZE last gave it */
    int nc_set, ncl, nct, ncr, ncb;
    /* a top-level window's picture: the window system's, or its own */
    dw_window *dw;
    uint32_t *own;
    RECT damage;                        /* in the picture, not yet shown */
    /* painting */
    RECT update;                        /* in client coordinates; empty when none */
    int erase;
    /* a button's or a static's state */
    int pressed, checked, tracking;
    HANDLE font;
    HANDLE image;                       /* a static's picture (STM_SETIMAGE) */
    void *ctl;                          /* a control's state (controls.c) */
} wnd;

static wnd windows[MAX_WINDOWS];
static unsigned wnd_gen;
static HANDLE focus_wnd, active_wnd, capture_wnd;
static int app_active;
#define DESKTOP ((HANDLE)0x10002)

static int rect_empty_r(const RECT *r) { return r->right <= r->left || r->bottom <= r->top; }

static void rect_union(RECT *a, const RECT *b)
{
    if (rect_empty_r(b)) return;
    if (rect_empty_r(a)) {
        *a = *b;
        return;
    }
    if (b->left < a->left) a->left = b->left;
    if (b->top < a->top) a->top = b->top;
    if (b->right > a->right) a->right = b->right;
    if (b->bottom > a->bottom) a->bottom = b->bottom;
}

static RECT rect_and_r(RECT a, RECT b)
{
    RECT r = { a.left > b.left ? a.left : b.left, a.top > b.top ? a.top : b.top,
               a.right < b.right ? a.right : b.right, a.bottom < b.bottom ? a.bottom : b.bottom };
    if (rect_empty_r(&r)) r = (RECT){ 0, 0, 0, 0 };
    return r;
}

static wnd *W(HANDLE h)
{
    uintptr_t v = (uintptr_t)h;
    if (v < 0x10000 || (v & 3)) return NULL;
    uintptr_t i = ((v & 0xfffff) - 0x10000) / 4;
    if (i >= MAX_WINDOWS || windows[i].h != h) return NULL;
    return &windows[i];
}

static wnd *Wset(HANDLE h)
{
    wnd *w = W(h);
    if (!w) set_error(ERROR_INVALID_WINDOW_HANDLE);
    return w;
}

static wnd *top_of(wnd *w)
{
    while (w && (w->style & WS_CHILD) && W(w->parent)) w = W(w->parent);
    return w;
}

static void insets(DWORD style, DWORD ex, int menu, int *l, int *t, int *r, int *b)
{
    int f = 0;
    if (style & WS_THICKFRAME) f = FRAME_W;
    else if (style & WS_DLGFRAME) f = DLGFRAME_W;
    else if (style & WS_BORDER) f = 1;
    if (ex & WS_EX_CLIENTEDGE) f += 2;
    *l = *r = *b = f;
    *t = f + ((style & WS_CAPTION) == WS_CAPTION ? CAPTION_H : 0) + (menu ? 20 : 0);
}

/* a window's frame: what its WM_NCCALCSIZE said, or what its style draws */
static void win_insets(const wnd *w, int *l, int *t, int *r, int *b)
{
    if (w->nc_set) {
        *l = w->ncl;
        *t = w->nct;
        *r = w->ncr;
        *b = w->ncb;
    } else {
        insets(w->style, w->exstyle, 0, l, t, r, b);
    }
}

static void set_client(wnd *w)
{
    int l, t, r, b;
    win_insets(w, &l, &t, &r, &b);
    w->cw = w->w - l - r;
    w->ch = w->ht - t - b;
    if (w->cw < 0) w->cw = 0;
    if (w->ch < 0) w->ch = 0;
}

/* where a window's client area starts in its parent's client area */
static void client_origin(const wnd *w, int *x, int *y)
{
    int l, t, r, b;
    win_insets(w, &l, &t, &r, &b);
    *x = w->x + l;
    *y = w->y + t;
}

/* a window's client origin in its top-level window's picture */
static void in_picture(const wnd *w, int *x, int *y)
{
    *x = *y = 0;
    while ((w->style & WS_CHILD) && W(w->parent)) {
        int cx, cy;
        client_origin(w, &cx, &cy);
        *x += cx;
        *y += cy;
        w = W(w->parent);
    }
}

static int screen_w = 1024, screen_h = 768;

static int dw_ok(void);

/* the screen's size comes from the window system, once connected */
static void screen(void)
{
    gui_lock();
    dw_ok();
    gui_unlock();
}

void gui_screen_size(int *w, int *h)
{
    screen();
    *w = screen_w;
    *h = screen_h;
}

/* ---- the window system ---- */

static int dw_state;                    /* 0 not tried, 1 connected, -1 none */

static int dw_ok(void)
{
    if (!dw_state) {
        const char *hl = getenv("WINRUN_HEADLESS");
        if (hl && *hl && *hl != '0') dw_state = -1;
        else if (dw_connect() == 0) {
            dw_state = 1;
            dw_screen_size(&screen_w, &screen_h);
        } else {
            dw_state = -1;
        }
    }
    return dw_state > 0;
}

static gsurf top_pic(wnd *t)
{
    gsurf s = { NULL, 0, 0, 0 };
    if (t->dw) s = (gsurf){ t->dw->pic.px, t->dw->pic.w, t->dw->pic.h, t->dw->pic.stride };
    else if (t->own) s = (gsurf){ t->own, t->cw, t->ch, t->cw };
    return s;
}

/* give a top-level window a picture of its client size */
static void make_picture(wnd *t)
{
    int cw = t->cw > 0 ? t->cw : 1, ch = t->ch > 0 ? t->ch : 1;
    if (t->dw && (t->dw->pic.w != cw || t->dw->pic.h != ch)) {
        dw_destroy(t->dw);
        t->dw = NULL;
    }
    if (t->visible && dw_ok() && !t->dw) {
        char title[DW_TITLE_MAX];
        title[0] = 0;
        if (t->title) {
            int bad;
            size_t n = utf16_to_utf8(t->title, wlen(t->title), title, sizeof title - 4, &bad);
            title[n] = 0;
        }
        t->dw = dw_create(cw, ch, title[0] ? title : " ", (t->style & WS_THICKFRAME) ? DW_CENTER : DW_CENTER | DW_NORESIZE);
        if (t->dw) {
            t->dw->user = t->h;
            free(t->own);
            t->own = NULL;
        }
    }
    if (!t->dw) {
        uint32_t *p = realloc(t->own, (size_t)cw * ch * 4);
        if (p) {
            t->own = p;
            for (size_t i = 0; i < (size_t)cw * ch; i++) p[i] = 0xffffff;
        }
    }
    t->damage = (RECT){ 0, 0, cw, ch };
}

int gui_window_target(HANDLE hwnd, int whole, gsurf *s, int *ox, int *oy, RECT *clip)
{
    wnd *w = W(hwnd);
    if (!w) return 0;
    wnd *t = top_of(w);
    *s = top_pic(t);
    if (!s->px) return 0;
    int x, y;
    in_picture(w, &x, &y);
    RECT c = { x, y, x + w->cw, y + w->ch };
    if (whole) {
        int l, tt, r, b;
        win_insets(w, &l, &tt, &r, &b);
        x -= l;
        y -= tt;
        c = (RECT){ x, y, x + w->w, y + w->ht };
    }
    /* inside every parent */
    for (wnd *p = w; (p->style & WS_CHILD) && W(p->parent);) {
        p = W(p->parent);
        int px, py;
        in_picture(p, &px, &py);
        c = rect_and_r(c, (RECT){ px, py, px + p->cw, py + p->ch });
    }
    c = rect_and_r(c, (RECT){ 0, 0, s->w, s->h });
    *ox = x;
    *oy = y;
    *clip = c;
    return 1;
}

void gui_damage(HANDLE hwnd, RECT r)
{
    wnd *w = W(hwnd);
    if (!w) return;
    wnd *t = top_of(w);
    rect_union(&t->damage, &r);
}

/* WINRUN_SHOT=dir: a top-level window's picture goes to dir/window<n>.ppm
 * whenever it changes (at most twice a second, the last change always),
 * with dir/window<n>.txt beside it: the window and each of its visible
 * descendants, one a line, so a test (or a person) can see what a
 * program's window holds without a screen to look at:
 *
 *   window 3 662x444 shown "Title"     (shown: a window of the window system, else a picture of its own)
 *   <depth> <class> id=<id> style=<hex> <x> <y> <w> <h> white=<n> face=<n> dark=<n> other=<n> [need=<h>] [image=<w>x<h>:<rrggbb>] "text"
 *
 * x and y are in the window's picture; white, face (COLOR_BTNFACE) and
 * dark count the pixels of the control's client area; need is the
 * height a static's text takes in its font and width; image, a static's
 * picture (STM_SETIMAGE) and its middle pixel.  A picture is taken once
 * the window and its children are all painted.  Both files are written
 * beside and renamed into place, whole. */
static const char *shot_dir(void)
{
    static const char *dir;
    static int asked;
    if (!asked) {
        dir = getenv("WINRUN_SHOT");
        asked = 1;
    }
    return dir && *dir ? dir : NULL;
}

static uint64_t shot_last[MAX_WINDOWS];
static char shot_pending[MAX_WINDOWS];

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void put_utf8(FILE *f, const WCHAR *s, int max)
{
    if (!s) return;
    char *u = w2u(s, -1);
    if (!u) return;
    for (int k = 0; u[k] && k < max; k++) fputc(u[k] == '\n' || u[k] == '\r' || u[k] == '"' ? ' ' : u[k], f);
    free(u);
}

extern WINAPI HANDLE gdi32_CreateCompatibleDC(HANDLE);
extern WINAPI BOOL gdi32_DeleteDC(HANDLE);
static LRESULT WINAPI static_proc(HANDLE, UINT, WPARAM, LPARAM);
extern WINAPI HANDLE gdi32_SelectObject(HANDLE, HANDLE);
extern WINAPI int user32_DrawTextW(HANDLE, const WCHAR *, int, RECT *, UINT);
extern WINAPI int gdi32_GetObjectW(HANDLE, int, void *);
extern WINAPI COLORREF gdi32_GetPixel(HANDLE, int, int);

static void shot_tree(FILE *f, gsurf s, HANDLE parent, int depth)
{
    uint32_t face = rgb_of(user32_GetSysColor(15));
    for (int i = 0; i < MAX_WINDOWS; i++) {
        wnd *c = &windows[i];
        if (!c->h || !(c->style & WS_CHILD) || c->parent != parent || !c->visible) continue;
        int x, y;
        in_picture(c, &x, &y);
        int nw = 0, nf = 0, nd = 0, no = 0;
        for (int yy = y; yy < y + c->ch; yy++) {
            if (yy < 0 || yy >= s.h) continue;
            const uint32_t *row = gs_row(&s, yy);
            for (int xx = x; xx < x + c->cw; xx++) {
                if (xx < 0 || xx >= s.w) continue;
                uint32_t p = row[xx] & 0xffffff;
                if (p == 0xffffff) nw++;
                else if (p == face) nf++;
                else if ((p >> 16) < 96 && (p >> 8 & 255) < 96 && (p & 255) < 96) nd++;
                else no++;
            }
        }
        char cls[80];
        int k = 0;
        for (; c->cls && c->cls->name[k] && k < 79; k++) cls[k] = c->cls->name[k] < 128 ? (char)c->cls->name[k] : '?';
        cls[k] = 0;
        fprintf(f, "%d %s id=%u style=%08x %d %d %d %d white=%d face=%d dark=%d other=%d", depth, k ? cls : "?",
                (unsigned)c->id, (unsigned)c->style, x, y, c->cw, c->ch, nw, nf, nd, no);
        int st = (int)(c->style & 0x1f);
        if (c->cls && c->cls->proc == static_proc && c->title && (st <= 2 || st == 0x0b || st == 0x0c)) {
            HANDLE dc = gdi32_CreateCompatibleDC(NULL);
            if (c->font) gdi32_SelectObject(dc, c->font);
            RECT r = { 0, 0, c->cw, 0 };
            user32_DrawTextW(dc, c->title, -1, &r, 0x400 | (st <= 2 ? 0x10 : 0x20));   /* DT_CALCRECT, word break or one line */
            gdi32_DeleteDC(dc);
            fprintf(f, " need=%d", (int)r.bottom);
        }
        if (c->image) {                                 /* a static's picture: its size, its middle pixel */
            struct { LONG type, w, h, wbytes; WORD planes, bpp; void *bits; } bm;
            if (gdi32_GetObjectW(c->image, (int)sizeof bm, &bm) >= (int)sizeof bm) {
                HANDLE dc = gdi32_CreateCompatibleDC(NULL), old = gdi32_SelectObject(dc, c->image);
                fprintf(f, " image=%dx%d:%06x", (int)bm.w, (int)bm.h, rgb_of(gdi32_GetPixel(dc, (int)bm.w / 2, (int)bm.h / 2)));
                gdi32_SelectObject(dc, old);
                gdi32_DeleteDC(dc);
            } else {
                fputs(" image=bad", f);
            }
        }
        fputs(" \"", f);
        put_utf8(f, c->title, 120);
        fputs("\"\n", f);
        shot_tree(f, s, c->h, depth + 1);
    }
}

/* gui lock held */
static void shoot(int i, wnd *t)
{
    const char *dir = shot_dir();
    if (!dir) return;
    gsurf s = top_pic(t);
    if (!s.px) return;
    uint64_t now = mono_ms();
    if (shot_last[i] && now - shot_last[i] < 500) {
        shot_pending[i] = 1;                    /* wait_queue comes back for it */
        return;
    }
    for (int k = 0; k < MAX_WINDOWS; k++) {
        wnd *c = &windows[k];
        if (!c->h || !c->visible || !(c->style & WS_CHILD) || rect_empty_r(&c->update) || top_of(c) != t) continue;
        int shown = 1;                          /* inside a hidden parent it waits for no paint */
        for (wnd *p = c; shown && (p->style & WS_CHILD) && W(p->parent);) {
            p = W(p->parent);
            shown = p->visible;
        }
        if (shown) {
            shot_pending[i] = 1;                /* half painted: when its children are done */
            return;
        }
    }
    shot_last[i] = now;
    shot_pending[i] = 0;
    char path[512], tmp[520];
    snprintf(path, sizeof path, "%s/window%d.ppm", dir, i);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", s.w, s.h);
    for (int y = 0; y < s.h; y++) {
        const uint32_t *row = gs_row(&s, y);
        for (int x = 0; x < s.w; x++) {
            unsigned char rgb[3] = { (unsigned char)(row[x] >> 16), (unsigned char)(row[x] >> 8), (unsigned char)row[x] };
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
    rename(tmp, path);
    snprintf(path, sizeof path, "%s/window%d.txt", dir, i);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    if (!(f = fopen(tmp, "w"))) return;
    fprintf(f, "window %d %dx%d %s \"", i, s.w, s.h, t->dw ? "shown" : "unshown");
    put_utf8(f, t->title, 120);
    fputs("\"\n", f);
    shot_tree(f, s, t->h, 1);
    fclose(f);
    rename(tmp, path);
}

/* how long until a shot put off must be taken (-1: none) */
static int shot_wait_ms(void)
{
    if (!shot_dir()) return -1;
    uint64_t now = mono_ms();
    int best = -1;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (shot_pending[i]) {
            int left = shot_last[i] + 500 > now ? (int)(shot_last[i] + 500 - now) : 0;
            if (best < 0 || left < best) best = left;
        }
    return best;
}

static void flush_damage(void)
{
    gui_lock();
    for (int i = 0; i < MAX_WINDOWS; i++) {
        wnd *t = &windows[i];
        if (!t->h) {
            shot_pending[i] = 0;
            continue;
        }
        if (t->visible && (!rect_empty_r(&t->damage) || shot_pending[i])) shoot(i, t);
        if (!t->dw) {
            t->damage = (RECT){ 0, 0, 0, 0 };
            continue;
        }
        if (rect_empty_r(&t->damage)) continue;
        RECT d = rect_and_r(t->damage, (RECT){ 0, 0, t->dw->pic.w, t->dw->pic.h });
        if (!rect_empty_r(&d)) dw_damage(t->dw, mkrect(d.left, d.top, d.right - d.left, d.bottom - d.top));
        t->damage = (RECT){ 0, 0, 0, 0 };
    }
    gui_unlock();
}

/* for vulkan.c: what a swapchain drew, shown now */
void gui_flush(void) { flush_damage(); }

/* ---- queues ---- */

#define MAX_TIMERS 64
typedef struct {
    HANDLE hwnd;
    uintptr_t id;
    UINT ms;
    DWORD due;
    TIMERPROC proc;
} timer;

typedef struct queue {
    pthread_t thread;
    long tid;                           /* the thread, as Windows numbers it */
    MSG *m;
    int n, cap;
    int quit, quit_code;
    int wake[2];
    timer timers[MAX_TIMERS];
    int ntimers;
    DWORD last_time;
    POINT last_pt;
    struct queue *next;
} queue;

static queue *queues;
static __thread queue *my_q;
static uintptr_t next_timer_id = 1;

static queue *my_queue(void)
{
    if (my_q) return my_q;
    queue *q = calloc(1, sizeof *q);
    if (!q) w64_die("메모리가 모자랍니다", "out of memory");
    q->thread = pthread_self();
    q->tid = syscall(SYS_gettid);
    if (pipe2(q->wake, O_CLOEXEC | O_NONBLOCK) < 0) q->wake[0] = q->wake[1] = -1;
    gui_lock();
    q->next = queues;
    queues = q;
    gui_unlock();
    my_q = q;
    return q;
}

static void wake(queue *q)
{
    if (q && q != my_q && q->wake[1] >= 0) {
        char c = 1;
        if (write(q->wake[1], &c, 1) < 0) {
        }
    }
}

static POINT cursor;                    /* where the mouse is, on the "screen" */

/* add a message to the end (or, for WM_CHAR from TranslateMessage, the front) */
static void q_put(queue *q, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp, DWORD priv, int front)
{
    gui_lock();
    if (q->n == q->cap) {
        int cap = q->cap ? q->cap * 2 : 64;
        MSG *m = realloc(q->m, (size_t)cap * sizeof *m);
        if (!m) {
            gui_unlock();
            return;
        }
        q->m = m;
        q->cap = cap;
    }
    MSG m = { hwnd, msg, wp, lp, ms_now(), cursor, priv };
    if (front) {
        memmove(q->m + 1, q->m, (size_t)q->n * sizeof *q->m);
        q->m[0] = m;
    } else {
        q->m[q->n] = m;
    }
    q->n++;
    gui_unlock();
    wake(q);
}

static queue *queue_of(HANDLE hwnd)
{
    wnd *w = W(hwnd);
    return w ? w->q : NULL;
}

/* ---- calling window procedures ---- */

typedef struct {
    void *lpCreateParams;
    HANDLE hInstance, hMenu, hwndParent;
    int cy, cx, y, x;
    LONG style;
    const void *lpszName, *lpszClass;
    DWORD dwExStyle;
} CREATESTRUCTW;

/* Call the window's procedure.  A procedure written for the "A" functions
 * gets UTF-8 text where the message carries text. */
static LRESULT call_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    gui_lock();
    wnd *w = W(hwnd);
    WNDPROC proc = w ? w->proc : NULL;
    int unicode = w ? w->unicode : 1;
    gui_unlock();
    if (!proc) return 0;
    if (unicode) return proc(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SETTEXT: {
        char *s = lp ? w2u((const WCHAR *)lp, -1) : NULL;
        LRESULT r = proc(hwnd, msg, wp, (LPARAM)s);
        free(s);
        return r;
    }
    case WM_NCCREATE:
    case WM_CREATE: {
        CREATESTRUCTW cs = *(CREATESTRUCTW *)lp;
        char *name = cs.lpszName && !is_atom(cs.lpszName) ? w2u(cs.lpszName, -1) : NULL;
        char *cls = cs.lpszClass && !is_atom(cs.lpszClass) ? w2u(cs.lpszClass, -1) : NULL;
        if (name) cs.lpszName = name;
        if (cls) cs.lpszClass = cls;
        LRESULT r = proc(hwnd, msg, wp, (LPARAM)&cs);
        free(name);
        free(cls);
        return r;
    }
    case WM_GETTEXT: {
        /* the "A" procedure writes UTF-8: hand back UTF-16 */
        if (!wp || !lp) return proc(hwnd, msg, wp, lp);
        char *u = calloc(wp * 3 + 1, 1);
        if (!u) return 0;
        proc(hwnd, msg, wp * 3 + 1, (LPARAM)u);
        int bad;
        size_t n = utf8_to_utf16(u, strlen(u), (WCHAR *)lp, wp - 1, &bad);
        ((WCHAR *)lp)[n] = 0;
        free(u);
        return (LRESULT)n;
    }
    case WM_CHAR:
    case WM_SYSCHAR:
        if (wp >= 0x80) {
            /* the character in the ANSI code page (UTF-8), a byte at a time */
            char u[8];
            int bad;
            WCHAR c = (WCHAR)wp;
            size_t n = utf16_to_utf8(&c, 1, u, sizeof u, &bad);
            LRESULT r = 0;
            for (size_t i = 0; i < n; i++) r = proc(hwnd, msg, (unsigned char)u[i], lp);
            return r;
        }
        return proc(hwnd, msg, wp, lp);
    default:
        return proc(hwnd, msg, wp, lp);
    }
}

static LRESULT sendm(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp) { return call_proc(hwnd, msg, wp, lp); }

typedef struct {
    HANDLE hwnd, after;
    int x, y, cx, cy;
    UINT flags;
} WINDOWPOS;

typedef struct {
    RECT rgrc[3];
    WINDOWPOS *pos;
} NCCALCSIZE_PARAMS;

static void invalidate_all(wnd *w, int erase);

/* ask a window for its frame (WM_NCCALCSIZE): a program that draws its
 * own title bar makes its client area the whole window this way.  The
 * client area is set from the answer; 1 when its size changed. */
static int calc_nc(HANDLE hwnd)
{
    gui_lock();
    wnd *w = W(hwnd);
    if (!w) {
        gui_unlock();
        return 0;
    }
    RECT r = { w->x, w->y, w->x + w->w, w->y + w->ht };
    WINDOWPOS pos = { hwnd, NULL, w->x, w->y, w->w, w->ht, 0 };
    gui_unlock();
    NCCALCSIZE_PARAMS p = { { r, r, r }, &pos };
    sendm(hwnd, WM_NCCALCSIZE, TRUE, (LPARAM)&p);
    gui_lock();
    w = W(hwnd);
    int changed = 0;
    if (w) {
        int old_cw = w->cw, old_ch = w->ch;
        RECT c = p.rgrc[0];
        w->ncl = c.left - r.left > 0 ? c.left - r.left : 0;
        w->nct = c.top - r.top > 0 ? c.top - r.top : 0;
        w->ncr = r.right - c.right > 0 ? r.right - c.right : 0;
        w->ncb = r.bottom - c.bottom > 0 ? r.bottom - c.bottom : 0;
        w->nc_set = 1;
        set_client(w);
        changed = w->cw != old_cw || w->ch != old_ch;
        if (changed && !(w->style & WS_CHILD)) make_picture(w);
        if (changed) invalidate_all(w, 1);
    }
    gui_unlock();
    return changed;
}

WINAPI LRESULT user32_SendMessageW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (hwnd == (HANDLE)0xffff) {
        /* HWND_BROADCAST: every top-level window */
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (windows[i].h && !(windows[i].style & WS_CHILD)) sendm(windows[i].h, msg, wp, lp);
        return 0;
    }
    if (!Wset(hwnd)) return 0;
    return sendm(hwnd, msg, wp, lp);
}

/* "A": text from UTF-8 for the messages that carry it to a "W" procedure */
WINAPI LRESULT user32_SendMessageA(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    wnd *w = Wset(hwnd);
    if (!w) return 0;
    if (w->unicode && msg == WM_SETTEXT && lp) {
        WCHAR *s = u2w((const char *)lp, -1, NULL);
        LRESULT r = sendm(hwnd, msg, wp, (LPARAM)s);
        free(s);
        return r;
    }
    if (w->unicode && msg == WM_GETTEXT && lp) {
        WCHAR *buf = calloc(wp + 1, 2 * 4);
        LRESULT r = sendm(hwnd, msg, wp * 4, (LPARAM)buf);
        int bad;
        size_t n = wp ? utf16_to_utf8(buf, (size_t)r, (char *)lp, wp - 1, &bad) : 0;
        if (wp) ((char *)lp)[n] = 0;
        free(buf);
        return (LRESULT)n;
    }
    if (!w->unicode) {
        WNDPROC p = w->proc;
        return p ? p(hwnd, msg, wp, lp) : 0;
    }
    return sendm(hwnd, msg, wp, lp);
}

WINAPI LRESULT user32_SendMessageTimeoutW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT flags, UINT ms,
                                          ULONG_PTR *result)
{
    LRESULT r = user32_SendMessageW(hwnd, msg, wp, lp);
    if (result) *result = (ULONG_PTR)r;
    return TRUE;
}

WINAPI BOOL user32_SendNotifyMessageW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    user32_SendMessageW(hwnd, msg, wp, lp);
    return TRUE;
}

WINAPI LRESULT user32_CallWindowProcW(WNDPROC proc, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return proc ? proc(hwnd, msg, wp, lp) : 0;
}

WINAPI LRESULT user32_CallWindowProcA(WNDPROC proc, HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return proc ? proc(hwnd, msg, wp, lp) : 0;
}

WINAPI BOOL user32_PostMessageW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!hwnd) {
        q_put(my_queue(), NULL, msg, wp, lp, 0, 0);
        return TRUE;
    }
    if (hwnd == (HANDLE)0xffff) {
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (windows[i].h && !(windows[i].style & WS_CHILD)) q_put(windows[i].q, windows[i].h, msg, wp, lp, 0, 0);
        return TRUE;
    }
    queue *q = queue_of(hwnd);
    if (!q) {
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    q_put(q, hwnd, msg, wp, lp, 0, 0);
    return TRUE;
}

WINAPI BOOL user32_PostMessageA(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return user32_PostMessageW(hwnd, msg, wp, lp);
}

WINAPI BOOL user32_PostThreadMessageW(DWORD tid, UINT msg, WPARAM wp, LPARAM lp)
{
    /* thread ids aren't kept with queues: the caller's own queue is the
     * usual target, and any other is reached through it */
    q_put(my_queue(), NULL, msg, wp, lp, 0, 0);
    return TRUE;
}

WINAPI BOOL user32_PostThreadMessageA(DWORD tid, UINT msg, WPARAM wp, LPARAM lp)
{
    return user32_PostThreadMessageW(tid, msg, wp, lp);
}

WINAPI void user32_PostQuitMessage(int code)
{
    queue *q = my_queue();
    q->quit = 1;
    q->quit_code = code;
}

static UINT next_registered = 0xC000;

WINAPI UINT user32_RegisterWindowMessageW(const WCHAR *name)
{
    if (!name || !*name) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    /* the same name gives the same number while the program runs */
    static struct {
        WCHAR *name;
        UINT id;
    } names[64];
    static int nnames;
    gui_lock();
    for (int i = 0; i < nnames; i++)
        if (wcieq(names[i].name, name)) {
            UINT id = names[i].id;
            gui_unlock();
            return id;
        }
    UINT id = next_registered++;
    if (nnames < 64) {
        size_t n = wlen(name);
        names[nnames].name = malloc((n + 1) * 2);
        if (names[nnames].name) {
            memcpy(names[nnames].name, name, (n + 1) * 2);
            names[nnames++].id = id;
        }
    }
    gui_unlock();
    return id;
}

WINAPI UINT user32_RegisterWindowMessageA(const char *name)
{
    WCHAR buf[128];
    return user32_RegisterWindowMessageW(name_a2w(name, buf, 128));
}

/* ---- making and ending windows ---- */

static void invalidate_all(wnd *w, int erase);

static wnd *wnd_new(void)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (!windows[i].h) {
            wnd *w = &windows[i];
            memset(w, 0, sizeof *w);
            wnd_gen = (wnd_gen + 1) & 0xff;
            w->h = (HANDLE)(uintptr_t)(0x10000 + i * 4 + (uintptr_t)wnd_gen * 0x100000);
            return w;
        }
    return NULL;
}

static void activate(HANDLE hwnd);
WINAPI HANDLE user32_SetFocus(HANDLE hwnd);

static HANDLE create_window(DWORD ex, const WCHAR *cls_name, const WCHAR *title, DWORD style, int x, int y, int cx,
                            int cy, HANDLE parent, HANDLE menu, HANDLE inst, void *param)
{
    gui_lock();
    builtins();
    wclass *c = class_find_w(cls_name);
    if (!c) {
        gui_unlock();
        set_error(ERROR_CANNOT_FIND_WND_CLASS);
        return NULL;
    }
    if ((style & WS_CHILD) && !W(parent)) {
        gui_unlock();
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    wnd *w = wnd_new();
    if (!w) {
        gui_unlock();
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    w->cls = c;
    w->proc = c->proc;
    w->unicode = c->unicode;
    w->style = style;
    w->exstyle = ex;
    if (style & WS_CHILD) {
        w->parent = parent;
        w->id = (uintptr_t)menu;
    } else {
        w->owner = parent;
        if (!(style & WS_POPUP)) w->style |= WS_CAPTION;   /* WS_OVERLAPPED always has a caption */
    }
    w->inst = inst;
    if (c->wnd_extra) {
        w->extra = calloc(1, (size_t)c->wnd_extra);
        w->nextra = w->extra ? c->wnd_extra : 0;
    }
    if (title && !is_atom(title)) {
        size_t n = wlen(title);
        w->title = malloc((n + 1) * 2);
        if (w->title) memcpy(w->title, title, (n + 1) * 2);
    }
    if (!(style & WS_CHILD)) {
        if (cx == CW_USEDEFAULT) {
            cx = 800;
            cy = 600;
        }
        if (x == CW_USEDEFAULT) {
            x = (screen_w - cx) / 2;
            y = (screen_h - cy) / 2;
        }
    } else {
        if (x == CW_USEDEFAULT) x = y = 0;
        if (cx == CW_USEDEFAULT) cx = cy = 0;
    }
    w->x = x;
    w->y = y;
    w->w = cx;
    w->ht = cy;
    set_client(w);
    w->q = my_queue();
    HANDLE h = w->h;
    if (!(style & WS_CHILD)) make_picture(w);
    gui_unlock();

    /* the procedure sees the names as it wants them: call_proc turns
     * these into UTF-8 for an "A" procedure */
    CREATESTRUCTW cs = { param, inst, menu, parent, cy, cx, y, x, (LONG)style, title, cls_name, ex };
    if (!sendm(h, WM_NCCREATE, 0, (LPARAM)&cs)) {
        user32_DestroyWindow(h);
        return NULL;
    }
    calc_nc(h);
    if (sendm(h, WM_CREATE, 0, (LPARAM)&cs) == -1) {
        user32_DestroyWindow(h);
        return NULL;
    }
    gui_lock();
    w = W(h);
    if (w) w->created = 1;
    int cw = w ? w->cw : 0, ch = w ? w->ch : 0;
    gui_unlock();
    if (!w) return NULL;
    sendm(h, WM_SIZE, 0, (LPARAM)((uint32_t)cw | (uint32_t)ch << 16));
    sendm(h, WM_MOVE, 0, (LPARAM)((uint32_t)(x & 0xffff) | (uint32_t)(y & 0xffff) << 16));
    if (style & WS_VISIBLE) {
        gui_lock();
        if ((w = W(h))) w->style &= ~WS_VISIBLE;
        gui_unlock();
        user32_ShowWindow(h, 5);
    }
    return h;
}

WINAPI HANDLE user32_CreateWindowExW(DWORD ex, const WCHAR *cls, const WCHAR *title, DWORD style, int x, int y, int cx,
                                     int cy, HANDLE parent, HANDLE menu, HANDLE inst, void *param)
{
    return create_window(ex, cls, title, style, x, y, cx, cy, parent, menu, inst, param);
}

WINAPI HANDLE user32_CreateWindowExA(DWORD ex, const char *cls, const char *title, DWORD style, int x, int y, int cx,
                                     int cy, HANDLE parent, HANDLE menu, HANDLE inst, void *param)
{
    WCHAR cbuf[80];
    const WCHAR *wc = name_a2w(cls, cbuf, 80);
    WCHAR *wt = title ? u2w(title, -1, NULL) : NULL;
    HANDLE h = create_window(ex, wc, wt, style, x, y, cx, cy, parent, menu, inst, param);
    free(wt);
    return h;
}

static void kill_timers_of(HANDLE hwnd);

WINAPI BOOL user32_DestroyWindow(HANDLE hwnd)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (!w || w->destroying) {
        gui_unlock();
        return w != NULL;
    }
    w->destroying = 1;
    if (w->dw) {
        dw_destroy(w->dw);
        w->dw = NULL;
    }
    w->visible = 0;
    gui_unlock();
    sendm(hwnd, WM_DESTROY, 0, 0);
    /* then the children */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        gui_lock();
        HANDLE c = windows[i].h && windows[i].parent == hwnd && (windows[i].style & WS_CHILD) ? windows[i].h : NULL;
        gui_unlock();
        if (c) user32_DestroyWindow(c);
    }
    /* windows it owns go too */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        gui_lock();
        HANDLE c = windows[i].h && windows[i].owner == hwnd && !(windows[i].style & WS_CHILD) ? windows[i].h : NULL;
        gui_unlock();
        if (c) user32_DestroyWindow(c);
    }
    sendm(hwnd, WM_NCDESTROY, 0, 0);
    kill_timers_of(hwnd);
    gdi_forget_window(hwnd);
    gui_lock();
    w = W(hwnd);
    if (w) {
        /* its messages still waiting go with it */
        queue *q = w->q;
        int k = 0;
        for (int i = 0; q && i < q->n; i++)
            if (q->m[i].hwnd != hwnd) q->m[k++] = q->m[i];
        if (q) q->n = k;
        free(w->title);
        free(w->extra);
        free(w->own);
        memset(w, 0, sizeof *w);
    }
    if (focus_wnd == hwnd) focus_wnd = NULL;
    if (capture_wnd == hwnd) capture_wnd = NULL;
    int was_active = active_wnd == hwnd;
    if (was_active) active_wnd = NULL;
    /* another top-level window of the program becomes active */
    HANDLE next = NULL;
    for (int i = 0; was_active && i < MAX_WINDOWS && !next; i++)
        if (windows[i].h && windows[i].visible && !(windows[i].style & WS_CHILD)) next = windows[i].h;
    gui_unlock();
    if (next) activate(next);
    return TRUE;
}

WINAPI BOOL user32_IsWindow(HANDLE hwnd)
{
    gui_lock();
    BOOL r = W(hwnd) != NULL;
    gui_unlock();
    return r;
}

WINAPI BOOL user32_IsWindowUnicode(HANDLE hwnd)
{
    gui_lock();
    wnd *w = W(hwnd);
    BOOL r = w && w->unicode;
    gui_unlock();
    return r;
}

WINAPI BOOL user32_IsWindowVisible(HANDLE hwnd)
{
    gui_lock();
    wnd *w = W(hwnd);
    BOOL r = w && w->visible;
    while (r && w && (w->style & WS_CHILD) && (w = W(w->parent))) r = w->visible;
    gui_unlock();
    return r;
}

WINAPI BOOL user32_IsWindowEnabled(HANDLE hwnd)
{
    wnd *w = W(hwnd);
    return w && !(w->style & WS_DISABLED);
}

WINAPI BOOL user32_EnableWindow(HANDLE hwnd, BOOL on)
{
    wnd *w = Wset(hwnd);
    if (!w) return FALSE;
    BOOL was_disabled = (w->style & WS_DISABLED) != 0;
    if (on) w->style &= ~WS_DISABLED;
    else w->style |= WS_DISABLED;
    if (was_disabled != !on) {
        sendm(hwnd, WM_ENABLE, (WPARAM)on, 0);
        invalidate_all(w, 1);
    }
    return was_disabled;
}

WINAPI BOOL user32_IsIconic(HANDLE hwnd) { return FALSE; }
WINAPI BOOL user32_IsZoomed(HANDLE hwnd) { return FALSE; }

WINAPI BOOL user32_IsChild(HANDLE parent, HANDLE hwnd)
{
    for (wnd *w = W(hwnd); w && (w->style & WS_CHILD); w = W(w->parent))
        if (w->parent == parent) return TRUE;
    return FALSE;
}

WINAPI HANDLE user32_GetParent(HANDLE hwnd)
{
    wnd *w = Wset(hwnd);
    if (!w) return NULL;
    return (w->style & WS_CHILD) ? w->parent : w->owner;
}

WINAPI HANDLE user32_GetAncestor(HANDLE hwnd, UINT flags)
{
    wnd *w = Wset(hwnd);
    if (!w) return NULL;
    if (flags == 1) return (w->style & WS_CHILD) ? w->parent : DESKTOP;     /* GA_PARENT */
    return top_of(w)->h;                                                     /* GA_ROOT, GA_ROOTOWNER */
}

WINAPI HANDLE user32_GetDesktopWindow(void) { return DESKTOP; }

/* ---- showing, moving, sizing ---- */

static void invalidate_all(wnd *w, int erase)
{
    w->update = (RECT){ 0, 0, w->cw, w->ch };
    w->erase |= erase;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].h && (windows[i].style & WS_CHILD) && windows[i].parent == w->h) invalidate_all(&windows[i], erase);
}

static void activate(HANDLE hwnd)
{
    gui_lock();
    wnd *w = W(hwnd);
    if (!w || active_wnd == hwnd) {
        gui_unlock();
        return;
    }
    HANDLE old = active_wnd;
    active_wnd = hwnd;
    int first = !app_active;
    app_active = 1;
    gui_unlock();
    if (old) {
        sendm(old, WM_NCACTIVATE, FALSE, 0);
        sendm(old, WM_ACTIVATE, 0, (LPARAM)hwnd);
    }
    if (first) sendm(hwnd, WM_ACTIVATEAPP, TRUE, 0);
    sendm(hwnd, WM_NCACTIVATE, TRUE, 0);
    LRESULT r = sendm(hwnd, WM_ACTIVATE, 1, (LPARAM)old);   /* WA_ACTIVE */
    (void)r;
    gui_lock();
    int keep = focus_wnd && top_of(W(focus_wnd)) && top_of(W(focus_wnd))->h == hwnd;
    gui_unlock();
    if (!keep) user32_SetFocus(hwnd);
}

WINAPI BOOL user32_ShowWindow(HANDLE hwnd, int cmd)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (!w) {
        gui_unlock();
        return FALSE;
    }
    BOOL was = w->visible;
    int show = cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINIMIZED && cmd != SW_SHOWMINNOACTIVE;
    if (cmd == SW_SHOWMINIMIZED || cmd == SW_MINIMIZE || cmd == SW_SHOWMINNOACTIVE) {
        /* no minimizing here: it stays as it is */
        gui_unlock();
        return was;
    }
    if (show == was) {
        gui_unlock();
        if (show && cmd != SW_SHOWNOACTIVATE && cmd != SW_SHOWNA && !(W(hwnd)->style & WS_CHILD)) activate(hwnd);
        return was;
    }
    gui_unlock();
    sendm(hwnd, WM_SHOWWINDOW, (WPARAM)show, 0);
    gui_lock();
    if (!(w = W(hwnd))) {
        gui_unlock();
        return was;
    }
    w->visible = show;
    if (show) w->style |= WS_VISIBLE;
    else w->style &= ~WS_VISIBLE;
    int child = (w->style & WS_CHILD) != 0;
    if (!child) {
        if (show) make_picture(w);
        else if (w->dw) {
            dw_destroy(w->dw);
            w->dw = NULL;
            make_picture(w);
        }
    }
    if (show) invalidate_all(w, 1);
    else if (child && W(w->parent)) {
        /* what it covered is the parent's to paint again */
        wnd *p = W(w->parent);
        RECT r = { w->x, w->y, w->x + w->w, w->y + w->ht };
        rect_union(&p->update, &r);
        p->erase = 1;
    }
    gui_unlock();
    if (show && !child && cmd != SW_SHOWNOACTIVATE && cmd != SW_SHOWNA) activate(hwnd);
    if (!show && hwnd == active_wnd) {
        gui_lock();
        active_wnd = NULL;
        gui_unlock();
    }
    return was;
}

WINAPI BOOL user32_ShowWindowAsync(HANDLE hwnd, int cmd) { return user32_ShowWindow(hwnd, cmd); }

/* SetWindowPos's work: WM_WINDOWPOSCHANGING lets the window change the
 * place, then the frame is asked for again if the size or the frame
 * changed, and WM_WINDOWPOSCHANGED tells it (DefWindowProc turns that
 * into WM_SIZE and WM_MOVE) */
static void move_size(HANDLE hwnd, HANDLE after, int x, int y, int cx, int cy, UINT flags)
{
    gui_lock();
    wnd *w = W(hwnd);
    if (!w) {
        gui_unlock();
        return;
    }
    WINDOWPOS pos = { hwnd, after, x, y, cx, cy, flags };
    if (flags & SWP_NOMOVE) {
        pos.x = w->x;
        pos.y = w->y;
    }
    if (flags & SWP_NOSIZE) {
        pos.cx = w->w;
        pos.cy = w->ht;
    }
    gui_unlock();
    sendm(hwnd, WM_WINDOWPOSCHANGING, 0, (LPARAM)&pos);
    int move = !(pos.flags & SWP_NOMOVE), size = !(pos.flags & SWP_NOSIZE);
    gui_lock();
    w = W(hwnd);
    if (!w) {
        gui_unlock();
        return;
    }
    int old_cw = w->cw, old_ch = w->ch, oldx = w->x, oldy = w->y, old_w = w->w, old_h = w->ht;
    if (move) {
        w->x = pos.x;
        w->y = pos.y;
    }
    if (size) {
        w->w = pos.cx < 0 ? 0 : pos.cx;
        w->ht = pos.cy < 0 ? 0 : pos.cy;
        set_client(w);
    }
    int reframe = (size && (w->w != old_w || w->ht != old_h)) || (flags & SWP_FRAMECHANGED);
    gui_unlock();
    if (reframe) calc_nc(hwnd);
    gui_lock();
    w = W(hwnd);
    if (!w) {
        gui_unlock();
        return;
    }
    int resized = w->cw != old_cw || w->ch != old_ch;
    int moved = w->x != oldx || w->y != oldy;
    if (resized && !(w->style & WS_CHILD)) make_picture(w);
    if (resized || (moved && (w->style & WS_CHILD))) {
        invalidate_all(w, 1);
        if ((w->style & WS_CHILD) && W(w->parent)) invalidate_all(W(w->parent), 1);
    }
    pos.x = w->x;
    pos.y = w->y;
    pos.cx = w->w;
    pos.cy = w->ht;
    gui_unlock();
    pos.flags = (pos.flags & ~(SWP_NOCLIENTSIZE | SWP_NOCLIENTMOVE)) | (resized ? 0 : SWP_NOCLIENTSIZE) |
                (moved ? 0 : SWP_NOCLIENTMOVE);
    if (!resized) pos.flags |= SWP_NOSIZE;
    if (!moved) pos.flags |= SWP_NOMOVE;
    if (resized || moved || (flags & SWP_FRAMECHANGED)) sendm(hwnd, WM_WINDOWPOSCHANGED, 0, (LPARAM)&pos);
}

WINAPI BOOL user32_MoveWindow(HANDLE hwnd, int x, int y, int cx, int cy, BOOL repaint)
{
    if (!Wset(hwnd)) return FALSE;
    move_size(hwnd, NULL, x, y, cx, cy, 0);
    return TRUE;
}

WINAPI BOOL user32_SetWindowPos(HANDLE hwnd, HANDLE after, int x, int y, int cx, int cy, UINT flags)
{
    if (!Wset(hwnd)) return FALSE;
    move_size(hwnd, after, x, y, cx, cy, flags);
    if (flags & SWP_SHOWWINDOW) user32_ShowWindow(hwnd, (flags & SWP_NOACTIVATE) ? SW_SHOWNA : 5);
    if (flags & SWP_HIDEWINDOW) user32_ShowWindow(hwnd, SW_HIDE);
    return TRUE;
}

WINAPI BOOL user32_GetClientRect(HANDLE hwnd, RECT *r)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (w) *r = (RECT){ 0, 0, w->cw, w->ch };
    else if (hwnd == DESKTOP) *r = (RECT){ 0, 0, screen_w, screen_h };
    gui_unlock();
    return w || hwnd == DESKTOP;
}

/* a window's place on the screen */
static void screen_origin(wnd *w, int *x, int *y)
{
    wnd *t = top_of(w);
    int px, py;
    in_picture(w, &px, &py);
    int l, tt, r, b;
    win_insets(t, &l, &tt, &r, &b);
    *x = t->x + l + px;
    *y = t->y + tt + py;
}

WINAPI BOOL user32_GetWindowRect(HANDLE hwnd, RECT *r)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (w) {
        int x, y;
        screen_origin(w, &x, &y);
        int l, t, rr, b;
        win_insets(w, &l, &t, &rr, &b);
        *r = (RECT){ x - l, y - t, x - l + w->w, y - t + w->ht };
    } else if (hwnd == DESKTOP) {
        *r = (RECT){ 0, 0, screen_w, screen_h };
    }
    gui_unlock();
    return w || hwnd == DESKTOP;
}

WINAPI BOOL user32_ClientToScreen(HANDLE hwnd, POINT *p)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (w) {
        int x, y;
        screen_origin(w, &x, &y);
        p->x += x;
        p->y += y;
    }
    gui_unlock();
    return w != NULL;
}

WINAPI BOOL user32_ScreenToClient(HANDLE hwnd, POINT *p)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (w) {
        int x, y;
        screen_origin(w, &x, &y);
        p->x -= x;
        p->y -= y;
    }
    gui_unlock();
    return w != NULL;
}

WINAPI int user32_MapWindowPoints(HANDLE from, HANDLE to, POINT *pts, UINT n)
{
    int fx = 0, fy = 0, tx = 0, ty = 0;
    gui_lock();
    wnd *f = W(from), *t = W(to);
    if (f) screen_origin(f, &fx, &fy);
    if (t) screen_origin(t, &tx, &ty);
    gui_unlock();
    for (UINT i = 0; i < n; i++) {
        pts[i].x += fx - tx;
        pts[i].y += fy - ty;
    }
    return (int)(((fy - ty) & 0xffff) << 16 | ((fx - tx) & 0xffff));
}

WINAPI BOOL user32_AdjustWindowRectEx(RECT *r, DWORD style, BOOL menu, DWORD ex)
{
    if (!(style & (WS_CHILD | WS_POPUP))) style |= WS_CAPTION;
    int l, t, rr, b;
    insets(style, ex, menu, &l, &t, &rr, &b);
    r->left -= l;
    r->top -= t;
    r->right += rr;
    r->bottom += b;
    return TRUE;
}

WINAPI BOOL user32_AdjustWindowRect(RECT *r, DWORD style, BOOL menu) { return user32_AdjustWindowRectEx(r, style, menu, 0); }

WINAPI BOOL user32_AdjustWindowRectExForDpi(RECT *r, DWORD style, BOOL menu, DWORD ex, UINT dpi)
{
    return user32_AdjustWindowRectEx(r, style, menu, ex);
}

/* ---- titles ---- */

static void set_title(wnd *w, const WCHAR *t)
{
    free(w->title);
    w->title = NULL;
    if (t) {
        size_t n = wlen(t);
        w->title = malloc((n + 1) * 2);
        if (w->title) memcpy(w->title, t, (n + 1) * 2);
    }
    if (w->dw) {
        char *u = w->title ? w2u(w->title, -1) : NULL;
        dw_set_title(w->dw, u ? u : "");
        free(u);
    }
    if (w->cls && w->cls->builtin) invalidate_all(w, 1);
}

WINAPI BOOL user32_SetWindowTextW(HANDLE hwnd, const WCHAR *t)
{
    if (!Wset(hwnd)) return FALSE;
    return (BOOL)sendm(hwnd, WM_SETTEXT, 0, (LPARAM)t);
}

WINAPI BOOL user32_SetWindowTextA(HANDLE hwnd, const char *t)
{
    WCHAR *w = t ? u2w(t, -1, NULL) : NULL;
    BOOL r = user32_SetWindowTextW(hwnd, w);
    free(w);
    return r;
}

WINAPI int user32_GetWindowTextW(HANDLE hwnd, WCHAR *buf, int n)
{
    if (!Wset(hwnd) || n <= 0) return 0;
    return (int)sendm(hwnd, WM_GETTEXT, (WPARAM)n, (LPARAM)buf);
}

WINAPI int user32_GetWindowTextLengthW(HANDLE hwnd)
{
    if (!Wset(hwnd)) return 0;
    return (int)sendm(hwnd, WM_GETTEXTLENGTH, 0, 0);
}

WINAPI int user32_GetWindowTextA(HANDLE hwnd, char *buf, int n)
{
    if (n <= 0) return 0;
    WCHAR *w = calloc((size_t)n + 1, 2);
    if (!w) return 0;
    int k = user32_GetWindowTextW(hwnd, w, n);
    int bad;
    size_t m = utf16_to_utf8(w, (size_t)k, buf, (size_t)n - 1, &bad);
    buf[m] = 0;
    free(w);
    return (int)m;
}

WINAPI int user32_GetWindowTextLengthA(HANDLE hwnd)
{
    wnd *w = Wset(hwnd);
    if (!w || !w->title) return 0;
    char *u = w2u(w->title, -1);
    int n = u ? (int)strlen(u) : 0;
    free(u);
    return n;
}

WINAPI int user32_GetClassNameW(HANDLE hwnd, WCHAR *buf, int n)
{
    wnd *w = Wset(hwnd);
    if (!w || n <= 0) return 0;
    int k = (int)wlen(w->cls->name);
    if (k > n - 1) k = n - 1;
    memcpy(buf, w->cls->name, (size_t)k * 2);
    buf[k] = 0;
    return k;
}

WINAPI int user32_GetClassNameA(HANDLE hwnd, char *buf, int n)
{
    wnd *w = Wset(hwnd);
    if (!w || n <= 0) return 0;
    int bad;
    size_t k = utf16_to_utf8(w->cls->name, wlen(w->cls->name), buf, (size_t)n - 1, &bad);
    buf[k] = 0;
    return (int)k;
}

/* ---- window data ---- */

static LONG_PTR get_long(HANDLE hwnd, int i)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    LONG_PTR r = 0;
    if (w) {
        switch (i) {
        case GWLP_WNDPROC: r = (LONG_PTR)w->proc; break;
        case GWLP_HINSTANCE: r = (LONG_PTR)w->inst; break;
        case GWLP_HWNDPARENT: r = (LONG_PTR)((w->style & WS_CHILD) ? w->parent : w->owner); break;
        case GWLP_ID: r = (LONG_PTR)w->id; break;
        case GWL_STYLE: r = (LONG)w->style; break;
        case GWL_EXSTYLE: r = (LONG)w->exstyle; break;
        case GWLP_USERDATA: r = w->userdata; break;
        default:
            if (i >= 0 && i + 8 <= w->nextra) memcpy(&r, w->extra + i, 8);
            else if (i >= 0 && i + 4 <= w->nextra) {
                LONG v;
                memcpy(&v, w->extra + i, 4);
                r = v;
            } else set_error(ERROR_INVALID_PARAMETER);
        }
    }
    gui_unlock();
    return r;
}

static LONG_PTR set_long(HANDLE hwnd, int i, LONG_PTR v, int size, int unicode)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    LONG_PTR old = 0;
    if (w) {
        switch (i) {
        case GWLP_WNDPROC:
            old = (LONG_PTR)w->proc;
            w->proc = (WNDPROC)v;
            w->unicode = unicode;
            break;
        case GWLP_HINSTANCE: old = (LONG_PTR)w->inst; w->inst = (HANDLE)v; break;
        case GWLP_HWNDPARENT: old = (LONG_PTR)w->owner; w->owner = (HANDLE)v; break;
        case GWLP_ID: old = (LONG_PTR)w->id; w->id = (uintptr_t)v; break;
        case GWL_STYLE: {
            old = (LONG)w->style;
            DWORD keep = w->style & WS_VISIBLE;
            w->style = ((DWORD)v & ~WS_VISIBLE) | keep;
            set_client(w);
            break;
        }
        case GWL_EXSTYLE: old = (LONG)w->exstyle; w->exstyle = (DWORD)v; set_client(w); break;
        case GWLP_USERDATA: old = w->userdata; w->userdata = v; break;
        default:
            if (i >= 0 && i + size <= w->nextra) {
                if (size == 8) {
                    memcpy(&old, w->extra + i, 8);
                    memcpy(w->extra + i, &v, 8);
                } else {
                    LONG o, n = (LONG)v;
                    memcpy(&o, w->extra + i, 4);
                    memcpy(w->extra + i, &n, 4);
                    old = o;
                }
            } else {
                set_error(ERROR_INVALID_PARAMETER);
            }
        }
    }
    gui_unlock();
    return old;
}

WINAPI LONG_PTR user32_GetWindowLongPtrW(HANDLE hwnd, int i) { return get_long(hwnd, i); }
WINAPI LONG_PTR user32_GetWindowLongPtrA(HANDLE hwnd, int i) { return get_long(hwnd, i); }
WINAPI LONG user32_GetWindowLongW(HANDLE hwnd, int i) { return (LONG)get_long(hwnd, i); }
WINAPI LONG user32_GetWindowLongA(HANDLE hwnd, int i) { return (LONG)get_long(hwnd, i); }
WINAPI LONG_PTR user32_SetWindowLongPtrW(HANDLE hwnd, int i, LONG_PTR v) { return set_long(hwnd, i, v, 8, 1); }
WINAPI LONG_PTR user32_SetWindowLongPtrA(HANDLE hwnd, int i, LONG_PTR v) { return set_long(hwnd, i, v, 8, 0); }
WINAPI LONG user32_SetWindowLongW(HANDLE hwnd, int i, LONG v) { return (LONG)set_long(hwnd, i, v, 4, 1); }
WINAPI LONG user32_SetWindowLongA(HANDLE hwnd, int i, LONG v) { return (LONG)set_long(hwnd, i, v, 4, 0); }

WINAPI ULONG_PTR user32_GetClassLongPtrW(HANDLE hwnd, int i)
{
    wnd *w = Wset(hwnd);
    if (!w) return 0;
    switch (i) {
    case GCLP_HBRBACKGROUND: return (ULONG_PTR)w->cls->brush;
    case GCLP_HCURSOR: return (ULONG_PTR)w->cls->cursor;
    case GCLP_HICON: return (ULONG_PTR)w->cls->icon;
    case GCLP_WNDPROC: return (ULONG_PTR)w->cls->proc;
    case GCL_STYLE: return w->cls->style;
    }
    return 0;
}

WINAPI ULONG_PTR user32_SetClassLongPtrW(HANDLE hwnd, int i, LONG_PTR v)
{
    wnd *w = Wset(hwnd);
    if (!w) return 0;
    ULONG_PTR old = user32_GetClassLongPtrW(hwnd, i);
    switch (i) {
    case GCLP_HBRBACKGROUND: w->cls->brush = (HANDLE)v; break;
    case GCLP_HCURSOR: w->cls->cursor = (HANDLE)v; break;
    case GCLP_HICON: w->cls->icon = (HANDLE)v; break;
    case GCL_STYLE: w->cls->style = (UINT)v; break;
    }
    return old;
}

WINAPI DWORD user32_GetClassLongW(HANDLE hwnd, int i) { return (DWORD)user32_GetClassLongPtrW(hwnd, i); }
WINAPI ULONG_PTR user32_GetClassLongPtrA(HANDLE hwnd, int i) { return user32_GetClassLongPtrW(hwnd, i); }
WINAPI ULONG_PTR user32_SetClassLongPtrA(HANDLE hwnd, int i, LONG_PTR v) { return user32_SetClassLongPtrW(hwnd, i, v); }

WINAPI DWORD user32_SetClassLongW(HANDLE hwnd, int i, LONG v) { return (DWORD)user32_SetClassLongPtrW(hwnd, i, v); }
WINAPI DWORD user32_SetClassLongA(HANDLE hwnd, int i, LONG v) { return (DWORD)user32_SetClassLongPtrW(hwnd, i, v); }
WINAPI DWORD user32_GetClassLongA(HANDLE hwnd, int i) { return (DWORD)user32_GetClassLongPtrW(hwnd, i); }

/* A top-level window (parent NULL), or a child of parent, after `after`,
   with the class and title asked for (either may be left out). */
WINAPI HANDLE user32_FindWindowExW(HANDLE parent, HANDLE after, const WCHAR *cls, const WCHAR *title)
{
    HANDLE found = NULL;
    gui_lock();
    int i = 0;
    if (after)
        for (; i < MAX_WINDOWS; i++)
            if (windows[i].h == after) { i++; break; }
    for (; i < MAX_WINDOWS && !found; i++) {
        wnd *w = &windows[i];
        if (!w->h) continue;
        if (parent ? w->parent != parent : (w->style & WS_CHILD) != 0) continue;
        if (cls && !(is_atom(cls) ? w->cls->atom == (ATOM)(uintptr_t)cls : wcieq(w->cls->name, cls))) continue;
        if (title && !(w->title ? wcieq(w->title, title) : !*title)) continue;
        found = w->h;
    }
    gui_unlock();
    if (!found) set_error(ERROR_FILE_NOT_FOUND);
    return found;
}

WINAPI HANDLE user32_FindWindowExA(HANDLE parent, HANDLE after, const char *cls, const char *title)
{
    WCHAR c[80], t[256];
    return user32_FindWindowExW(parent, after, name_a2w(cls, c, 80), title ? name_a2w(title, t, 256) : NULL);
}

WINAPI HANDLE user32_FindWindowW(const WCHAR *cls, const WCHAR *title)
{
    return user32_FindWindowExW(NULL, NULL, cls, title);
}

WINAPI HANDLE user32_FindWindowA(const char *cls, const char *title)
{
    return user32_FindWindowExA(NULL, NULL, cls, title);
}

WINAPI HANDLE user32_GetLastActivePopup(HANDLE hwnd)
{
    return hwnd;
}

/* Menus: Ditto's windows have no menu bars or popup menus yet.  A menu
   is a handle that takes items and shows nothing; tracking a popup
   chooses nothing, as when the user clicks away from it. */
static int menu_next = 0x7100;

WINAPI HANDLE user32_CreatePopupMenu(void) { return (HANDLE)(intptr_t)__atomic_fetch_add(&menu_next, 1, __ATOMIC_RELAXED); }
WINAPI HANDLE user32_CreateMenu(void) { return user32_CreatePopupMenu(); }
WINAPI BOOL user32_DestroyMenu(HANDLE m) { return m != NULL; }
WINAPI BOOL user32_AppendMenuW(HANDLE m, UINT flags, uintptr_t id, const WCHAR *item) { return m != NULL; }
WINAPI BOOL user32_AppendMenuA(HANDLE m, UINT flags, uintptr_t id, const char *item) { return m != NULL; }
WINAPI BOOL user32_TrackPopupMenu(HANDLE m, UINT flags, int x, int y, int r, HANDLE hwnd, const void *rc) { return FALSE; }
WINAPI BOOL user32_TrackPopupMenuEx(HANDLE m, UINT flags, int x, int y, HANDLE hwnd, const void *tpm) { return FALSE; }
WINAPI HANDLE user32_GetSystemMenu(HANDLE hwnd, BOOL revert) { return revert ? NULL : user32_CreatePopupMenu(); }
WINAPI BOOL user32_EnableMenuItem(HANDLE m, UINT id, UINT flags) { return 0; }   /* the item was enabled */
WINAPI BOOL user32_DeleteMenu(HANDLE m, UINT pos, UINT flags) { return m != NULL; }
WINAPI BOOL user32_RemoveMenu(HANDLE m, UINT pos, UINT flags) { return m != NULL; }

/* Hooks: none are called yet; a hook handle is given so the program can
   take it out again. */
static int hook_next = 0x7300;

WINAPI HANDLE user32_SetWindowsHookExW(int id, void *proc, HANDLE inst, DWORD tid)
{
    return (HANDLE)(intptr_t)__atomic_fetch_add(&hook_next, 1, __ATOMIC_RELAXED);
}

WINAPI HANDLE user32_SetWindowsHookExA(int id, void *proc, HANDLE inst, DWORD tid)
{
    return user32_SetWindowsHookExW(id, proc, inst, tid);
}

WINAPI BOOL user32_UnhookWindowsHookEx(HANDLE h) { return h != NULL; }
WINAPI LRESULT user32_CallNextHookEx(HANDLE h, int code, WPARAM wp, LPARAM lp) { return 0; }

/* Logging off, restarting and shutting down are the user's to do */
WINAPI BOOL user32_ExitWindowsEx(UINT flags, DWORD reason)
{
    set_error(1314);                    /* ERROR_PRIVILEGE_NOT_HELD */
    return FALSE;
}

/* ---- dialogs' children ---- */

WINAPI HANDLE user32_GetDlgItem(HANDLE dlg, int id)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].h && (windows[i].style & WS_CHILD) && windows[i].parent == dlg && (int)windows[i].id == id)
            return windows[i].h;
    return NULL;
}

WINAPI int user32_GetDlgCtrlID(HANDLE hwnd)
{
    wnd *w = Wset(hwnd);
    return w && (w->style & WS_CHILD) ? (int)w->id : 0;
}

WINAPI BOOL user32_SetDlgItemTextW(HANDLE dlg, int id, const WCHAR *t)
{
    return user32_SetWindowTextW(user32_GetDlgItem(dlg, id), t);
}

WINAPI UINT user32_GetDlgItemTextW(HANDLE dlg, int id, WCHAR *buf, int n)
{
    return (UINT)user32_GetWindowTextW(user32_GetDlgItem(dlg, id), buf, n);
}

WINAPI LRESULT user32_SendDlgItemMessageW(HANDLE dlg, int id, UINT msg, WPARAM wp, LPARAM lp)
{
    return user32_SendMessageW(user32_GetDlgItem(dlg, id), msg, wp, lp);
}

WINAPI BOOL user32_CheckDlgButton(HANDLE dlg, int id, UINT check)
{
    user32_SendDlgItemMessageW(dlg, id, 0x00F1, check, 0);   /* BM_SETCHECK */
    return TRUE;
}

WINAPI UINT user32_IsDlgButtonChecked(HANDLE dlg, int id)
{
    return (UINT)user32_SendDlgItemMessageW(dlg, id, 0x00F0, 0, 0);   /* BM_GETCHECK */
}

/* ---- focus, activation, capture ---- */

WINAPI HANDLE user32_SetFocus(HANDLE hwnd)
{
    gui_lock();
    HANDLE old = focus_wnd;
    if (hwnd && !W(hwnd)) {
        gui_unlock();
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    if (old == hwnd) {
        gui_unlock();
        return old;
    }
    focus_wnd = hwnd;
    gui_unlock();
    if (old && W(old)) sendm(old, WM_KILLFOCUS, (WPARAM)hwnd, 0);
    if (hwnd) sendm(hwnd, WM_SETFOCUS, (WPARAM)old, 0);
    return old;
}

WINAPI HANDLE user32_GetFocus(void) { return focus_wnd; }
WINAPI HANDLE user32_GetActiveWindow(void) { return active_wnd; }
WINAPI HANDLE user32_GetForegroundWindow(void) { return active_wnd; }

WINAPI HANDLE user32_SetActiveWindow(HANDLE hwnd)
{
    HANDLE old = active_wnd;
    activate(hwnd);
    return old;
}

WINAPI BOOL user32_AllowSetForegroundWindow(DWORD pid)
{
    return TRUE;
}

WINAPI BOOL user32_LockSetForegroundWindow(UINT code)
{
    return TRUE;
}

/* Windows belong to this process; the thread is the one that made them,
   which for a program's windows here is its main thread. */
WINAPI DWORD user32_GetWindowThreadProcessId(HANDLE hwnd, DWORD *pid)
{
    gui_lock();
    wnd *w = W(hwnd);
    DWORD tid = w ? (w->q ? (DWORD)w->q->tid : (DWORD)getpid()) : 0;
    gui_unlock();
    if (!w) {
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return 0;
    }
    if (pid) *pid = (DWORD)getpid();
    return tid;
}

WINAPI BOOL user32_SetForegroundWindow(HANDLE hwnd)
{
    activate(hwnd);
    return TRUE;
}

WINAPI BOOL user32_BringWindowToTop(HANDLE hwnd)
{
    activate(hwnd);
    return TRUE;
}

WINAPI HANDLE user32_SetCapture(HANDLE hwnd)
{
    HANDLE old = capture_wnd;
    capture_wnd = hwnd;
    return old;
}

WINAPI BOOL user32_ReleaseCapture(void)
{
    HANDLE old = capture_wnd;
    capture_wnd = NULL;
    if (old && W(old)) sendm(old, WM_CAPTURECHANGED, 0, 0);
    return TRUE;
}

WINAPI HANDLE user32_GetCapture(void) { return capture_wnd; }

/* ---- the keyboard ---- */

static uint8_t keys[256];               /* 0x80 down, 0x01 toggled (Caps Lock) */
static uint8_t async_pressed[256];

/* Linux key code -> virtual key, and whether it is an "extended" key */
static const uint8_t vk_of_code[128] = {
    [1] = 0x1B, [2] = '1', [3] = '2', [4] = '3', [5] = '4', [6] = '5', [7] = '6', [8] = '7', [9] = '8',
    [10] = '9', [11] = '0', [12] = 0xBD, [13] = 0xBB, [14] = 0x08, [15] = 0x09, [16] = 'Q', [17] = 'W',
    [18] = 'E', [19] = 'R', [20] = 'T', [21] = 'Y', [22] = 'U', [23] = 'I', [24] = 'O', [25] = 'P',
    [26] = 0xDB, [27] = 0xDD, [28] = 0x0D, [29] = 0x11, [30] = 'A', [31] = 'S', [32] = 'D', [33] = 'F',
    [34] = 'G', [35] = 'H', [36] = 'J', [37] = 'K', [38] = 'L', [39] = 0xBA, [40] = 0xDE, [41] = 0xC0,
    [42] = 0x10, [43] = 0xDC, [44] = 'Z', [45] = 'X', [46] = 'C', [47] = 'V', [48] = 'B', [49] = 'N',
    [50] = 'M', [51] = 0xBC, [52] = 0xBE, [53] = 0xBF, [54] = 0x10, [55] = 0x6A, [56] = 0x12, [57] = 0x20,
    [58] = 0x14, [59] = 0x70, [60] = 0x71, [61] = 0x72, [62] = 0x73, [63] = 0x74, [64] = 0x75, [65] = 0x76,
    [66] = 0x77, [67] = 0x78, [68] = 0x79, [69] = 0x90, [70] = 0x91, [71] = 0x67, [72] = 0x68, [73] = 0x69,
    [74] = 0x6D, [75] = 0x64, [76] = 0x65, [77] = 0x66, [78] = 0x6B, [79] = 0x61, [80] = 0x62, [81] = 0x63,
    [82] = 0x60, [83] = 0x6E, [87] = 0x7A, [88] = 0x7B, [96] = 0x0D, [97] = 0x11, [98] = 0x6F, [99] = 0x2C,
    [100] = 0x12, [102] = 0x24, [103] = 0x26, [104] = 0x21, [105] = 0x25, [106] = 0x27, [107] = 0x23,
    [108] = 0x28, [109] = 0x22, [110] = 0x2D, [111] = 0x2E, [119] = 0x13, [122] = 0x15, [123] = 0x19,
    [125] = 0x5B, [126] = 0x5C, [127] = 0x5D,
};

/* the PC scan code (set 1) of a Linux key code; 0x100 marks extended keys */
static unsigned scan_of_code(unsigned code)
{
    static const struct {
        uint8_t code, scan;
    } ext[] = { { 96, 0x1C }, { 97, 0x1D }, { 98, 0x35 }, { 99, 0x37 }, { 100, 0x38 }, { 102, 0x47 }, { 103, 0x48 },
                { 104, 0x49 }, { 105, 0x4B }, { 106, 0x4D }, { 107, 0x4F }, { 108, 0x50 }, { 109, 0x51 },
                { 110, 0x52 }, { 111, 0x53 }, { 125, 0x5B }, { 126, 0x5C }, { 127, 0x5D } };
    if (code < 89) return code;
    for (size_t i = 0; i < sizeof ext / sizeof *ext; i++)
        if (ext[i].code == code) return 0x100 | ext[i].scan;
    return 0;
}

static unsigned code_of_vk(unsigned vk, int *ext)
{
    *ext = 0;
    for (unsigned c = 1; c < 128; c++)
        if (vk_of_code[c] == vk) {
            unsigned s = scan_of_code(c);
            *ext = (s & 0x100) != 0;
            /* the left one of a pair, and the main keyboard's Enter */
            return c;
        }
    return 0;
}

static void key_state(unsigned vk, unsigned code, int down)
{
    unsigned side = 0;
    if (vk == VK_SHIFT) side = code == 54 ? VK_RSHIFT : VK_LSHIFT;
    if (vk == VK_CONTROL) side = code == 97 ? VK_RCONTROL : VK_LCONTROL;
    if (vk == VK_MENU) side = code == 100 ? VK_RMENU : VK_LMENU;
    if (down) {
        if (!(keys[vk] & 0x80)) keys[vk] ^= 1;
        keys[vk] |= 0x80;
        async_pressed[vk] = 1;
        if (side) keys[side] |= 0x80;
    } else {
        keys[vk] &= (uint8_t)~0x80;
        if (side) keys[side] &= (uint8_t)~0x80;
        if (side) {
            /* the pair's key is up when both sides are */
            unsigned other = side ^ 1;
            if (keys[other] & 0x80) keys[vk] |= 0x80;
        }
    }
}

/* GetKeyState answers for the time of the message being handled: each
 * thread's copy of the keys follows the key messages it takes out of its
 * queue, so in WM_KEYDOWN for B, Shift reads as down even if it has
 * been let go since.  A thread that has taken none sees the keys as they
 * are now. */
static __thread uint8_t sync_keys[256];
static __thread int sync_used;

static void sync_key_message(const MSG *m)
{
    if (m->message < 0x100 || m->message > 0x105 || m->message == 0x102 || m->message == 0x103) return;
    if (!sync_used) {
        memcpy(sync_keys, keys, 256);
        sync_used = 1;
    }
    unsigned vk = (unsigned)m->wParam & 255;
    int down = m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN;
    unsigned scan = (unsigned)(m->lParam >> 16) & 255, ext = (unsigned)(m->lParam >> 24) & 1;
    unsigned side = 0;
    if (vk == VK_SHIFT) side = scan == 0x36 ? VK_RSHIFT : VK_LSHIFT;
    if (vk == VK_CONTROL) side = ext ? VK_RCONTROL : VK_LCONTROL;
    if (vk == VK_MENU) side = ext ? VK_RMENU : VK_LMENU;
    if (down) {
        if (!(sync_keys[vk] & 0x80)) sync_keys[vk] ^= 1;
        sync_keys[vk] |= 0x80;
        if (side) sync_keys[side] |= 0x80;
    } else {
        sync_keys[vk] &= (uint8_t)~0x80;
        if (side) {
            sync_keys[side] &= (uint8_t)~0x80;
            if (sync_keys[side ^ 1] & 0x80) sync_keys[vk] |= 0x80;
        }
    }
}

WINAPI short user32_GetKeyState(int vk)
{
    uint8_t k = sync_used ? sync_keys[vk & 255] : keys[vk & 255];
    if ((vk & 255) <= 6 && (vk & 255) != 3) k = (k & 1) | (keys[vk & 255] & 0x80);    /* mouse buttons: now */
    return (short)((k & 0x80 ? 0x8000 : 0) | (k & 1));
}

WINAPI short user32_GetAsyncKeyState(int vk)
{
    uint8_t k = keys[vk & 255];
    short r = (short)((k & 0x80 ? 0x8000 : 0) | async_pressed[vk & 255]);
    async_pressed[vk & 255] = 0;
    return r;
}

WINAPI BOOL user32_GetKeyboardState(BYTE *out)
{
    memcpy(out, sync_used ? sync_keys : keys, 256);
    return TRUE;
}

WINAPI BOOL user32_SetKeyboardState(const BYTE *in)
{
    memcpy(keys, in, 256);
    memcpy(sync_keys, in, 256);
    return TRUE;
}

WINAPI UINT user32_MapVirtualKeyW(UINT code, UINT type)
{
    int ext;
    switch (type) {
    case 0: /* MAPVK_VK_TO_VSC */
    case 4: {
        unsigned c = code_of_vk(code, &ext);
        return scan_of_code(c) & 0xff;
    }
    case 1: /* MAPVK_VSC_TO_VK */
    case 3:
        return code < 128 ? vk_of_code[code] : 0;
    case 2: /* MAPVK_VK_TO_CHAR */
        if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9') || code == ' ') return code;
        return 0;
    }
    return 0;
}

WINAPI UINT user32_MapVirtualKeyA(UINT code, UINT type) { return user32_MapVirtualKeyW(code, type); }

/* what a key types on a US keyboard, for keys with no text from the window system */
static WCHAR char_of_vk(unsigned vk)
{
    int shift = (keys[VK_SHIFT] & 0x80) != 0, caps = keys[VK_CAPITAL] & 1, ctrl = (keys[VK_CONTROL] & 0x80) != 0;
    if (vk >= 'A' && vk <= 'Z') {
        if (ctrl) return (WCHAR)(vk - 'A' + 1);
        return (WCHAR)((shift ^ caps) ? vk : vk + 32);
    }
    if (vk >= '0' && vk <= '9') return shift ? (WCHAR)(")!@#$%^&*("[vk - '0']) : (WCHAR)vk;
    switch (vk) {
    case VK_SPACE: return ' ';
    case VK_RETURN: return '\r';
    case VK_BACK: return 8;
    case VK_TAB: return '\t';
    case VK_ESCAPE: return 27;
    case 0xBD: return shift ? '_' : '-';
    case 0xBB: return shift ? '+' : '=';
    case 0xDB: return shift ? '{' : '[';
    case 0xDD: return shift ? '}' : ']';
    case 0xBA: return shift ? ':' : ';';
    case 0xDE: return shift ? '"' : '\'';
    case 0xC0: return shift ? '~' : '`';
    case 0xDC: return shift ? '|' : '\\';
    case 0xBC: return shift ? '<' : ',';
    case 0xBE: return shift ? '>' : '.';
    case 0xBF: return shift ? '?' : '/';
    case 0x6A: return '*';
    case 0x6B: return '+';
    case 0x6D: return '-';
    case 0x6E: return '.';
    case 0x6F: return '/';
    }
    if (vk >= 0x60 && vk <= 0x69) return (WCHAR)('0' + vk - 0x60);
    return 0;
}

/* text a key typed (from the window system), kept until TranslateMessage asks */
#define NTEXT 64
static struct {
    WCHAR c[4];
    int n;
} typed[NTEXT];
static unsigned typed_next;

static DWORD keep_text(const char *utf8)
{
    if (!utf8 || !utf8[0]) return 0;
    unsigned i = typed_next++ % NTEXT;
    int bad;
    size_t n = utf8_to_utf16(utf8, strlen(utf8), typed[i].c, 4, &bad);
    typed[i].n = (int)n;
    return i + 1;
}

static HANDLE key_target(void)
{
    gui_lock();
    HANDLE t = focus_wnd && W(focus_wnd) ? focus_wnd : active_wnd && W(active_wnd) ? active_wnd : NULL;
    gui_unlock();
    return t;
}

/* a key went down or up: post it to the window with the keyboard */
static void key_event(unsigned vk, unsigned code, unsigned scan, int ext, int down, DWORD text)
{
    int repeat = down && (keys[vk] & 0x80);
    key_state(vk, code, down);
    HANDLE t = key_target();
    if (!t) return;
    if (down && !text) {
        /* what the key types with the keys held now, not when the program
         * gets round to TranslateMessage (Shift may be up by then) */
        WCHAR k = char_of_vk(vk);
        if (k) {
            unsigned i = typed_next++ % NTEXT;
            typed[i].c[0] = k;
            typed[i].n = 1;
            text = i + 1;
        }
    }
    int alt = (keys[VK_MENU] & 0x80) != 0, ctrl = (keys[VK_CONTROL] & 0x80) != 0;
    int sys = (alt && !ctrl) || vk == VK_F10 || vk == VK_MENU;
    UINT msg = down ? (sys ? WM_SYSKEYDOWN : WM_KEYDOWN) : (sys ? WM_SYSKEYUP : WM_KEYUP);
    LPARAM lp = 1 | (LPARAM)(scan & 0xff) << 16 | (LPARAM)(ext ? 1 : 0) << 24 | (LPARAM)(alt ? 1 : 0) << 29 |
                (LPARAM)(repeat || !down ? 1 : 0) << 30 | (LPARAM)(down ? 0 : 1) << 31;
    q_put(queue_of(t), t, msg, vk, lp, text, 0);
}

WINAPI BOOL user32_TranslateMessage(const MSG *m)
{
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return FALSE;
    WCHAR c[4];
    int n = 0;
    unsigned slot = m->lPrivate;
    if (slot >= 1 && slot <= NTEXT && typed[slot - 1].n) {
        n = typed[slot - 1].n;
        memcpy(c, typed[slot - 1].c, (size_t)n * 2);
        typed[slot - 1].n = 0;
        if (n == 1 && c[0] == '\n') c[0] = '\r';
    } else {
        WCHAR k = char_of_vk((unsigned)m->wParam);
        if (k) c[n++] = k;
    }
    if (!n) return FALSE;
    queue *q = my_queue();
    UINT msg = m->message == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR;
    for (int i = n - 1; i >= 0; i--) q_put(q, m->hwnd, msg, c[i], m->lParam, 0, 1);
    return TRUE;
}

/* ---- the mouse ---- */

/* A window whose WM_NCHITTEST is HTTRANSPARENT: a static without
 * SS_NOTIFY and a group box, as Windows' own; the mouse reaches what is
 * under them (gui lock held, so by the class, not by asking) */
static int mouse_through(const wnd *c)
{
    if (!c->cls || !c->cls->builtin) return 0;
    if (c->cls->proc == static_proc) return !(c->style & 0x0100);         /* SS_NOTIFY */
    return c->cls->proc == button_proc && (c->style & 0x0f) == 7;         /* BS_GROUPBOX */
}

static HANDLE child_at(HANDLE top, int x, int y, int *cx, int *cy, int through)
{
    /* the deepest visible child under (x, y), a point in top's client area;
     * through: as the mouse finds it, past statics and group boxes */
    HANDLE cur = top;
    for (;;) {
        HANDLE found = NULL;
        for (int i = 0; i < MAX_WINDOWS; i++) {
            wnd *c = &windows[i];
            if (!c->h || !(c->style & WS_CHILD) || c->parent != cur || !c->visible) continue;
            if (through && mouse_through(c)) continue;
            if (x >= c->x && x < c->x + c->w && y >= c->y && y < c->y + c->ht) found = c->h;
        }
        if (!found) break;
        wnd *c = W(found);
        int ox, oy;
        client_origin(c, &ox, &oy);
        x -= ox;
        y -= oy;
        cur = found;
    }
    *cx = x;
    *cy = y;
    return cur;
}

static int mouse_buttons;               /* MK_* held */
static DWORD last_click_time;
static HANDLE last_click_wnd;
static UINT last_click_msg;
static POINT last_click_pt;
static HANDLE leave_track;

static WPARAM mk_flags(void)
{
    WPARAM f = (WPARAM)mouse_buttons;
    if (keys[VK_SHIFT] & 0x80) f |= MK_SHIFT;
    if (keys[VK_CONTROL] & 0x80) f |= MK_CONTROL;
    return f;
}

/* kind: 0 move, 1 down, 2 up, 3 wheel; button: 1 left, 2 right, 4 middle */
static void mouse_event_in(HANDLE top, int x, int y, int kind, int button, int wheel)
{
    gui_lock();
    wnd *t = W(top);
    if (!t) {
        gui_unlock();
        return;
    }
    int sx, sy;
    screen_origin(t, &sx, &sy);
    cursor = (POINT){ sx + x, sy + y };
    int cx, cy;
    HANDLE target;
    if (capture_wnd && W(capture_wnd)) {
        target = capture_wnd;
        int ox, oy;
        screen_origin(W(capture_wnd), &ox, &oy);
        cx = cursor.x - ox;
        cy = cursor.y - oy;
    } else {
        target = child_at(top, x, y, &cx, &cy, 1);
    }
    wnd *tw = W(target);
    int dbl = tw && tw->cls && (tw->cls->style & CS_DBLCLKS);
    gui_unlock();
    LPARAM lp = (LPARAM)((uint32_t)(cx & 0xffff) | (uint32_t)(cy & 0xffff) << 16);
    queue *q = queue_of(target);
    if (kind == 0) {
        q_put(q, target, WM_MOUSEMOVE, mk_flags(), lp, 0, 0);
        return;
    }
    if (kind == 3) {
        HANDLE f = key_target();
        if (!f) f = target;
        LPARAM slp = (LPARAM)((uint32_t)(cursor.x & 0xffff) | (uint32_t)(cursor.y & 0xffff) << 16);
        q_put(queue_of(f), f, WM_MOUSEWHEEL, mk_flags() | (WPARAM)(uint16_t)(short)(wheel * 120) << 16, slp, 0, 0);
        return;
    }
    UINT base = button == 1 ? WM_LBUTTONDOWN : button == 2 ? WM_RBUTTONDOWN : WM_MBUTTONDOWN;
    unsigned vk = button == 1 ? VK_LBUTTON : button == 2 ? VK_RBUTTON : VK_MBUTTON;
    WPARAM mk = button == 1 ? MK_LBUTTON : button == 2 ? MK_RBUTTON : MK_MBUTTON;
    if (kind == 1) {
        mouse_buttons |= (int)mk;
        key_state(vk, 0, 1);
        UINT msg = base;
        DWORD now = ms_now();
        if (dbl && last_click_wnd == target && last_click_msg == base && now - last_click_time < 500 &&
            abs(last_click_pt.x - cx) <= 4 && abs(last_click_pt.y - cy) <= 4) {
            msg = base + 2;
            last_click_wnd = NULL;
        } else {
            last_click_wnd = target;
            last_click_msg = base;
            last_click_time = now;
            last_click_pt = (POINT){ cx, cy };
        }
        q_put(q, target, msg, mk_flags(), lp, 0, 0);
    } else {
        mouse_buttons &= ~(int)mk;
        key_state(vk, 0, 0);
        q_put(q, target, base + 1, mk_flags(), lp, 0, 0);
    }
}

WINAPI BOOL user32_GetCursorPos(POINT *p)
{
    *p = cursor;
    return TRUE;
}

WINAPI BOOL user32_GetPhysicalCursorPos(POINT *p) { return user32_GetCursorPos(p); }

WINAPI BOOL user32_SetCursorPos(int x, int y)
{
    /* the program's idea of where the pointer is moves at once, and the
     * window system moves the pointer there (mouse look that re-centres) */
    gui_lock();
    cursor = (POINT){ x, y };
    wnd *t = W(active_wnd) ? top_of(W(active_wnd)) : NULL;
    if (t && t->dw) {
        int sx, sy;
        screen_origin(t, &sx, &sy);
        dw_warp(t->dw, x - sx, y - sy);
    }
    gui_unlock();
    return TRUE;
}

typedef struct {
    DWORD cbSize, dwFlags;
    HANDLE hwndTrack;
    DWORD dwHoverTime;
} TRACKMOUSEEVENT;

WINAPI BOOL user32_TrackMouseEvent(TRACKMOUSEEVENT *t)
{
    if (t->dwFlags & 2) leave_track = (t->dwFlags & 0x80000000u) ? NULL : t->hwndTrack;   /* TME_LEAVE, TME_CANCEL */
    return TRUE;
}

WINAPI HANDLE user32_WindowFromPoint(POINT p)
{
    gui_lock();
    HANDLE r = NULL;
    for (int i = 0; i < MAX_WINDOWS && !r; i++) {
        wnd *t = &windows[i];
        if (!t->h || (t->style & WS_CHILD) || !t->visible) continue;
        int x, y;
        screen_origin(t, &x, &y);
        if (p.x >= x && p.y >= y && p.x < x + t->cw && p.y < y + t->ch) {
            int cx, cy;
            r = child_at(t->h, p.x - x, p.y - y, &cx, &cy, 1);
        }
    }
    gui_unlock();
    return r;
}

WINAPI HANDLE user32_ChildWindowFromPoint(HANDLE parent, POINT p)
{
    int cx, cy;
    gui_lock();
    HANDLE r = W(parent) ? child_at(parent, p.x, p.y, &cx, &cy, 0) : NULL;
    gui_unlock();
    return r;
}

/* ---- made-up input: SendInput, keybd_event, mouse_event ---- */

typedef struct {
    DWORD type;
    DWORD pad;
    union {
        struct {
            LONG dx, dy;
            DWORD mouseData, dwFlags, time;
            ULONG_PTR extra;
        } mi;
        struct {
            WORD wVk, wScan;
            DWORD dwFlags, time;
            ULONG_PTR extra;
        } ki;
    } u;
} INPUT;

static void fake_key(WORD vk, WORD scan, DWORD flags)
{
    int up = (flags & 2) != 0;
    if (flags & 4) {
        /* KEYEVENTF_UNICODE: a character, as VK_PACKET */
        if (up) return;
        HANDLE t = key_target();
        if (t) q_put(queue_of(t), t, WM_CHAR, scan, 1, 0, 0);
        return;
    }
    if (flags & 8) vk = scan < 128 ? vk_of_code[scan] : 0;     /* KEYEVENTF_SCANCODE */
    int ext;
    unsigned code = code_of_vk(vk, &ext);
    if (flags & 1) ext = 1;
    if (flags & 1) code = vk == VK_CONTROL ? 97 : vk == VK_MENU ? 100 : code;    /* KEYEVENTF_EXTENDEDKEY */
    key_event(vk, code, scan_of_code(code) & 0xff, ext, !up, 0);
}

static void fake_mouse(LONG dx, LONG dy, DWORD data, DWORD flags)
{
    HANDLE top = active_wnd;
    gui_lock();
    wnd *t = W(top);
    int ox = 0, oy = 0;
    if (t) screen_origin(t, &ox, &oy);
    gui_unlock();
    if (!t) return;
    if (flags & 1) {    /* MOUSEEVENTF_MOVE */
        if (flags & 0x8000) cursor = (POINT){ (LONG)((int64_t)dx * screen_w / 65536), (LONG)((int64_t)dy * screen_h / 65536) };
        else cursor = (POINT){ cursor.x + dx, cursor.y + dy };
        mouse_event_in(top, cursor.x - ox, cursor.y - oy, 0, 0, 0);
    }
    int x = cursor.x - ox, y = cursor.y - oy;
    if (flags & 0x02) mouse_event_in(top, x, y, 1, 1, 0);
    if (flags & 0x04) mouse_event_in(top, x, y, 2, 1, 0);
    if (flags & 0x08) mouse_event_in(top, x, y, 1, 2, 0);
    if (flags & 0x10) mouse_event_in(top, x, y, 2, 2, 0);
    if (flags & 0x20) mouse_event_in(top, x, y, 1, 4, 0);
    if (flags & 0x40) mouse_event_in(top, x, y, 2, 4, 0);
    if (flags & 0x800) mouse_event_in(top, x, y, 3, 0, (int)(int32_t)data / 120);
}

WINAPI UINT user32_SendInput(UINT n, INPUT *in, int size)
{
    if (size != (int)sizeof(INPUT)) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    for (UINT i = 0; i < n; i++) {
        if (in[i].type == 1) fake_key(in[i].u.ki.wVk, in[i].u.ki.wScan, in[i].u.ki.dwFlags);
        else if (in[i].type == 0) fake_mouse(in[i].u.mi.dx, in[i].u.mi.dy, in[i].u.mi.mouseData, in[i].u.mi.dwFlags);
    }
    return n;
}

WINAPI void user32_keybd_event(BYTE vk, BYTE scan, DWORD flags, ULONG_PTR extra) { fake_key(vk, scan, flags); }

WINAPI void user32_mouse_event(DWORD flags, DWORD dx, DWORD dy, DWORD data, ULONG_PTR extra)
{
    fake_mouse((LONG)dx, (LONG)dy, data, flags);
}

/* ---- events from the window system ---- */

static void focus_changed(HANDLE top, int focused)
{
    if (focused) {
        activate(top);
        return;
    }
    gui_lock();
    int was = active_wnd == top;
    if (was) active_wnd = NULL;
    app_active = 0;
    /* keys still held can't be seen going up any more */
    for (int i = 0; i < 256; i++) keys[i] &= 1;
    mouse_buttons = 0;
    gui_unlock();
    if (was) {
        sendm(top, WM_NCACTIVATE, FALSE, 0);
        sendm(top, WM_ACTIVATE, 0, 0);
        sendm(top, WM_ACTIVATEAPP, FALSE, 0);
        user32_SetFocus(NULL);
    }
}

static int clip_on, mouse_locked;
static RECT clip_rect;
static void pointer_mode(void);
static void raw_mouse(int dx, int dy, int kind, int button, int wheel);
static void raw_key(unsigned vk, unsigned scan, int ext, int down);

static void handle_dw(dw_event *ev)
{
    HANDLE top = ev->win ? ev->win->user : NULL;
    gui_lock();
    int ok = W(top) != NULL;
    gui_unlock();
    if (!ok) return;
    switch (ev->type) {
    case DW_EV_KEY: {
        unsigned code = ev->u.key.code;
        unsigned vk = code < 128 ? vk_of_code[code] : 0;
        if (!vk) break;
        unsigned s = scan_of_code(code);
        DWORD text = ev->u.key.down ? keep_text(ev->u.key.text) : 0;
        gui_lock();
        raw_key(vk, s & 0xff, (s & 0x100) != 0, ev->u.key.down);
        gui_unlock();
        dinput_key((s & 0x7f) | (s & 0x100 ? 0x80 : 0), ev->u.key.down);
        key_event(vk, code, s & 0xff, (s & 0x100) != 0, ev->u.key.down, text);
        break;
    }
    case DW_EV_MOUSE: {
        const struct dw_ev_mouse *m = &ev->u.mouse;
        int button = m->button == DW_BUTTON_LEFT ? 1 : m->button == DW_BUTTON_RIGHT ? 2 : 4;
        int kind = m->kind == DW_MOUSE_DOWN ? 1 : m->kind == DW_MOUSE_UP ? 2 : m->kind == DW_MOUSE_WHEEL ? 3 : 0;
        if (m->kind != DW_MOUSE_LEAVE) {        /* the game APIs' share: raw input, DirectInput */
            gui_lock();
            raw_mouse(m->dx, m->dy, kind, button, m->wheel);
            gui_unlock();
            if (kind == 1 || kind == 2) dinput_mouse(0, 0, 0, button == 1 ? 0 : button == 2 ? 1 : 2, kind == 1);
            else dinput_mouse(m->dx, m->dy, kind == 3 ? m->wheel : 0, -1, 0);
        }
        if (mouse_locked && m->kind == DW_MOUSE_MOVE) break;    /* locked: the pointer stays */
        switch (m->kind) {
        case DW_MOUSE_MOVE: mouse_event_in(top, m->x, m->y, 0, 0, 0); break;
        case DW_MOUSE_DOWN: mouse_event_in(top, m->x, m->y, 1, button, 0); break;
        case DW_MOUSE_UP: mouse_event_in(top, m->x, m->y, 2, button, 0); break;
        case DW_MOUSE_WHEEL: mouse_event_in(top, m->x, m->y, 3, 0, m->wheel); break;
        case DW_MOUSE_LEAVE:
            if (leave_track && W(leave_track)) {
                q_put(queue_of(leave_track), leave_track, WM_MOUSELEAVE, 0, 0, 0, 0);
                leave_track = NULL;
            }
            break;
        }
        break;
    }
    case DW_EV_FOCUS:
        focus_changed(top, ev->u.focus.focused);
        gui_lock();
        pointer_mode();
        gui_unlock();
        break;
    case DW_EV_RESIZE: {
        gui_lock();
        wnd *t = W(top);
        int l, tt, r, b;
        win_insets(t, &l, &tt, &r, &b);
        t->cw = ev->win->pic.w;
        t->ch = ev->win->pic.h;
        t->w = t->cw + l + r;
        t->ht = t->ch + tt + b;
        invalidate_all(t, 1);
        t->damage = (RECT){ 0, 0, t->cw, t->ch };
        int cw = t->cw, ch = t->ch;
        gui_unlock();
        sendm(top, WM_SIZE, 0, (LPARAM)((uint32_t)cw | (uint32_t)ch << 16));
        break;
    }
    case DW_EV_CLOSE:
        q_put(queue_of(top), top, WM_SYSCOMMAND, SC_CLOSE, 0, 0, 0);
        break;
    }
}

/* take what the window system has sent (calling procedures with no lock) */
static void pump(void)
{
    if (dw_state <= 0) return;
    for (int round = 0; round < 4096; round++) {
        dw_event ev;
        gui_lock();
        int got = dw_poll(&ev);
        gui_unlock();
        if (got <= 0) {
            if (got < 0) {
                /* the window system went away: carry on without it */
                gui_lock();
                dw_state = -1;
                for (int i = 0; i < MAX_WINDOWS; i++)
                    if (windows[i].h && windows[i].dw) {
                        windows[i].dw = NULL;
                        make_picture(&windows[i]);
                    }
                gui_unlock();
            }
            return;
        }
        handle_dw(&ev);
    }
}

/* ---- timers ---- */

WINAPI uintptr_t user32_SetTimer(HANDLE hwnd, uintptr_t id, UINT ms, TIMERPROC proc)
{
    if (hwnd && !Wset(hwnd)) return 0;
    queue *q = hwnd ? queue_of(hwnd) : my_queue();
    if (ms < 10) ms = 10;
    if (ms > 0x7fffffff) ms = 0x7fffffff;
    gui_lock();
    if (!hwnd) id = next_timer_id++;
    timer *t = NULL;
    for (int i = 0; i < q->ntimers; i++)
        if (q->timers[i].hwnd == hwnd && q->timers[i].id == id) t = &q->timers[i];
    if (!t && q->ntimers < MAX_TIMERS) t = &q->timers[q->ntimers++];
    if (t) *t = (timer){ hwnd, id, ms, ms_now() + ms, proc };
    gui_unlock();
    wake(q);
    if (!t) return 0;
    return hwnd ? (id ? id : 1) : id;
}

WINAPI BOOL user32_KillTimer(HANDLE hwnd, uintptr_t id)
{
    queue *q = hwnd ? queue_of(hwnd) : my_queue();
    if (!q) return FALSE;
    gui_lock();
    int found = 0;
    for (int i = 0; i < q->ntimers; i++)
        if (q->timers[i].hwnd == hwnd && q->timers[i].id == id) {
            q->timers[i] = q->timers[--q->ntimers];
            found = 1;
            break;
        }
    /* a WM_TIMER already queued for it doesn't come */
    int k = 0;
    for (int i = 0; i < q->n; i++)
        if (!(q->m[i].message == WM_TIMER && q->m[i].hwnd == hwnd && q->m[i].wParam == id)) q->m[k++] = q->m[i];
    q->n = k;
    gui_unlock();
    return found;
}

static void kill_timers_of(HANDLE hwnd)
{
    queue *q = queue_of(hwnd);
    if (!q) return;
    gui_lock();
    for (int i = 0; i < q->ntimers;)
        if (q->timers[i].hwnd == hwnd) q->timers[i] = q->timers[--q->ntimers];
        else i++;
    gui_unlock();
}

/* ---- painting ---- */

/* a part of w's client area needs painting, and of each child over it:
 * a parent's painting draws over its children here (nothing clips them
 * out), so they are drawn again after it, as Windows does for a parent
 * without WS_CLIPCHILDREN */
static void invalidate_part(wnd *w, RECT a, int erase)
{
    a = rect_and_r(a, (RECT){ 0, 0, w->cw, w->ch });
    if (rect_empty_r(&a)) return;
    rect_union(&w->update, &a);
    if (erase) w->erase = 1;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        wnd *c = &windows[i];
        if (!c->h || !(c->style & WS_CHILD) || c->parent != w->h || !c->visible) continue;
        int ox, oy;
        client_origin(c, &ox, &oy);
        invalidate_part(c, (RECT){ a.left - ox, a.top - oy, a.right - ox, a.bottom - oy }, erase);
    }
}

WINAPI BOOL user32_InvalidateRect(HANDLE hwnd, const RECT *r, BOOL erase)
{
    gui_lock();
    if (!hwnd) {
        /* all of the program's windows */
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (windows[i].h) invalidate_all(&windows[i], erase);
        gui_unlock();
        return TRUE;
    }
    wnd *w = Wset(hwnd);
    if (w) {
        RECT all = { 0, 0, w->cw, w->ch };
        if (!r) {
            rect_union(&w->update, &all);
            if (erase) w->erase = 1;
            for (int i = 0; i < MAX_WINDOWS; i++)
                if (windows[i].h && (windows[i].style & WS_CHILD) && windows[i].parent == hwnd)
                    invalidate_all(&windows[i], erase);
        } else {
            invalidate_part(w, *r, erase);
        }
    }
    queue *q = w ? w->q : NULL;
    gui_unlock();
    wake(q);
    return w != NULL;
}

WINAPI BOOL user32_InvalidateRgn(HANDLE hwnd, HANDLE rgn, BOOL erase) { return user32_InvalidateRect(hwnd, NULL, erase); }

WINAPI BOOL user32_ValidateRect(HANDLE hwnd, const RECT *r)
{
    gui_lock();
    wnd *w = W(hwnd);
    if (w && (!r || (r->left <= w->update.left && r->top <= w->update.top && r->right >= w->update.right &&
                     r->bottom >= w->update.bottom)))
        w->update = (RECT){ 0, 0, 0, 0 };
    gui_unlock();
    return TRUE;
}

WINAPI BOOL user32_ValidateRgn(HANDLE hwnd, HANDLE rgn) { return user32_ValidateRect(hwnd, NULL); }

WINAPI BOOL user32_GetUpdateRect(HANDLE hwnd, RECT *r, BOOL erase)
{
    wnd *w = Wset(hwnd);
    if (!w) return FALSE;
    if (r) *r = w->update;
    return !rect_empty_r(&w->update);
}

static void erase_bg(HANDLE hwnd, HANDLE hdc)
{
    gui_lock();
    wnd *w = W(hwnd);
    HANDLE brush = w && w->cls ? w->cls->brush : NULL;
    int cw = w ? w->cw : 0, ch = w ? w->ch : 0;
    gui_unlock();
    if (!brush) return;
    RECT r = { 0, 0, cw, ch };
    gdi_fill_rect(hdc, &r, brush);
}

static void frame3d(HANDLE dc, RECT r, uint32_t hi, uint32_t lo);

/* the border a child's style asks for (1: WS_BORDER, 2: WS_EX_CLIENTEDGE),
 * if its frame (WM_NCCALCSIZE's answer) has room for it */
static int child_frame_of(const wnd *w)
{
    int f = ((w->style & WS_BORDER) ? 1 : 0) | ((w->exstyle & WS_EX_CLIENTEDGE) ? 2 : 0);
    int need = (f & 1) + (f & 2);
    return f && w->ncl >= need && w->nct >= need && w->ncr >= need && w->ncb >= need ? f : 0;
}

static void child_frame(HANDLE hwnd, int frame, int w, int h)
{
    HANDLE dc = gdi_window_dc(hwnd, 1, NULL);
    if (!dc) return;
    RECT r = { 0, 0, w, h };
    if (frame & 2) {
        frame3d(dc, r, 0xa0a0a0, 0xffffff);
        r.left++, r.top++, r.right--, r.bottom--;
        frame3d(dc, r, 0x696969, 0xe3e3e3);
        r.left++, r.top++, r.right--, r.bottom--;
    }
    if (frame & 1) frame3d(dc, r, 0x646464, 0x646464);
    gdi_release_dc(dc);
}

void **gui_ctl(HANDLE hwnd)
{
    wnd *w = W(hwnd);
    return w ? &w->ctl : NULL;
}

WINAPI HANDLE user32_BeginPaint(HANDLE hwnd, PAINTSTRUCT *ps)
{
    gui_lock();
    wnd *w = Wset(hwnd);
    if (!w) {
        gui_unlock();
        return NULL;
    }
    /* a child's border: no window system draws it, WM_NCPAINT does (DefWindowProc's, below) */
    int frame = (w->style & WS_CHILD) && child_frame_of(w);
    RECT upd = w->update;
    if (rect_empty_r(&upd)) upd = (RECT){ 0, 0, 0, 0 };
    int erase = w->erase;
    w->update = (RECT){ 0, 0, 0, 0 };
    w->erase = 0;
    gui_unlock();
    if (frame) sendm(hwnd, WM_NCPAINT, 1, 0);
    HANDLE dc = gdi_window_dc(hwnd, 0, &upd);
    memset(ps, 0, sizeof *ps);
    ps->hdc = dc;
    ps->rcPaint = upd;
    ps->fErase = TRUE;
    if (erase && dc && !rect_empty_r(&upd)) ps->fErase = !sendm(hwnd, WM_ERASEBKGND, (WPARAM)dc, 0);
    return dc;
}

WINAPI BOOL user32_EndPaint(HANDLE hwnd, const PAINTSTRUCT *ps)
{
    if (ps && ps->hdc) gdi_release_dc(ps->hdc);
    return TRUE;
}

WINAPI HANDLE user32_GetDC(HANDLE hwnd)
{
    if (hwnd && !Wset(hwnd)) return NULL;
    return gdi_window_dc(hwnd, 0, NULL);
}

WINAPI HANDLE user32_GetDCEx(HANDLE hwnd, HANDLE rgn, DWORD flags) { return user32_GetDC(hwnd); }

WINAPI HANDLE user32_GetWindowDC(HANDLE hwnd)
{
    if (hwnd && !Wset(hwnd)) return NULL;
    return gdi_window_dc(hwnd, 1, NULL);
}

WINAPI int user32_ReleaseDC(HANDLE hwnd, HANDLE dc)
{
    BOOL r = gdi_release_dc(dc);
    flush_damage();
    return r;
}

/* the first window of this thread that needs painting, parents first */
static HANDLE needs_paint(queue *q, HANDLE only)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        wnd *w = &windows[i];
        if (!w->h || w->q != q || !w->visible || rect_empty_r(&w->update) || !w->created) continue;
        if (only && w->h != only && !user32_IsChild(only, w->h)) continue;
        /* hidden inside a hidden parent: no */
        int shown = 1;
        for (wnd *p = w; shown && (p->style & WS_CHILD) && W(p->parent);) {
            p = W(p->parent);
            shown = p->visible;
        }
        if (shown) return w->h;
    }
    return NULL;
}

WINAPI BOOL user32_UpdateWindow(HANDLE hwnd)
{
    queue *q = queue_of(hwnd);
    if (!q) return FALSE;
    for (int i = 0; i < 64; i++) {
        gui_lock();
        HANDLE h = needs_paint(q, hwnd);
        gui_unlock();
        if (!h) break;
        sendm(h, WM_PAINT, 0, 0);
    }
    flush_damage();
    return TRUE;
}

WINAPI BOOL user32_RedrawWindow(HANDLE hwnd, const RECT *r, HANDLE rgn, UINT flags)
{
    if (!hwnd) hwnd = active_wnd;
    if (flags & 0x0001) user32_InvalidateRect(hwnd, r, (flags & 0x0004) != 0);  /* RDW_INVALIDATE, RDW_ERASE */
    if (flags & 0x0100) user32_UpdateWindow(hwnd);                                /* RDW_UPDATENOW */
    return TRUE;
}

/* ---- the queue's reader: GetMessage and PeekMessage ---- */

static int matches(const MSG *m, HANDLE hwnd, UINT lo, UINT hi)
{
    if (hwnd == (HANDLE)-1) {
        if (m->hwnd) return 0;
    } else if (hwnd && m->hwnd != hwnd && !user32_IsChild(hwnd, m->hwnd)) {
        return 0;
    }
    if (lo || hi) {
        if (m->message < lo || m->message > hi) return 0;
    }
    return 1;
}

static int in_range(UINT msg, UINT lo, UINT hi) { return (!lo && !hi) || (msg >= lo && msg <= hi); }

/* One message for this thread, or 0 when there is none now. */
static int take(queue *q, MSG *out, HANDLE hwnd, UINT lo, UINT hi, int remove)
{
    pump();
    gui_lock();
    for (int i = 0; i < q->n; i++) {
        if (!matches(&q->m[i], hwnd, lo, hi)) continue;
        *out = q->m[i];
        if (remove) {
            memmove(q->m + i, q->m + i + 1, (size_t)(q->n - i - 1) * sizeof *q->m);
            q->n--;
        }
        q->last_time = out->time;
        q->last_pt = out->pt;
        gui_unlock();
        return 1;
    }
    if (q->quit && in_range(WM_QUIT, lo, hi)) {
        *out = (MSG){ NULL, WM_QUIT, (WPARAM)q->quit_code, 0, ms_now(), cursor, 0 };
        if (remove) q->quit = 0;
        gui_unlock();
        return 1;
    }
    if (in_range(WM_PAINT, lo, hi)) {
        HANDLE h = needs_paint(q, hwnd && hwnd != (HANDLE)-1 ? hwnd : NULL);
        if (h) {
            *out = (MSG){ h, WM_PAINT, 0, 0, ms_now(), cursor, 0 };
            gui_unlock();
            return 1;
        }
    }
    if (in_range(WM_TIMER, lo, hi)) {
        DWORD now = ms_now();
        for (int i = 0; i < q->ntimers; i++) {
            timer *t = &q->timers[i];
            if ((int32_t)(now - t->due) < 0) continue;
            if (hwnd && hwnd != (HANDLE)-1 && t->hwnd != hwnd) continue;
            *out = (MSG){ t->hwnd, WM_TIMER, t->id, (LPARAM)t->proc, now, cursor, 0 };
            if (remove) t->due = now + t->ms;
            gui_unlock();
            return 1;
        }
    }
    gui_unlock();
    return 0;
}

/* wait for something for this queue: input, a posted message, a timer */
static void wait_queue(queue *q, int timeout_ms)
{
    flush_damage();
    gui_lock();
    DWORD now = ms_now();
    for (int i = 0; i < q->ntimers; i++) {
        int left = (int)(int32_t)(q->timers[i].due - now);
        if (left < 0) left = 0;
        if (timeout_ms < 0 || left < timeout_ms) timeout_ms = left;
    }
    int shot = shot_wait_ms();                  /* WINRUN_SHOT's last picture, put off */
    if (shot >= 0 && (timeout_ms < 0 || shot < timeout_ms)) timeout_ms = shot > 0 ? shot : 1;
    struct pollfd p[2];
    int n = 0;
    if (q->wake[0] >= 0) p[n++] = (struct pollfd){ q->wake[0], POLLIN, 0 };
    if (dw_state > 0) p[n++] = (struct pollfd){ dw_fd(), POLLIN, 0 };
    gui_unlock();
    if (timeout_ms == 0) return;
    poll(p, (nfds_t)n, timeout_ms);
    if (q->wake[0] >= 0) {
        char buf[64];
        while (read(q->wake[0], buf, sizeof buf) > 0) {
        }
    }
}

WINAPI BOOL user32_GetMessageW(MSG *m, HANDLE hwnd, UINT lo, UINT hi)
{
    queue *q = my_queue();
    while (!take(q, m, hwnd, lo, hi, 1)) wait_queue(q, -1);
    sync_key_message(m);
    return m->message != WM_QUIT;
}

WINAPI BOOL user32_GetMessageA(MSG *m, HANDLE hwnd, UINT lo, UINT hi) { return user32_GetMessageW(m, hwnd, lo, hi); }

WINAPI BOOL user32_PeekMessageW(MSG *m, HANDLE hwnd, UINT lo, UINT hi, UINT flags)
{
    queue *q = my_queue();
    if (take(q, m, hwnd, lo, hi, flags & PM_REMOVE)) {
        if (flags & PM_REMOVE) sync_key_message(m);
        return TRUE;
    }
    flush_damage();
    return FALSE;
}

WINAPI BOOL user32_PeekMessageA(MSG *m, HANDLE hwnd, UINT lo, UINT hi, UINT flags)
{
    return user32_PeekMessageW(m, hwnd, lo, hi, flags);
}

WINAPI BOOL user32_WaitMessage(void)
{
    queue *q = my_queue();
    MSG m;
    if (!take(q, &m, NULL, 0, 0, 0)) wait_queue(q, -1);
    return TRUE;
}

WINAPI DWORD user32_GetQueueStatus(UINT flags)
{
    queue *q = my_queue();
    pump();
    gui_lock();
    DWORD r = 0;
    if (q->n) r |= 0x0008 | 0x0400;     /* QS_POSTMESSAGE ... */
    if (needs_paint(q, NULL)) r |= 0x0020;
    gui_unlock();
    return (r << 16 | r) & (flags << 16 | flags);
}

WINAPI BOOL user32_GetInputState(void) { return (user32_GetQueueStatus(0x0007) & 0x0007) != 0; }

extern WINAPI DWORD k32_WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms);

WINAPI DWORD user32_MsgWaitForMultipleObjectsEx(DWORD n, const HANDLE *h, DWORD ms, DWORD mask, DWORD flags)
{
    queue *q = my_queue();
    DWORD start = ms_now();
    for (;;) {
        if (n) {
            DWORD r = k32_WaitForMultipleObjects(n, h, (flags & 1) != 0, 0);
            if (r != 258) return r;     /* WAIT_TIMEOUT */
        }
        MSG m;
        if (take(q, &m, NULL, 0, 0, 0)) return n;     /* WAIT_OBJECT_0 + n: a message */
        DWORD spent = ms_now() - start;
        if (ms != 0xffffffffu && spent >= ms) return 258;
        int slice = n ? 10 : -1;
        if (ms != 0xffffffffu) {
            int left = (int)(ms - spent);
            if (slice < 0 || left < slice) slice = left;
        }
        wait_queue(q, slice);
    }
}

WINAPI DWORD user32_MsgWaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms, DWORD mask)
{
    return user32_MsgWaitForMultipleObjectsEx(n, h, ms, mask, all ? 1 : 0);
}

WINAPI DWORD user32_GetMessageTime(void) { return my_queue()->last_time; }

WINAPI DWORD user32_GetMessagePos(void)
{
    POINT p = my_queue()->last_pt;
    return (DWORD)((p.x & 0xffff) | (p.y & 0xffff) << 16);
}

WINAPI LPARAM user32_GetMessageExtraInfo(void) { return 0; }

WINAPI LRESULT user32_DispatchMessageW(const MSG *m)
{
    if (m->message == WM_TIMER && m->lParam) {
        ((TIMERPROC)m->lParam)(m->hwnd, WM_TIMER, m->wParam, ms_now());
        return 0;
    }
    if (!m->hwnd) return 0;
    if (!W(m->hwnd)) return 0;
    LRESULT r = sendm(m->hwnd, m->message, m->wParam, m->lParam);
    if (m->message == WM_PAINT) flush_damage();
    return r;
}

WINAPI LRESULT user32_DispatchMessageA(const MSG *m) { return user32_DispatchMessageW(m); }

WINAPI BOOL user32_IsDialogMessageW(HANDLE dlg, MSG *m) { return FALSE; }
WINAPI int user32_TranslateAcceleratorW(HANDLE hwnd, HANDLE acc, MSG *m) { return 0; }
WINAPI HANDLE user32_LoadAcceleratorsW(HANDLE inst, const WCHAR *name) { return NULL; }

WINAPI BOOL user32_InSendMessage(void) { return FALSE; }

/* ---- what a window does by default ---- */

static LRESULT def_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp, int unicode)
{
    switch (msg) {
    case WM_NCCALCSIZE: {
        /* the frame the style draws */
        RECT *r = wp ? &((NCCALCSIZE_PARAMS *)lp)->rgrc[0] : (RECT *)lp;
        gui_lock();
        wnd *w = W(hwnd);
        if (w && r) {
            int l, t, rr, b;
            insets(w->style, w->exstyle, 0, &l, &t, &rr, &b);
            r->left += l;
            r->top += t;
            r->right -= rr;
            r->bottom -= b;
            if (r->right < r->left) r->right = r->left;
            if (r->bottom < r->top) r->bottom = r->top;
        }
        gui_unlock();
        return 0;
    }
    case WM_NCPAINT: {
        /* a child's border (a top-level window's frame is the window system's) */
        gui_lock();
        wnd *w = W(hwnd);
        int frame = w && (w->style & WS_CHILD) ? child_frame_of(w) : 0, fw = w ? w->w : 0, fh = w ? w->ht : 0;
        gui_unlock();
        if (frame) child_frame(hwnd, frame, fw, fh);
        return 0;
    }
    case WM_WINDOWPOSCHANGED: {
        const WINDOWPOS *p = (const WINDOWPOS *)lp;
        gui_lock();
        wnd *w = W(hwnd);
        int cw = w ? w->cw : 0, ch = w ? w->ch : 0;
        gui_unlock();
        if (!w || !p) return 0;
        if (!(p->flags & SWP_NOCLIENTSIZE)) sendm(hwnd, WM_SIZE, 0, (LPARAM)((uint32_t)cw | (uint32_t)ch << 16));
        if (!(p->flags & SWP_NOCLIENTMOVE))
            sendm(hwnd, WM_MOVE, 0, (LPARAM)((uint32_t)(p->x & 0xffff) | (uint32_t)(p->y & 0xffff) << 16));
        return 0;
    }
    case WM_NCCREATE: {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        gui_lock();
        wnd *w = W(hwnd);
        if (w && cs && cs->lpszName && !is_atom(cs->lpszName)) {
            if (unicode) set_title(w, cs->lpszName);
            else {
                WCHAR *t = u2w(cs->lpszName, -1, NULL);
                set_title(w, t);
                free(t);
            }
        }
        gui_unlock();
        return TRUE;
    }
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_CLOSE:
        user32_DestroyWindow(hwnd);
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_CLOSE) sendm(hwnd, WM_CLOSE, 0, 0);
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_F4 && (keys[VK_MENU] & 0x80)) q_put(queue_of(hwnd), hwnd, WM_SYSCOMMAND, SC_CLOSE, 0, 0, 0);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        user32_BeginPaint(hwnd, &ps);
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        erase_bg(hwnd, (HANDLE)wp);
        return 1;
    case WM_SETTEXT: {
        gui_lock();
        wnd *w = W(hwnd);
        if (w) {
            if (unicode) set_title(w, (const WCHAR *)lp);
            else {
                WCHAR *t = lp ? u2w((const char *)lp, -1, NULL) : NULL;
                set_title(w, t);
                free(t);
            }
        }
        gui_unlock();
        return TRUE;
    }
    case WM_GETTEXT: {
        gui_lock();
        wnd *w = W(hwnd);
        LRESULT n = 0;
        if (w && wp > 0) {
            static const WCHAR none[1];
            const WCHAR *t = w->title ? w->title : none;
            if (unicode) {
                size_t k = wlen(t);
                if (k > wp - 1) k = wp - 1;
                memcpy((WCHAR *)lp, t, k * 2);
                ((WCHAR *)lp)[k] = 0;
                n = (LRESULT)k;
            } else {
                int bad;
                size_t k = utf16_to_utf8(t, wlen(t), (char *)lp, wp - 1, &bad);
                ((char *)lp)[k] = 0;
                n = (LRESULT)k;
            }
        }
        gui_unlock();
        return n;
    }
    case WM_GETTEXTLENGTH: {
        gui_lock();
        wnd *w = W(hwnd);
        LRESULT n = w && w->title ? (LRESULT)wlen(w->title) : 0;
        gui_unlock();
        return n;
    }
    case 0x0132: case 0x0133: case 0x0134: case WM_CTLCOLORBTN: case 0x0136: case 0x0137: case WM_CTLCOLORSTATIC: {
        /* WM_CTLCOLORMSGBOX...STATIC: the system's colours, set on the DC
         * too, so a control's text is drawn on its own background: white
         * for EDIT and LISTBOX, the face colour for the rest */
        int win = msg == 0x0133 || msg == 0x0134;
        gdi32_SetTextColor((HANDLE)wp, user32_GetSysColor(8));                    /* COLOR_WINDOWTEXT */
        gdi32_SetBkColor((HANDLE)wp, user32_GetSysColor(win ? 5 : 15));           /* COLOR_WINDOW, COLOR_BTNFACE */
        return (LRESULT)(uintptr_t)gdi_sys_brush(win ? 5 : 15);
    }
    case WM_SETFONT: {
        wnd *w = W(hwnd);
        if (w) w->font = (HANDLE)wp;
        return 0;
    }
    case WM_GETFONT: {
        wnd *w = W(hwnd);
        return w ? (LRESULT)w->font : 0;
    }
    }
    return 0;
}

WINAPI LRESULT user32_DefWindowProcW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp) { return def_proc(hwnd, msg, wp, lp, 1); }
WINAPI LRESULT user32_DefWindowProcA(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp) { return def_proc(hwnd, msg, wp, lp, 0); }

/* ---- the built-in controls: BUTTON and STATIC ---- */

extern WINAPI int gdi32_SetBkMode(HANDLE, int);
extern WINAPI BOOL gdi32_GetTextExtentPoint32W(HANDLE, const WCHAR *, int, SIZE *);
int crt_korean(void);
extern WINAPI COLORREF gdi32_SetTextColor(HANDLE, COLORREF);
extern WINAPI HANDLE gdi32_SelectObject(HANDLE, HANDLE);
extern WINAPI int user32_DrawTextW(HANDLE, const WCHAR *, int, RECT *, UINT);
extern WINAPI HANDLE gdi32_CreateSolidBrush(COLORREF);
extern WINAPI BOOL gdi32_DeleteObject(HANDLE);

#define BS_TYPEMASK 0x0F
#define BN_CLICKED 0
#define BM_GETCHECK 0x00F0
#define BM_SETCHECK 0x00F1
#define BM_GETSTATE 0x00F2
#define BM_SETSTATE 0x00F3
#define BM_CLICK 0x00F5

static void frame3d(HANDLE dc, RECT r, uint32_t hi, uint32_t lo)
{
    HANDLE b1 = gdi32_CreateSolidBrush(colorref_of(hi)), b2 = gdi32_CreateSolidBrush(colorref_of(lo));
    RECT t = { r.left, r.top, r.right, r.top + 1 }, l = { r.left, r.top, r.left + 1, r.bottom };
    RECT bt = { r.left, r.bottom - 1, r.right, r.bottom }, rt = { r.right - 1, r.top, r.right, r.bottom };
    gdi_fill_rect(dc, &t, b1);
    gdi_fill_rect(dc, &l, b1);
    gdi_fill_rect(dc, &bt, b2);
    gdi_fill_rect(dc, &rt, b2);
    gdi32_DeleteObject(b1);
    gdi32_DeleteObject(b2);
}

static void notify_parent(HANDLE hwnd, int code)
{
    wnd *w = W(hwnd);
    if (!w || !W(w->parent)) return;
    sendm(w->parent, WM_COMMAND, (WPARAM)((w->id & 0xffff) | (uintptr_t)code << 16), (LPARAM)hwnd);
}

WINAPI HANDLE user32_GetWindow(HANDLE hwnd, UINT cmd);
WINAPI BOOL user32_DrawFocusRect(HANDLE dc, const RECT *r);
#define WS_GROUP 0x00020000u
#define WM_DRAWITEM 0x002B
#define WM_GETDLGCODE 0x0087

/* BUTTON's kinds: push (0, default 1), check boxes (2, auto 3), three-state
 * ones (5, auto 6), radio buttons (4, auto 9), a group box (7) and an
 * owner-drawn button (11), whose parent draws it (WM_DRAWITEM) */
static int button_kind_check(int t) { return t == 2 || t == 3 || t == 5 || t == 6; }
static int button_kind_radio(int t) { return t == 4 || t == 9; }

/* an auto radio button that is chosen: the others of its group (from a
 * WS_GROUP window to the next) are not */
static void radio_group_clear(HANDLE hwnd)
{
    HANDLE first = hwnd;
    for (HANDLE h = hwnd; h; h = user32_GetWindow(h, 3 /* GW_HWNDPREV */)) {
        first = h;
        wnd *w = W(h);
        if (!w || (w->style & WS_GROUP)) break;
    }
    for (HANDLE h = first; h; h = user32_GetWindow(h, 2 /* GW_HWNDNEXT */)) {
        wnd *w = W(h);
        if (!w) break;
        if (h != first && (w->style & WS_GROUP)) break;
        if (h != hwnd && w->proc == button_proc && (int)(w->style & BS_TYPEMASK) == 9 && w->checked) {
            w->checked = 0;
            user32_InvalidateRect(h, NULL, TRUE);
        }
    }
}

static void button_clicked(HANDLE hwnd, wnd *w, int type)
{
    if (type == 3) w->checked = !w->checked;
    if (type == 6) w->checked = (w->checked + 1) % 3;
    if (type == 9 && !w->checked) {
        w->checked = 1;
        radio_group_clear(hwnd);
    }
    user32_InvalidateRect(hwnd, NULL, TRUE);
    notify_parent(hwnd, BN_CLICKED);
}

static LRESULT WINAPI button_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    wnd *w = W(hwnd);
    if (!w) return 0;
    int type = (int)(w->style & BS_TYPEMASK);
    int check = button_kind_check(type), radio = button_kind_radio(type);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT r = { 0, 0, w->cw, w->ch };
        HANDLE parent = w->parent;
        if (type == 11) {               /* BS_OWNERDRAW: DRAWITEMSTRUCT to the parent */
            struct {
                UINT type, id, item, action, state;
                HANDLE hwnd, dc;
                RECT rc;
                ULONG_PTR data;
            } di = { 4 /* ODT_BUTTON */, (UINT)w->id, 0, 1 /* ODA_DRAWENTIRE */,
                     (w->pressed ? 1u : 0u) | (focus_wnd == hwnd ? 0x10u : 0u) | ((w->style & WS_DISABLED) ? 4u : 0u),
                     hwnd, dc, r, 0 };
            if (parent) sendm(parent, WM_DRAWITEM, (WPARAM)w->id, (LPARAM)(uintptr_t)&di);
            user32_EndPaint(hwnd, &ps);
            return 0;
        }
        HANDLE br = (HANDLE)sendm(parent, check || radio || type == 7 ? WM_CTLCOLORSTATIC : WM_CTLCOLORBTN,
                                  (WPARAM)dc, (LPARAM)hwnd);
        if (!br) br = gdi_sys_brush(15);
        /* a group box leaves what is inside it alone: the controls in it
         * may have been drawn already (dialogs often list it after them) */
        if (type != 7) gdi_fill_rect(dc, &r, br);
        gdi32_SetBkMode(dc, 1);
        gdi32_SetTextColor(dc, (w->style & WS_DISABLED) ? 0x808080 : 0);
        if (w->font) gdi32_SelectObject(dc, w->font);
        if (type == 7) {                /* a group box: an etched frame, its title over the top line */
            SIZE ts = { 0, 0 };
            int tl = w->title ? (int)wlen(w->title) : 0;
            if (tl) gdi32_GetTextExtentPoint32W(dc, w->title, tl, &ts);
            int ty = (int)ts.cy / 2;
            RECT fr = { 0, ty, w->cw, w->ch };
            frame3d(dc, fr, 0xa0a0a0, 0xffffff);
            RECT in = { 1, ty + 1, w->cw - 1, w->ch - 1 };
            frame3d(dc, in, 0xffffff, 0xa0a0a0);
            if (tl) {
                RECT gap = { 7, 0, 9 + ts.cx + 2, ts.cy };
                gdi_fill_rect(dc, &gap, br);
                RECT tr = { 9, 0, 9 + ts.cx, ts.cy };
                user32_DrawTextW(dc, w->title, tl, &tr, 0x20 /* DT_SINGLELINE */);
            }
        } else if (check || radio) {
            int s = 13, y0 = (w->ch - s) / 2;
            RECT box = { 0, y0, s, y0 + s };
            HANDLE white = gdi_stock_brush(0);
            if (radio) {
                /* a round box, drawn as rows of a circle */
                HANDLE dark = gdi32_CreateSolidBrush(0x808080), dot = gdi_stock_brush(4);
                for (int yy = 0; yy < s; yy++) {
                    double dy = yy - (s - 1) / 2.0;
                    int half = 0;
                    while ((half + 1) * (half + 1) + dy * dy <= 6.5 * 6.5) half++;
                    RECT row = { 6 - half, y0 + yy, 7 + half, y0 + yy + 1 };
                    gdi_fill_rect(dc, &row, dark);
                    if (half > 0) {
                        RECT inner = { 7 - half, y0 + yy, 6 + half, y0 + yy + 1 };
                        if (yy > 0 && yy < s - 1) gdi_fill_rect(dc, &inner, white);
                    }
                }
                if (w->checked) {
                    RECT d1 = { 5, y0 + 4, 8, y0 + 9 }, d2 = { 4, y0 + 5, 9, y0 + 8 };
                    gdi_fill_rect(dc, &d1, dot);
                    gdi_fill_rect(dc, &d2, dot);
                }
                gdi32_DeleteObject(dark);
            } else {
                gdi_fill_rect(dc, &box, white);
                frame3d(dc, box, 0x808080, 0xffffff);
                if (w->checked) {
                    RECT in = { 3, y0 + 3, s - 3, y0 + s - 3 };
                    HANDLE mark = w->checked == 2 ? gdi32_CreateSolidBrush(0xa0a0a0) : NULL;
                    gdi_fill_rect(dc, &in, mark ? mark : gdi_stock_brush(4));
                    if (mark) gdi32_DeleteObject(mark);
                }
            }
            RECT tr = { s + 5, 0, w->cw, w->ch };
            if (w->title) user32_DrawTextW(dc, w->title, -1, &tr, 0x24);      /* DT_VCENTER | DT_SINGLELINE */
            if (focus_wnd == hwnd && w->title) {
                SIZE ts = { 0, 0 };
                gdi32_GetTextExtentPoint32W(dc, w->title, (int)wlen(w->title), &ts);
                RECT fr = { s + 3, (w->ch - ts.cy) / 2 - 1, s + 7 + ts.cx, (w->ch + ts.cy) / 2 + 1 };
                user32_DrawFocusRect(dc, &fr);
            }
        } else {
            if (type == 1 || (focus_wnd == hwnd && type == 0)) {    /* the default button: a dark edge */
                frame3d(dc, r, 0x000000, 0x000000);
                r.left++, r.top++, r.right--, r.bottom--;
            }
            if (w->pressed) frame3d(dc, r, 0x404040, 0xffffff);
            else frame3d(dc, r, 0xffffff, 0x404040);
            RECT tr = r;
            if (w->pressed) {
                tr.left++;
                tr.top++;
                tr.right++;
                tr.bottom++;
            }
            if (w->title) user32_DrawTextW(dc, w->title, -1, &tr, 0x25);      /* DT_CENTER too */
            if (focus_wnd == hwnd) {
                RECT fr = { r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 };
                user32_DrawFocusRect(dc, &fr);
            }
        }
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if ((w->style & WS_DISABLED) || type == 7) return 0;
        if (focus_wnd != hwnd) user32_SetFocus(hwnd);
        w->pressed = 1;
        w->tracking = 1;
        user32_SetCapture(hwnd);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_MOUSEMOVE:
        if (w->tracking) {
            int x = (short)(lp & 0xffff), y = (short)(lp >> 16 & 0xffff);
            int in = x >= 0 && y >= 0 && x < w->cw && y < w->ch;
            if (in != w->pressed) {
                w->pressed = in;
                user32_InvalidateRect(hwnd, NULL, TRUE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (!w->tracking) return 0;
        w->tracking = 0;
        user32_ReleaseCapture();
        if (w->pressed) {
            w->pressed = 0;
            button_clicked(hwnd, w, type);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == 0x20 && type != 7 && !(w->style & WS_DISABLED)) {    /* the space bar presses it */
            w->pressed = 1;
            user32_InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;
    case WM_KEYUP:
        if (wp == 0x20 && w->pressed) {
            w->pressed = 0;
            button_clicked(hwnd, w, type);
        }
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_GETDLGCODE:
        if (type == 7) return 0x0100;                               /* DLGC_STATIC */
        if (radio) return 0x2000 | 0x0040;                          /* DLGC_BUTTON | DLGC_RADIOBUTTON */
        if (type == 1) return 0x2000 | 0x0010;                      /* DLGC_DEFPUSHBUTTON */
        if (type == 0) return 0x2000 | 0x0020;                      /* DLGC_UNDEFPUSHBUTTON */
        return 0x2000;
    case BM_CLICK:
        button_clicked(hwnd, w, type);
        return 0;
    case BM_GETCHECK:
        return w->checked;
    case BM_SETCHECK:
        w->checked = (int)wp;
        if (type == 9 && w->checked) radio_group_clear(hwnd);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case BM_GETSTATE:
        return (w->checked ? w->checked : 0) | (w->pressed ? 4 : 0) | (focus_wnd == hwnd ? 8 : 0);
    case BM_SETSTATE:
        w->pressed = wp != 0;
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case 0x00F4:                        /* BM_SETSTYLE */
        w->style = (w->style & ~0xffffu) | (DWORD)(wp & 0xffff);
        if (lp) user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case 0x00F6:                        /* BM_GETIMAGE */
    case 0x00F7:                        /* BM_SETIMAGE */
        return 0;
    case WM_ERASEBKGND:
        return 1;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* STATIC: text (SS_LEFT, SS_CENTER, SS_RIGHT, SS_SIMPLE, SS_LEFTNOWORDWRAP),
 * filled and framed rectangles, etched lines and frames, a bitmap
 * (SS_BITMAP: STM_SETIMAGE, or a resource named by its title), an
 * owner-drawn one.  As on Windows, the parent picks the brush and the
 * DC's colours (WM_CTLCOLORSTATIC, DefWindowProc's when it doesn't), and
 * the mouse goes through it to what is under it unless SS_NOTIFY. */
#define SS_TYPEMASK 0x1f
#define SS_ICON 0x03
#define SS_BITMAP 0x0e
#define STM_SETICON 0x0170
#define STM_GETICON 0x0171
#define STM_SETIMAGE 0x0172
#define STM_GETIMAGE 0x0173
#define SS_NOTIFY 0x0100
#define SS_CENTERIMAGE 0x0200
#define SS_REALSIZECONTROL 0x0040
#define SS_NOPREFIX 0x0080

extern WINAPI HANDLE gdi32_CreateCompatibleDC(HANDLE);
extern WINAPI BOOL gdi32_DeleteDC(HANDLE);
extern WINAPI BOOL gdi32_BitBlt(HANDLE, int, int, int, int, HANDLE, int, int, DWORD);
extern WINAPI BOOL gdi32_StretchBlt(HANDLE, int, int, int, int, HANDLE, int, int, int, int, DWORD);
extern WINAPI int gdi32_GetObjectW(HANDLE, int, void *);
WINAPI HANDLE user32_LoadImageW(HANDLE inst, const WCHAR *name, UINT type, int cx, int cy, UINT flags);
WINAPI BOOL user32_SetWindowPos(HANDLE hwnd, HANDLE after, int x, int y, int cx, int cy, UINT flags);

/* the brush to paint a static (or a group box) on, the DC's colours set */
static HANDLE static_brush(wnd *w, HANDLE hwnd, HANDLE dc)
{
    HANDLE parent = w->parent ? w->parent : hwnd;
    HANDLE br = (HANDLE)sendm(parent, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)hwnd);
    if (!br) br = (HANDLE)user32_DefWindowProcW(parent, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)hwnd);
    return br;
}

static int bitmap_size(HANDLE bmp, int *bw, int *bh)
{
    struct { LONG type, w, h, wbytes; WORD planes, bpp; void *bits; } bm;
    if (!bmp || gdi32_GetObjectW(bmp, (int)sizeof bm, &bm) < (int)sizeof bm) return 0;
    *bw = bm.w;
    *bh = bm.h;
    return 1;
}

/* SS_BITMAP: a new picture; the control takes its size unless told not to */
static HANDLE static_set_image(HANDLE hwnd, HANDLE img)
{
    wnd *w = W(hwnd);
    if (!w) return NULL;
    HANDLE old = w->image;
    w->image = img;
    int bw, bh;
    if ((w->style & SS_TYPEMASK) == SS_BITMAP && !(w->style & (SS_CENTERIMAGE | SS_REALSIZECONTROL)) &&
        bitmap_size(img, &bw, &bh))
        user32_SetWindowPos(hwnd, NULL, 0, 0, bw, bh, 0x0002 | 0x0004 | 0x0010);   /* NOMOVE, NOZORDER, NOACTIVATE */
    user32_InvalidateRect(hwnd, NULL, TRUE);
    return old;
}

static void static_paint(HANDLE hwnd, wnd *w, HANDLE dc)
{
    RECT r = { 0, 0, w->cw, w->ch };
    int type = (int)(w->style & SS_TYPEMASK);
    switch (type) {
    case 4: case 5: case 6:                     /* SS_BLACKRECT, SS_GRAYRECT, SS_WHITERECT */
        gdi_fill_rect(dc, &r, gdi_sys_brush(type == 4 ? 21 : type == 5 ? 16 : 20));
        return;
    case 7: case 8: case 9: {                   /* SS_BLACKFRAME, SS_GRAYFRAME, SS_WHITEFRAME */
        uint32_t c = rgb_of(user32_GetSysColor(type == 7 ? 21 : type == 8 ? 16 : 20));
        frame3d(dc, r, c, c);
        return;
    }
    case 0x10: case 0x11: case 0x12: {          /* SS_ETCHEDHORZ, SS_ETCHEDVERT, SS_ETCHEDFRAME */
        uint32_t sh = rgb_of(user32_GetSysColor(16)), hi = rgb_of(user32_GetSysColor(20));
        HANDLE b1 = gdi32_CreateSolidBrush(colorref_of(sh)), b2 = gdi32_CreateSolidBrush(colorref_of(hi));
        if (type == 0x10) {
            RECT a = { 0, 0, w->cw, 1 }, b = { 0, 1, w->cw, 2 };
            gdi_fill_rect(dc, &a, b1);
            gdi_fill_rect(dc, &b, b2);
        } else if (type == 0x11) {
            RECT a = { 0, 0, 1, w->ch }, b = { 1, 0, 2, w->ch };
            gdi_fill_rect(dc, &a, b1);
            gdi_fill_rect(dc, &b, b2);
        } else {
            RECT in = { 1, 1, w->cw, w->ch };
            frame3d(dc, in, hi, hi);
            RECT out = { 0, 0, w->cw - 1, w->ch - 1 };
            frame3d(dc, out, sh, sh);
        }
        gdi32_DeleteObject(b1);
        gdi32_DeleteObject(b2);
        return;
    }
    case 0x0d: {                                /* SS_OWNERDRAW */
        struct {
            UINT type, id, item, action, state;
            HANDLE hwnd, dc;
            RECT rc;
            ULONG_PTR data;
        } di = { 5 /* ODT_STATIC */, (UINT)w->id, 0, 1 /* ODA_DRAWENTIRE */, (w->style & WS_DISABLED) ? 4u : 0u,
                 hwnd, dc, r, 0 };
        if (w->parent) sendm(w->parent, WM_DRAWITEM, (WPARAM)w->id, (LPARAM)(uintptr_t)&di);
        return;
    }
    }
    HANDLE br = static_brush(w, hwnd, dc);
    if (type == SS_BITMAP || type == SS_ICON) {
        gdi_fill_rect(dc, &r, br);
        int bw, bh;
        if (type == SS_BITMAP && bitmap_size(w->image, &bw, &bh)) {
            HANDLE mdc = gdi32_CreateCompatibleDC(dc);
            HANDLE old = gdi32_SelectObject(mdc, w->image);
            if (w->style & SS_CENTERIMAGE)
                gdi32_BitBlt(dc, (w->cw - bw) / 2, (w->ch - bh) / 2, bw, bh, mdc, 0, 0, 0xCC0020);
            else if (w->style & SS_REALSIZECONTROL)
                gdi32_StretchBlt(dc, 0, 0, w->cw, w->ch, mdc, 0, 0, bw, bh, 0xCC0020);
            else
                gdi32_BitBlt(dc, 0, 0, bw, bh, mdc, 0, 0, 0xCC0020);
            gdi32_SelectObject(mdc, old);
            gdi32_DeleteDC(mdc);
        }
        return;
    }
    /* text */
    UINT fmt = type == 1 ? 1 : type == 2 ? 2 : 0;                   /* DT_CENTER, DT_RIGHT */
    if (type == 0 || type == 1 || type == 2) fmt |= 0x10;           /* DT_WORDBREAK */
    if (type == 0x0b) fmt |= 0x20;                                  /* SS_SIMPLE: DT_SINGLELINE */
    if (w->style & SS_NOPREFIX) fmt |= 0x800;                       /* DT_NOPREFIX */
    if (w->style & SS_CENTERIMAGE) fmt = (fmt & ~0x10u) | 0x20 | 0x04;   /* DT_SINGLELINE | DT_VCENTER */
    if (type != 0x0b) gdi_fill_rect(dc, &r, br);
    if (w->style & WS_DISABLED) gdi32_SetTextColor(dc, user32_GetSysColor(17));   /* COLOR_GRAYTEXT */
    if (w->font) gdi32_SelectObject(dc, w->font);
    if (w->title) user32_DrawTextW(dc, w->title, -1, &r, fmt);
}

static LRESULT WINAPI static_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    wnd *w = W(hwnd);
    if (!w) return 0;
    int type = (int)(w->style & SS_TYPEMASK);
    switch (msg) {
    case WM_CREATE: {
        /* SS_BITMAP's title names its picture among the module's resources */
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        if (type == SS_BITMAP && cs->lpszName && (is_atom(cs->lpszName) || *(const WCHAR *)cs->lpszName)) {
            HANDLE img = user32_LoadImageW(cs->hInstance, cs->lpszName, 0 /* IMAGE_BITMAP */, 0, 0, 0);
            if (img) static_set_image(hwnd, img);
        }
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        static_paint(hwnd, w, dc);
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return (w->style & SS_NOTIFY) ? 1 /* HTCLIENT */ : -1 /* HTTRANSPARENT */;
    case WM_GETDLGCODE:
        return 0x0100;                          /* DLGC_STATIC */
    case WM_ENABLE:
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case STM_SETIMAGE:
    case STM_SETICON:
        if (msg == STM_SETIMAGE && wp != 0 && wp != 1) return 0;   /* IMAGE_BITMAP, IMAGE_ICON */
        return (LRESULT)(uintptr_t)static_set_image(hwnd, msg == STM_SETICON ? (HANDLE)wp : (HANDLE)lp);
    case STM_GETIMAGE:
    case STM_GETICON:
        return (LRESULT)(uintptr_t)w->image;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the screen ---- */

#define SM_CXSCREEN 0
#define SM_CYSCREEN 1

WINAPI int user32_GetSystemMetrics(int i)
{
    screen();
    switch (i) {
    case SM_CXSCREEN: case 16: case 61: case 78: return screen_w;    /* ..., SM_CXFULLSCREEN, SM_CXMAXIMIZED, SM_CXVIRTUALSCREEN */
    case SM_CYSCREEN: case 62: case 79: return screen_h;
    case 17: return screen_h - CAPTION_H - 30;                       /* SM_CYFULLSCREEN */
    case 2: case 3: return 17;                                       /* scroll bars */
    case 4: return CAPTION_H;                                        /* SM_CYCAPTION */
    case 5: case 6: return 1;                                        /* SM_CXBORDER */
    case 7: case 8: return DLGFRAME_W;                               /* SM_CXDLGFRAME */
    case 32: case 33: return FRAME_W;                                /* SM_CXFRAME */
    case 11: case 12: case 13: case 14: return 32;                   /* icons, cursors */
    case 15: return 20;                                              /* SM_CYMENU */
    case 19: return 1;                                               /* SM_MOUSEPRESENT */
    case 28: return 112;                                             /* SM_CXMIN */
    case 29: return 27;
    case 30: case 31: return 18;                                     /* SM_CXSIZE */
    case 34: return 112;
    case 35: return 27;
    case 36: case 37: return 4;                                      /* SM_CXDOUBLECLK */
    case 43: return 3;                                               /* SM_CMOUSEBUTTONS */
    case 49: case 50: return 16;                                     /* small icons */
    case 75: return 1;                                               /* SM_MOUSEWHEELPRESENT */
    case 80: return 1;                                               /* SM_CMONITORS */
    case 76: case 77: return 0;
    case 92: return 0;                                               /* SM_CXPADDEDBORDER */
    }
    return 0;
}

WINAPI int user32_GetSystemMetricsForDpi(int i, UINT dpi) { return user32_GetSystemMetrics(i); }

WINAPI BOOL user32_SystemParametersInfoW(UINT action, UINT ui, void *pv, UINT win_ini)
{
    switch (action) {
    case 0x0030: /* SPI_GETWORKAREA */
        screen();
        *(RECT *)pv = (RECT){ 0, 0, screen_w, screen_h - 30 };
        return TRUE;
    case 0x0068: /* SPI_GETWHEELSCROLLLINES */
        *(UINT *)pv = 3;
        return TRUE;
    case 0x0010: /* SPI_GETSCREENSAVEACTIVE */
    case 0x0048: /* SPI_GETFONTSMOOTHING */
        *(BOOL *)pv = FALSE;
        return TRUE;
    case 0x0003: /* SPI_GETKEYBOARDSPEED, etc. */
        *(DWORD *)pv = 31;
        return TRUE;
    case 0x0016: /* SPI_GETKEYBOARDDELAY */
        *(int *)pv = 1;
        return TRUE;
    }
    return FALSE;
}

WINAPI BOOL user32_SystemParametersInfoA(UINT action, UINT ui, void *pv, UINT win_ini)
{
    return user32_SystemParametersInfoW(action, ui, pv, win_ini);
}

typedef struct {
    DWORD cbSize;
    RECT rcMonitor, rcWork;
    DWORD dwFlags;
    WCHAR szDevice[32];
} MONITORINFOEXW;

#define MONITOR ((HANDLE)0x20001)

WINAPI HANDLE user32_MonitorFromWindow(HANDLE hwnd, DWORD flags) { return MONITOR; }
WINAPI HANDLE user32_MonitorFromPoint(POINT p, DWORD flags) { return MONITOR; }
WINAPI HANDLE user32_MonitorFromRect(const RECT *r, DWORD flags) { return MONITOR; }

WINAPI BOOL user32_GetMonitorInfoW(HANDLE mon, MONITORINFOEXW *mi)
{
    screen();
    mi->rcMonitor = (RECT){ 0, 0, screen_w, screen_h };
    mi->rcWork = (RECT){ 0, 0, screen_w, screen_h - 30 };
    mi->dwFlags = 1;    /* MONITORINFOF_PRIMARY */
    if (mi->cbSize >= sizeof(MONITORINFOEXW)) {
        static const char dev[] = "\\\\.\\DISPLAY1";
        for (size_t i = 0; i < sizeof dev; i++) mi->szDevice[i] = (WCHAR)dev[i];
    }
    return TRUE;
}

WINAPI BOOL user32_GetMonitorInfoA(HANDLE mon, MONITORINFOEXW *mi)
{
    DWORD size = mi->cbSize;
    mi->cbSize = 40;
    user32_GetMonitorInfoW(mon, mi);
    mi->cbSize = size;
    return TRUE;
}

typedef BOOL(WINAPI *MONITORENUMPROC)(HANDLE, HANDLE, RECT *, LPARAM);

WINAPI BOOL user32_EnumDisplayMonitors(HANDLE dc, const RECT *clip, MONITORENUMPROC fn, LPARAM data)
{
    RECT r = { 0, 0, screen_w, screen_h };
    fn(MONITOR, dc, &r, data);
    return TRUE;
}

/* DEVMODEW: only the fields programs look at */
#define DM_BITSPERPEL 0x40000
#define DM_PELSWIDTH 0x80000
#define DM_PELSHEIGHT 0x100000
#define DM_DISPLAYFREQUENCY 0x400000

WINAPI BOOL user32_EnumDisplaySettingsW(const WCHAR *dev, DWORD mode, BYTE *dm)
{
    /* one mode: the screen as it is (ENUM_CURRENT_SETTINGS, ENUM_REGISTRY_SETTINGS or mode 0) */
    if (mode != 0xffffffffu && mode != 0xfffffffeu && mode != 0) return FALSE;
    screen();
    DWORD fields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    DWORD bpp = 32, w = (DWORD)screen_w, h = (DWORD)screen_h, hz = 60;
    memcpy(dm + 72, &fields, 4);
    memcpy(dm + 168, &bpp, 4);
    memcpy(dm + 172, &w, 4);
    memcpy(dm + 176, &h, 4);
    memcpy(dm + 184, &hz, 4);
    return TRUE;
}

WINAPI BOOL user32_EnumDisplaySettingsA(const char *dev, DWORD mode, BYTE *dm)
{
    /* DEVMODEA's strings are half as long: its fields sit 64 bytes earlier */
    if (mode != 0xffffffffu && mode != 0xfffffffeu && mode != 0) return FALSE;
    screen();
    DWORD fields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    DWORD bpp = 32, w = (DWORD)screen_w, h = (DWORD)screen_h, hz = 60;
    memcpy(dm + 40, &fields, 4);
    memcpy(dm + 104, &bpp, 4);
    memcpy(dm + 108, &w, 4);
    memcpy(dm + 112, &h, 4);
    memcpy(dm + 120, &hz, 4);
    return TRUE;
}

WINAPI LONG user32_ChangeDisplaySettingsW(BYTE *dm, DWORD flags)
{
    /* the screen's mode is the window system's; asking for the one it
     * already has is fine, anything else is refused */
    if (!dm) return 0;
    DWORD fields, w, h;
    memcpy(&fields, dm + 72, 4);
    memcpy(&w, dm + 172, 4);
    memcpy(&h, dm + 176, 4);
    if ((fields & DM_PELSWIDTH) && (int)w != screen_w) return -2;    /* DISP_CHANGE_BADMODE */
    if ((fields & DM_PELSHEIGHT) && (int)h != screen_h) return -2;
    return 0;
}

WINAPI LONG user32_ChangeDisplaySettingsExW(const WCHAR *dev, BYTE *dm, HANDLE hwnd, DWORD flags, void *param)
{
    return user32_ChangeDisplaySettingsW(dm, flags);
}

WINAPI LONG user32_ChangeDisplaySettingsA(BYTE *dm, DWORD flags)
{
    /* DEVMODEA: the same fields, 64 bytes earlier */
    if (!dm) return 0;
    DWORD fields, w, h;
    memcpy(&fields, dm + 40, 4);
    memcpy(&w, dm + 108, 4);
    memcpy(&h, dm + 112, 4);
    if ((fields & DM_PELSWIDTH) && (int)w != screen_w) return -2;
    if ((fields & DM_PELSHEIGHT) && (int)h != screen_h) return -2;
    return 0;
}

WINAPI LONG user32_ChangeDisplaySettingsExA(const char *dev, BYTE *dm, HANDLE hwnd, DWORD flags, void *param)
{
    return user32_ChangeDisplaySettingsA(dm, flags);
}

/* comctl32: the common controls are drawn by the window system's own
 * classes, which need no setting up */
WINAPI void comctl32_InitCommonControls(void)
{
}

WINAPI BOOL comctl32_InitCommonControlsEx(const void *icc)
{
    return icc != NULL;
}

/* ---- cursors, icons, colours, DPI ---- */

static int cursor_shown;

WINAPI HANDLE user32_LoadCursorW(HANDLE inst, const WCHAR *name) { return (HANDLE)(uintptr_t)(0x30000 | ((uintptr_t)name & 0xffff)); }
WINAPI HANDLE user32_LoadCursorA(HANDLE inst, const char *name) { return user32_LoadCursorW(inst, (const WCHAR *)name); }
WINAPI HANDLE user32_LoadIconW(HANDLE inst, const WCHAR *name) { return (HANDLE)(uintptr_t)(0x40000 | ((uintptr_t)name & 0xffff)); }
WINAPI HANDLE user32_LoadIconA(HANDLE inst, const char *name) { return user32_LoadIconW(inst, (const WCHAR *)name); }

static HANDLE cur_cursor;
WINAPI HANDLE user32_SetCursor(HANDLE c)
{
    HANDLE old = cur_cursor;
    cur_cursor = c;
    return old;
}
WINAPI HANDLE user32_GetCursor(void) { return cur_cursor; }
/* What a game asks of the pointer, for the active window: hidden
 * (ShowCursor's count below 0), kept inside ClipCursor's rectangle, or
 * locked (DirectInput's exclusive mouse).  Gui lock held. */

static void pointer_mode(void)
{
    static dw_window *last_dw;
    static uint32_t last_mode;
    static RECT last_rect;
    wnd *t = W(active_wnd) ? top_of(W(active_wnd)) : NULL;
    if (!t || !t->dw) return;
    uint32_t mode = (cursor_shown < 0 ? DW_PTR_HIDE : 0) | (mouse_locked ? DW_PTR_LOCK | DW_PTR_HIDE : 0);
    RECT r = { 0, 0, 0, 0 };
    if (clip_on) {
        int sx, sy;
        screen_origin(t, &sx, &sy);
        r = (RECT){ clip_rect.left - sx, clip_rect.top - sy, clip_rect.right - sx, clip_rect.bottom - sy };
        mode |= DW_PTR_CONFINE;
    }
    if (t->dw == last_dw && mode == last_mode && !memcmp(&r, &last_rect, sizeof r)) return;
    last_dw = t->dw;
    last_mode = mode;
    last_rect = r;
    dw_set_pointer(t->dw, mode, r.left, r.top, r.right - r.left, r.bottom - r.top);
}

void gui_mouse_lock(int on)
{
    gui_lock();
    mouse_locked = on;
    pointer_mode();
    gui_unlock();
}

WINAPI int user32_ShowCursor(BOOL show)
{
    gui_lock();
    int r = cursor_shown += show ? 1 : -1;
    pointer_mode();
    gui_unlock();
    return r;
}

WINAPI BOOL user32_ClipCursor(const RECT *r)
{
    gui_lock();
    clip_on = r != NULL;
    if (r) clip_rect = *r;
    pointer_mode();
    gui_unlock();
    return TRUE;
}

WINAPI BOOL user32_GetClipCursor(RECT *r)
{
    if (!r) return FALSE;
    *r = clip_on ? clip_rect : (RECT){ 0, 0, screen_w, screen_h };
    return TRUE;
}
WINAPI BOOL user32_DestroyCursor(HANDLE c) { return TRUE; }
WINAPI BOOL user32_DestroyIcon(HANDLE c) { return TRUE; }
/* LoadImage: bitmaps from a .bmp file (LR_LOADFROMFILE) or from a 32-bit
 * program's resources (pe32.c's gui_res_bitmap), scaled to cx x cy when
 * asked (LR_DEFAULTSIZE or 0: the picture's own size).  Icons and cursors
 * stay the stand-in handles LoadIcon gives. */
#define IMAGE_BITMAP 0
#define LR_LOADFROMFILE 0x0010
HANDLE (*gui_res_bitmap)(HANDLE inst, const WCHAR *name, int cx, int cy);

static HANDLE bitmap_file(const char *path, int cx, int cy)
{
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) {
        set_error(2);                               /* ERROR_FILE_NOT_FOUND */
        return NULL;
    }
    off_t n = lseek(fd, 0, SEEK_END);
    uint8_t *b = n > 54 && n < (64 << 20) ? malloc((size_t)n) : NULL;
    HANDLE r = NULL;
    if (b && pread(fd, b, (size_t)n, 0) == n && b[0] == 'B' && b[1] == 'M') {
        uint32_t off;
        memcpy(&off, b + 10, 4);                    /* bfOffBits */
        if (off >= 14 + 40 && off < (uint32_t)n) r = gdi_bitmap_from_dib(b + 14, (size_t)n - 14, b + off, cx, cy);
    }
    free(b);
    close(fd);
    if (!r) set_error(ERROR_INVALID_PARAMETER);
    return r;
}

WINAPI HANDLE user32_LoadImageW(HANDLE inst, const WCHAR *name, UINT type, int cx, int cy, UINT flags)
{
    if (type == IMAGE_BITMAP && name) {
        if (flags & LR_LOADFROMFILE) {
            char *p = is_atom(name) ? NULL : wwin_to_unix(name);
            HANDLE r = bitmap_file(p, cx, cy);
            free(p);
            return r;
        }
        if (gui_res_bitmap) return gui_res_bitmap(inst, name, cx, cy);
    }
    return (HANDLE)(uintptr_t)(0x40000 | ((uintptr_t)name & 0xffff));
}

WINAPI HANDLE user32_LoadImageA(HANDLE inst, const char *name, UINT type, int cx, int cy, UINT flags)
{
    if (!name || is_atom(name)) return user32_LoadImageW(inst, (const WCHAR *)name, type, cx, cy, flags);
    WCHAR *w = u2w(name, -1, NULL);
    HANDLE r = user32_LoadImageW(inst, w, type, cx, cy, flags);
    free(w);
    return r;
}

WINAPI HANDLE user32_LoadBitmapW(HANDLE inst, const WCHAR *name) { return user32_LoadImageW(inst, name, IMAGE_BITMAP, 0, 0, 0); }
WINAPI HANDLE user32_LoadBitmapA(HANDLE inst, const char *name) { return user32_LoadImageA(inst, name, IMAGE_BITMAP, 0, 0, 0); }

WINAPI DWORD user32_GetSysColor(int i)
{
    static const COLORREF colors[31] = {
        0xc8d0d4, 0xa56e3a, 0x6a240a, 0x808080, 0xc8d0d4, 0xffffff, 0x000000, 0x000000, 0x000000, 0xffffff,
        0xc8d0d4, 0xc8d0d4, 0x808080, 0x6a240a, 0xffffff, 0xc8d0d4, 0x808080, 0x808080, 0x000000, 0xc8d0d4,
        0xffffff, 0x404040, 0xc8d0d4, 0x000000, 0xe1ffff, 0xb5b5b5, 0x800000, 0xf0caa6, 0xc0c0c0, 0x6a240a, 0xc8d0d4,
    };
    return i >= 0 && i < 31 ? colors[i] : 0;
}

WINAPI HANDLE user32_GetSysColorBrush(int i) { return gdi_sys_brush(i); }

WINAPI BOOL user32_SetProcessDPIAware(void) { return TRUE; }
WINAPI BOOL user32_IsProcessDPIAware(void) { return TRUE; }
WINAPI BOOL user32_SetProcessDpiAwarenessContext(HANDLE ctx) { return TRUE; }
WINAPI HANDLE user32_SetThreadDpiAwarenessContext(HANDLE ctx) { return (HANDLE)(intptr_t)-4; }
WINAPI UINT user32_GetDpiForWindow(HANDLE hwnd) { return 96; }
WINAPI UINT user32_GetDpiForSystem(void) { return 96; }

/* ---- rectangles ---- */

WINAPI BOOL user32_SetRect(RECT *r, int l, int t, int rr, int b)
{
    *r = (RECT){ l, t, rr, b };
    return TRUE;
}
WINAPI BOOL user32_SetRectEmpty(RECT *r)
{
    *r = (RECT){ 0, 0, 0, 0 };
    return TRUE;
}
WINAPI BOOL user32_CopyRect(RECT *d, const RECT *s)
{
    *d = *s;
    return TRUE;
}
WINAPI BOOL user32_InflateRect(RECT *r, int dx, int dy)
{
    r->left -= dx;
    r->top -= dy;
    r->right += dx;
    r->bottom += dy;
    return TRUE;
}
WINAPI BOOL user32_OffsetRect(RECT *r, int dx, int dy)
{
    r->left += dx;
    r->top += dy;
    r->right += dx;
    r->bottom += dy;
    return TRUE;
}
WINAPI BOOL user32_IsRectEmpty(const RECT *r) { return rect_empty_r(r); }
WINAPI BOOL user32_PtInRect(const RECT *r, POINT p) { return p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
WINAPI BOOL user32_EqualRect(const RECT *a, const RECT *b) { return !memcmp(a, b, sizeof *a); }
WINAPI BOOL user32_IntersectRect(RECT *d, const RECT *a, const RECT *b)
{
    *d = rect_and_r(*a, *b);
    return !rect_empty_r(d);
}
WINAPI BOOL user32_UnionRect(RECT *d, const RECT *a, const RECT *b)
{
    RECT r = { 0, 0, 0, 0 };
    rect_union(&r, a);
    rect_union(&r, b);
    *d = r;
    return !rect_empty_r(d);
}
WINAPI BOOL user32_SubtractRect(RECT *d, const RECT *a, const RECT *b)
{
    /* only when b takes a whole side off a does the result shrink */
    RECT r = *a;
    if (b->left <= r.left && b->right >= r.right) {
        if (b->top <= r.top && b->bottom > r.top) r.top = b->bottom;
        else if (b->bottom >= r.bottom && b->top < r.bottom) r.bottom = b->top;
    } else if (b->top <= r.top && b->bottom >= r.bottom) {
        if (b->left <= r.left && b->right > r.left) r.left = b->right;
        else if (b->right >= r.right && b->left < r.right) r.right = b->left;
    }
    if (rect_empty_r(&r)) r = (RECT){ 0, 0, 0, 0 };
    *d = r;
    return !rect_empty_r(d);
}

/* ---- MessageBox as a window ----
 *
 * A box of its own class ("#32770", the dialog class) with the text, an
 * icon drawn with GDI and one button per answer.  MessageBox runs its own
 * message loop until an answer is chosen, as Windows does: other windows
 * of the program keep getting their messages, the owner is disabled
 * meanwhile.  Enter picks the default button, Esc cancels when there is
 * a way to, the arrow keys and Tab move between buttons, and a button's
 * underlined letter picks it. */

extern WINAPI HANDLE gdi32_SelectObject(HANDLE, HANDLE);
extern WINAPI HANDLE gdi32_CreatePen(int, int, COLORREF);
extern WINAPI BOOL gdi32_Ellipse(HANDLE, int, int, int, int);
extern WINAPI BOOL gdi32_Polygon(HANDLE, const POINT *, int);
extern WINAPI COLORREF gdi32_SetTextColor(HANDLE, COLORREF);
extern WINAPI int gdi32_SetBkMode(HANDLE, int);

#define MB_TYPEMASK 0x0F
#define MB_ICONMASK 0xF0
#define MB_DEFMASK 0xF00
#define IDOK 1
#define IDCANCEL 2
#define IDABORT 3
#define IDRETRY 4
#define IDIGNORE 5
#define IDYES 6
#define IDNO 7
#define IDTRYAGAIN 10
#define IDCONTINUE 11
#define DT_WORDBREAK 0x10
#define DT_CALCRECT_ 0x400
#define DT_NOPREFIX 0x800
#define MSGBOX_TEXT_MAX 420                     /* widest line of text, pixels */

typedef struct {
    int ids[3], n, focus, cancel;           /* cancel: the id Esc and the close box give, 0 none */
    int result, icon;
    const WCHAR *text;
    RECT text_rc, btn[3];
} msgbox;

static __thread msgbox *box_now;

static const char *button_label(int id, int ko)
{
    switch (id) {
    case IDOK: return ko ? "확인" : "OK";
    case IDCANCEL: return ko ? "취소" : "Cancel";
    case IDABORT: return ko ? "중단(&A)" : "&Abort";
    case IDRETRY: return ko ? "다시 시도(&R)" : "&Retry";
    case IDIGNORE: return ko ? "무시(&I)" : "&Ignore";
    case IDYES: return ko ? "예(&Y)" : "&Yes";
    case IDNO: return ko ? "아니요(&N)" : "&No";
    case IDTRYAGAIN: return ko ? "다시 시도(&T)" : "&Try Again";
    case IDCONTINUE: return ko ? "계속(&C)" : "&Continue";
    }
    return "?";
}

/* the letter after '&' in a label, upper case, 0 for none */
static int mnemonic(const char *label)
{
    const char *p = strchr(label, '&');
    if (!p || !p[1]) return 0;
    int c = (unsigned char)p[1];
    return c >= 'a' && c <= 'z' ? c - 32 : c;
}

static void box_icon(HANDLE dc, int kind, int x, int y)
{
    int s = 32;
    if (!kind) return;
    HANDLE pen = gdi32_CreatePen(0, 1, kind == 1 ? 0x0000a0 : kind == 3 ? 0x0090c0 : 0xa04000);
    HANDLE br = gdi32_CreateSolidBrush(kind == 1 ? 0x2020d0 : kind == 3 ? 0x20d0f0 : 0xd07020);
    HANDLE op = gdi32_SelectObject(dc, pen), ob = gdi32_SelectObject(dc, br);
    if (kind == 3) {
        POINT tri[3] = { { x + s / 2, y }, { x + s, y + s - 2 }, { x, y + s - 2 } };
        gdi32_Polygon(dc, tri, 3);
    } else {
        gdi32_Ellipse(dc, x, y, x + s, y + s);
    }
    gdi32_SelectObject(dc, op);
    gdi32_SelectObject(dc, ob);
    gdi32_DeleteObject(pen);
    gdi32_DeleteObject(br);
    /* the sign in it, in the font: x, ?, ! or i */
    static const WCHAR signs[5][2] = { { 0 }, { 'X', 0 }, { '?', 0 }, { '!', 0 }, { 'i', 0 } };
    gdi32_SetBkMode(dc, 1);
    gdi32_SetTextColor(dc, kind == 3 ? 0x000000 : 0xffffff);
    RECT r = { x, y + (kind == 3 ? 6 : 0), x + s, y + s };
    user32_DrawTextW(dc, signs[kind], 1, &r, 0x25 | DT_NOPREFIX);
}

static LRESULT dialog_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp, int *handled);

static LRESULT WINAPI msgbox_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    msgbox *b = box_now;
    wnd *w = W(hwnd);
    int handled = 0;
    LRESULT dr = dialog_proc(hwnd, msg, wp, lp, &handled);   /* a dialog from a template */
    if (handled) return dr;
    if (!b || !w) return user32_DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        /* a white band for the text above the buttons' grey, like Windows */
        RECT band = { 0, 0, w->cw, b->btn[0].top - 12 };
        gdi_fill_rect(dc, &band, gdi_stock_brush(0));
        box_icon(dc, b->icon, 20, 18);
        gdi32_SetBkMode(dc, 1);
        gdi32_SetTextColor(dc, 0);
        RECT tr = b->text_rc;
        user32_DrawTextW(dc, b->text, -1, &tr, DT_WORDBREAK | DT_NOPREFIX);
        /* the focused button gets a dark frame around it */
        RECT f = b->btn[b->focus];
        frame3d(dc, (RECT){ f.left - 2, f.top - 2, f.right + 2, f.bottom + 2 }, 0x202020, 0x202020);
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_COMMAND: {
        int id = (int)(wp & 0xffff);
        for (int i = 0; i < b->n; i++)
            if (b->ids[i] == id) b->result = id;
        return 0;
    }
    case WM_KEYDOWN: {
        int ko = crt_korean();
        if (wp == VK_RETURN || wp == ' ') {
            b->result = b->ids[b->focus];
        } else if (wp == VK_ESCAPE) {
            if (b->cancel) b->result = b->cancel;
        } else if (wp == 0x09 || wp == 0x27 || wp == 0x28) {          /* Tab, right, down */
            b->focus = (b->focus + 1) % b->n;
            user32_InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == 0x25 || wp == 0x26) {                          /* left, up */
            b->focus = (b->focus + b->n - 1) % b->n;
            user32_InvalidateRect(hwnd, NULL, FALSE);
        } else {
            for (int i = 0; i < b->n; i++)
                if ((int)wp == mnemonic(button_label(b->ids[i], ko))) b->result = b->ids[i];
        }
        return 0;
    }
    case WM_CLOSE:
        if (b->cancel) b->result = b->cancel;
        return 0;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* Show a message box and wait for the answer.  -1: no box to show here
 * (a console program without a window system), so the caller asks on
 * the console instead. */
int gui_message_box(HANDLE owner, const WCHAR *text, const WCHAR *caption, UINT type)
{
    gui_lock();
    int have = dw_ok();
    gui_unlock();
    if (!have && w64_image.subsystem != 2) return -1;
    if (box_now) return -1;                         /* one at a time per thread */
    builtins();
    msgbox b;
    memset(&b, 0, sizeof b);
    static const WCHAR empty[1] = { 0 };
    b.text = text ? text : empty;
    switch (type & MB_TYPEMASK) {
    case 1: b.ids[0] = IDOK, b.ids[1] = IDCANCEL, b.n = 2, b.cancel = IDCANCEL; break;
    case 2: b.ids[0] = IDABORT, b.ids[1] = IDRETRY, b.ids[2] = IDIGNORE, b.n = 3; break;
    case 3: b.ids[0] = IDYES, b.ids[1] = IDNO, b.ids[2] = IDCANCEL, b.n = 3, b.cancel = IDCANCEL; break;
    case 4: b.ids[0] = IDYES, b.ids[1] = IDNO, b.n = 2; break;
    case 5: b.ids[0] = IDRETRY, b.ids[1] = IDCANCEL, b.n = 2, b.cancel = IDCANCEL; break;
    case 6: b.ids[0] = IDCANCEL, b.ids[1] = IDTRYAGAIN, b.ids[2] = IDCONTINUE, b.n = 3, b.cancel = IDCANCEL; break;
    default: b.ids[0] = IDOK, b.n = 1, b.cancel = IDOK; break;
    }
    int def = (int)(type & MB_DEFMASK) >> 8;
    b.focus = def < b.n ? def : 0;
    switch (type & MB_ICONMASK) {
    case 0x10: b.icon = 1; break;                   /* MB_ICONERROR */
    case 0x20: b.icon = 2; break;                   /* MB_ICONQUESTION */
    case 0x30: b.icon = 3; break;                   /* MB_ICONWARNING */
    case 0x40: b.icon = 4; break;                   /* MB_ICONINFORMATION */
    }
    int ko = crt_korean();

    /* measure the text with the font a window's DC starts with */
    HANDLE sdc = gdi_window_dc(NULL, 0, NULL);
    RECT tr = { 0, 0, MSGBOX_TEXT_MAX, 0 };
    user32_DrawTextW(sdc, b.text, -1, &tr, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT_);
    int bw = 88, bh = 26, gap = 10;
    for (int i = 0; i < b.n; i++) {
        WCHAR lw[40];
        const char *l = button_label(b.ids[i], ko);
        int k = 0;
        for (const unsigned char *p = (const unsigned char *)l; *p && k < 39;) {
            uint32_t c = *p++;
            if (c >= 0xe0 && p[0] && p[1]) c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63), p += 2;
            else if (c >= 0xc0 && p[0]) c = (c & 31) << 6 | (p[0] & 63), p += 1;
            if (c != '&') lw[k++] = (WCHAR)c;
        }
        SIZE sz;
        if (gdi32_GetTextExtentPoint32W(sdc, lw, k, &sz) && sz.cx + 24 > bw) bw = sz.cx + 24;
    }
    gdi_release_dc(sdc);
    int icon_w = b.icon ? 32 + 16 : 0;
    int text_w = tr.right - tr.left, text_h = tr.bottom - tr.top;
    if (text_h < 16) text_h = 16;
    int band_h = (text_h > 32 ? text_h : 32) + 2 * 20;
    int buttons_w = b.n * bw + (b.n - 1) * gap;
    int cw = 20 + icon_w + text_w + 24;
    if (cw < buttons_w + 2 * 16) cw = buttons_w + 2 * 16;
    if (cw < 240) cw = 240;
    int ch = band_h + 12 + bh + 12;
    b.text_rc = (RECT){ 20 + icon_w, 20 + (text_h < 32 && b.icon ? (32 - text_h) / 2 : 0), 20 + icon_w + text_w + 4,
                        20 + text_h + 32 };
    int x0 = cw - 16 - buttons_w;
    for (int i = 0; i < b.n; i++)
        b.btn[i] = (RECT){ x0 + i * (bw + gap), band_h + 12, x0 + i * (bw + gap) + bw, band_h + 12 + bh };

    /* the window: caption and close box, not resizable */
    static const WCHAR cls[] = { '#', '3', '2', '7', '7', '0', 0 };
    static const WCHAR err_ko[] = { 0xc624, 0xb958, 0 }, err_en[] = { 'E', 'r', 'r', 'o', 'r', 0 };
    const WCHAR *title = caption ? caption : ko ? err_ko : err_en;
    DWORD style = WS_POPUP | WS_CAPTION | 0x00080000u;     /* WS_SYSMENU */
    RECT wr = { 0, 0, cw, ch };
    user32_AdjustWindowRectEx(&wr, style, FALSE, 0);
    int sw, sh;
    gui_screen_size(&sw, &sh);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    box_now = &b;
    HANDLE hwnd = create_window(0, cls, title, style, (sw - ww) / 2, (sh - wh) / 2, ww, wh, owner, NULL, NULL, NULL);
    if (!hwnd) {
        box_now = NULL;
        return -1;
    }
    static const WCHAR btn_cls[] = { 'B', 'U', 'T', 'T', 'O', 'N', 0 };
    for (int i = 0; i < b.n; i++) {
        WCHAR lw[40];
        const char *l = button_label(b.ids[i], ko);
        int k = 0;
        for (const unsigned char *p = (const unsigned char *)l; *p && k < 39;) {
            uint32_t c = *p++;
            if (c >= 0xe0 && p[0] && p[1]) c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63), p += 2;
            else if (c >= 0xc0 && p[0]) c = (c & 31) << 6 | (p[0] & 63), p += 1;
            lw[k++] = (WCHAR)c;
        }
        lw[k] = 0;
        create_window(0, btn_cls, lw, WS_CHILD | WS_VISIBLE, b.btn[i].left, b.btn[i].top, bw, bh, hwnd,
                      (HANDLE)(uintptr_t)b.ids[i], NULL, NULL);
    }
    int owner_on = owner && user32_IsWindowEnabled(owner);
    if (owner_on) user32_EnableWindow(owner, FALSE);
    user32_ShowWindow(hwnd, 5);                     /* SW_SHOW */
    user32_SetFocus(hwnd);

    MSG m;
    int quit = 0, quit_code = 0;
    while (!b.result) {
        BOOL r = user32_GetMessageW(&m, NULL, 0, 0);
        if (r == 0) {                               /* WM_QUIT: answer as cancel and pass it on */
            quit = 1;
            quit_code = (int)m.wParam;
            b.result = b.cancel ? b.cancel : b.ids[b.focus];
            break;
        }
        if (r < 0) break;
        /* keys typed into the box's buttons are the box's */
        if (m.message == WM_KEYDOWN && m.hwnd != hwnd && user32_GetParent(m.hwnd) == hwnd) m.hwnd = hwnd;
        user32_TranslateMessage(&m);
        user32_DispatchMessageW(&m);
    }
    if (owner_on) user32_EnableWindow(owner, TRUE);
    user32_DestroyWindow(hwnd);
    box_now = NULL;
    if (owner && user32_IsWindow(owner)) user32_SetFocus(owner);
    if (quit) user32_PostQuitMessage(quit_code);
    return b.result ? b.result : b.cancel ? b.cancel : IDOK;
}

/* WaitForInputIdle: Windows waits until a new GUI program first waits
 * for input.  A launcher calls it before waiting for its child; here the
 * child's first window has no such moment to wait for, and a console
 * child returns at once on Windows too, so this doesn't wait. */
WINAPI DWORD user32_WaitForInputIdle(HANDLE process, DWORD ms)
{
    return 0;
}

/* ---- dialogs from templates ----
 *
 * DLGTEMPLATE and DLGTEMPLATEEX (the same in 32- and 64-bit programs):
 * a #32770 window sized in dialog units, its controls made from the
 * items, the dialog procedure called for each message before the
 * defaults (Enter: the default button or IDOK, Esc and the close box:
 * IDCANCEL).  DialogBox* runs its own message loop until EndDialog.
 * A 32-bit program's dialog procedure is called through the caller
 * the 32-bit layer passes in (pe32.c).
 */

#define WM_INITDIALOG 0x0110
#define DS_SETFONT 0x40
#define DIALOG_MAX 32

typedef struct {
    HANDLE hwnd;
    void *proc;
    intptr_t (*caller)(void *proc, HANDLE, UINT, WPARAM, LPARAM);
    int ended;
    intptr_t result;
    LONG_PTR msgresult, user;
    HANDLE font;                        /* DS_SETFONT's, the dialog's to delete */
    int bx, by;                         /* its base units: 4 x and 8 y dialog units */
} dialog;

static dialog dialogs[DIALOG_MAX];
static pthread_mutex_t dialogs_lock = PTHREAD_MUTEX_INITIALIZER;

static dialog *dialog_of(HANDLE hwnd)
{
    if (!hwnd) return NULL;
    pthread_mutex_lock(&dialogs_lock);
    dialog *d = NULL;
    for (int i = 0; i < DIALOG_MAX && !d; i++)
        if (dialogs[i].hwnd == hwnd) d = &dialogs[i];
    pthread_mutex_unlock(&dialogs_lock);
    return d;
}

static intptr_t call_dlgproc(dialog *d, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!d->proc) return 0;
    if (d->caller) return d->caller(d->proc, d->hwnd, msg, wp, lp);
    return ((intptr_t(WINAPI *)(HANDLE, UINT, WPARAM, LPARAM))d->proc)(d->hwnd, msg, wp, lp);
}

static LRESULT dialog_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp, int *handled)
{
    dialog *d = dialog_of(hwnd);
    if (!d) return 0;
    *handled = 1;
    d->msgresult = 0;
    intptr_t r = call_dlgproc(d, msg, wp, lp);
    if (r) {
        /* handled by the program: these messages answer with the value itself */
        if (msg == WM_INITDIALOG || msg == WM_CTLCOLORBTN || msg == WM_CTLCOLORSTATIC ||
            (msg >= 0x0132 && msg <= 0x0138))
            return r;
        return d->msgresult;
    }
    switch (msg) {
    case WM_CLOSE:
        user32_PostMessageW(hwnd, WM_COMMAND, IDCANCEL, (LPARAM)user32_GetDlgItem(hwnd, IDCANCEL));
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_RETURN) user32_PostMessageW(hwnd, WM_COMMAND, IDOK, (LPARAM)user32_GetDlgItem(hwnd, IDOK));
        else if (wp == VK_ESCAPE) user32_PostMessageW(hwnd, WM_COMMAND, IDCANCEL, 0);
        return 0;
    case WM_ERASEBKGND: {
        /* the brush the dialog picks for itself (WM_CTLCOLORDLG), as DefDlgProc does */
        wnd *w = W(hwnd);
        if (w) {
            RECT rc = { 0, 0, w->cw, w->ch };
            HANDLE br = (HANDLE)sendm(hwnd, 0x0136 /* WM_CTLCOLORDLG */, wp, (LPARAM)hwnd);
            gdi_fill_rect((HANDLE)wp, &rc, br ? br : gdi_sys_brush(15));
        }
        return 1;
    }
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* an item's class, title or the menu: none, an ordinal, or a string */
static const uint16_t *sz_or_ord(const uint16_t *p, const WCHAR **str, int *ord)
{
    *str = NULL;
    *ord = -1;
    if (*p == 0) return p + 1;
    if (*p == 0xffff) {
        *ord = p[1];
        return p + 2;
    }
    *str = (const WCHAR *)p;
    while (*p) p++;
    return p + 1;
}

static const uint16_t *align4(const uint16_t *p) { return (const uint16_t *)(((uintptr_t)p + 3) & ~(uintptr_t)3); }

/* Dialog units, as Windows has them: a quarter of the dialog font's
 * average character width across and an eighth of its height down.  The
 * average width is that of the 52 Latin letters (rounded up from half a
 * letter), the height the font's own.  Ditto's font is taller than the
 * 13 pixels of Windows' "MS Shell Dlg" at 8 points, so a dialog here is
 * bigger than on Windows, and its text fits its controls as it does
 * there. */
extern WINAPI HANDLE gdi32_CreateFontW(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD,
                                       const WCHAR *);
extern WINAPI BOOL gdi32_GetTextMetricsW(HANDLE, void *);

static void font_base_units(HANDLE font, int *bx, int *by)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    WCHAR w[52];
    for (int i = 0; i < 52; i++) w[i] = (WCHAR)abc[i];
    HANDLE dc = user32_GetDC(NULL);
    HANDLE old = font ? gdi32_SelectObject(dc, font) : NULL;
    SIZE sz = { 0, 0 };
    gdi32_GetTextExtentPoint32W(dc, w, 52, &sz);
    struct { LONG height, rest[14]; } tm = { 0 };           /* TEXTMETRICW: tmHeight first */
    gdi32_GetTextMetricsW(dc, &tm);
    if (old) gdi32_SelectObject(dc, old);
    user32_ReleaseDC(NULL, dc);
    *bx = sz.cx > 0 ? ((int)sz.cx / 26 + 1) / 2 : 8;
    *by = tm.height > 0 ? (int)tm.height : 16;
}

static int dlu(int v, int base, int div)
{
    long r = (long)v * base;
    return (int)(r >= 0 ? (r + div / 2) / div : -((-r + div / 2) / div));    /* MulDiv's rounding */
}

WINAPI LONG user32_GetDialogBaseUnits(void)
{
    int bx, by;
    font_base_units(NULL, &bx, &by);
    return (LONG)((uint32_t)by << 16 | (uint32_t)bx);
}

WINAPI BOOL user32_MapDialogRect(HANDLE dlg, RECT *r)
{
    dialog *d = dialog_of(dlg);
    int bx = d ? d->bx : 0, by = d ? d->by : 0;
    if (!d) font_base_units(NULL, &bx, &by);
    r->left = dlu(r->left, bx, 4);
    r->right = dlu(r->right, bx, 4);
    r->top = dlu(r->top, by, 8);
    r->bottom = dlu(r->bottom, by, 8);
    return TRUE;
}

static HANDLE dialog_create(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM init,
                            intptr_t (*caller)(void *, HANDLE, UINT, WPARAM, LPARAM))
{
    if (!tmpl) {
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    gui_lock();
    builtins();
    gui_unlock();
    const uint16_t *p = tmpl;
    int ex = p[0] == 1 && p[1] == 0xffff;
    DWORD style, exstyle;
    int n;
    short x, y, cx, cy;
    if (ex) {
        exstyle = *(const DWORD *)(p + 4);
        style = *(const DWORD *)(p + 6);
        n = p[8];
        x = (short)p[9], y = (short)p[10], cx = (short)p[11], cy = (short)p[12];
        p += 13;
    } else {
        style = *(const DWORD *)p;
        exstyle = *(const DWORD *)(p + 2);
        n = p[4];
        x = (short)p[5], y = (short)p[6], cx = (short)p[7], cy = (short)p[8];
        p += 9;
    }
    const WCHAR *menu, *cls, *title;
    int menu_ord, cls_ord, title_ord;
    p = sz_or_ord(p, &menu, &menu_ord);
    p = sz_or_ord(p, &cls, &cls_ord);
    p = sz_or_ord(p, &title, &title_ord);
    /* the font the dialog and its controls use (0x7fff points: the message box font, winrun's own) */
    HANDLE font = NULL;
    if (style & DS_SETFONT) {
        int pt = p[0], weight = ex ? p[1] : 400, italic = ex ? (p[2] & 0xff) : 0, charset = ex ? p[2] >> 8 : 1;
        p += ex ? 3 : 1;
        const WCHAR *face = (const WCHAR *)p;
        while (*p) p++;
        p++;
        if (pt != 0x7fff) font = gdi32_CreateFontW(-((pt * 96 + 36) / 72), 0, 0, 0, weight, (DWORD)italic, 0, 0,
                                                    (DWORD)charset, 0, 0, 0, 0, face);
    }
    int bx, by;
    font_base_units(font, &bx, &by);
    /* the window: the client area in dialog units, centred on the parent or the screen */
    static const WCHAR dlg_cls[] = { '#', '3', '2', '7', '7', '0', 0 };
    DWORD wstyle = style & ~(DWORD)0xffff;
    if (!(wstyle & WS_CHILD)) wstyle |= WS_POPUP;
    RECT wr = { 0, 0, dlu(cx, bx, 4), dlu(cy, by, 8) };
    user32_AdjustWindowRectEx(&wr, wstyle, FALSE, exstyle);
    int sw, sh;
    gui_screen_size(&sw, &sh);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    int px = (sw - ww) / 2, py = (sh - wh) / 2;
    if (wstyle & WS_CHILD) px = dlu(x, bx, 4), py = dlu(y, by, 8);
    HANDLE hwnd = create_window(exstyle, dlg_cls, title, wstyle & ~WS_VISIBLE, px, py, ww, wh, parent, NULL, inst, NULL);
    if (!hwnd) {
        if (font) gdi32_DeleteObject(font);
        return NULL;
    }
    pthread_mutex_lock(&dialogs_lock);
    dialog *d = NULL;
    for (int i = 0; i < DIALOG_MAX && !d; i++)
        if (!dialogs[i].hwnd || !user32_IsWindow(dialogs[i].hwnd)) d = &dialogs[i];   /* or a destroyed one's */
    HANDLE old_font = d ? d->font : NULL;
    if (d) *d = (dialog){ hwnd, proc, caller, 0, 0, 0, 0, font, bx, by };
    pthread_mutex_unlock(&dialogs_lock);
    if (old_font) gdi32_DeleteObject(old_font);
    if (!d) {
        user32_DestroyWindow(hwnd);
        if (font) gdi32_DeleteObject(font);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (font) sendm(hwnd, WM_SETFONT, (WPARAM)font, 0);
    /* the controls, each told the dialog's font */
    static const char *const ordinal_cls[] = { "BUTTON", "EDIT", "STATIC", "LISTBOX", "SCROLLBAR", "COMBOBOX" };
    for (int i = 0; i < n; i++) {
        p = align4(p);
        DWORD is, iex;
        short ix, iy, icx, icy;
        uint32_t id;
        if (ex) {
            iex = *(const DWORD *)(p + 2);
            is = *(const DWORD *)(p + 4);
            ix = (short)p[6], iy = (short)p[7], icx = (short)p[8], icy = (short)p[9];
            id = *(const DWORD *)(p + 10);
            p += 12;
        } else {
            is = *(const DWORD *)p;
            iex = *(const DWORD *)(p + 2);
            ix = (short)p[4], iy = (short)p[5], icx = (short)p[6], icy = (short)p[7];
            id = p[8];
            p += 9;
        }
        const WCHAR *icls, *ititle;
        int icls_ord, ititle_ord;
        p = sz_or_ord(p, &icls, &icls_ord);
        p = sz_or_ord(p, &ititle, &ititle_ord);
        uint16_t extra = *p++;
        p = (const uint16_t *)((const uint8_t *)p + extra);
        WCHAR cbuf[32];
        if (!icls && icls_ord >= 0x80 && icls_ord <= 0x85) {
            const char *c = ordinal_cls[icls_ord - 0x80];
            int k = 0;
            for (; c[k]; k++) cbuf[k] = (WCHAR)c[k];
            cbuf[k] = 0;
            icls = cbuf;
        }
        if (!icls) continue;
        /* the 3D look Windows gives a dialog's edit and list controls: their
         * WS_BORDER is drawn as a sunken edge (WS_EX_CLIENTEDGE) */
        if ((is & WS_BORDER) && (same_ascii(icls, "EDIT") || same_ascii(icls, "LISTBOX") || same_ascii(icls, "COMBOBOX"))) {
            is &= ~(DWORD)WS_BORDER;
            iex |= WS_EX_CLIENTEDGE;
        }
        /* a title by number is a resource's (a static's picture): passed as one, as Windows does */
        if (!ititle && ititle_ord >= 0) ititle = (const WCHAR *)(uintptr_t)(uint16_t)ititle_ord;
        /* a class winrun lacks shows its text as a label */
        gui_lock();
        int known = class_find_w(icls) != NULL;
        gui_unlock();
        static const WCHAR static_cls[] = { 'S', 'T', 'A', 'T', 'I', 'C', 0 };
        HANDLE c = create_window(iex, known ? icls : static_cls, ititle, (is | WS_CHILD) & ~(DWORD)WS_POPUP,
                                 dlu(ix, bx, 4), dlu(iy, by, 8), dlu(icx, bx, 4), dlu(icy, by, 8), hwnd,
                                 (HANDLE)(uintptr_t)id, inst, NULL);
        if (c && font) sendm(c, WM_SETFONT, (WPARAM)font, 0);
    }
    intptr_t r = call_dlgproc(d, WM_INITDIALOG, 0, init);
    (void)r;
    if (style & WS_VISIBLE) user32_ShowWindow(hwnd, 5);
    return hwnd;
}

static void dialog_forget(HANDLE hwnd)
{
    pthread_mutex_lock(&dialogs_lock);
    for (int i = 0; i < DIALOG_MAX; i++)
        if (dialogs[i].hwnd == hwnd) dialogs[i].hwnd = NULL;
    pthread_mutex_unlock(&dialogs_lock);
}

intptr_t gui_dialog_box(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM init,
                        intptr_t (*caller)(void *, HANDLE, UINT, WPARAM, LPARAM))
{
    HANDLE hwnd = dialog_create(inst, tmpl, parent, proc, init, caller);
    if (!hwnd) return -1;
    dialog *d = dialog_of(hwnd);
    int owner_on = parent && user32_IsWindowEnabled(parent);
    if (owner_on) user32_EnableWindow(parent, FALSE);
    if (!d->ended) {
        user32_ShowWindow(hwnd, 5);
        user32_SetFocus(hwnd);
    }
    MSG m;
    while (!d->ended) {
        BOOL r = user32_GetMessageW(&m, NULL, 0, 0);
        if (r == 0) {                               /* WM_QUIT: pass it on */
            user32_PostQuitMessage((int)m.wParam);
            break;
        }
        if (r < 0) break;
        if (m.message == WM_KEYDOWN && (m.wParam == VK_RETURN || m.wParam == VK_ESCAPE) && m.hwnd != hwnd &&
            user32_GetParent(m.hwnd) == hwnd)
            m.hwnd = hwnd;                          /* Enter and Esc in a control are the dialog's */
        user32_TranslateMessage(&m);
        user32_DispatchMessageW(&m);
    }
    intptr_t result = d->result;
    if (owner_on) user32_EnableWindow(parent, TRUE);
    dialog_forget(hwnd);
    user32_DestroyWindow(hwnd);
    return result;
}

HANDLE gui_create_dialog(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM init,
                         intptr_t (*caller)(void *, HANDLE, UINT, WPARAM, LPARAM))
{
    return dialog_create(inst, tmpl, parent, proc, init, caller);
}

/* A dialog's own longs, by the 32-bit indices (DWL_MSGRESULT 0, DWL_DLGPROC 4,
 * DWL_USER 8) or the 64-bit ones (0, 8, 16): 1 if it is a dialog's. */
int gui_dialog_long(HANDLE hwnd, int i, int bits32, LONG_PTR *v, int set)
{
    dialog *d = dialog_of(hwnd);
    if (!d) return 0;
    LONG_PTR *slot = i == 0 ? &d->msgresult : i == (bits32 ? 8 : 16) ? &d->user : NULL;
    if (i == (bits32 ? 4 : 8)) {                        /* the dialog procedure: read only here */
        LONG_PTR old = (LONG_PTR)(uintptr_t)d->proc;
        if (set) set_error(ERROR_ACCESS_DENIED);
        *v = set ? 0 : old;
        return 1;
    }
    if (!slot) return 0;
    LONG_PTR old = *slot;
    if (set) *slot = *v;
    *v = old;
    return 1;
}

WINAPI BOOL user32_EndDialog(HANDLE hwnd, intptr_t result)
{
    dialog *d = dialog_of(hwnd);
    if (!d) {
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    d->result = result;
    d->ended = 1;
    user32_PostMessageW(hwnd, WM_NULL, 0, 0);       /* wake the loop */
    return TRUE;
}

WINAPI LRESULT user32_DefDlgProcW(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

WINAPI intptr_t user32_DialogBoxIndirectParamW(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    return gui_dialog_box(inst, tmpl, parent, proc, lp, NULL);
}

WINAPI intptr_t user32_DialogBoxIndirectParamA(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    return gui_dialog_box(inst, tmpl, parent, proc, lp, NULL);
}

WINAPI HANDLE user32_CreateDialogIndirectParamW(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    return gui_create_dialog(inst, tmpl, parent, proc, lp, NULL);
}

/* by name: a DIALOG resource of the module (RT_DIALOG, 5) */
WINAPI HANDLE k32_FindResourceW(HMODULE m, const WCHAR *name, const WCHAR *type);
WINAPI HANDLE k32_FindResourceA(HMODULE m, const char *name, const char *type);
WINAPI HANDLE k32_LoadResource(HMODULE m, HANDLE res);

static const void *dialog_template(HANDLE inst, const void *name, int wide)
{
    HANDLE r = wide ? k32_FindResourceW(inst, name, (const WCHAR *)(uintptr_t)5)
                    : k32_FindResourceA(inst, name, (const char *)(uintptr_t)5);
    return r ? k32_LoadResource(inst, r) : NULL;
}

WINAPI HANDLE user32_CreateDialogParamA(HANDLE inst, const char *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    const void *t = dialog_template(inst, tmpl, 0);
    return t ? gui_create_dialog(inst, t, parent, proc, lp, NULL) : NULL;
}

WINAPI HANDLE user32_CreateDialogParamW(HANDLE inst, const WCHAR *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    const void *t = dialog_template(inst, tmpl, 1);
    return t ? gui_create_dialog(inst, t, parent, proc, lp, NULL) : NULL;
}

WINAPI intptr_t user32_DialogBoxParamA(HANDLE inst, const char *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    const void *t = dialog_template(inst, tmpl, 0);
    return t ? gui_dialog_box(inst, t, parent, proc, lp, NULL) : -1;
}

WINAPI intptr_t user32_DialogBoxParamW(HANDLE inst, const WCHAR *tmpl, HANDLE parent, void *proc, LPARAM lp)
{
    const void *t = dialog_template(inst, tmpl, 1);
    return t ? gui_dialog_box(inst, t, parent, proc, lp, NULL) : -1;
}

/* msctls_progress32: a bar from the range's low end to the position */
typedef struct { int lo, hi, pos, step; } progress;
static progress progress_of[64];
static HANDLE progress_hwnd[64];

static progress *progress_get(HANDLE hwnd)
{
    int fr = -1;
    for (int i = 0; i < 64; i++) {
        if (progress_hwnd[i] == hwnd) return &progress_of[i];
        if (fr < 0 && (!progress_hwnd[i] || !user32_IsWindow(progress_hwnd[i]))) fr = i;
    }
    if (fr < 0) return NULL;
    progress_hwnd[fr] = hwnd;
    progress_of[fr] = (progress){ 0, 100, 0, 10 };
    return &progress_of[fr];
}

static LRESULT WINAPI progress_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    wnd *w = W(hwnd);
    progress *g = progress_get(hwnd);
    if (!w || !g) return user32_DefWindowProcW(hwnd, msg, wp, lp);
    int old = g->pos;
    switch (msg) {
    case 0x0401: g->lo = (int)(lp & 0xffff), g->hi = (int)((lp >> 16) & 0xffff); return 0;   /* PBM_SETRANGE */
    case 0x0406: g->lo = (int)wp, g->hi = (int)lp; return 0;                                    /* PBM_SETRANGE32 */
    case 0x0402: g->pos = (int)wp; break;                                                      /* PBM_SETPOS */
    case 0x0403: g->pos += (int)wp; break;                                                     /* PBM_DELTAPOS */
    case 0x0404: { int s = g->step; g->step = (int)wp; return s; }                             /* PBM_SETSTEP */
    case 0x0405: g->pos += g->step; break;                                                     /* PBM_STEPIT */
    case 0x0408: return g->pos;                                                                /* PBM_GETPOS */
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT r = { 0, 0, w->cw, w->ch };
        gdi_fill_rect(dc, &r, gdi_stock_brush(0));
        int span = g->hi - g->lo, at = g->pos - g->lo;
        if (span > 0 && at > 0) {
            if (at > span) at = span;
            RECT f = { 1, 1, 1 + (int)((long long)(w->cw - 2) * at / span), w->ch - 1 };
            HANDLE br = gdi32_CreateSolidBrush(0x00b04a06);                 /* a green bar */
            gdi_fill_rect(dc, &f, br);
            gdi32_DeleteObject(br);
        }
        frame3d(dc, r, 0x808080, 0xffffff);
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    default: return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (g->pos < g->lo) g->pos = g->lo;
    if (g->pos > g->hi) g->pos = g->hi;
    user32_InvalidateRect(hwnd, NULL, FALSE);
    return old;
}

/* ---- finding windows: enumeration, relatives, z-order ----
 * The windows' order is the order they were made in: the first made is
 * the top of the z-order among its siblings. */

typedef BOOL(WINAPI *WNDENUMPROC)(HANDLE, LPARAM);

/* the handles of the windows that match, taken under the lock so the
 * callbacks run without it */
static int collect(HANDLE *out, int cap, HANDLE parent, int top_level, long tid)
{
    int n = 0;
    gui_lock();
    for (int i = 0; i < MAX_WINDOWS && n < cap; i++) {
        wnd *w = &windows[i];
        if (!w->h || w->destroying) continue;
        int child = (w->style & WS_CHILD) != 0;
        if (top_level && child) continue;
        if (!top_level) {
            /* every descendant of parent */
            int under = 0;
            for (wnd *p = child ? W(w->parent) : NULL; p; p = (p->style & WS_CHILD) ? W(p->parent) : NULL)
                if (p->h == parent) {
                    under = 1;
                    break;
                }
            if (!under) continue;
        }
        if (tid && (!w->q || w->q->tid != tid)) continue;
        out[n++] = w->h;
    }
    gui_unlock();
    return n;
}

WINAPI BOOL user32_EnumWindows(WNDENUMPROC fn, LPARAM lp)
{
    static HANDLE hs[MAX_WINDOWS];
    HANDLE *list = malloc(sizeof hs);
    if (!list) return FALSE;
    int n = collect(list, MAX_WINDOWS, NULL, 1, 0);
    for (int i = 0; i < n; i++)
        if (!fn(list[i], lp)) break;
    free(list);
    return TRUE;
}

WINAPI BOOL user32_EnumThreadWindows(DWORD tid, WNDENUMPROC fn, LPARAM lp)
{
    HANDLE *list = malloc(MAX_WINDOWS * sizeof *list);
    if (!list) return FALSE;
    int n = collect(list, MAX_WINDOWS, NULL, 1, tid ? tid : (long)syscall(SYS_gettid));
    for (int i = 0; i < n; i++)
        if (!fn(list[i], lp)) break;
    free(list);
    return n > 0;
}

WINAPI BOOL user32_EnumChildWindows(HANDLE parent, WNDENUMPROC fn, LPARAM lp)
{
    if (!parent) return user32_EnumWindows(fn, lp);
    HANDLE *list = malloc(MAX_WINDOWS * sizeof *list);
    if (!list) return FALSE;
    int n = collect(list, MAX_WINDOWS, parent, 0, 0);
    for (int i = 0; i < n; i++)
        if (!fn(list[i], lp)) break;
    free(list);
    return TRUE;
}

#define GW_HWNDFIRST 0
#define GW_HWNDLAST 1
#define GW_HWNDNEXT 2
#define GW_HWNDPREV 3
#define GW_OWNER 4
#define GW_CHILD 5
#define GW_ENABLEDPOPUP 6

/* whether w is a sibling of the windows under parent (NULL: top level) */
static int sibling_of(wnd *w, HANDLE parent)
{
    if (!w->h || w->destroying) return 0;
    if (!parent) return !(w->style & WS_CHILD);
    return (w->style & WS_CHILD) && w->parent == parent;
}

WINAPI HANDLE user32_GetWindow(HANDLE hwnd, UINT cmd)
{
    gui_lock();
    wnd *w = W(hwnd);
    HANDLE r = NULL;
    if (!w) {
        gui_unlock();
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    HANDLE parent = (w->style & WS_CHILD) ? w->parent : NULL;
    int me = (int)(w - windows);
    switch (cmd) {
    case GW_HWNDFIRST:
        for (int i = 0; i < MAX_WINDOWS && !r; i++)
            if (sibling_of(&windows[i], parent)) r = windows[i].h;
        break;
    case GW_HWNDLAST:
        for (int i = MAX_WINDOWS; i-- > 0 && !r;)
            if (sibling_of(&windows[i], parent)) r = windows[i].h;
        break;
    case GW_HWNDNEXT:
        for (int i = me + 1; i < MAX_WINDOWS && !r; i++)
            if (sibling_of(&windows[i], parent)) r = windows[i].h;
        break;
    case GW_HWNDPREV:
        for (int i = me; i-- > 0 && !r;)
            if (sibling_of(&windows[i], parent)) r = windows[i].h;
        break;
    case GW_OWNER:
        r = (w->style & WS_CHILD) ? NULL : w->owner;
        break;
    case GW_CHILD:
        for (int i = 0; i < MAX_WINDOWS && !r; i++)
            if (sibling_of(&windows[i], hwnd)) r = windows[i].h;
        break;
    case GW_ENABLEDPOPUP:
        break;
    }
    gui_unlock();
    return r;
}

WINAPI HANDLE user32_GetTopWindow(HANDLE hwnd)
{
    if (!hwnd) {
        HANDLE r = NULL;
        gui_lock();
        for (int i = 0; i < MAX_WINDOWS && !r; i++)
            if (sibling_of(&windows[i], NULL)) r = windows[i].h;
        gui_unlock();
        return r;
    }
    return user32_GetWindow(hwnd, GW_CHILD);
}

WINAPI HANDLE user32_GetNextWindow(HANDLE hwnd, UINT cmd)
{
    return user32_GetWindow(hwnd, cmd);
}

/* SetParent: a child moves under another window; NULL (or the desktop)
 * makes it a top-level window's child of nothing */
WINAPI HANDLE user32_SetParent(HANDLE hwnd, HANDLE parent)
{
    gui_lock();
    wnd *w = W(hwnd);
    if (!w || (parent && parent != DESKTOP && !W(parent))) {
        gui_unlock();
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return NULL;
    }
    HANDLE old = (w->style & WS_CHILD) ? w->parent : DESKTOP;
    if (parent == DESKTOP) parent = NULL;
    if (w->style & WS_CHILD) w->parent = parent;
    else w->owner = parent;
    gui_unlock();
    return old;
}

/* ---- window properties (SetProp) ---- */

#define MAX_PROPS 1024
static struct {
    HANDLE hwnd;
    WCHAR *name;                /* NULL: by atom */
    ATOM atom;
    HANDLE data;
} props[MAX_PROPS];

static int prop_match(int i, HANDLE hwnd, const WCHAR *name)
{
    if (props[i].hwnd != hwnd) return 0;
    if (is_atom(name)) return !props[i].name && props[i].atom == (ATOM)(uintptr_t)name;
    return props[i].name && wcieq(props[i].name, name);
}

WINAPI BOOL user32_SetPropW(HANDLE hwnd, const WCHAR *name, HANDLE data)
{
    gui_lock();
    if (!W(hwnd) || !name) {
        gui_unlock();
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    int free_slot = -1;
    for (int i = 0; i < MAX_PROPS; i++) {
        if (props[i].hwnd && !W(props[i].hwnd)) {           /* its window has gone */
            free(props[i].name);
            props[i].hwnd = NULL;
            props[i].name = NULL;
        }
        if (prop_match(i, hwnd, name)) {
            props[i].data = data;
            gui_unlock();
            return TRUE;
        }
        if (!props[i].hwnd && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) {
        gui_unlock();
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    props[free_slot].hwnd = hwnd;
    props[free_slot].data = data;
    if (is_atom(name)) {
        props[free_slot].name = NULL;
        props[free_slot].atom = (ATOM)(uintptr_t)name;
    } else {
        size_t n = wlen(name);
        props[free_slot].name = malloc((n + 1) * sizeof(WCHAR));
        if (props[free_slot].name) memcpy(props[free_slot].name, name, (n + 1) * sizeof(WCHAR));
    }
    gui_unlock();
    return TRUE;
}

WINAPI HANDLE user32_GetPropW(HANDLE hwnd, const WCHAR *name)
{
    HANDLE r = NULL;
    gui_lock();
    for (int i = 0; i < MAX_PROPS && name; i++)
        if (prop_match(i, hwnd, name)) {
            r = props[i].data;
            break;
        }
    gui_unlock();
    return r;
}

WINAPI HANDLE user32_RemovePropW(HANDLE hwnd, const WCHAR *name)
{
    HANDLE r = NULL;
    gui_lock();
    for (int i = 0; i < MAX_PROPS && name; i++)
        if (prop_match(i, hwnd, name)) {
            r = props[i].data;
            free(props[i].name);
            props[i].hwnd = NULL;
            props[i].name = NULL;
            break;
        }
    gui_unlock();
    return r;
}

WINAPI BOOL user32_SetPropA(HANDLE hwnd, const char *name, HANDLE data)
{
    WCHAR buf[256];
    return user32_SetPropW(hwnd, name_a2w(name, buf, 256), data);
}

WINAPI HANDLE user32_GetPropA(HANDLE hwnd, const char *name)
{
    WCHAR buf[256];
    return user32_GetPropW(hwnd, name_a2w(name, buf, 256));
}

WINAPI HANDLE user32_RemovePropA(HANDLE hwnd, const char *name)
{
    WCHAR buf[256];
    return user32_RemovePropW(hwnd, name_a2w(name, buf, 256));
}

/* ---- placement ---- */

typedef struct {
    UINT length, flags, show_cmd;
    POINT min_pos, max_pos;
    RECT normal;
} WINDOWPLACEMENT;

WINAPI BOOL user32_GetWindowPlacement(HANDLE hwnd, WINDOWPLACEMENT *p)
{
    RECT r;
    if (!user32_GetWindowRect(hwnd, &r)) return FALSE;
    p->flags = 0;
    p->show_cmd = user32_IsWindowVisible(hwnd) ? 1 : 0;     /* SW_SHOWNORMAL, SW_HIDE */
    p->min_pos = (POINT){-1, -1};
    p->max_pos = (POINT){-1, -1};
    p->normal = r;
    return TRUE;
}

WINAPI BOOL user32_SetWindowPlacement(HANDLE hwnd, const WINDOWPLACEMENT *p)
{
    if (!W(hwnd)) {
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    const RECT *r = &p->normal;
    user32_SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, 0x0014);
    user32_ShowWindow(hwnd, (int)p->show_cmd);
    return TRUE;
}

/* AnimateWindow: shown or hidden at once, with no animation */
#define AW_HIDE 0x00010000

WINAPI BOOL user32_AnimateWindow(HANDLE hwnd, DWORD ms, DWORD flags)
{
    if (!W(hwnd)) {
        set_error(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    user32_ShowWindow(hwnd, (flags & AW_HIDE) ? SW_HIDE : 5 /* SW_SHOW */);
    return TRUE;
}

typedef struct {
    UINT size;
    HANDLE hwnd;
    DWORD flags;
    UINT count;
    DWORD timeout;
} FLASHWINFO;

/* the window system has no flashing: it says the window wasn't active */
WINAPI BOOL user32_FlashWindowEx(const FLASHWINFO *f) { return FALSE; }
WINAPI BOOL user32_FlashWindow(HANDLE hwnd, BOOL invert) { return FALSE; }

/* window regions: every window is its whole rectangle */
WINAPI int user32_GetWindowRgn(HANDLE hwnd, HANDLE rgn) { return 0; }      /* ERROR: none set */
WINAPI int user32_SetWindowRgn(HANDLE hwnd, HANDLE rgn, BOOL redraw) { return 1; }
WINAPI int user32_GetWindowRgnBox(HANDLE hwnd, RECT *r) { return 0; }

/* layered windows aren't composed with what is under them: each is drawn
 * as an ordinary window */
WINAPI BOOL user32_SetLayeredWindowAttributes(HANDLE hwnd, COLORREF key, BYTE alpha, DWORD flags) { return TRUE; }
WINAPI BOOL user32_GetLayeredWindowAttributes(HANDLE hwnd, COLORREF *key, BYTE *alpha, DWORD *flags)
{
    set_error(ERROR_INVALID_PARAMETER);         /* not a layered window */
    return FALSE;
}
WINAPI BOOL user32_UpdateLayeredWindow(HANDLE hwnd, HANDLE dst, POINT *pos, SIZE *size, HANDLE src, POINT *src_pos,
                                       COLORREF key, void *blend, DWORD flags)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI BOOL user32_PrintWindow(HANDLE hwnd, HANDLE dc, UINT flags) { return FALSE; }

/* ---- the caret ----
 * Kept, not drawn: Ditto's window system shows no caret of its own. */

static struct {
    HANDLE hwnd;
    int x, y, w, h, shown;
} caret;

WINAPI BOOL user32_CreateCaret(HANDLE hwnd, HANDLE bitmap, int w, int h)
{
    caret.hwnd = hwnd;
    caret.w = w;
    caret.h = h;
    caret.shown = 0;
    return TRUE;
}

WINAPI BOOL user32_DestroyCaret(void)
{
    caret.hwnd = NULL;
    return TRUE;
}

WINAPI BOOL user32_ShowCaret(HANDLE hwnd) { caret.shown++; return TRUE; }
WINAPI BOOL user32_HideCaret(HANDLE hwnd) { caret.shown--; return TRUE; }

WINAPI BOOL user32_SetCaretPos(int x, int y)
{
    caret.x = x;
    caret.y = y;
    return TRUE;
}

WINAPI BOOL user32_GetCaretPos(POINT *p)
{
    p->x = caret.x;
    p->y = caret.y;
    return TRUE;
}

WINAPI UINT user32_GetCaretBlinkTime(void) { return 530; }
WINAPI BOOL user32_SetCaretBlinkTime(UINT ms) { return TRUE; }
WINAPI UINT user32_GetDoubleClickTime(void) { return 500; }

/* ---- what the thread and the input are doing ---- */

typedef struct {
    DWORD size, flags;
    HANDLE active, focus, capture, menu_owner, move_size, caret;
    RECT caret_rect;
} GUITHREADINFO;

WINAPI BOOL user32_GetGUIThreadInfo(DWORD tid, GUITHREADINFO *g)
{
    if (!g || g->size != sizeof *g) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    gui_lock();
    g->flags = caret.shown > 0 ? 1 : 0;         /* GUI_CARETBLINKING */
    g->active = active_wnd;
    g->focus = focus_wnd;
    g->capture = capture_wnd;
    g->menu_owner = g->move_size = NULL;
    g->caret = caret.hwnd;
    g->caret_rect = (RECT){caret.x, caret.y, caret.x + caret.w, caret.y + caret.h};
    gui_unlock();
    return TRUE;
}

typedef struct {
    UINT size;
    DWORD time;
} LASTINPUTINFO;

/* the time of the last input (TickCount) */
static DWORD last_input_tick;

WINAPI BOOL user32_GetLastInputInfo(LASTINPUTINFO *l)
{
    if (!l || l->size != sizeof *l) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    WINAPI DWORD k32_GetTickCount(void);
    l->time = last_input_tick ? last_input_tick : k32_GetTickCount();
    return TRUE;
}

typedef struct {
    DWORD size, flags;
    HANDLE cursor;
    POINT pos;
} CURSORINFO;

WINAPI BOOL user32_GetCursorInfo(CURSORINFO *c)
{
    if (!c) return FALSE;
    c->flags = cursor_shown >= 0 ? 1 : 0;      /* CURSOR_SHOWING */
    c->cursor = cur_cursor;
    user32_GetCursorPos(&c->pos);
    return TRUE;
}

WINAPI BOOL user32_IsGUIThread(BOOL convert)
{
    if (convert) my_queue();
    return my_q != NULL || convert;
}

#define ISMEX_NOSEND 0
WINAPI DWORD user32_InSendMessageEx(void *reserved) { return ISMEX_NOSEND; }
WINAPI BOOL user32_ReplyMessage(LRESULT r) { return FALSE; }        /* not in a sent message from another thread */

WINAPI WORD user32_GetClassWord(HANDLE hwnd, int i)
{
    gui_lock();
    wnd *w = W(hwnd);
    WORD r = 0;
    if (w && i == -32) r = w->cls->atom;    /* GCW_ATOM */
    gui_unlock();
    if (!w) set_error(ERROR_INVALID_WINDOW_HANDLE);
    return r;
}

/* ---- accessibility events: nobody listens ---- */

WINAPI void user32_NotifyWinEvent(DWORD event, HANDLE hwnd, LONG obj, LONG child) {}
WINAPI HANDLE user32_SetWinEventHook(DWORD min, DWORD max, HANDLE mod, void *fn, DWORD pid, DWORD tid, DWORD flags)
{
    static uintptr_t next = 0x6200;
    return (HANDLE)__atomic_add_fetch(&next, 4, __ATOMIC_SEQ_CST);
}
WINAPI BOOL user32_UnhookWinEvent(HANDLE h) { return h != NULL; }

/* ---- devices, power, touch and pens ----
 * The window system gives a keyboard and a mouse; there are no other
 * input devices, touch screens or pens, and no device or power events. */

WINAPI HANDLE user32_RegisterDeviceNotificationW(HANDLE to, void *filter, DWORD flags)
{
    static uintptr_t next = 0x6300;
    return (HANDLE)__atomic_add_fetch(&next, 4, __ATOMIC_SEQ_CST);
}
WINAPI BOOL user32_UnregisterDeviceNotification(HANDLE h) { return TRUE; }
WINAPI HANDLE user32_RegisterPowerSettingNotification(HANDLE to, const void *guid, DWORD flags)
{
    return user32_RegisterDeviceNotificationW(to, NULL, flags);
}
WINAPI BOOL user32_UnregisterPowerSettingNotification(HANDLE h) { return TRUE; }
WINAPI HANDLE user32_RegisterSuspendResumeNotification(HANDLE to, DWORD flags)
{
    return user32_RegisterDeviceNotificationW(to, NULL, flags);
}
WINAPI BOOL user32_UnregisterSuspendResumeNotification(HANDLE h) { return TRUE; }

/* ---- raw input (WM_INPUT): the mouse's own movements and the keys ----
 * One mouse and one keyboard.  Each event a registration asks for is kept
 * in a ring of 256 and posted as WM_INPUT to the registration's window
 * (or the one with the focus); GetRawInputData reads it back, in the
 * layout of the program's bitness (the header is 16 bytes in 32 bits). */

#define WM_INPUT 0x00FF
#define RIDEV_REMOVE 0x1
#define RIM_TYPEMOUSE 0
#define RIM_TYPEKEYBOARD 1
#define RID_INPUT 0x10000003
#define RID_HEADER 0x10000005
#define RIDI_PREPARSEDDATA 0x20000005
#define RIDI_DEVICENAME 0x20000007
#define RIDI_DEVICEINFO 0x2000000b
#define RAW_MOUSE ((HANDLE)(uintptr_t)0x52494d01)
#define RAW_KEYBOARD ((HANDLE)(uintptr_t)0x52494b01)
#define NRAW 256

static struct { uint16_t page, usage; DWORD flags; HANDLE target; } rid[8];
static int nrid;

struct rawrec {
    DWORD type;
    union {
        struct { uint16_t flags, bflags, bdata; uint32_t raw_buttons; int32_t x, y; } m;
        struct { uint16_t make, flags, vkey; uint32_t msg; } k;
    } u;
};
static struct rawrec raws[NRAW];
static unsigned nraw;

static HANDLE raw_target(uint16_t usage)
{
    for (int i = 0; i < nrid; i++)
        if (rid[i].page == 1 && rid[i].usage == usage) {
            if (rid[i].target && W(rid[i].target)) return rid[i].target;
            return focus_wnd && W(focus_wnd) ? focus_wnd : active_wnd && W(active_wnd) ? active_wnd : NULL;
        }
    return NULL;
}

static void raw_post(HANDLE to, const struct rawrec *r)
{
    unsigned i = nraw++ % NRAW;
    raws[i] = *r;
    q_put(queue_of(to), to, WM_INPUT, 0, (LPARAM)(0x52490000u | i), 0, 0);
}

/* the mouse (gui lock held): a movement, a button (kind 1 down, 2 up; 1 2 4 left right middle), the wheel */
static void raw_mouse(int dx, int dy, int kind, int button, int wheel)
{
    HANDLE to = raw_target(2);
    if (!to) return;
    struct rawrec r = { RIM_TYPEMOUSE, { .m = { 0, 0, 0, 0, dx, dy } } };
    if (kind == 1 || kind == 2) {
        int b = button == 1 ? 0 : button == 2 ? 1 : 2;
        r.u.m.bflags = (uint16_t)(1u << (2 * b + (kind == 2)));
    } else if (kind == 3) {
        r.u.m.bflags = 0x400;                           /* RI_MOUSE_WHEEL */
        r.u.m.bdata = (uint16_t)(int16_t)(wheel * 120);
    } else if (!dx && !dy) return;
    raw_post(to, &r);
}

static void raw_key(unsigned vk, unsigned scan, int ext, int down)
{
    HANDLE to = raw_target(6);
    if (!to) return;
    int sys = (keys[0x12] & 0x80) && vk != 0x12;
    struct rawrec r = { RIM_TYPEKEYBOARD, { .k = { (uint16_t)scan, (uint16_t)((down ? 0 : 1) | (ext ? 2 : 0)), (uint16_t)vk,
                                                   down ? (sys ? WM_SYSKEYDOWN : WM_KEYDOWN) : (sys ? WM_SYSKEYDOWN + 1 : WM_KEYDOWN + 1) } } };
    raw_post(to, &r);
}

WINAPI BOOL user32_RegisterRawInputDevices(const void *devs, UINT n, UINT size)
{
    int w32 = w64_low_dibs;
    if (!devs || size != (w32 ? 12u : 16u)) {
        set_error(87);
        return FALSE;
    }
    gui_lock();
    for (UINT i = 0; i < n; i++) {
        const uint8_t *d = (const uint8_t *)devs + (size_t)i * size;
        uint16_t page, usage;
        DWORD flags;
        memcpy(&page, d, 2);
        memcpy(&usage, d + 2, 2);
        memcpy(&flags, d + 4, 4);
        HANDLE target = w32 ? (HANDLE)(uintptr_t)(int64_t)*(const int32_t *)(d + 8) : *(HANDLE const *)(const void *)(d + 8);
        int k = 0;
        while (k < nrid && !(rid[k].page == page && rid[k].usage == usage)) k++;
        if (flags & RIDEV_REMOVE) {
            if (k < nrid) rid[k] = rid[--nrid];
            continue;
        }
        if (k == nrid) {
            if (nrid == 8) continue;
            nrid++;
        }
        rid[k].page = page;
        rid[k].usage = usage;
        rid[k].flags = flags;
        rid[k].target = target;
    }
    gui_unlock();
    return TRUE;
}

WINAPI UINT user32_GetRegisteredRawInputDevices(void *devs, UINT *n, UINT size)
{
    UINT es = w64_low_dibs ? 12u : 16u;
    if (!n || size != es) {
        set_error(87);
        return (UINT)-1;
    }
    gui_lock();
    UINT have = (UINT)nrid;
    if (!devs || *n < have) {
        *n = have;
        gui_unlock();
        if (devs) set_error(ERROR_INSUFFICIENT_BUFFER);
        return devs ? (UINT)-1 : 0;
    }
    for (UINT i = 0; i < have; i++) {
        uint8_t *d = (uint8_t *)devs + (size_t)i * es;
        memset(d, 0, es);
        memcpy(d, &rid[i].page, 2);
        memcpy(d + 2, &rid[i].usage, 2);
        memcpy(d + 4, &rid[i].flags, 4);
        if (es == 12) *(uint32_t *)(d + 8) = (uint32_t)(uintptr_t)rid[i].target;
        else memcpy(d + 8, &rid[i].target, 8);
    }
    gui_unlock();
    return have;
}

WINAPI UINT user32_GetRawInputDeviceList(void *list, UINT *n, UINT size)
{
    UINT es = w64_low_dibs ? 8u : 16u;
    if (!n || size != es) {
        set_error(87);
        return (UINT)-1;
    }
    if (!list || *n < 2) {
        int asked = list != NULL;
        *n = 2;
        if (asked) set_error(ERROR_INSUFFICIENT_BUFFER);
        return asked ? (UINT)-1 : 0;
    }
    HANDLE h[2] = { RAW_MOUSE, RAW_KEYBOARD };
    for (int i = 0; i < 2; i++) {
        uint8_t *d = (uint8_t *)list + (size_t)i * es;
        DWORD type = (DWORD)i;
        if (es == 8) *(uint32_t *)d = (uint32_t)(uintptr_t)h[i];
        else memcpy(d, &h[i], 8);
        memcpy(d + es - 4 - (es == 16 ? 4 : 0), &type, 4);
    }
    return 2;
}

WINAPI UINT user32_GetRawInputData(HANDLE raw, UINT cmd, void *data, UINT *size, UINT header)
{
    int w32 = w64_low_dibs;
    UINT hs = w32 ? 16u : 24u;
    uintptr_t v = (uintptr_t)raw;
    if (!size || header != hs || (v >> 16) != 0x5249 || (cmd != RID_INPUT && cmd != RID_HEADER)) {
        set_error(ERROR_INVALID_HANDLE);
        return (UINT)-1;
    }
    gui_lock();
    struct rawrec r = raws[v & (NRAW - 1)];
    gui_unlock();
    UINT body = r.type == RIM_TYPEMOUSE ? 24u : 16u, need = cmd == RID_HEADER ? hs : hs + body;
    if (!data) {
        *size = need;
        return 0;
    }
    if (*size < need) {
        *size = need;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return (UINT)-1;
    }
    uint8_t *p = data;
    memset(p, 0, need);
    DWORD total = hs + body;
    HANDLE dev = r.type == RIM_TYPEMOUSE ? RAW_MOUSE : RAW_KEYBOARD;
    memcpy(p, &r.type, 4);
    memcpy(p + 4, &total, 4);
    if (w32) *(uint32_t *)(p + 8) = (uint32_t)(uintptr_t)dev;      /* hDevice, then wParam: 0 */
    else memcpy(p + 8, &dev, 8);
    if (cmd == RID_INPUT) {
        uint8_t *b = p + hs;
        if (r.type == RIM_TYPEMOUSE) {
            memcpy(b, &r.u.m.flags, 2);                                 /* usFlags: relative */
            memcpy(b + 4, &r.u.m.bflags, 2);
            memcpy(b + 6, &r.u.m.bdata, 2);
            memcpy(b + 12, &r.u.m.x, 4);
            memcpy(b + 16, &r.u.m.y, 4);
        } else {
            memcpy(b, &r.u.k.make, 2);
            memcpy(b + 2, &r.u.k.flags, 2);
            memcpy(b + 6, &r.u.k.vkey, 2);
            memcpy(b + 8, &r.u.k.msg, 4);
        }
    }
    return need;
}

WINAPI UINT user32_GetRawInputBuffer(void *data, UINT *size, UINT header)
{
    if (size && !data) *size = 0;
    return 0;                                   /* everything comes as WM_INPUT */
}

WINAPI UINT user32_GetRawInputDeviceInfoW(HANDLE dev, UINT cmd, void *data, UINT *size)
{
    if (!size || (dev != RAW_MOUSE && dev != RAW_KEYBOARD)) {
        set_error(ERROR_INVALID_HANDLE);
        return (UINT)-1;
    }
    int mouse = dev == RAW_MOUSE;
    if (cmd == RIDI_DEVICENAME) {
        static const char *const names[2] = { "\\\\?\\HID#VID_DD00&PID_0002#ditto-mouse",
                                              "\\\\?\\HID#VID_DD00&PID_0001#ditto-keyboard" };
        const char *s = names[!mouse];
        UINT n = (UINT)strlen(s) + 1;
        if (!data || *size < n) {
            *size = n;
            if (data) set_error(ERROR_INSUFFICIENT_BUFFER);
            return data ? (UINT)-1 : 0;
        }
        for (UINT i = 0; i < n; i++) ((WCHAR *)data)[i] = (WCHAR)s[i];
        return n;
    }
    if (cmd == RIDI_DEVICEINFO) {
        if (!data || *size < 32) {
            *size = 32;
            if (data) set_error(ERROR_INSUFFICIENT_BUFFER);
            return data ? (UINT)-1 : 0;
        }
        DWORD d[8] = { 32, mouse ? 0u : 1u };
        if (mouse) d[2] = 1, d[3] = 5, d[4] = 60;                   /* id, buttons, sample rate */
        else d[2] = 4, d[3] = 0, d[4] = 1, d[5] = 12, d[6] = 3, d[7] = 101;
        memcpy(data, d, 32);
        return 32;
    }
    *size = 0;
    return 0;
}
WINAPI UINT user32_GetRawInputDeviceInfoA(HANDLE dev, UINT cmd, void *data, UINT *size)
{
    return user32_GetRawInputDeviceInfoW(dev, cmd, data, size);
}

WINAPI BOOL user32_RegisterTouchWindow(HANDLE hwnd, ULONG flags) { return TRUE; }
WINAPI BOOL user32_UnregisterTouchWindow(HANDLE hwnd) { return TRUE; }
WINAPI BOOL user32_GetTouchInputInfo(HANDLE h, UINT n, void *in, int size)
{
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}
WINAPI BOOL user32_CloseTouchInputHandle(HANDLE h) { return TRUE; }
WINAPI BOOL user32_GetGestureInfo(HANDLE h, void *info)
{
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}
WINAPI BOOL user32_CloseGestureInfoHandle(HANDLE h) { return TRUE; }
WINAPI BOOL user32_SetGestureConfig(HANDLE hwnd, DWORD r, UINT n, void *cfg, UINT size) { return TRUE; }
WINAPI BOOL user32_GetPointerType(uint32_t id, DWORD *type)
{
    if (type) *type = 4;            /* PT_MOUSE */
    return TRUE;
}
WINAPI BOOL user32_GetPointerFrameTouchInfo(uint32_t id, uint32_t *n, void *info)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}
WINAPI HANDLE user32_CreateSyntheticPointerDevice(int type, ULONG max, int mode)
{
    set_error(ERROR_NOT_SUPPORTED);
    return NULL;
}
WINAPI BOOL user32_InjectSyntheticPointerInput(HANDLE dev, const void *info, uint32_t n)
{
    set_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}
WINAPI BOOL user32_EnableMouseInPointer(BOOL on) { return !on; }
WINAPI BOOL user32_IsMouseInPointerEnabled(void) { return FALSE; }

#define AR_NOSENSOR 0x10
WINAPI BOOL user32_GetAutoRotationState(DWORD *state)
{
    if (!state) return FALSE;
    *state = AR_NOSENSOR;
    return TRUE;
}

/* ---- the keyboard layout: US English ---- */

#define HKL_US ((HANDLE)(uintptr_t)0x04090409)

WINAPI HANDLE user32_GetKeyboardLayout(DWORD tid) { return HKL_US; }
WINAPI int user32_GetKeyboardLayoutList(int n, HANDLE *list)
{
    if (n > 0 && list) list[0] = HKL_US;
    return 1;
}
WINAPI HANDLE user32_ActivateKeyboardLayout(HANDLE hkl, UINT flags) { return HKL_US; }
WINAPI HANDLE user32_LoadKeyboardLayoutW(const WCHAR *id, UINT flags) { return HKL_US; }
WINAPI HANDLE user32_LoadKeyboardLayoutA(const char *id, UINT flags) { return HKL_US; }
WINAPI BOOL user32_UnloadKeyboardLayout(HANDLE hkl) { return TRUE; }
WINAPI BOOL user32_GetKeyboardLayoutNameW(WCHAR *buf)
{
    static const char id[] = "00000409";
    for (int i = 0; i < 9; i++) buf[i] = (WCHAR)id[i];
    return TRUE;
}
WINAPI BOOL user32_GetKeyboardLayoutNameA(char *buf)
{
    memcpy(buf, "00000409", 9);
    return TRUE;
}
WINAPI UINT user32_MapVirtualKeyExW(UINT code, UINT type, HANDLE hkl) { return user32_MapVirtualKeyW(code, type); }
WINAPI UINT user32_MapVirtualKeyExA(UINT code, UINT type, HANDLE hkl) { return user32_MapVirtualKeyW(code, type); }

/* what the key types with the given key state, on the US layout */
WINAPI int user32_ToUnicodeEx(UINT vk, UINT scan, const BYTE *state, WCHAR *buf, int n, UINT flags, HANDLE hkl)
{
    if (scan & 0x8000) return 0;    /* a key going up */
    uint8_t saved[3] = {keys[VK_SHIFT], keys[VK_CAPITAL], keys[VK_CONTROL]};
    if (state) {
        keys[VK_SHIFT] = state[VK_SHIFT];
        keys[VK_CAPITAL] = state[VK_CAPITAL];
        keys[VK_CONTROL] = state[VK_CONTROL];
    }
    WCHAR c = char_of_vk(vk);
    keys[VK_SHIFT] = saved[0];
    keys[VK_CAPITAL] = saved[1];
    keys[VK_CONTROL] = saved[2];
    if (!c) return 0;
    if (n > 0 && buf) {
        buf[0] = c;
        if (n > 1) buf[1] = 0;
    }
    return 1;
}

WINAPI int user32_ToUnicode(UINT vk, UINT scan, const BYTE *state, WCHAR *buf, int n, UINT flags)
{
    return user32_ToUnicodeEx(vk, scan, state, buf, n, flags, HKL_US);
}

WINAPI int16_t user32_VkKeyScanExW(WCHAR c, HANDLE hkl)
{
    for (unsigned vk = 1; vk < 256; vk++) {
        uint8_t saved = keys[VK_SHIFT];
        keys[VK_SHIFT] = 0;
        WCHAR a = char_of_vk(vk);
        keys[VK_SHIFT] = 0x80;
        WCHAR b = char_of_vk(vk);
        keys[VK_SHIFT] = saved;
        if (a == c) return (int16_t)vk;
        if (b == c) return (int16_t)(vk | 0x100);
    }
    return -1;
}

WINAPI int16_t user32_VkKeyScanW(WCHAR c) { return user32_VkKeyScanExW(c, HKL_US); }

/* ---- the displays ---- */

typedef struct {
    DWORD cb;
    WCHAR name[32], string[128];
    DWORD flags;
    WCHAR id[128], key[128];
} DISPLAY_DEVICEW;

static void wput(WCHAR *d, const char *s, int cap)
{
    int i = 0;
    for (; s[i] && i < cap - 1; i++) d[i] = (unsigned char)s[i];
    d[i] = 0;
}

/* one display adapter, with one monitor on it */
WINAPI BOOL user32_EnumDisplayDevicesW(const WCHAR *dev, DWORD i, DISPLAY_DEVICEW *d, DWORD flags)
{
    if (i != 0 || !d || d->cb < sizeof *d) return FALSE;
    memset((uint8_t *)d + 4, 0, sizeof *d - 4);
    if (!dev) {
        wput(d->name, "\\\\.\\DISPLAY1", 32);
        wput(d->string, "Ditto Display Adapter", 128);
        d->flags = 0x1 | 0x4;       /* DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | PRIMARY_DEVICE */
        wput(d->id, "PCI\\VEN_1234&DEV_1111", 128);
    } else {
        wput(d->name, "\\\\.\\DISPLAY1\\Monitor0", 32);
        wput(d->string, "Ditto Monitor", 128);
        d->flags = 0x1 | 0x2;       /* DISPLAY_DEVICE_ACTIVE | ATTACHED */
        wput(d->id, "MONITOR\\DIT0001", 128);
    }
    return TRUE;
}

/* the same in ANSI: DISPLAY_DEVICEA (its strings are chars) */
WINAPI BOOL user32_EnumDisplayDevicesA(const char *dev, DWORD i, uint8_t *d, DWORD flags)
{
    enum { A_SIZE = 4 + 32 + 128 + 4 + 128 + 128 };
    if (!d || *(DWORD *)d < A_SIZE) return FALSE;
    WCHAR wdev[64];
    if (dev) {
        int k = 0;
        for (; dev[k] && k < 63; k++) wdev[k] = (unsigned char)dev[k];
        wdev[k] = 0;
    }
    DISPLAY_DEVICEW w;
    w.cb = sizeof w;
    if (!user32_EnumDisplayDevicesW(dev ? wdev : NULL, i, &w, flags)) return FALSE;
    memset(d + 4, 0, A_SIZE - 4);
    for (int k = 0; k < 32 && w.name[k]; k++) d[4 + k] = (uint8_t)w.name[k];
    for (int k = 0; k < 128 && w.string[k]; k++) d[36 + k] = (uint8_t)w.string[k];
    memcpy(d + 164, &w.flags, 4);
    for (int k = 0; k < 128 && w.id[k]; k++) d[168 + k] = (uint8_t)w.id[k];
    for (int k = 0; k < 128 && w.key[k]; k++) d[296 + k] = (uint8_t)w.key[k];
    return TRUE;
}

WINAPI BOOL user32_EnumDisplaySettingsExW(const WCHAR *dev, DWORD mode, BYTE *dm, DWORD flags)
{
    return user32_EnumDisplaySettingsW(dev, mode, dm);
}

/* the newer display configuration API isn't there (as before Windows 7) */
WINAPI LONG user32_GetDisplayConfigBufferSizes(UINT flags, uint32_t *paths, uint32_t *modes)
{
    return ERROR_NOT_SUPPORTED;
}
WINAPI LONG user32_QueryDisplayConfig(UINT flags, uint32_t *np, void *paths, uint32_t *nm, void *modes, void *topo)
{
    return ERROR_NOT_SUPPORTED;
}
WINAPI LONG user32_DisplayConfigGetDeviceInfo(void *packet) { return ERROR_NOT_SUPPORTED; }

WINAPI BOOL user32_SetSysColors(int n, const int *which, const COLORREF *colors) { return TRUE; }

/* no other desktop program hears the message; one did */
WINAPI LONG user32_BroadcastSystemMessageW(DWORD flags, DWORD *recipients, UINT msg, WPARAM wp, LPARAM lp)
{
    return 1;
}

/* ---- DPI awareness contexts: handles -1 to -5 ---- */

static __thread HANDLE thread_dpi_ctx;

WINAPI HANDLE user32_GetThreadDpiAwarenessContext(void)
{
    return thread_dpi_ctx ? thread_dpi_ctx : (HANDLE)(intptr_t)-4;     /* PER_MONITOR_AWARE_V2 */
}

WINAPI BOOL user32_AreDpiAwarenessContextsEqual(HANDLE a, HANDLE b) { return a == b; }
WINAPI BOOL user32_IsValidDpiAwarenessContext(HANDLE c) { return (intptr_t)c >= -5 && (intptr_t)c <= -1; }
WINAPI int user32_GetAwarenessFromDpiAwarenessContext(HANDLE c)
{
    intptr_t v = (intptr_t)c;
    return v == -1 ? 0 : v == -2 ? 1 : v == -5 ? 0 : 2;     /* unaware, system, per monitor */
}
WINAPI HANDLE user32_GetWindowDpiAwarenessContext(HANDLE hwnd) { return (HANDLE)(intptr_t)-4; }

/* ---- strings ---- */

WINAPI WCHAR *user32_CharLowerW(WCHAR *s)
{
    if ((uintptr_t)s < 0x10000) {
        WCHAR c = (WCHAR)(uintptr_t)s;
        return (WCHAR *)(uintptr_t)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    for (WCHAR *p = s; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 32;
    return s;
}

WINAPI WCHAR *user32_CharUpperW(WCHAR *s)
{
    if ((uintptr_t)s < 0x10000) return (WCHAR *)(uintptr_t)wupper((WCHAR)(uintptr_t)s);
    for (WCHAR *p = s; *p; p++) *p = wupper(*p);
    return s;
}

/* the A forms on UTF-8 text: ASCII letters change, the rest stays */
static char *case_a(char *s, int up)
{
    if ((uintptr_t)s < 0x10000) {
        int c = (int)(uintptr_t)s & 0xff;
        if (up && c >= 'a' && c <= 'z') c -= 32;
        if (!up && c >= 'A' && c <= 'Z') c += 32;
        return (char *)(uintptr_t)c;
    }
    for (char *p = s; *p; p++) {
        if (up && *p >= 'a' && *p <= 'z') *p -= 32;
        if (!up && *p >= 'A' && *p <= 'Z') *p += 32;
    }
    return s;
}

WINAPI char *user32_CharUpperA(char *s) { return case_a(s, 1); }
WINAPI char *user32_CharLowerA(char *s) { return case_a(s, 0); }
WINAPI BOOL user32_IsCharAlphaW(WCHAR c) { return iswalpha(c) != 0; }
WINAPI BOOL user32_IsCharAlphaNumericW(WCHAR c) { return iswalnum(c) != 0; }

WINAPI DWORD user32_CharUpperBuffW(WCHAR *s, DWORD n)
{
    for (DWORD i = 0; i < n; i++) s[i] = wupper(s[i]);
    return n;
}

WINAPI DWORD user32_CharLowerBuffW(WCHAR *s, DWORD n)
{
    for (DWORD i = 0; i < n; i++)
        if (s[i] >= 'A' && s[i] <= 'Z') s[i] += 32;
    return n;
}

/* ---- icons made from bitmaps ---- */

typedef struct {
    BOOL icon;
    DWORD hot_x, hot_y;
    HANDLE mask, color;
} ICONINFO;

/* an icon or cursor from bitmaps: a handle like the stock ones, which
 * draws as the window system's arrow */
WINAPI HANDLE user32_CreateIconIndirect(const ICONINFO *ii)
{
    static uintptr_t next = 0x48000;
    if (!ii) return NULL;
    return (HANDLE)__atomic_add_fetch(&next, 4, __ATOMIC_SEQ_CST);
}

WINAPI BOOL user32_GetIconInfo(HANDLE icon, ICONINFO *ii)
{
    if (!ii) return FALSE;
    memset(ii, 0, sizeof *ii);
    ii->icon = TRUE;
    ii->hot_x = ii->hot_y = 16;
    set_error(ERROR_INVALID_PARAMETER);     /* its bitmaps can't be given back */
    return FALSE;
}

WINAPI int user32_GetClipboardFormatNameW(UINT fmt, WCHAR *buf, int cap)
{
    if (cap > 0 && buf) buf[0] = 0;
    return 0;
}

/* ---- menus: windows here have no menu bars ---- */

WINAPI HANDLE user32_GetMenu(HANDLE hwnd) { return NULL; }
WINAPI BOOL user32_SetMenu(HANDLE hwnd, HANDLE menu) { return menu == NULL; }
WINAPI BOOL user32_SetMenuItemInfoW(HANDLE menu, UINT item, BOOL by_pos, const void *mii)
{
    set_error(1401);                /* ERROR_INVALID_MENU_HANDLE */
    return FALSE;
}
WINAPI BOOL user32_GetMenuItemInfoW(HANDLE menu, UINT item, BOOL by_pos, void *mii)
{
    set_error(1401);
    return FALSE;
}
WINAPI int user32_GetMenuItemCount(HANDLE menu)
{
    set_error(1401);
    return -1;
}

/* pointer input: only the mouse, which comes as mouse messages */
WINAPI BOOL user32_GetPointerInfo(uint32_t id, void *info)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI BOOL user32_GetPointerPenInfo(uint32_t id, void *info)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}
