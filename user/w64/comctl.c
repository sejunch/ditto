/*
 * comctl.c: common controls (comctl32) that winrun draws itself: the list
 * view (report and list views: columns, items with sub-items, selection,
 * LVN_ITEMCHANGED), the tree view (items under items, expanding,
 * selection, TVN_SELCHANGED), the status bar, the tab control, the track
 * bar and the up-down control, image lists that count their images, and
 * a plain window for the other classes, so that a program that makes one
 * still runs.
 *
 * Like controls.c they use only what a program could call itself, and
 * tell the parent what happened with WM_NOTIFY.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>

#include "gui.h"

#define WM_CREATE 0x0001
#define WM_SIZE 0x0005
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_SETREDRAW 0x000B
#define WM_SETTEXT 0x000C
#define WM_PAINT 0x000F
#define WM_ERASEBKGND 0x0014
#define WM_SETFONT 0x0030
#define WM_GETFONT 0x0031
#define WM_NOTIFY 0x004E
#define WM_NCDESTROY 0x0082
#define WM_GETDLGCODE 0x0087
#define WM_KEYDOWN 0x0100
#define WM_HSCROLL 0x0114
#define WM_VSCROLL 0x0115
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_RBUTTONDOWN 0x0204
#define WM_MOUSEWHEEL 0x020A

#define GWL_STYLE (-16)
#define GWL_ID (-12)
#define CS_DBLCLKS 0x0008
#define WS_DISABLED 0x08000000u

#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D

#define COLOR_WINDOW 5
#define COLOR_WINDOWTEXT 8
#define COLOR_HIGHLIGHT 13
#define COLOR_HIGHLIGHTTEXT 14
#define COLOR_BTNFACE 15
#define COLOR_BTNSHADOW 16
#define COLOR_GRAYTEXT 17

#define NM_CLICK (-2)
#define NM_DBLCLK (-3)
#define NM_RCLICK (-5)
#define NM_SETFOCUS (-7)
#define NM_KILLFOCUS (-8)

extern WINAPI HANDLE user32_BeginPaint(HANDLE, PAINTSTRUCT *);
extern WINAPI BOOL user32_EndPaint(HANDLE, const PAINTSTRUCT *);
extern WINAPI HANDLE user32_GetDC(HANDLE);
extern WINAPI int user32_ReleaseDC(HANDLE, HANDLE);
extern WINAPI LRESULT user32_DefWindowProcW(HANDLE, UINT, WPARAM, LPARAM);
extern WINAPI LRESULT user32_SendMessageW(HANDLE, UINT, WPARAM, LPARAM);
extern WINAPI BOOL user32_InvalidateRect(HANDLE, const RECT *, BOOL);
extern WINAPI HANDLE user32_GetParent(HANDLE);
extern WINAPI LONG user32_GetWindowLongW(HANDLE, int);
extern WINAPI BOOL user32_GetClientRect(HANDLE, RECT *);
extern WINAPI HANDLE user32_SetFocus(HANDLE);
extern WINAPI HANDLE user32_GetFocus(void);
extern WINAPI short user32_GetKeyState(int);
extern WINAPI DWORD user32_GetSysColor(int);
extern WINAPI HANDLE user32_GetSysColorBrush(int);
extern WINAPI BOOL user32_MoveWindow(HANDLE, int, int, int, int, BOOL);
extern WINAPI BOOL user32_DrawFocusRect(HANDLE, const RECT *);
extern WINAPI int user32_FillRect(HANDLE, const RECT *, HANDLE);
extern WINAPI int user32_DrawTextW(HANDLE, const WCHAR *, int, RECT *, UINT);
extern WINAPI HANDLE gdi32_SelectObject(HANDLE, HANDLE);
extern WINAPI HANDLE gdi32_GetStockObject(int);
extern WINAPI COLORREF gdi32_SetTextColor(HANDLE, COLORREF);
extern WINAPI int gdi32_SetBkMode(HANDLE, int);
extern WINAPI BOOL gdi32_GetTextMetricsW(HANDLE, void *);
extern WINAPI HANDLE gdi32_CreateSolidBrush(COLORREF);
extern WINAPI BOOL gdi32_DeleteObject(HANDLE);

/* ---- shared ---- */

static void *state_of(HANDLE hwnd)
{
    void **p = gui_ctl(hwnd);
    return p ? *p : NULL;
}

static void set_state(HANDLE hwnd, void *s)
{
    void **p = gui_ctl(hwnd);
    if (p) *p = s;
}

static DWORD style_of(HANDLE hwnd) { return (DWORD)user32_GetWindowLongW(hwnd, GWL_STYLE); }

static HANDLE font_or_default(HANDLE f) { return f ? f : gdi32_GetStockObject(17 /* DEFAULT_GUI_FONT */); }

static int line_height(HANDLE font)
{
    HANDLE dc = user32_GetDC(NULL);
    LONG tm[16] = {0};
    HANDLE old = gdi32_SelectObject(dc, font_or_default(font));
    gdi32_GetTextMetricsW(dc, tm);
    gdi32_SelectObject(dc, old);
    user32_ReleaseDC(NULL, dc);
    return tm[0] > 0 ? (int)tm[0] : 16;
}

static void fill(HANDLE dc, int l, int t, int r, int b, COLORREF c)
{
    HANDLE br = gdi32_CreateSolidBrush(c);
    RECT rc = {l, t, r, b};
    user32_FillRect(dc, &rc, br);
    gdi32_DeleteObject(br);
}

static void text_in(HANDLE dc, const WCHAR *s, RECT r, UINT fmt)
{
    if (s && s[0]) user32_DrawTextW(dc, s, -1, &r, fmt | 0x20 | 0x04 | 0x8000);  /* SINGLELINE VCENTER END_ELLIPSIS */
}

static size_t wn(const WCHAR *s) { return s ? wlen(s) : 0; }

static WCHAR *wdup(const WCHAR *s)
{
    size_t n = wn(s);
    WCHAR *d = malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    if (n) memcpy(d, s, n * sizeof *d);
    d[n] = 0;
    return d;
}

/* copy s out to a caller's buffer of cap characters */
static int wout(WCHAR *out, int cap, const WCHAR *s)
{
    if (!out || cap <= 0) return 0;
    int n = (int)wn(s);
    if (n > cap - 1) n = cap - 1;
    if (n) memcpy(out, s, (size_t)n * sizeof *out);
    out[n] = 0;
    return n;
}

static int wcmpi(const WCHAR *a, const WCHAR *b)
{
    for (;; a++, b++) {
        WCHAR x = *a >= 'A' && *a <= 'Z' ? (WCHAR)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (WCHAR)(*b + 32) : *b;
        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
    }
}

struct nmhdr {
    HANDLE from;
    ULONG_PTR id;
    UINT code;
};

/* WM_NOTIFY: hdr starts the structure, which the parent gets */
static LRESULT notify_parent(HANDLE hwnd, void *hdr, int code)
{
    struct nmhdr *h = hdr;
    h->from = hwnd;
    h->id = (ULONG_PTR)(UINT)user32_GetWindowLongW(hwnd, GWL_ID);
    h->code = (UINT)code;
    HANDLE parent = user32_GetParent(hwnd);
    return parent ? user32_SendMessageW(parent, WM_NOTIFY, h->id, (LPARAM)(uintptr_t)h) : 0;
}

static void simple_notify(HANDLE hwnd, int code)
{
    struct nmhdr h;
    notify_parent(hwnd, &h, code);
}

/* ---- the list view ---- */

#define LVS_REPORT 0x0001
#define LVS_LIST 0x0003
#define LVS_TYPEMASK 0x0003
#define LVS_SINGLESEL 0x0004
#define LVS_SHOWSELALWAYS 0x0008
#define LVS_NOCOLUMNHEADER 0x4000

#define LVS_EX_GRIDLINES 0x0001
#define LVS_EX_CHECKBOXES 0x0004
#define LVS_EX_FULLROWSELECT 0x0020

#define LVIF_TEXT 0x0001
#define LVIF_IMAGE 0x0002
#define LVIF_PARAM 0x0004
#define LVIF_STATE 0x0008
#define LVCF_FMT 0x0001
#define LVCF_WIDTH 0x0002
#define LVCF_TEXT 0x0004
#define LVCF_SUBITEM 0x0008
#define LVIS_FOCUSED 0x0001
#define LVIS_SELECTED 0x0002
#define LVNI_FOCUSED 0x0001
#define LVNI_SELECTED 0x0002

#define LVM_SETBKCOLOR 0x1001
#define LVM_SETIMAGELIST 0x1003
#define LVM_GETITEMCOUNT 0x1004
#define LVM_DELETEITEM 0x1008
#define LVM_DELETEALLITEMS 0x1009
#define LVM_GETNEXTITEM 0x100C
#define LVM_GETITEMRECT 0x100E
#define LVM_HITTEST 0x1012
#define LVM_ENSUREVISIBLE 0x1013
#define LVM_DELETECOLUMN 0x101C
#define LVM_GETCOLUMNWIDTH 0x101D
#define LVM_SETCOLUMNWIDTH 0x101E
#define LVM_GETHEADER 0x101F
#define LVM_SETTEXTCOLOR 0x1024
#define LVM_SETTEXTBKCOLOR 0x1026
#define LVM_GETTOPINDEX 0x1027
#define LVM_GETCOUNTPERPAGE 0x1028
#define LVM_SETITEMSTATE 0x102B
#define LVM_GETITEMSTATE 0x102C
#define LVM_SETITEMCOUNT 0x102F
#define LVM_SORTITEMS 0x1030
#define LVM_GETSELECTEDCOUNT 0x1032
#define LVM_SETEXTENDEDLISTVIEWSTYLE 0x1036
#define LVM_GETEXTENDEDLISTVIEWSTYLE 0x1037
#define LVM_GETITEMW 0x104B
#define LVM_SETITEMW 0x104C
#define LVM_INSERTITEMW 0x104D
#define LVM_FINDITEMW 0x1053
#define LVM_GETCOLUMNW 0x105F
#define LVM_SETCOLUMNW 0x1060
#define LVM_INSERTCOLUMNW 0x1061
#define LVM_GETITEMTEXTW 0x1073
#define LVM_SETITEMTEXTW 0x1074
#define LVM_SETVIEW 0x108E
#define LVM_GETVIEW 0x108F

#define LVN_ITEMCHANGED (-101)
#define LVN_COLUMNCLICK (-108)
#define LVN_ITEMACTIVATE (-114)
#define LVN_KEYDOWN (-155)
#define LVN_DELETEITEM (-103)

struct lvitem_w {               /* LVITEMW */
    UINT mask;
    int item, sub;
    UINT state, mask_state;
    WCHAR *text;
    int cap, image;
    LPARAM param;
    int indent;
};

struct lvcolumn_w {             /* LVCOLUMNW */
    UINT mask;
    int fmt, cx;
    WCHAR *text;
    int cap, sub;
};

struct lv_item {
    WCHAR **texts;              /* one per column (sub-item), [0] the item's */
    int ntexts;
    LPARAM param;
    UINT state;
    int image;
};

struct lv_col {
    WCHAR *text;
    int cx, fmt;
};

struct listview {
    struct lv_item *it;
    int n, cap;
    struct lv_col *col;
    int ncol;
    int top, ih, hh;            /* the first row shown; a row's and the header's height */
    DWORD ex;
    HANDLE font;
    int focus, redraw;
    COLORREF bk, text_color;
};

static int lv_view(HANDLE hwnd) { return (int)(style_of(hwnd) & LVS_TYPEMASK); }

static int lv_header(HANDLE hwnd, struct listview *v)
{
    return lv_view(hwnd) == LVS_REPORT && !(style_of(hwnd) & LVS_NOCOLUMNHEADER) ? v->hh : 0;
}

static void lv_redraw(HANDLE hwnd, struct listview *v)
{
    if (v->redraw) user32_InvalidateRect(hwnd, NULL, TRUE);
}

