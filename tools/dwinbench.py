#!/usr/bin/env python3
"""dwinbench: what the window system costs per frame.

    python3 tools/dwinbench.py KERNEL INITRD [SECONDS] [--verify] [--keys]

Boots Ditto, starts dwin with DWIN_STATS on the serial line and dwbench
(a 640x480 window redrawn completely at 60 frames a second, like a
game), and prints dwin's numbers: screen updates, pixels per update,
microseconds to put an update together (compose) and to copy it to the
screen, and dwbench's own frame count and worst gap.

With --verify, dwin also puts every fast update together the slow way and
counts the pixels that differ; any difference fails the run.

With --keys, dwin runs the terminal instead and the script types 40
letters, one every 0.2 s; dwin reports how long each took from the key
going to the terminal until the terminal's answer was on the screen.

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
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    verify = "--verify" in sys.argv
    keys = "--keys" in sys.argv
    kernel, initrd = args[0:2]
    secs = int(args[2]) if len(args) > 2 else 5
    fonts = sorted(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts", f)
                   for f in os.listdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts"))
                   if f.endswith(".hex"))
    glyphs = st.load_glyphs(fonts)
    with tempfile.TemporaryDirectory(prefix="dwinbench.") as tmp:
        m = st.Machine(kernel, initrd, tmp)
        try:
            m.wait_for(glyphs, lambda ls: any(l.startswith(st.PROMPT) for l in ls), 90)
            log = os.path.join(tmp, "serial.log")
            if keys:
                m.type("DWIN_STATS=/dev/ttyS0 dwin -e /bin/dterm\n")
                time.sleep(20)
                for c in "abcdefghij" * 4:
                    m.press(c)
                    time.sleep(0.2)
                time.sleep(4)
                with open(log, "rb") as f:
                    text = f.read().decode("utf-8", "replace")
                lines = re.findall(r"dwin-keys: .*", text)
                for line in lines:
                    print("  " + line.strip())
                return 0 if lines else 1
            m.type(("DWIN_VERIFY=1 " if verify else "") + "DWIN_STATS=/dev/ttyS0 dwin -e /bin/dwbench\n")
            end = time.time() + secs + 60
            text = ""
            while time.time() < end:
                time.sleep(1)
                with open(log, "rb") as f:
                    text = f.read().decode("utf-8", "replace")
                if "dwbench:" in text:
                    break
        finally:
            m.stop()
    stats = re.findall(r"dwin-stats: .*", text)
    bench = re.findall(r"dwbench: .*", text)
    for line in stats + bench:
        print("  " + line.strip())
    wrong = [int(n) for n in re.findall(r"wrong (\d+)", text)]
    if verify:
        if not wrong:
            print("dwinbench: 확인할 숫자가 없어요")
            return 1
        print("dwinbench: 빠른 합성과 느린 합성이 다른 점 %d개" % max(wrong))
        return 0 if bench and max(wrong) == 0 else 1
    return 0 if bench else 1


if __name__ == "__main__":
    sys.exit(main())
