#!/usr/bin/env python3
"""usbtest: USB keyboards, mice, tablets, hubs and memory sticks, end to end.

    python3 tools/usbtest.py build/ditto.bin build/ditto-initramfs.cpio build/host

QEMU's xHCI controller (1b36:000d) is the USB 3 controller of every PC of
the last ten years, and its devices answer the same requests real ones do.
The machine has no PS/2 controller at all (i8042=off), so the only
keyboard and mice are on USB.

1. A "pc" machine with a keyboard, a mouse and a tablet on the root
   ports, a memory stick on a USB 3 port (SuperSpeed), a USB 1.1 hub with
   a second stick and a mouse behind it, and a SCSI disk with 4096-byte blocks behind
   a bulk-only bridge (as in an external SSD case):
   - every device is found at its speed, and the hub's port is named 1-N.M;
   - keys pressed through the QEMU monitor reach the screen console:
     letters, Shift, Caps Lock, Hangul typed after the 한/영 switch (right
     Alt; QEMU's USB keyboard has no 한/영 key of its own), and a key held
     down for 1.5 seconds repeating;
   - the mouse's movement and buttons come out of /dev/input/mice as
     PS/2 packets, and the tablet's absolute positions as movements that
     add up to the position (from the top left corner);
   - Ditto's cksum of the sticks equals the host's, a partition shows up
     as sdX1, a DittoFS made there holds files that the host reads back
     with tools/dfs.py, and dd writes inside 4096-byte blocks land on the
     4K disk where they were written;
   - a stick pulled out (device_del) goes away, and one plugged in
     (device_add) comes up as a new disk.
2. q35 with four CPUs and NEC's xHCI controller (as on older laptops).
3. usb=off on the command line leaves the controller alone.

SPDX-License-Identifier: MIT
"""
import json
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dfs  # noqa: E402
from dittovm import Ditto  # noqa: E402

KERNEL, INITRD, HOST = sys.argv[1:4]
passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"  ok   {name}")
    else:
        failed += 1
        print(f"  FAIL {name}")
        if detail:
            print("       " + str(detail).strip().replace("\n", "\n       ")[:1500])


def host_cksum(path, start=0, length=None):
    with open(path, "rb") as f:
        f.seek(start)
        data = f.read() if length is None else f.read(length)
    p = subprocess.run(["cksum"], input=data, capture_output=True, check=True)
    return p.stdout.decode().split()[:2]


def ditto_cksum(vm, dev):
    out, st = vm.run(f"cksum {dev}", 300)
    # kernel messages (a device that came up late) can land in the middle
    m = re.search(r"^(\d+) (\d+)", out, re.M)
    return list(m.groups()) if st == 0 and m else ["error", out]


def make_partitioned(path, mib, seed):
    """A disk with an MBR and one partition from sector 2048, all random."""
    size = mib << 20
    with open(path, "wb") as f:
        f.write(random.Random(seed).randbytes(size))
    nsec = size // 512 - 2048
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 0, 0, 0x83, 0, 0, 0, 2048, nsec)
    mbr[510:512] = b"\x55\xaa"
    with open(path, "r+b") as f:
        f.write(mbr)
    return 2048 * 512, nsec * 512


class Monitors:
    """QEMU's human monitor (keys, mice) and QMP (tablet, hot plugging)."""

    def __init__(self, hmp_path, qmp_path):
        self.hmp = self._connect(hmp_path)
        self._hmp_read()
        self.qmp = self._connect(qmp_path)
        self.qbuf = b""
        self._qmp_msg()                         # the greeting
        self.qmp_cmd("qmp_capabilities")

    @staticmethod
    def _connect(path):
        for _ in range(100):
            s = socket.socket(socket.AF_UNIX)
            try:
                s.connect(path)
                s.settimeout(10)
                return s
            except OSError:
                s.close()
                time.sleep(0.1)
        raise RuntimeError("no QEMU monitor at " + path)

    def _hmp_read(self):
        buf = b""
        while b"(qemu)" not in buf:
            buf += self.hmp.recv(65536)
        return buf.decode("utf-8", "replace")

    def hmp_cmd(self, c):
        self.hmp.sendall((c + "\n").encode())
        return self._hmp_read()

    def _qmp_msg(self):
        while b"\n" not in self.qbuf:
            self.qbuf += self.qmp.recv(65536)
        line, self.qbuf = self.qbuf.split(b"\n", 1)
        return json.loads(line)

    def qmp_cmd(self, name, **args):
        self.qmp.sendall(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
        while True:
            m = self._qmp_msg()
            if "return" in m or "error" in m:
                return m

    def keys(self, *names, gap=0.04):
        for k in names:
            self.hmp_cmd("sendkey " + k)
            time.sleep(gap)

    def type(self, text):
        names = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot", "/": "slash"}
        self.keys(*[names.get(c) or (c if not c.isupper() else "shift-" + c.lower()) for c in text])

    def hold(self, key, seconds):
        """A key held down: pressed, and let go after seconds (QMP, not sendkey's timer)."""
        ev = lambda down: {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": key}}}
        self.qmp_cmd("input-send-event", events=[ev(True)])
        time.sleep(seconds)
        self.qmp_cmd("input-send-event", events=[ev(False)])

    def tablet(self, x, y):
        return self.qmp_cmd("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": x}},
            {"type": "abs", "data": {"axis": "y", "value": y}}])


