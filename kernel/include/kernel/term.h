/*
 * term.h: a VT100/ANSI terminal emulator over a character-cell screen.
 *
 * The screen backend (VGA text mode, or a framebuffer with a font) only
 * knows how to draw one cell, move rows, and place a cursor.  Everything
 * terminal-like (escape sequences, colors, wrapping, scrolling, UTF-8)
 * lives here, so every screen behaves identically.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_TERM_H
#define KERNEL_TERM_H

#include <kernel/types.h>

struct cell_attr {
    uint8_t fg;      /* 0..15, ANSI order (0 black, 1 red, ... 7 white, +8 bright) */
    uint8_t bg;      /* 0..15 */
};

struct screen {
    int cols, rows;
    void *priv;
    /* Draw codepoint `ch` at (x, y). */
    void (*put)(struct screen *s, int x, int y, uint32_t ch, struct cell_attr a);
    /* Copy `n` rows from row `src` to row `dst` (may overlap). */
    void (*move_rows)(struct screen *s, int dst, int src, int n);
    /* Show the cursor at (x, y), or hide it if !visible. */
    void (*cursor)(struct screen *s, int x, int y, bool visible);
};

#define TERM_MAX_PARAMS 8

struct term {
    struct screen *scr;
    int x, y;
    bool wrap_pending;          /* VT100 "last column" flag */
    int saved_x, saved_y;
    struct cell_attr attr, saved_attr;
    bool bold, reverse, cursor_visible;
    int scroll_top, scroll_bottom;  /* inclusive scroll region */

    enum { T_NORMAL, T_ESC, T_CSI, T_OSC } state;
    int params[TERM_MAX_PARAMS];
    int nparams;
    bool private_mode;          /* CSI '?' */

    uint32_t utf8_cp;
    int utf8_need;

    /* Bytes the terminal wants to send back (cursor position reports). */
    void (*reply)(struct term *t, const char *s, size_t n);
};

void term_init(struct term *t, struct screen *scr);
void term_write(struct term *t, const char *s, size_t n);
void term_clear(struct term *t);

#endif
