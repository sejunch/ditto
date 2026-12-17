#!/usr/bin/env python3
"""winshot: pictures of Ditto's desktop, for the README (docs/img).

Boots the image in QEMU, starts the window system with a terminal and a
clock, and saves the screen as PNG: once as it is, and once with the app
launcher open, with all its apps and with a search typed into it.

    python3 tools/winshot.py build/ditto.bin build/ditto-initramfs.cpio OUT_DIR fonts/*.hex

SPDX-License-Identifier: MIT
"""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import screentest as st  # noqa: E402
import wintest  # noqa: E402
from PIL import Image  # noqa: E402


def save(m, path):
    m.cmd("screendump " + m.dump)
    time.sleep(1.0)
    w, h, img = st.read_ppm(m.dump)
    Image.frombytes("RGB", (w, h), bytes(img)).save(path, optimize=True)
    print("winshot: " + path)


def main(kernel, initrd, out, fonts):
    glyphs = st.load_glyphs(fonts)
    os.makedirs(out, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="winshot.") as tmp:
        m = st.Machine(kernel, initrd, tmp)
        p = wintest.Pointer(m)
        try:
            m.wait_for(glyphs, lambda ls: any(l.startswith(st.PROMPT) for l in ls), 60)
            m.type("DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dterm\n")
            time.sleep(8)
            m.type("uname -a; cat /proc/ditto/version\n")
            p.click(*wintest.START)
            p.click(*wintest.tile(1))                       # the clock
            time.sleep(4)
            p.to(700, 200)
            save(m, os.path.join(out, "desktop.png"))
            p.click(*wintest.START)
            p.to(*wintest.tile(3))
            time.sleep(1)
            save(m, os.path.join(out, "launcher-all.png"))
            m.press("alt_r")
            m.type("rm")                                    # 그, as it is typed
            time.sleep(1)
            save(m, os.path.join(out, "launcher.png"))
            m.press("alt_r")
            m.press("esc")
        finally:
            m.stop()


if __name__ == "__main__":
    if len(sys.argv) < 5:
        print(__doc__.split("\n\n")[2].strip(), file=sys.stderr)
        sys.exit(2)
    main(sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:])
