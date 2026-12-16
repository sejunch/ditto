#!/usr/bin/env python3
"""mkiso: build an ISO 9660 image from a directory, written from ECMA-119,
the Joliet specification and RRIP/SUSP 1.12, independently of Ditto's
kernel driver. It is a test producer, not a replacement for xorriso.

    python3 tools/mkiso.py [options] SRCDIR OUT.iso

    --joliet        add a Joliet tree (UCS-2 names, up to 64 characters)
    --rock          add Rock Ridge: names, modes, owners, link counts,
                    symlinks, device nodes, times (ER goes in a
                    continuation area, so CE is exercised too)
    --relocate      with --rock: move directories deeper than 8 levels to
                    /rr_moved as ECMA-119 asks (CL, PL and RE entries)
    --split BYTES   store files in extents of at most BYTES (a multiple of
                    2048), as multi-extent files
    --label NAME    volume label

Plain ISO names are 8.3, upper case and unique within their directory
(clashes get ~1, ~2, ...). --map prints "path<TAB>ISO name" for each entry.
"""
import argparse
import os
import stat
import struct
import sys
import time

BS = 2048


def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def dtime7(t):
    g = time.gmtime(t)
    return bytes([g.tm_year - 1900, g.tm_mon, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec, 0])


def vtime17(t):
    g = time.gmtime(t)
    return time.strftime("%Y%m%d%H%M%S", g).encode() + b"00" + b"\x00"


class Node:
    def __init__(self, name, path, parent):
        self.name = name            # host name (str)
        self.path = path
        self.parent = parent
        self.st = os.lstat(path)
        self.is_dir = stat.S_ISDIR(self.st.st_mode)
        self.children = []
        self.iso = None             # ISO name bytes (with ;1 for files)
        self.jname = None           # Joliet name bytes
        self.extents = []           # file data [(lba, len)]
        self.dir_lba = {}           # tree -> lba of this directory
        self.dir_size = {}
        self.link = os.readlink(path) if stat.S_ISLNK(self.st.st_mode) else None
        self.moved_to = None        # primary tree: relocated under rr_moved
        self.placeholder_parent = None
        self.depth = parent.depth + 1 if parent else 1


def build(path, name="", parent=None):
    n = Node(name, path, parent)
    if n.is_dir:
        for x in sorted(os.listdir(path)):
            n.children.append(build(os.path.join(path, x), x, n))
    return n


D_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")


def iso_names(d):
    used = set()
    for c in d.children:
        base, dot, ext = c.name.upper().rpartition(".")
        if not dot or c.is_dir:
            base, ext = c.name.upper(), ""
        base = "".join(ch if ch in D_CHARS else "_" for ch in base)[:8] or "_"
        ext = "".join(ch if ch in D_CHARS else "_" for ch in ext)[:3]
        cand = base
        k = 0
        while True:
            full = cand + ("." + ext if ext else "")
            if full not in used:
                break
            k += 1
            tail = f"~{k}"
            cand = base[:8 - len(tail)] + tail
        used.add(full)
        if c.is_dir:
            c.iso = full.encode()
        else:
            c.iso = (full + ("" if ext else ".") + ";1").encode()
        if c.is_dir:
            iso_names(c)


def joliet_names(d):
    for c in d.children:
        nm = c.name[:64]
        c.jname = nm.encode("utf-16-be", "surrogatepass")
        if not c.is_dir:
            c.jname += ";1".encode("utf-16-be")
        if c.is_dir:
            joliet_names(c)