static int lv_rows(HANDLE hwnd, struct listview *v)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int r = ((int)rc.bottom - lv_header(hwnd, v)) / v->ih;
    return r > 0 ? r : 1;
}

static void lv_show(HANDLE hwnd, struct listview *v, int i)
{
    int rows = lv_rows(hwnd, v);
    if (i < v->top) v->top = i;
    if (i >= v->top + rows) v->top = i - rows + 1;
    if (v->top < 0) v->top = 0;
}

static const WCHAR *lv_text(struct listview *v, int i, int sub)
{
    if (i < 0 || i >= v->n || sub < 0 || sub >= v->it[i].ntexts) return NULL;
    return v->it[i].texts[sub];
}

static void lv_set_text(struct listview *v, int i, int sub, const WCHAR *s)
{
    struct lv_item *it = &v->it[i];
    if (sub >= it->ntexts) {
        WCHAR **t = realloc(it->texts, (size_t)(sub + 1) * sizeof *t);
        if (!t) return;
        for (int k = it->ntexts; k <= sub; k++) t[k] = NULL;
        it->texts = t;
        it->ntexts = sub + 1;
    }
    free(it->texts[sub]);
    /* LPSTR_TEXTCALLBACKW ((WCHAR *)-1): the parent would say; kept empty */
    it->texts[sub] = (uintptr_t)s == (uintptr_t)-1 ? NULL : wdup(s);
}

/* an item's state changes: LVN_ITEMCHANGED */
static void lv_state(HANDLE hwnd, struct listview *v, int i, UINT state, UINT mask)
{
    if (i < 0 || i >= v->n) return;
    UINT old = v->it[i].state, now = (old & ~mask) | (state & mask);
    if (old == now) return;
    v->it[i].state = now;
    struct {
        struct nmhdr h;
        int item, sub;
        UINT nstate, ostate, changed;
        POINT pt;
        LPARAM param;
    } nm = {{0}, i, 0, now, old, LVIF_STATE, {0, 0}, v->it[i].param};
    notify_parent(hwnd, &nm, LVN_ITEMCHANGED);
    lv_redraw(hwnd, v);
}

static void lv_select_only(HANDLE hwnd, struct listview *v, int i)
{
    for (int k = 0; k < v->n; k++)
        if (k != i && (v->it[k].state & (LVIS_SELECTED | LVIS_FOCUSED)))
            lv_state(hwnd, v, k, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (i >= 0) {
        lv_state(hwnd, v, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        lv_show(hwnd, v, i);
    }
}

static int lv_focused(struct listview *v)
{
    for (int k = 0; k < v->n; k++)
        if (v->it[k].state & LVIS_FOCUSED) return k;
    return -1;
}

static int lv_at(HANDLE hwnd, struct listview *v, int x, int y)
{
    (void)x;
    int hy = lv_header(hwnd, v);
    if (y < hy) return -1;
    int i = v->top + (y - hy) / v->ih;
    return i < v->n ? i : -1;
}

static int lv_insert(HANDLE hwnd, struct listview *v, const struct lvitem_w *li)
{
    if (v->n == v->cap) {
        int cap = v->cap ? v->cap * 2 : 16;
        struct lv_item *it = realloc(v->it, (size_t)cap * sizeof *it);
        if (!it) return -1;
        v->it = it;
        v->cap = cap;
    }
    int at = li->item < 0 || li->item > v->n ? v->n : li->item;
    DWORD st = style_of(hwnd);
    if (st & 0x0030) {                  /* LVS_SORTASCENDING, LVS_SORTDESCENDING */
        const WCHAR *s = (li->mask & LVIF_TEXT) && li->text && (uintptr_t)li->text != (uintptr_t)-1 ? li->text
                                                                                                    : (const WCHAR *)u"";
        at = 0;
        while (at < v->n) {
            const WCHAR *o = lv_text(v, at, 0);
            int c = wcmpi(o ? o : (const WCHAR *)u"", s);
            if ((st & 0x0010) ? c > 0 : c < 0) break;
            at++;
        }
    }
    memmove(v->it + at + 1, v->it + at, (size_t)(v->n - at) * sizeof *v->it);
    v->it[at] = (struct lv_item){NULL, 0, (li->mask & LVIF_PARAM) ? li->param : 0, 0,
                                 (li->mask & LVIF_IMAGE) ? li->image : 0};
    v->n++;
    if (li->mask & LVIF_TEXT) lv_set_text(v, at, 0, li->text);
    if (li->mask & LVIF_STATE) v->it[at].state = li->state & li->mask_state;
    lv_redraw(hwnd, v);
    return at;
}

static void lv_free_item(struct lv_item *it)
{
    for (int k = 0; k < it->ntexts; k++) free(it->texts[k]);
    free(it->texts);
}

static void lv_delete(HANDLE hwnd, struct listview *v, int i)
{
    struct {
        struct nmhdr h;
        int item, sub;
        UINT nstate, ostate, changed;
        POINT pt;
        LPARAM param;
    } nm = {{0}, i, 0, 0, 0, 0, {0, 0}, v->it[i].param};
    notify_parent(hwnd, &nm, LVN_DELETEITEM);
    lv_free_item(&v->it[i]);
    memmove(v->it + i, v->it + i + 1, (size_t)(v->n - i - 1) * sizeof *v->it);
    v->n--;
    if (v->top > 0 && v->top >= v->n) v->top = v->n ? v->n - 1 : 0;
    lv_redraw(hwnd, v);
}

static void lv_paint(HANDLE hwnd, struct listview *v)
{
    PAINTSTRUCT ps;
    HANDLE dc = user32_BeginPaint(hwnd, &ps);
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    fill(dc, 0, 0, rc.right, rc.bottom, v->bk);
    HANDLE oldf = gdi32_SelectObject(dc, font_or_default(v->font));
    gdi32_SetBkMode(dc, 1);
    DWORD st = style_of(hwnd);
    int report = lv_view(hwnd) == LVS_REPORT, hy = lv_header(hwnd, v);
    if (hy) {
        int x = 0;
        for (int c = 0; c < v->ncol; c++) {
            fill(dc, x, 0, x + v->col[c].cx, hy, user32_GetSysColor(COLOR_BTNFACE));
            fill(dc, x + v->col[c].cx - 1, 2, x + v->col[c].cx, hy - 2, user32_GetSysColor(COLOR_BTNSHADOW));
            gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_WINDOWTEXT));
            text_in(dc, v->col[c].text, (RECT){x + 6, 0, x + v->col[c].cx - 4, hy}, (UINT)(v->col[c].fmt & 3) == 1 ? 2u
                                                                                    : (UINT)(v->col[c].fmt & 3) == 2 ? 1u
                                                                                                                   : 0u);
            x += v->col[c].cx;
        }
        fill(dc, x, 0, rc.right, hy, user32_GetSysColor(COLOR_BTNFACE));
        fill(dc, 0, hy - 1, rc.right, hy, user32_GetSysColor(COLOR_BTNSHADOW));
    }
    int full = report && (v->ex & LVS_EX_FULLROWSELECT);
    int show_sel = v->focus || (st & LVS_SHOWSELALWAYS);
    int check = (v->ex & LVS_EX_CHECKBOXES) != 0;
    for (int i = v->top; i < v->n; i++) {
        int y = hy + (i - v->top) * v->ih;
        if (y >= rc.bottom) break;
        int sel = (v->it[i].state & LVIS_SELECTED) && show_sel;
        int x = 0, ncols = report && v->ncol ? v->ncol : 1;
        for (int c = 0; c < ncols; c++) {
            int cw = report && v->ncol ? v->col[c].cx : (int)rc.right;
            int lx = x + 6;
            if (c == 0 && check) {      /* the check box: state image 2 is checked */
                int by = y + (v->ih - 11) / 2;
                fill(dc, x + 3, by, x + 14, by + 11, 0x808080);
                fill(dc, x + 4, by + 1, x + 13, by + 10, 0xffffff);
                if ((v->it[i].state >> 12) == 2) fill(dc, x + 6, by + 3, x + 11, by + 8, 0);
                lx += 14;
            }
            int hl = sel && (c == 0 || full);
            if (hl) fill(dc, c == 0 ? lx - 3 : x, y, x + cw, y + v->ih, user32_GetSysColor(COLOR_HIGHLIGHT));
            gdi32_SetTextColor(dc, hl ? user32_GetSysColor(COLOR_HIGHLIGHTTEXT) : v->text_color);
            text_in(dc, lv_text(v, i, c), (RECT){lx, y, x + cw - 4, y + v->ih},
                    report && v->ncol && (v->col[c].fmt & 3) == 1 ? 2u : 0u);
            if (v->ex & LVS_EX_GRIDLINES) fill(dc, x + cw - 1, y, x + cw, y + v->ih, 0xe0e0e0);
            x += cw;
        }
        if (v->ex & LVS_EX_GRIDLINES) fill(dc, 0, y + v->ih - 1, x, y + v->ih, 0xe0e0e0);
        if (v->focus && (v->it[i].state & LVIS_FOCUSED)) {
            RECT fr = {0, y, full ? x : (report && v->ncol ? v->col[0].cx : (int)rc.right), y + v->ih};
            user32_DrawFocusRect(dc, &fr);
        }
    }
    gdi32_SelectObject(dc, oldf);
    user32_EndPaint(hwnd, &ps);
}

static LRESULT lv_get_item(struct listview *v, struct lvitem_w *li)
{
    if (!li || li->item < 0 || li->item >= v->n) return FALSE;
    struct lv_item *it = &v->it[li->item];
    if (li->mask & LVIF_TEXT) wout(li->text, li->cap, lv_text(v, li->item, li->sub));
    if (li->mask & LVIF_PARAM) li->param = it->param;
    if (li->mask & LVIF_STATE) li->state = it->state & li->mask_state;
    if (li->mask & LVIF_IMAGE) li->image = it->image;
    return TRUE;
}

