#!/usr/bin/env python3
"""q3test: Quake III Arena's engine (ioquake3) with the OpenArena game, a
Windows OpenGL game of 1999's design, on winrun and on Ditto.  See
ports/ioq3/README.md.

    python3 tools/q3test.py build/ditto.bin build/ditto-initramfs.cpio \\
        build/user/w64/winrun Q3_OUT Q3_GAME

Q3_OUT is what ports/ioq3/build.sh makes: ioquake3.exe and baseoa/ with
the three game DLLs.  Q3_GAME holds baseoa/ with OpenArena's data
(ports/ioq3/data.sh makes it).

1. This machine, through winrun:
   - a free-for-all on oasago2 with three bots: they enter the game, and
     a demo of it is recorded;
   - the demo plays to the end as a timedemo; the speed is printed;
   - a screenshot of the game (the engine's own, read back with
     glReadPixels) shows the level: many colours, not a blank screen.
2. Ditto, from its serial shell, with the files the timedemo opened on an
   ext4 disk: the same demo plays to the end with the same frame count.
   With DITTO_CPUS=N (make check-q3 CPUS=N) above one, it plays again on
   one CPU, and N CPUs must be clearly faster.
3. Ditto's screen: ioquake3 started from a terminal of the window system
   opens its own window and draws the level in it; keys and the mouse
   sent through QEMU turn the view and walk.

SPDX-License-Identifier: MIT
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dittovm  # noqa: E402
import wavinfo  # noqa: E402
import screentest as st  # noqa: E402
import wintest  # noqa: E402

results = []
MAP = "oasago2"
BOTS = ("sarge", "angelyss", "grism")

# the command line every run starts with: OpenArena as a standalone game,
# its code from the native DLLs, the log written as it goes
BASE = ["+set", "fs_basepath", ".", "+set", "fs_homepath", ".", "+set", "com_basegame", "baseoa",
        "+set", "com_standalone", "1", "+set", "vm_game", "0", "+set", "vm_cgame", "0", "+set", "vm_ui", "0",
        "+set", "s_useOpenAL", "0", "+set", "logfile", "2", "+set", "sv_pure", "0", "+set", "r_fullscreen", "0",
        "+set", "r_mode", "-1"]


def size_args(w, h):
    return ["+set", "r_customwidth", str(w), "+set", "r_customheight", str(h)]


def check(name, ok, detail=()):
    results.append(ok)
    print("    %s %s" % ("ok  " if ok else "FAIL", name))
    if not ok:
        for line in detail:
            print("         | " + str(line))


def timedemo(text):
    m = re.search(r"(\d+) frames +([0-9.]+) seconds +([0-9.]+) fps", text)
    return (int(m.group(1)), float(m.group(2)), float(m.group(3))) if m else None


def errors(text):
    return [l for l in text.splitlines() if l.startswith("ERROR") or "Sys_Error" in l or "Hunk_Alloc failed" in l]


def game_cfg(game_end):
    """a cfg that starts a free-for-all with the bots and then runs game_end"""
    adds = "; ".join("addbot %s 3" % b for b in BOTS)
    return ("set g_gametype 0\nset fraglimit 0\nset timelimit 0\nset sv_maxclients 6\n"
            'set q3t_go "%s; wait 60; %s"\nmap %s\nwait 30\nvstr q3t_go\n' % (adds, game_end, MAP))


def host_q3(winrun, run_dir, args, timeout):
    log = os.path.join(run_dir, "baseoa", "qconsole.log")
    for f in (log, os.path.join(run_dir, "baseoa", "ioq3.pid")):
        if os.path.exists(f):
            os.unlink(f)
    env = dict(os.environ, WINRUN_HEADLESS="1")
    p = subprocess.run([winrun, "ioquake3.exe"] + BASE + args, cwd=run_dir, env=env, capture_output=True,
                       timeout=timeout)
    text = open(log, "rb").read().decode("latin-1") if os.path.exists(log) else ""
    return p.returncode, text, p.stderr.decode("utf-8", "replace") + p.stdout.decode("utf-8", "replace")


def opened(text):
    """the game files a run read, from fs_debug's lines"""
    return {m.group(1) for m in re.finditer(r"FS_FOpenFileRead: (\S+) \(found in", text)}


def tga_colours(path):
    with open(path, "rb") as f:
        d = f.read()
    idlen, kind, w, h, bpp = d[0], d[2], d[12] | d[13] << 8, d[14] | d[15] << 8, d[16]
    if kind != 2 or bpp not in (24, 32):
        return w, h, 0
    n = bpp // 8
    px = d[18 + idlen:18 + idlen + w * h * n]
    return w, h, len({px[i:i + 3] for i in range(0, len(px), n * 7)})


