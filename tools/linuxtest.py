#!/usr/bin/env python3
"""linuxtest: Ubuntu's own programs, unmodified, run on Ditto.

    python3 tools/linuxtest.py build/ditto.bin build/ditto-initramfs.cpio

tools/mkrootfs.py copies a small Ubuntu (bash, coreutils, python3, perl,
git, gcc, make, vim, ...) from the build host into an ext4 image.  Ditto
boots with the image as a virtio disk and, from its own shell, mounts it,
binds /dev, mounts /proc and a /tmp, and runs tools/linux-check.sh inside
`chroot /mnt /bin/bash`.  Every line of that script must pass.  Then the
disk is unmounted and the host's e2fsck must find it clean.

The host must be Debian or Ubuntu (dpkg) with the packages installed;
elsewhere the test is skipped.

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

KERNEL, INITRD = sys.argv[1:3]
HERE = os.path.dirname(os.path.abspath(__file__))
MIN_TESTS = 40


def main():
    if not shutil.which("dpkg-query") or not shutil.which("mkfs.ext4") or not shutil.which("gcc"):
        print("linuxtest: skipped (needs a Debian or Ubuntu host with gcc and e2fsprogs)")
        return 0
    tmp = tempfile.mkdtemp(prefix="linuxtest-")
    failures = []
    try:
        img = os.path.join(tmp, "ubuntu.img")
        subprocess.run([sys.executable, os.path.join(HERE, "mkrootfs.py"), img, "1024", "--with-gcc"],
                       check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["debugfs", "-w", "-R", f"write {os.path.join(HERE, 'linux-check.sh')} /root/check.sh", img],
                       check=True, capture_output=True)
        vm = Ditto(KERNEL, INITRD, [img])
        try:
            for cmd in ["mount /dev/vda /mnt", "mount --bind /dev /mnt/dev",
                        "mount -t proc proc /mnt/proc", "mount -t tmpfs tmpfs /mnt/tmp"]:
                out, st = vm.run(cmd)
                if st:
                    failures.append(f"{cmd}: {out}")
            out, st = vm.run("chroot /mnt /bin/bash /root/check.sh", 1500)
            for line in out.splitlines():
                if line.startswith(("ok ", "FAIL ")):
                    print("  " + line)
            m = re.search(r"check\.sh: (\d+) passed, (\d+) failed", out)
            if not m:
                failures.append("linux-check.sh did not finish:\n" + out[-2000:])
            else:
                passed, failed = int(m[1]), int(m[2])
                if failed or passed < MIN_TESTS:
                    failures.append(f"{passed} passed, {failed} failed")
            for mp in ["/mnt/tmp", "/mnt/proc", "/mnt/dev", "/mnt"]:
                out, st = vm.run(f"umount {mp}")
                if st:
                    failures.append(f"umount {mp}: {out}")
        finally:
            vm.close()
        p = subprocess.run(["e2fsck", "-fn", img], capture_output=True, text=True)
        if p.returncode != 0:
            failures.append("e2fsck -fn:\n" + p.stdout[-2000:])
        else:
            print("  e2fsck -fn: clean")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    for f in failures:
        print("  FAIL: " + f)
    print(f"linuxtest: {'ok' if not failures else f'{len(failures)} failure(s)'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
