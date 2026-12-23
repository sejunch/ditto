/*
 * sfnt.h: OpenType and TrueType font files (sfnt.c), for DirectWrite.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_SFNT_H
#define W64_SFNT_H

#include <stddef.h>
#include <stdint.h>

#define SFNT_TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* one face of a font file, read in place */
struct sfnt {
    const uint8_t *data;
    size_t size;
    const uint8_t *dir;                 /* the table directory */
    int ntables;
    int cff;                            /* outlines in 'CFF ' (Type 2 charstrings) */
    unsigned upem;
    int loca_long;
    int xmin, ymin, xmax, ymax;
    unsigned mac_style;
    unsigned nglyphs, nhmetrics, nvmetrics;
    int hhea_ascent, hhea_descent, hhea_gap;
    const uint8_t *glyf, *loca, *hmtx, *vmtx, *os2, *cmap;
    uint32_t glyf_len, loca_len, hmtx_len, vmtx_len, os2_len, cmap_len;
    int symbol;                         /* the character map is a symbol font's */
    /* 'CFF ' outlines: the table, and its INDEXes as offsets in it (0: none) */
    const uint8_t *cffd;
    uint32_t cff_len, cs_off, gsubr_off, lsubr_off, fdarray_off, fdselect_off;
};

struct sfnt_metrics {
    int upem, ascent, descent, line_gap, cap_height, x_height;
    int underline_pos, underline_size, strike_pos, strike_size;
};

/* where an outline goes: points in the units the caller asked for */
struct sfnt_sink {
    void *ctx;
    void (*move)(void *ctx, float x, float y);
    void (*line)(void *ctx, float x, float y);
    void (*quad)(void *ctx, float cx, float cy, float x, float y);
    void (*close)(void *ctx);
    /* a cubic curve (CFF outlines); without it the curve comes as lines */
    void (*cubic)(void *ctx, float c1x, float c1y, float c2x, float c2y, float x, float y);
};

int sfnt_face_count(const uint8_t *d, size_t n);
int sfnt_open(struct sfnt *f, const uint8_t *d, size_t n, int index);
int sfnt_is_cff(const struct sfnt *f);
const uint8_t *sfnt_table(const struct sfnt *f, uint32_t tag, uint32_t *len);
uint16_t sfnt_glyph(const struct sfnt *f, uint32_t cp);
void sfnt_hmetrics(const struct sfnt *f, uint16_t g, int *advance, int *lsb);
int sfnt_vmetrics(const struct sfnt *f, uint16_t g, int *advance, int *tsb);
int sfnt_glyph_box(const struct sfnt *f, uint16_t g, int *xmin, int *ymin, int *xmax, int *ymax);
/* the glyph's outline, scaled and moved; flip_y: y grows downwards */
int sfnt_outline(const struct sfnt *f, uint16_t g, float scale, float ox, float oy, int flip_y,
                 const struct sfnt_sink *s);
/* the glyph's coverage added into out (w x h bytes, rows stride apart),
 * its origin at (ox, oy) pixels with y down */
int sfnt_draw(const struct sfnt *f, uint16_t g, float scale, float ox, float oy, uint8_t *out, int w, int h,
              long stride);
int sfnt_names(const struct sfnt *f, int id, void (*cb)(void *ctx, int platform, int lang, const uint16_t *s, int n),
               void *ctx);
int sfnt_weight(const struct sfnt *f);
int sfnt_width(const struct sfnt *f);
int sfnt_slope(const struct sfnt *f);
void sfnt_metrics(const struct sfnt *f, struct sfnt_metrics *m);

#endif
