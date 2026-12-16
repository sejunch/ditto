#!/usr/bin/env python3
"""soundtest.py: Ditto's sound, heard from outside.

QEMU gets a sound card whose output goes to a WAV file instead of
speakers: an AC'97 (-device AC97) or an HD Audio controller with an
output codec (-device intel-hda -device hda-output).  Ditto boots the test image and runs /test/sound,
which checks the /dev/dsp and /dev/mixer calls and plays seven tones,
and two more from a Windows program through winmm when the image has
wavecheck.exe (user/tests/sound.c says which).  Then this script reads the recording,
cuts it at the silences and measures each tone: its length, the pitch
of each channel (by counting zero crossings) and how loud it is.

It runs four times:
  - AC'97 as it is: the card changes its sample rate (Variable Rate Audio)
  - AC'97 with ac97=novra: the card stays at 48000 Hz and the driver
    converts every rate itself
  - HD Audio: the codec plays 16000-48000 Hz as they are, and 8000 and
    11025 Hz are converted to 48000; the volume goes to its amplifiers
  - HD Audio with a codec that has no amplifiers (mixer=off) and verbs
    through the immediate command registers (hda=imm): the volume is
    done on the samples

A tone at the wrong pitch or length means a wrong sample rate or a
format the driver turned into stereo wrongly; a gap inside a tone means
the card ran dry while the program was still writing.

usage: soundtest.py KERNEL TEST_INITRD   (QEMU and QEMU_FLAGS from the environment)

SPDX-License-Identifier: MIT
"""
import math
import os
import shlex
import struct
import subprocess
import sys
import wave

kernel, initrd = sys.argv[1], sys.argv[2]
qemu = os.environ.get("QEMU", "qemu-system-x86_64")
flags = shlex.split(os.environ.get("QEMU_FLAGS", "-m 512M -no-reboot"))
out_dir = os.path.dirname(kernel)

passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"  ok   {name}")
    else:
        failed += 1
        print(f"  FAIL {name}{': ' + detail if detail else ''}")


