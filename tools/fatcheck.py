#!/usr/bin/env python3
"""fatcheck: an independent FAT12/16/32 checker and reader, written from the
Microsoft FAT specification (fatgen103) and not from Ditto's driver.

    python3 tools/fatcheck.py check IMAGE            # fsck-style checks
    python3 tools/fatcheck.py ls IMAGE               # list every path
    python3 tools/fatcheck.py extract IMAGE DIR      # copy the tree out

IMAGE may be a bare volume or a disk with an MBR; the first FAT partition
is used. check exits 0 when the volume is consistent and prints one line
per problem otherwise:

  - the boot sector's fields and the FAT type, decided by cluster count;
  - every FAT copy is identical;
  - every chain ends in end-of-chain, has no loops, no free or bad links;
  - no cluster belongs to two chains (cross-link) and no allocated
    cluster is unreachable (lost);
  - each file's chain holds exactly ceil(size / cluster) clusters, and
    a directory's chain is not empty;
  - "." and ".." in every subdirectory point at the right clusters;
  - long-name entries are in order and their checksum matches the short
    name; no two names in a directory collide, ignoring case;
  - on FAT32, the FSInfo free count, when set, matches the real count;
  - FAT[1]'s clean bit is set (the volume was unmounted).
"""
import os
import struct
import sys

ATTR_RO, ATTR_HIDDEN, ATTR_SYS, ATTR_VOL, ATTR_DIR, ATTR_ARCH = 1, 2, 4, 8, 16, 32
ATTR_LFN = 0x0F


