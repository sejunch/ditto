#!/usr/bin/env python3
"""mkexfat: makes an exFAT volume, written from Microsoft's exFAT
specification (2019), and fills it from a host directory.

    python3 tools/mkexfat.py IMAGE SIZE_MB [--from DIR] [--label LABEL]
                             [--cluster BYTES] [--chains] [--tz QUARTERS]
                             [--vdl NAME=BYTES ...] [--percent]

The layout is the one the specification recommends: the main and backup
boot regions (twelve sectors each, with the checksum sector), one FAT, and
the cluster heap starting with the allocation bitmap, the up-case table and
the root directory.

Files and directories are stored the way Windows stores them, contiguous
and marked "no FAT chain", unless --chains is given; then every other one
is given a FAT chain through scattered clusters, so that both ways, and
fragmented files, are on the same volume.

  --tz QUARTERS  writes times as local time QUARTERS * 15 minutes east of
                 UTC with that offset recorded (a reader must still get the
                 host's times back);
  --vdl N=B      gives the file named N a valid data length of B bytes and
                 fills the rest of its clusters with 0xA5: a reader must
                 return zeros there (the host file should hold zeros there
                 too, so that the two compare equal).

Python's str.upper() supplies the up-case table, compressed as the
specification describes.
"""
import argparse
import os
import struct
import sys
import time

SECTOR = 512
EOC = 0xFFFFFFFF


def entry_sum(data, skip_checksum=True):
    c = 0
    for i, b in enumerate(data):
        if skip_checksum and i in (2, 3):
            continue
        c = (((c & 1) << 15) | (c >> 1)) + b & 0xFFFF
    return c


def boot_sum(region):
    c = 0
    for i, b in enumerate(region):
        if i in (106, 107, 112):
            continue
        c = ((((c & 1) << 31) | (c >> 1)) + b) & 0xFFFFFFFF
    return c


def table_sum(data):
    c = 0
    for b in data:
        c = ((((c & 1) << 31) | (c >> 1)) + b) & 0xFFFFFFFF
    return c


def upcase_map():
    t = list(range(65536))
    for i in range(65536):
        if 0xD800 <= i < 0xE000:
            continue
        u = chr(i).upper()
        if len(u) == 1 and ord(u) < 0x10000:
            t[i] = ord(u)
    return t


def compress_upcase(t):
    out = []
    i = 0
    while i < 65536:
        if t[i] == i:
            j = i
            while j < 65536 and t[j] == j:
                j += 1
            out += [0xFFFF, j - i]
            i = j
        else:
            out.append(t[i])
            i += 1
    return struct.pack(f"<{len(out)}H", *out)


def name_hash(up, units):
    h = 0
    for u in units:
        c = up[u]
        for b in (c & 0xFF, c >> 8):
            h = (((h & 1) << 15) | (h >> 1)) + b & 0xFFFF
    return h


def utf16(s):
    b = s.encode("utf-16-le")
    return list(struct.unpack(f"<{len(b) // 2}H", b))


