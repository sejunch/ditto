#!/usr/bin/env python3
"""firefoxtest: Mozilla's own Firefox, unmodified, draws a page on Ditto.

    python3 tools/firefoxtest.py KERNEL INITRD FIREFOX.tar.xz

tools/mkrootfs.c builds the Ubuntu disk with X, GTK and Firefox
(--firefox), the test page tools/firefox/page.html goes in /root, and
Ditto boots with the disk, mounts it, and runs

    firefox --headless --screenshot /tmp/shot.png file:///root/page.html

in a chroot (Firefox's own sandbox off: Ditto has no seccomp yet).  The
picture comes back over the disk and must show the page: its background,
the heading in Hangul and Latin, the result of the page's JavaScript and
the CSS gradient, colour for colour where the page sets one.

Skipped without the tarball or on a host that is not Debian or Ubuntu.

SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dittovm import Ditto  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
# the build tools (tools/*.c), built into build/host
TOOLS = os.environ.get("DITTO_TOOLS") or os.path.join(os.path.dirname(HERE), "build", "host")
ENV = ("HOME=/root PATH=/usr/bin:/bin LANG=C.UTF-8 MOZ_CRASHREPORTER_DISABLE=1 MOZ_DISABLE_CONTENT_SANDBOX=1 "
       "MOZ_DISABLE_GMP_SANDBOX=1 MOZ_DISABLE_RDD_SANDBOX=1 MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1")


def near(a, b, d=12):
    return all(abs(x - y) <= d for x, y in zip(a, b))


def main():
    kernel, initrd, tar = sys.argv[1:4]
    if not os.path.isfile(tar) or not shutil.which("dpkg-query") or not shutil.which("debugfs"):
        print("firefoxtest: skipped (needs the Firefox tarball and a Debian or Ubuntu host)")
        return 0
    try:
        from PIL import Image
    except ImportError:
        print("firefoxtest: skipped (needs Python's PIL to read the picture)")
        return 0
    results = []

    def check(name, ok, detail=""):
        results.append(ok)
        print("    %s %s%s" % ("ok  " if ok else "FAIL", name, "" if ok else "  | " + str(detail)))

    with tempfile.TemporaryDirectory(prefix="firefoxtest.") as tmp:
        img = os.path.join(tmp, "ubuntu.img")
        subprocess.run([os.path.join(TOOLS, "mkrootfs"), img, "2560", "--with-x",
                        "--firefox=" + os.path.abspath(tar)], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["debugfs", "-w", "-R", "write %s /root/page.html" % os.path.join(HERE, "firefox", "page.html"),
                        img], check=True, capture_output=True)
        vm = Ditto(kernel, initrd, [img], mem="3072M", cpus=int(os.environ.get("DITTO_CPUS", "4")))
        try:
            for c in ["mount /dev/vda /mnt", "mount --bind /dev /mnt/dev", "mount -t proc proc /mnt/proc",
                      "mount -t tmpfs tmpfs /mnt/tmp"]:
                out, st = vm.run(c)
                check("setup: " + c, st == 0, out)
            out, st = vm.run("chroot /mnt /usr/bin/env -i %s /usr/bin/firefox --version" % ENV, 120)
            check("firefox_version", st == 0 and "Mozilla Firefox" in out, out[-300:])
            t0 = time.time()
            out, st = vm.run("chroot /mnt /usr/bin/env -i %s /usr/bin/firefox --headless --screenshot "
                             "/root/shot.png --window-size 800,400 file:///root/page.html > /mnt/tmp/ff.log 2>&1; "
                             "echo status=$?; tail -5 /mnt/tmp/ff.log" % ENV, 900)
            took = time.time() - t0
            check("firefox_draws_the_page", "status=0" in out, out[-600:])
            print("      Firefox가 페이지를 그리는 데 %.0f초" % took)
            for c in ["sync", "umount /mnt/tmp", "umount /mnt/proc", "umount /mnt/dev", "umount /mnt"]:
                vm.run(c)
        finally:
            vm.close()
        shot = os.path.join(tmp, "shot.png")
        subprocess.run(["debugfs", "-R", "dump /root/shot.png " + shot, img], capture_output=True)
        if not os.path.exists(shot) or os.path.getsize(shot) == 0:
            check("picture_came_back", False, "no /root/shot.png on the disk")
        else:
            im = Image.open(shot).convert("RGB")
            check("picture_is_800x400", im.size == (800, 400), im.size)
            px = lambda x, y: im.getpixel((x, y))
            check("page_background", near(px(600, 300), (0xee, 0xf2, 0xff)), px(600, 300))
            # The gradient box (200x80 at about 8,119): blue on the left, pink on the right.
            check("css_gradient_starts_blue", near(px(14, 160), (0x25, 0x63, 0xeb), 30), px(14, 160))
            check("css_gradient_ends_pink", near(px(202, 160), (0xdb, 0x27, 0x77), 30), px(202, 160))
            dark = sum(1 for x in range(8, 500) for y in range(25, 60) if sum(px(x, y)) < 150)
            check("heading_is_drawn", dark > 1500, dark)
            js = sum(1 for x in range(8, 130) for y in range(85, 102) if sum(px(x, y)) < 300)
            check("javascript_line_is_drawn", js > 150, js)
            keep = os.path.join(os.path.dirname(os.path.abspath(kernel)), "firefoxtest.png")
            shutil.copy(shot, keep)
            print("      그림: " + keep)
    print("firefoxtest: %d개 중 %d개 통과, %d개 실패" % (len(results), sum(results), len(results) - sum(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