def packets(raw):
    """PS/2 packets from /dev/input/mice: [(buttons, dx, dy)]."""
    out = []
    for i in range(0, len(raw) - 2, 3):
        b0, b1, b2 = raw[i:i + 3]
        out.append((b0 & 7, b1 - ((b0 << 4) & 0x100), b2 - ((b0 << 3) & 0x100)))
    return out


def read_file(vm, path):
    """A small binary file from Ditto, through od."""
    out, st = vm.run(f"od -A n -t u1 -v {path}")
    return bytes(int(x) for x in out.split()) if st == 0 else b""


def drain(vm, seconds):
    """What Ditto printed by itself (no command running) for a while."""
    vm.wait(b"\0never\0", seconds)
    out, vm.buf = vm.buf.decode("utf-8", "replace"), b""
    return out


def wait_dmesg(vm, pattern, timeout=20):
    end = time.time() + timeout
    out = ""
    while time.time() < end:
        out, _ = vm.run("dmesg")
        if re.search(pattern, out):
            return out
        time.sleep(0.5)
    return out


def main():
    tmp = tempfile.mkdtemp(prefix="usbtest-")
    try:
        stick = os.path.join(tmp, "stick.img")
        part_start, part_len = make_partitioned(stick, 64, 5)
        hubstick = os.path.join(tmp, "hubstick.img")
        with open(hubstick, "wb") as f:
            f.write(random.Random(6).randbytes(8 << 20))
        ssd4k = os.path.join(tmp, "ssd4k.img")
        with open(ssd4k, "wb") as f:
            f.write(random.Random(7).randbytes(32 << 20))
        spare = os.path.join(tmp, "spare.img")
        with open(spare, "wb") as f:
            f.write(random.Random(8).randbytes(4 << 20))
        hmp, qmp = os.path.join(tmp, "hmp.sock"), os.path.join(tmp, "qmp.sock")

        print("1. pc without PS/2: keyboard, mouse, tablet, hub and three disks on xHCI")
        extra = [
            "-machine", "pc,i8042=off",
            "-chardev", f"socket,id=hmp,path={hmp},server=on,wait=off", "-mon", "chardev=hmp,mode=readline",
            "-qmp", f"unix:{qmp},server=on,wait=off",
            "-device", "qemu-xhci,id=xhci,p2=8,p3=8",
            "-device", "usb-kbd,bus=xhci.0,port=1",
            "-device", "usb-mouse,bus=xhci.0,port=2",
            "-device", "usb-tablet,bus=xhci.0,port=3",
            "-drive", f"file={stick},if=none,id=stick,format=raw",
            "-device", "usb-storage,bus=xhci.0,port=4,drive=stick,id=stick,serial=DITTOSTICK1",
            "-device", "usb-hub,bus=xhci.0,port=5",
            "-drive", f"file={hubstick},if=none,id=hubstick,format=raw",
            "-device", "usb-storage,bus=xhci.0,port=5.2,drive=hubstick,id=hubstick",
            "-device", "usb-mouse,bus=xhci.0,port=5.3",
            "-drive", f"file={ssd4k},if=none,id=ssd4k,format=raw",
            "-device", "usb-bot,bus=xhci.0,port=6,id=bot",
            "-device", "scsi-hd,bus=bot.0,drive=ssd4k,logical_block_size=4096,physical_block_size=4096",
            "-drive", f"file={spare},if=none,id=spare,format=raw",
        ]
        vm = Ditto(KERNEL, INITRD, mem="512M", extra=extra)
        try:
            mon = Monitors(hmp, qmp)
            dmesg = wait_dmesg(vm, r"sdc: \d+ sectors")
            check("controller_found", re.search(r"xhci0: 1b36:000d xHCI 1\.\d+, 포트 16개 \(USB 3 8개\)", dmesg)
                  and "irq 있음" in dmesg, dmesg)
            check("keyboard_found", re.search(r"usb 1-\d+: 키보드 준비됨 \(QEMU USB Keyboard\)", dmesg), dmesg)
            check("mouse_found", "마우스 (휠 있음) 준비됨" in dmesg, dmesg)
            check("tablet_found", "절대 좌표 포인터 (태블릿) 준비됨" in dmesg, dmesg)
            check("stick_at_superspeed", re.search(r"usb 1-\d+: 46f4:0001 QEMU USB HARDDRIVE, 저장 장치, 슈퍼스피드", dmesg),
                  dmesg)
            check("hub_found", re.search(r"usb 1-(\d+): 허브, 포트 8개", dmesg), dmesg)
            check("device_behind_hub", re.search(r"usb 1-\d+\.2: .*저장 장치, 풀스피드", dmesg), dmesg)
            dmesg = wait_dmesg(vm, r"usb 1-\d+\.3: .*QEMU USB Mouse")     # after the stick, on the same hub
            check("mouse_behind_hub", re.search(r"usb 1-\d+\.3: .*QEMU USB Mouse", dmesg), dmesg)
            check("controller_told_of_hub", "허브를 알리지 못했습니다" not in dmesg, dmesg)
            check("disk_with_4k_blocks", re.search(r"sd[a-c]: QEMU QEMU HARDDISK, 32 MiB, 4096바이트 블록", dmesg), dmesg)
            names = dict(re.findall(r"(sd[a-z]+): QEMU QEMU HARDDISK, (\d+) MiB", dmesg))
            dev = {v: k for k, v in names.items()}             # size in MiB -> name
            s64, s8, s32 = (f"/dev/{dev.get(n, 'missing')}" for n in ("64", "8", "32"))
            parts, _ = vm.run("cat /proc/partitions")
            check("partition_listed", f"{s64[5:]}1" in parts.split(), parts)

            # ---- the keyboard, read from the screen console's terminal ----
            out, _ = vm.run("cat /dev/tty1 > /tmp/keys & echo pid=$!; sleep 0.5")
            keys_pid = re.search(r"pid=(\d+)", out).group(1)
            mon.type("echo Hello-USB.\n")
            mon.keys("caps_lock")
            mon.type("abc")
            mon.keys("caps_lock")
            mon.type("d\n")
            mon.keys("alt_r")                       # 한/영 (right Alt, as on many keyboards)
            mon.type("gksrmf\n")
            mon.keys("alt_r")
            mon.hold("x", 1.5)
            time.sleep(0.2)
            mon.type("\n")
            time.sleep(1)
            keys = read_file(vm, "/tmp/keys").decode("utf-8", "replace").split("\n")
            check("letters_and_shift", keys[:1] == ["echo Hello-USB."], keys)
            check("caps_lock", keys[1:2] == ["ABCd"], keys)
            check("hangul_after_hangul_key", keys[2:3] == ["한글"], keys)
            held = keys[3] if len(keys) > 3 else ""
            check("held_key_repeats", set(held) == {"x"} and 10 <= len(held) <= 60, keys)
            vm.run(f"kill {keys_pid}")

            # ---- the mouse and the tablet, as /dev/input/mice packets ----
            out, _ = vm.run("dd if=/dev/input/mice of=/tmp/mice bs=3 status=none & echo pid=$!; sleep 0.5")
            mice_pid = re.search(r"pid=(\d+)", out).group(1)
            mice = mon.hmp_cmd("info mice")
            idx = re.search(r"Mouse #(\d+): QEMU HID Mouse", mice)
            mon.hmp_cmd(f"mouse_set {idx.group(1) if idx else 0}")
            mon.hmp_cmd("mouse_move 10 -5")
            time.sleep(0.3)
            mon.hmp_cmd("mouse_button 1")
            time.sleep(0.3)
            mon.hmp_cmd("mouse_button 0")
            time.sleep(0.5)
            got = packets(read_file(vm, "/tmp/mice"))
            check("mouse_moves_and_clicks", got == [(0, 10, 5), (1, 0, 0), (0, 0, 0)], got)
            n_mouse = len(got)
            mon.tablet(16384, 8192)
            time.sleep(0.3)
            mon.tablet(32767, 32767)
            time.sleep(0.5)
            got = packets(read_file(vm, "/tmp/mice"))[n_mouse:]
            vm.run(f"kill {mice_pid}")
            # The first position goes from the top left corner (1024x768 screen)
            w, h = 1024, 768
            sx, sy = 16384 * (w - 1) // 32767, 8192 * (h - 1) // 32767
            dx, dy = sum(p[1] for p in got), sum(p[2] for p in got)
            check("tablet_positions_as_movements", got and dx == -2 * w + w - 1 and dy == 2 * h - (h - 1)
                  and sx > 0 and sy > 0, (dx, dy, got[:6]))

            # ---- the same pointers in the window system ----
            # dwin asks for 2:1 scaling (pointer acceleration): the mouse's
            # movements are scaled, the tablet's positions are not, so dwin's
            # pointer lands where the host's is.
            out, _ = vm.run("DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dclock > /dev/null 2>&1 & echo pid=$!; sleep 4")
            dwin_pid = re.search(r"pid=(\d+)", out)
            drain(vm, 0.5)
            mon.tablet(8192, 24576)
            out = drain(vm, 1.0)
            want = (8192 * (w - 1) // 32767, 24576 * (h - 1) // 32767)
            at = [tuple(map(int, p)) for p in re.findall(r"dwin: pointer (\d+) (\d+)", out)]
            check("tablet_puts_dwin_pointer_there", at and at[-1] == want, (want, at[-3:]))
            mon.hmp_cmd(f"mouse_set {idx.group(1) if idx else 0}")
            mon.hmp_cmd("mouse_move 10 0")
            out = drain(vm, 0.5)
            mon.hmp_cmd("mouse_move 0 1")
            out += drain(vm, 0.8)
            at2 = [tuple(map(int, p)) for p in re.findall(r"dwin: pointer (\d+) (\d+)", out)]
            check("mouse_is_accelerated_in_dwin", at and len(at2) >= 2 and at2[-2] == (at[-1][0] + 20, at[-1][1])
                  and at2[-1] == (at[-1][0] + 20, at[-1][1] + 1), (at[-1:], at2[-3:]))
            if dwin_pid:
                vm.run(f"kill {dwin_pid.group(1)}; sleep 1")

            # ---- the disks ----
            check("stick_reads_right", ditto_cksum(vm, s64) == host_cksum(stick))
            check("partition_reads_right", ditto_cksum(vm, s64 + "1") == host_cksum(stick, part_start, part_len))
            check("stick_behind_hub_reads_right", ditto_cksum(vm, s8) == host_cksum(hubstick))
            check("4k_disk_reads_right", ditto_cksum(vm, s32) == host_cksum(ssd4k))
            out, st = vm.run(f"dd if={s64} of=/dev/null bs=1M")
            speed = re.search(r"([\d.]+ [MG]B/s)", out)
            check("big_reads", st == 0, out)

            out, st = vm.run(f"mkfs.dittofs {s64}1", 120)
            check("mkfs_on_stick", st == 0, out)
            out, st = vm.run(f"mount -t dittofs {s64}1 /mnt && mkdir /mnt/usb && seq 1 100000 > /mnt/usb/numbers && "
                             "cp /bin/ditto-cmd /mnt/usb/prog && echo 'USB 메모리에 썼습니다' > /mnt/usb/한글.txt && "
                             "sync && cksum /mnt/usb/prog && umount /mnt", 300)
            check("files_written_and_unmounted", st == 0, out)
            prog_sum = next((l.split()[:2] for l in out.splitlines() if l.endswith("/mnt/usb/prog")), None)
            writes = [(4090, b"USB-RMW!"), (3 * 4096 + 100, "한글 바이트".encode()), (5 * 4096 - 3, b"edge")]
            st = 0
            for off, data in writes:
                hexes = "".join(f"\\{b:03o}" for b in data)
                out, st = vm.run(f"printf '{hexes}' | dd of={s32} bs=1 seek={off} conv=notrunc,fsync status=none")
                if st != 0:
                    break
            check("dd_writes_inside_4k_blocks", st == 0, out)

            # ---- pulling a stick out and plugging one in ----
            r = mon.qmp_cmd("device_del", id="hubstick")
            out = wait_dmesg(vm, r"빠졌습니다")
            check("unplugged_stick_goes_away", "error" not in r and re.search(r"usb 1-\d+\.2: 빠졌습니다", out), (r, out[-600:]))
            out, st = vm.run(f"dd if={s8} of=/dev/null bs=4096 count=1 status=none")
            check("unplugged_disk_fails_to_read", st != 0, out)
            r = mon.qmp_cmd("device_add", driver="usb-storage", bus="xhci.0", port="7", drive="spare", id="spare")
            out = wait_dmesg(vm, r"QEMU QEMU HARDDISK, 4 MiB")
            m = re.search(r"(sd[a-z]+): QEMU QEMU HARDDISK, 4 MiB", out)
            check("plugged_in_stick_appears", "error" not in r and m, (r, out[-600:]))
            if m:
                check("plugged_in_stick_reads_right", ditto_cksum(vm, "/dev/" + m.group(1)) == host_cksum(spare))
            vm.poweroff()
        finally:
            vm.close()
        if speed:
            print(f"       (read speed of the SuperSpeed stick under TCG: {speed.group(1)})")

        part = os.path.join(tmp, "part.img")            # the partition alone, for the host tools
        with open(stick, "rb") as f, open(part, "wb") as g:
            f.seek(part_start)
            g.write(f.read(part_len))
        p = subprocess.run([os.path.join(HOST, "fsck.dittofs"), part], capture_output=True, text=True)
        check("fsck_clean", p.returncode == 0, p.stdout + p.stderr)
        img = dfs.Image(part)
        try:
            want = "".join(f"{i}\n" for i in range(1, 100001)).encode()
            check("host_reads_numbers", img.read("/usb/numbers") == want)
            prog = img.read("/usb/prog") or b""
            p = subprocess.run(["cksum"], input=prog, capture_output=True)
            check("host_reads_program", p.stdout.decode().split()[:2] == prog_sum, (prog_sum, len(prog)))
            check("host_reads_hangul_name", img.read("/usb/한글.txt") == "USB 메모리에 썼습니다\n".encode())
        finally:
            img.close()
        with open(ssd4k, "rb") as f:
            raw = f.read()
        rnd = random.Random(7).randbytes(32 << 20)
        ok = True
        for off, data in writes:
            ok &= raw[off:off + len(data)] == data
            ok &= raw[off - 16:off] == rnd[off - 16:off]
            ok &= raw[off + len(data):off + len(data) + 16] == rnd[off + len(data):off + len(data) + 16]
        check("host_sees_dd_bytes", ok)

        print("2. q35, four CPUs, NEC's xHCI controller")
        vm = Ditto(KERNEL, INITRD, mem="512M", cpus=4, extra=[
            "-machine", "q35", "-device", "nec-usb-xhci,id=xhci",
            "-device", "usb-kbd,bus=xhci.0", "-device", "usb-tablet,bus=xhci.0",
            "-drive", f"file={hubstick},if=none,id=d,format=raw", "-device", "usb-storage,bus=xhci.0,drive=d"])
        try:
            dmesg = wait_dmesg(vm, r"sda: \d+ sectors")
            check("nec_controller_found", re.search(r"xhci0: 1033:0194 xHCI", dmesg), dmesg)
            check("nec_keyboard_found", "키보드 준비됨" in dmesg, dmesg)
            got, want = ditto_cksum(vm, "/dev/sda"), host_cksum(hubstick)
            check("nec_stick_reads_right", got == want, (got, want))
            out, st = vm.run("(cksum /dev/sda > /tmp/a &); cksum /dev/sda > /tmp/b; wait; sleep 1; cat /tmp/a /tmp/b")
            lines = out.split("\n")
            check("two_readers_on_four_cpus", st == 0 and len(set(l.split()[0] for l in lines if l.strip())) == 1,
                  out)
            vm.poweroff()
        finally:
            vm.close()

        print("3. usb=off")
        vm = Ditto(KERNEL, INITRD, mem="256M", append="console=ttyS0 usb=off",
                   extra=["-device", "qemu-xhci", "-device", "usb-kbd"])
        try:
            dmesg, _ = vm.run("dmesg | grep -E 'xhci|usb ' ; true")
            check("usb_off_leaves_it_alone", "xhci0:" not in dmesg and "키보드 준비됨" not in dmesg, dmesg)
            vm.poweroff()
        finally:
            vm.close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"usbtest: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
