#!/usr/bin/env python3
"""exfatcheck: checks an exFAT volume, written from Microsoft's exFAT
specification (2019), and copies its files out.

    python3 tools/exfatcheck.py check IMAGE [--allow-dirty]
    python3 tools/exfatcheck.py ls IMAGE
    python3 tools/exfatcheck.py extract IMAGE DIR

It checks the main and backup boot regions (checksums, signatures, sizes),
the allocation bitmap and up-case table entries and their checksums, and
then every directory: entry set checksums, name entries and name hashes,
duplicate names (compared through the volume's up-case table), sizes,
valid data lengths, and every file's clusters, contiguous or chained.
Every cluster in use must be marked in the bitmap, and every marked
cluster must be in use (lost clusters); no cluster may belong to two
files.  The VolumeDirty flag must be clear unless --allow-dirty is given.

extract honours the valid data length: bytes past it come out as zeros.
"""
import os
import struct
import sys

EOC = 0xFFFFFFFF


def csum16(data):
    c = 0
    for i, b in enumerate(data):
        if i in (2, 3):
            continue
        c = (((c & 1) << 15) | (c >> 1)) + b & 0xFFFF
    return c


def csum32(data, skip=()):
    c = 0
    for i, b in enumerate(data):
        if i in skip:
            continue
        c = ((((c & 1) << 31) | (c >> 1)) + b) & 0xFFFFFFFF
    return c


class Bad(Exception):
    pass


class Volume:
    def __init__(self, path):
        self.f = open(path, "rb")
        self.data = self.f.read()
        bs = self.data[:512]
        if bs[3:11] != b"EXFAT   ":
            raise Bad("no exFAT boot sector")
        (self.part_off, self.vol_len, self.fat_off, self.fat_len, self.heap_off, self.count,
         self.root, self.serial, self.rev, self.flags, self.sshift, self.cshift, self.nfats,
         self.drive, self.percent) = struct.unpack_from("<QQIIIIIIHHBBBBB", bs, 64)
        self.ss = 1 << self.sshift
        self.cs = 1 << (self.sshift + self.cshift)
        fat_base = self.fat_off * self.ss
        if self.nfats == 2 and self.flags & 1:
            fat_base += self.fat_len * self.ss
        self.fat_base = fat_base

    def fat(self, c):
        return struct.unpack_from("<I", self.data, self.fat_base + c * 4)[0]

    def cpos(self, c):
        return self.heap_off * self.ss + (c - 2) * self.cs

    def valid(self, c):
        return 2 <= c < self.count + 2


