#!/usr/bin/env python3
"""fh4conv: rewrite a program's C++ exception tables from FH3 to FH4.

    python3 tools/fh4conv.py in.exe out.exe

Visual C++ 2019 and later describe try blocks and the objects to destroy
in a packed form (FH4) that __CxxFrameHandler4 reads; clang, the only C++
compiler for Windows on the build machine, writes the older FH3 form that
__CxxFrameHandler3 reads.  So that winrun's FH4 reader is tested on the
same program as its FH3 one, this tool rewrites every FH3 FuncInfo of a
program into FH4 tables, in a new section, points each function's unwind
data at them, and renames the program's import of __CxxFrameHandler3 to
__CxxFrameHandler4 (from the same DLL: winrun finds both in its
vcruntime).

What it writes is FH4 as the format is publicly described: a header
byte, variable-length numbers, an unwind map whose entries name the next
state by how far back it starts, try and handler maps, and one
address-to-state map for each piece of a function (the function and each
of its funclets), since clang's functions are split that way.  Unwind
actions are all funclets, as in FH3; FH4's destructor-with-object entries
and continuation addresses are not produced, as clang's code has no
counterpart for them.

SPDX-License-Identifier: MIT
"""
import struct
import sys

MAGIC = (0x19930520, 0x19930521, 0x19930522)

FH4_IS_CATCH, FH4_IS_SEPARATED, FH4_UNWIND_MAP, FH4_TRY_MAP, FH4_EHS, FH4_NOEXCEPT = 1, 2, 8, 0x10, 0x20, 0x40


def enc_u(v):
    """FH4's variable-length number: the low bits of the first byte say how long"""
    v &= 0xFFFFFFFF
    if v < 1 << 7:
        return bytes([v << 1])
    if v < 1 << 14:
        return ((v << 2) | 1).to_bytes(2, "little")
    if v < 1 << 21:
        return ((v << 3) | 3).to_bytes(3, "little")
    if v < 1 << 28:
        return ((v << 4) | 7).to_bytes(4, "little")
    return bytes([0x0F]) + v.to_bytes(4, "little")


def align(v, a):
    return (v + a - 1) // a * a


class PE:
    def __init__(self, data):
        self.d = bytearray(data)
        pe = struct.unpack_from("<I", self.d, 0x3C)[0]
        if self.d[pe:pe + 4] != b"PE\0\0":
            raise SystemExit("fh4conv: not a PE file")
        self.coff = pe + 4
        self.nsect, = struct.unpack_from("<H", self.d, self.coff + 2)
        optsize, = struct.unpack_from("<H", self.d, self.coff + 16)
        self.opt = self.coff + 20
        if struct.unpack_from("<H", self.d, self.opt)[0] != 0x20B:
            raise SystemExit("fh4conv: not a 64-bit program")
        self.sect_align, self.file_align = struct.unpack_from("<II", self.d, self.opt + 32)
        self.headers_size, = struct.unpack_from("<I", self.d, self.opt + 60)
        self.dirs = self.opt + 112
        self.sects = self.opt + optsize
        self.sections = [struct.unpack_from("<8sIIII", self.d, self.sects + 40 * i) for i in range(self.nsect)]

    def off(self, rva):
        for _, vsize, va, rawsize, raw in self.sections:
            if va <= rva < va + max(vsize, rawsize):
                return raw + rva - va
        raise ValueError(f"RVA {rva:#x} is in no section")

    def u32(self, rva):
        return struct.unpack_from("<I", self.d, self.off(rva))[0]

    def i32s(self, rva, n):
        return struct.unpack_from(f"<{n}i", self.d, self.off(rva))

    def directory(self, i):
        return struct.unpack_from("<II", self.d, self.dirs + 8 * i)

    def add_section(self, name, blob):
        """append a read-only data section; returns its RVA"""
        hdr = self.sects + 40 * self.nsect
        if hdr + 40 > min([self.headers_size] + [s[4] for s in self.sections if s[3]]):
            raise SystemExit("fh4conv: no room for another section header")
        last = max(self.sections, key=lambda s: s[2])
        rva = align(last[2] + max(last[1], last[3]), self.sect_align)
        raw = align(len(self.d), self.file_align)
        rawsize = align(len(blob), self.file_align)
        self.d += bytes(raw - len(self.d)) + blob + bytes(rawsize - len(blob))
        struct.pack_into("<8sIIIIIIHHI", self.d, hdr, name, len(blob), rva, rawsize, raw, 0, 0, 0, 0, 0x40000040)
        self.nsect += 1
        struct.pack_into("<H", self.d, self.coff + 2, self.nsect)
        struct.pack_into("<I", self.d, self.opt + 56, align(rva + len(blob), self.sect_align))
        self.sections.append((name, len(blob), rva, rawsize, raw))
        return rva


