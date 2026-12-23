/*
 * controls.c: the standard controls winrun draws itself: EDIT (one line
 * and many, passwords, numbers, read-only, the clipboard, one level of
 * undo), LISTBOX (sorted, multiple selection, owner-drawn), COMBOBOX
 * (simple, drop-down with an edit, drop-down list), and the rich edit
 * classes as a multi-line EDIT.  BUTTON, STATIC and msctls_progress32 are
 * in gui.c.
 *
 * They are made of what a program could call itself: their state hangs
 * on the window (gui_ctl), they draw with GDI in WM_PAINT and tell the
 * parent what happened with WM_COMMAND (EN_CHANGE, LBN_SELCHANGE,
 * CBN_SELCHANGE...), as Windows' own do.  Text typed with an input method
 * (Korean, for one) comes as WM_CHAR like any other, and goes in whole.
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
#define WM_ENABLE 0x000A
#define WM_SETREDRAW 0x000B
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_GETTEXTLENGTH 0x000E
#define WM_PAINT 0x000F
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_DRAWITEM 0x002B
#define WM_MEASUREITEM 0x002C
#define WM_SETFONT 0x0030
#define WM_GETFONT 0x0031
#define WM_NCDESTROY 0x0082
#define WM_GETDLGCODE 0x0087
#define WM_KEYDOWN 0x0100
#define WM_CHAR 0x0102
#define WM_COMMAND 0x0111
#define WM_CTLCOLOREDIT 0x0133
#define WM_CTLCOLORLISTBOX 0x0134
#define WM_CTLCOLORSTATIC 0x0138
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_MOUSEWHEEL 0x020A
#define WM_CAPTURECHANGED 0x0215
#define WM_IME_CHAR 0x0286
#define WM_CUT 0x0300
#define WM_COPY 0x0301
#define WM_PASTE 0x0302
#define WM_CLEAR 0x0303
#define WM_UNDO 0x0304

#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_DISABLED 0x08000000u
#define WS_BORDER 0x00800000u
#define WS_VSCROLL 0x00200000u
#define WS_POPUP 0x80000000u
#define WS_EX_TOOLWINDOW 0x00000080u
#define WS_EX_TOPMOST 0x00000008u

#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_DELETE 0x2E
#define VK_F4 0x73

#define COLOR_WINDOW 5
#define COLOR_WINDOWTEXT 8
#define COLOR_HIGHLIGHT 13
#define COLOR_HIGHLIGHTTEXT 14
#define COLOR_BTNFACE 15
#define COLOR_GRAYTEXT 17

#define GWL_STYLE (-16)
#define GWL_ID (-12)
#define CF_UNICODETEXT 13
#define CS_DBLCLKS 0x0008

extern WINAPI HANDLE user32_BeginPaint(HANDLE, PAINTSTRUCT *);
extern WINAPI BOOL user32_EndPaint(HANDLE, const PAINTSTRUCT *);
extern WINAPI HANDLE user32_GetDC(HANDLE);
extern WINAPI int user32_ReleaseDC(HANDLE, HANDLE);
extern WINAPI LRESULT user32_DefWindowProcW(HANDLE, UINT, WPARAM, LPARAM);
extern WINAPI LRESULT user32_SendMessageW(HANDLE, UINT, WPARAM, LPARAM);
extern WINAPI BOOL user32_InvalidateRect(HANDLE, const RECT *, BOOL);
extern WINAPI HANDLE user32_GetParent(HANDLE);
extern WINAPI LONG user32_GetWindowLongW(HANDLE, int);
extern WINAPI LONG_PTR user32_GetWindowLongPtrW(HANDLE, int);
extern WINAPI BOOL user32_GetClientRect(HANDLE, RECT *);
extern WINAPI BOOL user32_GetWindowRect(HANDLE, RECT *);
extern WINAPI HANDLE user32_SetFocus(HANDLE);
extern WINAPI HANDLE user32_GetFocus(void);
extern WINAPI HANDLE user32_SetCapture(HANDLE);
extern WINAPI BOOL user32_ReleaseCapture(void);
extern WINAPI HANDLE user32_GetCapture(void);
extern WINAPI short user32_GetKeyState(int);
extern WINAPI DWORD user32_GetSysColor(int);
extern WINAPI HANDLE user32_GetSysColorBrush(int);
extern WINAPI BOOL user32_CreateCaret(HANDLE, HANDLE, int, int);
extern WINAPI BOOL user32_DestroyCaret(void);
extern WINAPI BOOL user32_SetCaretPos(int, int);
extern WINAPI BOOL user32_OpenClipboard(HANDLE);
extern WINAPI BOOL user32_CloseClipboard(void);
extern WINAPI BOOL user32_EmptyClipboard(void);
extern WINAPI HANDLE user32_SetClipboardData(UINT, HANDLE);
extern WINAPI HANDLE user32_GetClipboardData(UINT);
extern WINAPI HANDLE user32_CreateWindowExW(DWORD, const WCHAR *, const WCHAR *, DWORD, int, int, int, int, HANDLE,
                                           HANDLE, HANDLE, void *);
extern WINAPI BOOL user32_DestroyWindow(HANDLE);
extern WINAPI BOOL user32_ShowWindow(HANDLE, int);
extern WINAPI BOOL user32_MoveWindow(HANDLE, int, int, int, int, BOOL);
extern WINAPI BOOL user32_IsWindowVisible(HANDLE);
extern WINAPI BOOL user32_ClientToScreen(HANDLE, POINT *);
extern WINAPI BOOL user32_ScreenToClient(HANDLE, POINT *);
extern WINAPI BOOL user32_DrawFocusRect(HANDLE, const RECT *);
extern WINAPI int user32_FillRect(HANDLE, const RECT *, HANDLE);
extern WINAPI HANDLE gdi32_SelectObject(HANDLE, HANDLE);
extern WINAPI HANDLE gdi32_GetStockObject(int);
extern WINAPI COLORREF gdi32_SetTextColor(HANDLE, COLORREF);
extern WINAPI COLORREF gdi32_SetBkColor(HANDLE, COLORREF);
extern WINAPI int gdi32_SetBkMode(HANDLE, int);
extern WINAPI BOOL gdi32_TextOutW(HANDLE, int, int, const WCHAR *, int);
extern WINAPI BOOL gdi32_GetTextExtentPoint32W(HANDLE, const WCHAR *, int, SIZE *);
extern WINAPI BOOL gdi32_GetTextMetricsW(HANDLE, void *);
extern WINAPI HANDLE gdi32_CreateSolidBrush(COLORREF);
extern WINAPI BOOL gdi32_DeleteObject(HANDLE);
extern WINAPI BOOL gdi32_PatBlt(HANDLE, int, int, int, int, DWORD);
extern WINAPI void *k32_GlobalAlloc(UINT, SIZE_T);
extern WINAPI void *k32_GlobalLock(void *);
extern WINAPI BOOL k32_GlobalUnlock(void *);
extern WINAPI void *k32_GlobalFree(void *);
extern WINAPI SIZE_T k32_GlobalSize(void *);

/* ---- what the controls share ---- */

static void notify(HANDLE hwnd, int code)
{
    HANDLE parent = user32_GetParent(hwnd);
    if (!parent) return;
    WPARAM id = (WPARAM)(uint16_t)user32_GetWindowLongW(hwnd, GWL_ID);
    user32_SendMessageW(parent, WM_COMMAND, id | (WPARAM)(uint16_t)code << 16, (LPARAM)(uintptr_t)hwnd);
}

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

static int text_w(HANDLE dc, const WCHAR *s, int n)
{
    SIZE sz = {0, 0};
    if (n <= 0) return 0;
    gdi32_GetTextExtentPoint32W(dc, s, n, &sz);
    return (int)sz.cx;
}

static size_t wn(const WCHAR *s) { return s ? wlen(s) : 0; }

static WCHAR wlower(WCHAR c)
{
    if (c >= 'A' && c <= 'Z') return (WCHAR)(c + 32);
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return (WCHAR)(c + 32);
    return c;
}

/* case-insensitive: <0, 0, >0 (n < 0: whole strings; else the first n of a, a prefix of b) */
static int wcmpi(const WCHAR *a, const WCHAR *b, int n)
{
    for (int i = 0; n < 0 || i < n; i++) {
        WCHAR x = wlower(a[i]), y = wlower(b[i]);
        if (x != y) return (int)x - (int)y;
        if (!x) return 0;
    }
    return 0;
}

static WCHAR *wdup(const WCHAR *s, size_t n)
{
    WCHAR *d = malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    if (n) memcpy(d, s, n * sizeof *d);
    d[n] = 0;
    return d;
}

/* the background brush and colours the parent picks (WM_CTLCOLOR...), or the system's */
static HANDLE ctl_colors(HANDLE hwnd, HANDLE dc, UINT msg, int face)
{
    gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_WINDOWTEXT));
    gdi32_SetBkColor(dc, user32_GetSysColor(face ? COLOR_BTNFACE : COLOR_WINDOW));
    HANDLE parent = user32_GetParent(hwnd);
    HANDLE br = parent ? (HANDLE)(intptr_t)user32_SendMessageW(parent, msg, (WPARAM)(uintptr_t)dc,
                                                               (LPARAM)(uintptr_t)hwnd) : NULL;
    return br ? br : user32_GetSysColorBrush(face ? COLOR_BTNFACE : COLOR_WINDOW);
}

static void fill(HANDLE dc, int l, int t, int r, int b, COLORREF c)
{
    HANDLE br = gdi32_CreateSolidBrush(c);
    RECT rc = {l, t, r, b};
    user32_FillRect(dc, &rc, br);
    gdi32_DeleteObject(br);
}

/* the clipboard's text, or NULL (malloc'd) */
static WCHAR *clip_get(HANDLE hwnd)
{
    WCHAR *r = NULL;
    if (!user32_OpenClipboard(hwnd)) return NULL;
    HANDLE h = user32_GetClipboardData(CF_UNICODETEXT);
    const WCHAR *p = h ? k32_GlobalLock(h) : NULL;
    if (p) {
        size_t cap = k32_GlobalSize(h) / sizeof(WCHAR), n = 0;
        while (n < cap && p[n]) n++;
        r = wdup(p, n);
        k32_GlobalUnlock(h);
    }
    user32_CloseClipboard();
    return r;
}

static void clip_put(HANDLE hwnd, const WCHAR *s, size_t n)
{
    if (!user32_OpenClipboard(hwnd)) return;
    user32_EmptyClipboard();
    void *g = k32_GlobalAlloc(2 /* GMEM_MOVEABLE */, (n + 1) * sizeof(WCHAR));
    WCHAR *p = g ? k32_GlobalLock(g) : NULL;
    if (p) {
        memcpy(p, s, n * sizeof(WCHAR));
        p[n] = 0;
        k32_GlobalUnlock(g);
        if (!user32_SetClipboardData(CF_UNICODETEXT, g)) k32_GlobalFree(g);
    }
    user32_CloseClipboard();
}

/* ---- EDIT ---- */

#define ES_CENTER 0x0001
#define ES_RIGHT 0x0002
#define ES_MULTILINE 0x0004
#define ES_UPPERCASE 0x0008
#define ES_LOWERCASE 0x0010
#define ES_PASSWORD 0x0020
#define ES_AUTOHSCROLL 0x0080
#define ES_NOHIDESEL 0x0100
#define ES_READONLY 0x0800
#define ES_NUMBER 0x2000

#define EM_GETSEL 0x00B0
#define EM_SETSEL 0x00B1
#define EM_GETRECT 0x00B2
#define EM_SETRECT 0x00B3
#define EM_SETRECTNP 0x00B4
#define EM_SCROLL 0x00B5
#define EM_LINESCROLL 0x00B6
#define EM_SCROLLCARET 0x00B7
#define EM_GETMODIFY 0x00B8
#define EM_SETMODIFY 0x00B9
#define EM_GETLINECOUNT 0x00BA
#define EM_LINEINDEX 0x00BB
#define EM_LINELENGTH 0x00C1
#define EM_REPLACESEL 0x00C2
#define EM_GETLINE 0x00C4
#define EM_LIMITTEXT 0x00C5
#define EM_CANUNDO 0x00C6
#define EM_UNDO 0x00C7
#define EM_LINEFROMCHAR 0x00C9
#define EM_SETPASSWORDCHAR 0x00CC
#define EM_EMPTYUNDOBUFFER 0x00CD
#define EM_GETFIRSTVISIBLELINE 0x00CE
#define EM_SETREADONLY 0x00CF
#define EM_GETPASSWORDCHAR 0x00D2
#define EM_SETMARGINS 0x00D3
#define EM_GETMARGINS 0x00D4
#define EM_GETLIMITTEXT 0x00D5
#define EM_POSFROMCHAR 0x00D6
#define EM_CHARFROMPOS 0x00D7
#define EM_SETCUEBANNER 0x1501
#define EM_GETCUEBANNER 0x1502
/* rich edit's that make sense here */
#define EM_EXLIMITTEXT 0x0435
#define EM_EXGETSEL 0x0434
#define EM_EXSETSEL 0x0437
#define EM_GETTEXTRANGE 0x044B
#define EM_SETBKGNDCOLOR 0x0443
#define EM_SETEVENTMASK 0x0445
#define EM_GETEVENTMASK 0x043B
#define EM_SETCHARFORMAT 0x0444
#define EM_GETCHARFORMAT 0x043A
#define EM_SETPARAFORMAT 0x0447
#define EM_AUTOURLDETECT 0x045B
#define EM_GETTEXTLENGTHEX 0x045F
#define EM_SETTEXTEX 0x0461

