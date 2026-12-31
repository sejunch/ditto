/*
 * mkbmp: a small Windows bitmap (.bmp, 24 bits a pixel) in four
 * quadrants of one colour each, for test programs' resources.
 *
 *   mkbmp OUT.bmp WIDTH HEIGHT TOPLEFT TOPRIGHT BOTTOMLEFT BOTTOMRIGHT
 *
 * Colours are RRGGBB in hex.  The rows are stored bottom up, as a .bmp
 * keeps them, so a reader that gets the order wrong shows it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void le(uint8_t *p, uint32_t v, int n)
{
    for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

int main(int argc, char **argv)
{
    tool_name = "mkbmp";
    if (argc != 8) die("usage: mkbmp OUT.bmp WIDTH HEIGHT TOPLEFT TOPRIGHT BOTTOMLEFT BOTTOMRIGHT");
    int w = atoi(argv[2]), h = atoi(argv[3]);
    if (w < 2 || h < 2 || w > 4096 || h > 4096) die("bad size %sx%s", argv[2], argv[3]);
    uint32_t c[4];
    for (int i = 0; i < 4; i++) c[i] = (uint32_t)strtoul(argv[4 + i], NULL, 16);
    size_t stride = ((size_t)w * 3 + 3) & ~(size_t)3, size = 54 + stride * h;
    uint8_t *b = xcalloc(size, 1);
    b[0] = 'B', b[1] = 'M';
    le(b + 2, (uint32_t)size, 4);
    le(b + 10, 54, 4);                          /* the pixels' offset */
    le(b + 14, 40, 4);                          /* BITMAPINFOHEADER */
    le(b + 18, (uint32_t)w, 4);
    le(b + 22, (uint32_t)h, 4);                 /* positive: bottom up */
    le(b + 26, 1, 2);
    le(b + 28, 24, 2);
    le(b + 34, (uint32_t)(stride * h), 4);
    for (int y = 0; y < h; y++) {
        uint8_t *row = b + 54 + stride * (size_t)(h - 1 - y);
        for (int x = 0; x < w; x++) {
            uint32_t v = c[(y >= h / 2) * 2 + (x >= w / 2)];
            row[x * 3] = (uint8_t)v, row[x * 3 + 1] = (uint8_t)(v >> 8), row[x * 3 + 2] = (uint8_t)(v >> 16);
        }
    }
    write_file(argv[1], b, size);
    free(b);
    return 0;
}
