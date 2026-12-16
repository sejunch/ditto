#!/usr/bin/env python3
"""ntfsls.py: list or copy out the files of an NTFS volume (read-only).

    ntfsls.py ls IMAGE
    ntfsls.py extract IMAGE DIR

A small reader in Python, written for tests from the format's
description: it reads the boot sector, MFT records (with fixups and
attribute lists), run lists (sparse and LZNT1-compressed too), and
directory B-trees, and walks them from the root.  It is what Ditto's
driver is checked against, besides the host tree a volume was made from.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkntfs import lznt1_decompress  # noqa: E402

SECTOR = 512


class NTFSError(Exception):
    pass


def fixup(b):
    off, cnt = struct.unpack_from("<HH", b, 4)
    usn = b[off:off + 2]
    for i in range(1, cnt):
        end = i * SECTOR - 2
        if b[end:end + 2] != usn:
            raise NTFSError("torn block (update sequence mismatch)")
        b[end:end + 2] = b[off + 2 * i:off + 2 * i + 2]
    return b


def decode_runs(b, p):
    runs, prev = [], 0
    while b[p]:
        h = b[p]
        lb, ob = h & 15, h >> 4
        n = int.from_bytes(b[p + 1:p + 1 + lb], "little")
        if ob:
            prev += int.from_bytes(b[p + 1 + lb:p + 1 + lb + ob], "little", signed=True)
            runs.append((prev, n))
        else:
            runs.append((None, n))
        p += 1 + lb + ob
    return runs


class Vol:
    def __init__(self, path):
        self.f = open(path, "rb")
        boot = self.read(0, SECTOR)
        if boot[3:11] != b"NTFS    ":
            raise NTFSError("not NTFS")
        bps, spc = struct.unpack_from("<HB", boot, 11)
        self.cs = bps * (spc if spc <= 0x80 else 1 << (256 - spc))
        self.mft_lcn, = struct.unpack_from("<q", boot, 48)
        r = struct.unpack_from("<b", boot, 64)[0]
        self.rec = r * self.cs if r > 0 else 1 << -r
        i = struct.unpack_from("<b", boot, 68)[0]
        self.idx = i * self.cs if i > 0 else 1 << -i
        rec0 = fixup(bytearray(self.read(self.mft_lcn * self.cs, self.rec)))
        self.mft_runs = None
        for a in self.attrs_in(rec0):
            if a["type"] == 0x80 and not a["name"]:
                self.mft_runs = a["runs"]
        up = self.stream(10)
        self.upcase = struct.unpack(f"<{len(up) // 2}H", up)

    def read(self, pos, n):
        self.f.seek(pos)
        return self.f.read(n)

    def read_runs(self, runs, size):
        out = bytearray()
        for lcn, n in runs:
            out += bytes(n * self.cs) if lcn is None else self.read(lcn * self.cs, n * self.cs)
            if len(out) >= size:
                break
        return bytes(out[:size]).ljust(size, b"\0")

    def record_pos(self, n):
        """Byte position of record n in the image."""
        vcn, off = divmod(n * self.rec, self.cs)
        v = 0
        for lcn, k in self.mft_runs:
            if vcn < v + k:
                return (lcn + vcn - v) * self.cs + off
            v += k
        raise NTFSError(f"record {n} past the MFT")

    def record(self, n):
        out = bytearray()
        pos = n * self.rec
        while len(out) < self.rec:
            vcn, off = divmod(pos, self.cs)
            v, lcn = 0, None
            for l, k in self.mft_runs:
                if vcn < v + k:
                    lcn = l + vcn - v
                    break
                v += k
            if lcn is None:
                raise NTFSError(f"record {n} past the MFT")
            take = min(self.cs - off, self.rec - len(out))
            out += self.read(lcn * self.cs + off, take)
            pos += take
        if out[:4] != b"FILE":
            raise NTFSError(f"record {n}: no FILE magic")
        return fixup(out)

    def attrs_in(self, rec):
        p = struct.unpack_from("<H", rec, 20)[0]
        out = []
        while True:
            t, ln = struct.unpack_from("<II", rec, p)
            if t == 0xFFFFFFFF:
                return out
            nonres, nlen, noff, flags, aid = struct.unpack_from("<BBHHH", rec, p + 8)
            a = {"type": t, "name": rec[p + noff:p + noff + 2 * nlen].decode("utf-16-le"),
                 "flags": flags, "id": aid, "resident": not nonres}
            if nonres:
                sv, lv, ro, cu = struct.unpack_from("<qqHB", rec, p + 16)
                al, sz, ini = struct.unpack_from("<qqq", rec, p + 40)
                a.update(start=sv, last=lv, cu=cu, alloc=al, size=sz, init=ini,
                         runs=decode_runs(rec, p + ro))
            else:
                vl, vo = struct.unpack_from("<IH", rec, p + 16)
                a["value"] = bytes(rec[p + vo:p + vo + vl])
            out.append(a)
            p += ln

    def all_attrs(self, n):
        rec = self.record(n)
        base = self.attrs_in(rec)
        al = [a for a in base if a["type"] == 0x20]
        if not al:
            return rec, base
        a = al[0]
        data = a["value"] if a["resident"] else self.read_runs(a["runs"], a["size"])
        out, p, cache = [], 0, {n: base}
        while p < len(data):
            t, ln, nl, no, vcn, ref, aid = struct.unpack_from("<IHBBqQH", data, p)
            rn = ref & ((1 << 48) - 1)
            if rn not in cache:
                cache[rn] = self.attrs_in(self.record(rn))
            for x in cache[rn]:
                if x["type"] == t and x["id"] == aid:
                    out.append(x)
            p += ln
        return rec, out

    def stream(self, n, type_=0x80, name=""):
        _, attrs = self.all_attrs(n)
        parts = [a for a in attrs if a["type"] == type_ and a["name"] == name]
        if not parts:
            return None
        if parts[0]["resident"]:
            return parts[0]["value"]
        parts.sort(key=lambda a: a["start"])
        runs = [r for a in parts for r in a["runs"]]
        first = parts[0]
        size, init = first["size"], first["init"]
        if first["flags"] & 1:
            unit = (1 << first["cu"]) * self.cs
            out = bytearray()
            vcn_runs = []
            v = 0
            for lcn, k in runs:
                for c in range(k):
                    vcn_runs.append(None if lcn is None else lcn + c)
            per = unit // self.cs
            for u in range(0, len(vcn_runs), per):
                cl = vcn_runs[u:u + per]
                if all(c is None for c in cl):
                    out += bytes(unit)
                elif all(c is not None for c in cl):
                    out += b"".join(self.read(c * self.cs, self.cs) for c in cl)
                else:
                    comp = b"".join(self.read(c * self.cs, self.cs) for c in cl if c is not None)
                    out += lznt1_decompress(comp, unit)
            data = bytes(out[:size])
        else:
            data = self.read_runs(runs, size)
        return data[:init].ljust(size, b"\0")

    def entries(self, n):
        """(name, ns, ref) of every entry in directory n's index."""
        root = self.stream(n, 0x90, "$I30")
        out = []

        def walk(buf, p, end):
            while p < end:
                ref, ln, kl, fl = struct.unpack_from("<QHHH", buf, p)
                if fl & 1:
                    vcn = struct.unpack_from("<q", buf, p + ln - 8)[0]
                    node(vcn)
                if fl & 2:
                    return
                k = buf[p + 16:p + 16 + kl]
                nl, ns = k[64], k[65]
                out.append((k[66:66 + 2 * nl].decode("utf-16-le", "replace"), ns, ref, k))
                p += ln
        alloc = self.stream(n, 0xA0, "$I30")
        unit = self.cs if self.cs <= self.idx else SECTOR

        def node(vcn):
            b = fixup(bytearray(alloc[vcn * unit:vcn * unit + self.idx]))
            if b[:4] != b"INDX":
                raise NTFSError("bad INDX block")
            eo, tot = struct.unpack_from("<II", b, 24)
            walk(b, 24 + eo, 24 + tot)
        eo, tot = struct.unpack_from("<II", root, 16)
        walk(root, 16 + eo, 16 + tot)
        return out

    def reparse(self, n):
        v = self.stream(n, 0xC0)
        if v is None:
            return None
        tag, dlen = struct.unpack_from("<IH", v)
        if tag == 0xA000001D:
            return tag, v[12:8 + dlen].decode(), 1
        so, sl, po, pl = struct.unpack_from("<HHHH", v, 8)
        base = 20 if tag == 0xA000000C else 16
        flags = struct.unpack_from("<I", v, 16)[0] if tag == 0xA000000C else 0
        sub = v[base + so:base + so + sl].decode("utf-16-le")
        return tag, sub, flags


