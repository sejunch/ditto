#!/usr/bin/env python3
"""quaketest: GLQuake (id Software, 1997), a Windows OpenGL game, on
winrun and on Ditto.  See ports/quake/README.md.

    python3 tools/quaketest.py build/ditto.bin build/ditto-initramfs.cpio \\
        build/user/w64/winrun QUAKE_EXE GAME_DIR [--all-maps]

QUAKE_EXE is the glquake.exe that ports/quake/build.sh makes and GAME_DIR
holds id1/ with the game data (ports/quake/data.sh makes LibreQuake's; a
copy of Quake's own works too, with its own demos).

1. This machine, through winrun: the three demos in the paks play to the
   end as timedemos (-benchmark quits after one), with the frame count
   each demo has and no error; the speeds are printed.  With --all-maps,
   every map in the paks and in id1/maps is loaded as well.
2. Ditto, from its serial shell, with the game on an ext4 disk (made by
   the host's mke2fs): the third demo plays to the end with the same
   frame count; the speed is printed.
3. Ditto's screen: GLQuake started from a terminal of the window system
   opens its own window and draws a level in it, with the status bar.

SPDX-License-Identifier: MIT
"""
import os
import re
import shutil
import struct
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


def check(name, ok, detail=()):
    results.append(ok)
    print("    %s %s" % ("ok  " if ok else "FAIL", name))
    if not ok:
        for line in detail:
            print("         | " + str(line))


def pak_names(path):
    with open(path, "rb") as f:
        head = f.read(12)
        if head[:4] != b"PACK":
            return []
        off, size = struct.unpack("<ii", head[4:12])
        f.seek(off)
        d = f.read(size)
    return [d[i:i + 56].split(b"\0")[0].decode("latin-1") for i in range(0, size, 64)]


def game_files(game):
    names = []
    for pak in sorted(os.listdir(os.path.join(game, "id1"))):
        if pak.lower().endswith(".pak"):
            names += pak_names(os.path.join(game, "id1", pak))
    loose = os.path.join(game, "id1", "maps")
    if os.path.isdir(loose):
        names += ["maps/" + n for n in os.listdir(loose)]
    return names


def demo_frames(text):
    m = re.search(r"(\d+) frames +([0-9.]+) seconds +([0-9.]+) fps", text)
    return (int(m.group(1)), float(m.group(2)), float(m.group(3))) if m else None


def host_quake(winrun, run_dir, args, timeout):
    log = os.path.join(run_dir, "id1", "qconsole.log")
    if os.path.exists(log):
        os.unlink(log)
    env = dict(os.environ, WINRUN_HEADLESS="1")
    p = subprocess.run([winrun, "glquake.exe", "-window", "-width", "320", "-height", "240", "-condebug"] + args,
                       cwd=run_dir, env=env, capture_output=True, timeout=timeout)
    text = open(log, "rb").read().decode("latin-1") if os.path.exists(log) else ""
    return p.returncode, text, p.stderr.decode("utf-8", "replace")


