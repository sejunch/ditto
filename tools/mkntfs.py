#!/usr/bin/env python3
"""mkntfs.py: make an NTFS volume from a host directory, for testing.

    mkntfs.py IMAGE SIZE_MB --from DIR [options]

No NTFS tools exist on the build host (no ntfs-3g, no mkntfs, no Linux
kernel), so this writes NTFS 3.1 from the published descriptions of the
format (the Linux-NTFS project's documentation, as ntfs-3g and Linux's
ntfs3 read it), independently of Ditto's driver.  It makes what a
reading driver meets on a Windows disk:

  * the boot sector and its backup in the volume's last sector;
  * the MFT with the 16 system files, $MFTMirr, $Bitmap, $UpCase,
    $Volume (label, version, dirty flag), $AttrDef, $Boot, $BadClus,
    $Secure and $Extend, with update sequence (fixup) arrays;
  * small files kept inside their MFT records (resident), the rest in
    clusters described by run lists;
  * directories as B-trees ordered by $UpCase: resident roots, INDX
    blocks, several levels (--node-entries forces small nodes), and the
    root directory's own "." entry and system file entries;
  * long and short (8.3) names (--dos), or POSIX names;
  * hard links (host files with several links), symbolic links (host
    symlinks) and junctions (--junction NAME=C:\\PATH) as reparse points;
  * fragmented files (--frag GLOB, scattered runs), a fragmented MFT
    (--frag-mft), sparse files (--sparse GLOB), LZNT1-compressed files
    (--compress GLOB), EFS-flagged files (--encrypt GLOB, data left
    plain), and attribute lists with extension records when a file's
    runs don't fit one record (--attrlist GLOB, or by itself).

What it does not make: a valid $LogFile (it is zeroed; Windows would
reset it), security descriptors ($Secure is empty), object ids, quotas,
or alternate data streams.  Nothing here is checked by Windows.
"""
import argparse
import fnmatch
import os
import random
import struct
import sys

SECTOR = 512
REC = 1024
IDX = 4096
NT_EPOCH = 11644473600

# attribute types
SI, ALIST, FN, OBJID, SECDESC, VOLNAME, VOLINFO, DATA, IROOT, IALLOC, BITMAP, REPARSE = (
    0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0)
END = 0xFFFFFFFF

# file attribute flags
FA_READONLY, FA_HIDDEN, FA_SYSTEM, FA_ARCHIVE = 0x1, 0x2, 0x4, 0x20
FA_SPARSE, FA_REPARSE, FA_COMPRESSED, FA_ENCRYPTED = 0x200, 0x400, 0x800, 0x4000
FA_DIR = 0x10000000           # in $FILE_NAME: the record has a $I30 index

# attribute header flags
AF_COMPRESSED, AF_ENCRYPTED, AF_SPARSE = 0x0001, 0x4000, 0x8000

TAG_SYMLINK = 0xA000000C
TAG_MOUNT = 0xA0000003
TAG_LX = 0xA000001D

NS_POSIX, NS_WIN32, NS_DOS, NS_BOTH = 0, 1, 2, 3


def a8(n):
    return (n + 7) & ~7


def nt_time(t):
    return int(round((t + NT_EPOCH) * 10_000_000))


def u16name(s):
    return s.encode("utf-16-le")


def make_upcase():
    t = list(range(65536))
    for c in range(65536):
        if 0xD800 <= c < 0xE000:
            continue
        u = chr(c).upper()
        if len(u) == 1 and ord(u) < 65536:
            t[c] = ord(u)
    return t


UPCASE = make_upcase()


def collate_key(name):
    units = struct.unpack(f"<{len(name.encode('utf-16-le')) // 2}H", name.encode("utf-16-le"))
    return [UPCASE[u] for u in units], list(units)


# ---- runs ----

def encode_runs(runs):
    """runs: [(lcn or None, length)] -> mapping pairs bytes."""
    out = bytearray()
    prev = 0
    for lcn, n in runs:
        lb = (n.bit_length() + 7) // 8 or 1
        if lcn is None:
            out.append(lb)
            out += n.to_bytes(lb, "little")
            continue
        d = lcn - prev
        ob = 1
        while not (-(1 << (8 * ob - 1)) <= d < (1 << (8 * ob - 1))):
            ob += 1
        out.append(ob << 4 | lb)
        out += n.to_bytes(lb, "little")
        out += d.to_bytes(ob, "little", signed=True)
        prev = lcn
    out.append(0)
    return bytes(out)


def merge_runs(runs):
    out = []
    for lcn, n in runs:
        if out:
            pl, pn = out[-1]
            if (pl is None and lcn is None) or (pl is not None and lcn is not None and pl + pn == lcn):
                out[-1] = (pl, pn + n)
                continue
        out.append((lcn, n))
    return out


# ---- LZNT1 ----

def lznt1_chunk(data):
    """Compress at most 4096 bytes; return the token stream, or None if it
    would not be smaller."""
    out = bytearray()
    n = len(data)
    p = 0
    heads = {}
    while p < n:
        flag_pos = len(out)
        out.append(0)
        flags = 0
        for bit in range(8):
            if p >= n:
                break
            lg = 0
            i = p - 1
            while i >= 0x10:
                lg += 1
                i >>= 1
            maxback = min(p, 1 << (4 + lg))
            maxlen = min((0xFFF >> lg) + 3, n - p)
            best_len, best_back = 0, 0
            if maxlen >= 3:
                key = data[p:p + 3]
                for q in reversed(heads.get(key, [])[-48:]):
                    back = p - q
                    if back > maxback:
                        break
                    ln = 3
                    while ln < maxlen and data[q + ln] == data[p + ln]:
                        ln += 1
                    if ln > best_len:
                        best_len, best_back = ln, back
                        if ln == maxlen:
                            break
            if best_len >= 3:
                pt = (best_back - 1) << (12 - lg) | (best_len - 3)
                out += struct.pack("<H", pt)
                flags |= 1 << bit
                step = best_len
            else:
                out.append(data[p])
                step = 1
            for k in range(p, min(p + step, n - 2)):
                heads.setdefault(data[k:k + 3], []).append(k)
            p += step
        out[flag_pos] = flags
        if len(out) >= 4096:
            return None
    return bytes(out)


