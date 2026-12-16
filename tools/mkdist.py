#!/usr/bin/env python3
"""mkdist.py: a folder someone can boot Ditto from without building it.

    dist/ditto.img      the disk image: QEMU boots it like a PC (BIOS, MBR,
                        Ditto's loader), and written to a USB stick it boots
                        a PC in BIOS or legacy (CSM) mode
    dist/ditto.bin      the kernel and its initramfs, for QEMU's -kernel or
    dist/ditto-initramfs.cpio   GRUB (docs/booting.md)
    dist/run.sh, run.bat        start QEMU with the screen, network and sound
    dist/games.img      (when given the games) an ext4 disk with GLQuake and
                        the Quake III engine with OpenArena, and the scripts
                        that start them
    dist/시작하기.md     docs/quickstart.md
    dist/버전.txt        the commit and the date it was made

usage: mkdist.py OUT KERNEL INITRD DISK [--quake EXE GAME] [--q3 OUT GAME]

SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(here)


def opt(name, n):
    if name not in sys.argv:
        return None
    i = sys.argv.index(name)
    return sys.argv[i + 1:i + 1 + n]


def copy_tree(src, dst, skip=()):
    for d, dirs, files in os.walk(src):
        rel = os.path.relpath(d, src)
        dirs[:] = [x for x in dirs if os.path.normpath(os.path.join(rel, x)) not in skip]
        os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for f in files:
            if os.path.normpath(os.path.join(rel, f)) not in skip:
                shutil.copy(os.path.join(d, f), os.path.join(dst, rel, f))


def games_image(out, quake, q3):
    with tempfile.TemporaryDirectory(prefix="mkdist.") as tmp:
        disk = os.path.join(tmp, "disk")
        os.makedirs(disk)
        if quake:
            exe, game = quake
            q = os.path.join(disk, "quake")
            os.makedirs(os.path.join(q, "id1"))
            shutil.copy(exe, q)
            for n in os.listdir(os.path.join(game, "id1")):
                src = os.path.join(game, "id1", n)
                if n.lower().endswith(".pak"):
                    shutil.copy(src, os.path.join(q, "id1"))
                elif n == "maps" and os.path.isdir(src):
                    shutil.copytree(src, os.path.join(q, "id1", "maps"))
            shutil.copy(os.path.join(here, "dist", "quake.sh"), disk)
        if q3:
            build, game = q3
            q = os.path.join(disk, "q3")
            base = os.path.join(q, "baseoa")
            os.makedirs(base)
            shutil.copy(os.path.join(build, "ioquake3.exe"), q)
            # the data, without what the test runs left behind
            copy_tree(os.path.join(game, "baseoa"), base,
                      skip={"screenshots", "demos", "qconsole.log", "games.log", "q3config.cfg"} |
                           {n for n in os.listdir(os.path.join(game, "baseoa"))
                            if n.endswith(".cfg") and n != "default.cfg" or n.endswith(".dll")})
            for n in os.listdir(os.path.join(build, "baseoa")):
                if n.endswith(".dll"):
                    shutil.copy(os.path.join(build, "baseoa", n), base)
            shutil.copy(os.path.join(here, "dist", "q3.sh"), disk)
        size = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(disk) for f in fs)
        img = os.path.join(out, "games.img")
        if os.path.exists(img):
            os.unlink(img)
        mb = size // (1 << 20) * 9 // 8 + 128
        subprocess.run(["mke2fs", "-q", "-t", "ext4", "-L", "games", "-d", disk, img, "%dM" % mb],
                       check=True, stdout=subprocess.DEVNULL)
        print("mkdist: games.img %d MB (%s)" % (mb, ", ".join(
            x for x, y in (("GLQuake", quake), ("Quake III + OpenArena", q3)) if y)))


def main():
    out, kernel, initrd, disk = sys.argv[1:5]
    os.makedirs(out, exist_ok=True)
    for f in (kernel, initrd, disk):
        shutil.copy(f, out)
    for f in ("run.sh", "run.bat"):
        shutil.copy(os.path.join(here, "dist", f), out)
    os.chmod(os.path.join(out, "run.sh"), 0o755)
    with open(os.path.join(here, "dist", "run.bat"), "rb") as f:     # Windows wants CRLF
        bat = f.read().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
    with open(os.path.join(out, "run.bat"), "wb") as f:
        f.write(bat)
    shutil.copy(os.path.join(root, "docs", "quickstart.md"), os.path.join(out, "시작하기.md"))
    quake, q3 = opt("--quake", 2), opt("--q3", 2)
    if quake or q3:
        games_image(out, quake, q3)
    try:
        rev = subprocess.run(["git", "-c", "safe.directory=*", "-C", root, "log", "-1", "--format=%h %s"],
                             capture_output=True, text=True).stdout.strip()
    except OSError:
        rev = "?"
    with open(os.path.join(out, "버전.txt"), "w") as f:
        f.write("Ditto, 커밋 %s\n만든 때 %s\n" % (rev, time.strftime("%Y-%m-%d %H:%M %Z")))
    print("mkdist: %s 에 만듦" % out)


if __name__ == "__main__":
    main()
