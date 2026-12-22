#!/usr/bin/env python3
"""drmtest: /dev/dri/card0, Ditto's DRM device (kernel/drivers/drm.c).

    python3 tools/drmtest.py build/ditto.bin build/ditto-initramfs.cpio fonts/*.hex

Boots Ditto twice: on QEMU's standard VGA (the boot framebuffer) and on
a virtio GPU with no VGA.  Each time it runs kmstest (user/win/kmstest.c),
which works the device as Linux programs do (resources, connector, mode,
dumb buffers, SETCRTC, page flips with events, DIRTYFB), and checks on
screen dumps that the screen showed the first buffer, then the second,
then the corner told with DIRTYFB, and that the console came back
afterwards with kmstest's report on it.  On the virtio GPU the buffers
are shown straight from their pages (no copy), on VGA copied.

SPDX-License-Identifier: MIT
"""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import screentest as st  # noqa: E402

RED, GREEN, BLUE, WHITE, MAGENTA = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255), (255, 0, 255)


def near(a, b):
    return all(abs(x - y) < 24 for x, y in zip(a, b))


def classify(m):
    w, h, img = st.read_ppm(m.dump)

    def px(x, y):
        o = (y * w + x) * 3
        return tuple(img[o:o + 3])
    tl, tr, bl, br = px(w // 4, h // 4), px(3 * w // 4, h // 4), px(w // 4, 3 * h // 4), px(3 * w // 4, 3 * h // 4)
    if near(tl, RED) and near(tr, GREEN) and near(bl, BLUE) and near(br, WHITE):
        return "first"
    if near(tl, WHITE) and near(tr, BLUE) and near(bl, GREEN) and near(br, RED):
        return "corner" if near(px(8, 8), MAGENTA) else "second"
    return None


def run(kernel, initrd, glyphs, vga, label, check, direct=None):
    with tempfile.TemporaryDirectory(prefix="drmtest.") as tmp:
        m = st.Machine(kernel, initrd, tmp, vga=vga)
        try:
            m.wait_for(glyphs, lambda ls: any(line.startswith(st.PROMPT) for line in ls), 90)
            with open(os.path.join(tmp, "serial.log"), "rb") as f:
                boot = f.read().decode("utf-8", "replace")
            check(label + ": /dev/dri/card0 made", "drm: /dev/dri/card0" in boot,
                  [line for line in boot.splitlines() if "drm" in line or "fbcon" in line][-3:])
            m.type("kmstest -n 30 -s 4 > /tmp/k.log 2>&1; echo kmstest-end $?\n")
            seen = []
            end = time.time() + 120
            while time.time() < end:
                time.sleep(0.7)
                m.cmd("screendump " + m.dump)
                time.sleep(0.3)
                try:
                    s = classify(m)
                except (OSError, ValueError):
                    continue
                if s and (not seen or seen[-1] != s):
                    seen.append(s)
                if s is None and "corner" in seen:
                    break
            check(label + ": the screen showed both buffers, then the corner",
                  [s for s in seen if s in ("first", "second", "corner")][:1] == ["first"] and "second" in seen
                  and "corner" in seen and seen.index("second") < seen.index("corner"), [seen])
            lines = m.wait_for(glyphs, lambda ls: any(line.startswith("kmstest-end") for line in ls), 60)
            if direct is not None:
                with open(os.path.join(tmp, "serial.log"), "rb") as f:
                    said = "복사 없이" in f.read().decode("utf-8", "replace")
                check(label + (": buffers shown by the GPU with no copy" if direct else ": buffers copied"),
                      said == direct, [said])
            check(label + ": the console came back, kmstest ended with 0", "kmstest-end 0" in lines, lines[-4:])
            m.type("clear; grep -c ok /tmp/k.log; grep -c FAIL /tmp/k.log\n")
            lines = m.wait_for(glyphs, lambda ls: any(line.strip().isdigit() for line in ls), 20)
            nums = [line.strip() for line in lines if line.strip().isdigit()]
            check(label + ": every step of kmstest ok (15 ok, 0 FAIL)", nums[:2] == ["15", "0"], [nums, lines[-4:]])
            m.type("clear; grep flips /tmp/k.log | tail -1\n")
            lines = m.wait_for(glyphs, lambda ls: any("flips a second" in line for line in ls), 20)
            print("    " + label + ": " + " ".join(l.strip() for l in lines if "flips a second" in l))
        finally:
            m.stop()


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

    run(kernel, initrd, glyphs, ("-vga", "std"), "std VGA", check, False)
    run(kernel, initrd, glyphs, ("-vga", "none", "-device", "virtio-gpu-pci"), "virtio-gpu", check, True)
    print("drmtest: %d개 중 %d개 통과, %d개 실패" % (len(results), sum(results), len(results) - sum(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