static LRESULT WINAPI listview_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct listview *v = state_of(hwnd);
    if (msg == WM_NCDESTROY) {
        if (v) {
            for (int i = 0; i < v->n; i++) lv_free_item(&v->it[i]);
            for (int c = 0; c < v->ncol; c++) free(v->col[c].text);
            free(v->it);
            free(v->col);
            free(v);
            set_state(hwnd, NULL);
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!v) {
        v = calloc(1, sizeof *v);
        if (!v) return msg == WM_CREATE ? -1 : 0;
        v->ih = line_height(NULL) + 4;
        v->hh = v->ih + 2;
        v->redraw = 1;
        v->bk = user32_GetSysColor(COLOR_WINDOW);
        v->text_color = user32_GetSysColor(COLOR_WINDOWTEXT);
        set_state(hwnd, v);
    }
    DWORD st = style_of(hwnd);
    switch (msg) {
    case WM_GETDLGCODE:
        return 0x01 | 0x80;
    case WM_SETFONT:
        v->font = (HANDLE)wp;
        v->ih = line_height(v->font) + 4;
        v->hh = v->ih + 2;
        if (lp) lv_redraw(hwnd, v);
        return 0;
    case WM_GETFONT:
        return (LRESULT)(uintptr_t)v->font;
    case WM_SETREDRAW:
        v->redraw = wp != 0;
        lv_redraw(hwnd, v);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        lv_paint(hwnd, v);
        return 0;
    case WM_SIZE:
        lv_redraw(hwnd, v);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        v->focus = msg == WM_SETFOCUS;
        lv_redraw(hwnd, v);
        simple_notify(hwnd, v->focus ? NM_SETFOCUS : NM_KILLFOCUS);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        if (user32_GetFocus() != hwnd) user32_SetFocus(hwnd);
        int x = (short)(lp & 0xffff), y = (short)(lp >> 16 & 0xffff);
        if (y < lv_header(hwnd, v)) {   /* a column header: LVN_COLUMNCLICK */
            int cx = 0;
            for (int c = 0; c < v->ncol; c++) {
                if (x >= cx && x < cx + v->col[c].cx) {
                    struct {
                        struct nmhdr h;
                        int item, sub;
                        UINT nstate, ostate, changed;
                        POINT pt;
                        LPARAM param;
                    } nm = {{0}, -1, c, 0, 0, 0, {x, y}, 0};
                    if (msg == WM_LBUTTONDOWN) notify_parent(hwnd, &nm, LVN_COLUMNCLICK);
                    break;
                }
                cx += v->col[c].cx;
            }
            return 0;
        }
        int i = lv_at(hwnd, v, x, y);
        if (i >= 0 && (v->ex & LVS_EX_CHECKBOXES) && x < 18 && msg == WM_LBUTTONDOWN) {
            UINT img = (v->it[i].state >> 12) == 2 ? 1u : 2u;
            lv_state(hwnd, v, i, img << 12, 0xF000);
        }
        if (msg != WM_LBUTTONDBLCLK) {
            if (i >= 0 && !(st & LVS_SINGLESEL) && (wp & 8 /* MK_CONTROL */)) {
                lv_state(hwnd, v, i, (v->it[i].state ^ LVIS_SELECTED) | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            } else if (i >= 0 && !(st & LVS_SINGLESEL) && (wp & 4 /* MK_SHIFT */) && lv_focused(v) >= 0) {
                int a = lv_focused(v), z = i;
                if (a > z) {
                    int t = a;
                    a = z;
                    z = t;
                }
                for (int k = 0; k < v->n; k++) lv_state(hwnd, v, k, k >= a && k <= z ? LVIS_SELECTED : 0, LVIS_SELECTED);
            } else if (i >= 0 || msg == WM_LBUTTONDOWN) {
                lv_select_only(hwnd, v, i);
            }
        }
        struct {
            struct nmhdr h;
            int item, sub;
            POINT pt;
            UINT changed;
            LPARAM param;
            UINT keys;
        } ia = {{0}, i, 0, {x, y}, 0, 0, 0};
        notify_parent(hwnd, &ia, msg == WM_LBUTTONDBLCLK ? NM_DBLCLK : msg == WM_RBUTTONDOWN ? NM_RCLICK : NM_CLICK);
        if (msg == WM_LBUTTONDBLCLK && i >= 0) notify_parent(hwnd, &ia, LVN_ITEMACTIVATE);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int rows = lv_rows(hwnd, v);
        v->top -= (short)(wp >> 16) / 40;
        if (v->top > v->n - rows) v->top = v->n - rows;
        if (v->top < 0) v->top = 0;
        lv_redraw(hwnd, v);
        return 0;
    }
    case WM_KEYDOWN: {
        struct {
            struct nmhdr h;
            WORD vk;
            UINT flags;
        } kd = {{0}, (WORD)wp, 0};
        notify_parent(hwnd, &kd, LVN_KEYDOWN);
        int f = lv_focused(v), rows = lv_rows(hwnd, v), to = f;
        switch (wp) {
        case VK_UP: to = f - 1; break;
        case VK_DOWN: to = f + 1; break;
        case VK_PRIOR: to = f - rows; break;
        case VK_NEXT: to = f + rows; break;
        case VK_HOME: to = 0; break;
        case VK_END: to = v->n - 1; break;
        case VK_SPACE:
            if ((v->ex & LVS_EX_CHECKBOXES) && f >= 0)
                lv_state(hwnd, v, f, ((v->it[f].state >> 12) == 2 ? 1u : 2u) << 12, 0xF000);
            return 0;
        default: return 0;
        }
        if (!v->n) return 0;
        if (f < 0) to = 0;
        if (to < 0) to = 0;
        if (to >= v->n) to = v->n - 1;
        lv_select_only(hwnd, v, to);
        return 0;
    }
    case LVM_SETBKCOLOR:
        v->bk = (COLORREF)lp == 0xFFFFFFFFu ? user32_GetSysColor(COLOR_WINDOW) : (COLORREF)lp;
        lv_redraw(hwnd, v);
        return TRUE;
    case LVM_SETTEXTCOLOR:
        v->text_color = (COLORREF)lp;
        lv_redraw(hwnd, v);
        return TRUE;
    case LVM_SETTEXTBKCOLOR:
    case LVM_SETIMAGELIST:
        return msg == LVM_SETTEXTBKCOLOR;
    case LVM_GETHEADER:
        return 0;
    case LVM_SETVIEW:
        return -1;
    case LVM_GETVIEW:
        return lv_view(hwnd) == LVS_REPORT ? 1 : lv_view(hwnd) == LVS_LIST ? 3 : lv_view(hwnd) == 2 ? 2 : 0;
    case LVM_GETITEMCOUNT:
        return v->n;
    case LVM_SETITEMCOUNT:
        return TRUE;
    case LVM_INSERTCOLUMNW: {
        const struct lvcolumn_w *c = (const struct lvcolumn_w *)(uintptr_t)lp;
        if (!c) return -1;
        struct lv_col *nc = realloc(v->col, (size_t)(v->ncol + 1) * sizeof *nc);
        if (!nc) return -1;
        v->col = nc;
        int at = (int)wp < 0 || (int)wp > v->ncol ? v->ncol : (int)wp;
        memmove(v->col + at + 1, v->col + at, (size_t)(v->ncol - at) * sizeof *v->col);
        v->col[at] = (struct lv_col){(c->mask & LVCF_TEXT) ? wdup(c->text) : NULL, (c->mask & LVCF_WIDTH) ? c->cx : 60,
                                     (c->mask & LVCF_FMT) ? c->fmt : 0};
        v->ncol++;
        lv_redraw(hwnd, v);
        return at;
    }
    case LVM_SETCOLUMNW:
    case LVM_GETCOLUMNW: {
        struct lvcolumn_w *c = (struct lvcolumn_w *)(uintptr_t)lp;
        int i = (int)wp;
        if (!c || i < 0 || i >= v->ncol) return FALSE;
        if (msg == LVM_SETCOLUMNW) {
            if (c->mask & LVCF_TEXT) {
                free(v->col[i].text);
                v->col[i].text = wdup(c->text);
            }
            if (c->mask & LVCF_WIDTH) v->col[i].cx = c->cx;
            if (c->mask & LVCF_FMT) v->col[i].fmt = c->fmt;
            lv_redraw(hwnd, v);
        } else {
            if (c->mask & LVCF_TEXT) wout(c->text, c->cap, v->col[i].text);
            if (c->mask & LVCF_WIDTH) c->cx = v->col[i].cx;
            if (c->mask & LVCF_FMT) c->fmt = v->col[i].fmt;
            if (c->mask & LVCF_SUBITEM) c->sub = i;
        }
        return TRUE;
    }
    case LVM_DELETECOLUMN: {
        int i = (int)wp;
        if (i < 0 || i >= v->ncol) return FALSE;
        free(v->col[i].text);
        memmove(v->col + i, v->col + i + 1, (size_t)(v->ncol - i - 1) * sizeof *v->col);
        v->ncol--;
        lv_redraw(hwnd, v);
        return TRUE;
    }
    case LVM_GETCOLUMNWIDTH:
        return (int)wp >= 0 && (int)wp < v->ncol ? v->col[wp].cx : 0;
    case LVM_SETCOLUMNWIDTH: {
        int i = (int)wp, cx = (short)(lp & 0xffff);
        if (i < 0 || i >= v->ncol) return FALSE;
        if (cx < 0) {                   /* LVSCW_AUTOSIZE (-1), LVSCW_AUTOSIZE_USEHEADER (-2) */
            RECT rc;
            user32_GetClientRect(hwnd, &rc);
            int used = 0;
            for (int k = 0; k < v->ncol; k++)
                if (k != i) used += v->col[k].cx;
            cx = i == v->ncol - 1 && (int)rc.right - used > 40 ? (int)rc.right - used : 100;
        }
        v->col[i].cx = cx;
        lv_redraw(hwnd, v);
        return TRUE;
    }
    case LVM_INSERTITEMW:
        return lp ? lv_insert(hwnd, v, (const struct lvitem_w *)(uintptr_t)lp) : -1;
    case LVM_SETITEMW:
    case LVM_SETITEMTEXTW: {
        struct lvitem_w *li = (struct lvitem_w *)(uintptr_t)lp;
        int i = msg == LVM_SETITEMTEXTW ? (int)wp : li ? li->item : -1;
        if (!li || i < 0 || i >= v->n) return FALSE;
        if (msg == LVM_SETITEMTEXTW || (li->mask & LVIF_TEXT)) lv_set_text(v, i, li->sub, li->text);
        if (msg == LVM_SETITEMW) {
            if (li->mask & LVIF_PARAM) v->it[i].param = li->param;
            if (li->mask & LVIF_IMAGE) v->it[i].image = li->image;
            if (li->mask & LVIF_STATE) lv_state(hwnd, v, i, li->state, li->mask_state);
        }
        lv_redraw(hwnd, v);
        return TRUE;
    }
    case LVM_GETITEMW:
        return lv_get_item(v, (struct lvitem_w *)(uintptr_t)lp);
    case LVM_GETITEMTEXTW: {
        struct lvitem_w *li = (struct lvitem_w *)(uintptr_t)lp;
        if (!li || (int)wp < 0 || (int)wp >= v->n) return 0;
        return wout(li->text, li->cap, lv_text(v, (int)wp, li->sub));
    }
    case LVM_SETITEMSTATE: {
        const struct lvitem_w *li = (const struct lvitem_w *)(uintptr_t)lp;
        if (!li) return FALSE;
        if ((int)(intptr_t)wp == -1) {
            for (int k = 0; k < v->n; k++) lv_state(hwnd, v, k, li->state, li->mask_state);
            return TRUE;
        }
        if ((li->state & li->mask_state & LVIS_SELECTED) && (st & LVS_SINGLESEL))
            for (int k = 0; k < v->n; k++)
                if (k != (int)wp) lv_state(hwnd, v, k, 0, LVIS_SELECTED);
        if (li->state & li->mask_state & LVIS_FOCUSED)
            for (int k = 0; k < v->n; k++)
                if (k != (int)wp) lv_state(hwnd, v, k, 0, LVIS_FOCUSED);
        lv_state(hwnd, v, (int)wp, li->state, li->mask_state);
        return (int)wp >= 0 && (int)wp < v->n;
    }
    case LVM_GETITEMSTATE:
        return (int)wp >= 0 && (int)wp < v->n ? (LRESULT)(v->it[wp].state & (UINT)lp) : 0;
    case LVM_GETSELECTEDCOUNT: {
        int c = 0;
        for (int k = 0; k < v->n; k++) c += (v->it[k].state & LVIS_SELECTED) != 0;
        return c;
    }
    case LVM_GETNEXTITEM: {
        UINT want = (UINT)lp & (LVNI_SELECTED | LVNI_FOCUSED);
        for (int k = (int)(intptr_t)wp + 1; k < v->n; k++)
            if (!want || (v->it[k].state & want) == want) return k;
        return -1;
    }
    case LVM_DELETEITEM:
        if ((int)wp < 0 || (int)wp >= v->n) return FALSE;
        lv_delete(hwnd, v, (int)wp);
        return TRUE;
    case LVM_DELETEALLITEMS:
        while (v->n) lv_delete(hwnd, v, v->n - 1);
        v->top = 0;
        return TRUE;
    case LVM_ENSUREVISIBLE:
        if ((int)wp < 0 || (int)wp >= v->n) return FALSE;
        lv_show(hwnd, v, (int)wp);
        lv_redraw(hwnd, v);
        return TRUE;
    case LVM_GETTOPINDEX:
        return v->top;
    case LVM_GETCOUNTPERPAGE:
        return lv_rows(hwnd, v);
    case LVM_GETITEMRECT: {
        RECT *r = (RECT *)(uintptr_t)lp, rc;
        if (!r || (int)wp < 0 || (int)wp >= v->n) return FALSE;
        user32_GetClientRect(hwnd, &rc);
        int y = lv_header(hwnd, v) + ((int)wp - v->top) * v->ih;
        int w = 0;
        for (int c = 0; c < v->ncol; c++) w += v->col[c].cx;
        *r = (RECT){0, y, w ? w : rc.right, y + v->ih};
        return TRUE;
    }
    case LVM_HITTEST: {
        struct {
            POINT pt;
            UINT flags;
            int item, sub, group;
        } *ht = (void *)(uintptr_t)lp;
        if (!ht) return -1;
        ht->item = lv_at(hwnd, v, (int)ht->pt.x, (int)ht->pt.y);
        ht->flags = ht->item >= 0 ? 0x0E /* LVHT_ONITEM */ : 0x01 /* LVHT_NOWHERE */;
        ht->sub = 0;
        return ht->item;
    }
    case LVM_FINDITEMW: {
        /* LVFINDINFOW: flags, psz, lParam...: LVFI_PARAM 1, LVFI_STRING 2, LVFI_PARTIAL 8 */
        const struct {
            UINT flags;
            const WCHAR *s;
            LPARAM param;
        } *fi = (const void *)(uintptr_t)lp;
        if (!fi) return -1;
        for (int k = (int)(intptr_t)wp + 1; k < v->n; k++) {
            if ((fi->flags & 1) && v->it[k].param == fi->param) return k;
            const WCHAR *t = lv_text(v, k, 0);
            if ((fi->flags & 2) && t && fi->s) {
                if (fi->flags & 8) {
                    size_t n = wn(fi->s), i2 = 0;
                    while (i2 < n && t[i2] && (t[i2] | 32) == (fi->s[i2] | 32)) i2++;
                    if (i2 == n) return k;
                } else if (!wcmpi(t, fi->s)) {
                    return k;
                }
            }
        }
        return -1;
    }
    case LVM_SORTITEMS: {
        /* with the program's compare function (lParam1, lParam2, lParamSort) */
        typedef int(WINAPI * cmp_fn)(LPARAM, LPARAM, LPARAM);
        cmp_fn f = (cmp_fn)(uintptr_t)lp;
        if (!f) return FALSE;
        for (int a = 1; a < v->n; a++)           /* insertion sort: stable, and calls it few times on sorted lists */
            for (int b = a; b > 0 && f(v->it[b - 1].param, v->it[b].param, (LPARAM)wp) > 0; b--) {
                struct lv_item t = v->it[b];
                v->it[b] = v->it[b - 1];
                v->it[b - 1] = t;
            }
        lv_redraw(hwnd, v);
        return TRUE;
    }
    case LVM_SETEXTENDEDLISTVIEWSTYLE: {
        DWORD old = v->ex, mask = wp ? (DWORD)wp : 0xffffffffu;
        v->ex = (v->ex & ~mask) | ((DWORD)lp & mask);
        lv_redraw(hwnd, v);
        return old;
    }
    case LVM_GETEXTENDEDLISTVIEWSTYLE:
        return v->ex;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the tree view ---- */

#define TVS_HASBUTTONS 0x0001
#define TVS_HASLINES 0x0002
#define TVS_LINESATROOT 0x0004
#define TVS_SHOWSELALWAYS 0x0020

#define TVIF_TEXT 0x0001
#define TVIF_IMAGE 0x0002
#define TVIF_PARAM 0x0004
#define TVIF_STATE 0x0008
#define TVIF_HANDLE 0x0010
#define TVIF_SELECTEDIMAGE 0x0020
#define TVIF_CHILDREN 0x0040
#define TVIS_SELECTED 0x0002
#define TVIS_BOLD 0x0010
#define TVIS_EXPANDED 0x0020

#define TVI_ROOT ((struct tv_node *)(intptr_t)-0x10000)
#define TVI_FIRST ((struct tv_node *)(intptr_t)-0xFFFF)
#define TVI_LAST ((struct tv_node *)(intptr_t)-0xFFFE)
#define TVI_SORT ((struct tv_node *)(intptr_t)-0xFFFD)

#define TVM_DELETEITEM 0x1101
#define TVM_EXPAND 0x1102
#define TVM_GETITEMRECT 0x1104
#define TVM_GETCOUNT 0x1105
#define TVM_GETINDENT 0x1106
#define TVM_SETINDENT 0x1107
#define TVM_SETIMAGELIST 0x1109
#define TVM_GETNEXTITEM 0x110A
#define TVM_SELECTITEM 0x110B
#define TVM_GETVISIBLECOUNT 0x1110
#define TVM_HITTEST 0x1111
#define TVM_SORTCHILDREN 0x1113
#define TVM_ENSUREVISIBLE 0x1114
#define TVM_SETBKCOLOR 0x111D
#define TVM_SETTEXTCOLOR 0x111E
#define TVM_GETITEMSTATE 0x1127
#define TVM_INSERTITEMW 0x1132
#define TVM_GETITEMW 0x113E
#define TVM_SETITEMW 0x113F

#define TVGN_ROOT 0
#define TVGN_NEXT 1
#define TVGN_PREVIOUS 2
#define TVGN_PARENT 3
#define TVGN_CHILD 4
#define TVGN_FIRSTVISIBLE 5
#define TVGN_NEXTVISIBLE 6
#define TVGN_PREVIOUSVISIBLE 7
#define TVGN_CARET 9
#define TVGN_LASTVISIBLE 10

#define TVN_SELCHANGINGW (-450)
#define TVN_SELCHANGEDW (-451)
#define TVN_ITEMEXPANDINGW (-454)
#define TVN_ITEMEXPANDEDW (-455)
#define TVN_DELETEITEMW (-458)
#define TVN_KEYDOWN (-412)

struct tvitem_w {               /* TVITEMW (the start of TVITEMEXW) */
    UINT mask;
    struct tv_node *item;
    UINT state, mask_state;
    WCHAR *text;
    int cap, image, sel_image, children;
    LPARAM param;
};

struct tv_node {
    struct tv_node *parent, *child, *next, *prev;
    WCHAR *text;
    LPARAM param;
    UINT state;
    int image, sel_image, children;     /* children: I_CHILDRENCALLBACK and the like, or 1 to show a button */
};

struct treeview {
    struct tv_node root;        /* its children are the top items */
    struct tv_node *sel;
    int top;                    /* the first visible row shown */
    int ih, indent, count;
    HANDLE font;
    int focus, redraw;
    COLORREF bk, text_color;
};

static void tv_redraw(HANDLE hwnd, struct treeview *t)
{
    if (t->redraw) user32_InvalidateRect(hwnd, NULL, TRUE);
}

static int tv_expanded(struct tv_node *n) { return (n->state & TVIS_EXPANDED) != 0; }

/* the next row below n, among the visible ones */
static struct tv_node *tv_next_visible(struct tv_node *n)
{
    if (n->child && tv_expanded(n)) return n->child;
    while (n) {
        if (n->next) return n->next;
        n = n->parent;
        if (n && !n->parent) return NULL;           /* the root holds nothing more */
    }
    return NULL;
}

static struct tv_node *tv_last_open(struct tv_node *n)
{
    while (n->child && tv_expanded(n)) {
        n = n->child;
        while (n->next) n = n->next;
    }
    return n;
}

static struct tv_node *tv_prev_visible(struct tv_node *n)
{
    if (n->prev) return tv_last_open(n->prev);
    return n->parent && n->parent->parent ? n->parent : NULL;
}

static int tv_row_of(struct treeview *t, struct tv_node *want)
{
    int r = 0;
    for (struct tv_node *n = t->root.child; n; n = tv_next_visible(n), r++)
        if (n == want) return r;
    return -1;
}

static struct tv_node *tv_at_row(struct treeview *t, int row)
{
    struct tv_node *n = t->root.child;
    for (int r = 0; n && r < row; r++) n = tv_next_visible(n);
    return n;
}

static int tv_depth(struct tv_node *n)
{
    int d = 0;
    while (n->parent && n->parent->parent) {
        d++;
        n = n->parent;
    }
    return d;
}

static int tv_rows(HANDLE hwnd, struct treeview *t)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int r = (int)rc.bottom / t->ih;
    return r > 0 ? r : 1;
}

static void tv_fill_item(struct tvitem_w *it, struct tv_node *n, UINT mask)
{
    memset(it, 0, sizeof *it);
    if (!n) return;
    it->mask = mask;
    it->item = n;
    it->state = n->state;
    it->mask_state = 0xffff;
    it->param = n->param;
    it->image = n->image;
    it->sel_image = n->sel_image;
    it->children = n->child != NULL;
}

/* NMTREEVIEWW: the header, the action, the old and the new item, a point */
struct nmtreeview {
    struct nmhdr h;
    UINT action;
    struct tvitem_w old, now;
    POINT pt;
};

static int tv_select(HANDLE hwnd, struct treeview *t, struct tv_node *n, UINT action)
{
    if (n == t->sel) return 1;
    struct nmtreeview nm;
    memset(&nm, 0, sizeof nm);
    nm.action = action;
    tv_fill_item(&nm.old, t->sel, TVIF_HANDLE | TVIF_PARAM | TVIF_STATE);
    tv_fill_item(&nm.now, n, TVIF_HANDLE | TVIF_PARAM | TVIF_STATE);
    if (notify_parent(hwnd, &nm, TVN_SELCHANGINGW)) return 0;      /* the parent said no */
    if (t->sel) t->sel->state &= ~(UINT)TVIS_SELECTED;
    t->sel = n;
    if (n) {
        n->state |= TVIS_SELECTED;
        /* its parents open, and it shows */
        for (struct tv_node *p = n->parent; p && p->parent; p = p->parent) p->state |= TVIS_EXPANDED;
        int r = tv_row_of(t, n), rows = tv_rows(hwnd, t);
        if (r < t->top) t->top = r;
        if (r >= t->top + rows) t->top = r - rows + 1;
    }
    nm.now.state = n ? n->state : 0;
    notify_parent(hwnd, &nm, TVN_SELCHANGEDW);
    tv_redraw(hwnd, t);
    return 1;
}

static int tv_expand(HANDLE hwnd, struct treeview *t, struct tv_node *n, int how)
{
    if (!n || n == &t->root) return 0;
    int open = tv_expanded(n);
    int want = how == 1 ? 0 : how == 2 ? 1 : !open;       /* TVE_COLLAPSE, TVE_EXPAND, TVE_TOGGLE */
    if (want == open) return 1;
    struct nmtreeview nm;
    memset(&nm, 0, sizeof nm);
    nm.action = want ? 2 : 1;
    tv_fill_item(&nm.now, n, TVIF_HANDLE | TVIF_PARAM | TVIF_STATE);
    if (notify_parent(hwnd, &nm, TVN_ITEMEXPANDINGW)) return 0;
    if (want) n->state |= TVIS_EXPANDED;
    else n->state &= ~(UINT)TVIS_EXPANDED;
    /* a selection inside what closes moves up to it */
    if (!want && t->sel)
        for (struct tv_node *p = t->sel->parent; p; p = p->parent)
            if (p == n) {
                tv_select(hwnd, t, n, 0);
                break;
            }
    nm.now.state = n->state;
    notify_parent(hwnd, &nm, TVN_ITEMEXPANDEDW);
    tv_redraw(hwnd, t);
    return 1;
}

static void tv_free(HANDLE hwnd, struct treeview *t, struct tv_node *n)
{
    while (n->child) {
        struct tv_node *c = n->child;
        n->child = c->next;
        tv_free(hwnd, t, c);
    }
    struct nmtreeview nm;
    memset(&nm, 0, sizeof nm);
    tv_fill_item(&nm.old, n, TVIF_HANDLE | TVIF_PARAM);
    notify_parent(hwnd, &nm, TVN_DELETEITEMW);
    if (t->sel == n) t->sel = NULL;
    free(n->text);
    if (w64_low_dibs) h32_free(n);
    else free(n);
    t->count--;
}

static void tv_unlink(struct tv_node *n)
{
    if (n->prev) n->prev->next = n->next;
    else if (n->parent) n->parent->child = n->next;
    if (n->next) n->next->prev = n->prev;
    n->next = n->prev = NULL;
}

static struct tv_node *tv_insert(HANDLE hwnd, struct treeview *t, struct tv_node *parent, struct tv_node *after,
                                 const struct tvitem_w *it)
{
    if (!parent || parent == TVI_ROOT) parent = &t->root;
    /* an item's handle is where it is: below 4 GiB for a 32-bit program */
    struct tv_node *n = w64_low_dibs ? h32_alloc(sizeof *n, 1) : calloc(1, sizeof *n);
    if (!n) return NULL;
    n->parent = parent;
    if (it->mask & TVIF_TEXT) n->text = (uintptr_t)it->text == (uintptr_t)-1 ? NULL : wdup(it->text);
    if (it->mask & TVIF_PARAM) n->param = it->param;
    if (it->mask & TVIF_STATE) n->state = it->state & it->mask_state & ~(UINT)TVIS_SELECTED;
    if (it->mask & TVIF_IMAGE) n->image = it->image;
    if (it->mask & TVIF_SELECTEDIMAGE) n->sel_image = it->sel_image;
    if (it->mask & TVIF_CHILDREN) n->children = it->children;
    struct tv_node *prev = NULL;
    if (after == TVI_FIRST) {
        prev = NULL;
    } else if (after == TVI_SORT) {
        for (struct tv_node *c = parent->child; c; c = c->next) {
            if (wcmpi(c->text ? c->text : (const WCHAR *)u"", n->text ? n->text : (const WCHAR *)u"") > 0) break;
            prev = c;
        }
    } else if (after == TVI_LAST || !after || after->parent != parent) {
        for (struct tv_node *c = parent->child; c; c = c->next) prev = c;
    } else {
        prev = after;
    }
    n->prev = prev;
    n->next = prev ? prev->next : parent->child;
    if (n->next) n->next->prev = n;
    if (prev) prev->next = n;
    else parent->child = n;
    t->count++;
    tv_redraw(hwnd, t);
    return n;
}

static void tv_paint(HANDLE hwnd, struct treeview *t)
{
    PAINTSTRUCT ps;
    HANDLE dc = user32_BeginPaint(hwnd, &ps);
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    fill(dc, 0, 0, rc.right, rc.bottom, t->bk);
    HANDLE oldf = gdi32_SelectObject(dc, font_or_default(t->font));
    gdi32_SetBkMode(dc, 1);
    DWORD st = style_of(hwnd);
    int buttons = (st & TVS_HASBUTTONS) != 0, at_root = (st & TVS_LINESATROOT) != 0, lines = (st & TVS_HASLINES) != 0;
    int show_sel = t->focus || (st & TVS_SHOWSELALWAYS);
    struct tv_node *n = tv_at_row(t, t->top);
    for (int row = 0; n; row++, n = tv_next_visible(n)) {
        int y = row * t->ih;
        if (y >= rc.bottom) break;
        int x = (tv_depth(n) + (at_root ? 1 : 0)) * t->indent + 3;
        int has = n->child || n->children;
        int cx = x - t->indent / 2, cy = y + t->ih / 2;
        if (lines && (at_root || n->parent->parent)) {
            fill(dc, cx, cy, x, cy + 1, 0xa0a0a0);
            fill(dc, cx, n->prev || n->parent->parent ? y : cy, cx + 1, n->next ? y + t->ih : cy + 1, 0xa0a0a0);
        }
        if (buttons && has && (at_root || n->parent->parent)) {
            fill(dc, cx - 4, cy - 4, cx + 5, cy + 5, 0x808080);
            fill(dc, cx - 3, cy - 3, cx + 4, cy + 4, 0xffffff);
            fill(dc, cx - 2, cy, cx + 3, cy + 1, 0);
            if (!tv_expanded(n)) fill(dc, cx, cy - 2, cx + 1, cy + 3, 0);
        }
        SIZE sz = {0, 0};
        if (n->text) {
            extern WINAPI BOOL gdi32_GetTextExtentPoint32W(HANDLE, const WCHAR *, int, SIZE *);
            gdi32_GetTextExtentPoint32W(dc, n->text, (int)wn(n->text), &sz);
        }
        RECT tr = {x + 2, y, x + 6 + sz.cx, y + t->ih};
        if (n == t->sel && show_sel) {
            fill(dc, tr.left, tr.top, tr.right, tr.bottom, user32_GetSysColor(COLOR_HIGHLIGHT));
            gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_HIGHLIGHTTEXT));
        } else {
            gdi32_SetTextColor(dc, t->text_color);
        }
        RECT txt = {tr.left + 2, tr.top, tr.right, tr.bottom};
        text_in(dc, n->text, txt, 0);
        if (n == t->sel && t->focus) user32_DrawFocusRect(dc, &tr);
    }
    gdi32_SelectObject(dc, oldf);
    user32_EndPaint(hwnd, &ps);
}

