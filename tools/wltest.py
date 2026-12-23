#!/usr/bin/env python3
"""wltest: a Wayland program in a Ditto window, through dwl.

    python3 tools/wltest.py build/ditto.bin build/ditto-initramfs.cpio [firefox.tar.xz]

Boots Ditto, starts the window system with dwl (Wayland to dwin) and
/bin/wltest (a Wayland program that speaks the protocol itself), and
checks, on screen dumps and on what the two print to the serial line:
the window opens at its place with the program's colour, frame callbacks
keep coming (the program animates), holding the mouse button in it
reaches the program (it turns orange) and letting go too, the keyboard
comes with an XKB keymap and a key typed reaches the window, the text
cursor the program asks for shows over its picture (the arrow elsewhere),
Hangul typed
after the 한/영 switch arrives as text input (preedit, then commit), resizing the
window by its corner gives the program a configure with the new size and
the new picture fills the window, and the window's X closes it
(xdg_toplevel.close: the program exits).

Then the clipboard: one wltest copies a text, a second pastes it.

Then, on a Debian or Ubuntu host with GTK 3, the same for a real
toolkit: tools/mkrootfs.c builds the Ubuntu disk, GTK's example
(tools/x11/gtkhello.c) runs in a chroot with GDK_BACKEND=wayland and no X
server at all, its window shows its label (no title bar of its own:
dwin draws that), typing into its entry shows the letters, and clicking
its button reaches it.

With Mozilla's Firefox tarball, last: Firefox itself through
tools/dist/wl.sh, no X server: it opens a window that fits the screen
(the first-run terms page is left alone: agreeing is the user's).

SPDX-License-Identifier: MIT
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

# the build tools (tools/*.c), built into build/host
TOOLS = os.environ.get("DITTO_TOOLS") or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "host")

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
            time.sleep(1)
            q = wt.pixels(m)
            # 6 rows below the point: the I-beam's white stem, where the arrow has its black edge
            check("text_cursor_over_the_window", min(q(mid[0], mid[1] + 6)) > 200, [q(mid[0], mid[1] + 6)])
            m.cmd("mouse_button 1")
            ok = wait(lambda: "wltest: button down" in serial(), 5)
            check("mouse_button_reaches_the_program", ok, serial().splitlines()[-3:])
            off = (mid[0] + 60, mid[1] + 40)        # away from the pointer itself
            ok = wait(lambda: wt.near(wt.pixels(m)(*off), ORANGE, 10), 5)
            check("program_redraws_while_held", ok, [wt.pixels(m)(*off)])
            m.cmd("mouse_button 0")
            check("button_release_too", wait(lambda: "wltest: button up" in serial(), 5), serial().splitlines()[-3:])

            check("keyboard_comes_with_a_keymap", re.search(r"wltest: keymap [1-9]\d{4,} bytes", serial()),
                  [l for l in serial().splitlines() if "keymap" in l][-2:])
            m.type("a")
            ok = wait(lambda: "wltest: key 30 down" in serial() and "wltest: key 30 up" in serial(), 5)
            check("keys_reach_the_focused_window", ok, [l for l in serial().splitlines() if "wltest: key" in l][-3:])

            # Hangul: dwin composes it (right Alt is 한/영 in QEMU), the program gets text
            m.press("alt_r")
            m.type("gksrmf")
            time.sleep(0.5)
            m.press("alt_r")
            ok = wait(lambda: 'wltest: commit "한"' in serial() and 'wltest: commit "글"' in serial(), 10)
            check("hangul_comes_as_text_input", ok,
                  [l for l in serial().splitlines() if "preedit" in l or "commit" in l][-4:])
            check("syllable_being_typed_is_preedit", 'wltest: preedit "하"' in serial() or 'wltest: preedit "한"' in serial(),
                  [l for l in serial().splitlines() if "preedit" in l][-4:])

            gx, gy = WIN[0] + WIN[2] - 6, WIN[1] + WIN[3] - 6
            p.drag(gx, gy, gx + 80, gy + 40)
            sizes = wait(lambda: [(int(a), int(b)) for a, b in re.findall(r"wltest: configured (\d+)x(\d+)", serial())
                                  if int(a) > 320 and int(b) > 200])
            check("resize_configures_the_program", sizes, re.findall(r"wltest: configured \S+", serial()))
            nw, nh = sizes[-1] if sizes else (320, 200)
            far = (WIN[0] + nw - 10, WIN[1] + nh - 20)
            ok = wait(lambda: wt.near(wt.pixels(m)(*far), BLUE, 10), 5)
            check("bigger_picture_fills_the_window", ok, [far, wt.pixels(m)(*far)])

            p.to(WIN[0] + nw - 21, WIN[1] - 16)
            time.sleep(0.5)
            q = wt.pixels(m)
            check("arrow_over_the_title_bar", max(q(WIN[0] + nw - 21, WIN[1] - 16 + 6)) < 60,
                  [q(WIN[0] + nw - 21, WIN[1] - 16 + 6)])
            p.click(WIN[0] + nw - 21, WIN[1] - 16)
            ok = wait(lambda: "wltest: closed" in serial(), 10)
            check("close_button_closes_the_program", ok, serial().splitlines()[-3:])
        finally:
            m.stop()
    clipboard_phase(kernel, initrd, glyphs, check)
    gtk_phase(kernel, initrd, glyphs, check)
    if len(sys.argv) > 3 and os.path.isfile(sys.argv[3]):
        firefox_phase(kernel, initrd, glyphs, check, sys.argv[3])
    print("wltest: %d개 중 %d개 통과, %d개 실패" % (len(results), sum(results), len(results) - sum(results)))
    return 0 if all(results) else 1


def clipboard_phase(kernel, initrd, glyphs, check):
    """One wltest copies a text, a second one opened after it pastes it."""
    with tempfile.TemporaryDirectory(prefix="wltest-clip.") as tmp:
        m = st.Machine(kernel, initrd, tmp)
        log = os.path.join(tmp, "serial.log")

        def serial():
            with open(log, "rb") as f:
                return f.read().decode("utf-8", "replace")
        try:
            m.wait_for(glyphs, lambda ls: any(line.startswith(st.PROMPT) for line in ls), 60)
            for line in ["echo '#!/bin/sh' > /tmp/c.sh", "echo 'exec wltest -copy hello-ditto' >> /tmp/c.sh",
                         "echo '#!/bin/sh' > /tmp/p.sh", "echo 'sleep 4; exec wltest -c 0x22aa22 -paste' >> /tmp/p.sh",
                         "chmod +x /tmp/c.sh /tmp/p.sh",
                         "dwin -e /bin/dwl -e /tmp/c.sh -e /tmp/p.sh 2>/dev/ttyS0"]:
                m.type(line + "\n")
                time.sleep(0.5)
            end = time.time() + 40
            while time.time() < end and "wltest: pasted" not in serial():
                time.sleep(0.5)
            check("clipboard_between_wayland_programs", 'wltest: pasted "hello-ditto"' in serial(),
                  [l for l in serial().splitlines() if "wltest" in l and "frame" not in l][-8:])
        finally:
            m.stop()


GTK = "/usr/lib/x86_64-linux-gnu/libgtk-3.so.0"
GWIN = (60, 60, 400, 200)           # gtkhello's window: its default size


def gtk_phase(kernel, initrd, glyphs, check):
    here = os.path.dirname(os.path.abspath(__file__))
    if not shutil.which("dpkg-query") or not shutil.which("debugfs") or not os.path.exists(GTK) \
            or not shutil.which("gcc"):
        print("    (GTK: skipped, needs a Debian or Ubuntu host with GTK 3)")
        return
    with tempfile.TemporaryDirectory(prefix="wltest-gtk.") as tmp:
        img = os.path.join(tmp, "ubuntu.img")
        subprocess.run([os.path.join(TOOLS, "mkrootfs"), img, "1024", "--with-x"], check=True,
                       stdout=subprocess.DEVNULL)
        exe = os.path.join(tmp, "gtkhello")
        subprocess.run(["gcc", "-O2", "-o", exe, os.path.join(here, "x11", "gtkhello.c"), GTK,
                        "/usr/lib/x86_64-linux-gnu/libgobject-2.0.so.0"], check=True)
        for cmd in ("mkdir /usr/local", "mkdir /usr/local/bin", "write %s /usr/local/bin/gtkhello" % exe,
                    "sif /usr/local/bin/gtkhello mode 0100755"):
            subprocess.run(["debugfs", "-w", "-R", cmd, img], capture_output=True)
        m = st.Machine(kernel, initrd, tmp, mem="1536M", disks=[img])
        p = wt.Pointer(m)
        log = os.path.join(tmp, "serial.log")

        def serial():
            with open(log, "rb") as f:
                return f.read().decode("utf-8", "replace")

        def wait(pred, timeout=60):
            end = time.time() + timeout
            while True:
                v = pred()
                if v or time.time() > end:
                    return v
                time.sleep(0.5)
        try:
            m.wait_for(glyphs, lambda ls: any(line.startswith(st.PROMPT) for line in ls), 60)
            env = ("PATH=/usr/bin:/bin HOME=/root LANG=C.UTF-8 WAYLAND_DISPLAY=/tmp/wayland-0 XDG_RUNTIME_DIR=/tmp "
                   "GDK_BACKEND=wayland")
            for line in ["mount /dev/vda /mnt", "mount --bind /dev /mnt/dev", "mount -t proc proc /mnt/proc",
                         "mount -t tmpfs tmpfs /mnt/tmp",
                         "echo '#!/bin/sh' > /tmp/a.sh", "echo '#!/bin/sh' > /tmp/b.sh",
                         "echo 'exec /bin/dwl /mnt/tmp/wayland-0' >> /tmp/a.sh",
                         "echo 'sleep 2; exec chroot /mnt /usr/bin/env -i %s /usr/local/bin/gtkhello' >> /tmp/b.sh" % env,
                         "chmod +x /tmp/a.sh /tmp/b.sh",
                         "DWIN_DEBUG=/dev/ttyS0 dwin -e /tmp/a.sh -e /tmp/b.sh > /dev/ttyS0 2>&1"]:
                m.type(line + "\n")
                time.sleep(1)
            ok = wait(lambda: "gtk window up" in serial(), 120)
            check("gtk_starts_on_wayland_without_x", ok, serial().splitlines()[-5:])
            time.sleep(3)
            px = wt.pixels(m)
            # the label row is GTK's light background; above it dwin's dark title bar, not GTK's
            body = px(GWIN[0] + 20, GWIN[1] + 10)
            check("gtk_window_shows_its_picture", min(body) > 200, [body])
            title = px(GWIN[0] + 200, GWIN[1] - 16)
            check("title_bar_is_dwins", max(title) < 80, [title])
            def entry_ink():
                q = wt.pixels(m)
                return sum(1 for x in range(GWIN[0] + 8, GWIN[0] + 120) for y in range(GWIN[1] + 80, GWIN[1] + 104)
                           if max(q(x, y)) < 110)
            before = entry_ink()
            p.click(GWIN[0] + GWIN[2] // 2, GWIN[1] + 92)
            m.type("hello")
            ok = wait(lambda: entry_ink() > before + 40, 20)
            check("typing_into_a_gtk_entry", ok, [before, entry_ink()])
            latin = entry_ink()
            m.press("alt_r")
            m.type("gksrmf")
            m.press("alt_r")
            ok = wait(lambda: entry_ink() > latin + 60, 20)
            check("hangul_into_a_gtk_entry", ok, [latin, entry_ink()])
            p.click(GWIN[0] + GWIN[2] // 2, GWIN[1] + 157)
            ok = wait(lambda: "clicked 1" in serial(), 20)
            check("gtk_button_clicked_through_wayland", ok, serial().splitlines()[-5:])
        finally:
            m.stop()


def firefox_phase(kernel, initrd, glyphs, check, tar):
    here = os.path.dirname(os.path.abspath(__file__))
    if not shutil.which("dpkg-query") or not shutil.which("debugfs"):
        print("    (Firefox: skipped, needs a Debian or Ubuntu host)")
        return
    with tempfile.TemporaryDirectory(prefix="wltest-ff.") as tmp:
        img = os.path.join(tmp, "ubuntu.img")
        subprocess.run([os.path.join(TOOLS, "mkrootfs"), img, "2560", "--with-x",
                        "--firefox=" + os.path.abspath(tar)], check=True, stdout=subprocess.DEVNULL)
        for cmd in ("mkdir /ditto", "write %s /ditto/wl.sh" % os.path.join(here, "dist", "wl.sh")):
            subprocess.run(["debugfs", "-w", "-R", cmd, img], capture_output=True)
        m = st.Machine(kernel, initrd, tmp, mem="3072M", disks=[img])
        log = os.path.join(tmp, "serial.log")

        def serial():
            with open(log, "rb") as f:
                return f.read().decode("utf-8", "replace")
        try:
            m.wait_for(glyphs, lambda ls: any(line.startswith(st.PROMPT) for line in ls), 60)
            for line in ["mount /dev/vda /mnt", "echo '#!/bin/sh' > /tmp/b.sh",
                         "echo 'sh /mnt/ditto/wl.sh firefox' >> /tmp/b.sh",
                         "echo 'while sleep 3; do cat /mnt/tmp/dwl.log > /dev/ttyS0; done' >> /tmp/b.sh",
                         "chmod +x /tmp/b.sh", "dwin -e /tmp/b.sh"]:
                m.type(line + "\n")
                time.sleep(1)
            end = time.time() + 420
            sizes = []
            while time.time() < end and not sizes:
                sizes = [(int(a), int(b)) for a, b in re.findall(r'dwl: 창 "Mozilla Firefox" (\d+)x(\d+)', serial())]
                time.sleep(3)
            check("firefox_opens_a_window_without_x", sizes, serial().splitlines()[-5:])
            time.sleep(20)
            sizes = [(int(a), int(b)) for a, b in re.findall(r'dwl: 창 "Mozilla Firefox" (\d+)x(\d+)', serial())]
            check("firefox_window_fits_the_screen", sizes and sizes[-1][0] <= wt.W and sizes[-1][1] <= wt.H - 44, sizes)
            m.cmd("screendump " + os.path.join(here, "..", "build", "wltest-firefox.ppm"))
        finally:
            m.stop()


if __name__ == "__main__":
    sys.exit(main())
