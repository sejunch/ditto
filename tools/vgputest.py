#!/usr/bin/env python3
"""vgputest: Ditto's screen on a virtio GPU with no VGA behind it.

    python3 tools/vgputest.py build/ditto.bin build/ditto-initramfs.cpio fonts/*.hex

QEMU with -vga none -device virtio-gpu-pci: the only display is the
virtio GPU, which has no framebuffer of its own.  Checks, on screen
dumps of that display: the console comes up at the display's size with
the shell prompt (so the driver's memory reaches the host), typed text
and Hangul show, and the window system (dwin on /dev/fb0, mapped from
that memory) draws its task bar and a terminal window.

SPDX-License-Identifier: MIT
"""
import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import screentest as st  # noqa: E402


def main():
    kernel, initrd = sys.argv[1:3]
    glyphs = st.load_glyphs(sys.argv[3:])
    results = []

    def check(name, ok, detail=()):
        results.append(bool(ok))
        print("    %s %s" % ("ok  " if ok else "FAIL", name))
        if not ok:
            for line in detail:
                print("         | " + str(line))

    with tempfile.TemporaryDirectory(prefix="vgputest.") as tmp:
        m = st.Machine(kernel, initrd, tmp, vga=("-vga", "none", "-device", "virtio-gpu-pci"))
        log = os.path.join(tmp, "serial.log")
        try:
            lines = m.wait_for(glyphs, lambda ls: any(line.startswith(st.PROMPT) for line in ls), 60)
            with open(log, "rb") as f:
                boot = f.read().decode("utf-8", "replace")
            check("driver_finds_the_gpu", re.search(r"virtio-gpu: 1af4:1050, 화면 \d+x\d+", boot),
                  [line for line in boot.splitlines() if "virtio" in line or "fbcon" in line][-3:])
            check("console_on_the_virtio_screen", any(line.startswith(st.PROMPT) for line in lines), lines[-3:])
            w, h, _ = st.read_ppm(m.dump)
            size = re.search(r"화면 (\d+)x(\d+)", boot)
            check("screen_is_the_displays_size", size and (w, h) == (int(size.group(1)), int(size.group(2))),
                  [(w, h), size.group(0) if size else None])
            m.type("echo hello\n")
            lines = m.wait_for(glyphs, lambda ls: "hello" in ls, 10)
            check("typed_text_shows", "hello" in lines, lines[-3:])
            m.type("dwin -e /bin/dterm\n")
            time.sleep(8)
            m.cmd("screendump " + m.dump)
            time.sleep(1)
            w, h, img = st.read_ppm(m.dump)

            def px(x, y):
                o = (y * w + x) * 3
                return tuple(img[o:o + 3])
            bar, start = px(w // 2, h - 10), px(14, h - 34)
            check("window_system_draws_on_it", max(bar) < 60 and start[2] > 200, [bar, start])
        finally:
            m.stop()
    print("vgputest: %d개 중 %d개 통과, %d개 실패" % (len(results), sum(results), len(results) - sum(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