static LRESULT WINAPI treeview_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct treeview *t = state_of(hwnd);
    if (msg == WM_NCDESTROY) {
        if (t) {
            while (t->root.child) {
                struct tv_node *c = t->root.child;
                t->root.child = c->next;
                tv_free(hwnd, t, c);
            }
            free(t);
            set_state(hwnd, NULL);
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!t) {
        t = calloc(1, sizeof *t);
        if (!t) return msg == WM_CREATE ? -1 : 0;
        t->ih = line_height(NULL) + 2;
        t->indent = 19;
        t->redraw = 1;
        t->root.state = TVIS_EXPANDED;
        t->bk = user32_GetSysColor(COLOR_WINDOW);
        t->text_color = user32_GetSysColor(COLOR_WINDOWTEXT);
        set_state(hwnd, t);
    }
    switch (msg) {
    case WM_GETDLGCODE:
        return 0x01 | 0x80;
    case WM_SETFONT:
        t->font = (HANDLE)wp;
        t->ih = line_height(t->font) + 2;
        if (lp) tv_redraw(hwnd, t);
        return 0;
    case WM_GETFONT:
        return (LRESULT)(uintptr_t)t->font;
    case WM_SETREDRAW:
        t->redraw = wp != 0;
        tv_redraw(hwnd, t);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        tv_paint(hwnd, t);
        return 0;
    case WM_SIZE:
        tv_redraw(hwnd, t);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        t->focus = msg == WM_SETFOCUS;
        tv_redraw(hwnd, t);
        simple_notify(hwnd, t->focus ? NM_SETFOCUS : NM_KILLFOCUS);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: {
        if (user32_GetFocus() != hwnd) user32_SetFocus(hwnd);
        int x = (short)(lp & 0xffff), y = (short)(lp >> 16 & 0xffff);
        struct tv_node *n = tv_at_row(t, t->top + y / t->ih);
        if (n) {
            DWORD st = style_of(hwnd);
            int bx = (tv_depth(n) + ((st & TVS_LINESATROOT) ? 1 : 0)) * t->indent + 3 - t->indent / 2;
            if (msg == WM_LBUTTONDOWN && (n->child || n->children) && x >= bx - 6 && x <= bx + 6) {
                tv_expand(hwnd, t, n, 3);
                return 0;
            }
            if (msg != WM_RBUTTONDOWN) tv_select(hwnd, t, n, 2 /* TVC_BYMOUSE */);
        }
        struct nmhdr h;
        if (!notify_parent(hwnd, &h, msg == WM_LBUTTONDBLCLK ? NM_DBLCLK : msg == WM_RBUTTONDOWN ? NM_RCLICK : NM_CLICK) &&
            msg == WM_LBUTTONDBLCLK && n)
            tv_expand(hwnd, t, n, 3);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int rows = tv_rows(hwnd, t), total = 0;
        for (struct tv_node *n = t->root.child; n; n = tv_next_visible(n)) total++;
        t->top -= (short)(wp >> 16) / 40;
        if (t->top > total - rows) t->top = total - rows;
        if (t->top < 0) t->top = 0;
        tv_redraw(hwnd, t);
        return 0;
    }
    case WM_KEYDOWN: {
        struct {
            struct nmhdr h;
            WORD vk;
            UINT flags;
        } kd = {{0}, (WORD)wp, 0};
        notify_parent(hwnd, &kd, TVN_KEYDOWN);
        struct tv_node *s = t->sel, *to = NULL;
        if (!s) {
            if (t->root.child) tv_select(hwnd, t, t->root.child, 1);
            return 0;
        }
        switch (wp) {
        case VK_UP: to = tv_prev_visible(s); break;
        case VK_DOWN: to = tv_next_visible(s); break;
        case VK_HOME: to = t->root.child; break;
        case VK_END: {
            struct tv_node *n = t->root.child;
            while (n && n->next) n = n->next;
            to = n ? tv_last_open(n) : NULL;
            break;
        }
        case VK_LEFT:
            if (tv_expanded(s) && s->child) tv_expand(hwnd, t, s, 1);
            else if (s->parent && s->parent->parent) to = s->parent;
            break;
        case VK_RIGHT:
            if (s->child && !tv_expanded(s)) tv_expand(hwnd, t, s, 2);
            else if (s->child) to = s->child;
            break;
        case VK_ADD: tv_expand(hwnd, t, s, 2); break;
        case VK_SUBTRACT: tv_expand(hwnd, t, s, 1); break;
        }
        if (to) tv_select(hwnd, t, to, 1 /* TVC_BYKEYBOARD */);
        return 0;
    }
    case TVM_INSERTITEMW: {
        const struct {
            struct tv_node *parent, *after;
            struct tvitem_w item;
        } *is = (const void *)(uintptr_t)lp;
        return is ? (LRESULT)(uintptr_t)tv_insert(hwnd, t, is->parent, is->after, &is->item) : 0;
    }
    case TVM_DELETEITEM: {
        struct tv_node *n = (struct tv_node *)(uintptr_t)lp;
        if (!n || n == TVI_ROOT) {
            while (t->root.child) {
                struct tv_node *c = t->root.child;
                t->root.child = c->next;
                tv_free(hwnd, t, c);
            }
            t->top = 0;
        } else {
            tv_unlink(n);
            tv_free(hwnd, t, n);
        }
        tv_redraw(hwnd, t);
        return TRUE;
    }
    case TVM_EXPAND:
        return tv_expand(hwnd, t, (struct tv_node *)(uintptr_t)lp, (int)(wp & 3));
    case TVM_GETCOUNT:
        return t->count;
    case TVM_GETINDENT:
        return t->indent;
    case TVM_SETINDENT:
        t->indent = (int)wp < 5 ? 5 : (int)wp;
        tv_redraw(hwnd, t);
        return 0;
    case TVM_SETIMAGELIST:
        return 0;
    case TVM_SETBKCOLOR: {
        COLORREF old = t->bk;
        t->bk = (COLORREF)lp == 0xFFFFFFFFu ? user32_GetSysColor(COLOR_WINDOW) : (COLORREF)lp;
        tv_redraw(hwnd, t);
        return old;
    }
    case TVM_SETTEXTCOLOR: {
        COLORREF old = t->text_color;
        t->text_color = (COLORREF)lp == 0xFFFFFFFFu ? user32_GetSysColor(COLOR_WINDOWTEXT) : (COLORREF)lp;
        tv_redraw(hwnd, t);
        return old;
    }
    case TVM_GETVISIBLECOUNT:
        return tv_rows(hwnd, t);
    case TVM_GETNEXTITEM: {
        struct tv_node *n = (struct tv_node *)(uintptr_t)lp, *r = NULL;
        switch (wp) {
        case TVGN_ROOT: r = t->root.child; break;
        case TVGN_NEXT: r = n ? n->next : NULL; break;
        case TVGN_PREVIOUS: r = n ? n->prev : NULL; break;
        case TVGN_PARENT: r = n && n->parent != &t->root ? n->parent : NULL; break;
        case TVGN_CHILD: r = n && n != TVI_ROOT ? n->child : t->root.child; break;
        case TVGN_FIRSTVISIBLE: r = tv_at_row(t, t->top); break;
        case TVGN_NEXTVISIBLE: r = n ? tv_next_visible(n) : NULL; break;
        case TVGN_PREVIOUSVISIBLE: r = n ? tv_prev_visible(n) : NULL; break;
        case TVGN_CARET: r = t->sel; break;
        case TVGN_LASTVISIBLE: {
            struct tv_node *x = t->root.child;
            while (x && x->next) x = x->next;
            r = x ? tv_last_open(x) : NULL;
            break;
        }
        }
        return (LRESULT)(uintptr_t)r;
    }
    case TVM_SELECTITEM:
        if ((wp & 0xff) == TVGN_CARET) return tv_select(hwnd, t, (struct tv_node *)(uintptr_t)lp, 0);
        if ((wp & 0xff) == 5 && lp) {   /* TVGN_FIRSTVISIBLE: scroll to it */
            int r = tv_row_of(t, (struct tv_node *)(uintptr_t)lp);
            if (r >= 0) t->top = r;
            tv_redraw(hwnd, t);
        }
        return TRUE;
    case TVM_ENSUREVISIBLE: {
        struct tv_node *n = (struct tv_node *)(uintptr_t)lp;
        if (!n) return FALSE;
        for (struct tv_node *p = n->parent; p && p->parent; p = p->parent) p->state |= TVIS_EXPANDED;
        int r = tv_row_of(t, n), rows = tv_rows(hwnd, t);
        if (r < t->top) t->top = r;
        if (r >= t->top + rows) t->top = r - rows + 1;
        tv_redraw(hwnd, t);
        return TRUE;
    }
    case TVM_GETITEMSTATE: {
        struct tv_node *n = (struct tv_node *)(uintptr_t)wp;
        return n ? (LRESULT)(n->state & (UINT)lp) : 0;
    }
    case TVM_GETITEMW:
    case TVM_SETITEMW: {
        struct tvitem_w *it = (struct tvitem_w *)(uintptr_t)lp;
        struct tv_node *n = it ? it->item : NULL;
        if (!n || n == TVI_ROOT) return FALSE;
        if (msg == TVM_GETITEMW) {
            if (it->mask & TVIF_TEXT) wout(it->text, it->cap, n->text);
            if (it->mask & TVIF_PARAM) it->param = n->param;
            if (it->mask & TVIF_STATE) it->state = n->state & it->mask_state;
            if (it->mask & TVIF_IMAGE) it->image = n->image;
            if (it->mask & TVIF_SELECTEDIMAGE) it->sel_image = n->sel_image;
            if (it->mask & TVIF_CHILDREN) it->children = n->child ? 1 : n->children;
        } else {
            if (it->mask & TVIF_TEXT) {
                free(n->text);
                n->text = (uintptr_t)it->text == (uintptr_t)-1 ? NULL : wdup(it->text);
            }
            if (it->mask & TVIF_PARAM) n->param = it->param;
            if (it->mask & TVIF_STATE) {
                UINT m = it->mask_state & ~(UINT)TVIS_SELECTED;
                n->state = (n->state & ~m) | (it->state & m);
            }
            if (it->mask & TVIF_IMAGE) n->image = it->image;
            if (it->mask & TVIF_SELECTEDIMAGE) n->sel_image = it->sel_image;
            if (it->mask & TVIF_CHILDREN) n->children = it->children;
            tv_redraw(hwnd, t);
        }
        return TRUE;
    }
    case TVM_GETITEMRECT: {
        /* in: the item's handle at the start of the RECT; wp: the text only */
        RECT *r = (RECT *)(uintptr_t)lp, rc;
        if (!r) return FALSE;
        struct tv_node *n;
        memcpy(&n, r, sizeof n);
        int row = tv_row_of(t, n);
        if (row < 0 || row < t->top) return FALSE;
        user32_GetClientRect(hwnd, &rc);
        int y = (row - t->top) * t->ih;
        int x = (tv_depth(n) + ((style_of(hwnd) & TVS_LINESATROOT) ? 1 : 0)) * t->indent + 3;
        *r = (RECT){wp ? x : 0, y, wp ? x + 100 : rc.right, y + t->ih};
        return TRUE;
    }
    case TVM_HITTEST: {
        struct {
            POINT pt;
            UINT flags;
            struct tv_node *item;
        } *ht = (void *)(uintptr_t)lp;
        if (!ht) return 0;
        ht->item = ht->pt.y >= 0 ? tv_at_row(t, t->top + (int)ht->pt.y / t->ih) : NULL;
        ht->flags = ht->item ? 0x04 /* TVHT_ONITEMLABEL */ : 0x01 /* TVHT_NOWHERE */;
        return (LRESULT)(uintptr_t)ht->item;
    }
    case TVM_SORTCHILDREN: {
        struct tv_node *p = (struct tv_node *)(uintptr_t)lp;
        if (!p || p == TVI_ROOT) p = &t->root;
        for (int swapped = 1; swapped;) {
            swapped = 0;
            for (struct tv_node *c = p->child; c && c->next; c = c->next) {
                struct tv_node *d = c->next;
                if (wcmpi(c->text ? c->text : (const WCHAR *)u"", d->text ? d->text : (const WCHAR *)u"") > 0) {
                    tv_unlink(d);
                    d->prev = c->prev;
                    d->next = c;
                    if (c->prev) c->prev->next = d;
                    else p->child = d;
                    c->prev = d;
                    swapped = 1;
                    c = d;
                }
            }
        }
        tv_redraw(hwnd, t);
        return TRUE;
    }
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the status bar ---- */

#define SB_SETTEXTW 0x040B
#define SB_GETTEXTW 0x040D
#define SB_GETTEXTLENGTHW 0x040C
#define SB_SETPARTS 0x0404
#define SB_GETPARTS 0x0406
#define SB_SIMPLE 0x0409
#define SB_GETRECT 0x040A
#define SB_SETMINHEIGHT 0x0408

struct statusbar {
    WCHAR *text[16];
    int right[16];              /* each part's right edge; -1: to the end */
    int nparts, simple;
    HANDLE font;
};

static void sb_place(HANDLE hwnd)
{
    HANDLE parent = user32_GetParent(hwnd);
    RECT pr;
    if (!parent || (style_of(hwnd) & 0x0003) == 3 /* CCS_NOPARENTALIGN | CCS_NORESIZE */) return;
    user32_GetClientRect(parent, &pr);
    int h = line_height(NULL) + 6;
    user32_MoveWindow(hwnd, 0, (int)pr.bottom - h, (int)pr.right, h, TRUE);
}

static LRESULT WINAPI statusbar_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct statusbar *s = state_of(hwnd);
    if (msg == WM_NCDESTROY) {
        if (s) {
            for (int i = 0; i < 16; i++) free(s->text[i]);
            free(s);
            set_state(hwnd, NULL);
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!s) {
        s = calloc(1, sizeof *s);
        if (!s) return msg == WM_CREATE ? -1 : 0;
        s->nparts = 1;
        s->right[0] = -1;
        set_state(hwnd, s);
    }
    switch (msg) {
    case WM_CREATE:
        sb_place(hwnd);
        return 0;
    case WM_SIZE:
        /* the parent passes its WM_SIZE on: the bar goes back to its bottom */
        if (!lp) sb_place(hwnd);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_SETFONT:
        s->font = (HANDLE)wp;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        fill(dc, 0, 0, rc.right, rc.bottom, user32_GetSysColor(COLOR_BTNFACE));
        HANDLE oldf = gdi32_SelectObject(dc, font_or_default(s->font));
        gdi32_SetBkMode(dc, 1);
        gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_WINDOWTEXT));
        int x = 0;
        for (int i = 0; i < (s->simple ? 1 : s->nparts); i++) {
            int r = s->simple || s->right[i] < 0 ? (int)rc.right : s->right[i];
            text_in(dc, s->text[s->simple ? 15 : i], (RECT){x + 4, 0, r - 4, rc.bottom}, 0);
            if (!s->simple && i + 1 < s->nparts) fill(dc, r - 1, 2, r, rc.bottom - 2, user32_GetSysColor(COLOR_BTNSHADOW));
            x = r;
        }
        gdi32_SelectObject(dc, oldf);
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETTEXT:
        free(s->text[0]);
        s->text[0] = wdup((const WCHAR *)(uintptr_t)lp);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    case SB_SETPARTS: {
        int n = (int)wp;
        if (n < 1 || n > 15 || !lp) return FALSE;
        memcpy(s->right, (const int *)(uintptr_t)lp, (size_t)n * sizeof(int));
        s->nparts = n;
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return TRUE;
    }
    case SB_GETPARTS: {
        int n = (int)wp < s->nparts ? (int)wp : s->nparts;
        if (lp) memcpy((int *)(uintptr_t)lp, s->right, (size_t)n * sizeof(int));
        return s->nparts;
    }
    case SB_SETTEXTW: {
        int i = (int)(wp & 0xff);
        if (i == 255) i = 15;           /* SB_SIMPLEID */
        if (i > 15) return FALSE;
        free(s->text[i]);
        s->text[i] = wdup((const WCHAR *)(uintptr_t)lp);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return TRUE;
    }
    case SB_GETTEXTW:
    case SB_GETTEXTLENGTHW: {
        int i = (int)(wp & 0xff);
        if (i > 15) return 0;
        int n = (int)wn(s->text[i]);
        if (msg == SB_GETTEXTW && lp) wout((WCHAR *)(uintptr_t)lp, n + 1, s->text[i]);
        return n;
    }
    case SB_SIMPLE:
        s->simple = wp != 0;
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case SB_GETRECT: {
        RECT *r = (RECT *)(uintptr_t)lp, rc;
        int i = (int)wp;
        if (!r || i < 0 || i >= s->nparts) return FALSE;
        user32_GetClientRect(hwnd, &rc);
        *r = (RECT){i ? s->right[i - 1] : 0, 0, s->right[i] < 0 ? rc.right : s->right[i], rc.bottom};
        return TRUE;
    }
    case SB_SETMINHEIGHT:
        return 0;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the tab control ---- */

#define TCM_GETITEMCOUNT 0x1304
#define TCM_DELETEITEM 0x1308
#define TCM_DELETEALLITEMS 0x1309
#define TCM_GETITEMRECT 0x130A
#define TCM_GETCURSEL 0x130B
#define TCM_SETCURSEL 0x130C
#define TCM_ADJUSTRECT 0x1328
#define TCM_GETCURFOCUS 0x132F
#define TCM_SETCURFOCUS 0x1330
#define TCM_GETITEMW 0x133C
#define TCM_SETITEMW 0x133D
#define TCM_INSERTITEMW 0x133E
#define TCN_SELCHANGE (-551)
#define TCN_SELCHANGING (-552)
#define TCIF_TEXT 0x0001
#define TCIF_PARAM 0x0008

struct tcitem_w {               /* TCITEMW */
    UINT mask, state, mask_state;
    WCHAR *text;
    int cap, image;
    LPARAM param;
};

struct tab_item {
    WCHAR *text;
    LPARAM param;
};

struct tabctl {
    struct tab_item *it;
    int n, cur, th;
    HANDLE font;
};

static int tab_width(HANDLE hwnd, struct tabctl *c, int i)
{
    (void)hwnd;
    extern WINAPI BOOL gdi32_GetTextExtentPoint32W(HANDLE, const WCHAR *, int, SIZE *);
    HANDLE dc = user32_GetDC(NULL);
    HANDLE old = gdi32_SelectObject(dc, font_or_default(c->font));
    SIZE sz = {0, 0};
    if (c->it[i].text) gdi32_GetTextExtentPoint32W(dc, c->it[i].text, (int)wn(c->it[i].text), &sz);
    gdi32_SelectObject(dc, old);
    user32_ReleaseDC(NULL, dc);
    return (int)sz.cx + 16;
}

static int tab_select(HANDLE hwnd, struct tabctl *c, int i, int tell)
{
    if (i < 0 || i >= c->n || i == c->cur) return c->cur;
    struct nmhdr h;
    if (tell && notify_parent(hwnd, &h, TCN_SELCHANGING)) return c->cur;
    int old = c->cur;
    c->cur = i;
    user32_InvalidateRect(hwnd, NULL, TRUE);
    if (tell) notify_parent(hwnd, &h, TCN_SELCHANGE);
    return old;
}

static LRESULT WINAPI tab_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct tabctl *c = state_of(hwnd);
    if (msg == WM_NCDESTROY) {
        if (c) {
            for (int i = 0; i < c->n; i++) free(c->it[i].text);
            free(c->it);
            free(c);
            set_state(hwnd, NULL);
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!c) {
        c = calloc(1, sizeof *c);
        if (!c) return msg == WM_CREATE ? -1 : 0;
        c->cur = -1;
        c->th = line_height(NULL) + 8;
        set_state(hwnd, c);
    }
    switch (msg) {
    case WM_SETFONT:
        c->font = (HANDLE)wp;
        c->th = line_height(c->font) + 8;
        return 0;
    case WM_GETFONT:
        return (LRESULT)(uintptr_t)c->font;
    case WM_ERASEBKGND:
        return 1;
    case WM_GETDLGCODE:
        return 0x01;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        fill(dc, 0, 0, rc.right, rc.bottom, user32_GetSysColor(COLOR_BTNFACE));
        fill(dc, 0, c->th, rc.right, c->th + 1, 0xffffff);
        fill(dc, 0, c->th, 1, rc.bottom, 0xffffff);
        fill(dc, rc.right - 1, c->th, rc.right, rc.bottom, 0x808080);
        fill(dc, 0, rc.bottom - 1, rc.right, rc.bottom, 0x808080);
        HANDLE oldf = gdi32_SelectObject(dc, font_or_default(c->font));
        gdi32_SetBkMode(dc, 1);
        gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_WINDOWTEXT));
        int x = 2;
        for (int i = 0; i < c->n; i++) {
            int w = tab_width(hwnd, c, i), up = i == c->cur ? 2 : 0;
            fill(dc, x, 2 - up, x + w, 3 - up, 0xffffff);
            fill(dc, x, 2 - up, x + 1, c->th + (up ? 1 : 0), 0xffffff);
            fill(dc, x + w - 1, 2 - up, x + w, c->th, 0x808080);
            if (up) fill(dc, x + 1, c->th, x + w - 1, c->th + 1, user32_GetSysColor(COLOR_BTNFACE));
            text_in(dc, c->it[i].text, (RECT){x + 8, 2 - up, x + w - 4, c->th}, 0);
            x += w;
        }
        gdi32_SelectObject(dc, oldf);
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = (short)(lp & 0xffff), y = (short)(lp >> 16 & 0xffff);
        if (y > c->th) return 0;
        int left = 2;
        for (int i = 0; i < c->n; i++) {
            int w = tab_width(hwnd, c, i);
            if (x >= left && x < left + w) {
                tab_select(hwnd, c, i, 1);
                break;
            }
            left += w;
        }
        struct nmhdr h;
        notify_parent(hwnd, &h, NM_CLICK);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_LEFT && c->cur > 0) tab_select(hwnd, c, c->cur - 1, 1);
        if (wp == VK_RIGHT && c->cur + 1 < c->n) tab_select(hwnd, c, c->cur + 1, 1);
        return 0;
    case TCM_INSERTITEMW: {
        const struct tcitem_w *ti = (const struct tcitem_w *)(uintptr_t)lp;
        if (!ti) return -1;
        struct tab_item *it = realloc(c->it, (size_t)(c->n + 1) * sizeof *it);
        if (!it) return -1;
        c->it = it;
        int at = (int)wp < 0 || (int)wp > c->n ? c->n : (int)wp;
        memmove(c->it + at + 1, c->it + at, (size_t)(c->n - at) * sizeof *c->it);
        c->it[at] = (struct tab_item){(ti->mask & TCIF_TEXT) ? wdup(ti->text) : NULL, (ti->mask & TCIF_PARAM) ? ti->param : 0};
        c->n++;
        if (c->cur < 0) c->cur = 0;
        else if (c->cur >= at && c->n > 1) c->cur++;
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return at;
    }
    case TCM_SETITEMW:
    case TCM_GETITEMW: {
        struct tcitem_w *ti = (struct tcitem_w *)(uintptr_t)lp;
        int i = (int)wp;
        if (!ti || i < 0 || i >= c->n) return FALSE;
        if (msg == TCM_SETITEMW) {
            if (ti->mask & TCIF_TEXT) {
                free(c->it[i].text);
                c->it[i].text = wdup(ti->text);
            }
            if (ti->mask & TCIF_PARAM) c->it[i].param = ti->param;
            user32_InvalidateRect(hwnd, NULL, TRUE);
        } else {
            if (ti->mask & TCIF_TEXT) wout(ti->text, ti->cap, c->it[i].text);
            if (ti->mask & TCIF_PARAM) ti->param = c->it[i].param;
        }
        return TRUE;
    }
    case TCM_DELETEITEM: {
        int i = (int)wp;
        if (i < 0 || i >= c->n) return FALSE;
        free(c->it[i].text);
        memmove(c->it + i, c->it + i + 1, (size_t)(c->n - i - 1) * sizeof *c->it);
        c->n--;
        if (c->cur >= c->n) c->cur = c->n - 1;
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return TRUE;
    }
    case TCM_DELETEALLITEMS:
        for (int i = 0; i < c->n; i++) free(c->it[i].text);
        c->n = 0;
        c->cur = -1;
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return TRUE;
    case TCM_GETITEMCOUNT:
        return c->n;
    case TCM_GETCURSEL:
    case TCM_GETCURFOCUS:
        return c->cur;
    case TCM_SETCURSEL:
    case TCM_SETCURFOCUS:
        if ((int)wp < 0 || (int)wp >= c->n) return -1;
        return tab_select(hwnd, c, (int)wp, msg == TCM_SETCURFOCUS);
    case TCM_GETITEMRECT: {
        RECT *r = (RECT *)(uintptr_t)lp;
        int i = (int)wp;
        if (!r || i < 0 || i >= c->n) return FALSE;
        int x = 2;
        for (int k = 0; k < i; k++) x += tab_width(hwnd, c, k);
        *r = (RECT){x, 0, x + tab_width(hwnd, c, i), c->th};
        return TRUE;
    }
    case TCM_ADJUSTRECT: {
        /* wp TRUE: the window for a display area, FALSE: the display area of a window */
        RECT *r = (RECT *)(uintptr_t)lp;
        if (!r) return 0;
        if (wp) {
            r->left -= 4;
            r->right += 4;
            r->top -= c->th + 4;
            r->bottom += 4;
        } else {
            r->left += 4;
            r->right -= 4;
            r->top += c->th + 4;
            r->bottom -= 4;
        }
        return 0;
    }
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the track bar and the up-down control: a value in a range ---- */

#define TBM_GETPOS 0x0400
#define TBM_GETRANGEMIN 0x0401
#define TBM_GETRANGEMAX 0x0402
#define TBM_SETPOS 0x0405
#define TBM_SETRANGE 0x0406
#define TBM_SETRANGEMIN 0x0407
#define TBM_SETRANGEMAX 0x0408
#define TBM_SETPAGESIZE 0x0415
#define TBM_SETLINESIZE 0x0417
#define TBM_SETTICFREQ 0x0414
#define TBS_VERT 0x0002

#define UDM_SETRANGE 0x0465
#define UDM_GETRANGE 0x0466
#define UDM_SETPOS 0x0467
#define UDM_GETPOS 0x0468
#define UDM_SETBUDDY 0x0469
#define UDM_GETBUDDY 0x046A
#define UDM_SETRANGE32 0x046F
#define UDM_GETRANGE32 0x0470
#define UDM_SETPOS32 0x0471
#define UDM_GETPOS32 0x0472
#define UDN_DELTAPOS (-722)
#define UDS_SETBUDDYINT 0x0002
#define UDS_AUTOBUDDY 0x0010
#define UDS_HORZ 0x0040

struct ranged {
    int lo, hi, pos, page, line;
    int dragging, up;           /* up-down: which half is pressed */
    HANDLE buddy;
};

static int clampi(int v, int lo, int hi)
{
    if (lo > hi) {
        int t = lo;
        lo = hi;
        hi = t;
    }
    return v < lo ? lo : v > hi ? hi : v;
}

static struct ranged *ranged_of(HANDLE hwnd, int lo, int hi)
{
    struct ranged *r = state_of(hwnd);
    if (!r) {
        r = calloc(1, sizeof *r);
        if (!r) return NULL;
        r->lo = lo;
        r->hi = hi;
        r->page = 10;
        r->line = 1;
        set_state(hwnd, r);
    }
    return r;
}

static int tb_pos_at(HANDLE hwnd, struct ranged *r, int x, int y)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int vert = (style_of(hwnd) & TBS_VERT) != 0;
    int len = (vert ? (int)rc.bottom : (int)rc.right) - 16, at = (vert ? y : x) - 8;
    if (len <= 0 || r->hi == r->lo) return r->lo;
    return clampi(r->lo + (int)((long long)at * (r->hi - r->lo) / len + (r->hi > r->lo ? 0 : 0)), r->lo, r->hi);
}