def lznt1_compress(unit):
    """A compression unit -> its compressed bytes (chunks with headers)."""
    out = bytearray()
    for off in range(0, len(unit), 4096):
        chunk = unit[off:off + 4096]
        toks = lznt1_chunk(chunk)
        if toks is None:
            chunk = chunk.ljust(4096, b"\0")
            out += struct.pack("<H", 0x3000 | (len(chunk) + 2 - 3)) + chunk
        else:
            out += struct.pack("<H", 0xB000 | (len(toks) + 2 - 3)) + toks
    return bytes(out)


def lznt1_decompress(comp, size):
    """Reference decoder, to check the encoder."""
    out = bytearray()
    p = 0
    while p + 2 <= len(comp) and len(out) < size:
        h = struct.unpack_from("<H", comp, p)[0]
        if h == 0:
            break
        end = p + (h & 0xFFF) + 3
        p += 2
        start = len(out)
        if not h & 0x8000:
            out += comp[p:end]
            p = end
            continue
        while p < end:
            flags = comp[p]
            p += 1
            for bit in range(8):
                if p >= end:
                    break
                if not flags >> bit & 1:
                    out.append(comp[p])
                    p += 1
                    continue
                pt = struct.unpack_from("<H", comp, p)[0]
                p += 2
                pos = len(out) - start
                lg = 0
                i = pos - 1
                while i >= 0x10:
                    lg += 1
                    i >>= 1
                back = (pt >> (12 - lg)) + 1
                ln = (pt & (0xFFF >> lg)) + 3
                for _ in range(ln):
                    out.append(out[-back])
        out += bytes(-(len(out) - start) % 4096) if len(out) - start < 4096 else b""
    return bytes(out[:size]).ljust(size, b"\0")


# ---- records ----

class Attr:
    def __init__(self, type_, name="", resident=True, value=b"", runs=None, start_vcn=0,
                 last_vcn=-1, alloc=0, size=0, init=0, flags=0, cu=0, comp_size=None,
                 indexed=False):
        self.type, self.name, self.resident = type_, name, resident
        self.value, self.runs, self.start_vcn, self.last_vcn = value, runs, start_vcn, last_vcn
        self.alloc, self.size, self.init, self.flags, self.cu = alloc, size, init, flags, cu
        self.comp_size, self.indexed = comp_size, indexed
        self.id = 0

    def encode(self):
        name = u16name(self.name)
        if self.resident:
            name_off = 24
            val_off = a8(name_off + len(name))
            length = a8(val_off + len(self.value))
            b = bytearray(length)
            struct.pack_into("<IIBBHHH", b, 0, self.type, length, 0, len(self.name),
                             name_off if self.name else 0, self.flags, self.id)
            struct.pack_into("<IHBB", b, 16, len(self.value), val_off, 1 if self.indexed else 0, 0)
            b[name_off:name_off + len(name)] = name
            b[val_off:val_off + len(self.value)] = self.value
            return bytes(b)
        hdr = 72 if self.comp_size is not None else 64
        name_off = hdr
        pairs = encode_runs(self.runs)
        run_off = a8(name_off + len(name))
        length = a8(run_off + len(pairs))
        b = bytearray(length)
        struct.pack_into("<IIBBHHH", b, 0, self.type, length, 1, len(self.name),
                         name_off if self.name else 0, self.flags, self.id)
        struct.pack_into("<qqHB5xqqq", b, 16, self.start_vcn, self.last_vcn, run_off, self.cu,
                         self.alloc, self.size, self.init)
        if self.comp_size is not None:
            struct.pack_into("<q", b, 64, self.comp_size)
        b[name_off:name_off + len(name)] = name
        b[run_off:run_off + len(pairs)] = pairs
        return bytes(b)


def fixup(block, usn=1):
    """Write the update sequence array of a FILE or INDX block in place."""
    usa_off, usa_cnt = struct.unpack_from("<HH", block, 4)
    struct.pack_into("<H", block, usa_off, usn)
    for i in range(1, usa_cnt):
        end = i * SECTOR - 2
        block[usa_off + 2 * i:usa_off + 2 * i + 2] = block[end:end + 2]
        struct.pack_into("<H", block, end, usn)


def make_record(recno, seq, attrs, flags=1, base=0, links=0):
    """A 1 KiB FILE record holding attrs, or None if they don't fit."""
    usa_cnt = REC // SECTOR + 1
    off = a8(0x30 + 2 * usa_cnt)
    body = bytearray()
    for i, a in enumerate(attrs):
        a.id = i
        body += a.encode()
    used = off + len(body) + 8
    if used > REC:
        return None
    b = bytearray(REC)
    b[0:4] = b"FILE"
    struct.pack_into("<HHqHHHHIIQHHI", b, 4, 0x30, usa_cnt, 0, seq, links, off, flags,
                     used, REC, base, len(attrs), 0, recno)
    b[off:off + len(body)] = body
    struct.pack_into("<II", b, off + len(body), END, 0)
    fixup(b)
    return b


def si_value(mtime, atime, fa):
    t, a = nt_time(mtime), nt_time(atime)
    return struct.pack("<QQQQIIIIIIQQ", t, t, t, a, fa, 0, 0, 0, 0, 0x100, 0, 0)


