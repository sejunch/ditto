#!/usr/bin/env python3
"""isotest: checks Ditto's ISO 9660 driver.

    python3 tools/isotest.py build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress

The images come from tools/mkiso.py, written from ECMA-119, Joliet and
RRIP/SUSP independently of the kernel driver. For each kind of volume
Ditto runs fsstress's "sum" over the mounted disc and the result must
equal the same listing made on the host from the source directory:

  - Rock Ridge + Joliet, with deep directories relocated (CL/PL/RE),
    files stored as several extents, long symlink targets and long names
    in continuation areas (CE): names, every byte (CRC-32), modes, link
    counts, owners and symlink targets;
  - Joliet only: Unicode names (Korean), contents;
  - plain ISO 9660 (8.3 names): names shown in lower case, contents,
    lookups that ignore case.

It also checks that the volume is read-only, that a script on the disc
runs, and that a damaged disc is reported without hanging the system.
"""
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dittovm import Ditto  # noqa: E402

KERNEL, INITRD, FSSTRESS = sys.argv[1:4]
MKISO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "mkiso.py")
failures = 0


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"isotest: FAIL: {what}")
    if detail:
        print("    " + "\n    ".join(str(detail).splitlines()[-25:]))


def ok(what):
    print(f"isotest: ok    {what}")


def put(root, rel, data, mode=0o644):
    p = os.path.join(root, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data)
    os.chmod(p, mode)


def unix_tree(root):
    r = random.Random(9660)
    put(root, "README.TXT", b"Ditto reads CDs.\n")
    put(root, "한글 이름.txt", "디토 운영체제의 한글 파일\n".encode())
    put(root, "a very long file name with spaces and more characters.text", b"long\n" * 100)
    put(root, "MixedCase.Name", b"mixed\n")
    put(root, "secret.bin", b"x" * 10, 0o600)
    put(root, "run.sh", b"#!/bin/sh\necho ran-from-cd\n", 0o755)
    put(root, "empty", b"")
    put(root, "x" * 230, b"a name of 230 characters\n")
    for n in (1, 2047, 2048, 2049, 4096, 65537):
        put(root, f"sizes/size-{n}.bin", r.randbytes(n))
    for i in range(150):
        put(root, f"many/file number {i:03d}.txt", f"{i}\n".encode() * (i + 1))
    put(root, "big.bin", r.randbytes(3 * 1024 * 1024 + 99))
    deep = "deep/" + "/".join(f"level{i}" for i in range(1, 13))
    put(root, deep + "/bottom.txt", b"bottom\n")
    put(root, "deep/level1/level2/level3/level4/level5/level6/level7/level8/side.txt", b"side\n")
    os.symlink("README.TXT", os.path.join(root, "link-rel"))
    os.symlink("/etc/passwd", os.path.join(root, "link-abs"))
    os.symlink("../sizes/size-1.bin", os.path.join(root, "many/link-up"))
    os.symlink("a/" + "b" * 220 + "/c", os.path.join(root, "link-long"))
    os.link(os.path.join(root, "README.TXT"), os.path.join(root, "hardlink.txt"))
    shutil.copy(FSSTRESS, os.path.join(root, "fsstress"))
    os.chmod(os.path.join(root, "fsstress"), 0o755)


def joliet_tree(root):
    r = random.Random(1)
    put(root, "한글 폴더/문서 하나.txt", "문서\n".encode() * 40)
    put(root, "Mixed Case Name.Text", b"mixed\n")
    put(root, "sixty-four characters long name ........................ x.txt"[:64], b"64\n")
    for n in (0, 1, 2048, 70000):
        put(root, f"sizes/size {n}.bin", r.randbytes(n))
    put(root, "fsstress", open(FSSTRESS, "rb").read(), 0o755)


def plain_tree(root):
    r = random.Random(2)
    put(root, "README.TXT", b"plain iso\n")
    put(root, "NOEXT", b"no extension\n")
    put(root, "DATA/FILE1.BIN", r.randbytes(5000))
    put(root, "DATA/SUB/DEEP/X.TXT", b"deep\n")
    put(root, "FSSTRESS", open(FSSTRESS, "rb").read(), 0o755)


def host_sum(root, full, lower=False):
    lines = []
    for d, dirs, files in os.walk(root):
        rel = os.path.relpath(d, root)
        rel = "" if rel == "." else "/" + rel
        if lower:
            rel = rel.lower()
        for x in dirs + files:
            p = os.path.join(d, x)
            name = f"{rel}/{x.lower() if lower else x}"
            st = os.lstat(p)
            if os.path.islink(p):
                lines.append(f"link {name} -> {os.readlink(p)}")
                continue
            if full:
                lines.append(f"meta {name} {st.st_mode & 0o7777:o} {st.st_nlink} "
                             f"{st.st_uid} {st.st_gid}")
            if os.path.isdir(p):
                lines.append(f"dir {name}")
            else:
                data = open(p, "rb").read()
                lines.append(f"{zlib.crc32(data):08x} {len(data)} {name}")
    return sorted(lines)


def ditto_sum(vm, fs, path, full):
    out, st = vm.run(f"{fs} sum {path}" + (" full" if full else ""), 600)
    lines = [l for l in out.splitlines()
             if re.match(r"^([0-9a-f]{8} \d+|dir|meta|link) /", l)]
    return st, sorted(lines), out


def compare(what, want, got, out=""):
    if want == got:
        ok(what)
        return
    a, b = set(want), set(got)
    detail = ["only on the host: " + l for l in sorted(a - b)[:10]]
    detail += ["only in Ditto:   " + l for l in sorted(b - a)[:10]]
    fail(what, "\n".join(detail) + ("\n" + out[-1500:] if out else ""))


