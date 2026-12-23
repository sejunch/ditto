/*
 * fontsubset: fonts/unifont-ditto.hex, the blocks of GNU Unifont the
 * console uses.
 *
 *   fontsubset /usr/share/unifont/unifont.hex fonts/unifont-ditto.hex
 *
 * Run once by hand (the result is in the repository); the build only
 * reads the subset.  Unifont's glyphs are 16 pixels high, 8 wide (half
 * width) or 16 wide (full width: Hangul, CJK).  See fonts/README.md for
 * the license.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
    unsigned lo, hi;
    const char *name;
} BLOCKS[] = {
    {0x0020, 0x024F, "Latin"},
    {0x0250, 0x02FF, "IPA, spacing modifiers"},
    {0x0370, 0x03FF, "Greek"},
    {0x0400, 0x04FF, "Cyrillic"},
    {0x1100, 0x11FF, "Hangul Jamo"},
    {0x2000, 0x206F, "General punctuation"},
    {0x2070, 0x209F, "Superscripts and subscripts"},
    {0x20A0, 0x20CF, "Currency"},
    {0x2100, 0x214F, "Letterlike"},
    {0x2150, 0x218F, "Number forms"},
    {0x2190, 0x21FF, "Arrows"},
    {0x2200, 0x22FF, "Mathematical operators"},
    {0x2300, 0x23FF, "Miscellaneous technical"},
    {0x2460, 0x24FF, "Enclosed alphanumerics"},
    {0x2500, 0x257F, "Box drawing"},
    {0x2580, 0x259F, "Block elements"},
    {0x25A0, 0x25FF, "Geometric shapes"},
    {0x2600, 0x26FF, "Miscellaneous symbols"},
    {0x2700, 0x27BF, "Dingbats"},
    {0x3000, 0x303F, "CJK symbols and punctuation"},
    {0x3040, 0x30FF, "Hiragana, Katakana"},
    {0x3130, 0x318F, "Hangul compatibility Jamo"},
    {0x3200, 0x32FF, "Enclosed CJK letters"},
    {0xA960, 0xA97F, "Hangul Jamo Extended-A"},
    {0xAC00, 0xD7AF, "Hangul syllables"},
    {0xD7B0, 0xD7FF, "Hangul Jamo Extended-B"},
    {0xFF00, 0xFFEF, "Halfwidth and fullwidth forms"},
    {0xFFFD, 0xFFFD, "Replacement character"},
};

static bool wanted(unsigned long cp)
{
    for (size_t i = 0; i < sizeof BLOCKS / sizeof BLOCKS[0]; i++)
        if (BLOCKS[i].lo <= cp && cp <= BLOCKS[i].hi) return true;
    return false;
}

static bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

int main(int argc, char **argv)
{
    tool_name = "fontsubset";
    if (argc != 3) {
        fprintf(stderr, "usage: fontsubset UNIFONT_HEX OUT\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "r");
    if (!f) die_errno("%s", argv[1]);
    struct buf b = {0};
    buf_adds(&b, "# GNU Unifont 15.1.01, the blocks Ditto's console uses.\n"
                 "# Made by tools/fontsubset.c.  License: fonts/README.md.\n");
    size_t n = 0;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char *s = line;
        while (*s && space(*s)) s++;
        size_t m = strlen(s);
        while (m && space(s[m - 1])) m--;
        s[m] = 0;
        if (!*s || *s == '#') continue;
        char *colon = strchr(s, ':');
        if (!colon || strchr(colon + 1, ':')) die("%s: not a glyph line: %s", argv[1], s);
        char *end;
        unsigned long cp = strtoul(s, &end, 16);
        if (end != colon) die("%s: not a code point: %s", argv[1], s);
        if (wanted(cp)) {
            buf_printf(&b, "%s\n", s);
            n++;
        }
    }
    free(line);
    fclose(f);
    write_file(argv[2], b.data, b.len);
    printf("%s: %zu glyphs\n", argv[2], n);
    return 0;
}