class Checker:
    def __init__(self, v, allow_dirty=False):
        self.v = v
        self.problems = []
        self.owner = {}
        self.files = []          # (path, attr, size, valid, first, nofat, clusters)
        self.allow_dirty = allow_dirty
        self.up = list(range(65536))

    def bad(self, msg):
        self.problems.append(msg)

    def own(self, clusters, who):
        for c in clusters:
            if c in self.owner:
                self.bad(f"cluster {c} belongs to both {self.owner[c]} and {who}")
            else:
                self.owner[c] = who

    def chain(self, first, n, who):
        """The n clusters of a chained file (n None: until the end mark)."""
        v = self.v
        out = []
        c = first
        while True:
            if not v.valid(c):
                self.bad(f"{who}: chain leaves the volume at {c} (after {len(out)} clusters)")
                return out
            if c in out:
                self.bad(f"{who}: chain has a loop at cluster {c}")
                return out
            out.append(c)
            nxt = v.fat(c)
            if n is not None and len(out) == n:
                if nxt != EOC:
                    self.bad(f"{who}: chain is longer than the size says ({n} clusters)")
                return out
            if nxt == EOC:
                if n is not None:
                    self.bad(f"{who}: chain ends after {len(out)} clusters, the size needs {n}")
                return out
            if nxt == 0xFFFFFFF7:
                self.bad(f"{who}: chain runs into a bad cluster after {c}")
                return out
            c = nxt

    def read(self, clusters, length):
        v = self.v
        out = bytearray()
        for c in clusters:
            p = v.cpos(c)
            out += v.data[p:p + v.cs]
        return bytes(out[:length])

    def boot(self):
        v = self.v
        for base, what in ((0, "main"), (12, "backup")):
            region = v.data[base * v.ss:(base + 12) * v.ss]
            s = csum32(region[:11 * v.ss], (106, 107, 112))
            sums = struct.unpack_from(f"<{v.ss // 4}I", region, 11 * v.ss)
            if any(x != s for x in sums):
                self.bad(f"{what} boot region: checksum is wrong")
            if region[510:512] != b"\x55\xAA":
                self.bad(f"{what} boot sector: no 55 AA signature")
            for k in range(1, 9):
                if region[k * v.ss + v.ss - 2:k * v.ss + v.ss] != b"\x55\xAA":
                    self.bad(f"{what} extended boot sector {k}: no signature")
        main = v.data[:512]
        backup = v.data[12 * v.ss:12 * v.ss + 512]
        if any(main[i] != backup[i] for i in range(512) if i not in (106, 107, 112)):
            self.bad("the main and backup boot sectors differ")
        if any(main[11:64]):
            self.bad("MustBeZero bytes are not zero")
        if v.nfats not in (1, 2):
            self.bad(f"NumberOfFats is {v.nfats}")
        if v.heap_off * v.ss + v.count * v.cs > len(v.data) or v.vol_len * v.ss > len(v.data):
            self.bad("the volume is larger than the image")
        if v.fat_len * v.ss < (v.count + 2) * 4:
            self.bad("the FAT is too short for the cluster count")
        if v.fat(0) != 0xFFFFFFF8 or v.fat(1) != 0xFFFFFFFF:
            self.bad(f"FAT entries 0 and 1 are {v.fat(0):08x} {v.fat(1):08x}")
        if v.flags & 2 and not self.allow_dirty:
            self.bad("VolumeDirty is set (not cleanly unmounted)")

    def entries(self, clusters, length):
        raw = self.read(clusters, length)
        return [raw[i:i + 32] for i in range(0, len(raw) - 31, 32)]

    def walk(self, ents, path, root):
        names = {}
        i = 0
        out = []
        while i < len(ents):
            e = ents[i]
            t = e[0]
            if t == 0:
                for j in range(i + 1, len(ents)):
                    if ents[j][0] != 0:
                        self.bad(f"{path or '/'}: entry {j} is used after the end-of-directory mark")
                        break
                break
            if not t & 0x80:
                i += 1
                continue
            if t in (0x81, 0x82, 0x83):
                if not root:
                    self.bad(f"{path}: a root-only entry 0x{t:02x} in a subdirectory")
                out.append(("special", t, e))
                i += 1
                continue
            if t == 0xA0 or 0xA1 <= t <= 0xBF:
                i += 1 + e[1]
                continue
            if t & 0x40:
                self.bad(f"{path or '/'}: stray secondary entry 0x{t:02x} at {i}")
                i += 1
                continue
            if t != 0x85:
                self.bad(f"{path or '/'}: unknown critical entry 0x{t:02x} at {i}")
                i += 1
                continue
            n = e[1] + 1
            if n < 3 or n > 19 or i + n > len(ents):
                self.bad(f"{path or '/'}: entry set at {i} has a bad secondary count {e[1]}")
                i += 1
                continue
            raw = b"".join(ents[i:i + n])
            if csum16(raw) != struct.unpack_from("<H", e, 2)[0]:
                self.bad(f"{path or '/'}: entry set at {i} has a wrong checksum")
            (attr,) = struct.unpack_from("<H", e, 4)
            s = ents[i + 1]
            if s[0] != 0xC0:
                self.bad(f"{path or '/'}: entry set at {i} has no stream extension")
                i += n
                continue
            flags, nlen, nhash = s[1], s[3], struct.unpack_from("<H", s, 4)[0]
            valid, first, size = struct.unpack_from("<Q", s, 8)[0], struct.unpack_from("<I", s, 20)[0], \
                struct.unpack_from("<Q", s, 24)[0]
            parts = (nlen + 14) // 15
            if nlen < 1 or parts > n - 2:
                self.bad(f"{path or '/'}: entry set at {i}: name length {nlen} does not fit")
                i += n
                continue
            units = []
            for k in range(parts):
                ne = ents[i + 2 + k]
                if ne[0] != 0xC1:
                    self.bad(f"{path or '/'}: entry set at {i}: name entry {k} has type 0x{ne[0]:02x}")
                units += struct.unpack_from("<15H", ne, 2)
            units = list(units[:nlen])
            for k in range(2 + parts, n):
                if ents[i + k][0] & 0xC0 != 0xC0:
                    self.bad(f"{path or '/'}: entry set at {i}: entry {k} is not a secondary entry")
            name = struct.pack(f"<{nlen}H", *units).decode("utf-16-le", "replace")
            if any(c in name for c in '"*/:<>?\\|') or any(ord(c) < 0x20 for c in name):
                self.bad(f"{path}/{name}: name has a forbidden character")
            h = 0
            for u in units:
                c = self.up[u]
                for b in (c & 0xFF, c >> 8):
                    h = (((h & 1) << 15) | (h >> 1)) + b & 0xFFFF
            if h != nhash:
                self.bad(f"{path}/{name}: name hash {nhash:04x}, should be {h:04x}")
            key = tuple(self.up[u] for u in units)
            if key in names:
                self.bad(f"{path}/{name}: same name (ignoring case) as {names[key]}")
            names[key] = name
            out.append(("file", name, attr, flags, valid, first, size))
            i += n
        return out

    def clusters_of(self, who, flags, first, size):
        v = self.v
        n = (size + v.cs - 1) // v.cs
        if first == 0:
            if size:
                self.bad(f"{who}: size {size} but no first cluster")
            return []
        if not flags & 1:
            self.bad(f"{who}: has clusters but AllocationPossible is clear")
        if flags & 2:
            if n == 0:
                n = 1
            if not (v.valid(first) and v.valid(first + n - 1)):
                self.bad(f"{who}: contiguous clusters {first}..{first + n - 1} leave the volume")
                return []
            return list(range(first, first + n))
        if n == 0:
            self.bad(f"{who}: size 0 but a first cluster {first}")
            n = None
        return self.chain(first, n, who)

    def tree(self, clusters, length, path, depth=0):
        if depth > 64:
            self.bad(f"{path}: directories nested too deep (a loop?)")
            return
        items = self.walk(self.entries(clusters, length), path, depth == 0)
        for it in items:
            if it[0] == "special":
                self.special(it[1], it[2])
                continue
            _, name, attr, flags, valid, first, size = it
            p = f"{path}/{name}"
            cl = self.clusters_of(p, flags, first, size)
            self.own(cl, p)
            if valid > size:
                self.bad(f"{p}: valid data length {valid} is past the size {size}")
            self.files.append((p, attr, size, valid, first, bool(flags & 2), cl))
            if attr & 0x10:
                if size % self.v.cs or size == 0:
                    self.bad(f"{p}: directory size {size} is not a whole number of clusters")
                if valid != size:
                    self.bad(f"{p}: directory valid length {valid} differs from its size {size}")
                self.tree(cl, size, p, depth + 1)

    def special(self, t, e):
        pass

    def run(self):
        v = self.v
        self.boot()
        if not v.valid(v.root):
            self.bad("the root cluster is out of range")
            return
        root = self.chain(v.root, None, "/")
        self.own(root, "/")
        rents = self.entries(root, len(root) * v.cs)
        # bitmap and up-case table first: names need the table
        bitmap = up = None
        for e in rents:
            if e[0] == 0x81 and (e[1] & 1) == (v.flags & 1 if v.nfats == 2 else 0) and bitmap is None:
                first, length = struct.unpack_from("<IQ", e, 20)
                if length < (v.count + 7) // 8:
                    self.bad(f"the allocation bitmap holds {length} bytes, {(v.count + 7) // 8} needed")
                cl = self.chain(first, (length + v.cs - 1) // v.cs, "allocation bitmap")
                self.own(cl, "allocation bitmap")
                bitmap = self.read(cl, length)
            elif e[0] == 0x82 and up is None:
                (want,) = struct.unpack_from("<I", e, 4)
                first, length = struct.unpack_from("<IQ", e, 20)
                cl = self.chain(first, (length + v.cs - 1) // v.cs, "up-case table")
                self.own(cl, "up-case table")
                up = self.read(cl, length)
                if csum32(up) != want:
                    self.bad("the up-case table's checksum is wrong")
                t = list(range(65536))
                at, k = 0, 0
                vals = struct.unpack(f"<{len(up) // 2}H", up[:len(up) // 2 * 2])
                while k < len(vals) and at < 65536:
                    if vals[k] == 0xFFFF and k + 1 < len(vals):
                        at += vals[k + 1]
                        k += 2
                    else:
                        t[at] = vals[k]
                        at += 1
                        k += 1
                self.up = t
            elif e[0] == 0x83:
                n = e[1]
                if n > 11:
                    self.bad(f"the volume label says {n} characters (at most 11)")
                self.label = struct.pack("<11H", *struct.unpack_from("<11H", e, 2))[:2 * min(n, 11)] \
                    .decode("utf-16-le", "replace")
        if bitmap is None:
            self.bad("no allocation bitmap")
        if up is None:
            self.bad("no up-case table")
        self.tree(root, len(root) * v.cs, "")
        if bitmap is None:
            return
        marked = set()
        for c in range(2, v.count + 2):
            if bitmap[(c - 2) // 8] >> ((c - 2) % 8) & 1:
                marked.add(c)
        for c, who in sorted(self.owner.items()):
            if c not in marked:
                self.bad(f"cluster {c} of {who} is not marked in use in the bitmap")
        lost = sorted(marked - set(self.owner))
        if lost:
            self.bad(f"{len(lost)} lost clusters (marked in use, owned by nothing), e.g. {lost[:8]}")
        self.free = v.count - len(marked)
        if v.percent != 0xFF and v.percent != len(marked) * 100 // v.count and not v.flags & 2:
            self.bad(f"PercentInUse is {v.percent}, the bitmap says {len(marked) * 100 // v.count}")

    def extract(self, out):
        for p, attr, size, valid, first, nofat, cl in self.files:
            dst = os.path.join(out, p.lstrip("/"))
            if attr & 0x10:
                os.makedirs(dst, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                data = self.read(cl, valid) + bytes(size - valid)
                with open(dst, "wb") as f:
                    f.write(data)


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("check", "ls", "extract"):
        print(__doc__)
        return 2
    cmd, img = sys.argv[1], sys.argv[2]
    try:
        v = Volume(img)
    except Bad as e:
        print(f"exfatcheck: {img}: {e}")
        return 1
    ck = Checker(v, "--allow-dirty" in sys.argv)
    ck.run()
    if cmd == "ls":
        for p, attr, size, valid, first, nofat, cl in ck.files:
            kind = "d" if attr & 0x10 else "-"
            print(f"{kind} {size:10d} {'contig' if nofat else 'chain ':6s} {p}")
    elif cmd == "extract":
        ck.extract(sys.argv[3])
    print(f"exfatcheck: {v.count} clusters of {v.cs} bytes, {getattr(ck, 'free', '?')} free, "
          f"{len(ck.files)} files and directories")
    if ck.problems:
        for p in ck.problems[:60]:
            print("  " + p)
        if len(ck.problems) > 60:
            print(f"  ... and {len(ck.problems) - 60} more")
        return 1
    print("exfatcheck: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