def host_runs(winrun, exe, game, all_maps, tmp):
    print("이 컴퓨터 (winrun):")
    run_dir = os.path.join(tmp, "host")
    os.makedirs(os.path.join(run_dir, "id1"))
    shutil.copy(exe, os.path.join(run_dir, "glquake.exe"))
    for n in os.listdir(os.path.join(game, "id1")):
        os.symlink(os.path.abspath(os.path.join(game, "id1", n)), os.path.join(run_dir, "id1", n))
    names = game_files(game)
    demos = sorted(n[:-4] for n in names if re.fullmatch(r"demo\d\.dem", n))
    check("game_data_has_demos", len(demos) >= 1, [demos])
    frames = {}
    for d in demos:
        rc, text, err = host_quake(winrun, run_dir, ["-benchmark", "+timedemo", d], 900)
        r = demo_frames(text)
        bad = [l for l in text.splitlines() if "Host_Error" in l or "Sys_Error" in l] + \
              [l for l in err.splitlines() if "message box" in l]
        check("host_%s_plays_to_the_end" % d, rc == 0 and r is not None and not bad, [rc] + bad + text.splitlines()[-4:])
        if r:
            frames[d] = r[0]
            print("      %s: %d장, %.1f초, %.1f fps (320x240)" % (d, r[0], r[1], r[2]))
    if all_maps:
        maps = sorted({n[5:-4] for n in names if n.startswith("maps/") and n.endswith(".bsp")
                       and not os.path.basename(n).startswith("b_")})
        failed = []
        for name in maps:
            cfg = os.path.join(run_dir, "id1", "allmaps.cfg")
            with open(cfg, "w") as f:
                f.write("map %s\n" % name + "wait\n" * 15 + "toggleconsole\nquit\n")
            rc, text, err = host_quake(winrun, run_dir, ["+exec", "allmaps.cfg"], 120)
            if rc != 0 or re.search(r"overflow|ERROR|Error|no free edicts", text) or "message box" in err:
                failed.append("%s rc=%d %s" % (name, rc, (text.splitlines() or [""])[-1]))
        check("host_every_map_loads (%d)" % len(maps), not failed, failed)
    return demos, frames


def ext4_image(exe, game, tmp):
    root = os.path.join(tmp, "disk", "quake")
    os.makedirs(os.path.join(root, "id1"))
    shutil.copy(exe, os.path.join(root, "glquake.exe"))
    for n in os.listdir(os.path.join(game, "id1")):
        src = os.path.join(game, "id1", n)
        if n.lower().endswith(".pak"):
            shutil.copy(src, os.path.join(root, "id1", n))
        elif n == "maps" and os.path.isdir(src):
            shutil.copytree(src, os.path.join(root, "id1", "maps"))
    size = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(root) for f in fs)
    img = os.path.join(tmp, "quake.img")
    mb = size // (1 << 20) + 64
    subprocess.run(["mke2fs", "-q", "-t", "ext4", "-L", "quake", "-d", os.path.join(tmp, "disk"), img, "%dM" % mb],
                   check=True, stdout=subprocess.DEVNULL)
    return img


def heard(wav, name, took):
    """the game's sound reached the AC'97 card through winmm's waveOut and
    Ditto's driver, all through the demo.  The demos in LibreQuake's paks
    are nearly silent under timedemo (on this machine too: about 0.1 s of
    the third is above -40 dB), so this asks for a recording as long as
    the run with something in it, not for loud sound; q3test.py checks
    loudness."""
    secs, loud, peak = wavinfo.loudness(wav)
    check("ditto_%s_sound_reaches_the_card" % name, secs >= 0.8 * took and 0.001 < peak < 0.99,
          [secs, took, loud, peak])
    print("      소리: %.1f초 녹음, 그중 %.1f초가 -40dB보다 큼, 가장 큰 곳 %.1f%%" % (secs, loud, peak * 100))


def serial_runs(kernel, initrd, img, demo, want):
    print("Ditto (직렬 콘솔):")
    wav = os.path.join(os.path.dirname(img), "quake.wav")
    m = dittovm.Ditto(kernel, initrd, disks=[img], mem="1536M", extra=wavinfo.card(wav))
    took = 0
    try:
        out, status = m.run("mount /dev/vda /mnt", 120)
        check("ditto_mounts_the_game_disk", status == 0, [out])
        t = time.time()
        out, status = m.run("cd /mnt/quake && WINRUN_HEADLESS=1 winrun glquake.exe -window -width 320 -height 240"
                            " -condebug -benchmark +timedemo " + demo, 3600)
        took = time.time() - t
        log, _ = m.run("cat /mnt/quake/id1/qconsole.log", 120)
        r = demo_frames(log)
        check("ditto_%s_plays_to_the_end" % demo, status == 0 and r is not None and "Host_Error" not in log,
              [status] + out.splitlines()[-4:] + log.splitlines()[-4:])
        check("ditto_%s_same_frame_count_as_host" % demo, r is not None and r[0] == want, [r, want])
        if r:
            print("      %s: %d장, %.1f초, %.1f fps (320x240, 전체 %.0f초)" % (demo, r[0], r[1], r[2], took))
    finally:
        m.close()
    heard(wav, "glquake", took)


