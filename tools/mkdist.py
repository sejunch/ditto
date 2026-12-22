#!/usr/bin/env python3
"""mkdist.py: a folder someone can boot Ditto from without building it.

    dist/ditto.img      the disk image: QEMU boots it like a PC (BIOS, MBR,
                        Ditto's loader), and written to a USB stick it boots
                        a PC with a BIOS or with UEFI (its EFI partition)
    dist/ditto.bin      the kernel and its initramfs, for QEMU's -kernel or
    dist/ditto-initramfs.cpio   GRUB (docs/booting.md)
    dist/run.sh, run.bat        start QEMU with the screen, network and sound
    dist/quake.qcow2    (when given the games) ext4 disks, compressed, with
    dist/q3.qcow2       GLQuake, and the Quake III engine with OpenArena,
                        each with the script that starts it
    dist/ditto.qcow2    (with --linux, in place of ditto.img) the same disk with
                        partition 2 holding the files Linux programs use, taken
                        from the build host (tools/mkrootfs.py --with-x): bash,
                        python3, git, apt and dpkg for pkg install, Xvfb, GTK 3,
                        ImageMagick, with --firefox TAR Mozilla's Firefox; QEMU
                        writes to it, so what pkg installs stays
    dist/ditto-usb.img.xz   that disk raw and compressed, to write to a USB
                        stick (Rufus and balenaEtcher take .xz)
    dist/시작하기.md     docs/quickstart.md
    dist/버전.txt        the commit and the date it was made

usage: mkdist.py OUT KERNEL INITRD DISK [--quake EXE GAME] [--q3 OUT GAME]
                  [--linux --boot MBR LOADER EFI|- [--firefox TAR]]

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


def game_disk(out, name, fill):
    """an ext4 disk out/NAME.qcow2 (NAME.img without qemu-img) whose root
    holds what fill(dir) puts there.  qcow2 because it is compressed: the
    project folder takes files under 500 MB, and QEMU reads it as is."""
    with tempfile.TemporaryDirectory(prefix="mkdist.") as tmp:
        disk = os.path.join(tmp, "disk")
        os.makedirs(disk)
        fill(disk)
        size = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(disk) for f in fs)
        img = os.path.join(tmp, name + ".img")
        mb = size // (1 << 20) * 9 // 8 + 64
        subprocess.run(["mke2fs", "-q", "-t", "ext4", "-L", name, "-d", disk, img, "%dM" % mb],
                       check=True, stdout=subprocess.DEVNULL)
        for old in (name + ".img", name + ".qcow2"):
            if os.path.exists(os.path.join(out, old)):
                os.unlink(os.path.join(out, old))
        if shutil.which("qemu-img"):
            dst = os.path.join(out, name + ".qcow2")
            subprocess.run(["qemu-img", "convert", "-c", "-O", "qcow2", img, dst], check=True)
        else:
            dst = os.path.join(out, name + ".img")
            shutil.move(img, dst)
        print("mkdist: %s %d MB (파일 %d MB)" % (os.path.basename(dst), os.path.getsize(dst) >> 20, size >> 20))


def quake_disk(out, exe, game):
    def fill(disk):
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
    game_disk(out, "quake", fill)


def q3_disk(out, build, game):
    def fill(disk):
        q = os.path.join(disk, "q3")
        base = os.path.join(q, "baseoa")
        os.makedirs(base)
        shutil.copy(os.path.join(build, "ioquake3.exe"), q)
        # the data, without what the test runs left behind
        top = os.listdir(os.path.join(game, "baseoa"))
        skip = {"screenshots", "demos", "qconsole.log", "games.log", "q3config.cfg", "challenges.dat"}
        skip |= {n for n in top if (n.endswith(".cfg") and n != "default.cfg") or n.endswith(".dll")}
        copy_tree(os.path.join(game, "baseoa"), base, skip)
        for n in os.listdir(os.path.join(build, "baseoa")):
            if n.endswith(".dll"):
                shutil.copy(os.path.join(build, "baseoa", n), base)
        shutil.copy(os.path.join(here, "dist", "q3.sh"), disk)
    game_disk(out, "q3", fill)


def linux_disk(out, kernel, initrd, boot, firefox=None):
    """ditto.qcow2 and ditto-usb.img.xz: the Ditto disk with an 8 GiB
    partition 2 (room for pkg install) holding X and GTK (mkrootfs
    --with-x), /ditto/x.sh and wl.sh, the GTK example
    /usr/local/bin/gtkhello and, given its tarball, Firefox."""
    with tempfile.TemporaryDirectory(prefix="mkdist.") as tmp:
        img = os.path.join(tmp, "linux.img")
        extra = ["--firefox=" + os.path.abspath(firefox)] if firefox else []
        subprocess.run([sys.executable, os.path.join(here, "mkrootfs.py"), img, "8192", "--with-x"] + extra,
                       check=True)

        def debugfs(cmd):
            subprocess.run(["debugfs", "-w", "-R", cmd, img], check=True, capture_output=True)
        debugfs("mkdir /ditto")
        debugfs("write %s /ditto/x.sh" % os.path.join(here, "dist", "x.sh"))
        debugfs("write %s /ditto/wl.sh" % os.path.join(here, "dist", "wl.sh"))
        gtk = "/usr/lib/x86_64-linux-gnu/libgtk-3.so.0"
        if shutil.which("gcc") and os.path.exists(gtk):
            exe = os.path.join(tmp, "gtkhello")
            subprocess.run(["gcc", "-O2", "-o", exe, os.path.join(here, "x11", "gtkhello.c"), gtk,
                            "/usr/lib/x86_64-linux-gnu/libgobject-2.0.so.0"], check=True)
            for d in ("/usr/local", "/usr/local/bin"):
                subprocess.run(["debugfs", "-w", "-R", "mkdir " + d, img], capture_output=True)
            debugfs("write %s /usr/local/bin/gtkhello" % exe)
            debugfs("sif /usr/local/bin/gtkhello mode 0100755")
        mbr, loader, efi = boot
        full = os.path.join(tmp, "ditto-full.img")
        cmd = [sys.executable, os.path.join(here, "mkdisk.py"), "--mbr", mbr, "--loader", loader, "--kernel", kernel,
               "--initrd", initrd, "--timeout", "3", "--data", img, "-o", full]
        if efi != "-":
            cmd += ["--efi", efi]
        subprocess.run(cmd, check=True)
        os.unlink(img)
        # one Ditto disk now: the old separate pieces go
        for old in ("linux.img", "linux.qcow2", "ditto.img", "ditto.qcow2", "ditto-usb.img.xz"):
            if os.path.exists(os.path.join(out, old)):
                os.unlink(os.path.join(out, old))
        dst = os.path.join(out, "ditto.qcow2")
        subprocess.run(["qemu-img", "convert", "-c", "-O", "qcow2", full, dst], check=True)
        print("mkdist: %s %d MB" % (os.path.basename(dst), os.path.getsize(dst) >> 20))
        usb = os.path.join(out, "ditto-usb.img.xz")
        with open(usb, "wb") as f:
            subprocess.run(["xz", "-T0", "-6", "-c", full], stdout=f, check=True)
        print("mkdist: %s %d MB" % (os.path.basename(usb), os.path.getsize(usb) >> 20))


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
    if quake:
        quake_disk(out, *quake)
    if q3:
        q3_disk(out, *q3)
    if "--linux" in sys.argv:
        ff = opt("--firefox", 1)
        linux_disk(out, kernel, initrd, opt("--boot", 3), ff[0] if ff else None)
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
