/*
 * dwin.h: the library programs use to open windows on Ditto's screen.
 *
 *     dw_connect();
 *     dw_window *w = dw_create(400, 300, "시계", 0);
 *     fill(&w->pic, surface_rect(&w->pic), 0xffffff);  // draw (gfx.h)
 *     dw_damage(w, surface_rect(&w->pic));              // show it
 *     dw_event ev;
 *     while (dw_next(&ev, -1) > 0) ...
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_DWIN_H
#define DITTO_WIN_DWIN_H

#include <stddef.h>

#include "gfx.h"
#include "proto.h"

typedef struct dw_window {
    uint32_t id;
    surface pic;                /* the window's picture: draw here */
    int memfd;
    size_t map_len;
    void *user;                 /* for the program */
} dw_window;

typedef struct {
    uint32_t type;              /* DW_EV_* */
    dw_window *win;
    union {
        struct dw_ev_key key;
        struct dw_ev_preedit preedit;
        struct dw_ev_mouse mouse;
        struct dw_ev_focus focus;
        struct dw_ev_resize resize;
        struct dw_ev_hello hello;
    } u;
} dw_event;

/* Connect to the server; -1 (errno set) when there is none. */
int dw_connect(void);
int dw_fd(void);                            /* to poll() along with other files */
void dw_screen_size(int *w, int *h);

dw_window *dw_create(int w, int h, const char *title, uint32_t flags);
dw_window *dw_create_at(int x, int y, int w, int h, const char *title, uint32_t flags);
void dw_damage(dw_window *w, rect r);
void dw_set_title(dw_window *w, const char *title);
void dw_set_cursor(dw_window *w, uint32_t shape);   /* DW_CURSOR_* */
/* for games: the pointer hidden, locked or kept inside x, y, w, h (DW_PTR_*),
 * and moved to a place in the picture (when the window has the focus) */
void dw_set_pointer(dw_window *w, uint32_t mode, int x, int y, int ww, int wh);
void dw_warp(dw_window *w, int x, int y);
void dw_destroy(dw_window *w);

/* Wait up to timeout_ms (-1 forever) for an event: 1 got one, 0 timed
 * out, -1 the server went away.  DW_EV_RESIZE is answered here: the
 * window already has a picture of the new size (cleared) when it comes. */
int dw_next(dw_event *ev, int timeout_ms);
/* An event if one is waiting, without blocking. */
int dw_poll(dw_event *ev);

#endif