#define EN_SETFOCUS 0x0100
#define EN_KILLFOCUS 0x0200
#define EN_CHANGE 0x0300
#define EN_UPDATE 0x0400
#define EN_MAXTEXT 0x0501

struct line {
    int start, len;             /* in the text; the line break after it is not counted */
};

struct edit {
    WCHAR *t;
    int n, cap;
    int anchor, caret;          /* the selection: from anchor to caret */
    int limit;
    int xoff;                   /* one line: how far it is scrolled to the left, in pixels */
    int top;                    /* many lines: the first one shown */
    HANDLE font;
    int lh;
    WCHAR pw;                   /* a password's character */
    int modified, focus, dragging, rich;
    int lmargin, rmargin;
    COLORREF bg;                /* rich edit's background, or ~0 */
    WCHAR *cue;
    WCHAR *undo;                /* the text before the last change, and its selection */
    int undo_n, undo_anchor, undo_caret, can_undo;
    struct line *lines;
    int nlines, lines_ok;
};

static struct edit *edit_of(HANDLE hwnd)
{
    void **p = gui_ctl(hwnd);
    return p ? *p : NULL;
}

static DWORD style_of(HANDLE hwnd) { return (DWORD)user32_GetWindowLongW(hwnd, GWL_STYLE); }

static int multi(HANDLE hwnd) { return (style_of(hwnd) & ES_MULTILINE) != 0; }

/* the text as shown: itself, or as many password characters (buf: room for n) */
static const WCHAR *shown(struct edit *e, int start, int n, WCHAR *buf)
{
    if (!e->pw) return e->t + start;
    for (int i = 0; i < n; i++) buf[i] = e->pw;
    return buf;
}

static int width_of(struct edit *e, HANDLE dc, int start, int n)
{
    if (n <= 0) return 0;
    if (!e->pw) return text_w(dc, e->t + start, n);
    WCHAR *b = malloc((size_t)n * sizeof *b);
    if (!b) return 0;
    int w = text_w(dc, shown(e, start, n, b), n);
    free(b);
    return w;
}

static HANDLE edit_dc(struct edit *e)
{
    HANDLE dc = user32_GetDC(NULL);
    gdi32_SelectObject(dc, font_or_default(e->font));
    return dc;
}

/* the lines: at line breaks, and, in a multi-line edit without ES_AUTOHSCROLL, at the width */
static void edit_lines(HANDLE hwnd, struct edit *e)
{
    if (e->lines_ok) return;
    free(e->lines);
    e->lines = NULL;
    e->nlines = 0;
    int cap = 0;
    DWORD st = style_of(hwnd);
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int width = (int)(rc.right - rc.left) - e->lmargin - e->rmargin;
    int wrap = (st & ES_MULTILINE) && !(st & ES_AUTOHSCROLL) && width > 8;
    HANDLE dc = wrap ? edit_dc(e) : NULL;
    int i = 0;
    for (;;) {
        int s = i;
        while (i < e->n && e->t[i] != '\n' && e->t[i] != '\r') i++;
        if (!(st & ES_MULTILINE)) i = e->n;         /* one line holds everything */
        int end = i;
        /* the paragraph [s, end), wrapped */
        int ls = s;
        do {
            int le = end;
            if (wrap && width_of(e, dc, ls, end - ls) > width) {
                /* the longest piece that fits, broken after a space if there is one */
                int lo = ls + 1, hi = end;
                while (lo < hi) {
                    int mid = (lo + hi + 1) / 2;
                    if (width_of(e, dc, ls, mid - ls) <= width) lo = mid;
                    else hi = mid - 1;
                }
                le = lo;
                for (int k = le; k > ls + 1; k--)
                    if (e->t[k - 1] == ' ') {
                        le = k;
                        break;
                    }
            }
            if (e->nlines == cap) {
                cap = cap ? cap * 2 : 16;
                struct line *nl = realloc(e->lines, (size_t)cap * sizeof *nl);
                if (!nl) break;
                e->lines = nl;
            }
            e->lines[e->nlines++] = (struct line){ls, le - ls};
            ls = le;
        } while (ls < end);
        if (i >= e->n) break;
        if (e->t[i] == '\r' && i + 1 < e->n && e->t[i + 1] == '\n') i += 2;
        else i++;
        if (i >= e->n) {                            /* a break at the very end: an empty last line */
            if (e->nlines == cap) {
                struct line *nl = realloc(e->lines, (size_t)(cap + 1) * sizeof *nl);
                if (!nl) break;
                e->lines = nl;
                cap++;
            }
            e->lines[e->nlines++] = (struct line){e->n, 0};
            break;
        }
    }
    if (!e->nlines) {
        e->lines = malloc(sizeof *e->lines);
        if (e->lines) e->lines[e->nlines++] = (struct line){0, 0};
    }
    if (dc) user32_ReleaseDC(NULL, dc);
    e->lines_ok = 1;
}

static int line_of(HANDLE hwnd, struct edit *e, int idx)
{
    edit_lines(hwnd, e);
    for (int l = 0; l < e->nlines; l++) {
        int next = l + 1 < e->nlines ? e->lines[l + 1].start : e->n + 1;
        if (idx < next) {
            /* past a wrapped line's end: the start of the next */
            if (idx > e->lines[l].start + e->lines[l].len && l + 1 < e->nlines && next == idx) return l + 1;
            return l;
        }
    }
    return e->nlines ? e->nlines - 1 : 0;
}

static int line_x0(HANDLE hwnd, struct edit *e, HANDLE dc, int l)
{
    DWORD st = style_of(hwnd);
    int x = e->lmargin;
    if (!(st & ES_MULTILINE) && (st & (ES_CENTER | ES_RIGHT))) {
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        int room = (int)rc.right - e->lmargin - e->rmargin, w = width_of(e, dc, e->lines[l].start, e->lines[l].len);
        if (w < room) x += (st & ES_RIGHT) ? room - w : (room - w) / 2;
    }
    return x - e->xoff;
}

/* where character idx is drawn, in client coordinates */
static POINT pos_of(HANDLE hwnd, struct edit *e, int idx)
{
    int l = line_of(hwnd, e, idx);
    HANDLE dc = edit_dc(e);
    struct line *ln = &e->lines[l];
    int k = idx - ln->start;
    if (k > ln->len) k = ln->len;
    if (k < 0) k = 0;
    POINT p = {line_x0(hwnd, e, dc, l) + width_of(e, dc, ln->start, k), (l - e->top) * e->lh + 1};
    user32_ReleaseDC(NULL, dc);
    return p;
}

/* the character nearest a point */
static int index_at(HANDLE hwnd, struct edit *e, int x, int y)
{
    edit_lines(hwnd, e);
    int l = multi(hwnd) ? e->top + (y >= 0 ? y / e->lh : -1) : 0;
    if (l < 0) l = 0;
    if (l >= e->nlines) l = e->nlines - 1;
    struct line *ln = &e->lines[l];
    HANDLE dc = edit_dc(e);
    int x0 = line_x0(hwnd, e, dc, l), best = ln->start, prev = x0;
    for (int k = 1; k <= ln->len; k++) {
        int cx = x0 + width_of(e, dc, ln->start, k);
        if (x < (prev + cx) / 2) break;
        best = ln->start + k;
        prev = cx;
    }
    user32_ReleaseDC(NULL, dc);
    return best;
}

static void edit_redraw(HANDLE hwnd) { user32_InvalidateRect(hwnd, NULL, TRUE); }

/* scroll so the caret shows, and tell the caret where it is */
static void edit_show_caret(HANDLE hwnd, struct edit *e)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int width = (int)rc.right - e->lmargin - e->rmargin, rows = (int)rc.bottom / (e->lh ? e->lh : 16);
    if (rows < 1) rows = 1;
    if (multi(hwnd)) {
        int l = line_of(hwnd, e, e->caret);
        if (l < e->top) e->top = l;
        if (l >= e->top + rows) e->top = l - rows + 1;
    }
    POINT p = pos_of(hwnd, e, e->caret);
    if (p.x - e->lmargin > width) e->xoff += p.x - e->lmargin - width + width / 3;
    else if (p.x < e->lmargin) e->xoff -= e->lmargin - p.x + width / 3;
    if (e->xoff < 0) e->xoff = 0;
    p = pos_of(hwnd, e, e->caret);
    if (e->focus) user32_SetCaretPos(p.x, p.y);
}

static void edit_changed(HANDLE hwnd, struct edit *e, int tell)
{
    e->lines_ok = 0;
    e->modified = 1;
    edit_show_caret(hwnd, e);
    edit_redraw(hwnd);
    if (tell) {
        notify(hwnd, EN_UPDATE);
        notify(hwnd, EN_CHANGE);
    }
}

static void keep_undo(struct edit *e)
{
    free(e->undo);
    e->undo = wdup(e->t ? e->t : (const WCHAR *)u"", (size_t)e->n);
    e->undo_n = e->n;
    e->undo_anchor = e->anchor;
    e->undo_caret = e->caret;
    e->can_undo = e->undo != NULL;
}

static int sel_lo(struct edit *e) { return e->anchor < e->caret ? e->anchor : e->caret; }
static int sel_hi(struct edit *e) { return e->anchor < e->caret ? e->caret : e->anchor; }

/* put s (n characters) in place of the selection; 0 if none of it fit */
static int edit_replace(HANDLE hwnd, struct edit *e, const WCHAR *s, int n, int undoable)
{
    DWORD st = style_of(hwnd);
    int lo = sel_lo(e), hi = sel_hi(e);
    /* a one-line edit takes the first line only */
    if (!(st & ES_MULTILINE))
        for (int i = 0; i < n; i++)
            if (s[i] == '\r' || s[i] == '\n') {
                n = i;
                break;
            }
    int room = e->limit - (e->n - (hi - lo));
    int maxed = 0;
    if (n > room) {
        n = room > 0 ? room : 0;
        maxed = 1;
    }
    if (n == 0 && lo == hi) {
        if (maxed) notify(hwnd, EN_MAXTEXT);
        return 0;
    }
    if (undoable) keep_undo(e);
    int nn = e->n - (hi - lo) + n;
    if (nn + 1 > e->cap) {
        int cap = nn + 64;
        WCHAR *t = realloc(e->t, (size_t)cap * sizeof *t);
        if (!t) return 0;
        e->t = t;
        e->cap = cap;
    }
    memmove(e->t + lo + n, e->t + hi, (size_t)(e->n - hi) * sizeof *e->t);
    for (int i = 0; i < n; i++) {
        WCHAR c = s[i];
        if (st & ES_UPPERCASE) c = c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c;
        if (st & ES_LOWERCASE) c = wlower(c);
        e->t[lo + i] = c;
    }
    e->n = nn;
    e->t[e->n] = 0;
    e->anchor = e->caret = lo + n;
    if (maxed) notify(hwnd, EN_MAXTEXT);
    return 1;
}

static void edit_set_text(HANDLE hwnd, struct edit *e, const WCHAR *s)
{
    e->anchor = 0;
    e->caret = e->n;
    int keep = e->limit;
    e->limit = 0x7ffffffe;              /* WM_SETTEXT isn't held to the limit */
    edit_replace(hwnd, e, s ? s : (const WCHAR *)u"", (int)wn(s), 0);
    e->limit = keep;
    e->anchor = e->caret = 0;
    e->xoff = 0;
    e->top = 0;
    e->can_undo = 0;
    edit_changed(hwnd, e, 1);
    e->modified = 0;
}

static int word_char(WCHAR c) { return c > ' ' && !(c >= '!' && c <= '/') && !(c >= ':' && c <= '@'); }

static int word_left(struct edit *e, int i)
{
    while (i > 0 && !word_char(e->t[i - 1])) i--;
    while (i > 0 && word_char(e->t[i - 1])) i--;
    return i;
}

static int word_right(struct edit *e, int i)
{
    while (i < e->n && word_char(e->t[i])) i++;
    while (i < e->n && !word_char(e->t[i])) i++;
    return i;
}

