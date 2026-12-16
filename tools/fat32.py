#!/usr/bin/env python3
"""fat32.py: write a small FAT32 file system image, for the EFI system
partition of a Ditto disk (tools/mkdisk.py --efi).

    from fat32 import make_fat32
    img = make_fat32(64 << 20, {"EFI/BOOT/BOOTX64.EFI": data, ...},
                     label="DITTO", hidden=lba)

The host may have no mkfs.fat or mtools, so this writes the format
itself: 512-byte sectors, one sector per cluster (FAT32 wants at least
65525 clusters, which 32 MiB already has), two FATs, the FSInfo sector
and the backup boot sector at 6, as Microsoft's specification lays out.
Names must already be 8.3 and upper case (BOOTX64.EFI, DITTO.BIN): with
those no long-name entries are needed, and every firmware reads them.
Every timestamp is the same fixed one, so the image is reproducible.

Run as a program it checks itself: it builds an image and reads the
files back through its own small reader.

SPDX-License-Identifier: MIT
"""
import struct
import sys

SECTOR = 512
RESERVED = 32
NFATS = 2
EOC = 0x0FFFFFFF
# 2026-01-01 00:00:00 in FAT's packed form
FAT_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1
FAT_TIME = 0


def short_name(name):
    base, _, ext = name.partition(".")
    if not (1 <= len(base) <= 8 and len(ext) <= 3) or name != name.upper():
        raise ValueError(f"fat32: {name!r} is not an upper-case 8.3 name")
    ok = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-~!#$%&'()@^`{}")
    if not set(base + ext) <= ok:
        raise ValueError(f"fat32: {name!r} has characters 8.3 names cannot hold")
    return (base.ljust(8) + ext.ljust(3)).encode()


def dir_entry(name11, attr, cluster, size):
    return struct.pack("<11sBBBHHHHHHHI", name11, attr, 0, 0, FAT_TIME, FAT_DATE, FAT_DATE,
                       cluster >> 16, FAT_TIME, FAT_DATE, cluster & 0xFFFF, size)


