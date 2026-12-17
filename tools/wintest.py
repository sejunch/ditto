#!/usr/bin/env python3
"""wintest: drives Ditto's window system with the keyboard and the mouse.

Boots the Ditto image in QEMU (standard VGA, PS/2 keyboard and mouse),
starts the window system from the console with a terminal, and then uses
it the way a person would: typing in the terminal (Hangul too), opening
the app launcher, starting the clock from it, finding the paint program
by typing its name in Hangul, dragging a window by its
title bar, switching with Alt+Tab, resizing the terminal by its corner
(bigger, then smaller), closing a window with its X, writing a file in the
text editor and putting it in the trash with the file manager, and
leaving with Ctrl+Alt+Backspace.  Each step is checked on screen dumps: text by
matching cells against the font (tools/screentest.py), the rest by the
colours of the pixels.

    python3 tools/wintest.py build/ditto.bin build/ditto-initramfs.cpio fonts/*.hex

SPDX-License-Identifier: MIT
"""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import screentest as st  # noqa: E402

W, H = 1024, 768
# Where things are on a 1024x768 screen (see user/win/server.c).
BAR_H = 44
START = (26, H - BAR_H + 22)            # the launcher button, left on the task bar
LAUNCHER = ((W - 600) // 2, (H - BAR_H - 440) // 2)    # its panel's top left
SEARCH = (LAUNCHER[0] + 300, LAUNCHER[1] + 40)          # inside the search box
SEARCH_BG = (0x26, 0x2a, 0x33)
TITLE_ON = (0x2b, 0x2f, 0x37)           # title bar of the window with the keyboard
TITLE_OFF = (0x1f, 0x22, 0x27)
PAINT = (124, 116)                      # the third window: where its picture starts
TERM = (60, 60, 648, 408)               # the first window's picture: x, y, w, h
CLOCK = (92, 88, 240, 300)              # the second window (cascaded)
STEP = 5                                # below the server's acceleration threshold


def tile(i):
    """The middle of the i-th app shown in the launcher (0 is the
    terminal, 1 the clock, then 시스템 정보, 그림판 and the caves)."""
    return (LAUNCHER[0] + 20 + (i % 5) * 112 + 56, LAUNCHER[1] + 80 + (i // 5) * 104 + 38)


def near(c, want, tol=6):
    return all(abs(a - b) <= tol for a, b in zip(c, want))


class Pointer:
    """The mouse.  QEMU may merge quick moves into one packet, and dwin
    speeds up big ones, so the pointer is steered: dwin (started with
    DWIN_DEBUG=/dev/ttyS0) reports where it is after every packet, and
    small steps go toward the target until it is there."""

    def __init__(self, m):
        self.m = m
        self.log = os.path.join(m.tmp, "serial.log")

    def where(self):
        with open(self.log, "rb") as f:
            data = f.read().decode("utf-8", "replace")
        i = data.rfind("dwin: pointer ")
        if i < 0:
            return None
        parts = data[i:].split("\n", 1)[0].split()
        return int(parts[2]), int(parts[3])

    def to(self, x, y):
        for _ in range(2000):
            now = self.where()
            if now == (x, y):
                return
            if now is None:
                now = (W // 2, H // 2)
                self.m.cmd("mouse_move 1 0")
                time.sleep(0.1)
                continue
            dx = max(-STEP, min(STEP, x - now[0]))
            dy = max(-STEP, min(STEP, y - now[1]))
            self.m.cmd("mouse_move %d %d" % (dx, dy))
            time.sleep(0.025)
        raise RuntimeError("pointer stuck at %s, wanted %s" % (self.where(), (x, y)))

    def click(self, x, y, button=1):
        self.to(x, y)
        self.m.cmd("mouse_button %d" % button)
        time.sleep(0.15)
        self.m.cmd("mouse_button 0")
        time.sleep(0.4)

    def drag(self, x0, y0, x1, y1):
        self.to(x0, y0)
        self.m.cmd("mouse_button 1")
        time.sleep(0.15)
        self.to(x1, y1)
        time.sleep(0.15)
        self.m.cmd("mouse_button 0")
        time.sleep(0.6)


def pixels(m):
    m.cmd("screendump " + m.dump)
    for _ in range(50):
        if os.path.exists(m.dump) and os.path.getsize(m.dump) >= W * H * 3:
            break
        time.sleep(0.05)
    time.sleep(0.1)
    w, h, img = st.read_ppm(m.dump)

    def px(x, y):
        o = (y * w + x) * 3
        return tuple(img[o:o + 3])
    return px


def is_focused_title(c):
    return near(c, TITLE_ON, 3)


def is_white(c):
    return min(c) > 235


def white_share(px, cx, cy, half=30):
    n = tot = 0
    for y in range(cy - half, cy + half, 3):
        for x in range(cx - half, cx + half, 3):
            tot += 1
            n += is_white(px(x, y))
    return n / tot


def term_lines(m, glyphs, x0=TERM[0] + 4, y0=TERM[1] + 4, cols=80, rows=25):
    """The terminal's text: its cells, cut out of a screen dump and read
    against the font."""
    m.screen(glyphs)
    w, h, img = st.read_ppm(m.dump)
    cw, ch = cols * st.CELL_W, rows * st.CELL_H
    out = bytearray()
    for y in range(y0, y0 + ch):
        o = (y * w + x0) * 3
        out += img[o:o + cw * 3]
    crop = os.path.join(m.tmp, "term.ppm")
    with open(crop, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (cw, ch) + bytes(out))
    return st.screen_text(crop, glyphs)


def snap(m, name):
    """With WINTEST_SNAP set, keep a picture of the screen at this step."""
    out = os.environ.get("WINTEST_SNAP")
    if not out:
        return
    os.makedirs(out, exist_ok=True)
    m.cmd("screendump " + os.path.join(os.path.abspath(out), name + ".ppm"))


def nonblank(lines):
    return [l for l in lines if l.strip()]


def run(kernel, initrd, fonts):
    glyphs = st.load_glyphs(fonts)
    results = []

    def check(name, ok, detail=()):
        results.append(ok)
        print("    %s %s" % ("ok  " if ok else "FAIL", name))
        if not ok:
            for l in detail:
                print("         | " + str(l))
            # Keep the screen as it was, for a person to look at.
            if os.path.exists(m.dump):
                keep = os.path.join(os.path.dirname(os.path.abspath(kernel)), "wintest-%s.ppm" % name)
                with open(m.dump, "rb") as a, open(keep, "wb") as b:
                    b.write(a.read())
                print("         | 화면: " + keep)

    def wait(pred, timeout=10):
        end = time.time() + timeout
        while True:
            v = pred()
            if v or time.time() > end:
                return v
            time.sleep(0.3)

    with tempfile.TemporaryDirectory(prefix="wintest.") as tmp:
        m = st.Machine(kernel, initrd, tmp)
        p = Pointer(m)
        try:
            st_lines = m.wait_for(glyphs, lambda ls: any(l.startswith(st.PROMPT) for l in ls), 60)
            check("console_prompt", any(l.startswith(st.PROMPT) for l in st_lines), st_lines[-3:])
            m.type("DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dterm\n")

            lines = wait(lambda: (lambda ls: ls if ls and ls[0].startswith(st.PROMPT) else None)(
                nonblank(term_lines(m, glyphs))), 20) or []
            px = pixels(m)
            check("terminal_window_opens_with_a_shell", bool(lines), nonblank(term_lines(m, glyphs))[:3])
            check("focused_title_bar_stands_out", is_focused_title(px(200, TERM[1] - 29)), [px(200, TERM[1] - 29)])
            check("task_bar_at_the_bottom", max(px(500, H - 10)) < 60 and px(START[0] - 12, START[1] - 12)[2] > 200,
                  [px(500, H - 10), px(START[0] - 12, START[1] - 12)])

            m.type("echo hello\n")
            lines = wait(lambda: (lambda ls: ls if "hello" in ls else None)(nonblank(term_lines(m, glyphs))))
            check("typing_reaches_the_terminal", bool(lines), nonblank(term_lines(m, glyphs)))

            m.type("echo ")
            m.press("alt_r")
            m.type("gksrmf dlqfur")
            time.sleep(0.5)
            shown = nonblank(term_lines(m, glyphs))
            m.press("alt_r")
            m.type("\n")
            lines = wait(lambda: (lambda ls: ls if "한글 입력" in ls else None)(nonblank(term_lines(m, glyphs))))
            check("hangul_typed_in_a_window", bool(lines), nonblank(term_lines(m, glyphs)))
            check("syllable_being_typed_is_shown", any(l.endswith("echo 한글 입력") for l in shown), shown[-2:])

            p.click(*START)
            px = pixels(m)
            check("launcher_opens", near(px(*SEARCH), SEARCH_BG), [px(*SEARCH)])
            p.click(*tile(1))
            cx, cy = CLOCK[0] + CLOCK[2] // 2, CLOCK[1] + 120
            ok = wait(lambda: white_share(pixels(m), cx - 40, cy + 40, 15) > 0.6)
            px = pixels(m)
            check("launcher_starts_the_clock", ok, [white_share(px, cx - 40, cy + 40, 15)])
            check("launcher_closes_after_a_pick", not near(px(*SEARCH), SEARCH_BG), [px(*SEARCH)])
            check("new_window_gets_focus",
                  is_focused_title(px(CLOCK[0] + 40, CLOCK[1] - 29)) and not is_focused_title(px(400, TERM[1] - 29)),
                  [px(CLOCK[0] + 40, CLOCK[1] - 29), px(400, TERM[1] - 29)])

            p.drag(CLOCK[0] + 60, CLOCK[1] - 12, CLOCK[0] + 260, CLOCK[1] + 88)
            nx, ny = CLOCK[0] + 200, CLOCK[1] + 100
            px = pixels(m)
            moved = white_share(px, nx + 120 - 40, ny + 120 + 40, 15)
            check("dragging_the_title_moves_the_window", moved > 0.6, [moved])

            m.press("alt-tab")
            time.sleep(0.5)
            px = pixels(m)
            check("alt_tab_brings_up_the_next_window",
                  is_focused_title(px(200, TERM[1] - 29)) and not is_focused_title(px(nx + 40, ny - 29)),
                  [px(200, TERM[1] - 29), px(nx + 40, ny - 29)])

            # Resize the terminal by its corner: 80x25 becomes 88x27.
            gx, gy = TERM[0] + TERM[2] - 6, TERM[1] + TERM[3] - 6
            p.drag(gx, gy, gx + 72, gy + 40)
            time.sleep(1)
            m.type("echo " + "x" * 86 + "\n")
            lines = wait(lambda: (lambda ls: ls if "x" * 86 in ls else None)(
                nonblank(term_lines(m, glyphs, cols=88, rows=27))))
            check("resizing_the_terminal_widens_its_lines", bool(lines),
                  nonblank(term_lines(m, glyphs, cols=88, rows=27))[-3:])

            # Shrink it again: the part it no longer covers shows the desktop,
            # not what the larger picture left there.
            p.drag(gx + 72, gy + 40, gx - 200, gy - 150)
            time.sleep(1.5)
            px = pixels(m)
            inside = px(TERM[0] + 300, TERM[1] + 150)
            vacated = [px(gx - 100, gy + 20), px(gx - 20, gy - 60), px(gx + 40, gy + 30)]
            check("shrinking_a_window_repaints_what_it_left",
                  all(c != inside for c in vacated), [inside] + vacated)

            # The clock's X closes it; the terminal stays.
            p.click(nx + CLOCK[2] - 15, ny - 16)
            ok = wait(lambda: white_share(pixels(m), nx + 120 - 40, ny + 120 + 40, 15) < 0.2)
            check("close_button_closes_the_window", ok, [white_share(pixels(m), nx + 80, ny + 160, 15)])

            # Searching: 그림 typed in Hangul finds 그림판, and Enter starts it.
            p.click(*START)
            m.press("alt_r")
            m.type("rmfla")
            m.press("alt_r")
            m.type("\n")
            canvas_y = PAINT[1] + 34
            ok = wait(lambda: is_white(pixels(m)(PAINT[0] + 300, canvas_y + 200)))
            check("launcher_search_starts_the_paint_program", ok, [pixels(m)(PAINT[0] + 300, canvas_y + 200)])
            p.drag(PAINT[0] + 100, canvas_y + 150, PAINT[0] + 400, canvas_y + 150)
            time.sleep(0.5)
            px = pixels(m)
            dark = sum(1 for x in range(PAINT[0] + 120, PAINT[0] + 380, 10) if max(px(x, canvas_y + 150)) < 60)
            check("dragging_in_a_window_draws", dark >= 24, [dark, px(PAINT[0] + 200, canvas_y + 150)])

            # The text editor, found by 편집 (typed in Hangul): a line of
            # Latin, a line of Hangul, Ctrl+S, and Enter for the name it
            # offers (~/새 문서.txt); Alt+F4 closes it.
            p.click(*START)
            m.press("alt_r")
            m.type("vuswlq")
            m.press("alt_r")
            m.type("\n")
            time.sleep(3)
            snap(m, "editor-open")
            m.type("abc 123\n")
            m.press("alt_r")
            m.type("dkssud")
            m.press("ctrl-s")                   # finishes 녕 on its way
            time.sleep(1)
            snap(m, "editor-saveas")
            m.press("alt_r")
            m.type("\n")
            time.sleep(1.5)
            snap(m, "editor-saved")
            m.press("alt-f4")
            time.sleep(1)
            # The file manager, found by 파일: it opens the home folder;
            # typing 새 jumps to the new file, Delete puts it in the trash.
            p.click(*START)
            m.press("alt_r")
            m.type("vkdlf")
            m.press("alt_r")
            m.type("\n")
            time.sleep(3)
            m.press("alt_r")
            m.type("tp")
            m.press("alt_r")                    # finishes 새: the jump
            time.sleep(0.5)
            snap(m, "files-jump")
            m.press("delete")
            time.sleep(1.5)
            snap(m, "files-deleted")

            m.press("ctrl-alt-backspace")
            lines = m.wait_for(glyphs, lambda ls: ls and ls[0].startswith("ttyS0") is False and
                               sum(1 for l in ls if l.startswith(st.PROMPT)) >= 2, 15)
            tail = [l for l in lines if l.strip()][-2:]
            check("ctrl_alt_backspace_returns_to_the_console",
                  bool(tail) and tail[-1].startswith(st.PROMPT), tail)
            m.type("echo back\n")
            lines = m.wait_for(glyphs, lambda ls: "back" in ls, 10)
            check("console_works_again", "back" in lines, [l for l in lines if l.strip()][-3:])
            m.type("cat ~/.local/share/Trash/files/*.txt; ls ~/*.txt; echo done\n")
            lines = m.wait_for(glyphs, lambda ls: "done" in ls, 10)
            shown = [l for l in lines if l.strip()]
            check("the_editor_saves_what_was_typed", "abc 123" in lines and "안녕" in lines, shown[-6:])
            check("the_file_manager_puts_files_in_the_trash",
                  "abc 123" in lines and any("~/*.txt" in l or "없" in l for l in shown[-4:]), shown[-6:])
        finally:
            m.stop()

    failed = results.count(False)
    print("wintest: %d개 중 %d개 통과, %d개 실패" % (len(results), len(results) - failed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    if len(sys.argv) < 4:
        print(__doc__.split("\n\n")[2].strip(), file=sys.stderr)
        sys.exit(2)
    sys.exit(run(sys.argv[1], sys.argv[2], sys.argv[3:]))