def walk(vol, n=5, rel="", depth=0, seen=None):
    for name, ns, ref, key in sorted(vol.entries(n)):
        r = ref & ((1 << 48) - 1)
        if ns == 2 or r < 16 or name == ".":
            continue
        fa = struct.unpack_from("<I", key, 56)[0]
        path = f"{rel}/{name}"
        rp = vol.reparse(r) if fa & 0x400 else None
        if rp:
            tag, sub, flags = rp
            if tag == 0xA000001D:
                t = sub
            elif sub.startswith("\\??\\") and len(sub) > 6 and sub[5] == ":":
                t = "../" * depth + sub[7:].replace("\\", "/")
            else:
                t = sub.replace("\\", "/")
            yield ("link", path, t)
        elif fa & 0x10000000:
            yield ("dir", path, None)
            yield from walk(vol, r, path, depth + 1)
        else:
            yield ("file", path, r)


def main():
    cmd, img = sys.argv[1], sys.argv[2]
    vol = Vol(img)
    if cmd == "ls":
        for kind, path, x in walk(vol):
            print(kind, path, x if kind == "link" else "")
    elif cmd == "extract":
        out = sys.argv[3]
        for kind, path, x in walk(vol):
            p = out + path
            if kind == "dir":
                os.makedirs(p, exist_ok=True)
            elif kind == "link":
                os.symlink(x, p)
            else:
                with open(p, "wb") as f:
                    f.write(vol.stream(x))


if __name__ == "__main__":
    main()
