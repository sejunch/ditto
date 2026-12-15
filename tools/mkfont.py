#!/usr/bin/env python3
"""Build the console font (kernel/include/uapi/ditto/font.h) from .hex files.

    python3 tools/mkfont.py out.font fonts/unifont-ditto.hex [more.hex ...]

Later files override earlier ones glyph by glyph.
"""
import struct
import sys

def load(paths):
    glyphs = {}
    for p in paths:
        with open(p) as f:
            for n, line in enumerate(f, 1):
                line = line.strip()
                if not line or line.startswith('#'):
                    continue
                cp, bits = line.split(':')
                if len(bits) not in (32, 64):
                    sys.exit(f'{p}:{n}: a glyph must be 8x16 or 16x16')
                glyphs[int(cp, 16)] = bytes.fromhex(bits)
    return glyphs

def main(out, paths):
    glyphs = load(paths)
    ranges, data = [], bytearray()
    for cp in sorted(glyphs):
        g = glyphs[cp]
        width = 8 if len(g) == 16 else 16
        if ranges and ranges[-1][0] + ranges[-1][1] == cp and ranges[-1][2] == width:
            ranges[-1][1] += 1
        else:
            ranges.append([cp, 1, width, len(data)])
        data += g
    with open(out, 'wb') as f:
        f.write(struct.pack('<8sIIII', b'DITTOFNT', 1, 16, len(ranges), len(data)))
        for r in ranges:
            f.write(struct.pack('<IIII', *r))
        f.write(data)
    print(f'{out}: {len(glyphs)} glyphs in {len(ranges)} ranges, {len(data) // 1024} KiB')

if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2:])
