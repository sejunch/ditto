#!/usr/bin/env python3
"""apttest: installing Linux programs in Ditto with pkg (apt and dpkg).

    python3 tools/apttest.py build/ditto.bin build/ditto-initramfs.cpio MBR LOADER

tools/mkrootfs.c makes the Linux programs' disk, which carries apt, dpkg
and dpkg's record of what is on it.  This builds a small package here
(ditto-hello: a program, a maintainer script that runs at install, and a
dependency on bash, which the disk has), puts it in a package archive
served over HTTP from this machine, and in Ditto: points apt at it, runs
pkg update, pkg install (bash must not be fetched again, the record
says it is there), runs the program with linux, finds its .desktop tile
in the start menu's list (dwin --apps), lists, removes, and
checks that pkg's output names no archive address.  The files sit as
they ship: partition 2 of a Ditto disk (tools/mkdisk.c --data), found
there by rootfs/lib/ditto/linux-disk.  e2fsck checks that partition after.  The build host must be Debian or Ubuntu (dpkg-deb).

SPDX-License-Identifier: MIT
"""
import hashlib
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
# the build tools (tools/*.c), built into build/host
TOOLS = os.environ.get("DITTO_TOOLS") or os.path.join(os.path.dirname(HERE), "build", "host")
sys.path.insert(0, HERE)
from dittovm import Ditto  # noqa: E402

KERNEL, INITRD, MBR, LOADER = sys.argv[1:5]


def make_deb(tmp):
    root = os.path.join(tmp, "pkg")
    os.makedirs(os.path.join(root, "DEBIAN"))
    os.makedirs(os.path.join(root, "usr", "bin"))
    os.makedirs(os.path.join(root, "usr", "share", "applications"))
    with open(os.path.join(root, "usr", "share", "applications", "ditto-hello.desktop"), "w") as f:
        f.write("[Desktop Entry]\nType=Application\nName=Hello\nName[ko]=안녕 프로그램\nExec=ditto-hello %U\n"
                "Terminal=true\nKeywords=greeting;\n")
    with open(os.path.join(root, "DEBIAN", "control"), "w") as f:
        f.write("Package: ditto-hello\nVersion: 1.0\nArchitecture: all\nMaintainer: Ditto <noreply@example.invalid>\n"
                "Depends: bash\nDescription: a test package for Ditto's pkg\n")
    with open(os.path.join(root, "DEBIAN", "postinst"), "w") as f:
        f.write("#!/bin/sh\nset -e\necho installed > /var/lib/ditto-hello-postinst\n")
    with open(os.path.join(root, "usr", "bin", "ditto-hello"), "w") as f:
        f.write("#!/bin/bash\necho \"hello from a package, bash $BASH_VERSINFO\"\n")
    os.chmod(os.path.join(root, "DEBIAN", "postinst"), 0o755)
    os.chmod(os.path.join(root, "usr", "bin", "ditto-hello"), 0o755)
    repo = os.path.join(tmp, "repo")
    os.makedirs(repo)
    deb = os.path.join(repo, "ditto-hello_1.0_all.deb")
    subprocess.run(["dpkg-deb", "--root-owner-group", "-Zxz", "--build", root, deb], check=True, capture_output=True)
    data = open(deb, "rb").read()
    with open(os.path.join(repo, "Packages"), "w") as f:
        f.write("Package: ditto-hello\nVersion: 1.0\nArchitecture: all\nMaintainer: Ditto <noreply@example.invalid>\n"
                "Depends: bash\nFilename: ./ditto-hello_1.0_all.deb\nSize: %d\nSHA256: %s\n"
                "Description: a test package for Ditto's pkg\n\n" % (len(data), hashlib.sha256(data).hexdigest()))
    pk = open(os.path.join(repo, "Packages"), "rb").read()
    with open(os.path.join(repo, "Release"), "w") as f:
        f.write("Origin: ditto-test\nLabel: ditto-test\nSuite: stable\nCodename: stable\nArchitectures: amd64 all\n"
                "Date: Tue, 22 Dec 2026 00:00:00 UTC\n"
                "SHA256:\n %s %d Packages\n" % (hashlib.sha256(pk).hexdigest(), len(pk)))
    return repo


