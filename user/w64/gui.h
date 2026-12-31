/*
 * gui.h: windows and drawing for Windows programs (user32 and gdi32).
 *
 * A top-level window of a Windows program is a window of Ditto's window
 * system (dwin): its client area is the dwin window's picture.  When
 * there is no window system (or WINRUN_HEADLESS=1), windows still exist,
 * get their messages and are painted, into pictures nobody sees, so a
 * program runs the same either way (and tests can read the pixels back).
 *
 * gui.c is user32's half: classes, windows, the message queue, input,
 * timers, painting.  gdi.c is gdi32's: device contexts, bitmaps, brushes,
 * pens, fonts and the drawing itself.  Pixels are 0xRRGGBB in a uint32_t,
 * the same as a 32-bit Windows DIB and as dwin.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_GUI_H
#define W64_GUI_H

#include "w64.h"

typedef int64_t LPARAM, LRESULT;
typedef uint64_t WPARAM;
typedef uint32_t COLORREF;              /* 0x00BBGGRR */
typedef uint16_t ATOM;

typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
typedef struct { LONG cx, cy; } SIZE;

typedef LRESULT(WINAPI *WNDPROC)(HANDLE, UINT, WPARAM, LPARAM);
typedef void(WINAPI *TIMERPROC)(HANDLE, UINT, ULONG_PTR, DWORD);

typedef struct {
    HANDLE hwnd;
    UINT message;
    WPARAM wParam;
    LPARAM lParam;
    DWORD time;
    POINT pt;
    DWORD lPrivate;
} MSG;

typedef struct {
    HANDLE hdc;
    BOOL fErase;
    RECT rcPaint;
    BOOL fRestore, fIncUpdate;
    BYTE rgbReserved[32];
} PAINTSTRUCT;

/* a picture GDI draws on: rows may run upwards (stride < 0) */
typedef struct {
    uint32_t *px;                       /* the top row */
    int w, h;
    long stride;                        /* pixels from a row to the one below */
} gsurf;

static inline uint32_t *gs_row(const gsurf *s, int y) { return s->px + (long)y * s->stride; }
static inline uint32_t rgb_of(COLORREF c) { return (c & 0xff) << 16 | (c & 0xff00) | (c >> 16 & 0xff); }
static inline COLORREF colorref_of(uint32_t p) { return (p >> 16 & 0xff) | (p & 0xff00) | (p & 0xff) << 16; }

/* gui.c, for gdi.c */
void gui_lock(void);
void gui_unlock(void);
/* Where window `hwnd` draws (under the lock): the picture of its top-level
 * window, where its client area (or the whole window) starts in it and
 * the part it may touch.  0 when there is no such window. */
int gui_window_target(HANDLE hwnd, int whole, gsurf *s, int *ox, int *oy, RECT *clip);
/* Pixels of `hwnd`'s top-level picture changed in r (picture coordinates). */
void gui_damage(HANDLE hwnd, RECT r);
/* Show the damage of every top-level window now (vulkan.c presents from any thread). */
void gui_flush(void);
/* The screen's size, as programs see it. */
void gui_screen_size(int *w, int *h);

/* gui.c, for user32.c: MessageBox in a window of its own; -1 when there
 * is no way to show one (a console program without a window system) */
void gui_builtin_class(const char *name, WNDPROC proc, int brush_sys, UINT style);
void **gui_ctl(HANDLE hwnd);           /* where a control keeps its state */
void ctl_register(void);                /* controls.c: EDIT, LISTBOX, COMBOBOX... */
void comctl_register(void);             /* comctl.c: list and tree views, status bars... */

int gui_message_box(HANDLE owner, const WCHAR *text, const WCHAR *caption, UINT type);
/* a dialog from a template of module inst (where its pictures are);
 * caller, if given, calls proc (a 32-bit program's) */
intptr_t gui_dialog_box(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM init,
                        intptr_t (*caller)(void *, HANDLE, UINT, WPARAM, LPARAM));
int gui_dialog_long(HANDLE hwnd, int i, int bits32, LONG_PTR *v, int set);
HANDLE gui_create_dialog(HANDLE inst, const void *tmpl, HANDLE parent, void *proc, LPARAM init,
                         intptr_t (*caller)(void *, HANDLE, UINT, WPARAM, LPARAM));
/* pe32.c sets it: a bitmap (IMAGE_BITMAP) from a 32-bit module's
 * resources, for LoadImage and a static's SS_BITMAP; NULL if none */
extern HANDLE (*gui_res_bitmap)(HANDLE inst, const WCHAR *name, int cx, int cy);

/* gdi.c, for gui.c */
HANDLE gdi_window_dc(HANDLE hwnd, int whole, const RECT *paint);    /* paint: clip to it (BeginPaint) */
BOOL gdi_release_dc(HANDLE hdc);
void gdi_forget_window(HANDLE hwnd);    /* its DCs go when it does */
HANDLE gdi_stock_brush(int i);           /* GetStockObject(i) */
HANDLE gdi_sys_brush(int i);            /* GetSysColorBrush(i) */
uint32_t gdi_brush_rgb(HANDLE brush, int *ok);  /* a solid brush's colour */
BOOL gdi_fill_rect(HANDLE hdc, const RECT *r, HANDLE brush);
/* a bitmap from a DIB: packed (bits NULL) or with its pixels apart; scaled to cx x cy unless 0 */
HANDLE gdi_bitmap_from_dib(const void *bmi, size_t size, const void *bits, int cx, int cy);
/* the HUD-style text both halves need: draw UTF-16 at (x, y) in rgb */
int gdi_text_width(const WCHAR *s, int n, int scale);
int gdi_text_height(int scale);

/* gdi.c, for gl.c: the window a DC draws on (NULL for a memory DC), and
 * a glyph of Ditto's font (rows of 1 or 2 bytes, the leftmost pixel in
 * the top bit; gdi_text_height(1) rows) */
HANDLE gdi_dc_window(HANDLE dc);
const uint8_t *gdi_glyph(uint32_t cp, int *w);
/* gl.c, for gdi.c: SwapBuffers */
BOOL gl_swap(HANDLE dc);

#endif
