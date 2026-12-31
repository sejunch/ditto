/*
 * gdi.c: gdi32: device contexts, bitmaps, brushes, pens, fonts, regions
 * and the drawing itself, plus user32's drawing calls (FillRect,
 * DrawText and the like).  See gui.h.
 *
 * Everything is drawn in software into 32-bit pictures: a window's DC
 * draws into its top-level window's picture (dwin's shared memory, or
 * winrun's own when there is no window system), a memory DC into the
 * bitmap selected into it.  Text is drawn with Ditto's own bitmap font,
 * whatever font the program asks for, at a whole multiple of its size.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "gui.h"

/* ---- objects ---- */

enum { O_PEN = 1, O_BRUSH = 2, O_DC = 3, O_PAL = 5, O_FONT = 6, O_BITMAP = 7, O_REGION = 8, O_MEMDC = 10 };

typedef struct {
    LONG lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight;
    BYTE lfItalic, lfUnderline, lfStrikeOut, lfCharSet, lfOutPrecision, lfClipPrecision, lfQuality, lfPitchAndFamily;
    WCHAR lfFaceName[32];
} LOGFONTW;

typedef struct {
    LONG lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight;
    BYTE lfItalic, lfUnderline, lfStrikeOut, lfCharSet, lfOutPrecision, lfClipPrecision, lfQuality, lfPitchAndFamily;
    char lfFaceName[32];
} LOGFONTA;

typedef struct {
    UINT lbStyle;
    COLORREF lbColor;
    ULONG_PTR lbHatch;
} LOGBRUSH;

typedef struct {
    UINT lopnStyle;
    POINT lopnWidth;
    COLORREF lopnColor;
} LOGPEN;

typedef struct {
    DWORD biSize;
    LONG biWidth, biHeight;
    WORD biPlanes, biBitCount;
    DWORD biCompression, biSizeImage;
    LONG biXPelsPerMeter, biYPelsPerMeter;
    DWORD biClrUsed, biClrImportant;
} BITMAPINFOHEADER;

typedef struct {
    LONG bmType, bmWidth, bmHeight, bmWidthBytes;
    WORD bmPlanes, bmBitsPixel;
    void *bmBits;
} BITMAP;

typedef struct {
    BITMAP dsBm;
    BITMAPINFOHEADER dsBmih;
    DWORD dsBitfields[3];
    HANDLE dshSection;
    DWORD dsOffset;
} DIBSECTION;

typedef struct dcstate {
    HANDLE brush, pen, font, bitmap, palette;
    COLORREF text, bk, dc_brush, dc_pen;
    int bkmode, align, stretch, rop2, fillmode;
    POINT cur, vp, wo, brush_org;
    int has_clip;
    RECT clip;                          /* device coordinates */
} dcstate;

typedef struct gobj {
    int type;
    int stock;
    union {
        struct {
            uint32_t rgb;
            int null, dc;               /* NULL_BRUSH; DC_BRUSH */
            uint32_t *pat;              /* a pattern brush's pixels */
            int pw, ph;
        } brush;
        struct {
            uint32_t rgb;
            int null, dc, width;
        } pen;
        struct {
            LOGFONTW lf;
            int scale, bold;
        } font;
        struct {
            gsurf s;
            uint32_t *own;              /* freed with it; NULL for a DIB section's caller-visible bits */
            void *bits;                 /* a DIB section's bits */
            int dib, mono;
            int selected;               /* into a DC */
        } bmp;
        RECT rgn;
        struct {
            HANDLE hwnd;                /* a window's DC; NULL for a memory or screen DC */
            int window, whole, memory;
            int painting;
            RECT paint;                 /* BeginPaint's area, client coordinates */
            dcstate st;
            dcstate saved[16];
            int nsaved;
        } dc;
    } u;
} gobj;

#define MAX_OBJS 8192
static gobj *objs[MAX_OBJS];
static uint8_t gens[MAX_OBJS];
#define H_BASE 0x40000000u

static HANDLE handle_of(int i) { return (HANDLE)(uintptr_t)(H_BASE | (uintptr_t)i << 4 | (gens[i] & 15)); }

/* handles 1..31 are what classes use for system colours (COLOR_x + 1) */
static gobj *sys_brush_obj(int i);

static gobj *O(HANDLE h)
{
    uintptr_t v = (uintptr_t)h;
    if (v >= 1 && v <= 31) return sys_brush_obj((int)v - 1);
    if ((v & ~(uintptr_t)0xfffff) != H_BASE && (v & ~(uintptr_t)0x3ffff) != H_BASE) {
        if (v < H_BASE || v >= H_BASE + ((uintptr_t)MAX_OBJS << 4)) return NULL;
    }
    unsigned i = (unsigned)((v - H_BASE) >> 4);
    if (i >= MAX_OBJS || !objs[i] || (gens[i] & 15) != (v & 15)) return NULL;
    return objs[i];
}

static gobj *O_type(HANDLE h, int type)
{
    gobj *o = O(h);
    if (!o || (type == O_DC ? o->type != O_DC : o->type != type)) return NULL;
    return o;
}

static HANDLE add(gobj *o)
{
    gui_lock();
    for (int i = 1; i < MAX_OBJS; i++)
        if (!objs[i]) {
            objs[i] = o;
            gens[i]++;
            HANDLE h = handle_of(i);
            gui_unlock();
            return h;
        }
    gui_unlock();
    free(o);
    set_error(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

static gobj *new_obj(int type)
{
    gobj *o = calloc(1, sizeof *o);
    if (o) o->type = type;
    return o;
}

/* A 32-bit program sees a DIB section's pixels, so they go below 4 GiB for one (pe32.c sets it). */
int w64_low_dibs;

static void free_obj(gobj *o)
{
    if (o->type == O_BITMAP) {
        if (o->u.bmp.own && h32_owns(o->u.bmp.own)) h32_free(o->u.bmp.own);
        else free(o->u.bmp.own);
    }
    if (o->type == O_BRUSH) free(o->u.brush.pat);
    free(o);
}

static void remove_handle(HANDLE h)
{
    unsigned i = (unsigned)(((uintptr_t)h - H_BASE) >> 4);
    if (i < MAX_OBJS) objs[i] = NULL;
}

/* ---- stock objects ---- */

static HANDLE stock[20];
static HANDLE sys_brushes[31];
static HANDLE default_bitmap;
static pthread_once_t stock_once = PTHREAD_ONCE_INIT;

extern WINAPI DWORD user32_GetSysColor(int i);

static HANDLE make_stock_brush(uint32_t rgb, int null, int dc)
{
    gobj *o = new_obj(O_BRUSH);
    o->stock = 1;
    o->u.brush.rgb = rgb;
    o->u.brush.null = null;
    o->u.brush.dc = dc;
    return add(o);
}

static HANDLE make_stock_pen(uint32_t rgb, int null, int dc)
{
    gobj *o = new_obj(O_PEN);
    o->stock = 1;
    o->u.pen.rgb = rgb;
    o->u.pen.null = null;
    o->u.pen.dc = dc;
    o->u.pen.width = 1;
    return add(o);
}

static HANDLE make_stock_font(int fixed)
{
    gobj *o = new_obj(O_FONT);
    o->stock = 1;
    o->u.font.lf.lfHeight = 16;
    o->u.font.lf.lfWeight = 400;
    o->u.font.scale = 1;
    const char *name = fixed ? "Fixedsys" : "System";
    for (int i = 0; name[i]; i++) o->u.font.lf.lfFaceName[i] = (WCHAR)name[i];
    return add(o);
}

static void make_stock(void)
{
    stock[0] = make_stock_brush(0xffffff, 0, 0);
    stock[1] = make_stock_brush(0xc0c0c0, 0, 0);
    stock[2] = make_stock_brush(0x808080, 0, 0);
    stock[3] = make_stock_brush(0x404040, 0, 0);
    stock[4] = make_stock_brush(0x000000, 0, 0);
    stock[5] = make_stock_brush(0, 1, 0);
    stock[6] = make_stock_pen(0xffffff, 0, 0);
    stock[7] = make_stock_pen(0x000000, 0, 0);
    stock[8] = make_stock_pen(0, 1, 0);
    stock[10] = stock[11] = stock[16] = make_stock_font(1);
    stock[12] = stock[13] = stock[14] = stock[17] = make_stock_font(0);
    gobj *pal = new_obj(O_PAL);
    pal->stock = 1;
    stock[15] = add(pal);
    stock[18] = make_stock_brush(0xffffff, 0, 1);
    stock[19] = make_stock_pen(0x000000, 0, 1);
    for (int i = 0; i < 31; i++) sys_brushes[i] = make_stock_brush(rgb_of(user32_GetSysColor(i)), 0, 0);
    gobj *b = new_obj(O_BITMAP);
    b->stock = 1;
    b->u.bmp.own = calloc(1, 4);
    b->u.bmp.s = (gsurf){ b->u.bmp.own, 1, 1, 1 };
    b->u.bmp.mono = 1;
    default_bitmap = add(b);
}

static void stock_ready(void) { pthread_once(&stock_once, make_stock); }

HANDLE gdi_stock_brush(int i)
{
    stock_ready();
    return i >= 0 && i < 20 ? stock[i] : NULL;
}

HANDLE gdi_sys_brush(int i)
{
    stock_ready();
    return i >= 0 && i < 31 ? sys_brushes[i] : NULL;
}

static gobj *sys_brush_obj(int i)
{
    stock_ready();
    return O(sys_brushes[i]);
}

WINAPI HANDLE gdi32_GetStockObject(int i)
{
    stock_ready();
    return i >= 0 && i < 20 ? stock[i] : NULL;
}

/* ---- the font ---- */

static int font_state;                  /* 0 not tried, 1 loaded, -1 none */

static void font_ready(void)
{
    if (!font_state) {
        /* WINRUN_FONT: another copy of Ditto's font, for running winrun off Ditto */
        const char *p = getenv("WINRUN_FONT");
        font_state = font_load(p && *p ? p : FONT_PATH) ? 1 : -1;
    }
}

static const uint8_t *glyph(uint32_t cp, int *w)
{
    font_ready();
    const uint8_t *g = font_state > 0 ? font_glyph(cp, w) : NULL;
    if (!g) {
        /* no glyph: the width it would have */
        *w = (cp >= 0x1100 && (cp <= 0x115f || (cp >= 0x2e80 && cp <= 0xa4cf) || (cp >= 0xac00 && cp <= 0xd7a3) ||
                               (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xff00 && cp <= 0xff60)))
                 ? 16
                 : 8;
        if (font_state > 0 && cp != ' ') {
            int w2;
            g = font_glyph(0xFFFD, &w2);
            if (g) *w = w2;
        }
    }
    return g;
}

/* one code point from UTF-16 */
static int next_cp(const WCHAR *s, int n, int i, uint32_t *cp)
{
    WCHAR c = s[i];
    if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) {
        *cp = 0x10000 + ((uint32_t)(c - 0xd800) << 10) + (s[i + 1] - 0xdc00);
        return 2;
    }
    *cp = c;
    return 1;
}

int gdi_text_width(const WCHAR *s, int n, int scale)
{
    int w = 0;
    for (int i = 0; i < n;) {
        uint32_t cp;
        i += next_cp(s, n, i, &cp);
        int gw;
        glyph(cp, &gw);
        w += gw * scale;
    }
    return w;
}

int gdi_text_height(int scale) { return FONT_H * scale; }

static int font_scale_of(LONG height)
{
    long h = height < 0 ? -(long)height : height;
    if (h == 0) return 1;
    int s = (int)((h + 8) / FONT_H);
    if (s < 1) s = 1;
    if (s > 8) s = 8;
    return s;
}

/* ---- device contexts ---- */

static void dc_defaults(dcstate *st)
{
    stock_ready();
    memset(st, 0, sizeof *st);
    st->brush = stock[0];
    st->pen = stock[7];
    st->font = stock[13];
    st->palette = stock[15];
    st->text = 0x000000;
    st->bk = 0xffffff;
    st->dc_brush = 0xffffff;
    st->dc_pen = 0x000000;
    st->bkmode = 2;                     /* OPAQUE */
    st->stretch = 1;                    /* BLACKONWHITE */
    st->rop2 = 13;                      /* R2_COPYPEN */
    st->fillmode = 1;                   /* ALTERNATE */
}

static HANDLE new_dc(HANDLE hwnd, int window, int whole, int memory)
{
    gobj *o = new_obj(O_DC);
    if (!o) return NULL;
    dc_defaults(&o->u.dc.st);
    o->u.dc.hwnd = hwnd;
    o->u.dc.window = window;
    o->u.dc.whole = whole;
    o->u.dc.memory = memory;
    if (memory) {
        o->type = O_DC;
        o->u.dc.st.bitmap = default_bitmap;
    }
    return add(o);
}

HANDLE gdi_window_dc(HANDLE hwnd, int whole, const RECT *paint)
{
    HANDLE h = new_dc(hwnd, hwnd != NULL, whole, 0);
    gobj *o = O(h);
    if (o && paint) {
        o->u.dc.painting = 1;
        o->u.dc.paint = *paint;
    }
    return h;
}

static void delete_dc(HANDLE h, gobj *o)
{
    gobj *b = O(o->u.dc.st.bitmap);
    if (b && b->type == O_BITMAP && !b->stock) b->u.bmp.selected = 0;
    gui_lock();
    remove_handle(h);
    gui_unlock();
    free(o);
}

BOOL gdi_release_dc(HANDLE hdc)
{
    gobj *o = O_type(hdc, O_DC);
    if (!o || o->u.dc.memory) return FALSE;
    delete_dc(hdc, o);
    return TRUE;
}

void gdi_forget_window(HANDLE hwnd)
{
    gui_lock();
    for (int i = 1; i < MAX_OBJS; i++) {
        gobj *o = objs[i];
        if (o && o->type == O_DC && o->u.dc.window && o->u.dc.hwnd == hwnd) {
            objs[i] = NULL;
            free(o);
        }
    }
    gui_unlock();
}

WINAPI HANDLE gdi32_CreateCompatibleDC(HANDLE dc) { return new_dc(NULL, 0, 0, 1); }

WINAPI HANDLE gdi32_CreateDCW(const WCHAR *driver, const WCHAR *device, const WCHAR *port, const void *mode)
{
    return new_dc(NULL, 0, 0, 0);
}

WINAPI HANDLE gdi32_CreateDCA(const char *driver, const char *device, const char *port, const void *mode)
{
    return new_dc(NULL, 0, 0, 0);
}

WINAPI BOOL gdi32_DeleteDC(HANDLE h)
{
    gobj *o = O_type(h, O_DC);
    if (!o) return FALSE;
    delete_dc(h, o);
    return TRUE;
}

static dcstate *ST(HANDLE h)
{
    gobj *o = O_type(h, O_DC);
    return o ? &o->u.dc.st : NULL;
}

WINAPI int gdi32_SaveDC(HANDLE h)
{
    gobj *o = O_type(h, O_DC);
    if (!o || o->u.dc.nsaved >= 16) return 0;
    o->u.dc.saved[o->u.dc.nsaved++] = o->u.dc.st;
    return o->u.dc.nsaved;
}

WINAPI BOOL gdi32_RestoreDC(HANDLE h, int level)
{
    gobj *o = O_type(h, O_DC);
    if (!o) return FALSE;
    int n = o->u.dc.nsaved;
    int to = level < 0 ? n + level : level - 1;
    if (to < 0 || to >= n) return FALSE;
    o->u.dc.st = o->u.dc.saved[to];
    o->u.dc.nsaved = to;
    return TRUE;
}

/* simple settings: Set returns the old value */
WINAPI COLORREF gdi32_SetTextColor(HANDLE h, COLORREF v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    COLORREF old = (COLORREF)st->text;
    st->text = v;
    return old;
}

WINAPI COLORREF gdi32_GetTextColor(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (COLORREF)st->text : 0;
}

WINAPI COLORREF gdi32_SetBkColor(HANDLE h, COLORREF v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    COLORREF old = (COLORREF)st->bk;
    st->bk = v;
    return old;
}

WINAPI COLORREF gdi32_GetBkColor(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (COLORREF)st->bk : 0;
}

WINAPI int gdi32_SetBkMode(HANDLE h, int v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    int old = (int)st->bkmode;
    st->bkmode = v;
    return old;
}

WINAPI int gdi32_GetBkMode(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (int)st->bkmode : 0;
}

WINAPI UINT gdi32_SetTextAlign(HANDLE h, UINT v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    UINT old = (UINT)st->align;
    st->align = v;
    return old;
}

WINAPI UINT gdi32_GetTextAlign(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (UINT)st->align : 0;
}

WINAPI int gdi32_SetStretchBltMode(HANDLE h, int v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    int old = (int)st->stretch;
    st->stretch = v;
    return old;
}

WINAPI int gdi32_GetStretchBltMode(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (int)st->stretch : 0;
}

WINAPI int gdi32_SetROP2(HANDLE h, int v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    int old = (int)st->rop2;
    st->rop2 = v;
    return old;
}

WINAPI int gdi32_GetROP2(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (int)st->rop2 : 0;
}

WINAPI int gdi32_SetPolyFillMode(HANDLE h, int v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    int old = (int)st->fillmode;
    st->fillmode = v;
    return old;
}

WINAPI int gdi32_GetPolyFillMode(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (int)st->fillmode : 0;
}

WINAPI COLORREF gdi32_SetDCBrushColor(HANDLE h, COLORREF v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    COLORREF old = (COLORREF)st->dc_brush;
    st->dc_brush = v;
    return old;
}

WINAPI COLORREF gdi32_GetDCBrushColor(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (COLORREF)st->dc_brush : 0;
}

WINAPI COLORREF gdi32_SetDCPenColor(HANDLE h, COLORREF v)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    COLORREF old = (COLORREF)st->dc_pen;
    st->dc_pen = v;
    return old;
}