def main():
    if not shutil.which("dpkg-deb") or not shutil.which("mkfs.ext4"):
        print("apttest: skipped (needs a Debian or Ubuntu host)")
        return 0
    tmp = tempfile.mkdtemp(prefix="apttest-")
    results = []

    def check(name, ok, detail=""):
        results.append(bool(ok))
        print("    %s %s" % ("ok  " if ok else "FAIL", name))
        if not ok and detail:
            for line in str(detail).splitlines()[-12:]:
                print("         | " + line)

    try:
        repo = make_deb(tmp)
        class Quiet(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *a, **k):
                super().__init__(*a, directory=repo, **k)

            def log_message(self, *a):
                pass
        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Quiet)
        port = srv.server_address[1]
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        img = os.path.join(tmp, "linux.img")
        out = subprocess.run([os.path.join(TOOLS, "mkrootfs"), img, "1024"], check=True,
                             capture_output=True, text=True).stdout
        print("    " + " ".join(l for l in out.splitlines() if "dpkg knows" in l))
        subprocess.run(["debugfs", "-w", "-R", "mkdir /ditto", img], check=True, capture_output=True)
        subprocess.run(["debugfs", "-w", "-R", f"write {os.path.join(HERE, 'dist', 'x.sh')} /ditto/x.sh", img],
                       check=True, capture_output=True)
        disk = os.path.join(tmp, "ditto.img")
        subprocess.run([os.path.join(TOOLS, "mkdisk"), "--mbr", MBR, "--loader", LOADER,
                        "--kernel", KERNEL, "--initrd", INITRD, "--data", img, "-o", disk], check=True,
                       capture_output=True)
        os.unlink(img)
        vm = Ditto(KERNEL, INITRD, [disk])
        said = []
        try:
            def run(cmd, t=600):
                o, st = vm.run(cmd, t)
                said.append(o)
                return o, st
            o, st = run("sh /lib/ditto/linux-disk")
            check("the files are found on the Ditto disk's partition 2", o.strip().splitlines()[-1:] == ["/.linux"]
                  and "vda2" in run("mount -t ext4 2>/dev/null; cat /proc/mounts | grep .linux")[0], o)
            run("rm -f /.linux/etc/apt/sources.list.d/ditto.sources")
            run(f"echo 'deb [trusted=yes] http://10.0.2.2:{port} ./' > /.linux/etc/apt/sources.list.d/test.list")
            o, st = run("pkg update")
            check("pkg update reads the archive", st == 0 and "Err" not in o and "Reading package lists" in o, o)
            o, st = run("pkg install ditto-hello")
            check("pkg install ditto-hello", st == 0 and "Setting up ditto-hello" in o, o)
            check("bash not fetched again (dpkg's record has it)", "bash" not in o.split("NEW packages")[-1].split(
                "upgraded")[0].replace("ditto-hello", ""), o)
            o, st = run("linux ditto-hello")
            check("the installed program runs", "hello from a package, bash 5" in o, o)
            o, st = run("dwin --apps")
            check("the start menu shows it, run in a terminal", "안녕 프로그램\t터미널: ditto-hello" in o, o)
            o, st = run("cat /.linux/var/lib/ditto-hello-postinst")
            check("its install script ran", "installed" in o, o)
            o, st = run("pkg list | grep -c ditto-hello")
            check("pkg list shows it", o.strip().splitlines()[-1:] == ["1"], o)
            o, st = run("pkg search ditto")
            check("pkg search finds it", "ditto-hello" in o, o)
            o, st = run("pkg remove ditto-hello")
            check("pkg remove ditto-hello", st == 0 and "Removing ditto-hello" in o, o)
            o, st = run("linux ditto-hello")
            check("and it is gone", "hello from a package" not in o, o)
            o, st = run("dwin --apps")
            check("from the start menu too", "안녕 프로그램" not in o and "터미널\t" in o, o)
            pk = [x for x in said[3:] if "Reading package lists" in x or "Setting up" in x or "Removing" in x]
            joined = "\n".join(pk)
            leak = [line for line in joined.splitlines() if "http://" in line or "10.0.2.2" in line]
            check("pkg's output names no archive address", not leak, "\n".join(leak))
            for mp in ("/.linux/tmp", "/.linux/proc", "/.linux/dev", "/.linux"):
                run("umount " + mp)
        finally:
            vm.close()
            srv.shutdown()
        with open(disk, "rb") as f:
            f.seek(446 + 16)                       # partition 2's entry
            ent = f.read(16)
        lba, n = int.from_bytes(ent[8:12], "little"), int.from_bytes(ent[12:16], "little")
        subprocess.run(["dd", f"if={disk}", f"of={img}", "bs=512", f"skip={lba}", f"count={n}", "conv=sparse",
                        "status=none"], check=True)
        p = subprocess.run(["e2fsck", "-fn", img], capture_output=True, text=True)
        check("e2fsck -fn: clean", p.returncode == 0, p.stdout)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("apttest: %d개 중 %d개 통과, %d개 실패" % (len(results), sum(results), len(results) - sum(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
