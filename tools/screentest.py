#!/usr/bin/env python3
"""screentest: types on Ditto's screen console and reads the screen back.

Boots the image in QEMU with the standard VGA (the framebuffer console)
and a PS/2 keyboard, presses keys through the QEMU monitor, takes screen
dumps, and turns each dump back into text by matching every 8x16 cell
against the glyphs of the same font the kernel draws with.  So a test
checks what a person would see: that Hangul typed with the 2-set layout
is composed, shown while being typed, and reaches the shell as text.

    python3 tools/screentest.py build/ditto.bin build/ditto-initramfs.cpio fonts/*.hex

Prints one line per case and exits non-zero if any failed.

SPDX-License-Identifier: MIT
"""
import os
import socket
import subprocess
import sys
import tempfile
import time

CELL_W, CELL_H = 8, 16
PROMPT = "root@ditto:~#"


# ---- the font: bitmap -> character ----

def load_glyphs(paths):
    narrow, wide = {}, {}
    for path in paths:
        with open(path) as f:
            for line in f:
                if not line.strip() or line.startswith("#"):
                    continue
                cp, bits = line.strip().split(":")
                ch = chr(int(cp, 16))
                if len(bits) == 32:
                    rows = tuple(int(bits[i:i + 2], 16) for i in range(0, 32, 2))
                    narrow.setdefault(rows, ch)
                elif len(bits) == 64:
                    rows = tuple(int(bits[i:i + 4], 16) for i in range(0, 64, 4))
                    wide.setdefault(rows, ch)
    narrow[tuple([0] * 16)] = " "
    wide.pop(tuple([0] * 16), None)     # U+3000 would read every blank pair
    return narrow, wide


# ---- screen dumps ----

def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    # P6\n<w> <h>\n<max>\n<rgb...>
    parts = []
    pos = 0
    while len(parts) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        start = pos
        while not data[pos:pos + 1].isspace():
            pos += 1
        parts.append(data[start:pos])
    pos += 1
    w, h = int(parts[1]), int(parts[2])
    return w, h, data[pos:]


def cell_bits(img, w, cx, cy, width):
    """The cell's bitmap: a pixel is set if it differs from the top-left
    pixel (glyphs leave their top row empty, so that is the background)."""
    px0, py0 = cx * CELL_W, cy * CELL_H
    stride = w * 3

    def rgb(x, y):
        o = y * stride + x * 3
        return img[o:o + 3]

    bg = rgb(px0, py0)
    rows = []
    for y in range(py0, py0 + CELL_H):
        r = 0
        for x in range(px0, px0 + CELL_W * width):
            r = (r << 1) | (rgb(x, y) != bg)
        rows.append(r)
    return tuple(rows)


def screen_text(ppm, glyphs):
    narrow, wide = glyphs
    w, h, img = read_ppm(ppm)
    cols, rows = w // CELL_W, h // CELL_H
    lines = []
    for cy in range(rows):
        out = []
        cx = 0
        while cx < cols:
            if cx + 1 < cols:
                ch = wide.get(cell_bits(img, w, cx, cy, 2))
                if ch:
                    out.append(ch)
                    cx += 2
                    continue
            out.append(narrow.get(cell_bits(img, w, cx, cy, 1), "?"))
            cx += 1
        lines.append("".join(out).rstrip())
    return lines


# ---- QEMU ----

KEYNAMES = {
    " ": "spc", "-": "minus", "=": "equal", ".": "dot", ",": "comma", "/": "slash",
    ";": "semicolon", "'": "apostrophe", "\n": "ret", "_": "shift-minus", "~": "shift-grave_accent",
    ":": "shift-semicolon", "\"": "shift-apostrophe", "?": "shift-slash", "!": "shift-1", "#": "shift-3",
    "$": "shift-4", "%": "shift-5", "(": "shift-9", ")": "shift-0", "\\": "backslash", "`": "grave_accent",
    "*": "shift-8", "+": "shift-equal", "&": "shift-7", ">": "shift-dot", "<": "shift-comma", "|": "shift-backslash", "\b": "backspace",
}


def keys_for(text):
    out = []
    for c in text:
        if c in KEYNAMES:
            out.append(KEYNAMES[c])
        elif c.isdigit() or ("a" <= c <= "z"):
            out.append(c)
        elif "A" <= c <= "Z":
            out.append("shift-" + c.lower())
        else:
            raise ValueError("no key for %r" % c)
    return out