/* a line break before idx takes two characters when it is \r\n */
static int step_left(struct edit *e, int i)
{
    if (i >= 2 && e->t[i - 1] == '\n' && e->t[i - 2] == '\r') return i - 2;
    return i > 0 ? i - 1 : 0;
}

static int step_right(struct edit *e, int i)
{
    if (i + 1 < e->n && e->t[i] == '\r' && e->t[i + 1] == '\n') return i + 2;
    return i < e->n ? i + 1 : e->n;
}

static void edit_move(HANDLE hwnd, struct edit *e, int to, int extend)
{
    e->caret = to;
    if (!extend) e->anchor = to;
    edit_show_caret(hwnd, e);
    edit_redraw(hwnd);
}

static void edit_copy(HANDLE hwnd, struct edit *e)
{
    if (e->pw || sel_lo(e) == sel_hi(e)) return;   /* a password isn't copied */
    clip_put(hwnd, e->t + sel_lo(e), (size_t)(sel_hi(e) - sel_lo(e)));
}

static int edit_writable(HANDLE hwnd) { return !(style_of(hwnd) & (ES_READONLY | WS_DISABLED)); }

static void edit_key(HANDLE hwnd, struct edit *e, WPARAM vk)
{
    int shift = user32_GetKeyState(VK_SHIFT) < 0, ctrl = user32_GetKeyState(VK_CONTROL) < 0;
    edit_lines(hwnd, e);
    switch (vk) {
    case VK_LEFT:
        if (!shift && sel_lo(e) != sel_hi(e)) edit_move(hwnd, e, sel_lo(e), 0);
        else edit_move(hwnd, e, ctrl ? word_left(e, e->caret) : step_left(e, e->caret), shift);
        break;
    case VK_RIGHT:
        if (!shift && sel_lo(e) != sel_hi(e)) edit_move(hwnd, e, sel_hi(e), 0);
        else edit_move(hwnd, e, ctrl ? word_right(e, e->caret) : step_right(e, e->caret), shift);
        break;
    case VK_HOME:
        edit_move(hwnd, e, ctrl ? 0 : e->lines[line_of(hwnd, e, e->caret)].start, shift);
        break;
    case VK_END: {
        struct line *ln = &e->lines[line_of(hwnd, e, e->caret)];
        edit_move(hwnd, e, ctrl ? e->n : ln->start + ln->len, shift);
        break;
    }
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT: {
        if (!multi(hwnd)) {
            if (vk == VK_UP) edit_move(hwnd, e, step_left(e, e->caret), shift);
            if (vk == VK_DOWN) edit_move(hwnd, e, step_right(e, e->caret), shift);
            break;
        }
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        int page = (int)rc.bottom / e->lh;
        int by = vk == VK_UP ? -1 : vk == VK_DOWN ? 1 : vk == VK_PRIOR ? -(page > 1 ? page : 1) : (page > 1 ? page : 1);
        POINT p = pos_of(hwnd, e, e->caret);
        int l = line_of(hwnd, e, e->caret) + by;
        if (l < 0) l = 0;
        if (l >= e->nlines) l = e->nlines - 1;
        if (vk == VK_PRIOR || vk == VK_NEXT) e->top += by;
        if (e->top > e->nlines - 1) e->top = e->nlines - 1;
        if (e->top < 0) e->top = 0;
        edit_move(hwnd, e, index_at(hwnd, e, p.x, (l - e->top) * e->lh + e->lh / 2), shift);
        break;
    }
    case VK_DELETE:
        if (!edit_writable(hwnd)) break;
        if (shift) {                    /* Shift+Delete: cut */
            edit_copy(hwnd, e);
        } else if (sel_lo(e) == sel_hi(e)) {
            e->caret = ctrl ? word_right(e, e->caret) : step_right(e, e->caret);
        }
        if (edit_replace(hwnd, e, NULL, 0, 1)) edit_changed(hwnd, e, 1);
        break;
    }
}

static void edit_char(HANDLE hwnd, struct edit *e, WCHAR c)
{
    DWORD st = style_of(hwnd);
    switch (c) {
    case 1:                             /* Ctrl+A */
        e->anchor = 0;
        edit_move(hwnd, e, e->n, 1);
        return;
    case 3:                             /* Ctrl+C */
        edit_copy(hwnd, e);
        return;
    case 0x16:                          /* Ctrl+V */
        user32_SendMessageW(hwnd, WM_PASTE, 0, 0);
        return;
    case 0x18:                          /* Ctrl+X */
        user32_SendMessageW(hwnd, WM_CUT, 0, 0);
        return;
    case 0x1a:                          /* Ctrl+Z */
        user32_SendMessageW(hwnd, WM_UNDO, 0, 0);
        return;
    }
    if (!edit_writable(hwnd)) return;
    if (c == VK_BACK) {
        if (sel_lo(e) == sel_hi(e)) e->anchor = step_left(e, e->caret);
        if (edit_replace(hwnd, e, NULL, 0, 1)) edit_changed(hwnd, e, 1);
        return;
    }
    if (c == 0x7f) {                    /* Ctrl+Backspace: the word before */
        if (sel_lo(e) == sel_hi(e)) e->anchor = word_left(e, e->caret);
        if (edit_replace(hwnd, e, NULL, 0, 1)) edit_changed(hwnd, e, 1);
        return;
    }
    if (c == '\r' || c == '\n') {
        if (!(st & ES_MULTILINE)) return;
        if (edit_replace(hwnd, e, (const WCHAR *)u"\r\n", 2, 1)) edit_changed(hwnd, e, 1);
        return;
    }
    if (c == '\t' && !(st & ES_MULTILINE)) return;
    if (c < ' ' && c != '\t') return;
    if ((st & ES_NUMBER) && !(c >= '0' && c <= '9')) return;
    if (edit_replace(hwnd, e, &c, 1, 1)) edit_changed(hwnd, e, 1);
}

static void edit_paint(HANDLE hwnd, struct edit *e)
{
    PAINTSTRUCT ps;
    HANDLE dc = user32_BeginPaint(hwnd, &ps);
    DWORD st = style_of(hwnd);
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int face = (st & (ES_READONLY | WS_DISABLED)) != 0;
    HANDLE br = ctl_colors(hwnd, dc, face ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT, face);
    if (e->bg != (COLORREF)~0u) {
        HANDLE b = gdi32_CreateSolidBrush(e->bg);
        user32_FillRect(dc, &rc, b);
        gdi32_DeleteObject(b);
    } else {
        user32_FillRect(dc, &rc, br);
    }
    if (st & WS_DISABLED) gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_GRAYTEXT));
    HANDLE oldf = gdi32_SelectObject(dc, font_or_default(e->font));
    gdi32_SetBkMode(dc, 1);             /* TRANSPARENT */
    edit_lines(hwnd, e);
    int lo = sel_lo(e), hi = sel_hi(e);
    int show_sel = lo != hi && (e->focus || (st & ES_NOHIDESEL));
    COLORREF text = user32_GetSysColor(COLOR_WINDOWTEXT);
    if (st & WS_DISABLED) text = user32_GetSysColor(COLOR_GRAYTEXT);
    if (!e->n && e->cue && !e->focus) {
        gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_GRAYTEXT));
        gdi32_TextOutW(dc, e->lmargin, 1, e->cue, (int)wn(e->cue));
    }
    WCHAR *buf = e->pw ? malloc((size_t)(e->n + 1) * sizeof *buf) : NULL;
    for (int l = e->top; l < e->nlines; l++) {
        int y = (l - e->top) * e->lh + 1;
        if (y >= rc.bottom) break;
        struct line *ln = &e->lines[l];
        int x0 = line_x0(hwnd, e, dc, l);
        const WCHAR *s = buf ? shown(e, ln->start, ln->len, buf) : e->t + ln->start;
        gdi32_SetTextColor(dc, text);
        gdi32_TextOutW(dc, x0, y, s, ln->len);
        if (show_sel && hi > ln->start && lo < ln->start + ln->len + (l + 1 < e->nlines)) {
            int a = lo > ln->start ? lo - ln->start : 0, b = hi - ln->start;
            if (b > ln->len) b = ln->len;
            int xa = x0 + width_of(e, dc, ln->start, a), xb = x0 + width_of(e, dc, ln->start, b);
            if (hi > ln->start + ln->len && l + 1 < e->nlines) xb += 4;     /* the line break is selected too */
            fill(dc, xa, y, xb, y + e->lh, user32_GetSysColor(COLOR_HIGHLIGHT));
            gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_HIGHLIGHTTEXT));
            if (b > a) gdi32_TextOutW(dc, xa, y, s + a, b - a);
        }
    }
    free(buf);
    /* the caret: winrun draws none of its own */
    if (e->focus && lo == hi) {
        POINT p = pos_of(hwnd, e, e->caret);
        if (p.y < rc.bottom) fill(dc, p.x, p.y, p.x + 1, p.y + e->lh, text);
    }
    gdi32_SelectObject(dc, oldf);
    user32_EndPaint(hwnd, &ps);
}

static struct edit *edit_new(HANDLE hwnd, int rich)
{
    struct edit *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    DWORD st = style_of(hwnd);
    e->limit = rich ? 32767 : (st & ES_MULTILINE) ? 0x7ffffffe : 0x7ffffffe;
    e->pw = (st & ES_PASSWORD) && !(st & ES_MULTILINE) ? 0x25CF : 0;     /* a black circle */
    e->lmargin = e->rmargin = 2;
    e->lh = line_height(NULL);
    e->rich = rich;
    e->bg = ~0u;
    e->t = calloc(1, sizeof *e->t);
    e->cap = 1;
    void **slot = gui_ctl(hwnd);
    if (slot) *slot = e;
    return e;
}