def host_runs(winrun, out, game, tmp):
    print("이 컴퓨터 (winrun):")
    run_dir = os.path.join(tmp, "host")
    base = os.path.join(run_dir, "baseoa")
    os.makedirs(base)
    shutil.copy(os.path.join(out, "ioquake3.exe"), run_dir)
    for n in os.listdir(os.path.join(out, "baseoa")):
        if n.endswith(".dll"):
            shutil.copy(os.path.join(out, "baseoa", n), base)
    for n in os.listdir(os.path.join(game, "baseoa")):
        if not os.path.exists(os.path.join(base, n)):
            os.symlink(os.path.abspath(os.path.join(game, "baseoa", n)), os.path.join(base, n))
    files = set()

    with open(os.path.join(base, "q3t_rec.cfg"), "w") as f:
        f.write(game_cfg("record q3test; wait 600; stoprecord; quit"))
    rc, text, err = host_q3(winrun, run_dir, size_args(320, 240) + ["+set", "fs_debug", "1", "+exec", "q3t_rec.cfg"], 900)
    files |= opened(text)
    entered = [b for b in BOTS if re.search(r"%s\^7 entered the game" % b, text, re.I)]
    demo = os.path.join(base, "demos", "q3test.dm_71")
    check("host_bots_enter_the_game", rc == 0 and len(entered) == len(BOTS), [rc, entered] + text.splitlines()[-4:])
    check("host_demo_recorded", rc == 0 and os.path.exists(demo) and os.path.getsize(demo) > 4000
          and not errors(text), [rc] + errors(text) + err.splitlines()[-4:])

    rc, text, err = host_q3(winrun, run_dir, size_args(320, 240) + ["+set", "fs_debug", "1", "+set", "timedemo", "1",
                                                                     "+set", "nextdemo", "quit", "+demo", "q3test"], 900)
    files |= opened(text)
    r = timedemo(text)
    check("host_demo_plays_to_the_end", rc == 0 and r is not None and not errors(text),
          [rc] + errors(text) + text.splitlines()[-4:])
    if r:
        print("      q3test: %d장, %.1f초, %.1f fps (320x240)" % r)

    shots = os.path.join(base, "screenshots")
    with open(os.path.join(base, "q3t_shot.cfg"), "w") as f:
        f.write(game_cfg("wait 90; screenshot q3test; wait 5; quit"))
    rc, text, err = host_q3(winrun, run_dir, size_args(640, 480) + ["+set", "fs_debug", "1", "+exec", "q3t_shot.cfg"], 900)
    files |= opened(text)
    shot = os.path.join(shots, "q3test.tga")
    w, h, cols = tga_colours(shot) if os.path.exists(shot) else (0, 0, 0)
    check("host_screenshot_shows_the_level", rc == 0 and (w, h) == (640, 480) and cols > 400,
          [rc, (w, h), cols] + errors(text))
    print("      그림 %dx%d, 색 %d가지 (7화소마다)" % (w, h, cols))
    files.discard("q3t_rec.cfg")
    files.discard("q3t_shot.cfg")
    return run_dir, demo, (r[0] if r else None), files


def ext4_image(run_dir, demo, files, tmp):
    """ioquake3.exe, the DLLs, the demo and the data files the host runs read"""
    root = os.path.join(tmp, "disk", "q3")
    base = os.path.join(root, "baseoa")
    os.makedirs(os.path.join(base, "demos"))
    shutil.copy(os.path.join(run_dir, "ioquake3.exe"), root)
    for n in os.listdir(os.path.join(run_dir, "baseoa")):
        if n.endswith(".dll"):
            shutil.copy(os.path.join(run_dir, "baseoa", n), base)
    shutil.copy(demo, os.path.join(base, "demos"))
    for name in sorted(files):
        src = os.path.join(run_dir, "baseoa", name)
        if os.path.isfile(src) and not name.startswith("demos/"):
            os.makedirs(os.path.dirname(os.path.join(base, name)), exist_ok=True)
            shutil.copy(src, os.path.join(base, name))
    with open(os.path.join(base, "q3t_map.cfg"), "w") as f:
        f.write("set sv_maxclients 6\nset g_gametype 0\nmap %s\n" % MAP)
    size = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(root) for f in fs)
    img = os.path.join(tmp, "q3.img")
    mb = size // (1 << 20) * 5 // 4 + 96
    subprocess.run(["mke2fs", "-q", "-t", "ext4", "-L", "q3", "-d", os.path.join(tmp, "disk"), img, "%dM" % mb],
                   check=True, stdout=subprocess.DEVNULL)
    print("    디스크: 파일 %d개, %d MB" % (len(files), size >> 20))
    return img


