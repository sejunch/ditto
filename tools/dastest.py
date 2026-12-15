#!/usr/bin/env python3
"""Check das against GNU as.

    dastest.py DAS [--cflags FLAGS] [file.s | file.c ...]

Assembles each file with GNU as and with das and compares, section by
section, the bytes and the relocations (offset, type, the symbol or
section they name, addend), and the defined global symbols.  A .c file
is first compiled to assembly by gcc at -O0, -O2 and -Os (with FLAGS),
so real compiler output of every shape gets checked.  Prints the files
that differ and a total, and exits non-zero if any file differs.
"""
import os
import struct
import subprocess
import sys
import tempfile


def parse_elf(path):
    data = open(path, 'rb').read()
    if data[:4] != b'\x7fELF':
        raise ValueError('not ELF')
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x3A)
    shdrs = []
    for i in range(shnum):
        f = struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shentsize)
        shdrs.append(f)

    def strat(tab, off):
        end = data.index(b'\0', tab + off)
        return data[tab + off:end].decode('utf-8', 'replace')

    shstr = shdrs[shstrndx][4]
    names = [strat(shstr, h[0]) for h in shdrs]
    secs = {}
    syms = []
    symtab = None
    for i, h in enumerate(shdrs):
        if h[1] == 2:
            symtab = i
    if symtab is not None:
        h = shdrs[symtab]
        strtab = shdrs[h[6]][4]
        for k in range(h[5] // 24):
            st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from(
                '<IBBHQQ', data, h[4] + k * 24)
            nm = strat(strtab, st_name)
            typ = st_info & 15
            if typ == 3:
                nm = 'SECTION:' + names[st_shndx]
            syms.append((nm, st_info >> 4, typ, st_other, st_shndx, st_value, st_size))
    for i, h in enumerate(shdrs):
        name, typ, flags = names[i], h[1], h[2]
        if typ in (2, 3, 4) or i == 0:
            continue
        if name.startswith('.note.gnu.property'):
            continue
        content = b'' if typ == 8 else data[h[4]:h[4] + h[5]]
        secs[name] = dict(type=typ, flags=flags, size=h[5], align=h[8], data=content, rel=[])
    for i, h in enumerate(shdrs):
        if h[1] != 4:
            continue
        target = names[h[7]]
        if target not in secs:
            continue
        for k in range(h[5] // 24):
            off, info, add = struct.unpack_from('<QQq', data, h[4] + k * 24)
            s = syms[info >> 32]
            secs[target]['rel'].append((off, info & 0xffffffff, s[0], add))
    defined = {}
    for s in syms:
        nm, bind, typ, other, shndx, value, size = s
        if bind != 0 and nm:
            sec = names[shndx] if 0 < shndx < len(names) else shndx
            defined[nm] = (bind, typ, other, sec, value, size)
    return secs, defined


def compare(a, b):
    sa, da = a
    sb, db = b
    problems = []
    for name in sorted(set(sa) | set(sb)):
        if name not in sa or name not in sb:
            x = sa.get(name) or sb.get(name)
            if x['size'] == 0 and not x['rel']:
                continue
            problems.append('%s 구역이 한쪽에만 있음 (%s)' % (name, 'as' if name in sa else 'das'))
            continue
        x, y = sa[name], sb[name]
        for k in ('type', 'flags', 'size', 'align'):
            if x[k] != y[k]:
                problems.append('%s %s: as=%r das=%r' % (name, k, x[k], y[k]))
        if x['data'] != y['data']:
            for i in range(min(len(x['data']), len(y['data']))):
                if x['data'][i] != y['data'][i]:
                    problems.append('%s 바이트가 0x%x 에서 다름: as=%s das=%s' % (
                        name, i, x['data'][i:i + 12].hex(), y['data'][i:i + 12].hex()))
                    break
            else:
                problems.append('%s 길이가 다름' % name)
        if sorted(x['rel']) != sorted(y['rel']):
            rx, ry = set(x['rel']), set(y['rel'])
            only = sorted(rx - ry)[:3]
            other = sorted(ry - rx)[:3]
            problems.append('%s 재배치 다름: as만 %s, das만 %s' % (name, only, other))
    for nm in sorted(set(da) | set(db)):
        if da.get(nm) != db.get(nm):
            problems.append('기호 %s: as=%s das=%s' % (nm, da.get(nm), db.get(nm)))
            if len(problems) > 12:
                break
    return problems


def main():
    das = sys.argv[1]
    args = sys.argv[2:]
    cflags = []
    if args[:1] == ['--cflags']:
        cflags = args[1].split()
        args = args[2:]
    verbose = os.environ.get('V') == '1'
    bad = 0
    with tempfile.TemporaryDirectory() as tmp:
        files = []
        for f in args:
            if not f.endswith('.c'):
                files.append(f)
                continue
            for o in ('-O0', '-O2', '-Os'):
                out = os.path.join(tmp, '%s%s.s' % (f.replace('/', '_'), o))
                r = subprocess.run(['gcc', o, '-w', '-S', '-o', out, f] + cflags, capture_output=True)
                if r.returncode == 0:
                    files.append(out)
        for f in files:
            oa = os.path.join(tmp, 'a.o')
            ob = os.path.join(tmp, 'b.o')
            r = subprocess.run(['as', '--64', '-o', oa, f], capture_output=True, text=True)
            if r.returncode:
                print('건너뜀  %s (GNU as 실패: %s)' % (f, r.stderr.strip().splitlines()[0]))
                continue
            r = subprocess.run([das, '-o', ob, f], capture_output=True, text=True)
            if r.returncode:
                bad += 1
                print('실패    %s\n  %s' % (f, '\n  '.join(r.stderr.strip().splitlines()[:5])))
                continue
            probs = compare(parse_elf(oa), parse_elf(ob))
            if probs:
                bad += 1
                print('다름    %s\n  %s' % (f, '\n  '.join(probs[:8])))
            elif verbose:
                print('같음    %s' % f)
    print('%d개 중 %d개 다름' % (len(files), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
