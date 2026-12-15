"""dfs.py: a small reader and writer for DittoFS images, written apart from
the C code so that the tests check the format, not only agree with it.

    img = Image(path)
    img.ls("/etc")            -> {name: inode number}
    img.read("/etc/passwd")   -> bytes
    img.inode(n)              -> dict of fields
    img.put_inode(n, fields)  -> rewrites inode n with a fresh checksum

SPDX-License-Identifier: MIT
"""
import struct

BS = 4096
ISZ = 256
NDIRECT, IND, DIND, TIND = 12, 12, 13, 14
PER = BS // 4
JMAGIC = 0x314A4644

_T = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
    _T.append(c)


def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = _T[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


SUPER = struct.Struct("<8sIIQIIQQQQQQQQQQIIIIqqq16s32s32s")
SUPER_FIELDS = ("magic version block_size block_count inode_count free_inodes free_blocks "
                "journal_start journal_blocks ibitmap_start ibitmap_blocks bbitmap_start bbitmap_blocks "
                "itable_start itable_blocks data_start root_ino state orphan_head mount_count "
                "mkfs_time mount_time write_time uuid label creator").split()
INODE = struct.Struct("<IIIIQQqqqqIIIIIIQ15II")
INODE_FIELDS = ("mode nlink uid gid size blocks atime mtime ctime btime atime_ns mtime_ns ctime_ns btime_ns "
                "flags generation rdev").split()


class Image:
    def __init__(self, path):
        self.path = path
        self.f = open(path, "r+b")
        self.sb = self.super()

    def close(self):
        self.f.close()

    def block(self, n):
        self.f.seek(n * BS)
        return bytearray(self.f.read(BS).ljust(BS, b"\0"))

    def write_block(self, n, data):
        assert len(data) == BS
        self.f.seek(n * BS)
        self.f.write(bytes(data))
        self.f.flush()

    def super(self):
        b = self.block(0)
        v = dict(zip(SUPER_FIELDS, SUPER.unpack_from(b, 0)))
        v["crc"] = struct.unpack_from("<I", b, BS - 4)[0]
        v["crc_ok"] = v["crc"] == crc32c(b[:BS - 4])
        return v

    def put_super(self, changes):
        b = self.block(0)
        v = dict(zip(SUPER_FIELDS, SUPER.unpack_from(b, 0)))
        v.update(changes)
        SUPER.pack_into(b, 0, *[v[k] for k in SUPER_FIELDS])
        struct.pack_into("<I", b, BS - 4, crc32c(b[:BS - 4]))
        self.write_block(0, b)
        self.sb = self.super()

    def _islot(self, n):
        blk = self.sb["itable_start"] + (n - 1) // (BS // ISZ)
        return blk, ((n - 1) % (BS // ISZ)) * ISZ

    def inode(self, n):
        blk, off = self._islot(n)
        raw = self.block(blk)[off:off + ISZ]
        vals = INODE.unpack_from(raw, 0)
        d = dict(zip(INODE_FIELDS, vals[:17]))
        d["block"] = list(vals[17:32])
        d["orphan_next"] = vals[32]
        d["crc"] = struct.unpack_from("<I", raw, ISZ - 4)[0]
        d["crc_ok"] = d["crc"] == crc32c(raw[:ISZ - 4], crc32c(struct.pack("<I", n)))
        return d

    def put_inode(self, n, changes, fix_crc=True):
        blk, off = self._islot(n)
        b = self.block(blk)
        d = self.inode(n)
        d.update(changes)
        INODE.pack_into(b, off, *([d[k] for k in INODE_FIELDS] + d["block"] + [d["orphan_next"]]))
        if fix_crc:
            c = crc32c(b[off:off + ISZ - 4], crc32c(struct.pack("<I", n)))
            struct.pack_into("<I", b, off + ISZ - 4, c)
        self.write_block(blk, b)

    def bmap(self, ino, idx):
        bl = ino["block"]
        if idx < NDIRECT:
            return bl[idx]
        idx -= NDIRECT
        if idx < PER:
            level, b = 1, bl[IND]
        elif idx - PER < PER * PER:
            idx -= PER
            level, b = 2, bl[DIND]
        else:
            idx -= PER + PER * PER
            level, b = 3, bl[TIND]
        while level and b:
            level -= 1
            b = struct.unpack_from("<I", self.block(b), 4 * ((idx >> (10 * level)) & (PER - 1)))[0]
        return b

    def data(self, n):
        ino = self.inode(n)
        if (ino["mode"] & 0o170000) == 0o120000 and ino["blocks"] == 0:
            return struct.pack("<15I", *ino["block"])[:ino["size"]]
        out = bytearray()
        for i in range((ino["size"] + BS - 1) // BS):
            b = self.bmap(ino, i)
            out += self.block(b) if b else bytes(BS)
        return bytes(out[:ino["size"]])

    def entries(self, n):
        """(block, offset, ino, rec_len, type, name) for every record."""
        ino = self.inode(n)
        out = []
        for i in range(ino["size"] // BS):
            b = self.bmap(ino, i)
            data = self.block(b)
            off = 0
            while off < BS:
                e_ino, rec, nl, typ = struct.unpack_from("<IHBB", data, off)
                if rec < 8:
                    break
                out.append((b, off, e_ino, rec, typ, data[off + 8:off + 8 + nl].decode("utf-8", "replace")))
                off += rec
        return out

    def ls(self, path="/"):
        n = self.lookup(path)
        return {name: e for (_, _, e, _, _, name) in self.entries(n) if e}

    def lookup(self, path):
        n = self.sb["root_ino"]
        for part in [p for p in path.split("/") if p]:
            n = self.ls_ino(n)[part]
        return n

    def ls_ino(self, n):
        return {name: e for (_, _, e, _, _, name) in self.entries(n) if e}

    def read(self, path):
        return self.data(self.lookup(path))

    def bit(self, which, i):
        start = self.sb["ibitmap_start" if which == "i" else "bbitmap_start"]
        b = self.block(start + i // (BS * 8))
        return (b[(i % (BS * 8)) // 8] >> (i % 8)) & 1

    def set_bit(self, which, i, v):
        start = self.sb["ibitmap_start" if which == "i" else "bbitmap_start"]
        blk = start + i // (BS * 8)
        b = self.block(blk)
        j = (i % (BS * 8)) // 8
        b[j] = (b[j] | (1 << (i % 8))) if v else (b[j] & ~(1 << (i % 8)) & 0xFF)
        self.write_block(blk, b)

    def journal_commit(self, writes):
        """Leave a committed transaction in the journal, as a crash right
        after the commit block would: {home block: 4096 bytes}."""
        js = self.block(self.sb["journal_start"])
        magic, typ, seq = struct.unpack_from("<IIQ", js, 0)
        assert magic == JMAGIC and typ == 1
        homes = list(writes)
        desc = bytearray(BS)
        struct.pack_into("<IIQ", desc, 0, JMAGIC, 2, seq)
        tags = bytearray()
        for i, h in enumerate(homes):
            data = bytearray(writes[h])
            flags = 2 if i == len(homes) - 1 else 0
            tags += struct.pack("<QII", h, flags, crc32c(data))
        struct.pack_into("<I", desc, 16, len(homes))
        struct.pack_into("<I", desc, 20, crc32c(tags))
        desc[24:24 + len(tags)] = tags
        j = self.sb["journal_start"]
        self.write_block(j + 1, desc)
        for i, h in enumerate(homes):
            self.write_block(j + 2 + i, bytearray(writes[h]))
        commit = bytearray(BS)
        struct.pack_into("<IIQQq", commit, 0, JMAGIC, 3, seq, len(homes), 0)
        struct.pack_into("<I", commit, BS - 4, crc32c(commit[:BS - 4]))
        self.write_block(j + 2 + len(homes), commit)
