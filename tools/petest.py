#!/usr/bin/env python3
"""petest: Windows programs on Ditto.

    python3 tools/petest.py build/ditto.bin build/ditto-initramfs.cpio build/pe/pecheck.exe [rg.exe] [name=path ...]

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

With cxxcheck=build/pe/cxxcheck.exe (user/w64/test/cxxcheck.cpp, built
by the Makefile with clang++ for the MSVC ABI) it also checks C++
exceptions and RTTI through vcruntime140: its own checks must all pass,
a throw out of a noexcept function must reach the set_terminate handler,
and an exception nothing catches must be reported with its type and
what() and exit with abort()'s status, 3.  With cxxcheck4= (the same
program after tools/fh4conv.py) the same is checked with the exception
tables in FH4 form, read by __CxxFrameHandler4.

With dlltest=build/pe/dll/dlltest.exe (user/w64/test/dll), the program
and the DLLs beside it are put in a folder of their own and run from
elsewhere: the loader must find them, bind them to each other, run their
DllMain and TLS, and all of dlltest's checks must pass; then, with one
DLL taken away, the program must not start and the message must name it.

With glcheck=build/pe/glcheck.exe (user/w64/test/glcheck.c), an OpenGL
program (opengl32, glu32: Ditto's CPU renderer) must pass all its checks,
each read back from the frame with glReadPixels; and a scene of 960
triangles drawn on 1, 3 and 4 threads must hash the same.

With netcheck=build/pe/netcheck.exe (user/w64/test/netcheck.c), a program
checks Windows Sockets over Ditto's loopback (UDP and TCP, select,
non-blocking sockets, names), winmm's timers and wave output, and console
input records; all its checks must pass.

With guicheck=build/pe/guicheck.exe (user/w64/test/guicheck.c), a GUI
program checks user32 and gdi32 with no window system running: classes,
windows and child buttons, messages and timers, keys and clicks made with
SendInput, painting and text, read back pixel by pixel; all its checks
must pass.

Other unmodified Windows programs, each optional (name=path), are run
too when they are given (the Makefile looks for copies that come with
tools on the build machine; none is shipped with Ditto):

  - clipboard=  clipboardy's clipboard_x86_64.exe (Rust, MinGW, no
                relocations, so it must load at 0x400000): copies text
                and pastes it back through Ditto's clipboard file;
  - fastlist=   pnpm's fastlist-x64.exe (C++, MSVC): lists the running
                processes through the toolhelp API, itself among them;
  - cli=        setuptools' cli.exe launcher: runs NAME-script.py with the
                interpreter its #! line names, here Ditto's sh;
  - t64=        distlib's t64.exe launcher: runs the #! command stored
                after it in the same file, here sh.exe, which it finds as
                Ditto's sh.
  - w64=        the same launcher without a console (a GUI-subsystem
                program): its child writes a file, the status comes back.

The .exe files are run by name, as any program; the kernel hands them to
/bin/winrun.

SPDX-License-Identifier: MIT
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dittovm import Ditto  # noqa: E402

KERNEL, INITRD, PECHECK = sys.argv[1:4]
RG = sys.argv[4] if len(sys.argv) > 4 and os.path.isfile(sys.argv[4]) else None
EXTRA = dict(a.split("=", 1) for a in sys.argv[5:] if "=" in a)
EXTRA = {k: v for k, v in EXTRA.items() if v and os.path.isfile(v)}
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
        # a 32-bit program, built here when clang can (user/w64/test/pe32)
        t32 = None
        if shutil.which("clang") and shutil.which("lld-link") and shutil.which("llvm-dlltool"):
            d32 = os.path.join(ROOT, "user", "w64", "test", "pe32")
            b32 = os.path.join(tmp, "b32")
            os.makedirs(b32)
            try:
                subprocess.run(["llvm-dlltool", "-m", "i386", "-k", "-d", os.path.join(d32, "k32.def"),
                                "-l", os.path.join(b32, "k32.lib")], check=True, capture_output=True)
                for name, flag in (("t32", []), ("t32miss", ["-DMISS"]), ("t32ret", ["-DRET"])):
                    subprocess.run(["clang", "--target=i686-pc-windows-msvc", "-O1", *flag, "-c",
                                    os.path.join(d32, "t32.c"), "-o", os.path.join(b32, name + ".o")],
                                   check=True, capture_output=True)
                    subprocess.run(["lld-link", "/nologo", "/entry:start@0", "/subsystem:console", "/nodefaultlib",
                                    "/dynamicbase", "/out:" + os.path.join(root, name + ".exe"),
                                    os.path.join(b32, name + ".o"), os.path.join(b32, "k32.lib")],
                                   check=True, capture_output=True)
                subprocess.run(["llvm-dlltool", "-m", "i386", "-d", os.path.join(d32, "crt.def"),
                                "-l", os.path.join(b32, "crt.lib")], check=True, capture_output=True)
                subprocess.run(["clang", "--target=i686-pc-windows-msvc", "-O1", "-c", os.path.join(d32, "t32crt.c"),
                                "-o", os.path.join(b32, "t32crt.o")], check=True, capture_output=True)
                subprocess.run(["lld-link", "/nologo", "/entry:start@0", "/subsystem:console", "/nodefaultlib",
                                "/dynamicbase", "/out:" + os.path.join(root, "t32crt.exe"),
                                os.path.join(b32, "t32crt.o"), os.path.join(b32, "k32.lib"),
                                os.path.join(b32, "crt.lib")], check=True, capture_output=True)
                subprocess.run(["llvm-dlltool", "-m", "i386", "-k", "-d", os.path.join(d32, "adv.def"),
                                "-l", os.path.join(b32, "adv.lib")], check=True, capture_output=True)
                subprocess.run(["clang", "--target=i686-pc-windows-msvc", "-O1", "-c", os.path.join(d32, "t32reg.c"),
                                "-o", os.path.join(b32, "t32reg.o")], check=True, capture_output=True)
                subprocess.run(["lld-link", "/nologo", "/entry:start@0", "/subsystem:console", "/nodefaultlib",
                                "/dynamicbase", "/out:" + os.path.join(root, "t32reg.exe"),
                                os.path.join(b32, "t32reg.o"), os.path.join(b32, "k32.lib"),
                                os.path.join(b32, "adv.lib")], check=True, capture_output=True)
                t32 = os.path.join(root, "t32.exe")
            except subprocess.CalledProcessError:
                t32 = None
        src = os.path.join(root, "src")
        shutil.copytree(os.path.join(ROOT, "user", "w64"), os.path.join(src, "w64"))
        shutil.copytree(os.path.join(ROOT, "kernel", "proc"), os.path.join(src, "proc"))
        if RG:
            shutil.copy(RG, os.path.join(root, "rg.exe"))
            os.chmod(os.path.join(root, "rg.exe"), 0o755)
        for name, path in EXTRA.items():
            if name == "dlltest":
                continue            # copied with its DLLs below
            exe = os.path.join(root, name + ".exe")
            with open(path, "rb") as f:
                data = f.read()
            if name in ("t64", "w64"):
                # t64 runs the #! line stored after it; a zip follows, as
                # distlib writes it (the launcher looks for its end record)
                import io
                import zipfile
                z = io.BytesIO()
                with zipfile.ZipFile(z, "w") as zf:
                    zf.writestr("__main__.py", "print('t64')\n")
                if name == "t64":
                    data += b'#!sh.exe -c "echo t64: $2 $3; exit 6" x\n' + z.getvalue()
                else:
                    # the windowless launcher: its child writes a file
                    data += b'#!sh.exe -c "echo w64: $2 $3 > /tmp/w64.out; exit 9" x\n' + z.getvalue()
            with open(exe, "wb") as f:
                f.write(data)
            os.chmod(exe, 0o755)
        if "dlltest" in EXTRA:
            d = os.path.dirname(EXTRA["dlltest"])
            for sub, files in (("dll", ("dlltest.exe", "dlla.dll", "dllb.dll", "dllc.dll")),
                               ("dll-missing", ("dlltest.exe", "dlla.dll"))):
                os.makedirs(os.path.join(root, sub), exist_ok=True)
                for f in files:
                    shutil.copy(os.path.join(d, f), os.path.join(root, sub, f))
                os.chmod(os.path.join(root, sub, "dlltest.exe"), 0o755)
        if "cli" in EXTRA:
            with open(os.path.join(root, "cli-script.py"), "w") as f:
                f.write('#!/bin/sh\necho "cli: $1 $2"\nexit 4\n')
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
            if st != 0 and "Windows" not in out and "윈도우" not in out and "winrun" not in out:
                ok("a file that only starts with MZ is not run")
            else:
                fail("a file that only starts with MZ", out)

            if t32:
                out, st = vm.run("winrun --info32 /mnt/t32.exe")
                rel = re.search(r"재배치 (\d+)개.*가리키는 것 (\d+)개", out)
                if st == 0 and "함수  11개, winrun에 있음  10개  없음: DittoNotThere" in out and rel \
                        and int(rel.group(1)) > 0 and rel.group(1) == rel.group(2) and "부를 수 있는 함수 10개" in out:
                    ok("winrun --info32: a 32-bit program's imports, what winrun lacks, its relocations")
                else:
                    fail("winrun --info32 t32.exe", out)
                out, st = vm.run("WINRUN_PE32_MOVE=1 winrun --info32 /mnt/t32.exe")
                rel = re.search(r"재배치 (\d+)개 \(옮겨서 적용\), 그중 이미지 안을 가리키는 것 (\d+)개", out)
                if st == 0 and rel and int(rel.group(1)) > 0 and rel.group(1) == rel.group(2):
                    ok("a 32-bit program mapped away from its base, relocated")
                else:
                    fail("winrun --info32, moved", out)
                out, st = vm.run("winrun /mnt/t32.exe")
                if st == 0 and out.strip() == "bcdef":
                    ok("a 32-bit program runs: calls into winrun, LoadLibraryA, GetProcAddress, VirtualAlloc, fs:")
                else:
                    fail(f"winrun t32.exe (status {st})", out)
                out, st = vm.run("WINRUN_PE32_MOVE=1 winrun /mnt/t32.exe")
                if st == 0 and out.strip() == "bcdef":
                    ok("a 32-bit program runs relocated")
                else:
                    fail(f"winrun t32.exe moved (status {st})", out)
                out, st = vm.run("winrun /mnt/t32miss.exe")
                if st == 127 and "DittoNotThere" in out and "winrun에 없는 함수" in out:
                    ok("a 32-bit call to a function winrun lacks stops the program and names it")
                else:
                    fail(f"winrun t32miss.exe (status {st})", out)
                out, st = vm.run("winrun /mnt/t32crt.exe 하늘")
                if st == 0 and out.strip() == "crt 하늘 mhicstq":
                    ok("32-bit C runtime: arguments, malloc below 4 GiB, heaps, _initterm, critical sections, threads, a callback (qsort)")
                else:
                    fail(f"winrun t32crt.exe (status {st})", out)
                out, st = vm.run("DITTO_REGISTRY=/tmp/t32reg winrun /mnt/t32reg.exe")
                if st == 0 and out.strip() == "rwlgdf":
                    ok("32-bit registry (make, write, read, list, delete a tree) and folder listing (. and .. first)")
                else:
                    fail(f"winrun t32reg.exe (status {st})", out)
                # a program an installer registered (an uninstall entry) is a tile in the start menu
                def u16(t):
                    return (t.encode("utf-16-le") + b"\0\0").hex()
                reg = ("DITTO-REGISTRY 1\\n"
                       "K SOFTWARE\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall\\\\Ditto%%20Test\\n"
                       f"V DisplayName 1 {u16('윈도우 시험 앱')}\\n"
                       f"V DisplayIcon 1 {u16('"C:\\mnt\\t32.exe",0')}\\n")
                out, st = vm.run("mkdir -p /Windows/System32/config && printf '" + reg +
                                 "' > /Windows/System32/config/ditto.reg && dwin --apps | grep t32")
                if st == 0 and "윈도우 시험 앱" in out and "/mnt/t32.exe" in out:
                    ok("a Windows program an installer registered shows in the start menu")
                else:
                    fail(f"dwin --apps with an uninstall entry (status {st})", out)
                vm.run("rm -f /Windows/System32/config/ditto.reg")
                out, st = vm.run("winrun /mnt/t32ret.exe")
                if st == 7:
                    ok("a 32-bit program's entry returning ends it with that status")
                else:
                    fail(f"winrun t32ret.exe (status {st})", out)
            if not RG:
                print("petest: rg.exe not found; the ripgrep part is skipped")
            else:
                out, st = vm.run("/mnt/rg.exe --version")
                if st == 0 and out.startswith("ripgrep "):
                    ok("rg.exe --version: " + out.splitlines()[0])
                else:
                    fail("rg.exe --version", out)
                for needle in ("WINAPI", "static", "한글"):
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
            for name, form in (("cxxcheck", "FH3"), ("cxxcheck4", "FH4")):
                if name not in EXTRA:
                    continue
                out, st = vm.run(f"/mnt/{name}.exe", 300)
                last = out.strip().splitlines()[-1] if out.strip() else ""
                passed = out.count("통과:")
                if st == 0 and "실패 0개" in last and passed >= 39:
                    ok(f"{name}.exe (C++ exceptions with {form} tables, RTTI): {passed} checks passed")
                else:
                    fail(f"{name}.exe (status {st})", out)
                out, st = vm.run(f"/mnt/{name}.exe terminate")
                if st == 9 and "terminate 호출됨" in out:
                    ok(f"{name}.exe: a throw out of a noexcept function calls the set_terminate handler")
                else:
                    fail(f"{name}.exe terminate (status {st})", out)
                out, st = vm.run(f"/mnt/{name}.exe unhandled")
                if st == 3 and "처리되지 않은 C++ 예외 (class std::runtime_error: \"디스크가 꽉 찼어요\")" in out \
                        and f"{name}.exe+0x" in out:
                    ok(f"{name}.exe: an uncaught C++ exception is reported with its type and what()")
                else:
                    fail(f"{name}.exe unhandled (status {st})", out)
            if "dlltest" in EXTRA:
                out, st = vm.run("/mnt/dll/dlltest.exe", 300)
                lines = out.strip().splitlines()
                passed = out.count("통과:")
                if st == 0 and passed >= 30 and lines[-3:] == ["통과 %d개, 실패 0개" % passed,
                                                               "dlla: DLL_PROCESS_DETACH",
                                                               "dllb: DLL_PROCESS_DETACH"]:
                    ok(f"dlltest.exe and its DLLs: {passed} checks passed, DLL_PROCESS_DETACH in order")
                else:
                    fail(f"dlltest.exe (status {st})", out)
                out, st = vm.run("/mnt/dll-missing/dlltest.exe")
                if st == 127 and "dllb.dll" in out and "찾지 못했습니다" in out:
                    ok("a program whose DLL is missing doesn't start, and the message names the DLL")
                else:
                    fail(f"dlltest.exe without dllb.dll (status {st})", out)
            if "guicheck" in EXTRA:
                out, st = vm.run("/mnt/guicheck.exe", 300)
                last = out.strip().splitlines()[-1] if out.strip() else ""
                passed = out.count("통과:")
                if st == 0 and "실패 0개" in last and passed >= 71:
                    ok(f"guicheck.exe (windows, messages, SendInput, timers, GDI drawing read back, MessageBox): {passed} checks passed")
                else:
                    fail(f"guicheck.exe (status {st})", out)
            if "glcheck" in EXTRA:
                out, st = vm.run("/mnt/glcheck.exe", 300)
                m = re.search(r"glcheck: (\d+)개 통과, (\d+)개 실패", out)
                passed = int(m.group(1)) if m else 0
                if st == 0 and m and m.group(2) == "0" and passed >= 150:
                    ok(f"glcheck.exe (OpenGL 1.1 to 1.5 through opengl32 and glu32, read back with glReadPixels): {passed} checks passed")
                else:
                    fail(f"glcheck.exe (status {st})", out)
                # the triangles drawn on 1, 3 and 4 threads: the same picture, bit for bit
                hashes = []
                for n in (1, 3, 4):
                    h, st = vm.run(f"DITTO_GL_THREADS={n} /mnt/glcheck.exe hash", 300)
                    hm = re.search(r"그림 해시 ([0-9A-F]{8})", h)
                    hashes.append(hm.group(1) if st == 0 and hm else f"(status {st})")
                if len(set(hashes)) == 1 and not hashes[0].startswith("("):
                    ok(f"OpenGL on 1, 3 and 4 threads draws the same picture (hash {hashes[0]})")
                else:
                    fail("OpenGL on 1, 3 and 4 threads", " ".join(hashes))
            if "netcheck" in EXTRA:
                out, st = vm.run("/mnt/netcheck.exe", 300)
                m = re.search(r"netcheck: (\d+)개 통과, (\d+)개 실패", out)
                passed = int(m.group(1)) if m else 0
                if st == 0 and m and m.group(2) == "0" and passed >= 51:
                    ok(f"netcheck.exe (Windows Sockets on the loopback, winmm timers and wave output, console input): {passed} checks passed")
                else:
                    fail(f"netcheck.exe (status {st})", out)
            for name in ("clipboard", "fastlist", "cli", "t64", "w64"):
                if name not in EXTRA:
                    print(f"petest: {name}.exe not found; skipped")
            if "clipboard" in EXTRA:
                out, st = vm.run("echo '클립보드 한글 abc' | /mnt/clipboard.exe --copy && /mnt/clipboard.exe --paste")
                if st == 0 and out.strip() == "클립보드 한글 abc":
                    ok("clipboard.exe (Rust, loads at 0x400000) copies and pastes")
                else:
                    fail(f"clipboard.exe (status {st})", repr(out))
            if "fastlist" in EXTRA:
                out, st = vm.run("/mnt/fastlist.exe")
                rows = [line.split("\t") for line in out.splitlines()]
                # each line: pid, parent pid and name, with tabs between
                me = [r for r in rows if len(r) == 3 and r[2] == "fastlist.exe" and r[0].isdigit() and r[1].isdigit()]
                if st == 0 and me and len(rows) >= 3:
                    ok(f"fastlist.exe (C++, toolhelp) lists {len(rows)} processes, itself among them")
                else:
                    fail(f"fastlist.exe (status {st})", out)
            if "cli" in EXTRA:
                out, st = vm.run("cd /mnt && ./cli.exe 하나 'b c'; echo \"status $?\"; cd /")
                if out.strip().splitlines() == ["cli: 하나 b c", "status 4"]:
                    ok("cli.exe runs cli-script.py with the #! interpreter, and passes on its status")
                else:
                    fail("cli.exe", out)
            if "w64" in EXTRA:
                out, st = vm.run("rm -f /tmp/w64.out; /mnt/w64.exe 둘 'd e'; echo \"status $?\"; cat /tmp/w64.out")
                if out.strip().splitlines() == ["status 9", "w64: 둘 d e"]:
                    ok("w64.exe (windowless launcher, a GUI-subsystem program) runs the #! command after it")
                else:
                    fail("w64.exe", out)
            if "t64" in EXTRA:
                out, st = vm.run("/mnt/t64.exe 하나 'b c'; echo \"status $?\"")
                if out.strip().splitlines() == ["t64: 하나 b c", "status 6"]:
                    ok("t64.exe runs the #! command stored after it (sh.exe is Ditto's sh)")
                else:
                    fail("t64.exe", out)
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