def handler_data(pe, unwind_rva):
    """the RVA of the handler data in an UNWIND_INFO, or None"""
    o = pe.off(unwind_rva)
    flags = pe.d[o] >> 3
    if flags & 4 or not flags & 3:     # chained, or no handler
        return None
    ncodes = pe.d[o + 2]
    return unwind_rva + 4 + (ncodes + 1) // 2 * 4 + 4


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[2])
    with open(sys.argv[1], "rb") as f:
        pe = PE(f.read())

    # the functions with FH3 data, and the pieces (RUNTIME_FUNCTIONs) of each
    pdata, psize = pe.directory(3)
    funcs = {}
    for i in range(psize // 12):
        begin, end, unwind = struct.unpack_from("<III", pe.d, pe.off(pdata + 12 * i))
        hd = handler_data(pe, unwind)
        if hd is None:
            continue
        info = pe.u32(hd)
        try:
            magic = pe.u32(info)
        except ValueError:
            continue
        if magic in MAGIC:
            funcs.setdefault(info, []).append((begin, end, hd))

    blob = bytearray()
    sec_rva = None     # known once the size is: two passes

    def build(base):
        out = bytearray()
        patches = []

        def here():
            return base + len(out)

        for info, pieces in sorted(funcs.items()):
            magic, n_unwind, unwind_map, n_try, try_map, n_ip, ip_map, _help = pe.i32s(info, 8)
            flags = pe.i32s(info + 36, 1)[0] if magic >= 0x19930522 else 0

            # unwind map: kind 3 (a funclet) or 0, and how far back the next state starts
            unwind_rva = None
            if n_unwind:
                unwind_rva = here()
                out += enc_u(n_unwind)
                start = len(out)
                offs = []
                for s in range(n_unwind):
                    prev, action = pe.i32s(unwind_map + 8 * s, 2)
                    offs.append(len(out) - start)
                    if prev >= s:
                        raise SystemExit(f"fh4conv: state {s} goes on to state {prev}, which FH4 cannot say")
                    back = offs[s] - offs[prev] if prev >= 0 else 0
                    out += enc_u(back << 2 | (3 if action else 0))
                    if action:
                        out += struct.pack("<i", action)

            # handler arrays, then the try map
            tries = [pe.i32s(try_map + 20 * t, 5) for t in range(n_try)]
            handler_rvas = []
            catch_frames = {}
            for start, end, high, n_catch, catches in tries:
                handler_rvas.append(here())
                out += enc_u(n_catch)
                for c in range(n_catch):
                    cflags, ctype, cobj, chandler, cframe = pe.i32s(catches + 20 * c, 5)
                    catch_frames[chandler & 0xFFFFFFFF] = cframe
                    out.append((1 if cflags else 0) | (2 if ctype else 0) | (4 if cobj else 0))
                    if cflags:
                        out += enc_u(cflags)
                    if ctype:
                        out += struct.pack("<i", ctype)
                    if cobj:
                        out += enc_u(cobj)
                    out += struct.pack("<i", chandler)
            try_rva = None
            if n_try:
                try_rva = here()
                out += enc_u(n_try)
                for (start, end, high, _, _), h in zip(tries, handler_rvas):
                    out += enc_u(start) + enc_u(end) + enc_u(high) + struct.pack("<i", h)

            # an address-to-state map for each piece
            ips = [pe.i32s(ip_map + 8 * k, 2) for k in range(n_ip)]
            maps = []
            for begin, end, _ in sorted(pieces):
                state = -1
                for ip, st in ips:
                    if ip <= begin:
                        state = st
                entries = [(begin, state)] + [(ip, st) for ip, st in ips if begin < ip < end]
                maps.append((begin, here()))
                out += enc_u(len(entries))
                last = begin
                for ip, st in entries:
                    out += enc_u(ip - last) + enc_u(st + 1)
                    last = ip
            if len(maps) > 1:
                ip_rva = here()
                out += enc_u(len(maps))
                for begin, m in maps:
                    out += struct.pack("<ii", begin, m)
            else:
                ip_rva = maps[0][1]

            # a FuncInfo4 for each piece: catch funclets say where their parent's frame is
            for begin, _, hd in pieces:
                h = (FH4_UNWIND_MAP if unwind_rva is not None else 0) | (FH4_TRY_MAP if try_rva is not None else 0)
                h |= (FH4_IS_SEPARATED if len(maps) > 1 else 0)
                h |= (FH4_EHS if flags & 1 else 0) | (FH4_NOEXCEPT if flags & 4 else 0)
                is_catch = begin in catch_frames
                if is_catch:
                    h |= FH4_IS_CATCH
                patches.append((hd, here()))
                out.append(h)
                if unwind_rva is not None:
                    out += struct.pack("<i", unwind_rva)
                if try_rva is not None:
                    out += struct.pack("<i", try_rva)
                out += struct.pack("<i", ip_rva)
                if is_catch:
                    out += enc_u(catch_frames[begin])
        return out, patches

    # the section's place does not depend on its size, so build once to
    # know the size, then again at that place
    probe, _ = build(0)
    sec_rva = pe.add_section(b".fh4\0\0\0\0", bytes(len(probe)))
    blob, patches = build(sec_rva)
    assert len(blob) == len(probe), (len(blob), len(probe))
    pe.d[pe.off(sec_rva):pe.off(sec_rva) + len(blob)] = blob
    for hd, rva in patches:
        struct.pack_into("<I", pe.d, pe.off(hd), rva)

    name = b"__CxxFrameHandler3\0"
    at = pe.d.find(name)
    if at < 0 or pe.d.find(name, at + 1) >= 0:
        raise SystemExit("fh4conv: the import of __CxxFrameHandler3 is not there exactly once")
    pe.d[at:at + len(name)] = b"__CxxFrameHandler4\0"

    with open(sys.argv[2], "wb") as f:
        f.write(pe.d)
    print(f"fh4conv: {len(funcs)} functions, {sum(len(p) for p in funcs.values())} pieces, {len(blob)} bytes of FH4 tables")


if __name__ == "__main__":
    main()