def screen_runs(kernel, initrd, img, keep):
    print("Ditto (화면):")
    with tempfile.TemporaryDirectory(prefix="quaketest.") as tmp:
        m = st.Machine(kernel, initrd, tmp, mem="1536M", disks=[img])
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
            m.type("cd /mnt/quake\n")
            time.sleep(3)
            before = wintest.pixels(m)
            m.type("winrun glquake.exe -window -width 640 -height 480 +map lq_e1m1\n")
            # GLQuake's window (640x480 and a frame) comes up over the
            # terminal, first with its console while the level loads;
            # then the level takes the place of the console, so most of
            # the window changes once more and shows many colours
            box = con = prev = None
            frac = still = 0.0
            ncols = 0
            for _ in range(90):
                time.sleep(10)
                px = wintest.pixels(m)
                if box is None:
                    pts = [(x, y) for y in range(0, wintest.H - wintest.BAR_H - 4, 4) for x in range(0, wintest.W, 4)
                           if px(x, y) != before(x, y)]
                    if len(pts) > 12000 and len({px(x, y) for x, y in pts}) > 150:     # the console is up
                        xs = [x for x, _ in pts]
                        ys = [y for _, y in pts]
                        # inside the frame: the picture without the title bar
                        box = (min(xs) + 8, min(ys) + 30, max(xs) - 8, max(ys) - 8)
                        con = {(x, y): px(x, y) for x in range(box[0], box[2], 4) for y in range(box[1], box[3], 4)}
                    continue
                cols = set()
                changed = same = 0
                now = {}
                for (x, y), c in con.items():
                    v = now[(x, y)] = px(x, y)
                    cols.add(v)
                    changed += v != c
                    same += prev is not None and v == prev[(x, y)]
                frac, ncols, still = changed / len(con), len(cols), same / len(con)
                prev = now
                # and it holds still: the console has slid away (the
                # player stands at the start, the view does not move)
                if frac > 0.6 and ncols > 150 and still > 0.97:
                    break
            ok = box is not None and frac > 0.6 and ncols > 150 and still > 0.97
            if keep:
                shutil.copy(m.dump, keep)
            check("glquake_window_opens", box is not None)
            check("glquake_window_draws_a_level", ok,
                  ["%.0f%% of the window changed from the console, %d colours, %.0f%% unchanged since the last look"
                   % (frac * 100, ncols, still * 100)])
            if box:
                print("      창 %dx%d, 콘솔에서 %.0f%% 바뀜, 색 %d가지" % (box[2] - box[0], box[3] - box[1], frac * 100, ncols))
        finally:
            m.stop()


def main():
    kernel, initrd, winrun, exe, game = map(os.path.abspath, sys.argv[1:6])
    all_maps = "--all-maps" in sys.argv[6:]
    keep = os.environ.get("QUAKE_KEEP")
    with tempfile.TemporaryDirectory(prefix="quaketest.") as tmp:
        demos, frames = host_runs(winrun, exe, game, all_maps, tmp)
        img = ext4_image(exe, game, tmp)
        demo = demos[-1] if demos else "demo1"
        serial_runs(kernel, initrd, img, demo, frames.get(demo))
        screen_runs(kernel, initrd, img, keep and os.path.join(os.path.abspath(keep), "glquake-ditto.ppm"))
    print("quaketest: 통과 %d개, 실패 %d개" % (results.count(True), results.count(False)))
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()
