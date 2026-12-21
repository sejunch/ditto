#!/usr/bin/env python3
"""fattest: checks Ditto's FAT12/16/32 driver against FAT volumes made and
read by other implementations.

    python3 tools/fattest.py build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress

Three independent parties take part:

  - QEMU's vvfat driver makes FAT12, FAT16 and floppy volumes out of a host
    directory, and with fat:rw writes the guest's changes back to it;
  - busybox mkdosfs formats FAT32;
  - tools/fatcheck.py, written from Microsoft's FAT specification, checks a
    volume (chains, cross-links, lost clusters, ".." links, long-name
    checksums, FSInfo, the clean bit) and copies its files out.

For FAT12, FAT16 and FAT32 the test

  1. reads a reference tree Ditto did not write (Korean, long, mixed-case
     and 8.3 names, cluster-boundary sizes, a 3 MB file, a directory of 120
     long names) and compares a CRC-32 of every file with the host's;
  2. runs fsstress, unmounts, mounts again and checks what it wrote;
  3. has fatcheck check the volume: it must be clean, and its free count
     must be the one Ditto reported when it mounted;
  4. compares Ditto's view of the whole volume with fatcheck's copy.

Then it reads a 1.44 MB floppy (no partition table), writes through vvfat
back to a host directory and compares the result there (QEMU 8.2's vvfat
does not carry deletions back to the host, whoever deletes, so deleting is
checked with fatcheck on the volumes above instead), and mounts a
corrupted volume: Ditto must report it, switch to read-only and keep going.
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
import fatcheck  # noqa: E402

KERNEL, INITRD, FSSTRESS = sys.argv[1:4]
failures = 0


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"fattest: FAIL: {what}")
    if detail:
        print("    " + "\n    ".join(str(detail).splitlines()[-25:]))


def ok(what):
    print(f"fattest: ok    {what}")


def make_ref(root, big=True, many=True):
    rnd = random.Random(1983)

    def put(rel, data):
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)

    put("readme.txt", b"Ditto reads FAT.\n")
    put("HELLO.TXT", b"HELLO FROM AN 8.3 NAME\n")
    put("MixedCase.Txt", b"mixed case\n")
    put("한글 이름.txt", "디토 운영체제의 한글 파일\n".encode())
    put("a very long file name with spaces and more.text", b"long\n" * 100)
    put("dots.in.the.name.tar.gz", bytes(rnd.randrange(256) for _ in range(777)))
    put("Sub Dir/nested/deeper/deepest/file.txt", b"deep\n")
    put("한글폴더/문서.txt", "문서\n".encode() * 50)
    put("empty.dat", b"")
    for n in (1, 4095, 4096, 4097, 8191, 8192, 8193, 65537):
        put(f"sizes/size-{n}.bin", bytes(rnd.randrange(256) for _ in range(n)))
    if many:
        for i in range(120):
            put(f"many/file number {i:03d}.txt", f"{i}\n".encode() * (i + 1))
    if big:
        put("big.bin", rnd.randbytes(3 * 1024 * 1024 + 123))


def host_sum(root):
    lines = []
    for d, dirs, files in os.walk(root):
        rel = os.path.relpath(d, root)
        rel = "" if rel == "." else "/" + rel
        for x in dirs:
            lines.append(f"dir {rel}/{x}")
        for x in files:
            with open(os.path.join(d, x), "rb") as f:
                data = f.read()
            lines.append(f"{zlib.crc32(data):08x} {len(data)} {rel}/{x}")
    return sorted(lines)


def ditto_sum(vm, fs, path):
    out, st = vm.run(f"{fs} sum {path}", 600)
    lines = [l for l in out.splitlines()
             if re.match(r"^([0-9a-f]{8} \d+|dir) /", l)]
    return st, sorted(lines), out


def compare(what, want, got, out=""):
    if want == got:
        ok(what)
        return
    a, b = set(want), set(got)
    detail = ["only on the host: " + l for l in sorted(a - b)[:10]]
    detail += ["only in Ditto:   " + l for l in sorted(b - a)[:10]]
    fail(what, "\n".join(detail) + ("\n" + out if out else ""))


def free_from(out):
    m = re.search(r"mounted FAT(\d+).*?(\d+) of (\d+) free", out)
    return (int(m.group(1)), int(m.group(2))) if m else (None, None)


def volume(tmp, bits):
    src = os.path.join(tmp, f"src{bits}")
    ref = os.path.join(src, "ref")
    make_ref(ref)
    shutil.copy(FSSTRESS, os.path.join(src, "fsstress"))
    img = os.path.join(tmp, f"fat{bits}.img")
    if bits in (12, 16):
        subprocess.run(["qemu-img", "convert", "-O", "raw", f"fat:{bits}:{src}", img],
                       check=True, capture_output=True)
        disks, dev, fs, base = [img], "/dev/vda1", "/mnt/fsstress", "/mnt"
    else:
        srcimg = os.path.join(tmp, "src32.img")
        subprocess.run(["qemu-img", "convert", "-O", "raw", f"fat:16:{src}", srcimg],
                       check=True, capture_output=True)
        with open(img, "wb") as f:
            f.truncate(300 << 20)
        subprocess.run(["busybox", "mkdosfs", "-n", "DITTO32", img],
                       check=True, capture_output=True)
        disks, dev, fs, base = [img, srcimg], "/dev/vda", "/src/fsstress", "/src"
    name = f"FAT{bits}"
    vm = Ditto(KERNEL, INITRD, disks)
    try:
        if bits == 32:
            vm.run("mkdir /src")
            out, st = vm.run("mount /dev/vdb1 /src")
            if st:
                return fail(f"{name}: mount the source disk", out)
        out, st = vm.run(f"mount {dev} /mnt")
        got_bits, _ = free_from(out)
        if st or got_bits != bits:
            return fail(f"{name}: mount", out)
        ok(f"{name}: mounted as FAT{got_bits}")
        if bits == 32:
            out, st = vm.run("cp -r /src/ref /mnt/ref", 600)
            if st:
                fail(f"{name}: cp -r the reference tree onto the volume", out)
        st, lines, out = ditto_sum(vm, fs, "/mnt/ref")
        who = "QEMU's vvfat" if bits != 32 else "Ditto's cp -r"
        compare(f"{name}: reads every file {who} wrote (names, sizes, CRC-32)",
                host_sum(ref), lines, out if st else "")
        out, st = vm.run(f"{fs} write /mnt fat", 600)
        if st:
            fail(f"{name}: fsstress write", out)
        vm.run("umount /mnt")
        out, st = vm.run(f"mount {dev} /mnt")
        out2, st2 = vm.run(f"{fs} verify /mnt fat", 600)
        if st or st2:
            fail(f"{name}: fsstress verify after a remount", out + "\n" + out2)
        else:
            ok(f"{name}: fsstress wrote, remounted and verified")
        for c in ("rm '/mnt/ref/a very long file name with spaces and more.text'",
                  "rm -r '/mnt/ref/Sub Dir'"):
            out, st = vm.run(c)
            if st:
                fail(f"{name}: {c}", out)
        st, whole, out = ditto_sum(vm, fs, "/mnt")
        if st:
            fail(f"{name}: read the whole volume", out)
        vm.run("umount /mnt")
        out, st = vm.run(f"mount {dev} /mnt")
        _, free = free_from(out)
        out, st = vm.run("umount /mnt")
        if st:
            fail(f"{name}: umount", out)
        if bits == 32:
            vm.run("umount /src")
    finally:
        vm.close()
    res = subprocess.run([sys.executable, fatcheck.__file__, "check", img],
                         capture_output=True, text=True)
    m = re.search(r"(\d+) free", res.stdout)
    if res.returncode:
        fail(f"{name}: fatcheck finds problems", res.stdout)
    elif not m or int(m.group(1)) != free:
        fail(f"{name}: free clusters: Ditto said {free}", res.stdout)
    else:
        ok(f"{name}: fatcheck: clean, {free} free clusters as Ditto reported")
    out_dir = os.path.join(tmp, f"out{bits}")
    subprocess.run([sys.executable, fatcheck.__file__, "extract", img, out_dir],
                   check=True)
    gone = [p for p in ("ref/a very long file name with spaces and more.text",
                        "ref/Sub Dir") if os.path.exists(os.path.join(out_dir, p))]
    if gone:
        fail(f"{name}: deleted entries are still on the volume", gone)
    compare(f"{name}: Ditto's view of the whole volume equals fatcheck's "
            "(after deleting a long name and a nested folder)",
            host_sum(out_dir), whole)
    return img


def floppy(tmp):
    src = os.path.join(tmp, "floppy")
    make_ref(src, big=False, many=False)
    img = os.path.join(tmp, "floppy.img")
    subprocess.run(["qemu-img", "convert", "-O", "raw", f"fat:12:floppy:{src}", img],
                   check=True, capture_output=True)
    fsdir = os.path.join(tmp, "fsbin")
    os.makedirs(fsdir)
    shutil.copy(FSSTRESS, fsdir)
    fsimg = os.path.join(tmp, "fsbin.img")
    subprocess.run(["qemu-img", "convert", "-O", "raw", f"fat:16:{fsdir}", fsimg],
                   check=True, capture_output=True)
    vm = Ditto(KERNEL, INITRD, [img, fsimg])
    try:
        vm.run("mkdir /src")
        vm.run("mount /dev/vdb1 /src")
        out, st = vm.run("mount /dev/vda /mnt")
        if st or "FAT12" not in out:
            return fail("floppy: mount a 1.44 MB FAT12 floppy with no partition table", out)
        st, lines, out = ditto_sum(vm, "/src/fsstress", "/mnt")
        compare("floppy: 1.44 MB FAT12 without a partition table reads back",
                host_sum(src), lines, out if st else "")
        vm.run("umount /mnt")
    finally:
        vm.close()


def writeback(tmp):
    d = os.path.join(tmp, "rw")
    os.makedirs(os.path.join(d, "sub"))
    for rel, data in (("keep.txt", b"keep\n"), ("old.txt", b"old\n"),
                      ("sub/inner.txt", b"inner\n")):
        with open(os.path.join(d, rel), "wb") as f:
            f.write(data)
    vm = Ditto(KERNEL, INITRD, drives=[f"file=fat:rw:16:{d},if=virtio,format=raw"])
    cmds = ["mount /dev/vda1 /mnt",
            "mkdir '/mnt/새 폴더'",
            "echo '안녕하세요 Ditto' > '/mnt/새 폴더/인사.txt'",
            "seq 1 30000 > '/mnt/Numbers From Ditto.txt'",
            "mv /mnt/keep.txt '/mnt/sub/Renamed Keep.txt'",
            "echo appended >> /mnt/sub/inner.txt",
            "mv /mnt/old.txt /mnt/Old.TXT",
            "cat /mnt/OLD.txt",
            "umount /mnt"]
    for c in cmds:
        out, st = vm.run(c)
        if st:
            fail(f"vvfat write-back: {c}", out)
    if not vm.poweroff():
        return fail("vvfat write-back: Ditto did not power off")
    want = {
        "새 폴더/인사.txt": "안녕하세요 Ditto\n".encode(),
        "Numbers From Ditto.txt": "".join(f"{i}\n" for i in range(1, 30001)).encode(),
        "sub/Renamed Keep.txt": b"keep\n",
        "sub/inner.txt": b"inner\nappended\n",
        "Old.TXT": b"old\n",
    }
    got = {}
    for r, _, files in os.walk(d):
        for x in files:
            p = os.path.join(r, x)
            with open(p, "rb") as f:
                got[os.path.relpath(p, d)] = f.read()
    if got == want:
        ok("vvfat write-back: QEMU's FAT driver reads what Ditto wrote "
           "(Korean folder, 169 KB file, move, append, case-only rename)")
    else:
        fail("vvfat write-back: the host directory differs",
             f"want {sorted(want)}\ngot  {sorted(got)}\n" +
             "\n".join(f"{k}: {got.get(k, b'')[:40]!r} vs {want[k][:40]!r}"
                       for k in want if got.get(k) != want[k]))


def corrupt(tmp, img):
    bad = os.path.join(tmp, "bad.img")
    shutil.copy(img, bad)
    v = fatcheck.Volume(bad)
    ck = fatcheck.Checker(v)
    ck.run()
    files = {p: (size, first) for p, attr, size, first in ck.files}
    data = bytearray(open(bad, "rb").read())

    def set_fat(c, val):
        for i in range(v.nfats):
            off = v.base + (v.reserved + i * v.fat_size) * v.bps + c * 2
            struct.pack_into("<H", data, off, val)

    def dirent(short):
        i = data.find(short)
        while i >= 0 and (i - v.base) % 32:
            i = data.find(short, i + 1)
        return i

    # a loop in big.bin's chain
    _, first = files["/ref/big.bin"]
    c2 = v.entry(v.entry(first))
    set_fat(c2, first)
    # readme.txt claims 1 MB but owns one cluster
    i = dirent(b"README  TXT")
    struct.pack_into("<I", data, i + 28, 1 << 20)
    # HELLO.TXT starts at a cluster past the end of the volume
    i = dirent(b"HELLO   TXT")
    struct.pack_into("<H", data, i + 26, 0xFFF0)
    open(bad, "wb").write(data)

    vm = Ditto(KERNEL, INITRD, [bad])
    try:
        out, st = vm.run("mount /dev/vda1 /mnt")
        if st:
            return fail("damaged volume: mount", out)
        log = []
        for c in ("cat /mnt/ref/readme.txt", "cat /mnt/ref/HELLO.TXT",
                  "cat /mnt/ref/big.bin > /dev/null", "/mnt/fsstress sum /mnt/ref",
                  "touch /mnt/after-error", "echo still-alive"):
            try:
                out, st = vm.run(c, 120)
            except RuntimeError as e:
                return fail(f"damaged volume: no answer to {c}", str(e))
            log.append((c, st, out))
        text = "\n".join(f"$ {c} [{st}]\n{o}" for c, st, o in log)
        if "panic" in text.lower():
            fail("damaged volume: the kernel panicked", text)
        elif log[-1][2].strip() != "still-alive":
            fail("damaged volume: the shell stopped answering", text)
        elif "error" not in text or log[4][1] == 0:
            fail("damaged volume: the error was not reported, or the volume "
                 "stayed writable", text)
        else:
            ok("damaged volume (chain loop, short chain, cluster past the end): "
               "reported, now read-only, no hang")
        vm.run("umount /mnt")
    finally:
        vm.close()


def main():
    for tool in ("qemu-img", "busybox"):
        if not shutil.which(tool):
            print(f"fattest: skipped, {tool} is missing")
            return 0
    tmp = tempfile.mkdtemp(prefix="fattest-")
    try:
        imgs = {b: volume(tmp, b) for b in (12, 16, 32)}
        floppy(tmp)
        writeback(tmp)
        if imgs.get(16):
            corrupt(tmp, imgs[16])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"fattest: {'ok' if not failures else f'{failures} failures'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
