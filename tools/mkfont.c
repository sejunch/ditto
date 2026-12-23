/*
 * mkfont: build the console font (kernel/include/uapi/ditto/font.h) from
 * GNU Unifont .hex files.
 *
 *   mkfont OUT.font fonts/unifont-ditto.hex [more.hex ...]
 *
 * Each line of a .hex file is CODEPOINT:BITS, an 8x16 (32 hex digits) or
 * 16x16 (64) glyph.  Later files override earlier ones glyph by glyph.
 * The file is a header, then runs of consecutive code points of one
 * width, then the glyph bits.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CP 0x110000

static uint8_t *glyph[MAX_CP];
static uint8_t glyph_len[MAX_CP];

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void load(const char *path)
{
    char *text = (char *)read_file(path, NULL);
    int lineno = 0;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        lineno++;
        while (isspace((unsigned char)*line)) line++;
        char *end = line + strlen(line);
        while (end > line && isspace((unsigned char)end[-1])) *--end = 0;
        if (!*line || *line == '#') continue;
        char *colon = strchr(line, ':');
        if (!colon || strchr(colon + 1, ':')) die("%s:%d: not CODEPOINT:BITS", path, lineno);
        *colon = 0;
        char *bits = colon + 1, *cpend;
        unsigned long cp = strtoul(line, &cpend, 16);
        if (cpend == line || *cpend || cp >= MAX_CP) die("%s:%d: bad code point", path, lineno);
        size_t len = strlen(bits);
        if (len != 32 && len != 64) {
            fprintf(stderr, "%s:%d: a glyph must be 8x16 or 16x16\n", path, lineno);
            exit(1);
        }
        uint8_t g[32];
        for (size_t i = 0; i < len / 2; i++) {
            int hi = hexval(bits[2 * i]), lo = hexval(bits[2 * i + 1]);
            if (hi < 0 || lo < 0) die("%s:%d: bad hex digits", path, lineno);
            g[i] = hi << 4 | lo;
        }
        free(glyph[cp]);
        glyph[cp] = xmalloc(len / 2);
        memcpy(glyph[cp], g, len / 2);
        glyph_len[cp] = len / 2;
    }
    free(text);
}

int main(int argc, char **argv)
{
    tool_name = "mkfont";
    if (argc < 3) die("usage: mkfont OUT.font FILE.hex...");
    for (int i = 2; i < argc; i++) load(argv[i]);

    struct buf ranges = {0}, data = {0};
    size_t nranges = 0, nglyphs = 0;
    uint32_t r_cp = 0, r_count = 0, r_width = 0, r_off = 0;
    for (uint32_t cp = 0; cp < MAX_CP; cp++) {
        if (!glyph[cp]) continue;
        uint32_t width = glyph_len[cp] == 16 ? 8 : 16;
        if (nranges && r_cp + r_count == cp && r_width == width) {
            r_count++;
        } else {
            if (nranges) {
                uint8_t r[16];
                put32(r, r_cp), put32(r + 4, r_count), put32(r + 8, r_width), put32(r + 12, r_off);
                buf_add(&ranges, r, 16);
            }
            nranges++;
            r_cp = cp, r_count = 1, r_width = width, r_off = data.len;
        }
        buf_add(&data, glyph[cp], glyph_len[cp]);
        nglyphs++;
    }
    if (nranges) {
        uint8_t r[16];
        put32(r, r_cp), put32(r + 4, r_count), put32(r + 8, r_width), put32(r + 12, r_off);
        buf_add(&ranges, r, 16);
    }
    struct buf out = {0};
    uint8_t h[24];
    memcpy(h, "DITTOFNT", 8);
    put32(h + 8, 1), put32(h + 12, 16), put32(h + 16, nranges), put32(h + 20, data.len);
    buf_add(&out, h, sizeof h);
    buf_add(&out, ranges.data, ranges.len);
    buf_add(&out, data.data, data.len);
    write_file(argv[1], out.data, out.len);
    printf("%s: %zu glyphs in %zu ranges, %zu KiB\n", argv[1], nglyphs, nranges, data.len / 1024);
    return 0;
}