def ex_time(t, quarters):
    lt = time.gmtime(int(t) + quarters * 15 * 60)
    y = max(lt.tm_year, 1980)
    ts = ((y - 1980) << 25 | lt.tm_mon << 21 | lt.tm_mday << 16 |
          lt.tm_hour << 11 | lt.tm_min << 5 | lt.tm_sec // 2)
    ms10 = (lt.tm_sec % 2) * 100 + int((t - int(t)) * 100)
    off = 0x80 | (quarters & 0x7F)
    return ts, ms10, off


class Volume:
    def __init__(self, size, cluster, label, chains, quarters):
        self.size = size
        self.cs = cluster
        self.spc_shift = (cluster // SECTOR).bit_length() - 1
        self.label = label
        self.chains = chains
        self.quarters = quarters
        total = size // SECTOR
        self.fat_off = 128
        heap_align = cluster // SECTOR
        count = (total - self.fat_off) // (cluster // SECTOR)
        while True:
            fat_len = ((count + 2) * 4 + SECTOR - 1) // SECTOR
            heap = self.fat_off + fat_len
            heap = (heap + heap_align - 1) // heap_align * heap_align
            n = (total - heap) // (cluster // SECTOR)
            if n >= count:
                break
            count = n
        self.count, self.fat_len, self.heap_off, self.total = count, fat_len, heap, total
        self.fat = [0] * (count + 2)
        self.fat[0], self.fat[1] = 0xFFFFFFF8, 0xFFFFFFFF
        self.used = bytearray((count + 7) // 8)
        self.img = bytearray(size)
        self.up = upcase_map()
        self.nfiles = 0
        self.vdl = {}

    # ---- clusters ----
    def is_used(self, c):
        return self.used[(c - 2) // 8] >> ((c - 2) % 8) & 1

    def mark(self, c):
        assert not self.is_used(c)
        self.used[(c - 2) // 8] |= 1 << ((c - 2) % 8)

    def alloc(self, n, contig):
        """n clusters: a contiguous run, or a chain through every other free one."""
        if n == 0:
            return 0, []
        if contig:
            run, start = 0, 2
            for c in range(2, self.count + 2):
                if self.is_used(c):
                    run = 0
                    continue
                if run == 0:
                    start = c
                run += 1
                if run == n:
                    got = list(range(start, start + n))
                    for x in got:
                        self.mark(x)
                    return start, got
            sys.exit("mkexfat: volume full")
        got = []
        c = 2
        while len(got) < n:
            if c >= self.count + 2:
                c = 2
                if all(self.is_used(x) for x in range(2, self.count + 2)):
                    sys.exit("mkexfat: volume full")
            if not self.is_used(c):
                self.mark(c)
                got.append(c)
                c += 2              # leave a hole for someone else
            else:
                c += 1
        for a, b in zip(got, got[1:]):
            self.fat[a] = b
        self.fat[got[-1]] = EOC
        return got[0], got

    def chain_eoc(self, got):
        for a, b in zip(got, got[1:]):
            self.fat[a] = b
        if got:
            self.fat[got[-1]] = EOC

    def cpos(self, c):
        return self.heap_off * SECTOR + (c - 2) * self.cs

    def write_clusters(self, clusters, data, fill=0):
        for i, c in enumerate(clusters):
            chunk = data[i * self.cs:(i + 1) * self.cs]
            p = self.cpos(c)
            self.img[p:p + len(chunk)] = chunk
            if len(chunk) < self.cs:
                self.img[p + len(chunk):p + self.cs] = bytes([fill]) * (self.cs - len(chunk))

    # ---- entries ----
    def file_set(self, name, attr, first, size, valid, nofat, mtime):
        units = utf16(name)
        assert 1 <= len(units) <= 255, name
        parts = (len(units) + 14) // 15
        ts, ms, off = ex_time(mtime, self.quarters)
        f = struct.pack("<BBHHHIIIBBBBB7x", 0x85, 1 + parts, 0, attr, 0, ts, ts, ts,
                        ms, ms, off, off, off)
        flags = 0x01 | (0x02 if nofat else 0)
        if first == 0:
            flags = 0x01
        s = struct.pack("<BBBBHHQIIQ", 0xC0, flags, 0, len(units), name_hash(self.up, units), 0,
                        valid, 0, first, size)
        names = b""
        for k in range(parts):
            chunk = units[k * 15:(k + 1) * 15]
            chunk += [0] * (15 - len(chunk))
            names += struct.pack("<BB15H", 0xC1, 0, *chunk)
        raw = bytearray(f + s + names)
        struct.pack_into("<H", raw, 2, entry_sum(raw))
        return bytes(raw)

    def add_tree(self, host, entries_out, depth=0):
        """Writes the files of host dir; returns the directory's entry bytes."""
        names = sorted(os.listdir(host))
        for name in names:
            p = os.path.join(host, name)
            st = os.lstat(p)
            nofat = not (self.chains and self.nfiles % 2 == 1)
            self.nfiles += 1
            if os.path.isdir(p):
                sub = []
                self.add_tree(p, sub, depth + 1)
                data = b"".join(sub)
                n = max(1, (len(data) + 32 + self.cs - 1) // self.cs)
                first, got = self.alloc(n, nofat)
                if nofat:
                    pass
                self.write_clusters(got, data)
                entries_out.append(self.file_set(name, 0x10, first, n * self.cs, n * self.cs, nofat,
                                                 st.st_mtime))
            elif os.path.isfile(p):
                with open(p, "rb") as f:
                    data = f.read()
                n = (len(data) + self.cs - 1) // self.cs
                first, got = self.alloc(n, nofat)
                valid = len(data)
                fill = 0
                if name in self.vdl:
                    valid = self.vdl[name]
                    assert not any(data[valid:]), f"{name}: the host file must hold zeros past {valid}"
                    data = data[:valid] + b"\xA5" * (len(data) - valid)
                    fill = 0xA5
                self.write_clusters(got, data, fill)
                attr = 0x20 | (0 if st.st_mode & 0o200 else 0x01)
                entries_out.append(self.file_set(name, attr, first, len(data), valid, nofat and n > 0,
                                                 st.st_mtime))

    def build(self, src):
        bitmap_bytes = (self.count + 7) // 8
        bm_n = (bitmap_bytes + self.cs - 1) // self.cs
        _, bm = self.alloc(bm_n, True)
        self.chain_eoc(bm)
        uptab = compress_upcase(self.up)
        up_n = (len(uptab) + self.cs - 1) // self.cs
        _, upc = self.alloc(up_n, True)
        self.chain_eoc(upc)
        self.write_clusters(upc, uptab)
        # The root is always a FAT chain (it has no stream entry to say otherwise).
        files = []
        if src:
            self.add_tree(src, files)
        lab = utf16(self.label)[:11]
        label = struct.pack("<BB11H8x", 0x83, len(lab), *(lab + [0] * (11 - len(lab))))
        bme = struct.pack("<BB18xIQ", 0x81, 0, bm[0], bitmap_bytes)
        upe = struct.pack("<BB2xI12xIQ", 0x82, 0, table_sum(uptab), upc[0], len(uptab))
        root = label + bme + upe + b"".join(files)
        root_n = max(1, (len(root) + 32 + self.cs - 1) // self.cs)
        # through scattered clusters when chains are asked for
        rfirst, rgot = self.alloc(root_n, not self.chains)
        self.chain_eoc(rgot)
        self.write_clusters(rgot, root)
        self.root = rfirst
        # bitmap
        self.write_clusters(bm, bytes(self.used))
        # FAT
        fat = struct.pack(f"<{len(self.fat)}I", *self.fat)
        p = self.fat_off * SECTOR
        self.img[p:p + len(fat)] = fat
        # boot regions
        used = sum(bin(b).count("1") for b in self.used)
        for base in (0, 12):
            region = bytearray(12 * SECTOR)
            bs = bytearray(SECTOR)
            bs[0:3] = b"\xEB\x76\x90"
            bs[3:11] = b"EXFAT   "
            struct.pack_into("<QQIIIIIIHHBBBB", bs, 64, 0, self.total, self.fat_off, self.fat_len,
                             self.heap_off, self.count, self.root, 0x20261216, 0x0100, 0,
                             9, self.spc_shift, 1, 0x80)
            bs[112] = used * 100 // self.count if self.percent else 0xFF
            bs[510:512] = b"\x55\xAA"
            region[0:SECTOR] = bs
            for k in range(1, 9):
                region[k * SECTOR + 510:k * SECTOR + 512] = b"\x55\xAA"
            s = boot_sum(region[:11 * SECTOR])
            region[11 * SECTOR:12 * SECTOR] = struct.pack("<I", s) * (SECTOR // 4)
            self.img[base * SECTOR:(base + 12) * SECTOR] = region
        return used


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("size_mb", type=int)
    ap.add_argument("--from", dest="src")
    ap.add_argument("--label", default="DITTO")
    ap.add_argument("--cluster", type=int, default=4096)
    ap.add_argument("--chains", action="store_true")
    ap.add_argument("--tz", type=int, default=0)
    ap.add_argument("--vdl", action="append", default=[])
    ap.add_argument("--percent", action="store_true", help="fill in PercentInUse (default: 0xFF, unknown)")
    a = ap.parse_args()
    v = Volume(a.size_mb << 20, a.cluster, a.label, a.chains, a.tz)
    v.percent = a.percent
    for x in a.vdl:
        n, b = x.rsplit("=", 1)
        v.vdl[n] = int(b)
    used = v.build(a.src)
    with open(a.image, "wb") as f:
        f.write(v.img)
    print(f"mkexfat: {a.image}: {v.count} clusters of {v.cs} bytes, {v.count - used} free, "
          f"{v.nfiles} files and directories")


if __name__ == "__main__":
    main()