static LRESULT edit_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp, int rich)
{
    struct edit *e = edit_of(hwnd);
    if (!e && msg != WM_NCDESTROY) {
        e = edit_new(hwnd, rich);
        if (!e) return msg == WM_CREATE ? -1 : 0;
    }
    switch (msg) {
    case WM_CREATE: {
        /* the window's text (CreateWindow's) is the edit's */
        WCHAR first[1024];
        LRESULT n = user32_DefWindowProcW(hwnd, WM_GETTEXT, 1024, (LPARAM)(uintptr_t)first);
        if (n > 0) {
            int keep = e->limit;
            e->limit = 0x7ffffffe;
            edit_replace(hwnd, e, first, (int)n, 0);
            e->limit = keep;
            e->anchor = e->caret = 0;
            e->lines_ok = 0;
        }
        return 0;
    }
    case WM_NCDESTROY:
        if (e) {
            free(e->t);
            free(e->lines);
            free(e->undo);
            free(e->cue);
            free(e);
            void **slot = gui_ctl(hwnd);
            if (slot) *slot = NULL;
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    case WM_GETDLGCODE:
        return 0x80 | 0x08 | 0x01 | (multi(hwnd) ? 0x04 : 0);  /* WANTCHARS, HASSETSEL, WANTARROWS, (WANTALLKEYS) */
    case WM_SETTEXT:
        user32_DefWindowProcW(hwnd, msg, wp, lp);
        edit_set_text(hwnd, e, (const WCHAR *)(uintptr_t)lp);
        return TRUE;
    case WM_GETTEXT: {
        if (!wp) return 0;
        int k = e->n < (int)wp - 1 ? e->n : (int)wp - 1;
        memcpy((WCHAR *)(uintptr_t)lp, e->t, (size_t)k * sizeof(WCHAR));
        ((WCHAR *)(uintptr_t)lp)[k] = 0;
        return k;
    }
    case WM_GETTEXTLENGTH:
    case EM_GETTEXTLENGTHEX:
        return e->n;
    case WM_SETFONT:
        e->font = (HANDLE)wp;
        e->lh = line_height(e->font);
        e->lines_ok = 0;
        if (lp) edit_redraw(hwnd);
        return 0;
    case WM_GETFONT:
        return (LRESULT)(uintptr_t)e->font;
    case WM_SIZE:
        e->lines_ok = 0;
        edit_redraw(hwnd);
        return 0;
    case WM_ENABLE:
        edit_redraw(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        edit_paint(hwnd, e);
        return 0;
    case WM_SETFOCUS:
        e->focus = 1;
        user32_CreateCaret(hwnd, NULL, 1, e->lh);
        edit_show_caret(hwnd, e);
        edit_redraw(hwnd);
        notify(hwnd, EN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        e->focus = 0;
        user32_DestroyCaret();
        edit_redraw(hwnd);
        notify(hwnd, EN_KILLFOCUS);
        return 0;
    case WM_LBUTTONDOWN: {
        if (user32_GetFocus() != hwnd) user32_SetFocus(hwnd);
        int i = index_at(hwnd, e, (short)(lp & 0xffff), (short)(lp >> 16 & 0xffff));
        edit_move(hwnd, e, i, (wp & 4) != 0);       /* MK_SHIFT extends */
        e->dragging = 1;
        user32_SetCapture(hwnd);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        int i = index_at(hwnd, e, (short)(lp & 0xffff), (short)(lp >> 16 & 0xffff));
        int a = i, b = i;
        while (a > 0 && word_char(e->t[a - 1])) a--;
        while (b < e->n && word_char(e->t[b])) b++;
        e->anchor = a;
        edit_move(hwnd, e, b, 1);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (e->dragging)
            edit_move(hwnd, e, index_at(hwnd, e, (short)(lp & 0xffff), (short)(lp >> 16 & 0xffff)), 1);
        return 0;
    case WM_LBUTTONUP:
        if (e->dragging) {
            e->dragging = 0;
            user32_ReleaseCapture();
        }
        return 0;
    case WM_CAPTURECHANGED:
        e->dragging = 0;
        return 0;
    case WM_MOUSEWHEEL:
        if (multi(hwnd)) {
            e->top -= (short)(wp >> 16) / 40;
            edit_lines(hwnd, e);
            if (e->top > e->nlines - 1) e->top = e->nlines - 1;
            if (e->top < 0) e->top = 0;
            edit_redraw(hwnd);
        }
        return 0;
    case WM_KEYDOWN:
        edit_key(hwnd, e, wp);
        return 0;
    case WM_CHAR:
        edit_char(hwnd, e, (WCHAR)wp);
        return 0;
    case WM_IME_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (edit_writable(hwnd) && edit_replace(hwnd, e, &c, 1, 1)) edit_changed(hwnd, e, 1);
        return 0;
    }
    case WM_COPY:
        edit_copy(hwnd, e);
        return 0;
    case WM_CUT:
        if (!edit_writable(hwnd)) return 0;
        edit_copy(hwnd, e);
        /* fall through */
    case WM_CLEAR:
        if (edit_writable(hwnd) && edit_replace(hwnd, e, NULL, 0, 1)) edit_changed(hwnd, e, 1);
        return 0;
    case WM_PASTE: {
        if (!edit_writable(hwnd)) return 0;
        WCHAR *s = clip_get(hwnd);
        if (s && edit_replace(hwnd, e, s, (int)wn(s), 1)) edit_changed(hwnd, e, 1);
        free(s);
        return 0;
    }
    case WM_UNDO:
    case EM_UNDO: {
        if (!e->can_undo) return 0;
        /* the undo text and the current one change places, so undo undoes itself */
        WCHAR *t = e->undo;
        int n = e->undo_n, a = e->undo_anchor, c = e->undo_caret;
        e->undo = wdup(e->t, (size_t)e->n);
        e->undo_n = e->n;
        e->undo_anchor = e->anchor;
        e->undo_caret = e->caret;
        free(e->t);
        e->t = t;
        e->n = n;
        e->cap = n + 1;
        e->anchor = a;
        e->caret = c;
        edit_changed(hwnd, e, 1);
        return 1;
    }
    case EM_CANUNDO:
        return e->can_undo;
    case EM_EMPTYUNDOBUFFER:
        e->can_undo = 0;
        return 0;
    case EM_GETSEL:
        if (wp) *(DWORD *)(uintptr_t)wp = (DWORD)sel_lo(e);
        if (lp) *(DWORD *)(uintptr_t)lp = (DWORD)sel_hi(e);
        return (LRESULT)((DWORD)(sel_lo(e) & 0xffff) | (DWORD)(sel_hi(e) & 0xffff) << 16);
    case EM_EXGETSEL:
        if (lp) {
            ((LONG *)(uintptr_t)lp)[0] = sel_lo(e);
            ((LONG *)(uintptr_t)lp)[1] = sel_hi(e);
        }
        return 0;
    case EM_SETSEL:
    case EM_EXSETSEL: {
        int a, b;
        if (msg == EM_EXSETSEL) {
            const LONG *cr = (const LONG *)(uintptr_t)lp;
            a = cr ? cr[0] : 0;
            b = cr ? cr[1] : 0;
        } else {
            a = (int)(intptr_t)wp;
            b = (int)(intptr_t)lp;
        }
        if (a < 0) {                    /* -1: nothing selected, the caret stays */
            e->anchor = e->caret;
        } else {
            if (b < 0 || b > e->n) b = e->n;
            if (a > e->n) a = e->n;
            e->anchor = a;
            e->caret = b;
        }
        edit_show_caret(hwnd, e);
        edit_redraw(hwnd);
        return msg == EM_EXSETSEL ? sel_hi(e) : 0;
    }
    case EM_REPLACESEL: {
        const WCHAR *s = (const WCHAR *)(uintptr_t)lp;
        if (edit_replace(hwnd, e, s ? s : (const WCHAR *)u"", (int)wn(s), wp != 0)) edit_changed(hwnd, e, 1);
        return 0;
    }
    case EM_GETLINECOUNT:
        edit_lines(hwnd, e);
        return e->nlines;
    case EM_LINEINDEX: {
        edit_lines(hwnd, e);
        int l = (int)(intptr_t)wp;
        if (l < 0) l = line_of(hwnd, e, e->caret);
        return l < e->nlines ? e->lines[l].start : -1;
    }
    case EM_LINELENGTH: {
        int i = (int)(intptr_t)wp;
        if (i < 0) {                    /* the selected lines' unselected characters */
            int a = line_of(hwnd, e, sel_lo(e)), b = line_of(hwnd, e, sel_hi(e));
            return (sel_lo(e) - e->lines[a].start) + (e->lines[b].start + e->lines[b].len - sel_hi(e));
        }
        return e->lines[line_of(hwnd, e, i)].len;
    }
    case EM_LINEFROMCHAR:
        return line_of(hwnd, e, (int)(intptr_t)wp < 0 ? e->caret : (int)wp);
    case EM_GETLINE: {
        edit_lines(hwnd, e);
        int l = (int)wp;
        WCHAR *out = (WCHAR *)(uintptr_t)lp;
        if (!out || l < 0 || l >= e->nlines) return 0;
        int room = *(WORD *)out, k = e->lines[l].len < room ? e->lines[l].len : room;
        memcpy(out, e->t + e->lines[l].start, (size_t)k * sizeof(WCHAR));
        if (k < room) out[k] = 0;
        return k;
    }
    case EM_GETTEXTRANGE: {
        struct {
            LONG a, b;
            WCHAR *text;
        } *tr = (void *)(uintptr_t)lp;
        if (!tr || !tr->text) return 0;
        int a = tr->a < 0 ? 0 : tr->a > e->n ? e->n : tr->a, b = tr->b < 0 || tr->b > e->n ? e->n : tr->b;
        if (b < a) b = a;
        memcpy(tr->text, e->t + a, (size_t)(b - a) * sizeof(WCHAR));
        tr->text[b - a] = 0;
        return b - a;
    }
    case EM_LIMITTEXT:
    case EM_EXLIMITTEXT:
        e->limit = msg == EM_EXLIMITTEXT ? (lp ? (int)lp : 32767) : (wp ? (int)wp : 0x7ffffffe);
        return 0;
    case EM_GETLIMITTEXT:
        return e->limit;
    case EM_GETMODIFY:
        return e->modified;
    case EM_SETMODIFY:
        e->modified = wp != 0;
        return 0;
    case EM_SETREADONLY: {
        LONG_PTR st = user32_GetWindowLongPtrW(hwnd, GWL_STYLE);
        extern WINAPI LONG_PTR user32_SetWindowLongPtrW(HANDLE, int, LONG_PTR);
        user32_SetWindowLongPtrW(hwnd, GWL_STYLE, wp ? st | ES_READONLY : st & ~(LONG_PTR)ES_READONLY);
        edit_redraw(hwnd);
        return 1;
    }
    case EM_SETPASSWORDCHAR:
        e->pw = (WCHAR)wp;
        e->lines_ok = 0;
        edit_redraw(hwnd);
        return 0;
    case EM_GETPASSWORDCHAR:
        return e->pw;
    case EM_SETMARGINS:
        if (wp & 1) e->lmargin = (int)(lp & 0xffff) == 0xffff ? 2 : (int)(lp & 0xffff);
        if (wp & 2) e->rmargin = (int)(lp >> 16 & 0xffff) == 0xffff ? 2 : (int)(lp >> 16 & 0xffff);
        e->lines_ok = 0;
        edit_redraw(hwnd);
        return 0;
    case EM_GETMARGINS:
        return (LRESULT)((DWORD)e->lmargin | (DWORD)e->rmargin << 16);
    case EM_SCROLLCARET:
        edit_show_caret(hwnd, e);
        edit_redraw(hwnd);
        return 1;
    case EM_GETFIRSTVISIBLELINE:
        return multi(hwnd) ? e->top : index_at(hwnd, e, e->lmargin, 0);
    case EM_LINESCROLL:
        if (multi(hwnd)) {
            edit_lines(hwnd, e);
            e->top += (int)(intptr_t)lp;
            if (e->top > e->nlines - 1) e->top = e->nlines - 1;
            if (e->top < 0) e->top = 0;
            edit_redraw(hwnd);
        }
        return 1;
    case EM_SCROLL: {
        int by = wp == 0 ? -1 : wp == 1 ? 1 : wp == 2 ? -8 : 8;    /* SB_LINEUP, LINEDOWN, PAGEUP, PAGEDOWN */
        edit_lines(hwnd, e);
        e->top += by;
        if (e->top > e->nlines - 1) e->top = e->nlines - 1;
        if (e->top < 0) e->top = 0;
        edit_redraw(hwnd);
        return 0x10000 | (DWORD)(by & 0xffff);
    }
    case EM_POSFROMCHAR: {
        if (e->rich && wp) {            /* rich edit: (POINTL *, index) */
            POINT p = pos_of(hwnd, e, (int)lp);
            *(POINT *)(uintptr_t)wp = p;
            return 0;
        }
        if ((int)wp > e->n) return -1;
        POINT p = pos_of(hwnd, e, (int)wp);
        return (LRESULT)((DWORD)(p.x & 0xffff) | (DWORD)(p.y & 0xffff) << 16);
    }
    case EM_CHARFROMPOS: {
        int x, y;
        if (e->rich) {
            const POINT *p = (const POINT *)(uintptr_t)lp;
            x = p ? (int)p->x : 0;
            y = p ? (int)p->y : 0;
            return index_at(hwnd, e, x, y);
        }
        x = (short)(lp & 0xffff);
        y = (short)(lp >> 16 & 0xffff);
        int i = index_at(hwnd, e, x, y);
        return (LRESULT)((DWORD)(i & 0xffff) | (DWORD)(line_of(hwnd, e, i) & 0xffff) << 16);
    }
    case EM_GETRECT: {
        RECT *r = (RECT *)(uintptr_t)lp;
        if (r) {
            user32_GetClientRect(hwnd, r);
            r->left += e->lmargin;
            r->right -= e->rmargin;
        }
        return 0;
    }
    case EM_SETRECT:
    case EM_SETRECTNP:
        return 0;
    case EM_SETCUEBANNER:
        free(e->cue);
        e->cue = lp ? wdup((const WCHAR *)(uintptr_t)lp, wn((const WCHAR *)(uintptr_t)lp)) : NULL;
        edit_redraw(hwnd);
        return 1;
    case EM_GETCUEBANNER: {
        WCHAR *out = (WCHAR *)(uintptr_t)wp;
        int room = (int)lp;
        if (!out || room <= 0) return 0;
        int k = e->cue ? (int)wn(e->cue) : 0;
        if (k > room - 1) k = room - 1;
        if (k) memcpy(out, e->cue, (size_t)k * sizeof(WCHAR));
        out[k] = 0;
        return 1;
    }
    /* rich edit: kept, or answered as a plain edit would */
    case EM_SETBKGNDCOLOR: {
        COLORREF old = e->bg == (COLORREF)~0u ? user32_GetSysColor(COLOR_WINDOW) : e->bg;
        e->bg = wp ? (COLORREF)~0u : (COLORREF)lp;
        edit_redraw(hwnd);
        return old;
    }
    case EM_SETEVENTMASK:
    case EM_GETEVENTMASK:
    case EM_SETCHARFORMAT:
    case EM_GETCHARFORMAT:
    case EM_SETPARAFORMAT:
    case EM_AUTOURLDETECT:
        return msg == EM_SETCHARFORMAT || msg == EM_SETPARAFORMAT;
    case EM_SETTEXTEX: {
        /* SETTEXTEX { DWORD flags; UINT codepage }: ST_SELECTION (2) replaces the selection */
        const DWORD *st = (const DWORD *)(uintptr_t)wp;
        const WCHAR *s = (const WCHAR *)(uintptr_t)lp;
        if (st && (st[0] & 2)) {
            if (edit_replace(hwnd, e, s ? s : (const WCHAR *)u"", (int)wn(s), 1)) edit_changed(hwnd, e, 1);
        } else {
            edit_set_text(hwnd, e, s);
        }
        return 1;
    }
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT WINAPI edit_wndproc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp) { return edit_proc(hwnd, msg, wp, lp, 0); }
static LRESULT WINAPI rich_wndproc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp) { return edit_proc(hwnd, msg, wp, lp, 1); }

/* ---- LISTBOX ---- */

#define LBS_NOTIFY 0x0001
#define LBS_SORT 0x0002
#define LBS_MULTIPLESEL 0x0008
#define LBS_OWNERDRAWFIXED 0x0010
#define LBS_OWNERDRAWVARIABLE 0x0020
#define LBS_HASSTRINGS 0x0040
#define LBS_NODATA 0x2000
#define LBS_EXTENDEDSEL 0x0800

#define LB_ADDSTRING 0x0180
#define LB_INSERTSTRING 0x0181
#define LB_DELETESTRING 0x0182
#define LB_SELITEMRANGEEX 0x0183
#define LB_RESETCONTENT 0x0184
#define LB_SETSEL 0x0185
#define LB_SETCURSEL 0x0186
#define LB_GETSEL 0x0187
#define LB_GETCURSEL 0x0188
#define LB_GETTEXT 0x0189
#define LB_GETTEXTLEN 0x018A
#define LB_GETCOUNT 0x018B
#define LB_SELECTSTRING 0x018C
#define LB_GETTOPINDEX 0x018E
#define LB_FINDSTRING 0x018F
#define LB_GETSELCOUNT 0x0190
#define LB_GETSELITEMS 0x0191
#define LB_SETTOPINDEX 0x0197
#define LB_GETITEMRECT 0x0198
#define LB_GETITEMDATA 0x0199
#define LB_SETITEMDATA 0x019A
#define LB_SELITEMRANGE 0x019B
#define LB_SETANCHORINDEX 0x019C
#define LB_GETANCHORINDEX 0x019D
#define LB_SETCARETINDEX 0x019E
#define LB_GETCARETINDEX 0x019F
#define LB_SETITEMHEIGHT 0x01A0
#define LB_GETITEMHEIGHT 0x01A1
#define LB_FINDSTRINGEXACT 0x01A2
#define LB_SETCOUNT 0x01A7
#define LB_INITSTORAGE 0x01A8
#define LB_ITEMFROMPOINT 0x01A9
#define LB_ERR (-1)
#define LB_ERRSPACE (-2)

#define LBN_SELCHANGE 1
#define LBN_DBLCLK 2
#define LBN_SETFOCUS 4
#define LBN_KILLFOCUS 5

struct lbitem {
    WCHAR *s;
    LPARAM data;
    int sel;
};

struct listbox {
    struct lbitem *it;
    int n, cap;
    int cur;                    /* the selected item (single selection), or -1 */
    int caret, anchor;          /* the focused item; where a Shift selection starts */
    int top;
    int ih;                     /* an item's height */
    HANDLE font;
    int focus, tracking, redraw;
    HANDLE combo;               /* the combo box it belongs to, if it does */
};

static struct listbox *lb_of(HANDLE hwnd)
{
    void **p = gui_ctl(hwnd);
    return p ? *p : NULL;
}

static int lb_multi(HANDLE hwnd) { return (style_of(hwnd) & (LBS_MULTIPLESEL | LBS_EXTENDEDSEL)) != 0; }

static int lb_strings(HANDLE hwnd)
{
    DWORD st = style_of(hwnd);
    return !(st & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) || (st & LBS_HASSTRINGS);
}

static void lb_redraw(HANDLE hwnd, struct listbox *b)
{
    if (b->redraw) user32_InvalidateRect(hwnd, NULL, TRUE);
}

static int lb_rows(HANDLE hwnd, struct listbox *b)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    int r = (int)rc.bottom / (b->ih > 0 ? b->ih : 16);
    return r > 0 ? r : 1;
}

static void lb_tell(HANDLE hwnd, struct listbox *b, int code)
{
    if (b->combo) {
        /* a combo box's list tells the combo box */
        user32_SendMessageW(b->combo, WM_COMMAND, (WPARAM)(uint16_t)code << 16 | 1000, (LPARAM)(uintptr_t)hwnd);
        return;
    }
    if (style_of(hwnd) & LBS_NOTIFY) notify(hwnd, code);
}

static void lb_show(HANDLE hwnd, struct listbox *b, int i)
{
    int rows = lb_rows(hwnd, b);
    if (i < b->top) b->top = i;
    if (i >= b->top + rows) b->top = i - rows + 1;
    if (b->top < 0) b->top = 0;
}

static int lb_insert(HANDLE hwnd, struct listbox *b, int at, const WCHAR *s, LPARAM data)
{
    if (b->n == b->cap) {
        int cap = b->cap ? b->cap * 2 : 16;
        struct lbitem *it = realloc(b->it, (size_t)cap * sizeof *it);
        if (!it) return LB_ERRSPACE;
        b->it = it;
        b->cap = cap;
    }
    if (at < 0 || at > b->n) at = b->n;
    memmove(b->it + at + 1, b->it + at, (size_t)(b->n - at) * sizeof *b->it);
    b->it[at] = (struct lbitem){NULL, data, 0};
    if (lb_strings(hwnd)) b->it[at].s = wdup(s ? s : (const WCHAR *)u"", wn(s));
    else b->it[at].data = (LPARAM)(uintptr_t)s;     /* owner-drawn without strings: the value itself */
    b->n++;
    if (b->cur >= at) b->cur++;
    if (b->caret >= at && b->n > 1) b->caret++;
    lb_redraw(hwnd, b);
    return at;
}

/* where a sorted list takes s */
static int lb_sorted_at(struct listbox *b, const WCHAR *s)
{
    int i = 0;
    while (i < b->n && b->it[i].s && wcmpi(b->it[i].s, s, -1) <= 0) i++;
    return i;
}

static int lb_find(struct listbox *b, int after, const WCHAR *s, int exact)
{
    if (!b->n || !s) return LB_ERR;
    int n = (int)wn(s);
    for (int k = 1; k <= b->n; k++) {
        int i = (after + k) % b->n;
        if (after < 0 || after >= b->n) i = k - 1;
        if (!b->it[i].s) continue;
        if (exact ? !wcmpi(b->it[i].s, s, -1) : !wcmpi(s, b->it[i].s, n)) return i;
    }
    return LB_ERR;
}

static void lb_select(HANDLE hwnd, struct listbox *b, int i, int tell)
{
    if (i < -1 || i >= b->n) return;
    if (lb_multi(hwnd)) {
        for (int k = 0; k < b->n; k++) b->it[k].sel = k == i;
        b->caret = b->anchor = i < 0 ? 0 : i;
    } else {
        b->cur = i;
        if (i >= 0) b->caret = i;
    }
    if (i >= 0) lb_show(hwnd, b, i);
    lb_redraw(hwnd, b);
    if (tell) lb_tell(hwnd, b, LBN_SELCHANGE);
}

static int lb_index_at(HANDLE hwnd, struct listbox *b, int y, int *outside)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    *outside = y < 0 || y >= rc.bottom;
    int i = b->top + (y >= 0 ? y / b->ih : -1);
    if (i >= b->n) {
        *outside = 1;
        i = b->n - 1;
    }
    return i < 0 ? 0 : i;
}

static void lb_click(HANDLE hwnd, struct listbox *b, int i, WPARAM mk)
{
    if (i < 0 || i >= b->n) return;
    DWORD st = style_of(hwnd);
    if (st & LBS_EXTENDEDSEL) {
        if (mk & 4) {                   /* MK_SHIFT: from the anchor */
            int a = b->anchor < i ? b->anchor : i, z = b->anchor < i ? i : b->anchor;
            if (!(mk & 8))
                for (int k = 0; k < b->n; k++) b->it[k].sel = 0;
            for (int k = a; k <= z; k++) b->it[k].sel = 1;
        } else if (mk & 8) {            /* MK_CONTROL: this one, on or off */
            b->it[i].sel = !b->it[i].sel;
            b->anchor = i;
        } else {
            for (int k = 0; k < b->n; k++) b->it[k].sel = k == i;
            b->anchor = i;
        }
        b->caret = i;
    } else if (st & LBS_MULTIPLESEL) {
        b->it[i].sel = !b->it[i].sel;
        b->caret = b->anchor = i;
    } else {
        b->cur = i;
        b->caret = i;
    }
    lb_show(hwnd, b, i);
    lb_redraw(hwnd, b);
    lb_tell(hwnd, b, LBN_SELCHANGE);
}

static void lb_paint(HANDLE hwnd, struct listbox *b)
{
    PAINTSTRUCT ps;
    HANDLE dc = user32_BeginPaint(hwnd, &ps);
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    DWORD st = style_of(hwnd);
    HANDLE br = ctl_colors(b->combo ? b->combo : hwnd, dc, WM_CTLCOLORLISTBOX, 0);
    user32_FillRect(dc, &rc, br);
    HANDLE oldf = gdi32_SelectObject(dc, font_or_default(b->font));
    gdi32_SetBkMode(dc, 1);
    int owner = (st & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) != 0;
    HANDLE parent = b->combo ? user32_GetParent(b->combo) : user32_GetParent(hwnd);
    HANDLE ctl = b->combo ? b->combo : hwnd;
    for (int i = b->top; i < b->n; i++) {
        int y = (i - b->top) * b->ih;
        if (y >= rc.bottom) break;
        int sel = lb_multi(hwnd) ? b->it[i].sel : i == b->cur;
        RECT ir = {0, y, rc.right, y + b->ih};
        if (owner && parent) {
            /* DRAWITEMSTRUCT: the parent draws it */
            struct {
                UINT type, id, item, action, state;
                HANDLE hwnd, dc;
                RECT rc;
                ULONG_PTR data;
            } di = {b->combo ? 3u : 2u /* ODT_COMBOBOX, ODT_LISTBOX */, (UINT)user32_GetWindowLongW(ctl, GWL_ID),
                    (UINT)i, 1 /* ODA_DRAWENTIRE */, (sel ? 1u : 0u) | (b->focus && i == b->caret ? 0x10u : 0u),
                    ctl, dc, ir, (ULONG_PTR)b->it[i].data};
            user32_SendMessageW(parent, WM_DRAWITEM, di.id, (LPARAM)(uintptr_t)&di);
            continue;
        }
        if (sel) {
            fill(dc, 0, y, rc.right, y + b->ih, user32_GetSysColor(COLOR_HIGHLIGHT));
            gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_HIGHLIGHTTEXT));
        } else {
            gdi32_SetTextColor(dc, user32_GetSysColor((st & WS_DISABLED) ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
        }
        if (b->it[i].s) gdi32_TextOutW(dc, 2, y + (b->ih - line_height(b->font)) / 2, b->it[i].s, (int)wn(b->it[i].s));
        if (b->focus && i == b->caret && lb_multi(hwnd)) user32_DrawFocusRect(dc, &ir);
    }
    gdi32_SelectObject(dc, oldf);
    user32_EndPaint(hwnd, &ps);
}

static struct listbox *lb_new(HANDLE hwnd)
{
    struct listbox *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->cur = -1;
    b->redraw = 1;
    b->ih = line_height(NULL) + 2;
    DWORD st = style_of(hwnd);
    if (st & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) {
        /* MEASUREITEMSTRUCT: the parent says how tall */
        struct {
            UINT type, id, item, width, height;
            ULONG_PTR data;
        } mi = {2, (UINT)user32_GetWindowLongW(hwnd, GWL_ID), 0, 0, (UINT)b->ih, 0};
        HANDLE parent = user32_GetParent(hwnd);
        if (parent) user32_SendMessageW(parent, WM_MEASUREITEM, mi.id, (LPARAM)(uintptr_t)&mi);
        if (mi.height > 0) b->ih = (int)mi.height;
    }
    void **slot = gui_ctl(hwnd);
    if (slot) *slot = b;
    return b;
}

static void lb_clear(struct listbox *b)
{
    for (int i = 0; i < b->n; i++) free(b->it[i].s);
    b->n = 0;
    b->cur = -1;
    b->caret = b->anchor = b->top = 0;
}

static LRESULT WINAPI listbox_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct listbox *b = lb_of(hwnd);
    if (!b && msg != WM_NCDESTROY) {
        b = lb_new(hwnd);
        if (!b) return msg == WM_CREATE ? -1 : 0;
    }
    DWORD st = style_of(hwnd);
    switch (msg) {
    case WM_NCDESTROY:
        if (b) {
            lb_clear(b);
            free(b->it);
            free(b);
            void **slot = gui_ctl(hwnd);
            if (slot) *slot = NULL;
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    case WM_GETDLGCODE:
        return 0x01 | 0x80;             /* DLGC_WANTARROWS, DLGC_WANTCHARS */
    case WM_SETFONT:
        b->font = (HANDLE)wp;
        if (!(st & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE))) b->ih = line_height(b->font) + 2;
        if (lp) lb_redraw(hwnd, b);
        return 0;
    case WM_GETFONT:
        return (LRESULT)(uintptr_t)b->font;
    case WM_SETREDRAW:
        b->redraw = wp != 0;
        lb_redraw(hwnd, b);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        lb_paint(hwnd, b);
        return 0;
    case WM_SIZE:
    case WM_ENABLE:
        lb_redraw(hwnd, b);
        return 0;
    case WM_SETFOCUS:
        b->focus = 1;
        lb_redraw(hwnd, b);
        lb_tell(hwnd, b, LBN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        b->focus = 0;
        lb_redraw(hwnd, b);
        lb_tell(hwnd, b, LBN_KILLFOCUS);
        return 0;
    case WM_LBUTTONDOWN: {
        if (!b->combo && user32_GetFocus() != hwnd) user32_SetFocus(hwnd);
        int out, i = lb_index_at(hwnd, b, (short)(lp >> 16 & 0xffff), &out);
        if (b->combo) {                 /* a drop-down list: a click outside closes it */
            RECT rc;
            user32_GetClientRect(hwnd, &rc);
            int x = (short)(lp & 0xffff), y = (short)(lp >> 16 & 0xffff);
            if (x < 0 || y < 0 || x >= rc.right || y >= rc.bottom) {
                user32_SendMessageW(b->combo, 0x014F /* CB_SHOWDROPDOWN */, 0, 0);
                return 0;
            }
            b->tracking = 1;
            if (!out) lb_select(hwnd, b, i, 0);
            return 0;
        }
        if (!out) lb_click(hwnd, b, i, wp);
        b->tracking = 1;
        user32_SetCapture(hwnd);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (b->combo || b->tracking) {
            int out, i = lb_index_at(hwnd, b, (short)(lp >> 16 & 0xffff), &out);
            if (!out && !lb_multi(hwnd) && i != b->cur) lb_select(hwnd, b, i, !b->combo);
        }
        return 0;
    case WM_LBUTTONUP:
        if (b->combo) {
            int out;
            lb_index_at(hwnd, b, (short)(lp >> 16 & 0xffff), &out);
            int x = (short)(lp & 0xffff);
            RECT rc;
            user32_GetClientRect(hwnd, &rc);
            if (b->tracking && !out && x >= 0 && x < rc.right) {
                b->tracking = 0;
                lb_tell(hwnd, b, LBN_SELCHANGE);
                user32_SendMessageW(b->combo, 0x014F, 0, 1);       /* closed with a choice */
            }
            b->tracking = 0;
            return 0;
        }
        if (b->tracking) {
            b->tracking = 0;
            user32_ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        if (!b->combo) lb_tell(hwnd, b, LBN_DBLCLK);
        return 0;
    case WM_MOUSEWHEEL: {
        int rows = lb_rows(hwnd, b);
        b->top -= (short)(wp >> 16) / 40;
        if (b->top > b->n - rows) b->top = b->n - rows;
        if (b->top < 0) b->top = 0;
        lb_redraw(hwnd, b);
        return 0;
    }
    case WM_KEYDOWN: {
        int c = lb_multi(hwnd) ? b->caret : b->cur, rows = lb_rows(hwnd, b);
        int to = c;
        switch (wp) {
        case VK_UP: to = c - 1; break;
        case VK_DOWN: to = c + 1; break;
        case VK_PRIOR: to = c - rows; break;
        case VK_NEXT: to = c + rows; break;
        case VK_HOME: to = 0; break;
        case VK_END: to = b->n - 1; break;
        case VK_SPACE:
            if (st & LBS_MULTIPLESEL) lb_click(hwnd, b, b->caret, 0);
            return 0;
        case VK_RETURN:
        case VK_ESCAPE:
            if (b->combo) user32_SendMessageW(b->combo, 0x014F, 0, wp == VK_RETURN);
            return 0;
        default:
            return 0;
        }
        if (!b->n) return 0;
        if (c < 0) to = 0;
        if (to < 0) to = 0;
        if (to >= b->n) to = b->n - 1;
        if (st & LBS_MULTIPLESEL) {
            b->caret = to;
            lb_show(hwnd, b, to);
            lb_redraw(hwnd, b);
        } else if (st & LBS_EXTENDEDSEL) {
            lb_click(hwnd, b, to, user32_GetKeyState(VK_SHIFT) < 0 ? 4 : 0);
        } else if (to != b->cur) {
            lb_select(hwnd, b, to, 1);
        }
        return 0;
    }
    case WM_CHAR: {                     /* the next item starting with the letter */
        WCHAR s[2] = {(WCHAR)wp, 0};
        int i = lb_find(b, lb_multi(hwnd) ? b->caret : b->cur, s, 0);
        if (i >= 0) {
            if (lb_multi(hwnd)) lb_click(hwnd, b, i, 0);
            else lb_select(hwnd, b, i, 1);
        }
        return 0;
    }
    case LB_ADDSTRING: {
        const WCHAR *s = (const WCHAR *)(uintptr_t)lp;
        int at = (st & LBS_SORT) && lb_strings(hwnd) ? lb_sorted_at(b, s ? s : (const WCHAR *)u"") : b->n;
        return lb_insert(hwnd, b, at, s, 0);
    }
    case LB_INSERTSTRING:
        return lb_insert(hwnd, b, (int)(intptr_t)wp, (const WCHAR *)(uintptr_t)lp, 0);
    case LB_DELETESTRING: {
        int i = (int)wp;
        if (i < 0 || i >= b->n) return LB_ERR;
        free(b->it[i].s);
        memmove(b->it + i, b->it + i + 1, (size_t)(b->n - i - 1) * sizeof *b->it);
        b->n--;
        if (b->cur == i) b->cur = -1;
        else if (b->cur > i) b->cur--;
        if (b->caret >= b->n) b->caret = b->n ? b->n - 1 : 0;
        if (b->top > 0 && b->top >= b->n) b->top = b->n - 1;
        lb_redraw(hwnd, b);
        return b->n;
    }
    case LB_RESETCONTENT:
        lb_clear(b);
        lb_redraw(hwnd, b);
        return 0;
    case LB_INITSTORAGE:
        return b->n + (int)wp;
    case LB_GETCOUNT:
        return b->n;
    case LB_SETCOUNT:
        return LB_ERR;
    case LB_GETTEXT: {
        int i = (int)wp;
        if (i < 0 || i >= b->n) return LB_ERR;
        if (!b->it[i].s) {
            *(ULONG_PTR *)(uintptr_t)lp = (ULONG_PTR)b->it[i].data;
            return sizeof(ULONG_PTR);
        }
        size_t k = wn(b->it[i].s);
        memcpy((WCHAR *)(uintptr_t)lp, b->it[i].s, (k + 1) * sizeof(WCHAR));
        return (LRESULT)k;
    }
    case LB_GETTEXTLEN:
        if ((int)wp < 0 || (int)wp >= b->n) return LB_ERR;
        return b->it[wp].s ? (LRESULT)wn(b->it[wp].s) : (LRESULT)sizeof(ULONG_PTR);
    case LB_GETITEMDATA:
        if ((int)wp < 0 || (int)wp >= b->n) return LB_ERR;
        return b->it[wp].data;
    case LB_SETITEMDATA:
        if ((int)wp < 0 || (int)wp >= b->n) return LB_ERR;
        b->it[wp].data = lp;
        return 1;
    case LB_GETCURSEL:
        return lb_multi(hwnd) ? (b->n ? b->caret : LB_ERR) : b->cur;
    case LB_SETCURSEL: {
        int i = (int)(intptr_t)wp;
        if (lb_multi(hwnd)) return LB_ERR;
        if (i < -1 || i >= b->n) {
            lb_select(hwnd, b, -1, 0);
            return LB_ERR;
        }
        lb_select(hwnd, b, i, 0);
        return i < 0 ? LB_ERR : i;
    }
    case LB_GETSEL: {
        int i = (int)wp;
        if (i < 0 || i >= b->n) return LB_ERR;
        return lb_multi(hwnd) ? b->it[i].sel : i == b->cur;
    }
    case LB_SETSEL: {
        if (!lb_multi(hwnd)) return LB_ERR;
        int i = (int)(intptr_t)lp;
        if (i == -1) {
            for (int k = 0; k < b->n; k++) b->it[k].sel = wp != 0;
        } else {
            if (i < 0 || i >= b->n) return LB_ERR;
            b->it[i].sel = wp != 0;
            b->caret = i;
        }
        lb_redraw(hwnd, b);
        return 0;
    }
    case LB_SELITEMRANGE:
    case LB_SELITEMRANGEEX: {
        if (!lb_multi(hwnd)) return LB_ERR;
        int a, z, on = 1;
        if (msg == LB_SELITEMRANGE) {
            on = wp != 0;
            a = (int)(lp & 0xffff);
            z = (int)(lp >> 16 & 0xffff);
        } else {
            a = (int)wp;
            z = (int)lp;
            if (z < a) {                /* backwards: deselect */
                int t = a;
                a = z;
                z = t;
                on = 0;
            }
        }
        for (int k = a; k <= z && k < b->n; k++)
            if (k >= 0) b->it[k].sel = on;
        lb_redraw(hwnd, b);
        return 0;
    }
    case LB_GETSELCOUNT: {
        if (!lb_multi(hwnd)) return LB_ERR;
        int c = 0;
        for (int k = 0; k < b->n; k++) c += b->it[k].sel;
        return c;
    }
    case LB_GETSELITEMS: {
        if (!lb_multi(hwnd)) return LB_ERR;
        int c = 0, room = (int)wp;
        int *out = (int *)(uintptr_t)lp;
        for (int k = 0; k < b->n && c < room; k++)
            if (b->it[k].sel) out[c++] = k;
        return c;
    }
    case LB_SELECTSTRING: {
        int i = lb_find(b, (int)(intptr_t)wp, (const WCHAR *)(uintptr_t)lp, 0);
        if (i >= 0 && !lb_multi(hwnd)) lb_select(hwnd, b, i, 0);
        return i;
    }
    case LB_FINDSTRING:
        return lb_find(b, (int)(intptr_t)wp, (const WCHAR *)(uintptr_t)lp, 0);
    case LB_FINDSTRINGEXACT:
        return lb_find(b, (int)(intptr_t)wp, (const WCHAR *)(uintptr_t)lp, 1);
    case LB_GETTOPINDEX:
        return b->top;
    case LB_SETTOPINDEX:
        if ((int)wp < 0 || ((int)wp >= b->n && b->n)) return LB_ERR;
        b->top = (int)wp;
        if (b->top > b->n - lb_rows(hwnd, b)) b->top = b->n - lb_rows(hwnd, b);   /* no farther than a full list */
        if (b->top < 0) b->top = 0;
        lb_redraw(hwnd, b);
        return 0;
    case LB_GETITEMRECT: {
        RECT *r = (RECT *)(uintptr_t)lp, rc;
        if (!r || (int)wp < 0 || (int)wp >= b->n) return LB_ERR;
        user32_GetClientRect(hwnd, &rc);
        *r = (RECT){0, ((int)wp - b->top) * b->ih, rc.right, ((int)wp - b->top + 1) * b->ih};
        return 1;
    }
    case LB_GETITEMHEIGHT:
        return b->ih;
    case LB_SETITEMHEIGHT:
        if ((lp & 0xffff) == 0 || (lp & 0xffff) > 255) return LB_ERR;
        b->ih = (int)(lp & 0xffff);
        lb_redraw(hwnd, b);
        return 0;
    case LB_GETCARETINDEX:
        return b->n ? b->caret : LB_ERR;
    case LB_SETCARETINDEX:
        if ((int)wp < 0 || (int)wp >= b->n) return LB_ERR;
        b->caret = (int)wp;
        lb_show(hwnd, b, b->caret);
        lb_redraw(hwnd, b);
        return 0;
    case LB_GETANCHORINDEX:
        return b->anchor;
    case LB_SETANCHORINDEX:
        if ((int)wp < 0 || (int)wp >= b->n) return LB_ERR;
        b->anchor = (int)wp;
        return 0;
    case LB_ITEMFROMPOINT: {
        int out, i = lb_index_at(hwnd, b, (short)(lp >> 16 & 0xffff), &out);
        return (LRESULT)((DWORD)i | (DWORD)out << 16);
    }
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- COMBOBOX ---- */

#define CBS_SIMPLE 0x0001
#define CBS_DROPDOWN 0x0002
#define CBS_DROPDOWNLIST 0x0003
#define CBS_OWNERDRAWFIXED 0x0010
#define CBS_OWNERDRAWVARIABLE 0x0020
#define CBS_AUTOHSCROLL 0x0040
#define CBS_SORT 0x0100
#define CBS_HASSTRINGS 0x0200

#define CB_GETEDITSEL 0x0140
#define CB_LIMITTEXT 0x0141
#define CB_SETEDITSEL 0x0142
#define CB_ADDSTRING 0x0143
#define CB_DELETESTRING 0x0144
#define CB_GETCOUNT 0x0146
#define CB_GETCURSEL 0x0147
#define CB_GETLBTEXT 0x0148
#define CB_GETLBTEXTLEN 0x0149
#define CB_INSERTSTRING 0x014A
#define CB_RESETCONTENT 0x014B
#define CB_FINDSTRING 0x014C
#define CB_SELECTSTRING 0x014D
#define CB_SETCURSEL 0x014E
#define CB_SHOWDROPDOWN 0x014F
#define CB_GETITEMDATA 0x0150
#define CB_SETITEMDATA 0x0151
#define CB_GETDROPPEDCONTROLRECT 0x0152
#define CB_SETITEMHEIGHT 0x0153
#define CB_GETITEMHEIGHT 0x0154
#define CB_SETEXTENDEDUI 0x0155
#define CB_GETEXTENDEDUI 0x0156
#define CB_GETDROPPEDSTATE 0x0157
#define CB_FINDSTRINGEXACT 0x0158
#define CB_GETTOPINDEX 0x015B
#define CB_SETTOPINDEX 0x015C
#define CB_GETDROPPEDWIDTH 0x015F
#define CB_SETDROPPEDWIDTH 0x0160
#define CB_INITSTORAGE 0x0161
#define CB_GETCOMBOBOXINFO 0x0164
#define CB_SETMINVISIBLE 0x1701
#define CB_GETMINVISIBLE 0x1702
#define CB_SETCUEBANNER 0x1703

#define CBN_SELCHANGE 1
#define CBN_DBLCLK 2
#define CBN_SETFOCUS 3
#define CBN_KILLFOCUS 4
#define CBN_EDITCHANGE 5
#define CBN_EDITUPDATE 6
#define CBN_DROPDOWN 7
#define CBN_CLOSEUP 8
#define CBN_SELENDOK 9
#define CBN_SELENDCANCEL 10

struct combo {
    HANDLE list, edit;
    int dropped, kind;          /* CBS_SIMPLE, CBS_DROPDOWN, CBS_DROPDOWNLIST */
    int h;                      /* the closed box's height */
    int drop_h, min_visible, drop_w;
    HANDLE font;
    int focus, extended_ui;
    int before;                 /* the selection when it dropped down */
};

static struct combo *cb_of(HANDLE hwnd)
{
    void **p = gui_ctl(hwnd);
    return p ? *p : NULL;
}

static const WCHAR lb_class[] = {'L', 'I', 'S', 'T', 'B', 'O', 'X', 0};
static const WCHAR edit_class[] = {'E', 'D', 'I', 'T', 0};

/* the edit (or the drawn box) shows the list's selection */
static void cb_sync(HANDLE hwnd, struct combo *c)
{
    if (c->edit) {
        int i = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0);
        WCHAR *s = NULL;
        if (i >= 0) {
            int n = (int)user32_SendMessageW(c->list, LB_GETTEXTLEN, (WPARAM)i, 0);
            s = calloc((size_t)(n > 0 ? n : 0) + 2, sizeof *s);
            if (s) user32_SendMessageW(c->list, LB_GETTEXT, (WPARAM)i, (LPARAM)(uintptr_t)s);
        }
        user32_SendMessageW(c->edit, WM_SETTEXT, 0, (LPARAM)(uintptr_t)(s ? s : (const WCHAR *)u""));
        user32_SendMessageW(c->edit, EM_SETSEL, 0, -1);
        free(s);
    }
    user32_InvalidateRect(hwnd, NULL, TRUE);
}

static void cb_close(HANDLE hwnd, struct combo *c, int chosen)
{
    if (!c->dropped || c->kind == CBS_SIMPLE) return;
    c->dropped = 0;
    if (user32_GetCapture() == c->list) user32_ReleaseCapture();
    user32_ShowWindow(c->list, 0);
    int now = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0);
    if (!chosen && now != c->before) {
        user32_SendMessageW(c->list, LB_SETCURSEL, (WPARAM)(intptr_t)c->before, 0);
        now = c->before;
    }
    notify(hwnd, chosen ? CBN_SELENDOK : CBN_SELENDCANCEL);
    notify(hwnd, CBN_CLOSEUP);
    if (chosen) {
        cb_sync(hwnd, c);
        if (now != c->before) notify(hwnd, CBN_SELCHANGE);
    }
    user32_InvalidateRect(hwnd, NULL, TRUE);
}

static void cb_drop(HANDLE hwnd, struct combo *c)
{
    if (c->dropped || c->kind == CBS_SIMPLE) return;
    notify(hwnd, CBN_DROPDOWN);
    RECT wr;
    user32_GetWindowRect(hwnd, &wr);
    int n = (int)user32_SendMessageW(c->list, LB_GETCOUNT, 0, 0);
    int ih = (int)user32_SendMessageW(c->list, LB_GETITEMHEIGHT, 0, 0);
    int rows = n < c->min_visible ? (n > 0 ? n : 1) : c->min_visible;
    int h = rows * ih + 2;
    if (c->drop_h > c->h && c->drop_h - c->h < h) h = c->drop_h - c->h;
    int w = c->drop_w > (int)(wr.right - wr.left) ? c->drop_w : (int)(wr.right - wr.left);
    c->before = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0);
    user32_MoveWindow(c->list, (int)wr.left, (int)wr.bottom, w, h, FALSE);
    user32_ShowWindow(c->list, 8 /* SW_SHOWNA */);
    if (c->before >= 0) user32_SendMessageW(c->list, LB_SETTOPINDEX, (WPARAM)c->before, 0);
    c->dropped = 1;
    user32_SetCapture(c->list);
    user32_InvalidateRect(c->list, NULL, TRUE);
}

static void cb_paint(HANDLE hwnd, struct combo *c)
{
    PAINTSTRUCT ps;
    HANDLE dc = user32_BeginPaint(hwnd, &ps);
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    DWORD st = style_of(hwnd);
    int bh = c->kind == CBS_SIMPLE ? c->h : (int)rc.bottom;
    if (c->kind != CBS_SIMPLE) {
        int face = c->kind == CBS_DROPDOWNLIST;
        HANDLE br = ctl_colors(hwnd, dc, face ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT, 0);
        RECT box = {0, 0, rc.right, bh};
        user32_FillRect(dc, &box, br);
        /* the frame and the arrow button */
        fill(dc, 0, 0, rc.right, 1, 0x7a7a7a);
        fill(dc, 0, bh - 1, rc.right, bh, 0x7a7a7a);
        fill(dc, 0, 0, 1, bh, 0x7a7a7a);
        fill(dc, rc.right - 1, 0, rc.right, bh, 0x7a7a7a);
        int ax = (int)rc.right - 17;
        fill(dc, ax, 1, rc.right - 1, bh - 1, user32_GetSysColor(COLOR_BTNFACE));
        COLORREF arrow = (st & WS_DISABLED) ? user32_GetSysColor(COLOR_GRAYTEXT) : 0;
        int cx = ax + 8, cy = bh / 2 - 1;
        for (int k = 0; k < 4; k++) fill(dc, cx - 3 + k, cy + k, cx + 4 - k, cy + k + 1, arrow);
        if (c->kind == CBS_DROPDOWNLIST) {
            int i = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0);
            RECT tr = {3, 3, ax - 2, bh - 3};
            if (c->focus && !c->dropped) {
                fill(dc, tr.left, tr.top, tr.right, tr.bottom, user32_GetSysColor(COLOR_HIGHLIGHT));
                gdi32_SetTextColor(dc, user32_GetSysColor(COLOR_HIGHLIGHTTEXT));
            } else {
                gdi32_SetTextColor(dc, user32_GetSysColor((st & WS_DISABLED) ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
            }
            if (st & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) {
                struct {
                    UINT type, id, item, action, state;
                    HANDLE hwnd, dc;
                    RECT rc;
                    ULONG_PTR data;
                } di = {3, (UINT)user32_GetWindowLongW(hwnd, GWL_ID), (UINT)i, 1,
                        0x1000u /* ODS_COMBOBOXEDIT */ | (c->focus ? 0x11u : 0u), hwnd, dc, tr,
                        i >= 0 ? (ULONG_PTR)user32_SendMessageW(c->list, LB_GETITEMDATA, (WPARAM)i, 0) : 0};
                HANDLE parent = user32_GetParent(hwnd);
                if (parent) user32_SendMessageW(parent, WM_DRAWITEM, di.id, (LPARAM)(uintptr_t)&di);
            } else if (i >= 0) {
                int n = (int)user32_SendMessageW(c->list, LB_GETTEXTLEN, (WPARAM)i, 0);
                WCHAR *s = calloc((size_t)(n > 0 ? n : 0) + 2, sizeof *s);
                if (s) {
                    user32_SendMessageW(c->list, LB_GETTEXT, (WPARAM)i, (LPARAM)(uintptr_t)s);
                    HANDLE oldf = gdi32_SelectObject(dc, font_or_default(c->font));
                    gdi32_SetBkMode(dc, 1);
                    gdi32_TextOutW(dc, 4, (bh - line_height(c->font)) / 2, s, n);
                    gdi32_SelectObject(dc, oldf);
                    free(s);
                }
            }
        }
    } else {
        HANDLE br = user32_GetSysColorBrush(COLOR_BTNFACE);
        user32_FillRect(dc, &rc, br);
    }
    user32_EndPaint(hwnd, &ps);
}

static void cb_layout(HANDLE hwnd, struct combo *c)
{
    RECT rc;
    user32_GetClientRect(hwnd, &rc);
    if (c->kind == CBS_SIMPLE) {
        if (c->edit) user32_MoveWindow(c->edit, 0, 0, (int)rc.right, c->h, TRUE);
        user32_MoveWindow(c->list, 0, c->h, (int)rc.right, (int)rc.bottom - c->h > 0 ? (int)rc.bottom - c->h : 0, TRUE);
    } else if (c->edit) {
        user32_MoveWindow(c->edit, 3, 3, (int)rc.right - 22, (int)rc.bottom - 6, TRUE);
    }
}

static LRESULT WINAPI combo_proc(HANDLE hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct combo *c = cb_of(hwnd);
    if (msg == WM_NCDESTROY) {
        if (c) {
            if (c->list && c->kind != CBS_SIMPLE) user32_DestroyWindow(c->list);
            free(c);
            void **slot = gui_ctl(hwnd);
            if (slot) *slot = NULL;
        }
        return user32_DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!c) {
        c = calloc(1, sizeof *c);
        if (!c) return msg == WM_CREATE ? -1 : 0;
        void **slot = gui_ctl(hwnd);
        if (slot) *slot = c;
        DWORD st = style_of(hwnd);
        c->kind = (int)(st & 3);
        if (!c->kind) c->kind = CBS_DROPDOWN;
        c->min_visible = 30;
        c->h = line_height(NULL) + 8;
        RECT wr;
        user32_GetWindowRect(hwnd, &wr);
        c->drop_h = (int)(wr.bottom - wr.top);
        /* the closed box is one line high: the height asked for is the dropped list's */
        if (c->kind != CBS_SIMPLE) {
            HANDLE parent = user32_GetParent(hwnd);
            POINT p = {wr.left, wr.top};
            if (parent) user32_ScreenToClient(parent, &p);
            user32_MoveWindow(hwnd, (int)p.x, (int)p.y, (int)(wr.right - wr.left), c->h, FALSE);
        }
        DWORD lst = WS_BORDER | LBS_NOTIFY | (st & CBS_SORT ? LBS_SORT : 0) |
                    (st & CBS_OWNERDRAWFIXED ? LBS_OWNERDRAWFIXED : 0) | (st & CBS_HASSTRINGS ? LBS_HASSTRINGS : 0);
        if (c->kind == CBS_SIMPLE)
            c->list = user32_CreateWindowExW(0, lb_class, NULL, WS_CHILD | WS_VISIBLE | lst, 0, 0, 10, 10, hwnd,
                                             (HANDLE)(uintptr_t)1000, NULL, NULL);
        else
            c->list = user32_CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, lb_class, NULL, WS_POPUP | lst, 0, 0,
                                             10, 10, hwnd, NULL, NULL, NULL);
        struct listbox *b = c->list ? lb_of(c->list) : NULL;
        if (!b && c->list) {
            user32_SendMessageW(c->list, LB_GETCOUNT, 0, 0);    /* makes its state */
            b = lb_of(c->list);
        }
        if (b) b->combo = hwnd;
        if (c->kind != CBS_DROPDOWNLIST)
            c->edit = user32_CreateWindowExW(0, edit_class, NULL,
                                             WS_CHILD | WS_VISIBLE | (st & CBS_AUTOHSCROLL ? ES_AUTOHSCROLL : 0),
                                             0, 0, 10, 10, hwnd, (HANDLE)(uintptr_t)1001, NULL, NULL);
        cb_layout(hwnd, c);
    }
    switch (msg) {
    case WM_GETDLGCODE:
        return 0x01 | 0x80;
    case WM_SIZE:
        cb_layout(hwnd, c);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        cb_paint(hwnd, c);
        return 0;
    case WM_SETFONT:
        c->font = (HANDLE)wp;
        if (c->edit) user32_SendMessageW(c->edit, WM_SETFONT, wp, lp);
        if (c->list) user32_SendMessageW(c->list, WM_SETFONT, wp, lp);
        if (lp) user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)(uintptr_t)c->font;
    case WM_SETFOCUS:
        c->focus = 1;
        if (c->edit) user32_SetFocus(c->edit);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        notify(hwnd, CBN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        c->focus = 0;
        cb_close(hwnd, c, 0);
        user32_InvalidateRect(hwnd, NULL, TRUE);
        notify(hwnd, CBN_KILLFOCUS);
        return 0;
    case WM_LBUTTONDOWN:
        if (style_of(hwnd) & WS_DISABLED) return 0;
        if (user32_GetFocus() != hwnd && (!c->edit || user32_GetFocus() != c->edit)) user32_SetFocus(hwnd);
        if (c->dropped) cb_close(hwnd, c, 0);
        else cb_drop(hwnd, c);
        return 0;
    case WM_MOUSEWHEEL:
    case WM_KEYDOWN: {
        if (msg == WM_KEYDOWN && (wp == VK_F4 || ((wp == VK_DOWN || wp == VK_UP) && user32_GetKeyState(0x12) < 0))) {
            if (c->dropped) cb_close(hwnd, c, 1);
            else cb_drop(hwnd, c);
            return 0;
        }
        if (c->dropped) return user32_SendMessageW(c->list, msg, wp, lp);
        int i = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0), n = (int)user32_SendMessageW(c->list, LB_GETCOUNT, 0, 0);
        int to = i;
        if (msg == WM_MOUSEWHEEL) to = (short)(wp >> 16) > 0 ? i - 1 : i + 1;
        else if (wp == VK_UP || wp == VK_LEFT) to = i - 1;
        else if (wp == VK_DOWN || wp == VK_RIGHT) to = i + 1;
        else if (wp == VK_HOME) to = 0;
        else if (wp == VK_END) to = n - 1;
        else return 0;
        if (i < 0) to = 0;
        if (to < 0 || to >= n || to == i) return 0;
        user32_SendMessageW(c->list, LB_SETCURSEL, (WPARAM)to, 0);
        cb_sync(hwnd, c);
        notify(hwnd, CBN_SELCHANGE);
        return 0;
    }
    case WM_CHAR:
        if (c->kind == CBS_DROPDOWNLIST) {
            int before = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0);
            user32_SendMessageW(c->list, WM_CHAR, wp, lp);
            if ((int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0) != before) {
                cb_sync(hwnd, c);
                if (!c->dropped) notify(hwnd, CBN_SELCHANGE);
            }
        }
        return 0;
    case WM_COMMAND: {
        HANDLE from = (HANDLE)(uintptr_t)lp;
        int code = (int)(wp >> 16 & 0xffff);
        if (from == c->edit) {
            if (code == EN_CHANGE) notify(hwnd, CBN_EDITCHANGE);
            if (code == EN_UPDATE) notify(hwnd, CBN_EDITUPDATE);
        } else if (from == c->list) {
            if (code == LBN_SELCHANGE && c->kind == CBS_SIMPLE) {
                cb_sync(hwnd, c);
                notify(hwnd, CBN_SELCHANGE);
            } else if (code == LBN_SELCHANGE && c->dropped && c->kind == CBS_DROPDOWNLIST) {
                user32_InvalidateRect(hwnd, NULL, TRUE);
            }
        }
        return 0;
    }
    case WM_SETTEXT:
        user32_DefWindowProcW(hwnd, msg, wp, lp);
        if (c->edit) return user32_SendMessageW(c->edit, msg, wp, lp);
        {
            int i = (int)user32_SendMessageW(c->list, LB_FINDSTRINGEXACT, (WPARAM)-1, lp);
            if (i >= 0) {
                user32_SendMessageW(c->list, LB_SETCURSEL, (WPARAM)i, 0);
                user32_InvalidateRect(hwnd, NULL, TRUE);
            }
            return i >= 0;
        }
    case WM_GETTEXT:
    case WM_GETTEXTLENGTH:
        if (c->edit) return user32_SendMessageW(c->edit, msg, wp, lp);
        {
            int i = (int)user32_SendMessageW(c->list, LB_GETCURSEL, 0, 0);
            if (i < 0) {
                if (msg == WM_GETTEXT && wp) *(WCHAR *)(uintptr_t)lp = 0;
                return 0;
            }
            int n = (int)user32_SendMessageW(c->list, LB_GETTEXTLEN, (WPARAM)i, 0);
            if (msg == WM_GETTEXTLENGTH) return n;
            WCHAR *s = calloc((size_t)(n > 0 ? n : 0) + 2, sizeof *s);
            if (!s || !wp) {
                free(s);
                return 0;
            }
            user32_SendMessageW(c->list, LB_GETTEXT, (WPARAM)i, (LPARAM)(uintptr_t)s);
            int k = n < (int)wp - 1 ? n : (int)wp - 1;
            memcpy((WCHAR *)(uintptr_t)lp, s, (size_t)k * sizeof(WCHAR));
            ((WCHAR *)(uintptr_t)lp)[k] = 0;
            free(s);
            return k;
        }
    case CB_SHOWDROPDOWN:
        if (wp) cb_drop(hwnd, c);
        else cb_close(hwnd, c, lp != 0);
        return 1;
    case CB_GETDROPPEDSTATE:
        return c->dropped;
    case CB_GETDROPPEDCONTROLRECT: {
        RECT *r = (RECT *)(uintptr_t)lp;
        if (r) {
            user32_GetWindowRect(hwnd, r);
            r->bottom = r->top + c->drop_h;
        }
        return 1;
    }
    case CB_GETEDITSEL:
        return c->edit ? user32_SendMessageW(c->edit, EM_GETSEL, wp, lp) : -1;
    case CB_SETEDITSEL:
        if (!c->edit) return -1;
        user32_SendMessageW(c->edit, EM_SETSEL, (WPARAM)(intptr_t)(short)(lp & 0xffff),
                            (LPARAM)(short)(lp >> 16 & 0xffff));
        return 1;
    case CB_LIMITTEXT:
        if (c->edit) user32_SendMessageW(c->edit, EM_LIMITTEXT, wp, 0);
        return 1;
    case CB_SETCURSEL: {
        LRESULT r = user32_SendMessageW(c->list, LB_SETCURSEL, wp, 0);
        cb_sync(hwnd, c);
        return r;
    }
    case CB_SELECTSTRING: {
        LRESULT r = user32_SendMessageW(c->list, LB_SELECTSTRING, wp, lp);
        if (r >= 0) cb_sync(hwnd, c);
        return r;
    }
    case CB_RESETCONTENT:
        user32_SendMessageW(c->list, LB_RESETCONTENT, 0, 0);
        if (c->edit) user32_SendMessageW(c->edit, WM_SETTEXT, 0, (LPARAM)(uintptr_t)u"");
        user32_InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case CB_SETITEMHEIGHT:
        if ((int)(intptr_t)wp == -1) {
            c->h = (int)lp + 6;
            RECT wr;
            user32_GetWindowRect(hwnd, &wr);
            HANDLE parent = user32_GetParent(hwnd);
            POINT p = {wr.left, wr.top};
            if (parent) user32_ScreenToClient(parent, &p);
            if (c->kind != CBS_SIMPLE) user32_MoveWindow(hwnd, (int)p.x, (int)p.y, (int)(wr.right - wr.left), c->h, TRUE);
            return 0;
        }
        return user32_SendMessageW(c->list, LB_SETITEMHEIGHT, 0, lp);
    case CB_GETITEMHEIGHT:
        if ((int)(intptr_t)wp == -1) return c->h - 6;
        return user32_SendMessageW(c->list, LB_GETITEMHEIGHT, 0, 0);
    case CB_SETEXTENDEDUI:
        c->extended_ui = wp != 0;
        return 0;
    case CB_GETEXTENDEDUI:
        return c->extended_ui;
    case CB_GETDROPPEDWIDTH:
        return c->drop_w;
    case CB_SETDROPPEDWIDTH:
        c->drop_w = (int)wp;
        return c->drop_w;
    case CB_SETMINVISIBLE:
        if ((int)wp <= 0) return 0;
        c->min_visible = (int)wp;
        return 1;
    case CB_GETMINVISIBLE:
        return c->min_visible;
    case CB_SETCUEBANNER:
        return c->edit ? user32_SendMessageW(c->edit, EM_SETCUEBANNER, 0, lp) : 0;
    case CB_GETCOMBOBOXINFO: {
        /* COMBOBOXINFO: cbSize, rcItem, rcButton, stateButton, hwndCombo, hwndItem, hwndList */
        struct {
            DWORD size;
            RECT item, button;
            DWORD state;
            HANDLE combo, item_w, list;
        } *ci = (void *)(uintptr_t)lp;
        if (!ci) return 0;
        RECT rc;
        user32_GetClientRect(hwnd, &rc);
        ci->item = (RECT){3, 3, rc.right - 20, c->h - 3};
        ci->button = (RECT){rc.right - 17, 1, rc.right - 1, c->h - 1};
        ci->state = c->dropped ? 8 : 0;
        ci->combo = hwnd;
        ci->item_w = c->edit ? c->edit : hwnd;
        ci->list = c->list;
        return 1;
    }
    /* the list's: passed on as the listbox's messages */
    case CB_ADDSTRING:
    case CB_DELETESTRING:
    case CB_GETCOUNT:
    case CB_GETCURSEL:
    case CB_GETLBTEXT:
    case CB_GETLBTEXTLEN:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_GETITEMDATA:
    case CB_SETITEMDATA:
    case CB_FINDSTRINGEXACT:
    case CB_GETTOPINDEX:
    case CB_SETTOPINDEX:
    case CB_INITSTORAGE: {
        static const UINT lbm[] = {
            [CB_ADDSTRING - CB_GETEDITSEL] = LB_ADDSTRING, [CB_DELETESTRING - CB_GETEDITSEL] = LB_DELETESTRING,
            [CB_GETCOUNT - CB_GETEDITSEL] = LB_GETCOUNT, [CB_GETCURSEL - CB_GETEDITSEL] = LB_GETCURSEL,
            [CB_GETLBTEXT - CB_GETEDITSEL] = LB_GETTEXT, [CB_GETLBTEXTLEN - CB_GETEDITSEL] = LB_GETTEXTLEN,
            [CB_INSERTSTRING - CB_GETEDITSEL] = LB_INSERTSTRING, [CB_FINDSTRING - CB_GETEDITSEL] = LB_FINDSTRING,
            [CB_GETITEMDATA - CB_GETEDITSEL] = LB_GETITEMDATA, [CB_SETITEMDATA - CB_GETEDITSEL] = LB_SETITEMDATA,
            [CB_FINDSTRINGEXACT - CB_GETEDITSEL] = LB_FINDSTRINGEXACT,
            [CB_GETTOPINDEX - CB_GETEDITSEL] = LB_GETTOPINDEX, [CB_SETTOPINDEX - CB_GETEDITSEL] = LB_SETTOPINDEX,
            [CB_INITSTORAGE - CB_GETEDITSEL] = LB_INITSTORAGE,
        };
        LRESULT r = user32_SendMessageW(c->list, lbm[msg - CB_GETEDITSEL], wp, lp);
        if (msg == CB_DELETESTRING || msg == CB_INSERTSTRING || msg == CB_ADDSTRING)
            user32_InvalidateRect(hwnd, NULL, TRUE);
        return r;
    }
    }
    return user32_DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the classes ---- */

void ctl_register(void)
{
    gui_builtin_class("EDIT", edit_wndproc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("LISTBOX", listbox_proc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("ComboLBox", listbox_proc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("COMBOBOX", combo_proc, COLOR_WINDOW, CS_DBLCLKS);
    /* rich edit (riched20.dll, msftedit.dll): a multi-line edit of plain text */
    gui_builtin_class("RichEdit20W", rich_wndproc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("RichEdit20A", rich_wndproc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("RICHEDIT50W", rich_wndproc, COLOR_WINDOW, CS_DBLCLKS);
    gui_builtin_class("RichEdit", rich_wndproc, COLOR_WINDOW, CS_DBLCLKS);
    comctl_register();
}
