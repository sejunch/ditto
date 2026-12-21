#!/usr/bin/env python3
"""ntfstest: checks Ditto's NTFS driver (read-only).

    python3 tools/ntfstest.py build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress

No NTFS implementation is installed on the build host (no ntfs-3g, no
mkntfs, no Linux kernel), so the volumes come from tools/mkntfs.py and
are cross-checked with tools/ntfsls.py, both written from the format's
published description independently of the kernel driver.  Neither has
been checked against Windows; that is said in the README too.

Volumes:

  A  4 KiB clusters, long and 8.3 names, a Korean label, LZNT1-compressed
     files, sparse files, scattered files, a file whose runs fill an
     attribute list and extension records, hard links, symbolic links
     (relative and absolute), junctions at two depths, a WSL symlink, an
     EFS-flagged file, and directories as B-trees three levels deep;
  B  512-byte clusters, POSIX names only, a fragmented MFT, compression
     units of 8 KiB, sizes around every cluster and record edge, and a
     directory of 3000 names in a B-tree grown the natural way;
  C  64 KiB clusters: index blocks smaller than a cluster.

For each, Ditto must show the same tree as the host's (names, sizes,
CRC-32, link targets) and as ntfsls, the host's modification times,
case-insensitive and short-name lookups, link counts, sparse and
compressed block counts, free space as mkntfs left it, and refuse writes.

Then damaged volumes: a torn MFT record, a broken first MFT record (read
through $MFTMirr), a broken boot sector (its backup), a run outside the
volume, a stale directory entry, an index B-tree that points back at
itself, and a volume Windows left dirty: each reported, nothing hangs.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dittovm import Ditto  # noqa: E402
import mkntfs  # noqa: E402
import ntfsls  # noqa: E402

KERNEL, INITRD, FSSTRESS = sys.argv[1:4]
TOOLS = os.path.dirname(os.path.abspath(__file__))
failures = 0


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"ntfstest: FAIL: {what}")
    if detail:
        lines = str(detail).splitlines()
        if not os.environ.get("NTFSTEST_VERBOSE"):
            lines = lines[-25:]
        print("    " + "\n    ".join(lines))


def ok(what):
    print(f"ntfstest: ok    {what}")


def make_ref(root, variant):
    import random
    rnd = random.Random(2026)

    def put(rel, data, mtime=None):
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
        if mtime:
            os.utime(p, (mtime, mtime))

    put("readme.txt", b"Ditto reads NTFS.\n", 1700000000)
    put("MixedCase.Txt", b"mixed case\n")
    put("한글 이름.txt", "디토 운영체제의 한글 파일\n".encode())
    put("한글폴더/열다섯 글자를 훌쩍 넘는 아주 긴 한글 파일 이름.txt", "문서\n".encode() * 50)
    put("Long File Name With Spaces.document", b"long\n" * 300)
    put("c" * 255, b"the longest name NTFS holds\n")
    put("emoji 🎉 name.txt", b"a surrogate pair in the name\n")
    put("Sub Dir/nested/deeper/deepest/file.txt", b"deep\n")
    put("empty.dat", b"")
    os.makedirs(os.path.join(root, "empty dir"))
    for n in (1, 511, 512, 513, 600, 601, 1023, 1024, 1025, 4095, 4096, 4097, 65535, 65536,
              65537, 131073):
        put(f"sizes/size-{n}.bin", bytes(rnd.randrange(256) for _ in range(n)))
    if variant == "A":
        put("big.bin", rnd.randbytes(3 * 1024 * 1024 + 321))
        put("text.log", b"".join(b"line %d of a log that compresses well\n" % i for i in range(30000)))
        put("mixed.cmp", rnd.randbytes(70000) + b"z" * 200000 + bytes(140000) + rnd.randbytes(5000))
        put("scattered.bin", rnd.randbytes(300 * 1024))
        put("listed.bin", rnd.randbytes(600 * 1024))
        put("sparse.img", b"head" + bytes(9 * 1024 * 1024) + b"tail" * 1000 + bytes(2 * 1024 * 1024))
        put("secret.efs", b"not really encrypted\n" * 100)
        for i in range(250):
            put(f"many/file {i:04d}.txt", f"{i}\n".encode() * (i % 50 + 1))
        os.link(os.path.join(root, "readme.txt"), os.path.join(root, "Sub Dir/readme link.txt"))
        os.symlink("readme.txt", os.path.join(root, "link-to-readme"))
        os.symlink("../../MixedCase.Txt", os.path.join(root, "Sub Dir/nested/up two"))
        os.symlink("/Sub Dir/nested/deeper", os.path.join(root, "Sub Dir/absolute"))
    elif variant == "B":
        put("text.log", b"".join(b"line %d of a log\n" % i for i in range(20000)))
        put("big.bin", rnd.randbytes(1024 * 1024 + 7))
        for i in range(3000):
            put(f"thousands/name-{i:05d}-{'x' * (i % 40)}.txt", f"{i}\n".encode())
    else:
        put("big.bin", rnd.randbytes(2 * 1024 * 1024 + 5))
        for i in range(400):
            put(f"many/file {i:04d}.txt", f"{i}\n".encode() * 3)


VOLUMES = {
    "A": dict(size=96, cluster=4096, label="디토 NTFS",
              opts=["--dos", "--compress", "text.log", "--compress", "mixed.cmp",
                    "--sparse", "sparse.img", "--frag", "scattered.bin", "--attrlist", "listed.bin",
                    "--encrypt", "secret.efs",
                    "--junction", "Documents and Settings=C:\\Users",
                    "--junction", "Sub Dir/nested/to deeper=C:\\Sub Dir\\nested\\deeper",
                    "--lxlink", "wsl-link=readme.txt", "--node-entries", "6"]),
    "B": dict(size=64, cluster=512, label="B", opts=["--frag-mft", "--compress", "text.log"]),
    "C": dict(size=128, cluster=65536, label="C", opts=[]),
}


def host_sum(root, extra=()):
    lines = []
    for d, dirs, files in os.walk(root):
        rel = os.path.relpath(d, root)
        rel = "" if rel == "." else "/" + rel
        for x in list(dirs):
            p = os.path.join(d, x)
            if os.path.islink(p):
                dirs.remove(x)
                files.append(x)
                continue
            lines.append(f"dir {rel}/{x}")
        for x in files:
            p = os.path.join(d, x)
            if os.path.islink(p):
                t = os.readlink(p)
                if t.startswith("/"):
                    depth = rel.count("/")
                    t = "../" * depth + t[1:]
                lines.append(f"link {rel}/{x} -> {t}")
                continue
            with open(p, "rb") as f:
                data = f.read()
            lines.append(f"{zlib.crc32(data):08x} {len(data)} {rel}/{x}")
    return sorted(lines + list(extra))


def ntfsls_sum(img):
    vol = ntfsls.Vol(img)
    lines = []
    for kind, path, x in ntfsls.walk(vol):
        if kind == "dir":
            lines.append(f"dir {path}")
        elif kind == "link":
            lines.append(f"link {path} -> {x}")
        else:
            try:
                data = vol.stream(x)
            except Exception:
                continue
            lines.append(f"{zlib.crc32(data):08x} {len(data)} {path}")
    return sorted(lines)


def ditto_sum(vm, path):
    out, st = vm.run(f"/t/fsstress sum {path}", 600)
    out = re.sub(r"ntfs: \S+: [^\n]*", "", out)
    lines = [l for l in out.splitlines() if re.match(r"^([0-9a-f]{8} \d+|dir|link) /", l)]
    return st, sorted(lines), out


def compare(what, want, got, out=""):
    if want == got:
        ok(what)
        return True
    a, b = set(want), set(got)
    detail = ["only on the host: " + l for l in sorted(a - b)[:10]]
    detail += ["only in Ditto:    " + l for l in sorted(b - a)[:10]]
    fail(what, "\n".join(detail) + ("\n" + out[-1500:] if out else ""))
    return False


def tools_disk(tmp):
    """A small ext2 disk holding the static fsstress, mounted at /t."""
    d = os.path.join(tmp, "tools")
    os.makedirs(d, exist_ok=True)
    shutil.copy(FSSTRESS, os.path.join(d, "fsstress"))
    img = os.path.join(tmp, "tools.img")
    subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-d", d, img, "8M"], check=True, capture_output=True)
    return img


def mkntfs_run(img, src, v, extra=()):
    cmd = [sys.executable, os.path.join(TOOLS, "mkntfs.py"), img, str(v["size"]), "--from", src,
           "--cluster", str(v["cluster"]), "--label", v["label"]] + v["opts"] + list(extra)
    out = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    m = re.search(r"(\d+) clusters of (\d+) bytes, (\d+) free", out)
    return int(m.group(1)), int(m.group(3))


def boot(tmp, img, tools):
    vm = Ditto(KERNEL, INITRD, [tools, img])
    vm.run("mkdir -p /t /mnt")
    vm.run("mount /dev/vda /t")
    return vm


def check_volume(tmp, name, tools):
    v = VOLUMES[name]
    src = os.path.join(tmp, f"src{name}")
    os.makedirs(src)
    make_ref(src, name)
    img = os.path.join(tmp, f"{name}.img")
    clusters, free = mkntfs_run(img, src, v)
    extra = []
    if name == "A":
        extra = ["link /Documents and Settings -> Users",
                 "link /Sub Dir/nested/to deeper -> ../../Sub Dir/nested/deeper",
                 "link /wsl-link -> readme.txt"]
    want = host_sum(src, extra)
    tag = f"{name} ({v['cluster']}-byte clusters)"
    ls_view = ntfsls_sum(img)
    if name == "A":
        ls_cmp = [l for l in want if not l.endswith("/secret.efs")]
        ls_view = [l for l in ls_view if not l.endswith("/secret.efs")]
    else:
        ls_cmp = want
    compare(f"{tag}: ntfsls, read separately on the host, sees the host's tree", ls_cmp, ls_view)
    vm = boot(tmp, img, tools)
    try:
        out, st = vm.run("mount /dev/vdb /mnt")
        if st or "read-only" not in out or f'"{v["label"]}"' not in out:
            return fail(f"{tag}: mount", out)
        ok(f"{tag}: mounted read-only, label read")
        st, got, out = ditto_sum(vm, "/mnt")
        if name == "A":
            # The EFS file lists but can't be read: fsstress reports it.
            if "secret.efs" not in out:
                fail("A: the EFS-flagged file is listed", out[-800:])
            got = [l for l in got if not l.endswith("/secret.efs")]
            want_cmp = [l for l in want if not l.endswith("/secret.efs")]
        else:
            want_cmp = want
        compare(f"{tag}: every name, size, CRC-32 and link target as the host has them",
                want_cmp, got, out if st and name != "A" else "")

        out, _ = vm.run("stat -c '%Y' /mnt/readme.txt")
        if out.strip() == "1700000000":
            ok(f"{tag}: modification time read back")
        else:
            fail(f"{tag}: modification time", out)
        out, st = vm.run("cat /mnt/README.TXT /mnt/mixedcase.txt /mnt/SUB\\ DIR/Nested/DEEPER/deepest/File.txt")
        if st == 0 and out.splitlines() == ["Ditto reads NTFS.", "mixed case", "deep"]:
            ok(f"{tag}: names found without regard to case")
        else:
            fail(f"{tag}: case-insensitive lookups", out)
        out, st = vm.run("df -k /mnt | tail -1")
        f = out.split()
        if len(f) >= 4 and int(f[1]) == clusters * v["cluster"] // 1024 and \
                int(f[3]) == free * v["cluster"] // 1024:
            ok(f"{tag}: df shows the size and free space mkntfs left")
        else:
            fail(f"{tag}: df", f"{out}\nwant {clusters * v['cluster'] // 1024} total, "
                 f"{free * v['cluster'] // 1024} free")
        refused = []
        for c in ("touch /mnt/new", "sh -c 'echo x > /mnt/readme.txt'", "mkdir /mnt/d",
                  "rm /mnt/readme.txt", "mv /mnt/readme.txt /mnt/r2"):
            o, s2 = vm.run(c)
            refused.append(s2 != 0)
        out, st = vm.run("ls /mnt/new /mnt/d /mnt/r2; cat /mnt/readme.txt")
        if all(refused) and out.rstrip().endswith("Ditto reads NTFS."):
            ok(f"{tag}: writes refused, nothing changed (read-only)")
        else:
            fail(f"{tag}: writes refused", f"{refused}\n{out}")

        if name == "A":
            out, st = vm.run("cat /mnt/LONGFI~1.DOC | head -1; ls /mnt | grep -c '~'")
            if out.splitlines()[:2] == ["long", "0"]:
                ok("A: an 8.3 short name finds the file, and listings don't show short names")
            else:
                fail("A: short names", out)
            out, st = vm.run("stat -c '%i %h' /mnt/readme.txt '/mnt/Sub Dir/readme link.txt'")
            ls_ = out.split("\n")
            if len(ls_) >= 2 and ls_[0] == ls_[1] and ls_[0].endswith(" 2"):
                ok("A: hard links: one inode, link count 2")
            else:
                fail("A: hard links", out)
            out, st = vm.run("stat -c '%s %b' /mnt/sparse.img /mnt/text.log /mnt/big.bin")
            rows = [list(map(int, l.split())) for l in out.splitlines() if l.strip()]
            if len(rows) == 3 and rows[0][1] * 512 < 64 * 1024 and rows[1][1] * 512 < rows[1][0] // 2 \
                    and rows[2][1] * 512 >= rows[2][0]:
                ok("A: sparse and compressed files take fewer blocks than their size")
            else:
                fail("A: block counts", out)
            out, st = vm.run("cat /mnt/secret.efs")
            if st and ("허가 거부" in out or "Permission denied" in out or "권한" in out):
                ok("A: an EFS-encrypted file says permission denied, with a message")
            else:
                fail("A: EFS file", out)
            out, st = vm.run("ls /mnt/many | wc -l; ls -la /mnt/many/file\\ 0123.txt /mnt/MANY/FILE\\ 0249.TXT")
            if out.splitlines()[0].strip() == "250" and st == 0:
                ok("A: a directory in a three-level B-tree: listed whole, found by name")
            else:
                fail("A: deep B-tree", out)
            out, st = vm.run("cat '/mnt/Sub Dir/nested/to deeper/deepest/file.txt' '/mnt/Sub Dir/absolute/deepest/file.txt'")
            if out.splitlines() == ["deep", "deep"]:
                ok("A: a junction and an absolute symlink lead where Windows would, relative to the mount")
            else:
                fail("A: junction paths", out)
        if name == "B":
            out, st = vm.run("ls /mnt/thousands | wc -l; cat /mnt/thousands/NAME-02999-" + "X" * (2999 % 40) + ".TXT")
            if out.splitlines() == ["3000", "2999"]:
                ok("B: 3000 names in one directory: listed whole, found by name")
            else:
                fail("B: big directory", out)
        out, st = vm.run("umount /mnt && echo gone")
        if "gone" not in out:
            fail(f"{tag}: umount", out)
    finally:
        vm.close()
    return img


def patch_record(img, n, fn):
    """Call fn(record bytes, without fixups) and write the record back with fixups."""
    vol = ntfsls.Vol(img)
    pos = vol.record_pos(n)
    data = bytearray(open(img, "rb").read())
    rec = ntfsls.fixup(bytearray(data[pos:pos + vol.rec]))
    fn(rec)
    mkntfs.fixup(rec)
    data[pos:pos + vol.rec] = rec
    open(img, "wb").write(data)


def recno_of(img, path):
    vol = ntfsls.Vol(img)
    n = 5
    for part in path.split("/"):
        for name, ns, ref, _ in vol.entries(n):
            if name == part:
                n = ref & ((1 << 48) - 1)
                break
        else:
            raise KeyError(path)
    return n


def first_attr(rec, type_):
    p = struct.unpack_from("<H", rec, 20)[0]
    while True:
        t, ln = struct.unpack_from("<II", rec, p)
        if t == type_:
            return p
        p += ln


def damaged(tmp, base, tools):
    cases = []

    # 1. a torn record: one sector's last bytes don't match the update sequence
    a = os.path.join(tmp, "torn.img")
    shutil.copy(base, a)
    vol = ntfsls.Vol(a)
    n = recno_of(a, "big.bin")
    data = bytearray(open(a, "rb").read())
    data[vol.record_pos(n) + 510] ^= 0x55
    open(a, "wb").write(data)
    cases.append(("a torn MFT record", a, "cat /mnt/big.bin > /dev/null; cat /mnt/readme.txt",
                  ["torn write", "Ditto reads NTFS."]))

    # 2. the first MFT record damaged: read $MFT's runs from $MFTMirr
    b = os.path.join(tmp, "mirr.img")
    shutil.copy(base, b)
    vol = ntfsls.Vol(b)
    data = bytearray(open(b, "rb").read())
    data[vol.mft_lcn * vol.cs:vol.mft_lcn * vol.cs + 4] = b"BAAD"
    open(b, "wb").write(data)
    cases.append(("the first MFT record broken", b, "cat /mnt/readme.txt",
                  ["trying $MFTMirr", "Ditto reads NTFS."]))

    # 3. the boot sector broken: its backup in the last sector
    c = os.path.join(tmp, "boot.img")
    shutil.copy(base, c)
    data = bytearray(open(c, "rb").read())
    data[11:13] = b"\x00\x00"
    open(c, "wb").write(data)
    cases.append(("the boot sector broken", c, "cat /mnt/readme.txt",
                  ["using its backup", "Ditto reads NTFS."]))

    # 4. a run pointing outside the volume
    d = os.path.join(tmp, "run.img")
    shutil.copy(base, d)
    n = recno_of(d, "scattered.bin")

    def far(rec):
        p = first_attr(rec, 0x80)
        ro = struct.unpack_from("<H", rec, p + 32)[0]
        h = rec[p + ro]
        lb, ob = h & 15, h >> 4
        rec[p + ro + 1 + lb:p + ro + 1 + lb + ob] = ((1 << (8 * ob - 1)) - 1).to_bytes(ob, "little")
    patch_record(d, n, far)
    cases.append(("a run outside the volume", d, "cat /mnt/scattered.bin > /dev/null; cat /mnt/readme.txt",
                  ["outside the volume", "Ditto reads NTFS."]))

    # 5. a stale entry: the record's sequence number moved on
    e = os.path.join(tmp, "stale.img")
    shutil.copy(base, e)
    n = recno_of(e, "MixedCase.Txt")
    patch_record(e, n, lambda rec: struct.pack_into("<H", rec, 16, 77))
    cases.append(("a stale directory entry", e, "cat /mnt/MixedCase.Txt; cat /mnt/readme.txt",
                  ["is stale", "Ditto reads NTFS."]))

    # 6. an index block whose subnodes point back at itself
    f = os.path.join(tmp, "loop.img")
    shutil.copy(base, f)
    vol = ntfsls.Vol(f)
    n = recno_of(f, "many")
    _, attrs = vol.all_attrs(n)
    ia = [x for x in attrs if x["type"] == 0xA0][0]
    data = bytearray(open(f, "rb").read())
    clusters = [c for lcn, k in ia["runs"] for c in range(lcn, lcn + k)]
    per = vol.idx // vol.cs
    looped = False
    for bi in range(len(clusters) // per):
        pos = clusters[bi * per] * vol.cs
        blk = ntfsls.fixup(bytearray(data[pos:pos + vol.idx]))
        if blk[:4] != b"INDX" or not blk[24 + 12] & 1:
            continue
        own = struct.unpack_from("<q", blk, 16)[0]
        eo, tot = struct.unpack_from("<II", blk, 24)
        p = 24 + eo
        while p < 24 + tot:
            ln, kl, fl = struct.unpack_from("<HHH", blk, p + 8)
            if fl & 1:
                struct.pack_into("<q", blk, p + ln - 8, own)
            if fl & 2:
                break
            p += ln
        mkntfs.fixup(blk)
        data[pos:pos + vol.idx] = blk
        looped = True
        break
    assert looped, "no inner index node to loop"
    open(f, "wb").write(data)
    cases.append(("an index B-tree that loops", f,
                  "ls /mnt/many/zzz-missing; ls /mnt/many > /dev/null; cat /mnt/readme.txt",
                  ["levels (a loop?)", "Ditto reads NTFS."]))

    # 7. Windows didn't shut down cleanly
    g = os.path.join(tmp, "dirty.img")
    src = os.path.join(tmp, "srcdirty")
    os.makedirs(src)
    with open(os.path.join(src, "readme.txt"), "wb") as fh:
        fh.write(b"Ditto reads NTFS.\n")
    mkntfs_run(g, src, dict(size=16, cluster=4096, label="dirty", opts=["--dirty"]))
    cases.append(("a volume Windows left dirty", g, "cat /mnt/readme.txt",
                  ["didn't shut this volume down cleanly", "Ditto reads NTFS."]))

    for what, img, cmd, needles in cases:
        vm = boot(tmp, img, tools)
        try:
            out1, st = vm.run("mount /dev/vdb /mnt")
            out2, _ = vm.run(cmd, 60)
            out3, _ = vm.run("dmesg | grep ntfs | tail -8")
            text = out1 + out2 + out3
            missing = [x for x in needles if x not in text]
            if st == 0 and not missing:
                ok(f"damaged: {what}: reported, the rest still reads, no hang")
            else:
                fail(f"damaged: {what}", f"missing {missing}\n{text}")
        except RuntimeError as ex:
            fail(f"damaged: {what}: no answer (a hang?)", str(ex))
        finally:
            vm.close()


def main():
    tmp = tempfile.mkdtemp(prefix="ntfstest.")
    try:
        tools = tools_disk(tmp)
        base = None
        for name in ("A", "B", "C"):
            img = check_volume(tmp, name, tools)
            if name == "A":
                base = img
        if base:
            damaged(tmp, base, tools)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("ntfstest: " + ("ok" if not failures else f"{failures} failures"))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