def run(card, mode, title):
    name = card + ("-" + mode.split("=")[1] if mode else "")
    wav_path = os.path.join(out_dir, f"sound-{name}.wav")
    log_path = os.path.join(out_dir, f"soundtest-{name}.log")
    if os.path.exists(wav_path):
        os.unlink(wav_path)
    cmd = [qemu, *flags, "-kernel", kernel, "-initrd", initrd,
           "-append", f"panic=exit console=ttyS0 initarg=sound {mode}",
           "-audiodev", f"wav,id=snd0,path={wav_path}", *DEVICES[card],
           "-display", "none", "-serial", f"file:{log_path}"]
    try:
        r = subprocess.run(cmd, timeout=240, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        st = r.returncode
        noise = [l for l in r.stdout.decode(errors="replace").splitlines() if "Could not create a backend" not in l]
        if noise:
            print("\n".join(noise))
    except subprocess.TimeoutExpired:
        st = -1
    log = open(log_path, encoding="utf-8", errors="replace").read()
    print(f"soundtest ({title}): Ditto 안에서")
    for line in log.splitlines():
        if line.startswith("  ok") or line.startswith("  FAIL") or line.startswith("    "):
            print("  " + line)
    check("Ditto found the card", FOUND[card] in log)
    if mode == "ac97=novra":
        check("the driver plays at 48000 Hz", "가변 샘플레이트 없음" in log)
    if mode == "hda=imm":
        check("verbs go through the immediate registers", "명령 즉시" in log)
    elif card.startswith("hda"):
        check("verbs go through the command rings", "명령 링," in log)
    check("/test/sound passed", st == 1 and "FAIL" not in log.split("utest:", 1)[-1],
          f"QEMU exit {st}, see {log_path}")

    print("soundtest: 녹음 분석")
    if not os.path.exists(wav_path):
        check("QEMU wrote the recording", False)
        return
    w = wave.open(wav_path)
    rate, ch, width, n = w.getframerate(), w.getnchannels(), w.getsampwidth(), w.getnframes()
    raw = w.readframes(n)
    check("recording is 16-bit stereo", ch == 2 and width == 2, f"{ch} channels, {width * 8} bits")
    s = struct.unpack(f"<{n * 2}h", raw)
    left, right = s[0::2], s[1::2]

    # Cut at silences of 50 ms or more.
    quiet = rate // 20
    tones, start, run = [], None, 0
    for i in range(n):
        loud = abs(left[i]) > 300 or abs(right[i]) > 300
        if loud:
            if start is None:
                start = i
            run = 0
            last = i
        elif start is not None:
            run += 1
            if run >= quiet:
                tones.append((start, last + 1))
                start, run = None, 0
    if start is not None:
        tones.append((start, last + 1))
    tones = [t for t in tones if t[1] - t[0] > rate // 20]     # ignore clicks
    want = 9 if "wavecheck.exe:" in log else 7
    check(f"{want} tones in the recording", len(tones) == want,
          f"found {len(tones)}: " + ", ".join(f"{(b - a) / rate:.3f}s" for a, b in tones))


    def pitch(x):
        ups = sum(1 for i in range(1, len(x)) if x[i - 1] < 0 <= x[i])
        return ups * rate / len(x)


    def rms(x):
        return math.sqrt(sum(v * v for v in x) / len(x))


    expect = [  # left Hz, right Hz, what
        (440, 440, "48000 Hz 16-bit stereo"),
        (300, 900, "22050 Hz stereo, channels apart"),
        (660, 660, "11025 Hz 8-bit mono WAV by play"),
        (1000, 1000, "tone at 32000 Hz"),
        (440, 440, "master volume 50"),
        (500, 750, "44100 Hz float 5.1 WAV by play"),
        (600, 600, "48000 Hz 24-bit mono WAV by play"),
        (784, 784, "Windows waveOut, 44100 Hz float"),
        (392, 392, "Windows waveOut, 8000 Hz 8-bit"),
    ]
    levels = []
    for k, ((a, b), (fl, fr, what)) in enumerate(zip(tones, expect)):
        secs = (b - a) / rate
        # measure away from the edges, where the tone fades in and out
        m = rate // 50
        L, R = left[a + m:b - m], right[a + m:b - m]
        pl, pr = pitch(L), pitch(R)
        levels.append(rms(L))
        check(f"tone {k + 1} ({what}): {pl:.0f}/{pr:.0f} Hz, {secs:.3f} s",
              abs(pl - fl) <= fl * 0.02 and abs(pr - fr) <= fr * 0.02 and abs(secs - 0.4) <= 0.03)
        # no hole inside: every 10 ms window carries sound
        win = rate // 100
        holes = sum(1 for i in range(a, b - win, win) if rms(left[i:i + win]) < 0.2 * levels[-1])
        check(f"tone {k + 1} has no gaps", holes == 0, f"{holes} quiet 10 ms windows")
    if len(levels) >= 5:
        check(f"volume 50 is quieter ({levels[4] / levels[0]:.2f} of full)", levels[4] < 0.7 * levels[0])



DEVICES = {
    "ac97": ["-device", "AC97,audiodev=snd0"],
    "hda": ["-device", "intel-hda", "-device", "hda-output,audiodev=snd0"],
    "hda-plain": ["-device", "intel-hda", "-device", "hda-output,audiodev=snd0,mixer=off"],
}
FOUND = {"ac97": "ac97: 8086:2415", "hda": "hda: 8086:2668 HD Audio", "hda-plain": "hda: 8086:2668 HD Audio"}

run("ac97", "", "AC'97, 카드가 샘플레이트를 바꿈")
run("ac97", "ac97=novra", "AC'97, 가변 샘플레이트 없이 드라이버가 48000 Hz로 맞춤")
run("hda", "", "HD Audio")
run("hda-plain", "hda=imm", "HD Audio, 증폭기 없는 코덱, 즉시 명령")
print(f"check-sound: {passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
