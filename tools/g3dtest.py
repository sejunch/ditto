#!/usr/bin/env python3
"""g3dtest: Ditto's software 3D renderer and the game "빛 동굴" (dcave).

    python3 tools/g3dtest.py build/ditto.bin build/ditto-initramfs.cpio \\
        build/user/3d/r3dtest build/user/3d/dcave

1. The same static programs run on this machine first: r3dtest's checks
   and the hash of its scene, and the hash of the last picture of a
   scripted walk through a cave (dcave --bench).
2. Ditto, from its serial shell: r3dtest passes with the same hash, the
   walk ends on the very same picture, bit for bit, and ditto-rr records
   the walk and replays it with the same output (the times included, as
   the clock is part of the recording).  The speeds are printed.
3. Ditto's screen: the game is started from the start menu of the window
   system, walks forward when W is held, shows its map on M, and leaves
   on Esc, telling the serial line how many pictures it drew.

SPDX-License-Identifier: MIT
"""
import os
import shutil
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dittovm  # noqa: E402
import screentest as st  # noqa: E402
import wintest  # noqa: E402

BENCH = ["--bench", "120", "--seed", "3"]
results = []


def check(name, ok, detail=()):
    results.append(ok)
    print("    %s %s" % ("ok  " if ok else "FAIL", name))
    if not ok:
        for line in detail:
            print("         | " + str(line))


def field(text, pattern):
    m = re.search(pattern, text)
    return m.group(1) if m else None


def host_runs(r3dtest, dcave):
    print("이 컴퓨터에서:")
    t = subprocess.run([r3dtest], capture_output=True, text=True, timeout=120)
    check("host_r3dtest_passes", t.returncode == 0 and "실패 0개" in t.stdout, t.stdout.splitlines()[-4:])
    d = subprocess.run([dcave] + BENCH, capture_output=True, text=True, timeout=120)
    check("host_dcave_bench_runs", d.returncode == 0 and "그림 해시" in d.stdout, d.stdout.splitlines() + [d.stderr])
    print("      " + "\n      ".join(d.stdout.splitlines()[:2]))
    return field(t.stdout, r"그림 해시: ([0-9a-f]{8})"), field(d.stdout, r"그림 해시: ([0-9a-f]{8})")


def serial_runs(kernel, initrd, r3d_hash, cave_hash):
    print("Ditto (직렬 콘솔):")
    m = dittovm.Ditto(kernel, initrd)
    try:
        out, status = m.run("r3dtest", 300)
        check("ditto_r3dtest_passes", status == 0 and "통과 12개, 실패 0개" in out, out.splitlines()[-5:])
        h = field(out, r"그림 해시: ([0-9a-f]{8})")
        check("ditto_r3dtest_same_picture_as_host", h is not None and h == r3d_hash, [h, r3d_hash])

        out, status = m.run("dcave " + " ".join(BENCH), 600)
        h = field(out, r"그림 해시: ([0-9a-f]{8})")
        check("ditto_dcave_bench_runs", status == 0 and h is not None, out.splitlines())
        check("ditto_dcave_same_picture_as_host", h == cave_hash, [h, cave_hash])
        print("      " + "\n      ".join(out.splitlines()[:2]))

        out, status = m.run("dcave --bench 30 --size 640x480", 600)
        check("ditto_dcave_bench_640x480", status == 0 and "그림 해시" in out, out.splitlines())
        print("      " + out.splitlines()[0] if out else "")

        rec, s1 = m.run("ditto-rr record -o /tmp/cave.drr dcave --bench 20 --seed 5", 600)
        rep, s2 = m.run("ditto-rr replay /tmp/cave.drr", 600)

        def game_lines(text):
            return [line for line in text.splitlines() if line.startswith(("dcave", "한 장", "동굴", "그림"))]

        check("ditto_rr_replays_the_walk_exactly", s1 == 0 and s2 == 0 and len(game_lines(rec)) == 4 and
              game_lines(rec) == game_lines(rep), game_lines(rec) + ["--"] + game_lines(rep) + [rep[-300:]])
    finally:
        m.close()