WINAPI COLORREF gdi32_GetDCPenColor(HANDLE h)
{
    dcstate *st = ST(h);
    return st ? (COLORREF)st->dc_pen : 0;
}


WINAPI int gdi32_SetMapMode(HANDLE h, int mode) { return 1; }  /* MM_TEXT only */
WINAPI int gdi32_GetMapMode(HANDLE h) { return 1; }
WINAPI int gdi32_SetGraphicsMode(HANDLE h, int mode) { return 1; }
WINAPI int gdi32_SetArcDirection(HANDLE h, int dir) { return 1; }

static BOOL set_point(POINT *field, int x, int y, POINT *old)
{
    if (old) *old = *field;
    *field = (POINT){ x, y };
    return TRUE;
}

WINAPI BOOL gdi32_SetViewportOrgEx(HANDLE h, int x, int y, POINT *old)
{
    dcstate *st = ST(h);
    return st && set_point(&st->vp, x, y, old);
}

WINAPI BOOL gdi32_OffsetViewportOrgEx(HANDLE h, int x, int y, POINT *old)
{
    dcstate *st = ST(h);
    return st && set_point(&st->vp, st->vp.x + x, st->vp.y + y, old);
}

WINAPI BOOL gdi32_GetViewportOrgEx(HANDLE h, POINT *p)
{
    dcstate *st = ST(h);
    if (st) *p = st->vp;
    return st != NULL;
}

WINAPI BOOL gdi32_SetWindowOrgEx(HANDLE h, int x, int y, POINT *old)
{
    dcstate *st = ST(h);
    return st && set_point(&st->wo, x, y, old);
}

WINAPI BOOL gdi32_GetWindowOrgEx(HANDLE h, POINT *p)
{
    dcstate *st = ST(h);
    if (st) *p = st->wo;
    return st != NULL;
}

WINAPI BOOL gdi32_SetBrushOrgEx(HANDLE h, int x, int y, POINT *old)
{
    dcstate *st = ST(h);
    return st && set_point(&st->brush_org, x, y, old);
}

WINAPI BOOL gdi32_MoveToEx(HANDLE h, int x, int y, POINT *old)
{
    dcstate *st = ST(h);
    return st && set_point(&st->cur, x, y, old);
}

WINAPI BOOL gdi32_GetCurrentPositionEx(HANDLE h, POINT *p)
{
    dcstate *st = ST(h);
    if (st) *p = st->cur;
    return st != NULL;
}

WINAPI BOOL gdi32_GetDCOrgEx(HANDLE h, POINT *p)
{
    *p = (POINT){ 0, 0 };
    return TRUE;
}

WINAPI HANDLE gdi32_GetCurrentObject(HANDLE h, UINT type)
{
    dcstate *st = ST(h);
    if (!st) return NULL;
    switch (type) {
    case O_PEN: return st->pen;
    case O_BRUSH: return st->brush;
    case O_FONT: return st->font;
    case O_BITMAP: return st->bitmap;
    case O_PAL: return st->palette;
    }
    return NULL;
}

/* ---- where a DC draws ---- */

typedef struct {
    gsurf s;
    int dx, dy;                         /* logical -> picture */
    int bx, by;                         /* device -> picture */
    RECT clip;                          /* picture coordinates */
    HANDLE hwnd;
    RECT dirty;
    dcstate *st;
    int mono;
} tgt;

static RECT r_and(RECT a, RECT b)
{
    RECT r = { a.left > b.left ? a.left : b.left, a.top > b.top ? a.top : b.top,
               a.right < b.right ? a.right : b.right, a.bottom < b.bottom ? a.bottom : b.bottom };
    if (r.right <= r.left || r.bottom <= r.top) r = (RECT){ 0, 0, 0, 0 };
    return r;
}

static int r_empty(RECT r) { return r.right <= r.left || r.bottom <= r.top; }

static void r_add(RECT *a, RECT b)
{
    if (r_empty(b)) return;
    if (r_empty(*a)) {
        *a = b;
        return;
    }
    if (b.left < a->left) a->left = b.left;
    if (b.top < a->top) a->top = b.top;
    if (b.right > a->right) a->right = b.right;
    if (b.bottom > a->bottom) a->bottom = b.bottom;
}

