/*
 * gfx.h: drawing into 32-bit pixel surfaces, and text with Ditto's font.
 *
 * Shared by the display server (user/win/server.c) and its programs.  A
 * pixel is 0x00RRGGBB, the layout of /dev/fb0 on the std VGA and of every
 * window buffer.  Colours with an alpha byte (0xAARRGGBB) are only taken
 * by the blending calls.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_GFX_H
#define DITTO_WIN_GFX_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t *px;
    int w, h;
    int stride;                 /* pixels from one row to the next */
} surface;

typedef struct { int x, y, w, h; } rect;

static inline rect mkrect(int x, int y, int w, int h) { return (rect){ x, y, w, h }; }
static inline bool rect_empty(rect r) { return r.w <= 0 || r.h <= 0; }
static inline bool rect_has(rect r, int x, int y)
{
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
rect rect_and(rect a, rect b);              /* intersection (may be empty) */
rect rect_or(rect a, rect b);               /* smallest rect holding both */
static inline rect surface_rect(const surface *s) { return mkrect(0, 0, s->w, s->h); }

void fill(surface *s, rect r, uint32_t c);
/* Blend 0xAARRGGBB over the rect. */
void fill_blend(surface *s, rect r, uint32_t argb);
void frame(surface *s, rect r, uint32_t c);         /* 1-pixel outline */
void hline(surface *s, int x, int y, int w, uint32_t c);
void vline(surface *s, int x, int y, int h, uint32_t c);
void line(surface *s, int x0, int y0, int x1, int y1, uint32_t c, int thick);
void fill_circle(surface *s, int cx, int cy, int r, uint32_t c);
/* Vertical gradient from top to bottom colour. */
void fill_gradient(surface *s, rect r, uint32_t top, uint32_t bottom);
/* Copy src's rect `from` to (x, y) in dst, clipped to `clip` and dst. */
void blit(surface *dst, int x, int y, const surface *src, rect from, rect clip);
/* Rounded rectangles, with smoothed edges.  `corners` says which corners
 * are round; the others stay square.  Colours here are 0xAARRGGBB
 * (0xFF...... for solid). */
#define CORNER_TL 1
#define CORNER_TR 2
#define CORNER_BL 4
#define CORNER_BR 8
#define CORNERS_ALL 15
void fill_round(surface *s, rect r, int rad, uint32_t argb, int corners);
/* The 1-pixel outline of the same shape. */
void frame_round(surface *s, rect r, int rad, uint32_t argb, int corners);
/* blit(), with the copied rect's corners rounded off: what is under them
 * shows through. */
void blit_round(surface *dst, int x, int y, const surface *src, rect from, rect clip, int rad,
                int corners);
/* A soft shadow around the rounded rect r: darkest (alpha `a`) at its
 * edge, fading out over `size` pixels.  Only what is outside r, less its
 * rounding, is drawn: r itself is for the thing that casts it. */
void shadow_round(surface *s, rect r, int rad, int size, uint8_t a);
/* Copy a rect from a surface into raw memory of another stride (to the
 * screen, whose rows may be longer than its width). */
void copy_rect(uint32_t *dst, int dst_stride, const surface *src, rect r);

/* ---- text ---- */

#define FONT_PATH "/usr/share/fonts/ditto-16.font"
#define FONT_H 16

bool font_load(const char *path);           /* once, before drawing text */
/* The glyph's bitmap and width (8 or 16 pixels), or NULL. */
const uint8_t *font_glyph(uint32_t cp, int *width);
/* Width in pixels of UTF-8 text (8 per narrow character, 16 per wide). */
int text_width(const char *s);
/* Draw UTF-8 text with its top-left at (x, y), `scale` times as big;
 * returns the x after it.  Nothing outside `clip`. */
int draw_text(surface *s, int x, int y, const char *text, uint32_t c, rect clip);
int draw_text_scaled(surface *s, int x, int y, const char *text, uint32_t c, int scale, rect clip);
/* One character, `width` cells; bg 0xFF000000 means transparent. */
void draw_char(surface *s, int x, int y, uint32_t cp, uint32_t fg, uint32_t bg, rect clip);
/* Text cut to fit maxw pixels, with "…" when it was cut, into out. */
void text_fit(const char *s, int maxw, char *out, int outlen);

/* Decode one UTF-8 character; returns bytes used (at least 1). */
int utf8_next(const char *s, uint32_t *cp);

#endif
