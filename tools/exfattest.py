#!/usr/bin/env python3
"""exfattest: checks Ditto's exFAT driver.

    python3 tools/exfattest.py build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress

No exFAT implementation is installed on the build host (no exfatprogs, no
Linux kernel to mount with), so the two other parties here are written
from Microsoft's exFAT specification for this test, independently of the
kernel driver: tools/mkexfat.py formats and fills volumes, and
tools/exfatcheck.py checks them and copies their files out.

Volumes:

  A  4 KiB clusters, contiguous ("no FAT chain") files and directories as
     Windows writes them, times recorded at UTC-5, a Korean label, and a
     file whose valid data length is shorter than its size;
  B  512-byte clusters, every other file and directory in a scattered FAT
     chain, times recorded at UTC+9;
  C  128 KiB clusters.

For each, Ditto must read every file (names, sizes, CRC-32) as the host
has them, give back the host's modification times whatever offset they
were written with, find names without regard to case, and, after
fsstress, appends that turn a contiguous file into a chain, a case-only
rename, a move, and deletions, leave a volume exfatcheck calls clean, with
the free count Ditto reports, and whose files are what Ditto showed.

Then: a full volume (ENOSPC, then deleting gives everything back), a boot
region with a broken checksum (mounted from the backup, read-only), and a
damaged volume (a chain that leaves the volume, a contiguous file past
the end, a broken entry set checksum): Ditto must report it, go read-only and keep working.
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
import exfatcheck  # noqa: E402

KERNEL, INITRD, FSSTRESS = sys.argv[1:4]
TOOLS = os.path.dirname(os.path.abspath(__file__))
failures = 0


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"exfattest: FAIL: {what}")
    if detail:
        keep = None if os.environ.get("EXFATTEST_VERBOSE") else -25
        print("    " + "\n    ".join(str(detail).splitlines()[-25 if keep else 0:]))


def ok(what):
    print(f"exfattest: ok    {what}")


def make_ref(root, big=True):
    import random
    rnd = random.Random(2026)

    def put(rel, data, mtime=None):
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
        if mtime:
            os.utime(p, (mtime, mtime))

    put("readme.txt", b"Ditto reads exFAT.\n", 1700000000)
    put("MixedCase.Txt", b"mixed case\n")
    put("한글 이름.txt", "디토 운영체제의 한글 파일\n".encode())
    put("한글폴더/열다섯 글자를 훌쩍 넘는 아주 긴 한글 파일 이름.txt", "문서\n".encode() * 50)
    put("a" * 15 + ".txt", b"fifteen and more\n")
    put("b" * 15, b"exactly fifteen units\n")
    put("c" * 255, b"the longest name exFAT holds\n")
    put("emoji 🎉 name.txt", b"a surrogate pair in the name\n")
    put("Sub Dir/nested/deeper/deepest/file.txt", b"deep\n")
    put("empty.dat", b"")
    put("vdl.bin", b"V" * 5000 + bytes(20000))
    for n in (1, 511, 512, 513, 4095, 4096, 4097, 131071, 131072, 131073):
        put(f"sizes/size-{n}.bin", bytes(rnd.randrange(256) for _ in range(n)))
    for i in range(150):
        put(f"many/file number {i:03d}.txt", f"{i}\n".encode() * (i + 1))
    if big:
        put("big.bin", rnd.randbytes(5 * 1024 * 1024 + 321))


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
    lines = [l for l in out.splitlines() if re.match(r"^([0-9a-f]{8} \d+|dir) /", l)]
    return st, sorted(lines), out


def compare(what, want, got, out=""):
    if want == got:
        ok(what)
        return True
    a, b = set(want), set(got)
    detail = ["only on the host: " + l for l in sorted(a - b)[:10]]
    detail += ["only in Ditto:   " + l for l in sorted(b - a)[:10]]
    fail(what, "\n".join(detail) + ("\n" + out if out else ""))
    return False


def free_from(out):
    m = re.search(r"exfat: \S+: mounted.*?(\d+) of (\d+) free", out)
    return int(m.group(1)) if m else None


def mkexfat(img, size_mb, *args):
    r = subprocess.run([sys.executable, os.path.join(TOOLS, "mkexfat.py"), img, str(size_mb), *args],
                       capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(r.stdout + r.stderr)


def check(img, *args):
    r = subprocess.run([sys.executable, exfatcheck.__file__, "check", img, *args],
                       capture_output=True, text=True)
    m = re.search(r"(\d+) free", r.stdout)
    return r.returncode, int(m.group(1)) if m else None, r.stdout


def volume(tmp, name, size_mb, cluster, tz, chains, fsstress=True):
    src = os.path.join(tmp, f"src{name}")
    ref = os.path.join(src, "ref")
    make_ref(ref)
    shutil.copy(FSSTRESS, os.path.join(src, "fsstress"))
    img = os.path.join(tmp, f"{name}.img")
    args = ["--from", src, "--cluster", str(cluster), "--tz", str(tz), "--label", "디토 exFAT",
            "--vdl", "vdl.bin=5000"]
    if chains:
        args.append("--chains")
    mkexfat(img, size_mb, *args)
    st, _, out = check(img)
    if st:
        return fail(f"{name}: exfatcheck finds problems on the freshly made volume", out)
    what = f"{name} ({cluster}-byte clusters, {'scattered chains' if chains else 'contiguous'}, UTC{tz / 4:+g})"
    fs = "/mnt/fsstress"
    vm = Ditto(KERNEL, INITRD, [img])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        if st or free_from(out) is None or "디토 exFAT" not in out:
            return fail(f"{what}: mount", out)
        ok(f"{what}: mounted, label read")
        st, lines, out = ditto_sum(vm, fs, "/mnt/ref")
        compare(f"{name}: reads every file mkexfat wrote (names up to 255 units, Korean, a "
                "surrogate pair, sizes around cluster edges, valid data length)", host_sum(ref), lines,
                out if st else "")
        want = int(os.stat(os.path.join(ref, "readme.txt")).st_mtime)
        out, st = vm.run("stat -c %Y /mnt/ref/readme.txt")
        if out.strip() != str(want):
            fail(f"{name}: modification time written at UTC{tz / 4:+g}: Ditto says {out.strip()}, "
                 f"the host {want}")
        else:
            ok(f"{name}: modification time written at UTC{tz / 4:+g} reads back as the host's")
        out, st = vm.run("cat /mnt/REF/MIXEDCASE.TXT /mnt/ref/한글폴더/열다섯*")
        if st or "mixed case" not in out:
            fail(f"{name}: names found without regard to case", out)
        else:
            ok(f"{name}: names found without regard to case")
        if fsstress:
            out, st = vm.run(f"{fs} write /mnt fat", 900)
            if st:
                fail(f"{name}: fsstress write", out)
            vm.run("umount /mnt")
            out, st = vm.run("mount /dev/vda /mnt")
            out2, st2 = vm.run(f"{fs} verify /mnt fat", 900)
            if st or st2:
                fail(f"{name}: fsstress verify after a remount", out + "\n" + out2)
            else:
                ok(f"{name}: fsstress wrote, remounted and verified")
        cmds = ["seq 1 3000 >> /mnt/ref/readme.txt",              # contiguous -> chain
                "cat /mnt/ref/sizes/size-4097.bin >> /mnt/ref/sizes/size-4096.bin",
                "echo more >> /mnt/ref/vdl.bin",                  # zeros past the valid length first
                "mv /mnt/ref/MixedCase.Txt /mnt/ref/mixedcase.txt",
                "mkdir /mnt/ref/Photos && echo p > /mnt/ref/Photos/p && mv /mnt/ref/Photos /mnt/ref/photos",
                "mv '/mnt/ref/한글 이름.txt' '/mnt/ref/한글폴더/옮긴 이름.txt'",
                "rm /mnt/ref/" + "c" * 255,
                "rm -r '/mnt/ref/Sub Dir'",
                "mkdir /mnt/ref/new && echo new > /mnt/ref/new/file"]
        for c in cmds:
            out, st = vm.run(c)
            if st:
                fail(f"{name}: {c[:60]}", out)
        st, whole, out = ditto_sum(vm, fs, "/mnt")
        if st:
            fail(f"{name}: read the whole volume", out)
        vm.run("umount /mnt")
        out, st = vm.run("mount /dev/vda /mnt")
        free = free_from(out)
        out, st = vm.run("umount /mnt")
        if st:
            fail(f"{name}: umount", out)
    finally:
        vm.close()
    st, got_free, out = check(img)
    if st:
        fail(f"{name}: exfatcheck finds problems after Ditto wrote", out)
    elif got_free != free:
        fail(f"{name}: free clusters: Ditto said {free}", out)
    else:
        ok(f"{name}: exfatcheck: clean, {free} free clusters as Ditto reported")
    out_dir = os.path.join(tmp, f"out{name}")
    subprocess.run([sys.executable, exfatcheck.__file__, "extract", img, out_dir], check=True,
                   capture_output=True)
    compare(f"{name}: Ditto's view of the whole volume equals exfatcheck's", host_sum(out_dir), whole)
    o = os.path.join(out_dir, "ref")

    def rd(rel):
        try:
            with open(os.path.join(o, rel), "rb") as f:
                return f.read()
        except OSError:
            return None
    seq = "".join(f"{i}\n" for i in range(1, 3001)).encode()
    s4096 = open(os.path.join(ref, "sizes/size-4096.bin"), "rb").read()
    s4097 = open(os.path.join(ref, "sizes/size-4097.bin"), "rb").read()
    checks = {
        "an append to a contiguous file": rd("readme.txt") == b"Ditto reads exFAT.\n" + seq,
        "a second append": rd("sizes/size-4096.bin") == s4096 + s4097,
        "an append past the valid data length": rd("vdl.bin") == b"V" * 5000 + bytes(20000) + b"more\n",
        "a case-only rename": "mixedcase.txt" in os.listdir(o) and "MixedCase.Txt" not in os.listdir(o),
        "a case-only rename of a folder": "photos" in os.listdir(o) and "Photos" not in os.listdir(o)
        and rd("photos/p") == b"p\n",
        "a move between folders": rd("한글폴더/옮긴 이름.txt") == "디토 운영체제의 한글 파일\n".encode()
        and rd("한글 이름.txt") is None,
        "deleting a 255-unit name": rd("c" * 255) is None,
        "deleting a nested folder": not os.path.exists(os.path.join(o, "Sub Dir")),
        "a new folder": rd("new/file") == b"new\n",
    }
    bad = [k for k, v in checks.items() if not v]
    if bad:
        fail(f"{name}: exfatcheck's copy shows wrong results for: " + ", ".join(bad))
    else:
        ok(f"{name}: appends (contiguous to chained), a case-only rename, a move and deletions "
           "read back right with exfatcheck")
    return img


def full(tmp):
    src = os.path.join(tmp, "srcfull")
    os.makedirs(src)
    img = os.path.join(tmp, "full.img")
    mkexfat(img, 8, "--from", src, "--cluster", "4096")
    vm = Ditto(KERNEL, INITRD, [img])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        before = free_from(out)
        out, st = vm.run("seq 1 3000000 > /mnt/huge.txt; echo status=$?", 300)
        nospc = st != 0 or "status=0" not in out
        vm.run("rm /mnt/huge.txt")
        vm.run("umount /mnt")
        out, st = vm.run("mount /dev/vda /mnt")
        after = free_from(out)
        vm.run("umount /mnt")
    finally:
        vm.close()
    st, got, out = check(img)
    if not nospc:
        fail("full volume: writing 20 MB onto 8 MB did not fail")
    elif before != after:
        fail(f"full volume: {before} clusters free before, {after} after deleting", out)
    elif st or got != after:
        fail("full volume: exfatcheck finds problems", out)
    else:
        ok(f"full volume: ENOSPC, then deleting gives all {after} clusters back; exfatcheck clean")


def backup_boot(tmp, img):
    bad = os.path.join(tmp, "bootbad.img")
    shutil.copy(img, bad)
    with open(bad, "r+b") as f:
        f.seek(100)                    # the serial number: covered by the checksum
        f.write(b"\x12\x34\x56\x78")
    vm = Ditto(KERNEL, INITRD, [bad])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        out2, st2 = vm.run("cat /mnt/ref/readme.txt")
        out3, st3 = vm.run("touch /mnt/x")
        vm.run("umount /mnt")
    finally:
        vm.close()
    if st or "backup" not in out or "read-only" not in out:
        fail("broken boot checksum: not mounted from the backup, read-only", out)
    elif st2 or "Ditto reads exFAT." not in out2 or st3 == 0:
        fail("broken boot checksum: reading or refusing writes", out2 + out3)
    else:
        ok("broken boot checksum: mounted from the backup boot region, read-only")


def corrupt(tmp, img):
    bad = os.path.join(tmp, "bad.img")
    shutil.copy(img, bad)
    v = exfatcheck.Volume(bad)
    ck = exfatcheck.Checker(v)
    ck.run()
    files = {p: (first, nofat, cl) for p, attr, size, valid, first, nofat, cl in ck.files}
    data = bytearray(open(bad, "rb").read())
    chained = [p for p, (first, nofat, cl) in files.items() if not nofat and len(cl) > 3
               and p.startswith("/ref/sizes")]
    contig = [p for p, (first, nofat, cl) in files.items() if nofat and p.startswith("/ref/many/")]
    # a chained file whose chain leaves the volume
    cl = files[chained[0]][2]
    struct.pack_into("<I", data, v.fat_base + cl[2] * 4, v.count + 50)
    # a contiguous file that starts at the last cluster but needs several
    victim = [p for p in contig if os.path.basename(p) >= "file number 100"][0]
    raw_name = os.path.basename(victim).encode("utf-16-le")
    i = data.find(raw_name[:30])
    stream = i - 2 - 32
    assert data[stream] == 0xC0, hex(data[stream])
    struct.pack_into("<I", data, stream + 20, v.count + 1)
    struct.pack_into("<Q", data, stream + 24, 5 * v.cs)
    struct.pack_into("<Q", data, stream + 8, 5 * v.cs)
    fe = stream - 32
    raw = bytes(data[fe:fe + 32 * (data[fe + 1] + 1)])
    struct.pack_into("<H", data, fe + 2, exfatcheck.csum16(raw))
    # a broken checksum on readme.txt's entry set
    i = data.find("readme.txt".encode("utf-16-le"))
    data[i] ^= 0x20
    open(bad, "wb").write(data)
    vm = Ditto(KERNEL, INITRD, [bad])
    try:
        out, st = vm.run("mount /dev/vda /mnt")
        if st:
            return fail("damaged volume: mount", out)
        log = []
        for c in (f"cat '/mnt{chained[0]}' > /dev/null", f"cat '/mnt{victim}'", "ls /mnt/ref",
                  "/mnt/fsstress sum /mnt/ref", "touch /mnt/after-error", "echo still-alive"):
            try:
                o, s = vm.run(c, 120)
            except RuntimeError as e:
                return fail(f"damaged volume: no answer to {c}", str(e))
            log.append((c, s, o))
        text = out + "\n" + "\n".join(f"$ {c} [{s}]\n{o}" for c, s, o in log)
        if "panic" in text.lower():
            fail("damaged volume: the kernel panicked", text)
        elif log[-1][2].strip() != "still-alive":
            fail("damaged volume: the shell stopped answering", text)
        elif "outside the volume" not in text or "past the end" not in text or "checksum" not in text or log[4][1] == 0:
            fail("damaged volume: a problem was not reported, or the volume stayed writable", text)
        elif "readme.txt" in log[2][2]:
            fail("damaged volume: the set with a broken checksum was listed", text)
        else:
            ok("damaged volume (a chain leaving the volume, a contiguous file past the end, broken set checksum): "
               "each reported, now read-only, no hang")
        vm.run("umount /mnt")
    finally:
        vm.close()


def main():
    tmp = tempfile.mkdtemp(prefix="exfattest-")
    try:
        a = volume(tmp, "A", 160, 4096, -20, False)
        b = volume(tmp, "B", 96, 512, 36, True)
        volume(tmp, "C", 256, 131072, 0, False, fsstress=False)
        full(tmp)
        if a:
            backup_boot(tmp, a)
        if b:
            corrupt(tmp, b)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"exfattest: {'ok' if not failures else f'{failures} failures'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