def heard(wav, name):
    """the AC'97 card recorded the game: Ditto's driver and winmm's waveOut
    carried its sound out of the machine"""
    secs, loud, peak = wavinfo.loudness(wav)
    check("ditto_%s_is_heard" % name, loud >= 2.0 and peak < 0.99, [secs, loud, peak])
    print("      소리: %.1f초 녹음, 그중 %.1f초가 소리, 가장 큰 곳 %.0f%%" % (secs, loud, peak * 100))


def serial_runs(kernel, initrd, img, want, cpus=None, tag=""):
    """the timedemo in Ditto; returns its fps"""
    print("Ditto (직렬 콘솔%s):" % tag)
    wav = os.path.join(os.path.dirname(img), "q3%s.wav" % (cpus or ""))
    m = dittovm.Ditto(kernel, initrd, disks=[img], mem="2048M", cpus=cpus, extra=wavinfo.card(wav))
    fps = None
    try:
        out, status = m.run("mount /dev/vda /mnt", 120)
        check("ditto_mounts_the_game_disk", status == 0, [out])
        t = time.time()
        args = " ".join(BASE + size_args(320, 240) + ["+set", "timedemo", "1", "+set", "nextdemo", "quit",
                                                      "+demo", "q3test"])
        out, status = m.run("cd /mnt/q3 && WINRUN_HEADLESS=1 winrun ioquake3.exe " + args, 5400)
        took = time.time() - t
        log, _ = m.run("cat /mnt/q3/baseoa/qconsole.log", 120)
        r = timedemo(log)
        check("ditto_demo_plays_to_the_end", status == 0 and r is not None and not errors(log),
              [status] + out.splitlines()[-4:] + errors(log) + log.splitlines()[-4:])
        check("ditto_demo_same_frame_count_as_host", r is not None and r[0] == want, [r, want])
        if r:
            print("      q3test: %d장, %.1f초, %.1f fps (320x240, 전체 %.0f초)" % (r[0], r[1], r[2], took))
            fps = r[2]
    finally:
        m.close()
    heard(wav, "ioquake3")
    return fps


def view(m, box):
    px = wintest.pixels(m)
    return {(x, y): px(x, y) for x in range(box[0], box[2], 4) for y in range(box[1], box[3] - 90, 4)}


def changed(a, b):
    return sum(a[k] != b[k] for k in a) / len(a)


def play(m, box):
    """the window takes the keyboard and the mouse: the left arrow (+left)
    and the mouse turn the view, the up arrow (+forward) walks.  The sky and
    the lights move by themselves, so each change is weighed against how
    much the view changes in the same time with no input; the status bar at
    the bottom (health, armour, the weapon) is left out"""
    time.sleep(10)
    a = view(m, box)
    time.sleep(10)
    b = view(m, box)
    idle = changed(a, b)
    m.cmd("sendkey left 1500")
    time.sleep(12)
    c = view(m, box)
    turn = changed(b, c)
    check("ioquake3_left_arrow_turns_the_view", turn > max(0.6, idle + 0.25),
          ["%.0f%% changed after the left arrow, %.0f%% with no input" % (turn * 100, idle * 100)])
    for _ in range(12):
        m.cmd("mouse_move 40 0")
        time.sleep(0.4)
    time.sleep(12)
    d = view(m, box)
    look = changed(c, d)
    check("ioquake3_mouse_turns_the_view", look > max(0.6, idle + 0.25),
          ["%.0f%% changed after moving the mouse, %.0f%% with no input" % (look * 100, idle * 100)])
    m.cmd("sendkey up 2500")
    time.sleep(12)
    e = view(m, box)
    walk = changed(d, e)
    check("ioquake3_up_arrow_walks", walk > max(0.4, idle + 0.15),
          ["%.0f%% changed after the up arrow, %.0f%% with no input" % (walk * 100, idle * 100)])
    print("      입력 없이 %.0f%%, 왼쪽 화살표 %.0f%%, 마우스 %.0f%%, 위 화살표 %.0f%% 바뀜"
          % (idle * 100, turn * 100, look * 100, walk * 100))