def fn_value(parent_ref, name, ns, mtime, alloc, size, fa, reparse_tag=0):
    t = nt_time(mtime)
    n = u16name(name)
    return (struct.pack("<QQQQQqqII", parent_ref, t, t, t, t, alloc, size, fa, reparse_tag)
            + struct.pack("<BB", len(n) // 2, ns) + n)


def index_entry(ref, key, subnode=None):
    length = a8(16 + len(key)) + (8 if subnode is not None else 0)
    b = bytearray(length)
    struct.pack_into("<QHHH", b, 0, ref, length, len(key), 1 if subnode is not None else 0)
    b[16:16 + len(key)] = key
    if subnode is not None:
        struct.pack_into("<q", b, length - 8, subnode)
    return bytes(b)


def end_entry(subnode=None):
    length = 16 + (8 if subnode is not None else 0)
    b = bytearray(length)
    struct.pack_into("<QHHH", b, 0, 0, length, 0, 2 | (1 if subnode is not None else 0))
    if subnode is not None:
        struct.pack_into("<q", b, 16, subnode)
    return bytes(b)


def index_header(entries, large, alloc_extra=0):
    total = 16 + len(entries)
    return struct.pack("<IIIB3x", 16, total, total + alloc_extra, 1 if large else 0) + entries


def dos_name_ok(name):
    if name in (".", ".."):
        return False
    base, dot, ext = name.partition(".")
    if not base or len(base) > 8 or len(ext) > 3 or "." in ext:
        return False
    ok = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")
    return all(c in ok for c in base + ext)


def make_short(name, taken):
    """Windows' 8.3 form of a long name: BASE~N.EXT, unique in its directory."""
    base, _, ext = name.rpartition(".") if "." in name.lstrip(".") else (name, "", "")
    if not base:
        base, ext = name, ""

    def clean(s):
        out = ""
        for c in s.upper():
            if c in " .":
                continue
            out += c if (c.isascii() and (c.isalnum() or c in "$%'-_@~`!(){}^#&")) else "_"
        return out
    b, e = clean(base), clean(ext)[:3]
    if not b:
        b = "FILE"
    plain = b + ("." + e if e else "")
    if len(b) <= 8 and plain == name.upper() and plain not in taken:
        taken.add(plain)
        return plain
    for n in range(1, 1000000):
        tail = f"~{n}"
        cand = b[:8 - len(tail)] + tail + ("." + e if e else "")
        if cand.upper() not in taken:
            taken.add(cand.upper())
            return cand
    raise SystemExit("mkntfs: too many short names")


# ---- the volume ----

class Volume:
    def __init__(self, size_mb, cluster, seed=1):
        self.size = size_mb * 1024 * 1024
        self.cs = cluster
        self.img = bytearray(self.size)
        self.total_sectors = self.size // SECTOR - 1       # the last one holds the backup boot sector
        self.clusters = self.total_sectors * SECTOR // cluster
        self.used = bytearray(self.clusters)
        self.rnd = random.Random(seed)
        self.cursor = 0

    def mark(self, lcn, n):
        for c in range(lcn, lcn + n):
            if self.used[c]:
                raise SystemExit(f"mkntfs: cluster {c} given out twice")
            self.used[c] = 1

    def alloc(self, n, frag=False, at=None):
        """n clusters -> runs [(lcn, len)]."""
        if n == 0:
            return []
        if at is not None:
            self.mark(at, n)
            return [(at, n)]
        if not frag:
            run = 0
            for c in range(self.cursor, self.clusters):
                run = run + 1 if not self.used[c] else 0
                if run == n:
                    lcn = c - n + 1
                    self.mark(lcn, n)
                    self.cursor = c + 1
                    return [(lcn, n)]
            raise SystemExit("mkntfs: the volume is full")
        runs = []
        c = self.cursor
        left = n
        while left:
            while c < self.clusters and self.used[c]:
                c += 1
            if c >= self.clusters:
                raise SystemExit("mkntfs: the volume is full")
            take = min(left, self.rnd.randint(1, 3))
            k = 0
            while k < take and c + k < self.clusters and not self.used[c + k]:
                k += 1
            self.mark(c, k)
            runs.append((c, k))
            left -= k
            c += k + self.rnd.randint(1, 2)     # leave a free gap
        return merge_runs(runs)

    def write_runs(self, runs, data):
        p = 0
        for lcn, n in runs:
            if lcn is not None:
                chunk = data[p:p + n * self.cs]
                self.img[lcn * self.cs:lcn * self.cs + len(chunk)] = chunk
            p += n * self.cs

    def read_runs(self, runs, size):
        out = bytearray()
        for lcn, n in runs:
            out += bytes(n * self.cs) if lcn is None else self.img[lcn * self.cs:(lcn + n) * self.cs]
        return bytes(out[:size])


class Node:
    """A file, directory, symlink or junction on the host side."""

    def __init__(self, host, name, parent, kind):
        self.host, self.parent, self.kind = host, parent, kind
        self.names = [(parent, name)]       # (parent node, name) for each hard link
        self.recno = None
        self.seq = 1
        self.children = []
        self.attrs = []
        self.data = b""
        self.link = None                    # (tag, subst, print, flags)
        st = os.lstat(host) if host else None
        self.mtime = st.st_mtime if st else 1700000000
        self.atime = st.st_atime if st else self.mtime
        self.fa = FA_ARCHIVE
        self.alloc = self.size = 0
        self.fn_flags = 0
        self.reparse_tag = 0
        self.short = {}                     # name -> short name

    @property
    def ref(self):
        return self.recno | self.seq << 48


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("size_mb", type=int)
    ap.add_argument("--from", dest="src", required=True)
    ap.add_argument("--label", default="Ditto NTFS")
    ap.add_argument("--cluster", type=int, default=4096)
    ap.add_argument("--dos", action="store_true", help="give long names 8.3 short names")
    ap.add_argument("--frag", action="append", default=[])
    ap.add_argument("--frag-mft", action="store_true")
    ap.add_argument("--sparse", action="append", default=[])
    ap.add_argument("--compress", action="append", default=[])
    ap.add_argument("--encrypt", action="append", default=[])
    ap.add_argument("--attrlist", action="append", default=[])
    ap.add_argument("--junction", action="append", default=[], help="NAME=C:\\PATH")
    ap.add_argument("--lxlink", action="append", default=[], help="NAME=TARGET, a WSL symlink")
    ap.add_argument("--node-entries", type=int, default=0, help="at most this many entries per index node")
    ap.add_argument("--dirty", action="store_true")
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    cs = args.cluster
    if cs & (cs - 1) or not SECTOR <= cs <= 65536:
        raise SystemExit("mkntfs: cluster size must be a power of two from 512 to 65536")
    if args.compress and cs > 4096:
        raise SystemExit("mkntfs: NTFS compresses only with clusters up to 4 KiB")
    v = Volume(args.size_mb, cs, args.seed)
    vcn_unit = cs if cs <= IDX else SECTOR

    def match(globs, rel):
        return any(fnmatch.fnmatch(rel, g) or fnmatch.fnmatch(os.path.basename(rel), g) for g in globs)

    # ---- the host tree ----
    root = Node(args.src, ".", None, "dir")
    root.names = [(root, ".")]
    root.seq = 5
    nodes = [root]
    by_inode = {}

    def scan(node, rel):
        for name in sorted(os.listdir(node.host)):
            p = os.path.join(node.host, name)
            r = f"{rel}/{name}" if rel else name
            st = os.lstat(p)
            if os.path.islink(p):
                kind = "link"
            elif os.path.isdir(p):
                kind = "dir"
            else:
                kind = "file"
                if st.st_nlink > 1 and (st.st_dev, st.st_ino) in by_inode:
                    other = by_inode[(st.st_dev, st.st_ino)]
                    other.names.append((node, name))
                    node.children.append((name, other))
                    continue
            c = Node(p, name, node, kind)
            c.rel = r
            if kind == "file" and st.st_nlink > 1:
                by_inode[(st.st_dev, st.st_ino)] = c
            node.children.append((name, c))
            nodes.append(c)
            if kind == "dir":
                scan(c, r)
    root.rel = ""
    scan(root, "")
    def parent_for(rel):
        d = root
        for part in rel.split("/")[:-1]:
            d = next(c for nm, c in d.children if nm == part and c.kind == "dir")
        return d
    for kind, specs in (("junction", args.junction), ("lxlink", args.lxlink)):
        for spec in specs:
            rel, _, target = spec.partition("=")
            d = parent_for(rel)
            name = rel.split("/")[-1]
            j = Node(None, name, d, kind)
            j.rel = rel
            j.target = target
            d.children.append((name, j))
            nodes.append(j)

    # ---- record numbers ----
    recno = 24
    for n in nodes:
        if n is root:
            n.recno = 5
            continue
        n.recno = recno
        recno += 1
    ext_pool = list(range(recno, recno + 4096))
    n_user_records = recno
    mft_records = max(64, ((n_user_records + 4096 // 8) + 63) // 64 * 64)
    # Reserve extension records generously: they're cheap, and the count
    # isn't known until the runs are.
    mft_records = max(mft_records, n_user_records + 256)

    # ---- system areas ----
    boot_clusters = max(1, 8192 // cs)
    v.alloc(boot_clusters, at=0)
    mft_bytes = mft_records * REC
    mft_clusters = (mft_bytes + cs - 1) // cs
    mft_lcn0 = max(boot_clusters, (4 * 1024 * 1024) // cs if v.clusters * cs > 64 * 1024 * 1024 else 16)
    if args.frag_mft:
        third = mft_clusters // 3 or 1
        mft_runs = v.alloc(third, at=mft_lcn0)
        mft_runs += v.alloc(third, at=mft_lcn0 + third + 7)
        mft_runs += v.alloc(mft_clusters - 2 * third, at=mft_lcn0 + 2 * third + 19)
        v.cursor = mft_lcn0 + mft_clusters + 40
    else:
        mft_runs = v.alloc(mft_clusters, at=mft_lcn0)
        v.cursor = mft_lcn0 + mft_clusters
    mirr_clusters = max(1, (4 * REC + cs - 1) // cs)
    mirr_lcn = v.clusters // 2
    mirr_runs = v.alloc(mirr_clusters, at=mirr_lcn)
    logfile_size = min(256 * 1024, max(cs, v.clusters * cs // 64)) // cs * cs
    log_runs = v.alloc(logfile_size // cs)
    bitmap_size = a8((v.clusters + 7) // 8)
    bitmap_runs = v.alloc((bitmap_size + cs - 1) // cs)
    upcase_data = struct.pack("<65536H", *UPCASE)
    upcase_runs = v.alloc((len(upcase_data) + cs - 1) // cs)
    mftbmp_size = a8((mft_records + 7) // 8)
    mftbmp_runs = v.alloc((mftbmp_size + cs - 1) // cs)
    attrdef = make_attrdef()
    attrdef_runs = v.alloc((len(attrdef) + cs - 1) // cs)

    # ---- file data ----
    resident_max = 600

    for n in nodes:
        if n.kind == "dir":
            n.fn_flags = FA_DIR
            n.fa = 0x10
            continue
        if n.kind == "link":
            target = os.readlink(n.host)
            if target.startswith("/"):
                path = "C:" + target.replace("/", "\\")
                n.link = (TAG_SYMLINK, "\\??\\" + path, path, 0)
            else:
                t = target.replace("/", "\\")
                n.link = (TAG_SYMLINK, t, t, 1)
            n.fa = FA_ARCHIVE | FA_REPARSE
            n.reparse_tag = TAG_SYMLINK
            continue
        if n.kind == "lxlink":
            n.link = (TAG_LX, n.target, None, None)
            n.fa = FA_ARCHIVE | FA_REPARSE
            n.reparse_tag = TAG_LX
            continue
        if n.kind == "junction":
            n.link = (TAG_MOUNT, "\\??\\" + n.target, n.target, None)
            n.fa = FA_HIDDEN | FA_SYSTEM | FA_REPARSE | 0x10
            n.fn_flags = FA_DIR
            n.reparse_tag = TAG_MOUNT
            continue
        with open(n.host, "rb") as f:
            data = f.read()
        n.data_bytes = data
        n.size = len(data)
        rel = n.rel
        frag = match(args.frag, rel) or match(args.attrlist, rel)
        if match(args.encrypt, rel):
            n.fa |= FA_ENCRYPTED
            n.data_flags = AF_ENCRYPTED
        else:
            n.data_flags = 0
        if match(args.compress, rel) and len(data) > resident_max:
            unit = 16 * cs
            runs = []
            comp_total = 0
            for off in range(0, len(data), unit):
                u = data[off:off + unit]
                uclu = unit // cs
                if not any(u):
                    runs.append((None, uclu))
                    continue
                comp = lznt1_compress(u)
                assert lznt1_decompress(comp, len(u)) == u, "LZNT1 round trip"
                need = (len(comp) + cs - 1) // cs
                if need < uclu:
                    r = v.alloc(need, frag)
                    v.write_runs(r, comp.ljust(need * cs, b"\0"))
                    runs += r + [(None, uclu - need)]
                    comp_total += need
                else:
                    r = v.alloc(uclu, frag)
                    v.write_runs(r, u.ljust(uclu * cs, b"\0"))
                    runs += r
                    comp_total += uclu
            n.runs = merge_runs(runs)
            n.alloc = (len(data) + unit - 1) // unit * unit
            n.comp_size = comp_total * cs
            n.data_flags |= AF_COMPRESSED
            n.cu = 4
            n.fa |= FA_COMPRESSED
            n.resident = False
        elif match(args.sparse, rel) and len(data) > resident_max:
            nclu = (len(data) + cs - 1) // cs
            runs = []
            used = 0
            for c in range(nclu):
                chunk = data[c * cs:(c + 1) * cs]
                if not any(chunk):
                    runs.append((None, 1))
                else:
                    r = v.alloc(1, frag)
                    v.write_runs(r, chunk)
                    runs += r
                    used += 1
            n.runs = merge_runs(runs)
            n.alloc = nclu * cs
            n.comp_size = used * cs
            n.data_flags |= AF_SPARSE
            n.cu = 0
            n.fa |= FA_SPARSE
            n.resident = False
        elif len(data) <= resident_max:
            n.resident = True
            n.alloc = a8(len(data))
        else:
            nclu = (len(data) + cs - 1) // cs
            n.runs = v.alloc(nclu, frag)
            v.write_runs(n.runs, data)
            n.alloc = nclu * cs
            n.comp_size = None
            n.cu = 0
            n.resident = False

    # ---- names ----
    def entries_of(d):
        """The index entries of directory d: [(collation key, ref, key bytes)]."""
        out = []
        taken = set()
        for name, c in d.children:
            if args.dos and dos_name_ok(name):
                taken.add(name.upper())
        for name, c in d.children:
            alloc = 0 if c.kind != "file" else c.alloc
            size = 0 if c.kind != "file" else c.size
            fa = c.fa | c.fn_flags
            if args.dos:
                if dos_name_ok(name):
                    spaces = [(name, NS_BOTH)]
                else:
                    short = make_short(name, taken)
                    c.short[(id(d), name)] = short
                    spaces = [(name, NS_WIN32), (short, NS_DOS)]
            else:
                spaces = [(name, NS_POSIX)]
            for nm, ns in spaces:
                key = fn_value(d.ref, nm, ns, c.mtime, alloc, size, fa, c.reparse_tag)
                out.append((collate_key(nm), c.ref, key, (nm, ns)))
        return out

    # the root directory lists itself and the system files
    sysfiles = [(0, "$MFT"), (1, "$MFTMirr"), (2, "$LogFile"), (3, "$Volume"), (4, "$AttrDef"),
                (5, "."), (6, "$Bitmap"), (7, "$Boot"), (8, "$BadClus"), (9, "$Secure"),
                (10, "$UpCase"), (11, "$Extend")]
    def rounded(n):
        return (n + cs - 1) // cs * cs
    sys_size = {0: (mft_clusters * cs, mft_bytes), 1: (mirr_clusters * cs, 4 * REC),
                2: (logfile_size, logfile_size), 4: (rounded(len(attrdef)), len(attrdef)),
                6: (rounded(bitmap_size), bitmap_size), 7: (boot_clusters * cs, boot_clusters * cs),
                10: (rounded(len(upcase_data)), len(upcase_data))}
    now = 1700000000

    def sys_fn(recno, name, parent=5):
        alloc, size = sys_size.get(recno, (0, 0))
        fa = FA_HIDDEN | FA_SYSTEM | (FA_DIR if recno in (5, 11) else 0)
        return fn_value(5 | (5 << 48) if parent == 5 else parent, name, NS_BOTH if recno != 5 else NS_WIN32,
                        now, alloc, size, fa)

    # ---- directory indexes ----
    def build_index(d, extra=()):
        ents = entries_of(d) + list(extra)
        ents.sort(key=lambda e: (e[0][0], e[0][1]))
        items = [index_entry(ref, key) for _, ref, key, _ in ents]
        raw = [(ref, key) for _, ref, key, _ in ents]
        return raw

    def try_root(raw, child_vcns, budget):
        """Root entries with optional child pointers; None if too big."""
        b = bytearray()
        for i, (ref, key) in enumerate(raw):
            b += index_entry(ref, key, child_vcns[i] if child_vcns else None)
        b += end_entry(child_vcns[-1] if child_vcns else None)
        return bytes(b) if len(b) <= budget else None

    usa_idx = IDX // SECTOR + 1
    idx_entries_off = a8(0x28 + 2 * usa_idx)        # from the start of the block
    idx_room = IDX - idx_entries_off

    def build_tree(raw, budget, large_budget):
        """-> (root entries bytes, large?, [block bytes]) for a B-tree of raw."""
        r = try_root(raw, None, budget) if not args.node_entries or len(raw) <= args.node_entries else None
        if r is not None:
            return r, False, []
        blocks = []
        items, child = raw, None
        while True:
            nodes_, seps, sep_child = [], [], []
            i, n = 0, len(items)
            cap = args.node_entries or 1 << 30
            while i < n:
                start = i
                size = 16 + (8 if child else 0)
                while i < n and i - start < cap:
                    es = a8(16 + len(items[i][1])) + (8 if child else 0)
                    if size + es > idx_room:
                        break
                    size += es
                    i += 1
                if i == start:
                    raise SystemExit("mkntfs: an index entry doesn't fit a block")
                if n - i == 1 and i - start > 1:
                    i -= 1
                nodes_.append((start, i))
                if i < n:
                    seps.append(items[i])
                    i += 1
            vcns = []
            for start, end in nodes_:
                vcn = len(blocks) * IDX // vcn_unit
                ents = bytearray()
                for k in range(start, end):
                    ents += index_entry(items[k][0], items[k][1], child[k] if child else None)
                ents += end_entry(child[end] if child else None)
                blk = bytearray(IDX)
                blk[0:4] = b"INDX"
                struct.pack_into("<HHqq", blk, 4, 0x28, usa_idx, 0, vcn)
                struct.pack_into("<IIIB", blk, 24, idx_entries_off - 24,
                                 idx_entries_off - 24 + len(ents), IDX - 24, 1 if child else 0)
                blk[idx_entries_off:idx_entries_off + len(ents)] = ents
                blocks.append(blk)
                vcns.append(vcn)
            # the separators and the new nodes, one level up
            if not args.node_entries or len(seps) <= args.node_entries:
                r = try_root(seps, vcns, large_budget)
                if r is not None:
                    return r, True, blocks
            items, child = seps, vcns
            if not items:
                return end_entry(vcns[0]), True, blocks

    # ---- attributes for each node ----
    reparse_values = {}

    def reparse_value(link):
        tag, subst, prnt, flags = link
        if tag == TAG_LX:
            body = struct.pack("<I", 2) + subst.encode()
            return struct.pack("<IHH", tag, len(body), 0) + body
        s, p = u16name(subst), u16name(prnt)
        if tag == TAG_SYMLINK:
            body = struct.pack("<HHHHI", 0, len(s), len(s), len(p), flags) + s + p
        else:
            body = struct.pack("<HHHH", 0, len(s), len(s) + 2, len(p)) + s + b"\0\0" + p + b"\0\0"
        return struct.pack("<IHH", tag, len(body), 0) + body

    def fn_attrs(n):
        out = []
        for parent, name in n.names:
            alloc = 0 if n.kind != "file" else n.alloc
            size = 0 if n.kind != "file" else n.size
            fa = n.fa | n.fn_flags
            short = n.short.get((id(parent), name))
            if args.dos and dos_name_ok(name):
                ns = NS_BOTH
            elif args.dos:
                ns = NS_WIN32
            else:
                ns = NS_POSIX
            out.append(Attr(FN, value=fn_value(parent.ref, name, ns, n.mtime, alloc, size, fa,
                                               n.reparse_tag), indexed=True))
            if short:
                out.append(Attr(FN, value=fn_value(parent.ref, short, NS_DOS, n.mtime, alloc, size,
                                                   fa, n.reparse_tag), indexed=True))
        return out

    def record_budget(attrs_before):
        used = a8(0x30 + 2 * (REC // SECTOR + 1)) + sum(len(a.encode()) for a in attrs_before) + 8
        return REC - used

    def dir_attrs(n, fixed, extra=()):
        raw = build_index(n, extra) if n.kind == "dir" else []
        budget = record_budget(fixed) - (24 + 8 + 16 + 16)     # the root's own headers
        ents, large, blocks = build_tree(raw, budget, budget - 240)   # room for $INDEX_ALLOCATION, $BITMAP
        out = []
        ir = struct.pack("<IIIB3x", FN, 1, IDX, IDX // cs if cs <= IDX else IDX // SECTOR) + \
            index_header(ents, large)
        out.append(Attr(IROOT, "$I30", value=ir))
        if blocks:
            nclu = (len(blocks) * IDX + cs - 1) // cs
            runs = v.alloc(nclu, match(args.frag, n.rel) if n.rel else False)
            data = b"".join(fixed_block(b) for b in blocks)
            v.write_runs(runs, data)
            out.append(Attr(IALLOC, "$I30", resident=False, runs=runs, last_vcn=nclu - 1,
                            alloc=nclu * cs, size=len(blocks) * IDX, init=len(blocks) * IDX))
            bm = bytearray(a8((len(blocks) + 7) // 8))
            for k in range(len(blocks)):
                bm[k // 8] |= 1 << (k % 8)
            out.append(Attr(BITMAP, "$I30", value=bytes(bm)))
        return out

    def fixed_block(b):
        b = bytearray(b)
        fixup(b)
        return bytes(b)

    records = {}

    def emit(n, attrs, flags, links):
        """Write node n's records, moving attributes to extension records
        under an attribute list when they don't fit."""
        base = make_record(n.recno, n.seq, attrs, flags, 0, links)
        force = n.kind == "file" and match(args.attrlist, n.rel)
        if base is not None and not force:
            records[n.recno] = base
            return
        # split: SI and FN stay; $DATA pieces go to extension records
        keep = [a for a in attrs if a.type in (SI, FN, IROOT)]
        moved = [a for a in attrs if a.type not in (SI, FN, IROOT)]
        pieces = []
        for a in moved:
            if a.resident or a.type != DATA:
                pieces.append(a)
                continue
            # split the runs so each piece fits a record
            runs = a.runs
            per = 12 if force else 60
            vcn = 0
            for k in range(0, len(runs), per):
                part = runs[k:k + per]
                nvcn = sum(x[1] for x in part)
                p = Attr(DATA, a.name, resident=False, runs=part, start_vcn=vcn,
                         last_vcn=vcn + nvcn - 1, flags=a.flags, cu=a.cu)
                if vcn == 0:
                    p.alloc, p.size, p.init, p.comp_size = a.alloc, a.size, a.init, a.comp_size
                else:
                    p.comp_size = None if a.comp_size is None else 0
                pieces.append(p)
                vcn += nvcn
        ext = []                                # (recno, [attrs])
        for a in pieces:
            ext.append((ext_pool.pop(0), [a]))
        lb = b""
        al_attr = Attr(ALIST, value=bytes(lb))
        base_attrs = [keep[0], al_attr] + keep[1:]
        # the attribute list sits second: renumber its entries' ids for the base
        lb = bytearray()
        ents2 = []
        for i, a in enumerate(base_attrs):
            if a is al_attr:
                continue
            ents2.append((a.type, a.name, 0, n.ref, i))
        for r, al in ext:
            for i, a in enumerate(al):
                ents2.append((a.type, a.name, a.start_vcn if not a.resident else 0, r | 1 << 48, i))
        ents2.sort(key=lambda e: (e[0], e[1], e[2]))
        for t, name, vcn, ref, aid in ents2:
            nm = u16name(name)
            ln = a8(26 + len(nm))
            e = bytearray(ln)
            struct.pack_into("<IHBBqQH", e, 0, t, ln, len(name), 26, vcn, ref, aid)
            e[26:26 + len(nm)] = nm
            lb += e
        al_attr.value = bytes(lb)
        base = make_record(n.recno, n.seq, base_attrs, flags, 0, links)
        if base is None:
            raise SystemExit(f"mkntfs: {n.rel}: its names and attribute list don't fit a record")
        records[n.recno] = base
        for r, al in ext:
            rec = make_record(r, 1, al, 1, n.ref, 0)
            if rec is None:
                raise SystemExit(f"mkntfs: {n.rel}: an extension record overflows")
            records[r] = rec

    for n in nodes:
        si = Attr(SI, value=si_value(n.mtime, n.atime, n.fa if n.kind != "dir" else 0x10))
        attrs = [si] + fn_attrs(n) if n is not root else [si]
        if n is root:
            root_fn = Attr(FN, value=fn_value(5 | 5 << 48, ".", NS_BOTH, n.mtime, 0, 0,
                                              FA_HIDDEN | FA_SYSTEM | FA_DIR), indexed=True)
            attrs.append(root_fn)
            extra = []
            for r, name in sysfiles:
                if r == 5:
                    key = fn_value(5 | 5 << 48, ".", NS_BOTH, n.mtime, 0, 0, FA_HIDDEN | FA_SYSTEM | FA_DIR)
                else:
                    key = sys_fn(r, name)
                extra.append((collate_key(name), r | ((r if r else 1) << 48), key, (name, NS_BOTH)))
            attrs += dir_attrs(n, attrs, extra)
            emit(n, attrs, 3, 1)
            continue
        if n.kind == "dir":
            attrs += dir_attrs(n, attrs)
            emit(n, attrs, 3, len(n.names))
            continue
        if n.kind == "junction":
            n.rel = n.rel or ""
            attrs.append(Attr(IROOT, "$I30", value=struct.pack("<IIIB3x", FN, 1, IDX, 1) +
                              index_header(end_entry(), False)))
            attrs.append(Attr(REPARSE, value=reparse_value(n.link)))
            emit(n, attrs, 3, 1)
            continue
        if n.kind in ("link", "lxlink"):
            attrs.append(Attr(DATA, value=b""))
            attrs.append(Attr(REPARSE, value=reparse_value(n.link)))
            emit(n, attrs, 1, len(n.names))
            continue
        links = len([a for a in attrs if a.type == FN])
        if n.resident:
            attrs.append(Attr(DATA, value=n.data_bytes, flags=n.data_flags))
        else:
            nclu = sum(x[1] for x in n.runs)
            attrs.append(Attr(DATA, resident=False, runs=n.runs, last_vcn=nclu - 1, alloc=n.alloc,
                              size=n.size, init=n.size, flags=n.data_flags, cu=n.cu,
                              comp_size=n.comp_size))
        emit(n, attrs, 1, links)

    # ---- system records ----
    def sys_record(recno, name, attrs, flags=1, seq=None):
        si = Attr(SI, value=si_value(now, now, FA_HIDDEN | FA_SYSTEM))
        fn = Attr(FN, value=sys_fn(recno, name), indexed=True)
        rec = make_record(recno, seq if seq is not None else (recno if recno else 1),
                          [si, fn] + attrs, flags, 0, 1)
        if rec is None:
            raise SystemExit(f"mkntfs: system file {name} overflows its record")
        records[recno] = rec

    def nonres(type_, runs, size, name=""):
        nclu = sum(x[1] for x in runs)
        return Attr(type_, name, resident=False, runs=runs, last_vcn=nclu - 1, alloc=nclu * cs,
                    size=size, init=size)

    used_recs = sorted(records) + list(range(16))
    mft_bitmap = bytearray(mftbmp_size)
    for r in set(used_recs):
        mft_bitmap[r // 8] |= 1 << (r % 8)
    sys_record(0, "$MFT", [nonres(DATA, mft_runs, mft_bytes), nonres(BITMAP, mftbmp_runs, mftbmp_size)])
    sys_record(1, "$MFTMirr", [nonres(DATA, mirr_runs, 4 * REC)])
    sys_record(2, "$LogFile", [nonres(DATA, log_runs, logfile_size)])
    label = u16name(args.label)
    volinfo = struct.pack("<QBBH4x", 0, 3, 1, 0x0001 if args.dirty else 0)
    sys_record(3, "$Volume", [Attr(VOLNAME, value=label), Attr(VOLINFO, value=volinfo),
                              Attr(DATA, value=b"")])
    sys_record(4, "$AttrDef", [nonres(DATA, attrdef_runs, len(attrdef))])
    sys_record(6, "$Bitmap", [nonres(DATA, bitmap_runs, bitmap_size)])
    boot_runs = [(0, boot_clusters)]
    sys_record(7, "$Boot", [nonres(DATA, boot_runs, boot_clusters * cs)])
    sys_record(8, "$BadClus", [Attr(DATA, value=b""),
                               Attr(DATA, "$Bad", resident=False, runs=[(None, v.clusters)],
                                    last_vcn=v.clusters - 1, alloc=v.clusters * cs,
                                    size=v.clusters * cs, init=v.clusters * cs)])
    sys_record(9, "$Secure", [Attr(DATA, "$SDS", value=b"")])
    sys_record(10, "$UpCase", [nonres(DATA, upcase_runs, len(upcase_data))])
    ext_ir = struct.pack("<IIIB3x", FN, 1, IDX, IDX // cs if cs <= IDX else IDX // SECTOR) + \
        index_header(end_entry(), False)
    sys_record(11, "$Extend", [Attr(IROOT, "$I30", value=ext_ir)], flags=3)
    for r in range(12, 16):
        si = Attr(SI, value=si_value(now, now, FA_HIDDEN | FA_SYSTEM))
        records[r] = make_record(r, r, [si], 1, 0, 0)

    # ---- the MFT, its mirror, the bitmaps ----
    mft = bytearray(mft_bytes)
    for r in range(mft_records):
        if r in records:
            mft[r * REC:(r + 1) * REC] = records[r]
        else:
            # a free record: a valid header, not in use
            mft[r * REC:(r + 1) * REC] = make_record(r, 0, [], 0, 0, 0)
    v.write_runs(mft_runs, bytes(mft))
    v.write_runs(mirr_runs, bytes(mft[:4 * REC]))
    v.write_runs(mftbmp_runs, bytes(mft_bitmap))
    v.write_runs(upcase_runs, upcase_data)
    v.write_runs(attrdef_runs, attrdef)
    bm = bytearray(bitmap_size)
    for c in range(v.clusters):
        if v.used[c]:
            bm[c // 8] |= 1 << (c % 8)
    v.write_runs(bitmap_runs, bytes(bm))

    # ---- boot sectors ----
    boot = bytearray(SECTOR)
    boot[0:3] = b"\xEB\x52\x90"
    boot[3:11] = b"NTFS    "
    spc = cs // SECTOR
    rec_field = REC // cs if REC >= cs else (256 - (REC.bit_length() - 1)) & 0xFF
    idx_field = IDX // cs if IDX >= cs else (256 - (IDX.bit_length() - 1)) & 0xFF
    struct.pack_into("<HBH5xB2xHHI4xIqqqB3xB3xQI", boot, 11, SECTOR, spc, 0, 0xF8, 63, 255, 0,
                     0x00800080, v.total_sectors, mft_runs[0][0], mirr_lcn, rec_field, idx_field,
                     v.rnd.getrandbits(64), 0)
    boot[510:512] = b"\x55\xAA"
    v.img[0:SECTOR] = boot
    v.img[v.total_sectors * SECTOR:(v.total_sectors + 1) * SECTOR] = boot
    with open(args.image, "wb") as f:
        f.write(v.img)
    free = v.clusters - sum(v.used)
    print(f"mkntfs: {args.image}: {v.clusters} clusters of {cs} bytes, {free} free, "
          f"{len(nodes)} files and directories, {len(records)} MFT records")


def make_attrdef():
    """$AttrDef: the attribute types this volume knows, 160 bytes each."""
    rows = [("$STANDARD_INFORMATION", SI, 0x40, 48, 72), ("$ATTRIBUTE_LIST", ALIST, 0x80, 0, -1),
            ("$FILE_NAME", FN, 0x42, 68, 578), ("$OBJECT_ID", OBJID, 0x40, 0, 256),
            ("$SECURITY_DESCRIPTOR", SECDESC, 0x80, 0, -1), ("$VOLUME_NAME", VOLNAME, 0x40, 2, 256),
            ("$VOLUME_INFORMATION", VOLINFO, 0x40, 12, 12), ("$DATA", DATA, 0x00, 0, -1),
            ("$INDEX_ROOT", IROOT, 0x40, 0, -1), ("$INDEX_ALLOCATION", IALLOC, 0x80, 0, -1),
            ("$BITMAP", BITMAP, 0x80, 0, -1), ("$REPARSE_POINT", REPARSE, 0x80, 0, 16384),
            ("$EA_INFORMATION", 0xD0, 0x40, 8, 8), ("$EA", 0xE0, 0x00, 0, 65536),
            ("$LOGGED_UTILITY_STREAM", 0x100, 0x80, 0, 65536)]
    out = bytearray()
    for name, t, flags, mn, mx in rows:
        e = bytearray(160)
        n = u16name(name)
        e[0:len(n)] = n
        struct.pack_into("<IIIIqq", e, 128, t, 0, 0 if t != FN else 1, flags, mn, mx)
        out += e
    return bytes(out)


if __name__ == "__main__":
    main()
