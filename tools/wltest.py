#!/usr/bin/env python3
"""wltest: a Wayland program in a Ditto window, through dwl.

    python3 tools/wltest.py build/ditto.bin build/ditto-initramfs.cpio

Boots Ditto, starts the window system with dwl (Wayland to dwin) and
/bin/wltest (a Wayland program that speaks the protocol itself), and
checks, on screen dumps and on what the two print to the serial line:
the window opens at its place with the program's colour, frame callbacks
keep coming (the program animates), holding the mouse button in it
reaches the program (it turns orange) and letting go too, resizing the
window by its corner gives the program a configure with the new size and
the new picture fills the window, and the window's X closes it
(xdg_toplevel.close: the program exits).

SPDX-License-Identifier: MIT
"""
import os
import re
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import screentest as st  # noqa: E402
import wintest as wt  # noqa: E402

WIN = (60, 60, 320, 200)            # the first window's picture: x, y, w, h
BLUE = (0x25, 0x63, 0xEB)
ORANGE = (0xF9, 0x73, 0x16)


def main():
    kernel, initrd = sys.argv[1:3]
    fonts = sorted(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts", f)
                   for f in os.listdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts"))
                   if f.endswith(".hex"))
    glyphs = st.load_glyphs(fonts)
    results = []

    def check(name, ok, detail=()):
        results.append(bool(ok))
        print("    %s %s" % ("ok  " if ok else "FAIL", name))
        if not ok:
            for line in detail:
                print("         | " + str(line))

    with tempfile.TemporaryDirectory(prefix="wltest.") as tmp:
        m = st.Machine(kernel, initrd, tmp)
        p = wt.Pointer(m)
        log = os.path.join(tmp, "serial.log")

        def serial():
            with open(log, "rb") as f:
                return f.read().decode("utf-8", "replace")

        def wait(pred, timeout=20):
            end = time.time() + timeout
            while True:
                v = pred()
                if v or time.time() > end:
                    return v
                time.sleep(0.3)

        try:
            m.wait_for(glyphs, lambda ls: any(line.startswith(st.PROMPT) for line in ls), 60)
            m.type("DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dwl -e /bin/wltest 2>/dev/ttyS0\n")
            check("dwl_starts", wait(lambda: "dwl: Wayland" in serial()), serial().splitlines()[-5:])
            check("program_is_configured", wait(lambda: "wltest: configured 320x200" in serial()),
                  serial().splitlines()[-5:])
            check("frame_callbacks_come", wait(lambda: "wltest: frame 3" in serial()), serial().splitlines()[-5:])
            px = wt.pixels(m)
            mid = (WIN[0] + WIN[2] // 2, WIN[1] + WIN[3] // 2)
            check("window_shows_the_programs_picture", wt.near(px(*mid), BLUE, 10), [px(*mid)])
            t0 = time.time()
            ok = wait(lambda: "wltest: frame 60" in serial(), 30)
            check("program_animates_on_frame_callbacks", ok, ["%.1f s" % (time.time() - t0)])

            p.to(*mid)
            m.cmd("mouse_button 1")
            ok = wait(lambda: "wltest: button down" in serial(), 5)
            check("mouse_button_reaches_the_program", ok, serial().splitlines()[-3:])
            off = (mid[0] + 60, mid[1] + 40)        # away from the pointer itself
            ok = wait(lambda: wt.near(wt.pixels(m)(*off), ORANGE, 10), 5)
            check("program_redraws_while_held", ok, [wt.pixels(m)(*off)])
            m.cmd("mouse_button 0")
            check("button_release_too", wait(lambda: "wltest: button up" in serial(), 5), serial().splitlines()[-3:])

            gx, gy = WIN[0] + WIN[2] - 6, WIN[1] + WIN[3] - 6
            p.drag(gx, gy, gx + 80, gy + 40)
            sizes = wait(lambda: [(int(a), int(b)) for a, b in re.findall(r"wltest: configured (\d+)x(\d+)", serial())
                                  if int(a) > 320 and int(b) > 200])
            check("resize_configures_the_program", sizes, re.findall(r"wltest: configured \S+", serial()))
            nw, nh = sizes[-1] if sizes else (320, 200)
            far = (WIN[0] + nw - 10, WIN[1] + nh - 20)
            ok = wait(lambda: wt.near(wt.pixels(m)(*far), BLUE, 10), 5)
            check("bigger_picture_fills_the_window", ok, [far, wt.pixels(m)(*far)])

            p.click(WIN[0] + nw - 21, WIN[1] - 16)
            ok = wait(lambda: "wltest: closed" in serial(), 10)
            check("close_button_closes_the_program", ok, serial().splitlines()[-3:])
        finally:
            m.stop()
    print("wltest: %d개 중 %d개 통과, %d개 실패" % (len(results), sum(results), len(results) - sum(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