class Image:
    def __init__(self, args):
        self.a = args
        self.blocks = {}            # lba -> bytes
        self.next = 0

    def alloc(self, nbytes):
        lba = self.next
        self.next += max(1, (nbytes + BS - 1) // BS)
        return lba

    def put(self, lba, data):
        for i in range(0, max(len(data), 1), BS):
            self.blocks[lba + i // BS] = data[i:i + BS].ljust(BS, b"\0")


def su_entry(sig, ver, payload):
    return sig + bytes([4 + len(payload), ver]) + payload


def px(st, nlink):
    return su_entry(b"PX", 1, both32(st.st_mode) + both32(nlink) + both32(st.st_uid) +
                    both32(st.st_gid))


def tf(st):
    return su_entry(b"TF", 1, bytes([0x0E]) + dtime7(st.st_mtime) + dtime7(st.st_atime) +
                    dtime7(st.st_ctime))


def nm(name):
    out = b""
    b = name.encode()
    # split long names over several NM entries (each holds up to 250 bytes)
    while len(b) > 200:
        out += su_entry(b"NM", 1, b"\x01" + b[:200])
        b = b[200:]
    return out + su_entry(b"NM", 1, b"\x00" + b)


def sl(target):
    comps = b""
    parts = target.split("/")
    if target.startswith("/"):
        comps += b"\x08\x00"
        parts = parts[1:]
    for p in parts:
        if p == "":
            continue
        if p == ".":
            comps += b"\x02\x00"
        elif p == "..":
            comps += b"\x04\x00"
        else:
            pb = p.encode()
            while len(pb) > 200:            # a long component continues
                comps += b"\x01" + bytes([200]) + pb[:200]
                pb = pb[200:]
            comps += b"\x00" + bytes([len(pb)]) + pb
    # one SL entry per <= 240 bytes of components, continued
    out = b""
    while len(comps) > 240:
        cut = 0
        i = 0
        while i < len(comps) and i + 2 + comps[i + 1] <= 240:
            i += 2 + comps[i + 1]
            cut = i
        out += su_entry(b"SL", 1, b"\x01" + comps[:cut])
        comps = comps[cut:]
    return out + su_entry(b"SL", 1, b"\x00" + comps)


ER = su_entry(b"ER", 1, bytes([10, 84, 135, 1]) + b"RRIP_1991A" +
              b"THE ROCK RIDGE INTERCHANGE PROTOCOL PROVIDES SUPPORT FOR POSIX FILE SYSTEM SEMANTICS" +
              b"PLEASE CONTACT DISC PUBLISHER FOR SPECIFICATION SOURCE.  SEE PUBLISHER IDENTIFIER IN PRIMARY VOLUME DESCRIPTOR FOR CONTACT INFORMATION.")


def record(name, lba, size, flags, t, su=b""):
    n = len(name)
    base = 33 + n + (1 if n % 2 == 0 else 0)
    total = base + len(su)
    if total % 2:
        su += b"\0"
        total += 1
    assert total <= 255, (name, total)
    r = bytes([total, 0]) + both32(lba) + both32(size) + dtime7(t) + bytes([flags, 0, 0]) + \
        both16(1) + bytes([n]) + name
    r = r.ljust(base, b"\0") + su
    return r


class Builder:
    def __init__(self, src, args):
        self.a = args
        self.root = build(src)
        self.root.depth = 1
        iso_names(self.root)
        if args.joliet:
            joliet_names(self.root)
        self.img = Image(args)
        self.ce_n = 0                # sizing pass: (blocks used, offset)
        self.ce_sim = (0, 0)
        self.ce_blocks = {}
        self.moved = None

    # ---- the primary tree with relocation ----
    def primary_children(self, d):
        kids = list(d.children)
        if d is self.root and self.moved is not None:
            kids.append(self.moved)
        if d is self.moved:
            kids = list(self.moved.reloc)
        return kids

    def relocate(self):
        if not (self.a.rock and self.a.relocate):
            return
        movers = []

        def walk(d, depth):
            for c in d.children:
                if c.is_dir:
                    if depth + 1 > 8:
                        movers.append(c)
                        walk(c, 2)      # it now hangs off rr_moved
                    else:
                        walk(c, depth + 1)
        walk(self.root, 1)
        if not movers:
            return
        rr = Node.__new__(Node)
        rr.name, rr.path, rr.parent, rr.st = "rr_moved", self.root.path, self.root, self.root.st
        rr.is_dir, rr.children, rr.iso, rr.jname = True, [], b"RR_MOVED", None
        rr.extents, rr.dir_lba, rr.dir_size, rr.link = [], {}, {}, None
        rr.moved_to = None
        rr.reloc = movers
        self.moved = rr
        used = set()
        for m in movers:
            m.moved_to = rr
            nm_ = m.iso
            k = 0
            while nm_ in used:
                k += 1
                nm_ = (m.iso[:6].decode() + f"~{k}").encode()
            used.add(nm_)
            m.reloc_iso = nm_

    def subdirs(self, d, tree):
        if tree == "p":
            return [c for c in self.primary_children(d) if c.is_dir and
                    (c.moved_to is None or d is self.moved)]
        return [c for c in d.children if c.is_dir]

    def entries(self, d, tree):
        """(child, name bytes, kind) in directory order; kind: dir, file, cl."""
        out = []
        if tree == "p":
            for c in self.primary_children(d):
                if d is self.moved:
                    out.append((c, c.reloc_iso, "dir"))
                elif c.is_dir and c.moved_to is not None:
                    out.append((c, c.iso, "cl"))
                else:
                    out.append((c, c.iso, "dir" if c.is_dir else "file"))
        else:
            for c in d.children:
                out.append((c, c.jname, "dir" if c.is_dir else "file"))
        out.sort(key=lambda e: e[1])
        return out

    def nlink(self, d):
        n = 2 + sum(1 for c in d.children if c.is_dir)
        if d is self.root and self.moved is not None:
            n += 1
        return n

    def rr_su(self, c, kind, name, first=True):
        st = c.st
        su = b""
        mode_nlink = self.nlink(c) if c.is_dir else st.st_nlink
        if kind == "cl":
            # placeholder: a file entry whose CL points at the moved directory
            su += px(os.stat(c.path), mode_nlink)
            su += su_entry(b"CL", 1, both32(c.dir_lba["p"]))
        else:
            su += px(st, mode_nlink)
        if stat.S_ISCHR(st.st_mode) or stat.S_ISBLK(st.st_mode):
            su += su_entry(b"PN", 1, both32(os.major(st.st_rdev)) + both32(os.minor(st.st_rdev)))
        if c.link is not None:
            su += sl(c.link)
        su += tf(st)
        su += nm(name)
        return su

    def dir_records(self, d, tree, lba_of_parent, parent_node):
        recs = []
        t = d.st.st_mtime
        dlba = d.dir_lba[tree]
        dsize = d.dir_size[tree]
        su_dot = b""
        su_dd = b""
        if tree == "p" and self.a.rock:
            su_dot = px(d.st, self.nlink(d)) + tf(d.st)
            if d is self.root:
                su_dot = su_entry(b"SP", 1, b"\xbe\xef\x00") + su_dot
                su_dot += ER            # long: it goes to a continuation area
            su_dd = px(parent_node.st, self.nlink(parent_node)) + tf(parent_node.st)
            if d.moved_to is not None and d.parent is not None:
                su_dd += su_entry(b"PL", 1, both32(d.parent.dir_lba["p"]))
        recs.append(("dot", su_dot, dlba, dsize))
        pl = lba_of_parent
        psize = parent_node.dir_size[tree]
        if tree == "p" and d.moved_to is not None:
            pl, psize = self.moved.dir_lba["p"], self.moved.dir_size["p"]
        recs.append(("dotdot", su_dd, pl, psize))
        out = []
        for kind, su, lba, size in recs:
            out.append(("raw", kind, su, lba, size, t))
        for c, name, kind in self.entries(d, tree):
            if kind == "dir":
                if tree == "p" and d is not self.moved and c.moved_to is not None:
                    continue
                su = self.rr_su(c, "dir", c.name) if tree == "p" and self.a.rock else b""
                if tree == "p" and self.a.rock and d is self.moved:
                    su += su_entry(b"RE", 1, b"")
                out.append(("rec", name, su, c.dir_lba[tree], c.dir_size[tree], 0x02,
                            c.st.st_mtime))
            elif kind == "cl":
                su = self.rr_su(c, "cl", c.name)
                out.append(("rec", name, su, 0, 0, 0x00, c.st.st_mtime))
            else:
                su = self.rr_su(c, "file", c.name) if tree == "p" and self.a.rock else b""
                exts = c.extents or [(0, 0)]
                for i, (elba, elen) in enumerate(exts):
                    flags = 0x80 if i < len(exts) - 1 else 0
                    out.append(("rec", name, su, elba, elen, flags, c.st.st_mtime))
        return out

    def spill(self, name, su, ce):
        """Keep what fits in the record; move the rest to a continuation area."""
        n = len(name)
        room = 255 - (33 + n + (1 if n % 2 == 0 else 0)) - 1
        if len(su) <= room:
            return su
        entries = []
        i = 0
        while i < len(su):
            entries.append(su[i:i + su[i + 2]])
            i += su[i + 2]
        keep = b""
        k = 0
        while k < len(entries) and len(keep) + len(entries[k]) + 28 <= room:
            keep += entries[k]
            k += 1
        rest = b"".join(entries[k:])
        lba, off = ce(rest)
        return keep + su_entry(b"CE", 1, both32(lba) + both32(off) + both32(len(rest)))

    def encode_dir(self, items, ce):
        data = bytearray()
        for it in items:
            if it[0] == "raw":
                _, kind, su, lba, size, t = it
                name = b"\0" if kind == "dot" else b"\1"
                r = record(name, lba, size, 0x02, t, self.spill(name, su, ce))
            else:
                _, name, su, lba, size, flags, t = it
                r = record(name, lba, size, flags, t, self.spill(name, su, ce))
            room = BS - len(data) % BS
            if len(r) > room:
                data += b"\0" * room
            data += r
        return bytes(data)

    @staticmethod
    def _pack(pos, n):
        blk, off = pos
        if off + n > BS:
            blk, off = blk + 1, 0
        return (blk, off), (blk, off + n)

    def ce_count(self, data):
        self.ce_n += 1
        at, self.ce_sim = self._pack(self.ce_sim, len(data))
        return (0, 0)

    def ce_used_blocks(self):
        return self.ce_sim[0] + 1

    def ce_put(self, data):
        at, self.ce_pos = self._pack(self.ce_pos, len(data))
        blk = self.ce_blocks.setdefault(at[0], bytearray(BS))
        blk[at[1]:at[1] + len(data)] = data
        return at

    def all_dirs(self, tree):
        out = []
        level = [self.root]
        while level:
            nxt = []
            for d in level:
                out.append(d)
                nxt.extend(self.subdirs(d, tree))
            level = nxt
        return out

    def run(self, out_path):
        a = self.a
        img = self.img
        img.next = 16
        pvd = img.alloc(BS)
        svd = img.alloc(BS) if a.joliet else None
        term = img.alloc(BS)
        self.relocate()
        trees = ["p"] + (["j"] if a.joliet else [])
        dirs = {t: self.all_dirs(t) for t in trees}
        # path tables: size first, then their blocks
        pt = {}
        for t in trees:
            size = sum(8 + len(self.pt_name(d, t)) + (len(self.pt_name(d, t)) % 2)
                       for d in dirs[t])
            pt[t] = (img.alloc(size), img.alloc(size), size)
        # directory sizes: two passes (the size of a record does not depend on lbas)
        for t in trees:
            for d in dirs[t]:
                d.dir_lba[t] = 0
                d.dir_size[t] = BS
        for t in trees:
            for d in dirs[t]:
                parent = self.parent_in(d, t)
                items = self.dir_records(d, t, 0, parent)
                d.dir_size[t] = len(self.encode_dir(items, self.ce_count)) + BS - 1
                d.dir_size[t] -= d.dir_size[t] % BS
                d.dir_lba[t] = img.alloc(d.dir_size[t])
        # continuation areas, packed the same way in both passes
        self.ce_base = img.alloc(self.ce_used_blocks() * BS) if self.ce_n else None
        self.ce_pos = (self.ce_base or 0, 0)
        # file data
        split = a.split or (1 << 32) - BS
        for n in self.files():
            size = n.st.st_size
            if size == 0:
                n.extents = [(0, 0)]
                continue
            n.extents = []
            left = size
            while left:
                e = min(left, split)
                n.extents.append((img.alloc(e), e))
                left -= e
        # write directories
        for t in trees:
            for d in dirs[t]:
                parent = self.parent_in(d, t)
                items = self.dir_records(d, t, parent.dir_lba[t], parent)
                data = self.encode_dir(items, self.ce_put)
                assert len(data) <= d.dir_size[t]
                img.put(d.dir_lba[t], data)
        for lba, blk in self.ce_blocks.items():
            img.put(lba, bytes(blk))
        for n in self.files():
            with open(n.path, "rb") as f:
                for lba, ln in n.extents:
                    if ln:
                        img.put(lba, f.read(ln))
        for t in trees:
            l_lba, m_lba, size = pt[t]
            img.put(l_lba, self.path_table(dirs[t], t, "<"))
            img.put(m_lba, self.path_table(dirs[t], t, ">"))
        total = img.next
        img.put(pvd, self.vd(1, total, pt["p"], self.root, "p"))
        if a.joliet:
            img.put(svd, self.vd(2, total, pt["j"], self.root, "j"))
        img.put(term, b"\xffCD001\x01".ljust(BS, b"\0"))
        with open(out_path, "wb") as f:
            f.truncate(total * BS)
            for lba in sorted(img.blocks):
                f.seek(lba * BS)
                f.write(img.blocks[lba])
        return total

    def parent_in(self, d, t):
        if d is self.root:
            return self.root
        if t == "p" and d.moved_to is not None:
            return self.moved
        if t == "p" and d is self.moved:
            return self.root
        return d.parent

    def files(self):
        out = []

        def walk(d):
            for c in d.children:
                if c.is_dir:
                    walk(c)
                elif stat.S_ISREG(c.st.st_mode):
                    out.append(c)
        walk(self.root)
        return out

    def pt_name(self, d, t):
        if d is self.root:
            return b"\0"
        if t == "j":
            return d.jname
        if d.moved_to is not None:
            return d.reloc_iso
        return d.iso

    def path_table(self, dirs, t, end):
        num = {id(d): i + 1 for i, d in enumerate(dirs)}
        out = b""
        for d in dirs:
            name = self.pt_name(d, t)
            parent = self.parent_in(d, t)
            out += bytes([len(name), 0]) + struct.pack(end + "I", d.dir_lba[t]) + \
                struct.pack(end + "H", num[id(parent)]) + name
            if len(name) % 2:
                out += b"\0"
        return out

    def vd(self, kind, total, pt, root, t):
        a = self.a
        v = bytearray(BS)
        v[0] = kind
        v[1:6] = b"CD001"
        v[6] = 1
        label = (a.label or "DITTO_ISO")
        if t == "j":
            v[8:40] = "Ditto mkiso".encode("utf-16-be").ljust(32, b"\0")
            v[40:72] = label[:16].encode("utf-16-be").ljust(32, b"\0")
            v[88:91] = b"%/E"
        else:
            v[8:40] = b"DITTO MKISO".ljust(32, b" ")
            v[40:72] = label.upper()[:32].encode().ljust(32, b" ")
        v[80:88] = both32(total)
        v[120:124] = both16(1)
        v[124:128] = both16(1)
        v[128:132] = both16(BS)
        v[132:140] = both32(pt[2])
        v[140:144] = struct.pack("<I", pt[0])
        v[148:152] = struct.pack(">I", pt[1])
        v[156:190] = record(b"\0", root.dir_lba[t], root.dir_size[t], 0x02, root.st.st_mtime)
        for off in (190, 318, 446, 574):
            v[off:off + 128] = (b" " * 128) if t == "p" else (b"\0 " * 64)
        for off in (702, 739, 776):
            v[off:off + 37] = b" " * 37 if t == "p" else b"\0 " * 18 + b"\0"
        now = vtime17(self.root.st.st_mtime)
        v[813:830] = now
        v[830:847] = now
        v[847:864] = b"0" * 16 + b"\0"
        v[864:881] = b"0" * 16 + b"\0"
        v[881] = 1
        return bytes(v)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("src")
    p.add_argument("out")
    p.add_argument("--joliet", action="store_true")
    p.add_argument("--rock", action="store_true")
    p.add_argument("--relocate", action="store_true")
    p.add_argument("--split", type=int, default=0)
    p.add_argument("--label", default="")
    p.add_argument("--map", action="store_true")
    a = p.parse_args()
    if a.split and a.split % BS:
        sys.exit("mkiso: --split must be a multiple of 2048")
    b = Builder(a.src, a)
    total = b.run(a.out)
    if a.map:
        def walk(d, prefix):
            for c in d.children:
                print(f"{prefix}/{c.name}\t{c.iso.decode()}")
                if c.is_dir:
                    walk(c, f"{prefix}/{c.name}")
        walk(b.root, "")
    print(f"mkiso: {a.out}: {total} blocks", file=sys.stderr)


if __name__ == "__main__":
    main()