static void tb_moved(HANDLE hwnd, struct ranged *r, int code)
{
    HANDLE parent = user32_GetParent(hwnd);
    user32_InvalidateRect(hwnd, NULL, TRUE);
    if (parent)
        user32_SendMessageW(parent, (style_of(hwnd) & TBS_VERT) ? WM_VSCROLL : WM_HSCROLL,
                            (WPARAM)(uint16_t)code | (WPARAM)(uint16_t)r->pos << 16, (LPARAM)(uintptr_t)hwnd);
}

static LRESULT WINAPI trackbar_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCDESTROY) {
        free(state_of(hwnd));
        set_state(hwnd, NULL);
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    struct ranged *r = ranged_of(hwnd, 0, 100);
    if (!r) return 0;
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_GETDLGCODE:
        return 0x01;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        fill(dc, 0, 0, rc.right, rc.bottom, user32_GetSysColor(COLOR_BTNFACE));
        int vert = (style_of(hwnd) & TBS_VERT) != 0, len = (vert ? (int)rc.bottom : (int)rc.right) - 16;
        int at = r->hi != r->lo ? 8 + (int)((long long)(r->pos - r->lo) * len / (r->hi - r->lo)) : 8;
        if (vert) {
            int cx = (int)rc.right / 2;
            fill(dc, cx - 2, 8, cx + 2, rc.bottom - 8, 0x808080);
            fill(dc, cx - 8, at - 4, cx + 8, at + 4, 0x404040);
            fill(dc, cx - 7, at - 3, cx + 7, at + 3, 0xe0e0e0);
        } else {
            int cy = (int)rc.bottom / 2;
            fill(dc, 8, cy - 2, rc.right - 8, cy + 2, 0x808080);
            fill(dc, at - 4, cy - 8, at + 4, cy + 8, 0x404040);
            fill(dc, at - 3, cy - 7, at + 3, cy + 7, 0xe0e0e0);
        }
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (user32_GetFocus() != hwnd) user32_SetFocus(hwnd);
        r->dragging = 1;
        {
            extern WINAPI HANDLE user32_SetCapture(HANDLE);
            user32_SetCapture(hwnd);
        }
        /* fall through */
    case WM_MOUSEMOVE:
        if (r->dragging) {
            int p = tb_pos_at(hwnd, r, (short)(lp & 0xffff), (short)(lp >> 16 & 0xffff));
            if (p != r->pos) {
                r->pos = p;
                tb_moved(hwnd, r, 5 /* TB_THUMBTRACK */);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (r->dragging) {
            extern WINAPI BOOL user32_ReleaseCapture(void);
            r->dragging = 0;
            user32_ReleaseCapture();
            tb_moved(hwnd, r, 4 /* TB_THUMBPOSITION */);
            tb_moved(hwnd, r, 8 /* TB_ENDTRACK */);
        }
        return 0;
    case WM_KEYDOWN: {
        int p = r->pos, code = 0;
        switch (wp) {
        case VK_LEFT: case VK_UP: p -= r->line; code = 0; break;
        case VK_RIGHT: case VK_DOWN: p += r->line; code = 1; break;
        case VK_PRIOR: p -= r->page; code = 2; break;
        case VK_NEXT: p += r->page; code = 3; break;
        case VK_HOME: p = r->lo; code = 6; break;
        case VK_END: p = r->hi; code = 7; break;
        default: return 0;
        }
        p = clampi(p, r->lo, r->hi);
        if (p != r->pos) {
            r->pos = p;
            tb_moved(hwnd, r, code);
        }
        return 0;
    }
    case TBM_GETPOS:
        return r->pos;
    case TBM_GETRANGEMIN:
        return r->lo;
    case TBM_GETRANGEMAX:
        return r->hi;
    case TBM_SETPOS:
        r->pos = clampi((int)lp, r->lo, r->hi);
        if (wp) user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case TBM_SETRANGE:
        r->lo = (short)(lp & 0xffff);
        r->hi = (short)(lp >> 16 & 0xffff);
        r->pos = clampi(r->pos, r->lo, r->hi);
        if (wp) user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case TBM_SETRANGEMIN:
    case TBM_SETRANGEMAX:
        if (msg == TBM_SETRANGEMIN) r->lo = (int)lp;
        else r->hi = (int)lp;
        r->pos = clampi(r->pos, r->lo, r->hi);
        if (wp) user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case TBM_SETPAGESIZE: {
        int old = r->page;
        r->page = (int)lp;
        return old;
    }
    case TBM_SETLINESIZE: {
        int old = r->line;
        r->line = (int)lp;
        return old;
    }
    case TBM_SETTICFREQ:
        return 0;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* the buddy (an EDIT) shows the value when UDS_SETBUDDYINT asks */
static void ud_show(HANDLE hwnd, struct ranged *r)
{
    if (!r->buddy || !(style_of(hwnd) & UDS_SETBUDDYINT)) return;
    WCHAR b[16];
    int n = 0, v = r->pos;
    unsigned u = (unsigned)(v < 0 ? -(long long)v : v);
    WCHAR d[12];
    int k = 0;
    do d[k++] = (WCHAR)('0' + u % 10);
    while (u /= 10);
    if (v < 0) b[n++] = '-';
    while (k) b[n++] = d[--k];
    b[n] = 0;
    user32_SendMessageW(r->buddy, WM_SETTEXT, 0, (LPARAM)(uintptr_t)b);
}

static void ud_step(HANDLE hwnd, struct ranged *r, int delta)
{
    /* NMUPDOWN: the header, the position, the change; the parent may say no */
    struct {
        struct nmhdr h;
        int pos, delta;
    } nm = {{0}, r->pos, delta};
    if (notify_parent(hwnd, &nm, UDN_DELTAPOS)) return;
    int lo = r->lo < r->hi ? r->lo : r->hi, hi = r->lo < r->hi ? r->hi : r->lo;
    int dir = r->lo <= r->hi ? 1 : -1;      /* a range from high to low counts down */
    int p = clampi(r->pos + nm.delta * dir, lo, hi);
    if (p == r->pos) return;
    r->pos = p;
    ud_show(hwnd, r);
    HANDLE parent = user32_GetParent(hwnd);
    if (parent)
        user32_SendMessageW(parent, (style_of(hwnd) & UDS_HORZ) ? WM_HSCROLL : WM_VSCROLL,
                            4 /* SB_THUMBPOSITION */ | (WPARAM)(uint16_t)r->pos << 16, (LPARAM)(uintptr_t)hwnd);
}

static LRESULT WINAPI updown_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCDESTROY) {
        free(state_of(hwnd));
        set_state(hwnd, NULL);
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    struct ranged *r = ranged_of(hwnd, 100, 0);
    if (!r) return 0;
    switch (msg) {
    case WM_CREATE:
        if (style_of(hwnd) & UDS_AUTOBUDDY) {
            /* the window made before it */
            extern WINAPI HANDLE user32_GetWindow(HANDLE, UINT);
            r->buddy = user32_GetWindow(hwnd, 3 /* GW_HWNDPREV */);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        int horz = (style_of(hwnd) & UDS_HORZ) != 0;
        int mid = horz ? (int)rc.right / 2 : (int)rc.bottom / 2;
        fill(dc, 0, 0, rc.right, rc.bottom, user32_GetSysColor(COLOR_BTNFACE));
        if (horz) {
            fill(dc, mid, 0, mid + 1, rc.bottom, 0x808080);
        } else {
            fill(dc, 0, mid, rc.right, mid + 1, 0x808080);
            int cx = (int)rc.right / 2;
            for (int k = 0; k < 3; k++) {
                fill(dc, cx - k, mid / 2 - 1 + k, cx + k + 1, mid / 2 + k, 0);
                fill(dc, cx - k, mid + mid / 2 + 1 - k, cx + k + 1, mid + mid / 2 + 2 - k, 0);
            }
        }
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        int horz = (style_of(hwnd) & UDS_HORZ) != 0;
        int x = (short)(lp & 0xffff), y = (short)(lp >> 16 & 0xffff);
        int up = horz ? x >= (int)rc.right / 2 : y < (int)rc.bottom / 2;
        ud_step(hwnd, r, up ? 1 : -1);
        return 0;
    }
    case UDM_SETRANGE:
        r->hi = (short)(lp & 0xffff);
        r->lo = (short)(lp >> 16 & 0xffff);
        return 0;
    case UDM_GETRANGE:
        return (LRESULT)((DWORD)(uint16_t)r->hi | (DWORD)(uint16_t)r->lo << 16);
    case UDM_SETRANGE32:
        r->lo = (int)wp;
        r->hi = (int)lp;
        return 0;
    case UDM_GETRANGE32:
        if (wp) *(int *)(uintptr_t)wp = r->lo;
        if (lp) *(int *)(uintptr_t)lp = r->hi;
        return 0;
    case UDM_SETPOS:
    case UDM_SETPOS32: {
        int old = r->pos;
        r->pos = clampi(msg == UDM_SETPOS ? (short)(lp & 0xffff) : (int)lp, r->lo, r->hi);
        ud_show(hwnd, r);
        return old;
    }
    case UDM_GETPOS:
        return (LRESULT)(uint16_t)r->pos;
    case UDM_GETPOS32:
        if (lp) *(BOOL *)(uintptr_t)lp = FALSE;
        return r->pos;
    case UDM_SETBUDDY: {
        HANDLE old = r->buddy;
        r->buddy = (HANDLE)wp;
        ud_show(hwnd, r);
        return (LRESULT)(uintptr_t)old;
    }
    case UDM_GETBUDDY:
        return (LRESULT)(uintptr_t)r->buddy;
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the classes winrun doesn't draw: a plain face, so a program that makes them goes on ---- */

static LRESULT WINAPI plain_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HANDLE dc = user32_BeginPaint(hwnd, &ps);
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        fill(dc, 0, 0, rc.right, rc.bottom, user32_GetSysColor(COLOR_BTNFACE));
        user32_EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg >= 0x0400 && msg < 0x2000) return 0;      /* the class's own messages: nothing to say */
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- image lists: they count what is put in, and draw nothing yet ---- */

struct imagelist {
    int cx, cy, n;
    COLORREF bk;
};

WINAPI void *comctl32_ImageList_Create(int cx, int cy, UINT flags, int initial, int grow)
{
    (void)flags, (void)initial, (void)grow;
    struct imagelist *il = calloc(1, sizeof *il);
    if (!il) return NULL;
    il->cx = cx;
    il->cy = cy;
    il->bk = 0xFFFFFFFFu;
    return il;
}

WINAPI BOOL comctl32_ImageList_Destroy(void *h)
{
    free(h);
    return TRUE;
}

WINAPI int comctl32_ImageList_Add(void *h, HANDLE bitmap, HANDLE mask)
{
    struct imagelist *il = h;
    (void)mask;
    if (!il) return -1;
    int count = 1;
    if (bitmap) {
        /* a strip of images: as many as its width holds */
        extern WINAPI int gdi32_GetObjectW(HANDLE, int, void *);
        struct {
            LONG type, width, height, stride;
            WORD planes, bits;
            void *bits_p;
        } bm;
        if (gdi32_GetObjectW(bitmap, sizeof bm, &bm) && il->cx > 0 && bm.width >= il->cx) count = (int)bm.width / il->cx;
    }
    int first = il->n;
    il->n += count;
    return first;
}

WINAPI int comctl32_ImageList_AddMasked(void *h, HANDLE bitmap, COLORREF mask)
{
    (void)mask;
    return comctl32_ImageList_Add(h, bitmap, NULL);
}

WINAPI int comctl32_ImageList_ReplaceIcon(void *h, int i, HANDLE icon)
{
    struct imagelist *il = h;
    (void)icon;
    if (!il) return -1;
    if (i < 0 || i >= il->n) return il->n++;
    return i;
}

WINAPI int comctl32_ImageList_GetImageCount(void *h) { return h ? ((struct imagelist *)h)->n : 0; }

WINAPI BOOL comctl32_ImageList_SetImageCount(void *h, UINT n)
{
    if (!h) return FALSE;
    ((struct imagelist *)h)->n = (int)n;
    return TRUE;
}

WINAPI BOOL comctl32_ImageList_Remove(void *h, int i)
{
    struct imagelist *il = h;
    if (!il) return FALSE;
    if (i < 0) il->n = 0;
    else if (i < il->n) il->n--;
    return TRUE;
}

WINAPI COLORREF comctl32_ImageList_SetBkColor(void *h, COLORREF c)
{
    struct imagelist *il = h;
    if (!il) return 0xFFFFFFFFu;
    COLORREF old = il->bk;
    il->bk = c;
    return old;
}

WINAPI COLORREF comctl32_ImageList_GetBkColor(void *h) { return h ? ((struct imagelist *)h)->bk : 0xFFFFFFFFu; }

WINAPI BOOL comctl32_ImageList_GetIconSize(void *h, int *cx, int *cy)
{
    struct imagelist *il = h;
    if (!il) return FALSE;
    if (cx) *cx = il->cx;
    if (cy) *cy = il->cy;
    return TRUE;
}

WINAPI BOOL comctl32_ImageList_SetIconSize(void *h, int cx, int cy)
{
    struct imagelist *il = h;
    if (!il) return FALSE;
    il->cx = cx;
    il->cy = cy;
    il->n = 0;
    return TRUE;
}

WINAPI BOOL comctl32_ImageList_Draw(void *h, int i, HANDLE dc, int x, int y, UINT style)
{
    (void)i, (void)dc, (void)x, (void)y, (void)style;
    return h != NULL;
}

WINAPI BOOL comctl32_ImageList_DrawEx(void *h, int i, HANDLE dc, int x, int y, int dx, int dy, COLORREF bk,
                                      COLORREF fg, UINT style)
{
    (void)i, (void)dc, (void)x, (void)y, (void)dx, (void)dy, (void)bk, (void)fg, (void)style;
    return h != NULL;
}

WINAPI HANDLE comctl32_ImageList_GetIcon(void *h, int i, UINT flags)
{
    (void)h, (void)i, (void)flags;
    return NULL;
}

/* ---- the classes ---- */

void comctl_register(void)
{
    gui_builtin_class("SysListView32", listview_proc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("SysTreeView32", treeview_proc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("msctls_statusbar32", statusbar_proc, COLOR_BTNFACE, 0);
    gui_builtin_class("SysTabControl32", tab_proc, COLOR_BTNFACE, 0);
    gui_builtin_class("msctls_trackbar32", trackbar_proc, COLOR_BTNFACE, 0);
    gui_builtin_class("msctls_updown32", updown_proc, COLOR_BTNFACE, 0);
    static const char *const plain[] = {
        "ToolbarWindow32", "ReBarWindow32", "SysHeader32", "tooltips_class32", "SysLink", "SysDateTimePick32",
        "SysMonthCal32", "SysIPAddress32", "SysAnimate32", "msctls_hotkey32", "SysPager", "ComboBoxEx32",
        "NativeFontCtl", "Button_Split",
    };
    for (size_t i = 0; i < sizeof plain / sizeof *plain; i++) gui_builtin_class(plain[i], plain_proc, COLOR_BTNFACE, 0);
}
