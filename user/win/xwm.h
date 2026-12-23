/*
 * xwm.h: dwl's X11 window manager, for X programs shown through Xwayland.
 *
 * Rootless Xwayland gives every mapped X window a wl_surface of its own
 * but leaves placing, focusing and closing them to an X window manager
 * on its -wm connection; xwm.c is that manager, written against the X11
 * protocol itself.  It tells dwl which wl_surface shows which X window
 * (Xwayland's WL_SURFACE_ID message), whether a window is a toplevel (a
 * Ditto window of its own) or a menu or tooltip drawn into the window it
 * belongs to, and its title; dwl tells it when Ditto's window system
 * focuses, resizes or closes one.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_XWM_H
#define DITTO_WIN_XWM_H

#include <stdbool.h>
#include <stdint.h>

/* What dwl needs to know about an X window. */
struct xwm_info {
    bool popup;                 /* override-redirect or a menu/tooltip type: drawn into parent */
    uint32_t parent;            /* the X toplevel it belongs to (0: none) */
    int x, y, w, h;             /* in X's root coordinates */
    const char *title;
};

/* Start managing on fd, a connection to Xwayland's -wm socket; false
 * when the server does not answer as an X server. */
bool xwm_start(int fd, int screen_w, int screen_h);
int xwm_fd(void);               /* -1 when not running */
/* The connection is readable: handle what came; false when it is gone. */
bool xwm_dispatch(void);
void xwm_stop(void);

bool xwm_info(uint32_t win, struct xwm_info *out);
/* Ditto's window system gave the window the keyboard (or took it). */
void xwm_focus(uint32_t win, bool on);
/* The window was resized in Ditto: its content's new size. */
void xwm_resize(uint32_t win, int w, int h);
/* Its close button: WM_DELETE_WINDOW, or the client is disconnected. */
void xwm_close(uint32_t win);

/* Calls into dwl (dwl.c). */
void dwl_x_surface(uint32_t win, uint32_t surface_id);   /* WL_SURFACE_ID */
void dwl_x_changed(uint32_t win);                         /* title, place or size */
void dwl_x_gone(uint32_t win);                            /* unmapped or destroyed */

#endif
