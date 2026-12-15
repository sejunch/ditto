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

/* One character cell.  A wide character (Hangul, CJK) takes two cells:
 * the left one holds it (CELL_WIDE), the right one is CELL_CONT. */
#define CELL_WIDE 1u
#define CELL_CONT 2u

struct cell {
    uint32_t ch;
    uint8_t fg, bg, flags, pad;
};

struct screen {
    int cols, rows;
    void *priv;
    /* Draw codepoint `ch` at (x, y), `width` cells wide (1 or 2). */
    void (*put)(struct screen *s, int x, int y, uint32_t ch, struct cell_attr a, int width);
    /* Copy `n` rows from row `src` to row `dst` (may overlap). */
    void (*move_rows)(struct screen *s, int dst, int src, int n);
    /* Show the cursor at (x, y) over `width` cells, or hide it if !visible. */
    void (*cursor)(struct screen *s, int x, int y, bool visible, int width);
    /* A half-cell cursor instead of an underline: shown while Hangul is
     * being typed, so the input mode can be seen at the cursor. */
    bool cursor_tall;
};

#define TERM_MAX_PARAMS 8

struct term {
    struct screen *scr;
    struct cell *grid;          /* cols * rows cells: what the screen shows */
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

    /* Something drawn over the cursor that is not text (an input method's
     * syllable being composed): 0 for none. */
    uint32_t overlay;

    /* Bytes the terminal wants to send back (cursor position reports). */
    void (*reply)(struct term *t, const char *s, size_t n);
};

/* `grid` has room for scr->cols * scr->rows cells. */
void term_init(struct term *t, struct screen *scr, struct cell *grid);
void term_write(struct term *t, const char *s, size_t n);
void term_clear(struct term *t);
/* Draw every cell again (after the screen lost its contents). */
void term_redraw(struct term *t);
/* Show `ch` (a wide or narrow character) at the cursor, over the text,
 * in reverse video; 0 takes it away.  The text underneath is untouched. */
void term_set_overlay(struct term *t, uint32_t ch);
/* The character in a cell, for tests: 0 for the right half of a wide one. */
uint32_t term_char_at(const struct term *t, int x, int y);

#endif