def screen_runs(kernel, initrd, img, keep):
    print("Ditto (화면):")
    with tempfile.TemporaryDirectory(prefix="q3test.") as tmp:
        m = st.Machine(kernel, initrd, tmp, mem="2048M", disks=[img])
        p = wintest.Pointer(m)
        try:
            log = os.path.join(tmp, "serial.log")
            end = time.time() + 60
            while time.time() < end and not os.path.exists(log):
                time.sleep(0.2)
            time.sleep(10)
            m.type("mount /dev/vda /mnt\n")
            time.sleep(3)
            m.type("DWIN_DEBUG=/dev/ttyS0 dwin\n")
            time.sleep(8)
            p.click(*wintest.START)
            p.click(*wintest.tile(0))                            # 터미널
            time.sleep(5)
            m.type("cd /mnt/q3\n")
            time.sleep(3)
            before = wintest.pixels(m)
            m.type("winrun ioquake3.exe %s +exec q3t_map.cfg\n" % " ".join(BASE + size_args(640, 480)))
            # the window (640x480 and a frame) comes up over the terminal
            # with the loading screen (the level's picture and the names
            # of what loads); then the level takes its place, so most of
            # the window changes once more and shows many colours, at two
            # looks in a row (the sky and the lights move, so the view
            # does not hold still)
            box = first = None
            frac = 0.0
            ncols = seen = 0
            for _ in range(180):
                time.sleep(10)
                px = wintest.pixels(m)
                if box is None:
                    pts = [(x, y) for y in range(0, wintest.H - wintest.BAR_H - 4, 4) for x in range(0, wintest.W, 4)
                           if px(x, y) != before(x, y)]
                    if len(pts) > 12000 and len({px(x, y) for x, y in pts}) > 100:
                        xs = [x for x, _ in pts]
                        ys = [y for _, y in pts]
                        box = (min(xs) + 8, min(ys) + 30, max(xs) - 8, max(ys) - 8)
                        first = {(x, y): px(x, y) for x in range(box[0], box[2], 4) for y in range(box[1], box[3], 4)}
                    continue
                cols = set()
                changed = 0
                for (x, y), c in first.items():
                    v = px(x, y)
                    cols.add(v)
                    changed += v != c
                frac, ncols = changed / len(first), len(cols)
                seen = seen + 1 if frac > 0.5 and ncols > 300 else 0
                if seen >= 2:
                    break
            ok = seen >= 2
            if keep:
                shutil.copy(m.dump, keep)
            check("ioquake3_window_opens", box is not None)
            check("ioquake3_window_draws_the_level", ok,
                  ["%.0f%% of the window changed from the first look, %d colours" % (frac * 100, ncols)])
            if box:
                print("      창 %dx%d, 처음에서 %.0f%% 바뀜, 색 %d가지" % (box[2] - box[0], box[3] - box[1], frac * 100, ncols))
            if ok:
                play(m, box)
        finally:
            m.stop()


def main():
    kernel, initrd, winrun, out, game = map(os.path.abspath, sys.argv[1:6])
    keep = os.environ.get("Q3_KEEP")
    host_only = "--host" in sys.argv[6:]
    no_serial = "--no-serial" in sys.argv[6:]          # for working on the screen part
    with tempfile.TemporaryDirectory(prefix="q3test.") as tmp:
        run_dir, demo, frames, files = host_runs(winrun, out, game, tmp)
        if keep:
            shot = os.path.join(run_dir, "baseoa", "screenshots", "q3test.tga")
            if os.path.exists(shot):
                shutil.copy(shot, os.path.join(os.path.abspath(keep), "q3test-host.tga"))
        if not host_only:
            img = ext4_image(run_dir, demo, files, tmp)
            if not no_serial:
                cpus = int(os.environ.get("DITTO_CPUS", "1"))
                many = serial_runs(kernel, initrd, img, frames, tag=", CPU %d개" % cpus)
                if cpus > 1:
                    # The same demo on one CPU: winrun's OpenGL draws on as
                    # many threads as there are CPUs, so more must be faster.
                    one = serial_runs(kernel, initrd, img, frames, cpus=1, tag=", CPU 1개")
                    check("ditto_more_cpus_draw_faster", many and one and many > one * 1.5, [many, one])
                    if many and one:
                        print("      CPU %d개가 1개보다 %.1f배 빠름" % (cpus, many / one))
            screen_runs(kernel, initrd, img, keep and os.path.join(os.path.abspath(keep), "ioquake3-ditto.ppm"))
    print("q3test: 통과 %d개, 실패 %d개" % (results.count(True), results.count(False)))
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()