class Machine:
    def __init__(self, kernel, initrd, tmp, mem="512M", disks=(), vga=("-vga", "std")):
        self.tmp = tmp
        self.sock_path = os.path.join(tmp, "mon.sock")
        self.dump = os.path.join(tmp, "screen.ppm")
        cmd = ["qemu-system-x86_64", "-m", mem, "-smp", os.environ.get("DITTO_CPUS", "1"), "-no-reboot", "-kernel", kernel, "-initrd", initrd,
               *vga, "-display", "none", "-serial", "file:" + os.path.join(tmp, "serial.log"),
               "-monitor", "unix:%s,server,nowait" % self.sock_path]
        for d in disks:     # raw disk images, read-only to the guest's writes (snapshot)
            cmd += ["-drive", "file=%s,if=virtio,format=raw,snapshot=on" % d]
        self.q = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            try:
                self.mon = socket.socket(socket.AF_UNIX)
                self.mon.connect(self.sock_path)
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise RuntimeError("no QEMU monitor")
        self.mon.settimeout(5)
        self._read_until(b"(qemu)")

    def _read_until(self, token):
        buf = b""
        while token not in buf:
            buf += self.mon.recv(65536)
        return buf

    def cmd(self, c):
        self.mon.sendall((c + "\n").encode())
        return self._read_until(b"(qemu)")

    def press(self, *keys):
        for k in keys:
            self.cmd("sendkey " + k)
            time.sleep(0.03)

    def type(self, text):
        self.press(*keys_for(text))

    def screen(self, glyphs):
        if os.path.exists(self.dump):
            os.unlink(self.dump)
        self.cmd("screendump " + self.dump)
        for _ in range(50):
            if os.path.exists(self.dump) and os.path.getsize(self.dump) > 0:
                break
            time.sleep(0.05)
        time.sleep(0.1)
        return screen_text(self.dump, glyphs)

    def wait_for(self, glyphs, pred, timeout=30):
        end = time.time() + timeout
        lines = []
        while time.time() < end:
            lines = self.screen(glyphs)
            if pred(lines):
                return lines
            time.sleep(0.3)
        return lines

    def stop(self):
        self.q.kill()
        self.q.wait()


# ---- the cases ----

def last_nonblank(lines, n=1):
    nb = [l for l in lines if l.strip()]
    return nb[-n:]


def prompt_count(lines):
    return sum(1 for l in lines if l.startswith(PROMPT))


def run(kernel, initrd, fonts):
    glyphs = load_glyphs(fonts)
    results = []

    def check(name, ok, detail):
        results.append(ok)
        print("    %s %s" % ("ok  " if ok else "FAIL", name))
        if not ok:
            for l in detail:
                print("         | " + l)

    with tempfile.TemporaryDirectory(prefix="screentest.") as tmp:
        m = Machine(kernel, initrd, tmp)
        try:
            lines = m.wait_for(glyphs, lambda ls: any(l.startswith(PROMPT) for l in ls), 60)
            check("boot_banner_in_hangul", any("모든 실행을 다시 돌릴 수 있는 운영체제" in l for l in lines), last_nonblank(lines, 6))
            check("prompt_appears", any(l.startswith(PROMPT) for l in lines), last_nonblank(lines, 3))

            def command(latin, hangul_keys, want_echo, want_out, name):
                before = prompt_count(m.screen(glyphs))
                m.type(latin)
                m.press("alt_r")
                m.type(hangul_keys)
                shown = m.screen(glyphs)
                m.press("alt_r", "ret")
                after = m.wait_for(glyphs, lambda ls: prompt_count(ls) > before, 10)
                tail = last_nonblank(after, 3)
                ok = len(tail) == 3 and tail[0] == PROMPT + " " + want_echo and tail[1] == want_out \
                    and tail[2].startswith(PROMPT)
                check(name, ok, last_nonblank(shown, 1) + tail)
                return shown

            shown = command("echo ", "gksrmf dlqfur", "echo 한글 입력", "한글 입력",
                            "typing_hangul_reaches_the_shell")
            # While typing, the unfinished syllable is drawn at the cursor.
            check("syllable_being_typed_is_shown", last_nonblank(shown, 1) == [PROMPT + " echo 한글 입력"],
                  last_nonblank(shown, 1))

            command("echo ", "ekfrk djqtdj", "echo 달가 없어", "달가 없어",
                    "compound_finals_split_before_a_vowel")
            command("echo ", "dhkdhk Rkcl", "echo 와와 까치", "와와 까치",
                    "compound_vowels_and_double_consonants")
            command("echo ", "gks\b\bk rk\b\bt", "echo 하 ㅅ", "하 ㅅ",
                    "backspace_takes_back_one_key")

            # Shift+Space switches too; a committed syllable is erased as a whole.
            before = prompt_count(m.screen(glyphs))
            m.type("echo ")
            m.press("shift-spc")
            m.type("rkskek")
            m.press("shift-spc", "backspace", "backspace")
            m.type("ok\n")
            after = m.wait_for(glyphs, lambda ls: prompt_count(ls) > before, 10)
            tail = last_nonblank(after, 3)
            check("shift_space_switches_and_erase_is_whole", tail[:2] == [PROMPT + " echo 가ok", "가ok"], tail)

            # Ctrl+C still interrupts, and the arrows reach the line editor.
            before = prompt_count(m.screen(glyphs))
            m.type("sleep 100\n")
            time.sleep(0.5)
            m.press("ctrl-c")
            after = m.wait_for(glyphs, lambda ls: prompt_count(ls) > before, 10)
            check("ctrl_c_interrupts", prompt_count(after) > before, last_nonblank(after, 3))

            before = prompt_count(m.screen(glyphs))
            m.type("echo bc")
            m.press("left", "left")
            m.type("a")
            m.press("end")
            m.type("d\n")
            after = m.wait_for(glyphs, lambda ls: prompt_count(ls) > before, 10)
            tail = last_nonblank(after, 3)
            check("arrow_keys_edit_the_line", len(tail) >= 2 and tail[1] == "abcd", tail)
        finally:
            m.stop()

    failed = results.count(False)
    print("screentest: %d개 중 %d개 통과, %d개 실패" % (len(results), len(results) - failed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    if len(sys.argv) < 4:
        print(__doc__.split("\n\n")[2].strip(), file=sys.stderr)
        sys.exit(2)
    sys.exit(run(sys.argv[1], sys.argv[2], sys.argv[3:]))
