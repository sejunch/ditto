/*
 * proto.h: how programs talk to the display server (dwin).
 *
 * A program connects to the unix socket DWIN_SOCKET (SOCK_SEQPACKET, so
 * every message arrives whole) and sends requests; the server sends
 * events back.  Every message starts with struct dw_head.
 *
 * Pixels never go through the socket.  A window's picture lives in a
 * memfd that the program sends along with DW_CREATE or DW_BUFFER
 * (SCM_RIGHTS); both sides map it, the program draws, and DW_DAMAGE says
 * which part changed.  The server copies from it when it composes the
 * screen, so a program can never draw outside its own window.
 *
 * Keys arrive as Linux key codes with the modifiers and, for keys that
 * type something, the text (UTF-8).  Hangul is composed by the server,
 * the same 2-set layout as the text console; the syllable being typed
 * comes as DW_EV_PREEDIT so a program can show it at its cursor.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_PROTO_H
#define DITTO_WIN_PROTO_H

#include <stdint.h>

#define DWIN_SOCKET "/tmp/dwin.sock"
#define DW_TITLE_MAX 96

struct dw_head {
    uint32_t type;
    uint32_t id;                /* the window (chosen by the program), 0 for none */
};

/* ---- requests ---- */

enum {
    DW_CREATE = 1,              /* + memfd: a new window */
    DW_BUFFER,                  /* + memfd: a new picture after DW_EV_RESIZE */
    DW_DAMAGE,                  /* part of the picture changed */
    DW_TITLE,
    DW_DESTROY,
    DW_CURSOR,                  /* the pointer's shape over the picture */
    DW_POINTER,                 /* hidden, locked or kept inside, for games */
    DW_WARP,                    /* move the pointer to a place in the picture */
};

/* DW_POINTER: while the window has the focus, the pointer is hidden over
 * its picture (HIDE); it stays where it is and only the movements come,
 * as dx and dy (LOCK); or it stays inside the rectangle x, y, w, h of the
 * picture (CONFINE). */
#define DW_PTR_HIDE    0x1
#define DW_PTR_LOCK    0x2
#define DW_PTR_CONFINE 0x4

struct dw_pointer {
    struct dw_head hd;
    uint32_t mode;
    int32_t x, y, w, h;
};

struct dw_warp {
    struct dw_head hd;
    int32_t x, y;               /* in the picture; done only for the focused window */
};

#define DW_CURSOR_ARROW 0
#define DW_CURSOR_TEXT  1       /* an I-beam, over text */
#define DW_CURSOR_HAND  2       /* a pointing hand, over links */

struct dw_cursor {
    struct dw_head hd;
    uint32_t shape;
};

#define DW_NORESIZE 0x1         /* the user cannot resize it */
#define DW_CENTER   0x2         /* place it in the middle of the screen */

struct dw_create {
    struct dw_head hd;
    int32_t x, y;               /* where, or -1 to let the server choose */
    uint32_t w, h;              /* the picture's size; the memfd holds w*h pixels */
    uint32_t flags;
    char title[DW_TITLE_MAX];   /* UTF-8, NUL-terminated */
};

struct dw_buffer {
    struct dw_head hd;
    uint32_t w, h;
};

struct dw_damage {
    struct dw_head hd;
    int32_t x, y, w, h;
};

struct dw_title {
    struct dw_head hd;
    char title[DW_TITLE_MAX];
};

/* ---- events ---- */

enum {
    DW_EV_HELLO = 100,          /* after connecting: the screen's size */
    DW_EV_KEY,
    DW_EV_PREEDIT,
    DW_EV_MOUSE,
    DW_EV_FOCUS,
    DW_EV_RESIZE,               /* the user resized it: answer with DW_BUFFER */
    DW_EV_CLOSE,                /* the user asked to close it */
};

#define DW_MOD_SHIFT 0x1
#define DW_MOD_CTRL  0x2
#define DW_MOD_ALT   0x4
#define DW_MOD_SUPER 0x8

struct dw_ev_hello {
    struct dw_head hd;
    uint32_t screen_w, screen_h;
};

struct dw_ev_key {
    struct dw_head hd;
    uint32_t code;              /* Linux key code (KEY_A is 30) */
    uint32_t mods;
    uint32_t down;              /* 1 pressed (or repeated), 0 released */
    char text[8];               /* what it types, UTF-8; empty for none */
};

struct dw_ev_preedit {
    struct dw_head hd;
    uint32_t cp;                /* syllable being composed, 0 when none */
};

#define DW_MOUSE_MOVE  1
#define DW_MOUSE_DOWN  2
#define DW_MOUSE_UP    3
#define DW_MOUSE_WHEEL 4
#define DW_MOUSE_LEAVE 5

#define DW_BUTTON_LEFT   0x1
#define DW_BUTTON_RIGHT  0x2
#define DW_BUTTON_MIDDLE 0x4

struct dw_ev_mouse {
    struct dw_head hd;
    uint32_t kind;
    int32_t x, y;               /* in the window's picture */
    uint32_t buttons;           /* held now */
    uint32_t button;            /* the one that went down or up */
    int32_t wheel;              /* steps, positive away from the user */
    int32_t dx, dy;             /* how far the mouse itself moved (locked too) */
};

struct dw_ev_focus {
    struct dw_head hd;
    uint32_t focused;
};

struct dw_ev_resize {
    struct dw_head hd;
    uint32_t w, h;
};

/* Linux key codes the programs here look at. */
enum {
    KEY_ESC = 1, KEY_BACKSPACE = 14, KEY_TAB = 15, KEY_ENTER = 28, KEY_LEFTCTRL = 29,
    KEY_LEFTSHIFT = 42, KEY_RIGHTSHIFT = 54, KEY_LEFTALT = 56, KEY_SPACE = 57, KEY_CAPSLOCK = 58,
    KEY_F1 = 59, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    KEY_F11 = 87, KEY_F12 = 88,
    KEY_KPENTER = 96, KEY_RIGHTCTRL = 97, KEY_RIGHTALT = 100, KEY_HOME = 102, KEY_UP = 103,
    KEY_PAGEUP = 104, KEY_LEFT = 105, KEY_RIGHT = 106, KEY_END = 107, KEY_DOWN = 108,
    KEY_PAGEDOWN = 109, KEY_INSERT = 110, KEY_DELETE = 111, KEY_HANGEUL = 122, KEY_HANJA = 123,
    KEY_LEFTMETA = 125, KEY_RIGHTMETA = 126,
};

#endif
