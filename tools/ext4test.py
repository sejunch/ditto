#!/usr/bin/env python3
"""ext4test: Ditto reads and writes ext2, ext3 and ext4 disks made by Linux's mke2fs.

    python3 tools/ext4test.py build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress

For each kind of file system, mke2fs (the host's, e2fsprogs) makes an
image holding fsstress (tools/fsstress.c, a static Linux program) and a
directory of 2000 files that e2fsck -D turns into a hashed (htree) one.
Ditto boots with the image as a virtio disk and, from its own shell:

  1. mounts it and runs fsstress from the disk: fragmented files with deep
     extent trees (or indirect blocks), holes, truncation, directories
     with hundreds of names, renames, links, deletes;
  2. unmounts, mounts again and checks everything fsstress wrote;
  3. reads, adds to and removes from the hashed directory.

Then, on the host, e2fsck -fn must find the image clean (block and inode
counts, bitmaps, checksums, directory structure, link counts) and debugfs
must read fsstress's file back byte for byte.

File systems Ditto must not write (a journal waiting to be replayed,
inline data) are mounted read-only: the image must not change at all.

SPDX-License-Identifier: MIT
"""
import hashlib
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time

KERNEL, INITRD, FSSTRESS = sys.argv[1:4]
QEMU = os.environ.get("QEMU", "qemu-system-x86_64")
failures = 0

CONFIGS = [
    # name, mke2fs options, writable
    ("ext4", ["-t", "ext4"], True),
    ("ext4, 1 KiB blocks", ["-t", "ext4", "-b", "1024"], True),
    ("ext4 without metadata_csum", ["-t", "ext4", "-O", "^metadata_csum,uninit_bg"], True),
    ("ext3", ["-t", "ext3"], True),
    ("ext2", ["-t", "ext2"], True),
    ("ext4 with inline_data", ["-t", "ext4", "-O", "inline_data"], False),
    ("ext4 with a journal to replay", ["-t", "ext4"], False),
]


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"  FAIL: {what}")
    if detail:
        print("    " + detail.strip()[-3000:].replace("\n", "\n    "))


def pattern(seed, n):
    out = bytearray(n)
    for o in range(n):
        x = ((o >> 12) * 2654435761 + seed * 40503) & 0xFFFFFFFFFFFFFFFF
        out[o] = ((x >> 7) & 0xFF) ^ ((o * 13) & 0xFF)
    return bytes(out)


