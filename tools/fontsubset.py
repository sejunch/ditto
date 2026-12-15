#!/usr/bin/env python3
"""Make fonts/unifont-ditto.hex: the blocks of GNU Unifont the console uses.

    python3 tools/fontsubset.py /usr/share/unifont/unifont.hex fonts/unifont-ditto.hex

Run once by hand (the result is in the repository); the build only reads
the subset.  Unifont's glyphs are 16 pixels high, 8 wide (half width) or
16 wide (full width: Hangul, CJK).  See fonts/README.md for the license.
"""
import sys

BLOCKS = [
    (0x0020, 0x024F, "Latin"),
    (0x0250, 0x02FF, "IPA, spacing modifiers"),
    (0x0370, 0x03FF, "Greek"),
    (0x0400, 0x04FF, "Cyrillic"),
    (0x1100, 0x11FF, "Hangul Jamo"),
    (0x2000, 0x206F, "General punctuation"),
    (0x2070, 0x209F, "Superscripts and subscripts"),
    (0x20A0, 0x20CF, "Currency"),
    (0x2100, 0x214F, "Letterlike"),
    (0x2150, 0x218F, "Number forms"),
    (0x2190, 0x21FF, "Arrows"),
    (0x2200, 0x22FF, "Mathematical operators"),
    (0x2300, 0x23FF, "Miscellaneous technical"),
    (0x2460, 0x24FF, "Enclosed alphanumerics"),
    (0x2500, 0x257F, "Box drawing"),
    (0x2580, 0x259F, "Block elements"),
    (0x25A0, 0x25FF, "Geometric shapes"),
    (0x2600, 0x26FF, "Miscellaneous symbols"),
    (0x2700, 0x27BF, "Dingbats"),
    (0x3000, 0x303F, "CJK symbols and punctuation"),
    (0x3040, 0x30FF, "Hiragana, Katakana"),
    (0x3130, 0x318F, "Hangul compatibility Jamo"),
    (0x3200, 0x32FF, "Enclosed CJK letters"),
    (0xA960, 0xA97F, "Hangul Jamo Extended-A"),
    (0xAC00, 0xD7AF, "Hangul syllables"),
    (0xD7B0, 0xD7FF, "Hangul Jamo Extended-B"),
    (0xFF00, 0xFFEF, "Halfwidth and fullwidth forms"),
    (0xFFFD, 0xFFFD, "Replacement character"),
]

def wanted(cp):
    return any(lo <= cp <= hi for lo, hi, _ in BLOCKS)

def main(src, dst):
    out = []
    with open(src) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            cp, bits = line.split(':')
            if wanted(int(cp, 16)):
                out.append(line)
    with open(dst, 'w') as f:
        f.write('# GNU Unifont 15.1.01, the blocks Ditto\'s console uses.\n')
        f.write('# Made by tools/fontsubset.py.  License: fonts/README.md.\n')
        for line in out:
            f.write(line + '\n')
    print(f'{dst}: {len(out)} glyphs')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
