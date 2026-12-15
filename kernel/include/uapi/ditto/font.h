/*
 * ditto/font.h: the console font file, /usr/share/fonts/ditto-16.font.
 *
 * Made at build time by tools/mkfont.py from fonts/unifont-ditto.hex.
 * The kernel reads it when it turns the framebuffer console on; it is a
 * file and not part of the kernel, so the font can be replaced (and keeps
 * its own license, fonts/README.md).  Little endian throughout.
 *
 *   struct dfont_header
 *   struct dfont_range[nranges]     sorted by first, not overlapping
 *   glyph bitmaps                   data_size bytes
 *
 * A range is a run of consecutive code points of the same width.  Each
 * glyph is `height` rows of (width + 7) / 8 bytes, most significant bit
 * leftmost.  Width 8 is a half-width (one cell) glyph, 16 a full-width
 * (two cell) one.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_UAPI_FONT_H
#define DITTO_UAPI_FONT_H
#if !__STDC_HOSTED__
#include <kernel/types.h>
#else
#include <stdint.h>
#endif

#define DFONT_MAGIC   "DITTOFNT"
#define DFONT_VERSION 1

struct dfont_header {
    char magic[8];
    uint32_t version;
    uint32_t height;
    uint32_t nranges;
    uint32_t data_size;
};

struct dfont_range {
    uint32_t first;     /* first code point */
    uint32_t count;
    uint32_t width;     /* 8 or 16 */
    uint32_t offset;    /* of the first glyph, from the start of the bitmaps */
};

#endif