class Volume:
    def __init__(self, path):
        self.f = open(path, "rb")
        self.base = 0
        b = self.sector(0)
        if not self.looks_like_bpb(b) and b[510:512] == b"\x55\xaa":
            for i in range(4):
                e = b[446 + 16 * i: 462 + 16 * i]
                if e[4] in (0x01, 0x04, 0x06, 0x0B, 0x0C, 0x0E, 0xEF):
                    self.base = struct.unpack_from("<I", e, 8)[0] * 512
                    break
            b = self.sector(0)
        if not self.looks_like_bpb(b):
            raise SystemExit("fatcheck: no FAT boot sector found")
        (self.bps, self.spc, self.reserved, self.nfats, self.root_entries,
         tot16, self.media, fsz16, _, _, _, tot32) = struct.unpack_from(
            "<HBHBHHBHHHII", b, 11)
        self.total = tot16 or tot32
        self.fat_size = fsz16 or struct.unpack_from("<I", b, 36)[0]
        self.root_sectors = (self.root_entries * 32 + self.bps - 1) // self.bps
        self.data_sector = (self.reserved + self.nfats * self.fat_size +
                            self.root_sectors)
        self.clusters = (self.total - self.data_sector) // self.spc
        if self.clusters < 4085:
            self.bits = 12
        elif self.clusters < 65525:
            self.bits = 16
        else:
            self.bits = 32
        self.csize = self.bps * self.spc
        self.root_cluster = (struct.unpack_from("<I", b, 44)[0]
                             if self.bits == 32 else 0)
        self.fsinfo = struct.unpack_from("<H", b, 48)[0] if self.bits == 32 else 0
        self.boot = b
        self.f.seek(self.base + self.reserved * self.bps)
        self.fats = [self.f.read(self.fat_size * self.bps)
                     for _ in range(self.nfats)]

    def looks_like_bpb(self, b):
        bps, spc = struct.unpack_from("<HB", b, 11)
        return (bps in (512, 1024, 2048, 4096) and spc and
                spc & (spc - 1) == 0 and b[21] in (0xF0,) + tuple(range(0xF8, 0x100)))

    def sector(self, n, count=1):
        self.f.seek(self.base + n * 512)
        return self.f.read(512 * count)

    def read(self, off, n):
        self.f.seek(self.base + off)
        return self.f.read(n)

    def entry(self, n, fat=0):
        t = self.fats[fat]
        if self.bits == 12:
            v = struct.unpack_from("<H", t, n * 3 // 2)[0]
            return v >> 4 if n & 1 else v & 0xFFF
        if self.bits == 16:
            return struct.unpack_from("<H", t, n * 2)[0]
        return struct.unpack_from("<I", t, n * 4)[0] & 0x0FFFFFFF

    def is_eoc(self, v):
        return v >= {12: 0xFF8, 16: 0xFFF8, 32: 0x0FFFFFF8}[self.bits]

    def bad(self):
        return {12: 0xFF7, 16: 0xFFF7, 32: 0x0FFFFFF7}[self.bits]

    def cluster(self, c):
        return self.read((self.data_sector + (c - 2) * self.spc) * self.bps,
                         self.csize)


def lfn_checksum(short):
    s = 0
    for ch in short:
        s = (((s & 1) << 7) + (s >> 1) + ch) & 0xFF
    return s


def short_name(raw, lcase):
    base = raw[:8].rstrip(b" ")
    ext = raw[8:11].rstrip(b" ")
    if base[:1] == b"\x05":
        base = b"\xe5" + base[1:]
    b = base.decode("cp437")
    e = ext.decode("cp437")
    if lcase & 0x08:
        b = b.lower()
    if lcase & 0x10:
        e = e.lower()
    return b + ("." + e if e else "")


class Checker:
    def __init__(self, vol):
        self.v = vol
        self.problems = []
        self.owner = {}          # cluster -> path
        self.files = []          # (path, attr, size, first cluster)

    def problem(self, msg):
        self.problems.append(msg)

    def chain(self, first, path):
        v = self.v
        out = []
        c = first
        seen = set()
        while True:
            if c < 2 or c >= v.clusters + 2:
                self.problem(f"{path}: chain points outside the volume ({c:#x})")
                break
            if c in seen:
                self.problem(f"{path}: chain loops at cluster {c}")
                break
            seen.add(c)
            if c in self.owner:
                self.problem(f"{path}: cluster {c} is also used by {self.owner[c]}")
            else:
                self.owner[c] = path
            out.append(c)
            n = v.entry(c)
            if v.is_eoc(n):
                break
            if n == 0:
                self.problem(f"{path}: chain runs into a free cluster after {c}")
                break
            if n == v.bad():
                self.problem(f"{path}: chain runs into a bad cluster after {c}")
                break
            c = n
        return out

    def dir_entries(self, first, path):
        v = self.v
        if first == 0:
            data = v.read((v.reserved + v.nfats * v.fat_size) * v.bps,
                          v.root_entries * 32)
        else:
            data = b"".join(v.cluster(c) for c in self.chain(first, path))
        for i in range(0, len(data), 32):
            yield data[i:i + 32]

    def walk(self, first, path, parent_cluster, depth=0):
        if depth > 64:
            self.problem(f"{path}: directories nested too deep (a loop?)")
            return
        v = self.v
        names = {}
        lfn = []
        lfn_sum = None
        expect_seq = None
        index = 0
        for raw in self.dir_entries(first, path or "/"):
            index += 1
            if raw[0] == 0:
                break
            if raw[0] == 0xE5:
                lfn = []
                continue
            attr = raw[11]
            if attr & 0x3F == ATTR_LFN:
                seq = raw[0]
                if seq & 0x40:
                    lfn = []
                    expect_seq = seq & 0x1F
                    lfn_sum = raw[13]
                elif expect_seq is None or seq != expect_seq or raw[13] != lfn_sum:
                    self.problem(f"{path or '/'}: long name entry out of order")
                    lfn = []
                    expect_seq = None
                    continue
                chars = raw[1:11] + raw[14:26] + raw[28:32]
                lfn.insert(0, chars)
                expect_seq = (seq & 0x1F) - 1
                continue
            if attr & ATTR_VOL:
                lfn = []
                continue
            short = raw[:11]
            name = short_name(short, raw[12])
            if lfn:
                if expect_seq != 0:
                    self.problem(f"{path or '/'}/{name}: long name is missing parts")
                elif lfn_checksum(short) != lfn_sum:
                    self.problem(f"{path or '/'}/{name}: long name checksum does not match")
                else:
                    u = b"".join(lfn).decode("utf-16-le", "surrogatepass")
                    u = u.split("\x00")[0]
                    name = u.encode("utf-16", "surrogatepass").decode("utf-16")
            lfn = []
            expect_seq = None
            hi = struct.unpack_from("<H", raw, 20)[0] if v.bits == 32 else 0
            first_c = (hi << 16) | struct.unpack_from("<H", raw, 26)[0]
            size = struct.unpack_from("<I", raw, 28)[0]
            if name in (".", ".."):
                if not path:
                    self.problem(f"/: root directory holds a '{name}' entry")
                    continue
                want = first if name == "." else parent_cluster
                if name == ".." and want == v.root_cluster and v.bits == 32:
                    want = 0
                if first_c != want:
                    self.problem(f"{path}/{name}: points at cluster {first_c}, not {want}")
                continue
            key = name.lower()
            if key in names:
                self.problem(f"{path or '/'}: two entries named {name!r} (ignoring case)")
            names[key] = 1
            full = f"{path}/{name}"
            if attr & ATTR_DIR:
                if first_c == 0:
                    self.problem(f"{full}: directory with no clusters")
                    continue
                self.files.append((full, attr, 0, first_c))
                self.walk(first_c, full, first if path else
                          (v.root_cluster if v.bits == 32 else 0), depth + 1)
            else:
                self.files.append((full, attr, size, first_c))
                if size == 0:
                    if first_c:
                        self.problem(f"{full}: empty file owns cluster {first_c}")
                    continue
                if first_c == 0:
                    self.problem(f"{full}: {size} bytes but no clusters")
                    continue
                got = len(self.chain(first_c, full))
                want = (size + v.csize - 1) // v.csize
                if got != want:
                    self.problem(f"{full}: {size} bytes need {want} clusters, chain has {got}")

    def run(self):
        v = self.v
        for i in range(1, v.nfats):
            if v.fats[i] != v.fats[0]:
                self.problem(f"FAT copy {i + 1} differs from FAT 1")
        if v.bits == 32:
            self.walk(v.root_cluster, "", v.root_cluster)
        else:
            self.walk(0, "", 0)
        used = 0
        for c in range(2, v.clusters + 2):
            e = v.entry(c)
            if e != 0 and e != v.bad():
                used += 1
                if c not in self.owner:
                    self.problem(f"cluster {c} is allocated but belongs to no file (lost)")
        free = v.clusters - used - sum(1 for c in range(2, v.clusters + 2)
                                       if v.entry(c) == v.bad())
        self.free = free
        if v.bits == 32 and v.fsinfo:
            fi = v.sector(v.fsinfo)
            if (struct.unpack_from("<I", fi, 0)[0] == 0x41615252 and
                    struct.unpack_from("<I", fi, 484)[0] == 0x61417272):
                n = struct.unpack_from("<I", fi, 488)[0]
                if n != 0xFFFFFFFF and n != free:
                    self.problem(f"FSInfo says {n} free clusters, the FAT has {free}")
            else:
                self.problem("FSInfo sector has bad signatures")
        clean = {16: 0x8000, 32: 0x08000000}.get(v.bits)
        if clean is not None:
            e1 = (struct.unpack_from("<H", v.fats[0], 2)[0] if v.bits == 16
                  else struct.unpack_from("<I", v.fats[0], 4)[0])
            if not e1 & clean:
                self.problem("the volume is marked as not cleanly unmounted")
        return self.problems


def read_file(v, first, size):
    out = bytearray()
    c = first
    while size > 0 and 2 <= c < v.clusters + 2:
        out += v.cluster(c)[:size]
        size -= v.csize
        c = v.entry(c)
    return bytes(out)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    cmd, img = sys.argv[1], sys.argv[2]
    v = Volume(img)
    ck = Checker(v)
    problems = ck.run()
    if cmd == "check":
        print(f"fatcheck: FAT{v.bits}, {v.clusters} clusters of {v.csize} bytes, "
              f"{ck.free} free, {len(ck.files)} files and directories")
        for p in problems:
            print("fatcheck:", p)
        print("fatcheck:", "clean" if not problems else f"{len(problems)} problems")
        return 1 if problems else 0
    if cmd == "ls":
        for path, attr, size, _ in ck.files:
            print(("d " if attr & ATTR_DIR else "- ") + f"{size:10d} {path}")
        return 0
    if cmd == "extract":
        dest = sys.argv[3]
        for path, attr, size, first in ck.files:
            p = os.path.join(dest, path.lstrip("/"))
            if attr & ATTR_DIR:
                os.makedirs(p, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "wb") as f:
                    f.write(read_file(v, first, size))
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