/* Resolve where DC h draws, under the lock.  0 (and unlocked) for none. */
static int begin(HANDLE h, tgt *t)
{
    gui_lock();
    gobj *o = O_type(h, O_DC);
    if (!o) {
        gui_unlock();
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    memset(t, 0, sizeof *t);
    t->st = &o->u.dc.st;
    if (o->u.dc.window) {
        int ox, oy;
        RECT clip;
        if (!gui_window_target(o->u.dc.hwnd, o->u.dc.whole, &t->s, &ox, &oy, &clip)) {
            gui_unlock();
            return 0;
        }
        t->bx = ox;
        t->by = oy;
        t->clip = clip;
        t->hwnd = o->u.dc.hwnd;
        if (o->u.dc.painting) {
            RECT p = o->u.dc.paint;
            t->clip = r_and(t->clip, (RECT){ p.left + ox, p.top + oy, p.right + ox, p.bottom + oy });
        }
    } else if (o->u.dc.memory) {
        gobj *b = O(o->u.dc.st.bitmap);
        if (!b || b->type != O_BITMAP || !b->u.bmp.s.px) {
            gui_unlock();
            return 0;
        }
        t->s = b->u.bmp.s;
        t->clip = (RECT){ 0, 0, t->s.w, t->s.h };
        t->mono = b->u.bmp.mono;
    } else {
        gui_unlock();                   /* the screen: nothing to draw on */
        return 0;
    }
    dcstate *st = t->st;
    if (st->has_clip)
        t->clip = r_and(t->clip, (RECT){ st->clip.left + t->bx, st->clip.top + t->by, st->clip.right + t->bx,
                                         st->clip.bottom + t->by });
    t->dx = t->bx + st->vp.x - st->wo.x;
    t->dy = t->by + st->vp.y - st->wo.y;
    return 1;
}

static void end(tgt *t)
{
    if (t->hwnd && !r_empty(t->dirty)) gui_damage(t->hwnd, t->dirty);
    gui_unlock();
}

/* colours on a 1-bit bitmap are black or white */
static uint32_t to_target(const tgt *t, uint32_t rgb)
{
    if (!t->mono) return rgb;
    int lum = (int)((rgb >> 16 & 255) * 3 + (rgb >> 8 & 255) * 6 + (rgb & 255)) / 10;
    return lum >= 128 ? 0xffffff : 0;
}

/* fill a picture-coordinate rect (clipped) */
static void fill_px(tgt *t, RECT r, uint32_t c)
{
    r = r_and(r, t->clip);
    if (r_empty(r)) return;
    c = to_target(t, c);
    for (int y = r.top; y < r.bottom; y++) {
        uint32_t *row = gs_row(&t->s, y);
        for (int x = r.left; x < r.right; x++) row[x] = c;
    }
    r_add(&t->dirty, r);
}

static void invert_px(tgt *t, RECT r)
{
    r = r_and(r, t->clip);
    if (r_empty(r)) return;
    for (int y = r.top; y < r.bottom; y++) {
        uint32_t *row = gs_row(&t->s, y);
        for (int x = r.left; x < r.right; x++) row[x] ^= 0xffffff;
    }
    r_add(&t->dirty, r);
}

static void plot(tgt *t, int x, int y, uint32_t c)
{
    if (x < t->clip.left || y < t->clip.top || x >= t->clip.right || y >= t->clip.bottom) return;
    gs_row(&t->s, y)[x] = to_target(t, c);
    r_add(&t->dirty, (RECT){ x, y, x + 1, y + 1 });
}

/* the brush's colour; 0 for a null brush */
static int brush_color(tgt *t, HANDLE brush, uint32_t *c, gobj **pattern)
{
    gobj *b = O(brush);
    *pattern = NULL;
    if (!b || b->type != O_BRUSH || b->u.brush.null) return 0;
    if (b->u.brush.pat) *pattern = b;
    *c = b->u.brush.dc ? rgb_of(t->st->dc_brush) : b->u.brush.rgb;
    return 1;
}

static int pen_color(tgt *t, uint32_t *c, int *width)
{
    gobj *p = O(t->st->pen);
    if (!p || p->type != O_PEN || p->u.pen.null) return 0;
    *c = p->u.pen.dc ? rgb_of(t->st->dc_pen) : p->u.pen.rgb;
    *width = p->u.pen.width > 0 ? p->u.pen.width : 1;
    return 1;
}

/* fill with a brush, patterns tiled from the brush origin */
static void fill_brush(tgt *t, RECT r, HANDLE brush)
{
    uint32_t c;
    gobj *pat;
    if (!brush_color(t, brush, &c, &pat)) return;
    if (!pat) {
        fill_px(t, r, c);
        return;
    }
    r = r_and(r, t->clip);
    if (r_empty(r)) return;
    int ox = t->bx + t->st->brush_org.x, oy = t->by + t->st->brush_org.y;
    int pw = pat->u.brush.pw, ph = pat->u.brush.ph;
    for (int y = r.top; y < r.bottom; y++) {
        uint32_t *row = gs_row(&t->s, y);
        const uint32_t *prow = pat->u.brush.pat + (size_t)((((y - oy) % ph) + ph) % ph) * pw;
        for (int x = r.left; x < r.right; x++) row[x] = to_target(t, prow[(((x - ox) % pw) + pw) % pw]);
    }
    r_add(&t->dirty, r);
}

static RECT log_rect(const tgt *t, int l, int tp, int r, int b)
{
    if (r < l) {
        int k = l;
        l = r;
        r = k;
    }
    if (b < tp) {
        int k = tp;
        tp = b;
        b = k;
    }
    return (RECT){ l + t->dx, tp + t->dy, r + t->dx, b + t->dy };
}

/* ---- user32's rectangles ---- */

BOOL gdi_fill_rect(HANDLE hdc, const RECT *r, HANDLE brush)
{
    tgt t;
    if (!begin(hdc, &t)) return FALSE;
    fill_brush(&t, log_rect(&t, r->left, r->top, r->right, r->bottom), brush);
    end(&t);
    return TRUE;
}

uint32_t gdi_brush_rgb(HANDLE brush, int *ok)
{
    gobj *b = O(brush);
    *ok = b && b->type == O_BRUSH && !b->u.brush.null;
    return *ok ? b->u.brush.rgb : 0;
}

WINAPI int user32_FillRect(HANDLE hdc, const RECT *r, HANDLE brush) { return gdi_fill_rect(hdc, r, brush); }

WINAPI int user32_FrameRect(HANDLE hdc, const RECT *r, HANDLE brush)
{
    tgt t;
    if (!begin(hdc, &t)) return 0;
    RECT a = log_rect(&t, r->left, r->top, r->right, r->bottom);
    if (!r_empty(a)) {
        fill_brush(&t, (RECT){ a.left, a.top, a.right, a.top + 1 }, brush);
        fill_brush(&t, (RECT){ a.left, a.bottom - 1, a.right, a.bottom }, brush);
        fill_brush(&t, (RECT){ a.left, a.top, a.left + 1, a.bottom }, brush);
        fill_brush(&t, (RECT){ a.right - 1, a.top, a.right, a.bottom }, brush);
    }
    end(&t);
    return 1;
}

WINAPI BOOL user32_InvertRect(HANDLE hdc, const RECT *r)
{
    tgt t;
    if (!begin(hdc, &t)) return FALSE;
    invert_px(&t, log_rect(&t, r->left, r->top, r->right, r->bottom));
    end(&t);
    return TRUE;
}

WINAPI BOOL user32_DrawFocusRect(HANDLE hdc, const RECT *r)
{
    tgt t;
    if (!begin(hdc, &t)) return FALSE;
    RECT a = log_rect(&t, r->left, r->top, r->right, r->bottom);
    /* dotted, by inverting every other pixel */
    for (int x = a.left; x < a.right; x += 2) {
        invert_px(&t, (RECT){ x, a.top, x + 1, a.top + 1 });
        invert_px(&t, (RECT){ x, a.bottom - 1, x + 1, a.bottom });
    }
    for (int y = a.top + 2; y < a.bottom - 1; y += 2) {
        invert_px(&t, (RECT){ a.left, y, a.left + 1, y + 1 });
        invert_px(&t, (RECT){ a.right - 1, y, a.right, y + 1 });
    }
    end(&t);
    return TRUE;
}

WINAPI BOOL user32_DrawEdge(HANDLE hdc, RECT *r, UINT edge, UINT flags)
{
    tgt t;
    if (!begin(hdc, &t)) return FALSE;
    RECT a = log_rect(&t, r->left, r->top, r->right, r->bottom);
    int raised = (edge & 1) != 0;       /* BDR_RAISEDOUTER */
    for (int i = 0; i < 2 && !r_empty(a); i++) {
        uint32_t hi = raised ? (i ? 0xe0e0e0 : 0xffffff) : (i ? 0x404040 : 0x808080);
        uint32_t lo = raised ? (i ? 0x808080 : 0x404040) : (i ? 0xe0e0e0 : 0xffffff);
        if (flags & 2) fill_px(&t, (RECT){ a.left, a.top, a.right, a.top + 1 }, hi);       /* BF_TOP */
        if (flags & 1) fill_px(&t, (RECT){ a.left, a.top, a.left + 1, a.bottom }, hi);     /* BF_LEFT */
        if (flags & 8) fill_px(&t, (RECT){ a.left, a.bottom - 1, a.right, a.bottom }, lo); /* BF_BOTTOM */
        if (flags & 4) fill_px(&t, (RECT){ a.right - 1, a.top, a.right, a.bottom }, lo);   /* BF_RIGHT */
        a = (RECT){ a.left + 1, a.top + 1, a.right - 1, a.bottom - 1 };
    }
    if (flags & 0x2000) {               /* BF_ADJUST */
        r->left += 2;
        r->top += 2;
        r->right -= 2;
        r->bottom -= 2;
    }
    end(&t);
    return TRUE;
}

/* ---- lines and shapes ---- */

static void dot(tgt *t, int x, int y, uint32_t c, int w)
{
    if (w <= 1) plot(t, x, y, c);
    else fill_px(t, (RECT){ x - w / 2, y - w / 2, x - w / 2 + w, y - w / 2 + w }, c);
}

/* from (x0, y0) to (x1, y1) in picture coordinates, the last point left out */
static void line_px(tgt *t, int x0, int y0, int x1, int y1, uint32_t c, int w)
{
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (x0 != x1 || y0 != y1) {
        dot(t, x0, y0, c, w);
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

WINAPI BOOL gdi32_LineTo(HANDLE h, int x, int y)
{
    tgt t;
    dcstate *st = ST(h);
    if (!st) return FALSE;
    if (begin(h, &t)) {
        uint32_t c;
        int w;
        if (pen_color(&t, &c, &w)) line_px(&t, st->cur.x + t.dx, st->cur.y + t.dy, x + t.dx, y + t.dy, c, w);
        end(&t);
    }
    st->cur = (POINT){ x, y };
    return TRUE;
}

WINAPI BOOL gdi32_Polyline(HANDLE h, const POINT *p, int n)
{
    tgt t;
    if (n < 2 || !begin(h, &t)) return n >= 2;
    uint32_t c;
    int w;
    if (pen_color(&t, &c, &w)) {
        for (int i = 0; i + 1 < n; i++) line_px(&t, p[i].x + t.dx, p[i].y + t.dy, p[i + 1].x + t.dx, p[i + 1].y + t.dy, c, w);
    }
    end(&t);
    return TRUE;
}

WINAPI BOOL gdi32_PolylineTo(HANDLE h, const POINT *p, DWORD n)
{
    for (DWORD i = 0; i < n; i++) gdi32_LineTo(h, p[i].x, p[i].y);
    return TRUE;
}

WINAPI BOOL gdi32_Rectangle(HANDLE h, int l, int tp, int r, int b)
{
    tgt t;
    if (!begin(h, &t)) return FALSE;
    RECT a = log_rect(&t, l, tp, r, b);
    uint32_t c;
    int w;
    if (pen_color(&t, &c, &w)) {
        RECT in = { a.left + w, a.top + w, a.right - w, a.bottom - w };
        fill_brush(&t, in, t.st->brush);
        fill_px(&t, (RECT){ a.left, a.top, a.right, a.top + w }, c);
        fill_px(&t, (RECT){ a.left, a.bottom - w, a.right, a.bottom }, c);
        fill_px(&t, (RECT){ a.left, a.top, a.left + w, a.bottom }, c);
        fill_px(&t, (RECT){ a.right - w, a.top, a.right, a.bottom }, c);
    } else {
        /* with no pen the shape is one pixel smaller on the right and bottom */
        fill_brush(&t, (RECT){ a.left, a.top, a.right - 1, a.bottom - 1 }, t.st->brush);
    }
    end(&t);
    return TRUE;
}

WINAPI BOOL gdi32_RoundRect(HANDLE h, int l, int t, int r, int b, int w, int hh) { return gdi32_Rectangle(h, l, t, r, b); }

/* the span of an ellipse inside (box) on row y, as [x0, x1) */
static int ellipse_span(double cx, double cy, double rx, double ry, int y, int *x0, int *x1)
{
    if (rx <= 0 || ry <= 0) return 0;
    double dy = (y + 0.5 - cy) / ry;
    if (dy <= -1 || dy >= 1) return 0;
    double half = rx * sqrt(1 - dy * dy);
    *x0 = (int)lround(cx - half);
    *x1 = (int)lround(cx + half);
    return *x1 > *x0;
}

WINAPI BOOL gdi32_Ellipse(HANDLE h, int l, int tp, int r, int b)
{
    tgt t;
    if (!begin(h, &t)) return FALSE;
    RECT a = log_rect(&t, l, tp, r, b);
    uint32_t pc = 0, bc;
    int pw = 0;
    gobj *pat;
    int has_pen = pen_color(&t, &pc, &pw), has_brush = brush_color(&t, t.st->brush, &bc, &pat);
    if (!has_pen) pw = 0;
    double cx = (a.left + a.right) / 2.0, cy = (a.top + a.bottom) / 2.0;
    double rx = (a.right - a.left) / 2.0, ry = (a.bottom - a.top) / 2.0;
    for (int y = a.top; y < a.bottom; y++) {
        int o0, o1, i0, i1;
        if (!ellipse_span(cx, cy, rx, ry, y, &o0, &o1)) continue;
        int inner = ellipse_span(cx, cy, rx - pw, ry - pw, y, &i0, &i1);
        if (!inner) i0 = i1 = (o0 + o1) / 2;
        if (has_pen) {
            fill_px(&t, (RECT){ o0, y, i0, y + 1 }, pc);
            fill_px(&t, (RECT){ i1, y, o1, y + 1 }, pc);
        }
        if (has_brush && inner) fill_brush(&t, (RECT){ i0, y, i1, y + 1 }, t.st->brush);
    }
    end(&t);
    return TRUE;
}

/* a polygon's inside, row by row (ALTERNATE or WINDING) */
static void poly_fill(tgt *t, const POINT *p, int n, HANDLE brush)
{
    int ymin = p[0].y, ymax = p[0].y;
    for (int i = 1; i < n; i++) {
        if (p[i].y < ymin) ymin = p[i].y;
        if (p[i].y > ymax) ymax = p[i].y;
    }
    if (ymin < t->clip.top - t->dy) ymin = t->clip.top - t->dy;
    if (ymax > t->clip.bottom - t->dy) ymax = t->clip.bottom - t->dy;
    double *xs = malloc(sizeof(double) * (size_t)n);
    int *dirs = malloc(sizeof(int) * (size_t)n);
    if (!xs || !dirs) {
        free(xs);
        free(dirs);
        return;
    }
    for (int y = ymin; y < ymax; y++) {
        double fy = y + 0.5;
        int k = 0;
        for (int i = 0; i < n; i++) {
            POINT a = p[i], b = p[(i + 1) % n];
            if ((a.y <= fy && b.y > fy) || (b.y <= fy && a.y > fy)) {
                double x = a.x + (fy - a.y) * (b.x - a.x) / (double)(b.y - a.y);
                int d = b.y > a.y ? 1 : -1;
                int j = k++;
                while (j > 0 && xs[j - 1] > x) {
                    xs[j] = xs[j - 1];
                    dirs[j] = dirs[j - 1];
                    j--;
                }
                xs[j] = x;
                dirs[j] = d;
            }
        }
        if (t->st->fillmode == 2) {     /* WINDING */
            int wind = 0;
            for (int i = 0; i + 1 < k; i++) {
                wind += dirs[i];
                if (wind)
                    fill_brush(t, (RECT){ (int)lround(xs[i]) + t->dx, y + t->dy, (int)lround(xs[i + 1]) + t->dx, y + 1 + t->dy }, brush);
            }
        } else {
            for (int i = 0; i + 1 < k; i += 2)
                fill_brush(t, (RECT){ (int)lround(xs[i]) + t->dx, y + t->dy, (int)lround(xs[i + 1]) + t->dx, y + 1 + t->dy }, brush);
        }
    }
    free(xs);
    free(dirs);
}

WINAPI BOOL gdi32_Polygon(HANDLE h, const POINT *p, int n)
{
    tgt t;
    if (n < 2 || !begin(h, &t)) return FALSE;
    poly_fill(&t, p, n, t.st->brush);
    uint32_t c;
    int w;
    if (pen_color(&t, &c, &w)) {
        for (int i = 0; i < n; i++) {
            POINT a = p[i], b = p[(i + 1) % n];
            line_px(&t, a.x + t.dx, a.y + t.dy, b.x + t.dx, b.y + t.dy, c, w);
        }
    }
    end(&t);
    return TRUE;
}

WINAPI BOOL gdi32_PolyPolygon(HANDLE h, const POINT *p, const int *counts, int n)
{
    for (int i = 0; i < n; i++) {
        gdi32_Polygon(h, p, counts[i]);
        p += counts[i];
    }
    return TRUE;
}

WINAPI COLORREF gdi32_SetPixel(HANDLE h, int x, int y, COLORREF c)
{
    tgt t;
    if (!begin(h, &t)) return (COLORREF)-1;
    plot(&t, x + t.dx, y + t.dy, rgb_of(c));
    end(&t);
    return c;
}

WINAPI BOOL gdi32_SetPixelV(HANDLE h, int x, int y, COLORREF c) { return gdi32_SetPixel(h, x, y, c) != (COLORREF)-1; }

WINAPI COLORREF gdi32_GetPixel(HANDLE h, int x, int y)
{
    tgt t;
    if (!begin(h, &t)) return (COLORREF)-1;
    x += t.dx;
    y += t.dy;
    COLORREF r = (COLORREF)-1;
    if (x >= t.clip.left && y >= t.clip.top && x < t.clip.right && y < t.clip.bottom)
        r = colorref_of(gs_row(&t.s, y)[x] & 0xffffff);
    end(&t);
    return r;
}

/* ---- the GDI objects programs make ---- */

WINAPI HANDLE gdi32_CreateSolidBrush(COLORREF c)
{
    gobj *o = new_obj(O_BRUSH);
    if (!o) return NULL;
    o->u.brush.rgb = rgb_of(c);
    return add(o);
}

WINAPI HANDLE gdi32_CreateHatchBrush(int style, COLORREF c) { return gdi32_CreateSolidBrush(c); }

WINAPI HANDLE gdi32_CreatePatternBrush(HANDLE bmp)
{
    gobj *b = O_type(bmp, O_BITMAP);
    if (!b) return NULL;
    gobj *o = new_obj(O_BRUSH);
    if (!o) return NULL;
    int w = b->u.bmp.s.w, h = b->u.bmp.s.h;
    o->u.brush.pat = malloc((size_t)w * h * 4);
    if (!o->u.brush.pat) {
        free(o);
        return NULL;
    }
    for (int y = 0; y < h; y++) memcpy(o->u.brush.pat + (size_t)y * w, gs_row(&b->u.bmp.s, y), (size_t)w * 4);
    o->u.brush.pw = w;
    o->u.brush.ph = h;
    return add(o);
}

WINAPI HANDLE gdi32_CreateBrushIndirect(const LOGBRUSH *lb)
{
    if (lb->lbStyle == 1) return gdi_stock_brush(5);    /* BS_NULL */
    if (lb->lbStyle == 3) return gdi32_CreatePatternBrush((HANDLE)lb->lbHatch);
    return gdi32_CreateSolidBrush(lb->lbColor);
}

WINAPI HANDLE gdi32_CreatePen(int style, int width, COLORREF c)
{
    gobj *o = new_obj(O_PEN);
    if (!o) return NULL;
    o->u.pen.rgb = rgb_of(c);
    o->u.pen.null = (style & 15) == 5;  /* PS_NULL */
    o->u.pen.width = width;
    return add(o);
}

WINAPI HANDLE gdi32_CreatePenIndirect(const LOGPEN *lp) { return gdi32_CreatePen((int)lp->lopnStyle, lp->lopnWidth.x, lp->lopnColor); }

WINAPI HANDLE gdi32_ExtCreatePen(DWORD style, DWORD width, const LOGBRUSH *lb, DWORD n, const DWORD *dashes)
{
    return gdi32_CreatePen((int)(style & 15), (int)width, lb ? lb->lbColor : 0);
}

WINAPI HANDLE gdi32_CreateFontIndirectW(const LOGFONTW *lf)
{
    gobj *o = new_obj(O_FONT);
    if (!o) return NULL;
    o->u.font.lf = *lf;
    o->u.font.scale = font_scale_of(lf->lfHeight);
    o->u.font.bold = lf->lfWeight >= 600;
    return add(o);
}

static LOGFONTW font_w_of_a(const LOGFONTA *a)
{
    LOGFONTW w;
    memcpy(&w, a, offsetof(LOGFONTA, lfFaceName));
    memset(w.lfFaceName, 0, sizeof w.lfFaceName);
    int bad;
    size_t n = utf8_to_utf16(a->lfFaceName, strnlen(a->lfFaceName, 32), w.lfFaceName, 31, &bad);
    w.lfFaceName[n] = 0;
    return w;
}

WINAPI HANDLE gdi32_CreateFontIndirectA(const LOGFONTA *lf)
{
    LOGFONTW w = font_w_of_a(lf);
    return gdi32_CreateFontIndirectW(&w);
}

WINAPI HANDLE gdi32_CreateFontW(int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline,
                                DWORD strike, DWORD charset, DWORD outprec, DWORD clipprec, DWORD quality, DWORD pitch,
                                const WCHAR *face)
{
    LOGFONTW lf = { h, w, esc, orient, weight, (BYTE)italic, (BYTE)underline, (BYTE)strike, (BYTE)charset,
                    (BYTE)outprec, (BYTE)clipprec, (BYTE)quality, (BYTE)pitch, { 0 } };
    if (face) {
        size_t n = wlen(face);
        if (n > 31) n = 31;
        memcpy(lf.lfFaceName, face, n * 2);
    }
    return gdi32_CreateFontIndirectW(&lf);
}

WINAPI HANDLE gdi32_CreateFontA(int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline,
                                DWORD strike, DWORD charset, DWORD outprec, DWORD clipprec, DWORD quality, DWORD pitch,
                                const char *face)
{
    WCHAR f[32] = { 0 };
    if (face) {
        int bad;
        utf8_to_utf16(face, strnlen(face, 31), f, 31, &bad);
    }
    return gdi32_CreateFontW(h, w, esc, orient, weight, italic, underline, strike, charset, outprec, clipprec,
                             quality, pitch, f);
}

WINAPI int gdi32_AddFontResourceExW(const WCHAR *name, DWORD fl, void *res) { return 0; }

WINAPI HANDLE gdi32_CreatePalette(const void *lp)
{
    gobj *o = new_obj(O_PAL);
    return o ? add(o) : NULL;
}

WINAPI HANDLE gdi32_SelectPalette(HANDLE dc, HANDLE pal, BOOL bg)
{
    dcstate *st = ST(dc);
    if (!st) return NULL;
    HANDLE old = st->palette;
    st->palette = pal;
    return old;
}

WINAPI UINT gdi32_RealizePalette(HANDLE dc) { return 0; }

WINAPI HANDLE gdi32_SelectObject(HANDLE dc, HANDLE h)
{
    dcstate *st = ST(dc);
    gobj *o = O(h);
    if (!st || !o) {
        set_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    HANDLE old = NULL;
    switch (o->type) {
    case O_BRUSH: old = st->brush; st->brush = h; break;
    case O_PEN: old = st->pen; st->pen = h; break;
    case O_FONT: old = st->font; st->font = h; break;
    case O_PAL: old = st->palette; st->palette = h; break;
    case O_REGION:
        st->has_clip = 1;
        st->clip = o->u.rgn;
        return (HANDLE)(uintptr_t)2;    /* SIMPLEREGION */
    case O_BITMAP: {
        gobj *d = O_type(dc, O_DC);
        if (!d->u.dc.memory) return NULL;
        if (o->u.bmp.selected && st->bitmap != h) return NULL;     /* already in another DC */
        gobj *ob = O(st->bitmap);
        if (ob && ob->type == O_BITMAP && !ob->stock) ob->u.bmp.selected = 0;
        old = st->bitmap;
        st->bitmap = h;
        if (!o->stock) o->u.bmp.selected = 1;
        break;
    }
    default:
        return NULL;
    }
    return old;
}

WINAPI BOOL gdi32_DeleteObject(HANDLE h)
{
    gobj *o = O(h);
    if (!o || (uintptr_t)h <= 31) return FALSE;
    if (o->stock) return TRUE;
    if (o->type == O_DC) return FALSE;
    if (o->type == O_BITMAP && o->u.bmp.selected) return FALSE;
    gui_lock();
    remove_handle(h);
    gui_unlock();
    free_obj(o);
    return TRUE;
}

WINAPI DWORD gdi32_GetObjectType(HANDLE h)
{
    gobj *o = O(h);
    if (!o) return 0;
    if (o->type == O_DC && o->u.dc.memory) return O_MEMDC;
    return (DWORD)o->type;
}

/* ---- bitmaps ---- */

static gobj *new_bitmap(int w, int h, int mono)
{
    if (w <= 0 || h <= 0 || (int64_t)w * h > (1 << 28)) return NULL;
    gobj *o = new_obj(O_BITMAP);
    if (!o) return NULL;
    o->u.bmp.own = calloc((size_t)w * h, 4);
    if (!o->u.bmp.own) {
        free(o);
        return NULL;
    }
    o->u.bmp.s = (gsurf){ o->u.bmp.own, w, h, w };
    o->u.bmp.mono = mono;
    return o;
}

WINAPI HANDLE gdi32_CreateCompatibleBitmap(HANDLE dc, int w, int h)
{
    gobj *d = O_type(dc, O_DC);
    int mono = 0;
    if (d && d->u.dc.memory) {
        gobj *b = O(d->u.dc.st.bitmap);
        mono = b && b->type == O_BITMAP && b->u.bmp.mono;
    }
    if (w <= 0 || h <= 0) return gdi32_GetStockObject(0) ? default_bitmap : NULL;
    gobj *o = new_bitmap(w, h, mono);
    if (!o) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    return add(o);
}

WINAPI HANDLE gdi32_CreateDiscardableBitmap(HANDLE dc, int w, int h) { return gdi32_CreateCompatibleBitmap(dc, w, h); }

WINAPI HANDLE gdi32_CreateBitmap(int w, int h, UINT planes, UINT bpp, const void *bits)
{
    stock_ready();
    if (w <= 0 || h <= 0) return default_bitmap;
    gobj *o = new_bitmap(w, h, bpp == 1);
    if (!o) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (bits) {
        const uint8_t *src = bits;
        /* device-dependent bitmaps: rows padded to 16 bits */
        long stride = (((long)w * bpp + 15) / 16) * 2;
        for (int y = 0; y < h; y++) {
            uint32_t *row = o->u.bmp.own + (size_t)y * w;
            const uint8_t *s = src + y * stride;
            for (int x = 0; x < w; x++) {
                if (bpp == 1) row[x] = (s[x >> 3] >> (7 - (x & 7)) & 1) ? 0xffffff : 0;
                else if (bpp == 32) row[x] = ((const uint32_t *)s)[x] & 0xffffff;
                else if (bpp == 24) row[x] = (uint32_t)s[x * 3] | (uint32_t)s[x * 3 + 1] << 8 | (uint32_t)s[x * 3 + 2] << 16;
                else if (bpp == 16) {
                    unsigned v = s[x * 2] | s[x * 2 + 1] << 8;
                    row[x] = ((v >> 10 & 31) * 255 / 31) << 16 | ((v >> 5 & 31) * 255 / 31) << 8 | (v & 31) * 255 / 31;
                }
            }
        }
    }
    return add(o);
}

typedef struct {
    LONG bmType, bmWidth, bmHeight, bmWidthBytes;
    WORD bmPlanes, bmBitsPixel;
    const void *bmBits;
} BITMAP_IN;

WINAPI HANDLE gdi32_CreateBitmapIndirect(const BITMAP_IN *bm)
{
    return gdi32_CreateBitmap(bm->bmWidth, bm->bmHeight, bm->bmPlanes, bm->bmBitsPixel, bm->bmBits);
}

/* A DIB a program hands us: reading its pixels whatever their format. */
typedef struct {
    const uint8_t *bits;
    int w, h, bpp;
    long stride;
    int bottom_up;
    uint32_t pal[256];
    uint32_t mask[3];
    int shift[3], width[3];
    int start, lines;                   /* the scan lines present (SetDIBitsToDevice) */
} dib;

static void mask_info(uint32_t m, int *shift, int *width)
{
    *shift = m ? __builtin_ctz(m) : 0;
    *width = m ? 32 - __builtin_clz(m) - *shift : 0;
}

/* 0 when the format isn't one we read */
static int dib_open(dib *d, const void *bmi_v, const void *bits, UINT usage)
{
    const BITMAPINFOHEADER *bi = bmi_v;
    memset(d, 0, sizeof *d);
    d->bits = bits;
    d->w = bi->biWidth;
    d->h = bi->biHeight < 0 ? -bi->biHeight : bi->biHeight;
    d->bottom_up = bi->biHeight > 0;
    d->bpp = bi->biBitCount;
    if (d->w <= 0 || d->h <= 0) return 0;
    if (bi->biCompression != 0 && bi->biCompression != 3) return 0;     /* BI_RGB, BI_BITFIELDS */
    if (d->bpp != 1 && d->bpp != 4 && d->bpp != 8 && d->bpp != 16 && d->bpp != 24 && d->bpp != 32) return 0;
    d->stride = (((long)d->w * d->bpp + 31) / 32) * 4;
    d->start = 0;
    d->lines = d->h;
    const uint8_t *after = (const uint8_t *)bi + bi->biSize;
    if (d->bpp <= 8) {
        int n = bi->biClrUsed ? (int)bi->biClrUsed : 1 << d->bpp;
        if (n > 256) n = 256;
        for (int i = 0; i < n; i++) {
            if (usage == 1) {           /* DIB_PAL_COLORS: indexes we can't look up; grey */
                unsigned v = ((const uint16_t *)after)[i] & 255;
                d->pal[i] = v << 16 | v << 8 | v;
            } else {
                d->pal[i] = (uint32_t)after[i * 4 + 2] << 16 | (uint32_t)after[i * 4 + 1] << 8 | after[i * 4];
            }
        }
    }
    if (bi->biCompression == 3) {
        const uint32_t *m = bi->biSize >= 52 ? (const uint32_t *)((const uint8_t *)bi + 40) : (const uint32_t *)after;
        d->mask[0] = m[0];
        d->mask[1] = m[1];
        d->mask[2] = m[2];
    } else if (d->bpp == 16) {
        d->mask[0] = 0x7c00;
        d->mask[1] = 0x03e0;
        d->mask[2] = 0x001f;
    } else {
        d->mask[0] = 0xff0000;
        d->mask[1] = 0x00ff00;
        d->mask[2] = 0x0000ff;
    }
    for (int i = 0; i < 3; i++) mask_info(d->mask[i], &d->shift[i], &d->width[i]);
    return 1;
}

/* row r counted from the top of the picture, or NULL if not present */
static const uint8_t *dib_row(const dib *d, int r)
{
    if (r < 0 || r >= d->h) return NULL;
    int scan = d->bottom_up ? d->h - 1 - r : r;
    int i = scan - d->start;
    if (i < 0 || i >= d->lines) return NULL;
    return d->bits + (long)i * d->stride;
}

static uint32_t from_mask(uint32_t v, const dib *d, int i)
{
    uint32_t c = (v & d->mask[i]) >> d->shift[i];
    int w = d->width[i];
    if (w >= 8) return c >> (w - 8);
    if (w <= 0) return 0;
    return c * 255 / ((1u << w) - 1);
}

static uint32_t dib_px(const dib *d, const uint8_t *row, int x)
{
    switch (d->bpp) {
    case 32: {
        uint32_t v;
        memcpy(&v, row + x * 4, 4);
        if (d->mask[0] == 0xff0000 && d->mask[1] == 0xff00 && d->mask[2] == 0xff) return v & 0xffffff;
        return from_mask(v, d, 0) << 16 | from_mask(v, d, 1) << 8 | from_mask(v, d, 2);
    }
    case 24:
        return (uint32_t)row[x * 3 + 2] << 16 | (uint32_t)row[x * 3 + 1] << 8 | row[x * 3];
    case 16: {
        uint32_t v = row[x * 2] | (uint32_t)row[x * 2 + 1] << 8;
        return from_mask(v, d, 0) << 16 | from_mask(v, d, 1) << 8 | from_mask(v, d, 2);
    }
    case 8: return d->pal[row[x]];
    case 4: return d->pal[(row[x >> 1] >> ((x & 1) ? 0 : 4)) & 15];
    case 1: return d->pal[(row[x >> 3] >> (7 - (x & 7))) & 1];
    }
    return 0;
}

/* Draw the DIB's (xs, ys, ws, hs) into the DC's (xd, yd, wd, hd), scaled
 * by nearest neighbour.  ys counts from the bottom for a bottom-up DIB, as
 * Windows has it. */
static int dib_blit(HANDLE dc, int xd, int yd, int wd, int hd, int xs, int ys, int ws, int hs, const dib *d, DWORD rop)
{
    if (!wd || !hd || !ws || !hs) return 0;
    int flipx = 0, flipy = 0;
    if (wd < 0) { xd += wd; wd = -wd; flipx ^= 1; }
    if (hd < 0) { yd += hd; hd = -hd; flipy ^= 1; }
    if (ws < 0) { xs += ws; ws = -ws; flipx ^= 1; }
    if (hs < 0) { ys += hs; hs = -hs; flipy ^= 1; }
    int top = d->bottom_up ? d->h - ys - hs : ys;
    tgt t;
    if (!begin(dc, &t)) return 0;
    RECT dst = { xd + t.dx, yd + t.dy, xd + t.dx + wd, yd + t.dy + hd };
    RECT r = r_and(dst, t.clip);
    if (!r_empty(r)) {
        int same = wd == ws && hd == hs && !flipx && !flipy;
        int *col = NULL;
        if (!same) {
            col = malloc(sizeof(int) * (size_t)(r.right - r.left));
            if (!col) {
                end(&t);
                return 0;
            }
            for (int x = r.left; x < r.right; x++) {
                int i = x - dst.left;
                if (flipx) i = wd - 1 - i;
                col[x - r.left] = xs + (int)(((int64_t)i * ws + ws / 2) / wd);
            }
        }
        for (int y = r.top; y < r.bottom; y++) {
            int j = y - dst.top;
            if (flipy) j = hd - 1 - j;
            int sy = top + (same ? j : (int)(((int64_t)j * hs + hs / 2) / hd));
            const uint8_t *row = dib_row(d, sy);
            if (!row) continue;
            uint32_t *out = gs_row(&t.s, y);
            if (same && d->bpp == 32 && d->mask[0] == 0xff0000 && rop == 0xCC0020 && !t.mono) {
                const uint32_t *in = (const uint32_t *)row + xs + (r.left - dst.left);
                int n = r.right - r.left;
                if (xs + (r.left - dst.left) < 0 || xs + (r.right - dst.left) > d->w) {
                    for (int x = r.left; x < r.right; x++) {
                        int sx = xs + (x - dst.left);
                        if (sx >= 0 && sx < d->w) out[x] = ((const uint32_t *)row)[sx] & 0xffffff;
                    }
                } else {
                    for (int k = 0; k < n; k++) out[r.left + k] = in[k] & 0xffffff;
                }
                continue;
            }
            for (int x = r.left; x < r.right; x++) {
                int sx = same ? xs + (x - dst.left) : col[x - r.left];
                if (sx < 0 || sx >= d->w) continue;
                uint32_t c = dib_px(d, row, sx);
                switch (rop) {
                case 0xEE0086: c |= out[x]; break;          /* SRCPAINT */
                case 0x8800C6: c &= out[x]; break;          /* SRCAND */
                case 0x660046: c ^= out[x]; break;          /* SRCINVERT */
                case 0x330008: c = ~c; break;               /* NOTSRCCOPY */
                }
                out[x] = to_target(&t, c & 0xffffff);
            }
        }
        free(col);
        r_add(&t.dirty, r);
    }
    end(&t);
    return hd;
}

WINAPI int gdi32_StretchDIBits(HANDLE dc, int xd, int yd, int wd, int hd, int xs, int ys, int ws, int hs,
                               const void *bits, const void *bmi, UINT usage, DWORD rop)
{
    dib d;
    if (!bits || !dib_open(&d, bmi, bits, usage)) return 0;
    return dib_blit(dc, xd, yd, wd, hd, xs, ys, ws, hs, &d, rop);
}

WINAPI int gdi32_SetDIBitsToDevice(HANDLE dc, int xd, int yd, DWORD w, DWORD h, int xs, int ys, UINT start, UINT lines,
                                   const void *bits, const void *bmi, UINT usage)
{
    dib d;
    if (!bits || !dib_open(&d, bmi, bits, usage)) return 0;
    d.start = (int)start;
    d.lines = (int)lines;
    dib_blit(dc, xd, yd, (int)w, (int)h, xs, ys, (int)w, (int)h, &d, 0xCC0020);
    return (int)lines;
}

WINAPI HANDLE gdi32_CreateDIBSection(HANDLE dc, const void *bmi_v, UINT usage, void **bits, HANDLE section, DWORD offset)
{
    const BITMAPINFOHEADER *bi = bmi_v;
    if (bits) *bits = NULL;
    if (bi->biBitCount != 32 || (bi->biCompression != 0 && bi->biCompression != 3) || bi->biWidth <= 0 ||
        bi->biHeight == 0 || section) {
        /* only 32-bit DIB sections: their pixels are ours, no copying */
        set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    int w = bi->biWidth, h = bi->biHeight < 0 ? -bi->biHeight : bi->biHeight;
    if ((int64_t)w * h > (1 << 28)) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    gobj *o = new_obj(O_BITMAP);
    if (!o) return NULL;
    uint32_t *px = w64_low_dibs ? h32_alloc((size_t)w * h * 4, 1) : calloc((size_t)w * h, 4);
    if (!px) {
        free(o);
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    o->u.bmp.own = px;
    o->u.bmp.bits = px;
    o->u.bmp.dib = 1;
    if (bi->biHeight > 0) o->u.bmp.s = (gsurf){ px + (size_t)(h - 1) * w, w, h, -(long)w };
    else o->u.bmp.s = (gsurf){ px, w, h, w };
    HANDLE hb = add(o);
    if (hb && bits) *bits = px;
    return hb;
}

static int bitmap_rows(gobj *b, int start, int lines, void *bits, BITMAPINFOHEADER *bi, int to_dib)
{
    int w = b->u.bmp.s.w, h = b->u.bmp.s.h;
    int bpp = bi->biBitCount;
    if (bpp != 32 && bpp != 24) return 0;
    long stride = (((long)w * bpp + 31) / 32) * 4;
    int bottom_up = bi->biHeight > 0;
    int done = 0;
    for (int i = 0; i < lines; i++) {
        int scan = start + i;
        if (scan >= h) break;
        int r = bottom_up ? h - 1 - scan : scan;
        uint32_t *row = gs_row(&b->u.bmp.s, r);
        uint8_t *dst = (uint8_t *)bits + (long)i * stride;
        for (int x = 0; x < w; x++) {
            if (to_dib) {
                if (bpp == 32) ((uint32_t *)dst)[x] = row[x] & 0xffffff;
                else {
                    dst[x * 3] = row[x] & 255;
                    dst[x * 3 + 1] = row[x] >> 8 & 255;
                    dst[x * 3 + 2] = row[x] >> 16 & 255;
                }
            }
        }
        done++;
    }
    return done;
}

WINAPI int gdi32_GetDIBits(HANDLE dc, HANDLE bmp, UINT start, UINT lines, void *bits, void *bmi_v, UINT usage)
{
    gobj *b = O_type(bmp, O_BITMAP);
    BITMAPINFOHEADER *bi = bmi_v;
    if (!b) return 0;
    int w = b->u.bmp.s.w, h = b->u.bmp.s.h;
    if (!bits) {
        bi->biWidth = w;
        bi->biHeight = h;
        bi->biPlanes = 1;
        if (!bi->biBitCount) bi->biBitCount = 32;
        bi->biCompression = 0;
        bi->biSizeImage = (DWORD)((((long)w * bi->biBitCount + 31) / 32) * 4 * h);
        return h;
    }
    gui_lock();
    int n = bitmap_rows(b, (int)start, (int)lines, bits, bi, 1);
    gui_unlock();
    return n;
}

WINAPI int gdi32_SetDIBits(HANDLE dc, HANDLE bmp, UINT start, UINT lines, const void *bits, const void *bmi, UINT usage)
{
    gobj *b = O_type(bmp, O_BITMAP);
    dib d;
    if (!b || !bits || !dib_open(&d, bmi, bits, usage)) return 0;
    d.start = (int)start;
    d.lines = (int)lines;
    gui_lock();
    int w = b->u.bmp.s.w < d.w ? b->u.bmp.s.w : d.w, h = b->u.bmp.s.h < d.h ? b->u.bmp.s.h : d.h;
    /* the DIB's bottom row goes to the bitmap's bottom row */
    for (int r = 0; r < h; r++) {
        int dr = d.h - h + r;
        const uint8_t *row = dib_row(&d, dr);
        if (!row) continue;
        uint32_t *out = gs_row(&b->u.bmp.s, b->u.bmp.s.h - h + r);
        for (int x = 0; x < w; x++) out[x] = dib_px(&d, row, x);
    }
    gui_unlock();
    return (int)lines;
}

WINAPI HANDLE gdi32_CreateDIBitmap(HANDLE dc, const BITMAPINFOHEADER *bih, DWORD init, const void *bits,
                                   const void *bmi, UINT usage)
{
    int w = bih->biWidth, h = bih->biHeight < 0 ? -bih->biHeight : bih->biHeight;
    HANDLE b = gdi32_CreateBitmap(w, h, 1, 32, NULL);
    if (b && (init & 4) && bits && bmi) gdi32_SetDIBits(dc, b, 0, (UINT)h, bits, bmi, usage);
    return b;
}

/* A bitmap from a packed DIB (a BITMAPINFOHEADER, its colours, then its
 * pixels, as in a resource) or, with bits, the header and pixels apart (a
 * .bmp file).  cx and cy, when not 0, are the size wanted: the picture is
 * scaled to it (bilinear), as LoadImage does.  NULL if it can't be read. */
HANDLE gdi_bitmap_from_dib(const void *bmi_v, size_t size, const void *bits, int cx, int cy)
{
    const BITMAPINFOHEADER *bi = bmi_v;
    if (size < 40 || bi->biSize < 40 || bi->biSize > size) return NULL;
    if (!bits) {
        /* packed: the pixels follow the colours (and the three masks) */
        size_t off = bi->biSize;
        if (bi->biBitCount <= 8) off += (size_t)(bi->biClrUsed ? bi->biClrUsed : 1u << bi->biBitCount) * 4;
        if (bi->biCompression == 3 && bi->biSize < 52) off += 12;
        bits = (const uint8_t *)bmi_v + off;
    }
    dib d;
    if (!dib_open(&d, bmi_v, bits, 0)) return NULL;
    if ((const uint8_t *)bits < (const uint8_t *)bmi_v ||
        (size_t)((const uint8_t *)bits - (const uint8_t *)bmi_v) + (size_t)d.stride * d.h > size)
        return NULL;
    int w = cx > 0 ? cx : d.w, h = cy > 0 ? cy : d.h;
    gobj *o = new_bitmap(w, h, 0);
    if (!o) return NULL;
    for (int y = 0; y < h; y++) {
        uint32_t *out = gs_row(&o->u.bmp.s, y);
        if (w == d.w && h == d.h) {
            const uint8_t *row = dib_row(&d, y);
            for (int x = 0; x < w; x++) out[x] = dib_px(&d, row, x);
            continue;
        }
        /* the source point under this pixel's centre, and its four neighbours */
        double sy = (y + 0.5) * d.h / h - 0.5;
        int y0 = sy < 0 ? 0 : (int)sy, y1 = y0 + 1 < d.h ? y0 + 1 : y0;
        double fy = sy < 0 ? 0 : sy - y0;
        const uint8_t *r0 = dib_row(&d, y0), *r1 = dib_row(&d, y1);
        for (int x = 0; x < w; x++) {
            double sx = (x + 0.5) * d.w / w - 0.5;
            int x0 = sx < 0 ? 0 : (int)sx, x1 = x0 + 1 < d.w ? x0 + 1 : x0;
            double fx = sx < 0 ? 0 : sx - x0;
            uint32_t a = dib_px(&d, r0, x0), b = dib_px(&d, r0, x1), c = dib_px(&d, r1, x0), e = dib_px(&d, r1, x1);
            uint32_t px = 0;
            for (int k = 0; k < 24; k += 8) {
                double top = (a >> k & 255) * (1 - fx) + (b >> k & 255) * fx;
                double bot = (c >> k & 255) * (1 - fx) + (e >> k & 255) * fx;
                px |= (uint32_t)(top * (1 - fy) + bot * fy + 0.5) << k;
            }
            out[x] = px;
        }
    }
    return add(o);
}

WINAPI int gdi32_GetObjectW(HANDLE h, int size, void *out)
{
    gobj *o = O(h);
    if (!o) return 0;
    switch (o->type) {
    case O_BITMAP: {
        BITMAP bm = { 0, o->u.bmp.s.w, o->u.bmp.s.h, o->u.bmp.mono ? ((o->u.bmp.s.w + 15) / 16) * 2 : o->u.bmp.s.w * 4,
                      1, (WORD)(o->u.bmp.mono ? 1 : 32), o->u.bmp.dib ? o->u.bmp.bits : NULL };
        if (!out) return o->u.bmp.dib ? (int)sizeof(DIBSECTION) : (int)sizeof(BITMAP);
        if (o->u.bmp.dib && size >= (int)sizeof(DIBSECTION)) {
            DIBSECTION ds;
            memset(&ds, 0, sizeof ds);
            ds.dsBm = bm;
            ds.dsBmih = (BITMAPINFOHEADER){ 40, o->u.bmp.s.w, o->u.bmp.s.stride < 0 ? o->u.bmp.s.h : -o->u.bmp.s.h, 1, 32,
                                            0, (DWORD)(o->u.bmp.s.w * o->u.bmp.s.h * 4), 0, 0, 0, 0 };
            memcpy(out, &ds, sizeof ds);
            return (int)sizeof ds;
        }
        int n = size < (int)sizeof bm ? size : (int)sizeof bm;
        memcpy(out, &bm, (size_t)n);
        return n;
    }
    case O_BRUSH: {
        LOGBRUSH lb = { o->u.brush.null ? 1u : o->u.brush.pat ? 3u : 0u, colorref_of(o->u.brush.rgb), 0 };
        if (!out) return sizeof lb;
        int n = size < (int)sizeof lb ? size : (int)sizeof lb;
        memcpy(out, &lb, (size_t)n);
        return n;
    }
    case O_PEN: {
        LOGPEN lp = { o->u.pen.null ? 5u : 0u, { o->u.pen.width, 0 }, colorref_of(o->u.pen.rgb) };
        if (!out) return sizeof lp;
        int n = size < (int)sizeof lp ? size : (int)sizeof lp;
        memcpy(out, &lp, (size_t)n);
        return n;
    }
    case O_FONT: {
        if (!out) return sizeof(LOGFONTW);
        int n = size < (int)sizeof(LOGFONTW) ? size : (int)sizeof(LOGFONTW);
        memcpy(out, &o->u.font.lf, (size_t)n);
        return n;
    }
    }
    return 0;
}

WINAPI int gdi32_GetObjectA(HANDLE h, int size, void *out)
{
    gobj *o = O(h);
    if (o && o->type == O_FONT) {
        LOGFONTA a;
        memcpy(&a, &o->u.font.lf, offsetof(LOGFONTA, lfFaceName));
        memset(a.lfFaceName, 0, sizeof a.lfFaceName);
        int bad;
        utf16_to_utf8(o->u.font.lf.lfFaceName, wlen(o->u.font.lf.lfFaceName), a.lfFaceName, 31, &bad);
        if (!out) return sizeof a;
        int n = size < (int)sizeof a ? size : (int)sizeof a;
        memcpy(out, &a, (size_t)n);
        return n;
    }
    return gdi32_GetObjectW(h, size, out);
}

WINAPI BOOL gdi32_GetBitmapDimensionEx(HANDLE h, SIZE *s)
{
    *s = (SIZE){ 0, 0 };
    return TRUE;
}

WINAPI LONG gdi32_GetBitmapBits(HANDLE h, LONG n, void *bits)
{
    gobj *b = O_type(h, O_BITMAP);
    if (!b) return 0;
    long need = (long)b->u.bmp.s.w * b->u.bmp.s.h * 4;
    if (n > need) n = (LONG)need;
    long done = 0;
    for (int y = 0; y < b->u.bmp.s.h && done < n; y++) {
        long k = b->u.bmp.s.w * 4;
        if (k > n - done) k = n - done;
        memcpy((uint8_t *)bits + done, gs_row(&b->u.bmp.s, y), (size_t)k);
        done += k;
    }
    return (LONG)done;
}

WINAPI LONG gdi32_SetBitmapBits(HANDLE h, DWORD n, const void *bits)
{
    gobj *b = O_type(h, O_BITMAP);
    if (!b) return 0;
    long done = 0;
    for (int y = 0; y < b->u.bmp.s.h && done < (long)n; y++) {
        long k = b->u.bmp.s.w * 4;
        if (k > (long)n - done) k = (long)n - done;
        memcpy(gs_row(&b->u.bmp.s, y), (const uint8_t *)bits + done, (size_t)k);
        done += k;
    }
    return (LONG)done;
}

/* ---- copying between DCs ---- */

/* what a ROP does with no source: 0 none, 1 brush, 2 black, 3 white, 4 invert, 5 brush xor */
static int pattern_rop(DWORD rop)
{
    switch (rop) {
    case 0xF00021: return 1;            /* PATCOPY */
    case 0x000042: return 2;            /* BLACKNESS */
    case 0xFF0062: return 3;            /* WHITENESS */
    case 0x550009: return 4;            /* DSTINVERT */
    case 0x5A0049: return 5;            /* PATINVERT */
    case 0xAA0029: return 6;            /* nothing */
    }
    return 0;
}

static void pattern_blt(tgt *t, RECT r, DWORD rop)
{
    switch (pattern_rop(rop)) {
    case 1: fill_brush(t, r, t->st->brush); break;
    case 2: fill_px(t, r, 0); break;
    case 3: fill_px(t, r, 0xffffff); break;
    case 4: invert_px(t, r); break;
    case 5: {
        uint32_t c;
        gobj *pat;
        if (!brush_color(t, t->st->brush, &c, &pat)) break;
        r = r_and(r, t->clip);
        for (int y = r.top; y < r.bottom; y++) {
            uint32_t *row = gs_row(&t->s, y);
            for (int x = r.left; x < r.right; x++) row[x] ^= c;
        }
        r_add(&t->dirty, r);
        break;
    }
    }
}

WINAPI BOOL gdi32_PatBlt(HANDLE h, int x, int y, int w, int hh, DWORD rop)
{
    tgt t;
    if (!begin(h, &t)) return FALSE;
    pattern_blt(&t, log_rect(&t, x, y, x + w, y + hh), rop);
    end(&t);
    return TRUE;
}

/* Copy (sx, sy, sw, sh) of src into (dx, dy, dw, dh) of dst, scaled by
 * nearest neighbour; the two may be the same picture. */
static BOOL blt(HANDLE dst, int xd, int yd, int wd, int hd, HANDLE src, int xs, int ys, int ws, int hs, DWORD rop,
                int transparent, uint32_t key)
{
    if (pattern_rop(rop) && !transparent) {
        tgt t;
        if (!begin(dst, &t)) return FALSE;
        pattern_blt(&t, log_rect(&t, xd, yd, xd + wd, yd + hd), rop);
        end(&t);
        return TRUE;
    }
    if (!wd || !hd || !ws || !hs) return TRUE;
    int flipx = 0, flipy = 0;
    if (wd < 0) { xd += wd; wd = -wd; flipx ^= 1; }
    if (hd < 0) { yd += hd; hd = -hd; flipy ^= 1; }
    if (ws < 0) { xs += ws; ws = -ws; flipx ^= 1; }
    if (hs < 0) { ys += hs; hs = -hs; flipy ^= 1; }
    tgt s, t;
    if (!begin(src, &s)) return FALSE;
    if (!begin(dst, &t)) {
        end(&s);
        return FALSE;
    }
    /* the source as it is now: a copy when it is also the destination */
    RECT sr = { xs + s.dx, ys + s.dy, xs + s.dx + ws, ys + s.dy + hs };
    RECT sclip = (RECT){ 0, 0, s.s.w, s.s.h };
    if (s.hwnd) sclip = s.clip;
    RECT dr = { xd + t.dx, yd + t.dy, xd + t.dx + wd, yd + t.dy + hd };
    RECT r = r_and(dr, t.clip);
    uint32_t *copy = NULL;
    gsurf ss = s.s;
    if (!r_empty(r) && s.s.px == t.s.px) {
        RECT need = r_and(sr, (RECT){ 0, 0, s.s.w, s.s.h });
        int cw = need.right - need.left, ch = need.bottom - need.top;
        if (cw > 0 && ch > 0 && (copy = malloc((size_t)cw * ch * 4))) {
            for (int y = 0; y < ch; y++) memcpy(copy + (size_t)y * cw, gs_row(&s.s, need.top + y) + need.left, (size_t)cw * 4);
            /* a picture whose (0, 0) is need's corner */
            ss = (gsurf){ copy - need.left - (long)need.top * cw, s.s.w, s.s.h, cw };
            sclip = r_and(sclip, need);
        }
    }
    uint32_t fg = rgb_of(t.st->text), bg = rgb_of(t.st->bk);
    uint32_t sbg = rgb_of(s.st->bk);
    int mono_to_color = s.mono && !t.mono, color_to_mono = !s.mono && t.mono;
    int same = wd == ws && hd == hs && !flipx && !flipy;
    for (int y = r.top; y < r.bottom && !r_empty(r); y++) {
        int j = y - dr.top;
        if (flipy) j = hd - 1 - j;
        int sy = sr.top + (same ? j : (int)(((int64_t)j * hs + hs / 2) / hd));
        if (sy < sclip.top || sy >= sclip.bottom) continue;
        const uint32_t *in = gs_row(&ss, sy);
        uint32_t *out = gs_row(&t.s, y);
        if (same && rop == 0xCC0020 && !transparent && !mono_to_color && !color_to_mono) {
            int x0 = r.left, x1 = r.right;
            int off = sr.left - dr.left;
            if (x0 + off < sclip.left) x0 = sclip.left - off;
            if (x1 + off > sclip.right) x1 = sclip.right - off;
            if (x1 > x0) memmove(out + x0, in + x0 + off, (size_t)(x1 - x0) * 4);
            continue;
        }
        for (int x = r.left; x < r.right; x++) {
            int i = x - dr.left;
            if (flipx) i = wd - 1 - i;
            int sx = sr.left + (same ? i : (int)(((int64_t)i * ws + ws / 2) / wd));
            if (sx < sclip.left || sx >= sclip.right) continue;
            uint32_t c = in[sx] & 0xffffff;
            if (transparent && c == key) continue;
            if (mono_to_color) c = c ? bg : fg;
            else if (color_to_mono) c = c == sbg ? 0xffffff : 0;
            uint32_t d = out[x];
            switch (rop) {
            case 0xEE0086: c |= d; break;           /* SRCPAINT */
            case 0x8800C6: c &= d; break;           /* SRCAND */
            case 0x660046: c ^= d; break;           /* SRCINVERT */
            case 0x330008: c = ~c; break;           /* NOTSRCCOPY */
            case 0x440328: c &= ~d; break;          /* SRCERASE */
            case 0x1100A6: c = ~(c | d); break;     /* NOTSRCERASE */
            case 0xBB0226: c = ~c | d; break;       /* MERGEPAINT */
            }
            out[x] = c & 0xffffff;
        }
    }
    if (!r_empty(r)) r_add(&t.dirty, r);
    free(copy);
    end(&t);
    end(&s);
    return TRUE;
}

WINAPI BOOL gdi32_BitBlt(HANDLE dst, int x, int y, int w, int h, HANDLE src, int sx, int sy, DWORD rop)
{
    return blt(dst, x, y, w, h, src, sx, sy, w, h, rop & 0xffffff ? rop : 0xCC0020, 0, 0);
}

WINAPI BOOL gdi32_StretchBlt(HANDLE dst, int x, int y, int w, int h, HANDLE src, int sx, int sy, int sw, int sh, DWORD rop)
{
    return blt(dst, x, y, w, h, src, sx, sy, sw, sh, rop, 0, 0);
}

/* msimg32 */
WINAPI BOOL gdi32_TransparentBlt(HANDLE dst, int x, int y, int w, int h, HANDLE src, int sx, int sy, int sw, int sh,
                                 UINT key)
{
    return blt(dst, x, y, w, h, src, sx, sy, sw, sh, 0xCC0020, 1, rgb_of(key));
}

typedef struct {
    BYTE BlendOp, BlendFlags, SourceConstantAlpha, AlphaFormat;
} BLENDFUNCTION;

WINAPI BOOL gdi32_AlphaBlend(HANDLE dst, int xd, int yd, int wd, int hd, HANDLE src, int xs, int ys, int ws, int hs,
                             BLENDFUNCTION bf)
{
    /* the source's own alpha bytes are kept only by 32-bit DIB sections:
     * read them from there, else blend with the constant alpha */
    gobj *so = O_type(src, O_DC);
    gobj *sb = so && so->u.dc.memory ? O(so->u.dc.st.bitmap) : NULL;
    int per_pixel = bf.AlphaFormat == 1 && sb && sb->type == O_BITMAP && sb->u.bmp.dib;
    tgt t, s;
    if (wd <= 0 || hd <= 0 || ws <= 0 || hs <= 0) return FALSE;
    if (!begin(src, &s)) return FALSE;
    if (!begin(dst, &t)) {
        end(&s);
        return FALSE;
    }
    RECT dr = { xd + t.dx, yd + t.dy, xd + t.dx + wd, yd + t.dy + hd };
    RECT r = r_and(dr, t.clip);
    unsigned k = bf.SourceConstantAlpha;
    for (int y = r.top; y < r.bottom; y++) {
        int sy = ys + s.dy + (int)(((int64_t)(y - dr.top) * hs + hs / 2) / hd);
        if (sy < 0 || sy >= s.s.h) continue;
        const uint32_t *in = gs_row(&s.s, sy);
        uint32_t *out = gs_row(&t.s, y);
        for (int x = r.left; x < r.right; x++) {
            int sx = xs + s.dx + (int)(((int64_t)(x - dr.left) * ws + ws / 2) / wd);
            if (sx < 0 || sx >= s.s.w) continue;
            uint32_t c = in[sx], d = out[x];
            unsigned a = per_pixel ? (c >> 24) * k / 255 : k;
            uint32_t o = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                unsigned cs = c >> sh & 255, ds = d >> sh & 255;
                /* premultiplied source (AC_SRC_ALPHA), as Windows wants */
                unsigned v = per_pixel ? (cs * k / 255 + ds * (255 - a) / 255) : (cs * a + ds * (255 - a)) / 255;
                if (v > 255) v = 255;
                o |= v << sh;
            }
            out[x] = o;
        }
    }
    r_add(&t.dirty, r);
    end(&t);
    end(&s);
    return TRUE;
}

WINAPI BOOL gdi32_GdiFlush(void) { return TRUE; }
WINAPI DWORD gdi32_GdiSetBatchLimit(DWORD n) { return 1; }

/* ---- clipping and regions ---- */

static RECT dev_rect(dcstate *st, int l, int t, int r, int b)
{
    int ox = st->vp.x - st->wo.x, oy = st->vp.y - st->wo.y;
    return (RECT){ l + ox, t + oy, r + ox, b + oy };
}

WINAPI int gdi32_IntersectClipRect(HANDLE h, int l, int t, int r, int b)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    RECT n = dev_rect(st, l, t, r, b);
    st->clip = st->has_clip ? r_and(st->clip, n) : n;
    st->has_clip = 1;
    return r_empty(st->clip) ? 1 : 2;   /* NULLREGION, SIMPLEREGION */
}

WINAPI int gdi32_ExcludeClipRect(HANDLE h, int l, int t, int r, int b) { return 2; }

WINAPI int gdi32_SelectClipRgn(HANDLE h, HANDLE rgn)
{
    dcstate *st = ST(h);
    if (!st) return 0;
    gobj *o = O_type(rgn, O_REGION);
    if (!o) {
        st->has_clip = 0;
        return 2;
    }
    st->has_clip = 1;
    st->clip = o->u.rgn;
    return r_empty(st->clip) ? 1 : 2;
}

WINAPI int gdi32_ExtSelectClipRgn(HANDLE h, HANDLE rgn, int mode) { return gdi32_SelectClipRgn(h, rgn); }

WINAPI int gdi32_GetClipBox(HANDLE h, RECT *r)
{
    tgt t;
    if (!begin(h, &t)) {
        *r = (RECT){ 0, 0, 0, 0 };
        return 1;
    }
    *r = (RECT){ t.clip.left - t.dx, t.clip.top - t.dy, t.clip.right - t.dx, t.clip.bottom - t.dy };
    end(&t);
    return r_empty(*r) ? 1 : 2;
}

WINAPI HANDLE gdi32_CreateRectRgn(int l, int t, int r, int b)
{
    gobj *o = new_obj(O_REGION);
    if (!o) return NULL;
    o->u.rgn = (RECT){ l, t, r, b };
    return add(o);
}

WINAPI HANDLE gdi32_CreateRectRgnIndirect(const RECT *r) { return gdi32_CreateRectRgn(r->left, r->top, r->right, r->bottom); }

WINAPI BOOL gdi32_SetRectRgn(HANDLE h, int l, int t, int r, int b)
{
    gobj *o = O_type(h, O_REGION);
    if (!o) return FALSE;
    o->u.rgn = (RECT){ l, t, r, b };
    return TRUE;
}

WINAPI int gdi32_CombineRgn(HANDLE dst, HANDLE a, HANDLE b, int mode)
{
    gobj *d = O_type(dst, O_REGION), *x = O_type(a, O_REGION), *y = O_type(b, O_REGION);
    if (!d || !x) return 0;
    RECT r = x->u.rgn;
    switch (mode) {
    case 1: if (y) r = r_and(r, y->u.rgn); break;       /* RGN_AND */
    case 2: if (y) r_add(&r, y->u.rgn); break;          /* RGN_OR (its bounding box) */
    }
    d->u.rgn = r;
    return r_empty(r) ? 1 : 2;
}

WINAPI int gdi32_GetRgnBox(HANDLE h, RECT *r)
{
    gobj *o = O_type(h, O_REGION);
    if (!o) return 0;
    *r = o->u.rgn;
    return r_empty(*r) ? 1 : 2;
}

WINAPI BOOL gdi32_PtInRegion(HANDLE h, int x, int y)
{
    gobj *o = O_type(h, O_REGION);
    return o && x >= o->u.rgn.left && x < o->u.rgn.right && y >= o->u.rgn.top && y < o->u.rgn.bottom;
}

WINAPI BOOL gdi32_FillRgn(HANDLE dc, HANDLE rgn, HANDLE brush)
{
    gobj *o = O_type(rgn, O_REGION);
    return o && gdi_fill_rect(dc, &o->u.rgn, brush);
}

/* ---- text ---- */

static gobj *dc_font(tgt *t)
{
    gobj *f = O(t->st->font);
    if (!f || f->type != O_FONT) f = O(gdi_stock_brush(13) ? stock[13] : NULL);
    return f;
}

/* draw s at (x, y) (picture coordinates, the top of the text) */
static void text_px(tgt *t, int x, int y, const WCHAR *s, int n, const int *dx, uint32_t c, int scale, int bold,
                    int underline, const RECT *clip2)
{
    RECT clip = t->clip;
    if (clip2) clip = r_and(clip, *clip2);
    int x0 = x;
    for (int i = 0; i < n;) {
        uint32_t cp;
        int k = next_cp(s, n, i, &cp);
        int gw;
        const uint8_t *g = glyph(cp, &gw);
        int adv = dx ? dx[i] : gw * scale;
        if (g && cp != ' ') {
            RECT box = r_and((RECT){ x, y, x + gw * scale + bold, y + FONT_H * scale }, clip);
            for (int py = box.top; py < box.bottom; py++) {
                int gy = (py - y) / scale;
                uint32_t bits = gw == 16 ? (uint32_t)g[gy * 2] << 8 | g[gy * 2 + 1] : g[gy];
                uint32_t *row = gs_row(&t->s, py);
                for (int px = box.left; px < box.right; px++) {
                    int gx = (px - x) / scale;
                    int on = gx < gw && (bits >> (gw - 1 - gx) & 1);
                    if (!on && bold && px > x) {
                        int gx2 = (px - 1 - x) / scale;
                        on = gx2 < gw && (bits >> (gw - 1 - gx2) & 1);
                    }
                    if (on) row[px] = c;
                }
            }
            r_add(&t->dirty, box);
        }
        x += adv;
        i += k;
    }
    if (underline) {
        RECT u = r_and((RECT){ x0, y + (FONT_H - 2) * scale, x, y + (FONT_H - 2) * scale + scale }, clip);
        RECT save = t->clip;
        t->clip = u;
        fill_px(t, u, c);
        t->clip = save;
    }
}

static int str_width(const WCHAR *s, int n, const int *dx, int scale)
{
    if (!dx) return gdi_text_width(s, n, scale);
    int w = 0;
    for (int i = 0; i < n; i++) w += dx[i];
    return w;
}

#define TA_UPDATECP 1
#define TA_RIGHT 2
#define TA_CENTER 6
#define TA_BOTTOM 8
#define TA_BASELINE 24

static BOOL text_out(HANDLE h, int x, int y, UINT opts, const RECT *rc, const WCHAR *s, int n, const int *dx)
{
    tgt t;
    dcstate *st = ST(h);
    if (!st) return FALSE;
    if (n < 0) n = (int)wlen(s);
    if (!begin(h, &t)) return TRUE;
    gobj *f = dc_font(&t);
    int scale = f ? f->u.font.scale : 1, bold = f && f->u.font.bold, ul = f && f->u.font.lf.lfUnderline;
    if (st->align & TA_UPDATECP) {
        x = st->cur.x;
        y = st->cur.y;
    }
    int w = str_width(s, n, dx, scale), hgt = FONT_H * scale;
    int px = x + t.dx, py = y + t.dy;
    if ((st->align & TA_CENTER) == TA_CENTER) px -= w / 2;
    else if (st->align & TA_RIGHT) px -= w;
    if ((st->align & TA_BASELINE) == TA_BASELINE) py -= 13 * scale;
    else if (st->align & TA_BOTTOM) py -= hgt;
    RECT clip2, *cp = NULL;
    if (rc) {
        RECT pr = log_rect(&t, rc->left, rc->top, rc->right, rc->bottom);
        if (opts & 2) fill_px(&t, pr, rgb_of(st->bk));          /* ETO_OPAQUE */
        if (opts & 4) {                                         /* ETO_CLIPPED */
            clip2 = pr;
            cp = &clip2;
        }
    }
    if (st->bkmode == 2 && n > 0) {     /* OPAQUE */
        RECT b = (RECT){ px, py, px + w, py + hgt };
        if (cp) b = r_and(b, *cp);
        fill_px(&t, b, rgb_of(st->bk));
    }
    text_px(&t, px, py, s, n, dx, to_target(&t, rgb_of(st->text)), scale, bold, ul, cp);
    end(&t);
    if (st->align & TA_UPDATECP) {
        if ((st->align & TA_CENTER) != TA_CENTER && !(st->align & TA_RIGHT)) st->cur.x += w;
        else if (st->align & TA_RIGHT) st->cur.x -= w;
    }
    return TRUE;
}

WINAPI BOOL gdi32_ExtTextOutW(HANDLE h, int x, int y, UINT opts, const RECT *rc, const WCHAR *s, UINT n, const int *dx)
{
    if (!s) n = 0;
    return text_out(h, x, y, opts, rc, s, (int)n, dx);
}

WINAPI BOOL gdi32_TextOutW(HANDLE h, int x, int y, const WCHAR *s, int n) { return text_out(h, x, y, 0, NULL, s, n, NULL); }

/* "A" text is UTF-8 here (the ANSI code page) */
static WCHAR *a2w(const char *s, int n, int *outn)
{
    if (n < 0) n = s ? (int)strlen(s) : 0;
    size_t len = 0;
    WCHAR *w = u2w(s ? s : "", n, &len);
    *outn = (int)len;
    return w;
}

WINAPI BOOL gdi32_TextOutA(HANDLE h, int x, int y, const char *s, int n)
{
    int wn;
    WCHAR *w = a2w(s, n, &wn);
    BOOL r = text_out(h, x, y, 0, NULL, w, wn, NULL);
    free(w);
    return r;
}

WINAPI BOOL gdi32_ExtTextOutA(HANDLE h, int x, int y, UINT opts, const RECT *rc, const char *s, UINT n, const int *dx)
{
    int wn;
    WCHAR *w = a2w(s, s ? (int)n : 0, &wn);
    /* per-byte advances don't line up with UTF-16 units once text isn't ASCII */
    BOOL r = text_out(h, x, y, opts, rc, w, wn, wn == (int)n ? dx : NULL);
    free(w);
    return r;
}

static int dc_scale(HANDLE h)
{
    dcstate *st = ST(h);
    gobj *f = st ? O(st->font) : NULL;
    return f && f->type == O_FONT ? f->u.font.scale : 1;
}

WINAPI BOOL gdi32_GetTextExtentPoint32W(HANDLE h, const WCHAR *s, int n, SIZE *sz)
{
    int scale = dc_scale(h);
    sz->cx = gdi_text_width(s, n, scale);
    sz->cy = FONT_H * scale;
    return TRUE;
}

WINAPI BOOL gdi32_GetTextExtentPointW(HANDLE h, const WCHAR *s, int n, SIZE *sz) { return gdi32_GetTextExtentPoint32W(h, s, n, sz); }

WINAPI BOOL gdi32_GetTextExtentPoint32A(HANDLE h, const char *s, int n, SIZE *sz)
{
    int wn;
    WCHAR *w = a2w(s, n, &wn);
    BOOL r = gdi32_GetTextExtentPoint32W(h, w, wn, sz);
    free(w);
    return r;
}

WINAPI BOOL gdi32_GetTextExtentPointA(HANDLE h, const char *s, int n, SIZE *sz) { return gdi32_GetTextExtentPoint32A(h, s, n, sz); }

WINAPI BOOL gdi32_GetTextExtentExPointW(HANDLE h, const WCHAR *s, int n, int max, int *fit, int *dx, SIZE *sz)
{
    int scale = dc_scale(h), w = 0, k = 0;
    for (int i = 0; i < n; i++) {
        int gw;
        glyph(s[i], &gw);
        w += gw * scale;
        if (dx) dx[i] = w;
        if (w <= max) k = i + 1;
    }
    if (fit) *fit = k;
    sz->cx = w;
    sz->cy = FONT_H * scale;
    return TRUE;
}

WINAPI BOOL gdi32_GetCharWidth32W(HANDLE h, UINT first, UINT last, int *out)
{
    int scale = dc_scale(h);
    for (UINT c = first; c <= last; c++) {
        int gw;
        glyph(c, &gw);
        *out++ = gw * scale;
    }
    return TRUE;
}

WINAPI BOOL gdi32_GetCharWidthW(HANDLE h, UINT first, UINT last, int *out) { return gdi32_GetCharWidth32W(h, first, last, out); }

typedef struct {
    LONG tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading, tmAveCharWidth, tmMaxCharWidth,
        tmWeight, tmOverhang, tmDigitizedAspectX, tmDigitizedAspectY;
    WCHAR tmFirstChar, tmLastChar, tmDefaultChar, tmBreakChar;
    BYTE tmItalic, tmUnderlined, tmStruckOut, tmPitchAndFamily, tmCharSet;
} TEXTMETRICW;

typedef struct {
    LONG tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading, tmAveCharWidth, tmMaxCharWidth,
        tmWeight, tmOverhang, tmDigitizedAspectX, tmDigitizedAspectY;
    BYTE tmFirstChar, tmLastChar, tmDefaultChar, tmBreakChar;
    BYTE tmItalic, tmUnderlined, tmStruckOut, tmPitchAndFamily, tmCharSet;
} TEXTMETRICA;

static void metrics(HANDLE h, TEXTMETRICW *tm)
{
    dcstate *st = ST(h);
    gobj *f = st ? O(st->font) : NULL;
    int s = f && f->type == O_FONT ? f->u.font.scale : 1;
    int bold = f && f->type == O_FONT && f->u.font.bold;
    memset(tm, 0, sizeof *tm);
    tm->tmHeight = FONT_H * s;
    tm->tmAscent = 13 * s;
    tm->tmDescent = 3 * s;
    tm->tmAveCharWidth = 8 * s;
    tm->tmMaxCharWidth = 16 * s;
    tm->tmWeight = bold ? 700 : 400;
    tm->tmDigitizedAspectX = tm->tmDigitizedAspectY = 96;
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xfffd;
    tm->tmDefaultChar = 0xfffd;
    tm->tmBreakChar = 0x20;
    tm->tmPitchAndFamily = 0x30;        /* FF_MODERN, fixed pitch (the bit clear) */
    tm->tmCharSet = 129;                /* HANGUL_CHARSET */
}

WINAPI BOOL gdi32_GetTextMetricsW(HANDLE h, TEXTMETRICW *tm)
{
    metrics(h, tm);
    return TRUE;
}

WINAPI BOOL gdi32_GetTextMetricsA(HANDLE h, TEXTMETRICA *tm)
{
    TEXTMETRICW w;
    metrics(h, &w);
    memcpy(tm, &w, offsetof(TEXTMETRICA, tmFirstChar));
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xff;
    tm->tmDefaultChar = '?';
    tm->tmBreakChar = ' ';
    tm->tmItalic = w.tmItalic;
    tm->tmUnderlined = w.tmUnderlined;
    tm->tmStruckOut = w.tmStruckOut;
    tm->tmPitchAndFamily = w.tmPitchAndFamily;
    tm->tmCharSet = w.tmCharSet;
    return TRUE;
}

WINAPI int gdi32_GetTextFaceW(HANDLE h, int n, WCHAR *out)
{
    static const char name[] = "Ditto";
    int k = (int)sizeof name - 1;
    if (!out) return k + 1;
    if (k > n - 1) k = n - 1;
    for (int i = 0; i < k; i++) out[i] = (WCHAR)name[i];
    if (n > 0) out[k] = 0;
    return k;
}

WINAPI int gdi32_GetTextCharacterExtra(HANDLE h) { return 0; }
WINAPI int gdi32_SetTextCharacterExtra(HANDLE h, int n) { return 0; }

typedef int(WINAPI *FONTENUMPROCW)(const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM);

WINAPI int gdi32_EnumFontFamiliesExW(HANDLE dc, LOGFONTW *lf, FONTENUMPROCW fn, LPARAM lp, DWORD flags)
{
    /* one font: Ditto's */
    LOGFONTW f = { 16, 8, 0, 0, 400, 0, 0, 0, 129, 0, 0, 0, 0x31, { 'D', 'i', 't', 't', 'o', 0 } };
    TEXTMETRICW tm;
    metrics(NULL, &tm);
    return fn(&f, &tm, 4, lp);          /* RASTER_FONTTYPE */
}

/* ---- DrawText (user32) ---- */

#define DT_CENTER 0x1
#define DT_RIGHT 0x2
#define DT_VCENTER 0x4
#define DT_BOTTOM 0x8
#define DT_WORDBREAK 0x10
#define DT_SINGLELINE 0x20
#define DT_EXPANDTABS 0x40
#define DT_NOCLIP 0x100
#define DT_CALCRECT 0x400
#define DT_NOPREFIX 0x800

/* the lines of s as they will be drawn: [start, end) pairs */
static int layout(const WCHAR *s, int n, UINT fmt, int width, int scale, int *starts, int *ends, int max)
{
    int k = 0, i = 0;
    while (i <= n && k < max) {
        int e = i;
        while (e < n && (fmt & DT_SINGLELINE || (s[e] != '\n' && s[e] != '\r'))) e++;
        /* wrap [i, e) at spaces to fit */
        int a = i;
        while (k < max) {
            int b = e;
            if ((fmt & DT_WORDBREAK) && !(fmt & DT_SINGLELINE) && gdi_text_width(s + a, b - a, scale) > width) {
                int fit = a, w = 0;
                int last_space = -1;
                for (int j = a; j < e; j++) {
                    int gw;
                    glyph(s[j], &gw);
                    if (w + gw * scale > width && j > a) break;
                    w += gw * scale;
                    fit = j + 1;
                    if (s[j] == ' ') last_space = j;
                }
                b = last_space > a ? last_space : fit;
            }
            starts[k] = a;
            ends[k] = b;
            k++;
            if (b >= e) break;
            a = b;
            while (a < e && s[a] == ' ') a++;
            if (a >= e) break;
        }
        if (e >= n) break;
        i = e + 1;
        if (s[e] == '\r' && i < n && s[i] == '\n') i++;
    }
    return k;
}

static int w32_draw_text(HANDLE h, const WCHAR *src, int n, RECT *rc, UINT fmt)
{
    if (n < 0) n = (int)wlen(src);
    /* '&' marks a mnemonic: drop it ("&&" is one '&') */
    WCHAR *s = malloc(((size_t)n + 1) * 2);
    if (!s) return 0;
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (!(fmt & DT_NOPREFIX) && src[i] == '&') {
            if (i + 1 < n && src[i + 1] == '&') s[m++] = '&', i++;
            continue;
        }
        s[m++] = src[i] == '\t' ? ' ' : src[i];
    }
    int scale = dc_scale(h), lh = FONT_H * scale;
    int starts[256], ends[256];
    int width = rc->right - rc->left;
    int k = layout(s, m, fmt, width, scale, starts, ends, 256);
    int total = k * lh;
    if (fmt & DT_CALCRECT) {
        int w = 0;
        for (int i = 0; i < k; i++) {
            int lw = gdi_text_width(s + starts[i], ends[i] - starts[i], scale);
            if (lw > w) w = lw;
        }
        if (!(fmt & DT_WORDBREAK) || w < width) rc->right = rc->left + w;
        rc->bottom = rc->top + total;
        free(s);
        return total;
    }
    int y = rc->top;
    if (fmt & DT_SINGLELINE) {
        if (fmt & DT_VCENTER) y = rc->top + (rc->bottom - rc->top - lh) / 2;
        else if (fmt & DT_BOTTOM) y = rc->bottom - lh;
    }
    dcstate *st = ST(h);
    UINT align = st ? st->align : 0;
    if (st) st->align = 0;
    for (int i = 0; i < k; i++, y += lh) {
        int len = ends[i] - starts[i];
        int lw = gdi_text_width(s + starts[i], len, scale);
        int x = rc->left;
        if (fmt & DT_CENTER) x = rc->left + (width - lw) / 2;
        else if (fmt & DT_RIGHT) x = rc->right - lw;
        text_out(h, x, y, (fmt & DT_NOCLIP) ? 0 : 4, (fmt & DT_NOCLIP) ? NULL : rc, s + starts[i], len, NULL);
    }
    if (st) st->align = align;
    free(s);
    return total;
}

WINAPI int user32_DrawTextW(HANDLE h, const WCHAR *s, int n, RECT *rc, UINT fmt) { return w32_draw_text(h, s, n, rc, fmt); }

WINAPI int user32_DrawTextExW(HANDLE h, WCHAR *s, int n, RECT *rc, UINT fmt, void *params) { return w32_draw_text(h, s, n, rc, fmt); }

WINAPI int user32_DrawTextA(HANDLE h, const char *s, int n, RECT *rc, UINT fmt)
{
    int wn;
    WCHAR *w = a2w(s, n, &wn);
    int r = w32_draw_text(h, w, wn, rc, fmt);
    free(w);
    return r;
}

/* ---- the device ---- */

WINAPI int gdi32_GetDeviceCaps(HANDLE h, int i)
{
    int sw, sh;
    gui_screen_size(&sw, &sh);
    switch (i) {
    case 0: return 0x300;               /* DRIVERVERSION */
    case 2: return 1;                   /* TECHNOLOGY: DT_RASDISPLAY */
    case 4: return sw * 254 / 960;      /* HORZSIZE, mm at 96 dpi */
    case 6: return sh * 254 / 960;
    case 8: return sw;                  /* HORZRES */
    case 10: return sh;                 /* VERTRES */
    case 12: return 32;                 /* BITSPIXEL */
    case 14: return 1;                  /* PLANES */
    case 24: return -1;                 /* NUMCOLORS */
    case 38: return 0x7e99;             /* RASTERCAPS: BITBLT, STRETCHBLT, DIBTODEV, ... */
    case 88: case 90: return 96;        /* LOGPIXELSX, LOGPIXELSY */
    case 104: return 0;                 /* SIZEPALETTE */
    case 116: return 60;                /* VREFRESH */
    case 117: return sh;                /* DESKTOPVERTRES */
    case 118: return sw;                /* DESKTOPHORZRES */
    case 119: return 0;                 /* BLTALIGNMENT */
    case 122: return 0;                 /* SHADEBLENDCAPS */
    }
    return 0;
}

/* OpenGL's pixel formats: there is one, drawn by gl.c (opengl32) */
typedef struct {
    WORD nSize, nVersion;
    DWORD dwFlags;
    BYTE iPixelType, cColorBits, cRedBits, cRedShift, cGreenBits, cGreenShift, cBlueBits, cBlueShift, cAlphaBits,
        cAlphaShift, cAccumBits, cAccumRedBits, cAccumGreenBits, cAccumBlueBits, cAccumAlphaBits, cDepthBits,
        cStencilBits, cAuxBuffers, iLayerType, bReserved;
    DWORD dwLayerMask, dwVisibleMask, dwDamageMask;
} PIXELFORMATDESCRIPTOR;

WINAPI int gdi32_ChoosePixelFormat(HANDLE dc, const void *pfd) { return pfd ? 1 : 0; }
WINAPI BOOL gdi32_SetPixelFormat(HANDLE dc, int fmt, const void *pfd) { return fmt == 1; }
WINAPI int gdi32_GetPixelFormat(HANDLE dc) { return O_type(dc, O_DC) ? 1 : 0; }

WINAPI int gdi32_DescribePixelFormat(HANDLE dc, int fmt, UINT n, void *out)
{
    if (out && fmt == 1 && n >= sizeof(PIXELFORMATDESCRIPTOR)) {
        /* 32-bit colour (8 bits of alpha), 24 bits of depth, double
         * buffered, 8 bits of stencil, 64 bits of accumulation, drawn
         * into a window */
        PIXELFORMATDESCRIPTOR p = { .nSize = sizeof p, .nVersion = 1, .dwFlags = 0x4 | 0x20 | 0x1, .cColorBits = 32,
                                    .cRedBits = 8, .cRedShift = 16, .cGreenBits = 8, .cGreenShift = 8,
                                    .cBlueBits = 8, .cAlphaBits = 8, .cAlphaShift = 24, .cDepthBits = 24,
                                    .cStencilBits = 8, .cAccumBits = 64, .cAccumRedBits = 16,
                                    .cAccumGreenBits = 16, .cAccumBlueBits = 16, .cAccumAlphaBits = 16 };
        memcpy(out, &p, sizeof p);
    }
    return 1;                           /* how many there are */
}

WINAPI BOOL gdi32_SwapBuffers(HANDLE dc) { return gl_swap(dc); }

HANDLE gdi_dc_window(HANDLE dc)
{
    gui_lock();
    gobj *o = O_type(dc, O_DC);
    HANDLE w = o && o->u.dc.window ? o->u.dc.hwnd : NULL;
    gui_unlock();
    return w;
}

WINAPI HANDLE user32_WindowFromDC(HANDLE dc) { return gdi_dc_window(dc); }

const uint8_t *gdi_glyph(uint32_t cp, int *w) { return glyph(cp, w); }

/* ---- what GDI doesn't do here, answered the Windows way ----
 * No colour profiles, no world transforms (GM_COMPATIBLE), no paths, no
 * outline (TrueType) fonts, no printers. */

#define GDI_ERROR 0xFFFFFFFFu
#define SP_ERROR (-1)

WINAPI BOOL gdi32_GetICMProfileW(HANDLE dc, DWORD *size, WCHAR *buf)
{
    set_error(ERROR_FILE_NOT_FOUND);        /* no profile is set for the screen */
    return FALSE;
}

WINAPI BOOL gdi32_GetICMProfileA(HANDLE dc, DWORD *size, char *buf)
{
    set_error(ERROR_FILE_NOT_FOUND);
    return FALSE;
}

WINAPI int gdi32_SetICMMode(HANDLE dc, int mode) { return 1; }      /* ICM_OFF stays off */

WINAPI int gdi32_GetGraphicsMode(HANDLE dc) { return 1; }           /* GM_COMPATIBLE */

typedef struct {
    float m11, m12, m21, m22, dx, dy;
} XFORM;

WINAPI BOOL gdi32_GetWorldTransform(HANDLE dc, XFORM *x)
{
    *x = (XFORM){1, 0, 0, 1, 0, 0};
    return TRUE;
}

/* GM_COMPATIBLE DCs take no world transform */
WINAPI BOOL gdi32_SetWorldTransform(HANDLE dc, const XFORM *x) { return FALSE; }
WINAPI BOOL gdi32_ModifyWorldTransform(HANDLE dc, const XFORM *x, DWORD mode) { return mode == 1; }  /* MWT_IDENTITY */

/* paths */
WINAPI BOOL gdi32_BeginPath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_EndPath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_AbortPath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_CloseFigure(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_FillPath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_StrokePath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_StrokeAndFillPath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_WidenPath(HANDLE dc) { return FALSE; }
WINAPI BOOL gdi32_SelectClipPath(HANDLE dc, int mode) { return FALSE; }
WINAPI BOOL gdi32_SetMiterLimit(HANDLE dc, float limit, float *old)
{
    if (old) *old = 10.0f;
    return TRUE;
}
WINAPI BOOL gdi32_PolyBezierTo(HANDLE dc, const POINT *p, DWORD n) { return FALSE; }
WINAPI BOOL gdi32_PolyDraw(HANDLE dc, const POINT *p, const BYTE *types, int n) { return FALSE; }

/* Ditto's bitmap font has no outlines and no font file to read */
WINAPI DWORD gdi32_GetFontData(HANDLE dc, DWORD table, DWORD off, void *buf, DWORD n) { return GDI_ERROR; }
WINAPI DWORD gdi32_GetFontUnicodeRanges(HANDLE dc, void *gs) { return 0; }
WINAPI UINT gdi32_GetOutlineTextMetricsW(HANDLE dc, UINT n, void *otm) { return 0; }
WINAPI UINT gdi32_GetOutlineTextMetricsA(HANDLE dc, UINT n, void *otm) { return 0; }
WINAPI DWORD gdi32_GetGlyphOutlineW(HANDLE dc, UINT c, UINT fmt, void *gm, DWORD n, void *buf, const void *mat)
{
    return GDI_ERROR;
}

/* a glyph is its character's code point here */
WINAPI DWORD gdi32_GetGlyphIndicesW(HANDLE dc, const WCHAR *s, int n, WORD *out, DWORD flags)
{
    for (int i = 0; i < n; i++) out[i] = s[i];
    return (DWORD)n;
}

WINAPI BOOL gdi32_GetCharWidth32A(HANDLE dc, UINT first, UINT last, int *w)
{
    return gdi32_GetCharWidth32W(dc, first, last, w);
}

/* regions: the rectangle ones gdi32 keeps */
WINAPI int gdi32_OffsetRgn(HANDLE h, int dx, int dy)
{
    gobj *o = O_type(h, O_REGION);
    if (!o) return 0;
    o->u.rgn.left += dx;
    o->u.rgn.right += dx;
    o->u.rgn.top += dy;
    o->u.rgn.bottom += dy;
    return r_empty(o->u.rgn) ? 1 : 2;     /* NULLREGION, SIMPLEREGION */
}

/* RGNDATA: a header and the rectangles */
WINAPI DWORD gdi32_GetRegionData(HANDLE h, DWORD n, void *buf)
{
    gobj *o = O_type(h, O_REGION);
    if (!o) return 0;
    int empty = r_empty(o->u.rgn);
    DWORD need = 32 + (empty ? 0 : 16);
    if (!buf) return need;
    if (n < need) return 0;
    uint8_t *p = buf;
    memset(p, 0, need);
    DWORD hdr = 32, type = 1, count = empty ? 0 : 1, size = empty ? 0 : 16;     /* RDH_RECTANGLES */
    memcpy(p, &hdr, 4);
    memcpy(p + 4, &type, 4);
    memcpy(p + 8, &count, 4);
    memcpy(p + 12, &size, 4);
    memcpy(p + 16, &o->u.rgn, 16);
    if (!empty) memcpy(p + 32, &o->u.rgn, 16);
    return need;
}

/* a region from rectangles: here the box around them */
WINAPI HANDLE gdi32_ExtCreateRegion(const void *xf, DWORD n, const void *data)
{
    const uint8_t *p = data;
    if (!p || n < 32) return NULL;
    DWORD count;
    memcpy(&count, p + 8, 4);
    RECT box = {0, 0, 0, 0};
    for (DWORD i = 0; i < count && 32 + 16 * (i + 1) <= n; i++) {
        RECT r;
        memcpy(&r, p + 32 + 16 * i, 16);
        if (r_empty(box)) box = r;
        else {
            if (r.left < box.left) box.left = r.left;
            if (r.top < box.top) box.top = r.top;
            if (r.right > box.right) box.right = r.right;
            if (r.bottom > box.bottom) box.bottom = r.bottom;
        }
    }
    return gdi32_CreateRectRgn(box.left, box.top, box.right, box.bottom);
}

/* GetClipRgn: 0 when the DC has no clipping region of its own */
WINAPI int gdi32_GetClipRgn(HANDLE dc, HANDLE rgn) { return 0; }

/* GetRandomRgn(SYSRGN): the DC's visible area, its clip box */
WINAPI int gdi32_GetRandomRgn(HANDLE dc, HANDLE rgn, int which)
{
    RECT r;
    if (gdi32_GetClipBox(dc, &r) == 0) return -1;
    return gdi32_SetRectRgn(rgn, r.left, r.top, r.right, r.bottom) ? 1 : -1;
}

/* an information context is a DC that is only asked questions */
WINAPI HANDLE gdi32_CreateICW(const WCHAR *driver, const WCHAR *dev, const WCHAR *port, const void *dm)
{
    return gdi32_CreateDCW(driver, dev, port, dm);
}

WINAPI HANDLE gdi32_CreateICA(const char *driver, const char *dev, const char *port, const void *dm)
{
    return gdi32_CreateDCA(driver, dev, port, dm);
}

/* escapes to the driver: none is supported */
WINAPI int gdi32_ExtEscape(HANDLE dc, int code, int nin, const char *in, int nout, char *out) { return 0; }
WINAPI int gdi32_Escape(HANDLE dc, int code, int nin, const char *in, void *out) { return 0; }

/* printing: there are no printers */
WINAPI int gdi32_StartDocW(HANDLE dc, const void *di) { return SP_ERROR; }
WINAPI int gdi32_StartDocA(HANDLE dc, const void *di) { return SP_ERROR; }
WINAPI int gdi32_EndDoc(HANDLE dc) { return SP_ERROR; }
WINAPI int gdi32_AbortDoc(HANDLE dc) { return SP_ERROR; }
WINAPI int gdi32_StartPage(HANDLE dc) { return SP_ERROR; }
WINAPI int gdi32_EndPage(HANDLE dc) { return SP_ERROR; }
