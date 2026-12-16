#!/usr/bin/env python3
"""petest: Windows programs on Ditto.

    python3 tools/petest.py build/ditto.bin build/ditto-initramfs.cpio build/pe/pecheck.exe [rg.exe]

Puts the programs on an ext4 disk, boots Ditto with it and, from Ditto's
own shell:

  - runs pecheck.exe (user/w64/test/pecheck.c), which checks files,
    memory, threads, TLS, structured exceptions, processes and pipes
    through kernel32, ntdll and shell32, and must report no failures;
  - runs `pecheck.exe crash` and checks the report of the unhandled
    exception and the exit status;
  - checks that a file which only starts with "MZ" is not taken for a
    Windows program;
  - with rg.exe (the unmodified Windows build of ripgrep), searches a
    copy of Ditto's own sources and compares the counts with ones
    computed here.

The .exe files are run by name, as any program; the kernel hands them to
/bin/winrun.

SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dittovm import Ditto  # noqa: E402

KERNEL, INITRD, PECHECK = sys.argv[1:4]
RG = sys.argv[4] if len(sys.argv) > 4 and os.path.isfile(sys.argv[4]) else None
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
failures = 0


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"petest: FAIL: {what}")
    if detail:
        print("    " + "\n    ".join(str(detail).splitlines()[-30:]))


def ok(what):
    print(f"petest: ok    {what}")


def expected_counts(top, needle):
    """rg -c NEEDLE TOP, as Ditto's paths: {path: count}."""
    want = {}
    for d, _, files in os.walk(top):
        for f in files:
            p = os.path.join(d, f)
            with open(p, "rb") as fh:
                n = sum(1 for line in fh.read().split(b"\n") if needle.encode() in line)
            if n:
                want["/mnt/src" + p[len(top):]] = n
    return want


def main():
    tmp = tempfile.mkdtemp(prefix="petest-")
    try:
        root = os.path.join(tmp, "root")
        os.makedirs(root)
        shutil.copy(PECHECK, os.path.join(root, "pecheck.exe"))
        os.chmod(os.path.join(root, "pecheck.exe"), 0o755)
        with open(os.path.join(root, "notpe.exe"), "wb") as f:
            f.write(b"MZ" + b"\0" * 200 + b"not a Windows program\n")
        os.chmod(os.path.join(root, "notpe.exe"), 0o755)
        src = os.path.join(root, "src")
        shutil.copytree(os.path.join(ROOT, "user", "w64"), os.path.join(src, "w64"))
        shutil.copytree(os.path.join(ROOT, "kernel", "proc"), os.path.join(src, "proc"))
        if RG:
            shutil.copy(RG, os.path.join(root, "rg.exe"))
            os.chmod(os.path.join(root, "rg.exe"), 0o755)
        img = os.path.join(tmp, "pe.img")
        subprocess.run(["mkfs.ext4", "-q", "-F", "-d", root, img, "64M"], check=True)

        vm = Ditto(KERNEL, INITRD, [img])
        try:
            out, st = vm.run("mount /dev/vda /mnt")
            if st:
                fail("mount", out)
                return 1

            out, st = vm.run("/mnt/pecheck.exe", 300)
            last = out.strip().splitlines()[-1] if out.strip() else ""
            passed = out.count("통과:")
            if st == 0 and "실패 0개" in last and passed >= 60:
                ok(f"pecheck.exe: {passed} checks passed")
            else:
                fail(f"pecheck.exe (status {st})", out)

            out, st = vm.run("cd /mnt && ./pecheck.exe crash; cd /")
            if "처리되지 않은 예외 0xC0000005" in out and "pecheck.exe+0x" in out:
                ok("an unhandled exception is reported, with where it happened")
            else:
                fail("the report of an unhandled exception", out)
            out, st = vm.run("/mnt/pecheck.exe crash >/dev/null 2>&1")
            if st == 5:
                ok("and the program ends with status 5")
            else:
                fail(f"the status after an unhandled exception: {st}")

            out, st = vm.run("/mnt/notpe.exe")
            if st != 0 and "Windows" not in out:
                ok("a file that only starts with MZ is not run")
            else:
                fail("a file that only starts with MZ", out)

            if not RG:
                print("petest: rg.exe not found; the ripgrep part is skipped")
            else:
                out, st = vm.run("/mnt/rg.exe --version")
                if st == 0 and out.startswith("ripgrep "):
                    ok("rg.exe --version: " + out.splitlines()[0])
                else:
                    fail("rg.exe --version", out)
                for needle in ("WINAPI", "static", "천세준"):
                    want = expected_counts(src, needle)
                    out, st = vm.run(f"/mnt/rg.exe -c -F '{needle}' /mnt/src", 300)
                    got = {}
                    for line in out.splitlines():
                        p, _, n = line.rpartition(":")
                        got[p.replace("\\", "/")] = int(n) if n.isdigit() else n
                    if st == (0 if want else 1) and got == want:
                        ok(f"rg.exe -c {needle}: {len(want)} files, {sum(want.values())} lines, as expected")
                    else:
                        diff = {k: (got.get(k), want.get(k)) for k in set(got) | set(want)
                                if got.get(k) != want.get(k)}
                        fail(f"rg.exe -c {needle} (status {st})", diff or out)
                out, st = vm.run("printf 'abc\\n한글 줄\\n' | /mnt/rg.exe -n 한글")
                if st == 0 and out.strip() == "2:한글 줄":
                    ok("rg.exe reads a pipe")
                else:
                    fail(f"rg.exe on a pipe (status {st})", repr(out))
                out, st = vm.run("/mnt/rg.exe x /mnt/없는곳")
                if st == 2 and "지정된 파일을 찾을 수 없습니다" in out:
                    ok("rg.exe's error for a missing path is in Korean")
                else:
                    fail("rg.exe on a missing path", out)
            vm.run("umount /mnt")
            vm.poweroff()
        finally:
            vm.close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"petest: {'all passed' if not failures else f'{failures} failed'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