def mkiso(src, out, *opts):
    subprocess.run([sys.executable, MKISO, *opts, src, out], check=True, capture_output=True)


def rock(tmp):
    src = os.path.join(tmp, "rock")
    unix_tree(src)
    img = os.path.join(tmp, "rock.iso")
    mkiso(src, img, "--rock", "--joliet", "--relocate", "--split", str(1 << 20),
          "--label", "디토 CD")
    vm = Ditto(KERNEL, INITRD, [img])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        if st or "Rock Ridge" not in out:
            return fail("Rock Ridge: mount (the type found by itself)", out)
        ok("Rock Ridge: mounted: " + out.split(": ", 2)[-1].strip())
        st, lines, out = ditto_sum(vm, "/mnt/fsstress", "/mnt", True)
        lines = [l for l in lines if "/rr_moved" not in l]
        compare("Rock Ridge: names, contents, modes, link counts, owners, symlinks "
                "(deep folders relocated, files in 4 extents, CE areas)",
                host_sum(src, True), lines, out if st else "")
        out, st = vm.run("/mnt/run.sh")
        if st or out.strip() != "ran-from-cd":
            fail("Rock Ridge: run a script from the disc", out)
        else:
            ok("Rock Ridge: a script on the disc runs")
        out, st = vm.run("cat /mnt/link-rel")
        if out.strip() != "Ditto reads CDs.":
            fail("Rock Ridge: follow a symlink on the disc", out)
        for c in ("touch /mnt/new", "rm /mnt/README.TXT", "mkdir /mnt/d"):
            out, st = vm.run(c)
            if st == 0:
                fail(f"Rock Ridge: '{c}' should fail on a read-only disc", out)
                break
        else:
            ok("Rock Ridge: the disc is read-only (create, remove, mkdir refused)")
        out, st = vm.run("mount -o remount,rw /mnt")
        vm.run("umount /mnt")
    finally:
        vm.close()
    return img


def joliet(tmp):
    src = os.path.join(tmp, "joliet")
    joliet_tree(src)
    img = os.path.join(tmp, "joliet.iso")
    mkiso(src, img, "--joliet", "--label", "한글 라벨")
    vm = Ditto(KERNEL, INITRD, [img])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        if st or "Joliet" not in out or "한글 라벨" not in out:
            return fail("Joliet: mount, with its Korean label", out)
        ok("Joliet: mounted with the Korean label")
        st, lines, out = ditto_sum(vm, "/mnt/fsstress", "/mnt", False)
        compare("Joliet: Unicode names and contents", host_sum(src, False), lines,
                out if st else "")
        out, st = vm.run("cat '/mnt/MIXED CASE NAME.TEXT'")
        if st or out.strip() != "mixed":
            fail("Joliet: lookups ignore case, as on Windows", out)
        else:
            ok("Joliet: lookups ignore case, as on Windows")
        vm.run("umount /mnt")
    finally:
        vm.close()


def plain(tmp):
    src = os.path.join(tmp, "plain")
    plain_tree(src)
    img = os.path.join(tmp, "plain.iso")
    mkiso(src, img)
    vm = Ditto(KERNEL, INITRD, [img])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        if st or "ISO 9660 names" not in out:
            return fail("plain: mount", out)
        st, lines, out = ditto_sum(vm, "/mnt/fsstress", "/mnt", False)
        compare("plain ISO 9660: 8.3 names in lower case, ';1' removed, contents",
                host_sum(src, False, lower=True), lines, out if st else "")
        out, st = vm.run("cat /mnt/ReadMe.Txt /mnt/data/sub/DEEP/x.txt")
        if st or out.split() != ["plain", "iso", "deep"]:
            fail("plain ISO 9660: lookups ignore case", out)
        else:
            ok("plain ISO 9660: lookups ignore case")
        vm.run("umount /mnt")
    finally:
        vm.close()


def damaged(tmp, img):
    bad = os.path.join(tmp, "bad.iso")
    data = bytearray(open(img, "rb").read())
    # the PVD's root, then the first record past "." and ".." in it
    root = struct.unpack_from("<I", data, 16 * 2048 + 156 + 2)[0] * 2048
    i = root
    for _ in range(2):
        i += data[i]
    data[i] = 20            # shorter than any directory record can be
    # every continuation area now points past the end of the disc
    j = 0
    while True:
        j = data.find(b"CE\x1c\x01", j + 1)
        if j < 0:
            break
        struct.pack_into("<I", data, j + 4, 0x7FFFFFF0)
        struct.pack_into(">I", data, j + 8, 0x7FFFFFF0)
    open(bad, "wb").write(data)
    vm = Ditto(KERNEL, INITRD, [bad])
    try:
        log = []
        for c in ("mount /dev/vda /mnt", "ls /mnt", "cat /mnt/README.TXT",
                  "ls /mnt/many | wc -l", "echo still-alive"):
            try:
                out, st = vm.run(c, 120)
            except RuntimeError as e:
                return fail(f"damaged disc: no answer to {c}", str(e))
            log.append((c, st, out))
        text = "\n".join(f"$ {c} [{st}]\n{o}" for c, st, o in log)
        if "panic" in text.lower() or log[-1][2].strip() != "still-alive":
            fail("damaged disc: the system stopped answering", text)
        elif "bad directory record" not in text:
            fail("damaged disc: the bad record was not reported", text)
        else:
            ok("damaged disc (a 20-byte directory record, continuation areas past the end): "
               "reported, no hang")
    finally:
        vm.close()


def main():
    tmp = tempfile.mkdtemp(prefix="isotest-")
    try:
        img = rock(tmp)
        joliet(tmp)
        plain(tmp)
        if img:
            damaged(tmp, img)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"isotest: {'ok' if not failures else f'{failures} failures'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