def map_pixels(px, box):
    """Pixels of the map's explored cells: grey with a little more blue."""
    x0, y0, x1, y1 = box
    n = 0
    for y in range(y0, y1, 2):
        for x in range(x0, x1, 2):
            r, g, b = px(x, y)
            n += r == g and b == r + 20 and r >= 70
    return n


def keep(m, name):
    """With G3D_KEEP=dir, keep a copy of the last screen dump to look at."""
    d = os.environ.get("G3D_KEEP")
    if d:
        os.makedirs(d, exist_ok=True)
        shutil.copy(m.dump, os.path.join(d, name + ".ppm"))


def changed_share(a, b, box, step=4, thr=16):
    x0, y0, x1, y1 = box
    n = tot = 0
    for y in range(y0, y1, step):
        for x in range(x0, x1, step):
            tot += 1
            pa, pb = a(x, y), b(x, y)
            n += max(abs(pa[i] - pb[i]) for i in range(3)) > thr
    return n / max(tot, 1)


def screen_runs(kernel, initrd):
    print("Ditto (화면):")
    W, H = wintest.W, wintest.H
    with tempfile.TemporaryDirectory(prefix="g3dtest.") as tmp:
        m = st.Machine(kernel, initrd, tmp)
        p = wintest.Pointer(m)
        log = os.path.join(tmp, "serial.log")
        try:
            end = time.time() + 60
            while time.time() < end and not os.path.exists(log):
                time.sleep(0.2)
            time.sleep(8)
            m.type("DWIN_DEBUG=/dev/ttyS0 DCAVE_LOG=/dev/ttyS0 dwin\n")
            time.sleep(6)
            desk = wintest.pixels(m)
            # the start menu's fifth row
            p.click(*wintest.START)
            p.click(100, wintest.MENU_TOP + 30 + 4 * 28 + 14)
            # the game paints its textures, then its first pictures
            box = None
            for _ in range(60):
                time.sleep(1)
                px = wintest.pixels(m)
                xs, ys = [], []
                for y in range(0, H - 40, 8):
                    for x in range(0, W, 8):
                        if px(x, y) != desk(x, y):
                            xs.append(x)
                            ys.append(y)
                if len(xs) > 2000:
                    box = (min(xs) + 8, min(ys) + 32, max(xs) - 8, max(ys) - 8)
                    break
            check("game_window_opens_from_the_start_menu", box is not None and box[2] - box[0] > 500,
                  [box])
            if not box:
                return
            time.sleep(3)
            before = wintest.pixels(m)
            keep(m, "before")
            check("no_map_at_first", map_pixels(before, box) < 40, [map_pixels(before, box)])
            m.cmd("sendkey w 1500")
            time.sleep(2.5)
            after = wintest.pixels(m)
            keep(m, "after")
            share = changed_share(before, after, box)
            check("holding_w_walks_forward", share > 0.25, ["%.2f of the picture changed" % share])
            m.press("m")
            time.sleep(1.5)
            px = wintest.pixels(m)
            n = map_pixels(px, box)
            check("m_shows_the_map", n > 150, [n])
            m.press("esc")
            gone = False
            for _ in range(20):
                time.sleep(0.5)
                px = wintest.pixels(m)
                if changed_share(px, desk, box, 8, 40) < 0.05:
                    gone = True
                    break
            check("esc_leaves_the_game", gone, [])
            text = open(log, "rb").read().decode("utf-8", "replace")
            line = field(text, r"(dcave: \d+장[^\n]*)")
            frames = int(field(text, r"dcave: (\d+)장") or 0)
            check("game_reports_its_pictures", frames > 20, [line])
            walked = float(field(text, r"걸은 거리 ([0-9.]+)") or 0)
            check("w_moved_the_player", walked > 2.0, [line])
            if line:
                print("      " + line)
        finally:
            m.stop()


def main():
    if len(sys.argv) != 5:
        print(__doc__)
        return 2
    kernel, initrd, r3dtest, dcave = sys.argv[1:]
    r3d_hash, cave_hash = host_runs(r3dtest, dcave)
    serial_runs(kernel, initrd, r3d_hash, cave_hash)
    screen_runs(kernel, initrd)
    bad = results.count(False)
    print("g3dtest: %d개 중 %d개 통과" % (len(results), len(results) - bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