class Ditto:
    """Ditto on the serial line, its shell taking one command at a time."""

    def __init__(self, img):
        self.p = subprocess.Popen(
            [QEMU, "-m", "512M", "-no-reboot", "-kernel", KERNEL, "-initrd", INITRD,
             "-append", "console=ttyS0", "-display", "none", "-serial", "stdio", "-monitor", "none",
             "-drive", f"file={img},if=virtio,format=raw"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.buf = b""
        if not self.wait(b"# ", 90):
            raise RuntimeError("Ditto did not boot to a shell")

    def wait(self, tok, t):
        end = time.time() + t
        while tok not in self.buf and time.time() < end:
            r, _, _ = select.select([self.p.stdout], [], [], 0.2)
            if r:
                d = os.read(self.p.stdout.fileno(), 65536)
                if not d:
                    break
                self.buf += d
        if tok not in self.buf:
            return None
        i = self.buf.find(tok)
        out, self.buf = self.buf[:i], self.buf[i + len(tok):]
        return out.decode("utf-8", "replace")

    def run(self, cmd, t=300):
        """Output of cmd (without the echoed line), and its exit status."""
        self.p.stdin.write((cmd + "; echo __S$?__E''ND__\n").encode())
        self.p.stdin.flush()
        out = self.wait(b"__E" + b"ND__", t)
        if out is None:
            raise RuntimeError(f"no answer to: {cmd}")
        i = out.rfind("__S")
        status = int(out[i + 3:].split("__")[0]) if i >= 0 else -1
        # The line editor echoes the command; keep what follows its last echo.
        body = out[:i]
        j = body.rfind("E''ND__")
        body = body[j + 7:] if j >= 0 else body
        body = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", body.replace("\r", ""))
        lines = [l for l in body.split("\n") if l.strip() and "root@ditto" not in l]
        return "\n".join(lines), status

    def close(self):
        self.p.kill()
        self.p.wait()


def make_image(tmp, opts, extra=None):
    src = os.path.join(tmp, "src")
    shutil.rmtree(src, ignore_errors=True)
    os.makedirs(os.path.join(src, "hashed"))
    shutil.copy(FSSTRESS, os.path.join(src, "fsstress"))
    for i in range(1, 2001):
        with open(os.path.join(src, "hashed", f"h{i:04d}"), "w") as f:
            f.write(f"{i}\n")
    with open(os.path.join(src, "small"), "w") as f:
        f.write("small file kept in the inode when inline_data is on\n")
    img = os.path.join(tmp, "disk.img")
    if os.path.exists(img):
        os.unlink(img)
    with open(img, "wb") as f:
        f.truncate(256 << 20)
    subprocess.run(["mkfs.ext4", "-q", "-F", *opts, "-d", src, img], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["e2fsck", "-fyD", img], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if extra:
        extra(img)
    return img


def fsck(img):
    p = subprocess.run(["e2fsck", "-fn", img], capture_output=True, text=True)
    questions = [l for l in p.stdout.splitlines() if l.rstrip().endswith("? no")]
    if p.returncode != 0 or questions:
        fail("e2fsck -fn does not find the file system clean", p.stdout + p.stderr)
        return False
    return True


def debugfs(img, req):
    return subprocess.run(["debugfs", "-R", req, img], capture_output=True).stdout


def writable(name, opts, tmp):
    img = make_image(tmp, opts)
    print(f"  {name}: {subprocess.run(['dumpe2fs', '-h', img], capture_output=True, text=True).stdout.split('Filesystem features:')[1].splitlines()[0].strip()}")
    vm = Ditto(img)
    try:
        fstype = name.split()[0].rstrip(",")
        out, st = vm.run(f"mount -t {fstype} /dev/vda /mnt")
        if st or "read-only" in out:
            fail("mount", out)
            return
        out, st = vm.run("/mnt/fsstress write /mnt", 600)
        if st or "write /mnt: ok" not in out:
            fail("fsstress write", out)
        vm.run("umount /mnt")
        vm.run(f"mount -t {fstype} /dev/vda /mnt")
        out, st = vm.run("/mnt/fsstress verify /mnt", 600)
        if st or "verify /mnt: ok" not in out:
            fail("fsstress verify after a remount", out)
        out, _ = vm.run("ls /mnt/hashed | wc -l")
        if out.strip().split()[-1:] != ["2000"]:
            fail("the hashed directory does not list 2000 names", out)
        out, _ = vm.run("cat /mnt/hashed/h1234 /mnt/hashed/h0001")
        if out.split() != ["1234", "1"]:
            fail("files in the hashed directory read wrong", out)
        vm.run("rm /mnt/hashed/h0005 /mnt/hashed/h1999")
        vm.run("echo added > /mnt/hashed/added")
        out, _ = vm.run("ls /mnt/hashed | wc -l")
        if out.strip().split()[-1:] != ["1999"]:
            fail("the hashed directory has the wrong names after changes", out)
        out, st = vm.run("umount /mnt")
        if st:
            fail("umount", out)
    finally:
        vm.close()
    if fsck(img):
        print("    e2fsck -fn: clean")
    data = debugfs(img, "cat /frag_a")
    if data != pattern(1, 1500 * 4096):
        fail(f"debugfs reads frag_a wrong ({len(data)} bytes)")
    names = set(debugfs(img, "ls -p /hashed").decode(errors="replace").replace("/", " ").split())
    if "added" not in names or "h0005" in names or "h1234" not in names:
        fail("debugfs sees the wrong names in /hashed")
    flags = debugfs(img, "stat /hashed").decode(errors="replace")
    if "Flags: 0x80000" not in flags and "Flags: 0x0" not in flags:
        print("    note: /hashed flags:", flags.split("Flags:")[1].split()[0] if "Flags:" in flags else "?")


def readonly(name, opts, tmp):
    def needs_recovery(img):
        subprocess.run(["debugfs", "-w", "-R", "feature needs_recovery", img],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    img = make_image(tmp, opts, needs_recovery if "journal" in name else None)
    before = hashlib.sha256(open(img, "rb").read()).hexdigest()
    vm = Ditto(img)
    try:
        out, st = vm.run("mount -t ext4 /dev/vda /mnt")
        if st:
            fail("mount", out)
            return
        if "read-only" not in out and "읽기 전용" not in out:
            fail("mounted without saying read-only", out)
        out, _ = vm.run("cat /mnt/small")
        if "small file kept in the inode" not in out:
            fail("small file reads wrong", out)
        out, _ = vm.run("ls /mnt/hashed | wc -l")
        if out.strip().split()[-1:] != ["2000"]:
            fail("the hashed directory does not list 2000 names", out)
        out, st = vm.run("echo x > /mnt/new")
        if st == 0:
            fail("writing to a read-only ext4 succeeded")
        vm.run("umount /mnt")
    finally:
        vm.close()
    if hashlib.sha256(open(img, "rb").read()).hexdigest() != before:
        fail("the image changed though Ditto mounted it read-only")
    else:
        print("    image unchanged")


def main():
    if not shutil.which("mkfs.ext4") or not shutil.which("e2fsck"):
        print("ext4test: e2fsprogs (mkfs.ext4, e2fsck, debugfs) is not installed; skipped")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, opts, rw in CONFIGS:
            print(f"[ {name} ]")
            try:
                (writable if rw else readonly)(name, opts, tmp)
            except Exception as e:  # noqa: BLE001
                fail(f"{name}: {e}")
    print(f"ext4test: {len(CONFIGS)} file systems, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