def make_fat32(size, files, label="NO NAME", hidden=0, volume_id=0x44545430):
    total = size // SECTOR
    # FAT size: solve clusters = total - reserved - nfats*fatsz, fatsz = ceil((clusters+2)*4/SECTOR)
    fatsz = 1
    while True:
        clusters = total - RESERVED - NFATS * fatsz
        need = ((clusters + 2) * 4 + SECTOR - 1) // SECTOR
        if need <= fatsz:
            break
        fatsz = need
    if clusters < 65525:
        raise ValueError(f"fat32: {size} bytes is too small for FAT32 ({clusters} clusters)")
    data0 = RESERVED + NFATS * fatsz            # first sector of cluster 2

    fat = [0] * (clusters + 2)
    fat[0] = 0x0FFFFFF8
    fat[1] = EOC
    img = bytearray(size)
    nxt = [2]

    def alloc(nbytes):
        n = max(1, (nbytes + SECTOR - 1) // SECTOR)
        first = nxt[0]
        if first + n > clusters + 2:
            raise ValueError("fat32: the files do not fit")
        for c in range(first, first + n - 1):
            fat[c] = c + 1
        fat[first + n - 1] = EOC
        nxt[0] += n
        return first

    def put(cluster, data):
        off = (data0 + cluster - 2) * SECTOR
        img[off:off + len(data)] = data

    # the tree: {name: bytes | dict}
    tree = {}
    for path, data in files.items():
        parts = path.strip("/").split("/")
        d = tree
        for p in parts[:-1]:
            d = d.setdefault(p, {})
            if not isinstance(d, dict):
                raise ValueError(f"fat32: {p} is both a file and a folder")
        d[parts[-1]] = data

    def write_dir(d, cluster, parent):
        """Write directory d, whose own cluster is `cluster` (2 for root)."""
        entries = []
        if cluster != 2:
            entries.append(dir_entry(b".          ", 0x10, cluster, 0))
            entries.append(dir_entry(b"..         ", 0x10, 0 if parent == 2 else parent, 0))
        else:
            entries.append(dir_entry(label.upper().ljust(11)[:11].encode(), 0x08, 0, 0))
        subdirs = []
        for name in sorted(d):
            v = d[name]
            if isinstance(v, dict):
                # size its cluster run by its entries: 32 bytes each, plus . and ..
                c = alloc((len(v) + 2 + 1) * 32)
                subdirs.append((v, c))
                entries.append(dir_entry(short_name(name), 0x10, c, 0))
            else:
                c = alloc(len(v)) if v else 0
                if v:
                    put(c, v)
                entries.append(dir_entry(short_name(name), 0x20, c, len(v)))
        return entries, subdirs

    def fill(d, cluster, parent, reserved_bytes):
        entries, subdirs = write_dir(d, cluster, parent)
        blob = b"".join(entries)
        if len(blob) + 32 > reserved_bytes:
            raise ValueError("fat32: a folder outgrew its clusters")
        put(cluster, blob)
        for v, c in subdirs:
            fill(v, c, cluster, (len(v) + 3) * 32 // SECTOR * SECTOR + SECTOR)

    root_entries = len(tree) + 2
    root = alloc(root_entries * 32)
    assert root == 2
    fill(tree, 2, 0, ((root_entries * 32 + SECTOR - 1) // SECTOR) * SECTOR)

    used = nxt[0] - 2
    # boot sector
    bs = bytearray(SECTOR)
    bs[0:3] = b"\xEB\x58\x90"
    bs[3:11] = b"DITTO   "
    struct.pack_into("<HBHBHHBHHHII", bs, 11, SECTOR, 1, RESERVED, NFATS, 0, 0, 0xF8, 0, 63, 255,
                     hidden, total)
    struct.pack_into("<IHHIHH", bs, 36, fatsz, 0, 0, 2, 1, 6)
    struct.pack_into("<BBBI11s8s", bs, 64, 0x80, 0, 0x29, volume_id,
                     label.upper().ljust(11)[:11].encode(), b"FAT32   ")
    # no boot code: a BIOS that tries this partition gets a message and a halt
    msg = b"This is Ditto's EFI system partition, not a BIOS boot sector.\r\n"
    code = bytearray(b"\xFA\x31\xC0\x8E\xD8\xBE")          # cli; xor ax,ax; mov ds,ax; mov si,
    code += struct.pack("<H", 0x7C00 + 90 + 24)
    code += b"\xAC\x08\xC0\x74\x06\xB4\x0E\xCD\x10\xEB\xF5\xF4\xEB\xFD"  # print loop, hlt
    code = code.ljust(24, b"\x90")
    bs[90:90 + 24] = code
    bs[90 + 24:90 + 24 + len(msg) + 1] = msg + b"\0"
    bs[510:512] = b"\x55\xAA"
    img[0:SECTOR] = bs
    img[6 * SECTOR:7 * SECTOR] = bs
    # FSInfo
    fsi = bytearray(SECTOR)
    struct.pack_into("<I", fsi, 0, 0x41615252)
    struct.pack_into("<III", fsi, 484, 0x61417272, clusters - used, nxt[0])
    struct.pack_into("<I", fsi, 508, 0xAA550000)
    img[SECTOR:2 * SECTOR] = fsi
    img[7 * SECTOR:8 * SECTOR] = fsi
    # the FATs
    raw = struct.pack(f"<{len(fat)}I", *fat)
    for i in range(NFATS):
        off = (RESERVED + i * fatsz) * SECTOR
        img[off:off + len(raw)] = raw
    return bytes(img)


# ---- a reader, for the self-check and for tests ----

def read_fat32(img):
    """Every file in the image as {path: bytes}."""
    bps, spc, res, nfats = struct.unpack_from("<HBHB", img, 11)
    fatsz, = struct.unpack_from("<I", img, 36)
    rootc, = struct.unpack_from("<I", img, 44)
    data0 = res + nfats * fatsz
    fat_off = res * bps

    def chain(c):
        while 2 <= c < 0x0FFFFFF8:
            yield c
            c, = struct.unpack_from("<I", img, fat_off + 4 * c)
            c &= 0x0FFFFFFF

    def read(c, size=None):
        out = b"".join(img[(data0 + (x - 2) * spc) * bps:(data0 + (x - 1) * spc) * bps] for x in chain(c))
        return out if size is None else out[:size]

    files = {}

    def walk(c, prefix):
        d = read(c)
        for i in range(0, len(d), 32):
            e = d[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5 or e[11] & 0x08 or e[0:1] == b".":
                continue
            name = e[0:8].decode().rstrip()
            ext = e[8:11].decode().rstrip()
            full = prefix + name + ("." + ext if ext else "")
            hi, lo, size = struct.unpack_from("<H", e, 20)[0], struct.unpack_from("<H", e, 26)[0], \
                struct.unpack_from("<I", e, 28)[0]
            cl = hi << 16 | lo
            if e[11] & 0x10:
                walk(cl, full + "/")
            else:
                files[full] = read(cl, size) if cl else b""

    walk(rootc, "")
    return files


if __name__ == "__main__":
    import os
    want = {
        "EFI/BOOT/BOOTX64.EFI": os.urandom(16384),
        "DITTO/DITTO.BIN": os.urandom(700_001),
        "DITTO/INITRD.CPI": os.urandom(3_000_000),
        "DITTO/DITTO.CFG": b"cmdline=quiet\ntimeout=3\n",
        "README.TXT": b"",
    }
    img = make_fat32(40 << 20, want, label="DITTO EFI", hidden=2048)
    got = read_fat32(img)
    bad = [k for k in want if got.get(k) != want[k]]
    if bad or set(got) != set(want):
        print("fat32: self-check FAILED:", bad, sorted(got))
        sys.exit(1)
    print(f"fat32: self-check ok ({len(want)} files in {len(img) >> 20} MiB)")
