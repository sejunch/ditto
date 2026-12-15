#!/usr/bin/env python3
"""disktest.py: DittoFS on a virtio disk, end to end.

    python3 tools/disktest.py build/ditto.bin build/test-initramfs.cpio build/host

1. mkfs.dittofs (built for this machine) makes an image.
2. Ditto boots with it; utest mounts it and runs the dittofs and files
   tests there, leaves files behind and unmounts.  fsck.dittofs finds it
   clean, and tools/dfs.py reads the files Ditto wrote.
3. Ditto boots again: the files are intact; deleting them all gives back
   every block and inode.  fsck.dittofs: clean.
4. Crashes: Ditto writes until QEMU is killed at a different moment each
   round.  The next boot replays the journal and processes the orphans;
   the files are whole or a correct prefix, and fsck.dittofs finds it
   clean.

SPDX-License-Identifier: MIT
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dfs  # noqa: E402

KERNEL, INITRD, HOST = sys.argv[1:4]
QEMU = os.environ.get("QEMU", "qemu-system-x86_64")
QEMU_FLAGS = shlex.split(os.environ.get(
    "QEMU_FLAGS", "-m 512M -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04"))
ENV = dict(os.environ, LANG="en_US.UTF-8")
failures = 0


def fail(what, detail=""):
    global failures
    failures += 1
    print(f"  FAIL: {what}")
    if detail:
        print("    " + detail.strip()[-3000:].replace("\n", "\n    "))


def qemu(img, mode, log):
    return [QEMU] + QEMU_FLAGS + [
        "-kernel", KERNEL, "-initrd", INITRD,
        "-append", f"panic=exit console=ttyS0 utest.disk={mode}",
        "-drive", f"file={img},if=virtio,format=raw",
        "-display", "none", "-serial", f"file:{log}", "-monitor", "none"]


def boot(img, mode, log, timeout=600):
    p = subprocess.run(qemu(img, mode, log), timeout=timeout)
    out = open(log, errors="replace").read()
    report = out[out.find("utest:"):] if "utest:" in out else out
    print("    " + "\n    ".join(l for l in report.splitlines()
                                 if l.startswith(("utest:", "[ ", "  FAIL", "    ", "dittofs:"))))
    if p.returncode != 1:
        fail(f"boot ({mode}): QEMU exit {p.returncode}, want 1 (every test passed)")
    return out


def fsck(img, want=(0,)):
    p = subprocess.run([os.path.join(HOST, "fsck.dittofs"), img], capture_output=True, text=True, env=ENV)
    out = p.stdout + p.stderr
    print("    " + out.strip().replace("\n", "\n    "))
    if p.returncode not in want:
        fail(f"fsck.dittofs exit {p.returncode}, want {want}", out)
    return p.returncode, out


def mkfs(img, size="64M"):
    if os.path.exists(img):
        os.unlink(img)
    subprocess.run([os.path.join(HOST, "mkfs.dittofs"), "-q", "-L", "disktest", img, size], check=True, env=ENV)


def crash_round(tmp, n, after):
    img = os.path.join(tmp, f"crash{n}.img")
    mkfs(img)
    log = os.path.join(tmp, f"crash{n}.log")
    print(f"crash {n}: switched off {after:.1f} s into the writing")
    p = subprocess.Popen(qemu(img, "crash", log))
    started = None
    deadline = time.time() + 300
    while time.time() < deadline and p.poll() is None:
        out = open(log, errors="replace").read() if os.path.exists(log) else ""
        if started is None and "crash: 쓰기 시작" in out:
            started = time.time()
        if started is not None and time.time() - started >= after:
            break
        time.sleep(0.05)
    p.kill()
    p.wait()
    out = open(log, errors="replace").read()
    if started is None:
        fail("the crash test never started writing", out[-2000:])
        return
    rounds = [l for l in out.splitlines() if l.strip().startswith("crash:")]
    print("    " + (rounds[-1].strip() if rounds else "(no progress line)"))
    # fsck on a copy, as the machine was left: it may replay the journal and
    # free the orphan; anything else would be damage.
    copy = img + ".copy"
    shutil.copy(img, copy)
    rc, text = fsck(copy, want=(0, 1))
    for line in text.splitlines():
        if "(fixed)" in line and not any(k in line for k in ("orphan", "free counts", "bitmap")):
            fail("fsck found damage after the crash", line)
    os.unlink(copy)
    boot(img, "recover", os.path.join(tmp, f"recover{n}.log"))
    fsck(img)


def main():
    tmp = tempfile.mkdtemp(prefix="disktest.")
    try:
        img = os.path.join(tmp, "disk.img")
        mkfs(img)
        print("boot 1: the dittofs and files tests on the disk")
        boot(img, "check", os.path.join(tmp, "check.log"))
        fsck(img)
        i = dfs.Image(img)
        try:
            data = i.read("/keep/pattern")
            ok = len(data) == 3 * 1024 * 1024 + 7 and all(
                data[k] == ((k + 7) * 2654435761 >> 13) & 0xFF for k in range(0, len(data), 997))
            if not ok:
                fail("the host reads back what Ditto wrote")
            if i.read("/keep/한글 이름.txt") != "안녕하세요\n".encode():
                fail("Korean file name and contents")
        except (KeyError, IndexError) as e:
            fail(f"the host cannot find {e} in the image")
        i.close()
        print("boot 2: after a reboot")
        boot(img, "verify", os.path.join(tmp, "verify.log"))
        fsck(img)
        for n, after in enumerate((0.3, 1.5, 4.0)):
            crash_round(tmp, n + 1, after)
    finally:
        shutil.rmtree(tmp)
    print(f"disktest: {failures} failures")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
