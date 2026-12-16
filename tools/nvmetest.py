#!/usr/bin/env python3
"""nvmetest: NVMe SSDs, end to end.

    python3 tools/nvmetest.py build/ditto.bin build/ditto-initramfs.cpio build/host

QEMU's NVMe controller (1b36:0010) speaks the same protocol as the M.2
SSD in a laptop: admin and I/O queues in memory, doorbells, PRP lists.

1. A "pc" machine with two NVMe controllers:
   - a disk with an MBR partition of random bytes, 512-byte blocks:
     /dev/nvme0n1 and /dev/nvme0n1p1 appear (the names Linux uses), and
     Ditto's cksum of both equals the host's;
   - a blank disk with 4096-byte blocks, as most SSDs have: Ditto makes a
     DittoFS on it, writes files, then writes a few bytes across block
     edges with dd (the driver reads the block, changes it, writes it
     back), and powers off; the controller reports a normal shutdown.
     On the host, fsck.dittofs finds the file system clean, tools/dfs.py
     reads the same bytes, and the dd bytes are where they were written.
2. The 4K disk again on four CPUs, with two writers at once.
3. A q35 machine (a newer PC's chipset) with the first disk.

SPDX-License-Identifier: MIT
"""
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile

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
    return out.split()[:2] if st == 0 else ["error", out]


def make_partitioned(path, mib=48):
    """A disk with an MBR and one partition from sector 2048, all random."""
    rnd = random.Random(3)
    size = mib << 20
    with open(path, "wb") as f:
        f.write(rnd.randbytes(size))
    nsec = size // 512 - 2048
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 0, 0, 0x83, 0, 0, 0, 2048, nsec)
    mbr[510:512] = b"\x55\xaa"
    with open(path, "r+b") as f:
        f.write(mbr)
    return 2048 * 512, nsec * 512


def nvme(n, path, serial, block=512):
    opts = ["-drive", f"if=none,id=nv{n},file={path},format=raw",
            "-device", f"nvme,serial={serial},drive=nv{n}"]
    if block != 512:
        opts[-1] += f",logical_block_size={block},physical_block_size={block}"
    return opts


def poweroff_log(vm):
    """Power off and return what Ditto printed on the way down."""
    vm.p.stdin.write(b"poweroff\n")
    vm.p.stdin.flush()
    try:
        vm.p.wait(60)
    except subprocess.TimeoutExpired:
        vm.close()
        return ""
    rest = vm.p.stdout.read() or b""
    return (vm.buf + rest).decode("utf-8", "replace")


# Bytes dd writes onto the 4K disk past the 100 MiB file system: (offset, data).
# Each crosses or sits inside a 4096-byte block, so the driver must read the
# block, change part of it and write it back.
DD_WRITES = [(120 * 1024 * 1024 + 4090, b"NVMe-RMW!"),        # across two blocks
             (120 * 1024 * 1024 + 9000, "한글 바이트".encode())]


def main():
    tmp = tempfile.mkdtemp(prefix="nvmetest-")
    try:
        disk = os.path.join(tmp, "data.img")
        part_start, part_len = make_partitioned(disk)
        blank = os.path.join(tmp, "blank4k.img")
        with open(blank, "wb") as f:
            f.write(random.Random(4).randbytes(128 << 20))

        print("1. pc: a 512-byte disk and a 4K-block disk on two controllers")
        vm = Ditto(KERNEL, INITRD, mem="512M",
                   extra=nvme(0, disk, "DITTO0001") + nvme(1, blank, "DITTO0002", 4096))
        try:
            dmesg, _ = vm.run("dmesg | grep -E 'nvme|block:'")
            check("controllers_found", len(re.findall(r"nvme\d: 1b36:0010 NVMe 1\.\d+", dmesg)) == 2, dmesg)
            check("interrupts_used", "irq 있음" in dmesg, dmesg)
            check("namespaces_found", re.search(r"nvme0n1: \d+ MiB, 512바이트 블록", dmesg)
                  and re.search(r"nvme1n1: 128 MiB, 4096바이트 블록", dmesg), dmesg)
            parts, _ = vm.run("cat /proc/partitions")
            names = set(re.findall(r"\b(nvme\d+n\d+(?:p\d+)?)\b", parts))
            check("partitions_listed", {"nvme0n1", "nvme0n1p1", "nvme1n1"} <= names, parts)

            want = host_cksum(disk)
            got = ditto_cksum(vm, "/dev/nvme0n1")
            check("whole_disk_reads_right", got == want, (want, got))
            want = host_cksum(disk, part_start, part_len)
            got = ditto_cksum(vm, "/dev/nvme0n1p1")
            check("partition_reads_right", got == want, (want, got))
            out, st = vm.run("dd if=/dev/nvme0n1 of=/dev/null bs=1M status=none")
            check("big_reads", st == 0, out)

            # A DittoFS that ends at 100 MiB: the rest of the disk is for dd.
            out, st = vm.run("mkfs.dittofs /dev/nvme1n1 100M", 120)
            check("mkfs_on_4k_blocks", st == 0, out)
            out, st = vm.run("mount -t dittofs /dev/nvme1n1 /mnt && mkdir /mnt/keep && "
                             "seq 1 300000 > /mnt/keep/numbers && cp /bin/ditto-cmd /mnt/keep/prog && "
                             "echo 'SSD에 썼습니다' > /mnt/keep/한글.txt && sync && "
                             "cksum /mnt/keep/numbers /mnt/keep/prog", 300)
            check("files_written", st == 0, out)
            sums = {line.split()[2]: line.split()[:2] for line in out.splitlines() if len(line.split()) == 3}
            out, st = vm.run("umount /mnt")
            check("unmounted", st == 0, out)
            for off, data in DD_WRITES:
                hexes = "".join(f"\\{b:03o}" for b in data)
                out, st = vm.run(f"printf '{hexes}' | dd of=/dev/nvme1n1 bs=1 seek={off} conv=notrunc,fsync status=none")
                if st != 0:
                    break
            check("dd_partial_writes", st == 0, out)
            off, data = DD_WRITES[0]
            out, st = vm.run(f"dd if=/dev/nvme1n1 bs=1 skip={off} count={len(data)} status=none")
            check("dd_reads_back", st == 0 and out.strip() == data.decode(), out)
            log = poweroff_log(vm)
            check("ssd_shut_down_cleanly", "nvme1: 정상 종료했습니다" in log and "nvme0: 정상 종료했습니다" in log,
                  log[-800:])
        finally:
            vm.close()

        p = subprocess.run([os.path.join(HOST, "fsck.dittofs"), blank], capture_output=True, text=True)
        check("fsck_clean", p.returncode == 0, p.stdout + p.stderr)
        img = dfs.Image(blank)
        try:
            numbers = img.read("/keep/numbers")
            want = "".join(f"{i}\n" for i in range(1, 300001)).encode()
            check("host_reads_numbers", numbers == want, len(numbers or b""))
            prog = img.read("/keep/prog")
            with open(os.path.join(tmp, "prog"), "wb") as f:
                f.write(prog or b"")
            check("host_reads_program", host_cksum(os.path.join(tmp, "prog")) == sums.get("/mnt/keep/prog"))
            check("host_reads_hangul_name", img.read("/keep/한글.txt") == "SSD에 썼습니다\n".encode())
        finally:
            img.close()
        with open(blank, "rb") as f:
            raw = f.read()
        rnd = random.Random(4).randbytes(128 << 20)
        ok = True
        for off, data in DD_WRITES:
            ok &= raw[off:off + len(data)] == data
            # the bytes around the write are the disk's own, not zeros
            ok &= raw[off - 16:off] == rnd[off - 16:off]
            ok &= raw[off + len(data):off + len(data) + 16] == rnd[off + len(data):off + len(data) + 16]
        check("host_sees_dd_bytes", ok)

        print("2. the 4K disk again, on four CPUs, two writers at once")
        vm = Ditto(KERNEL, INITRD, mem="512M", cpus=4, extra=nvme(0, blank, "DITTO0002", 4096))
        try:
            out, st = vm.run("mount -t dittofs /dev/nvme0n1 /mnt && cksum /mnt/keep/numbers && cat /mnt/keep/한글.txt")
            check("files_survive_reboot", st == 0 and sums.get("/mnt/keep/numbers", ["?"])[0] in out
                  and "SSD에 썼습니다" in out, out)
            out, st = vm.run("(seq 1 200000 > /mnt/a &) ; seq 200001 400000 > /mnt/b; wait; sleep 1; "
                             "sync && cat /mnt/a /mnt/b | cksum", 300)
            want = subprocess.run(["cksum"], input="".join(f"{i}\n" for i in range(1, 400001)).encode(),
                                  capture_output=True).stdout.decode().split()[:2]
            check("two_writers", st == 0 and out.split()[:2] == want, (out, want))
            out, st = vm.run("umount /mnt", 60)
            check("umount_on_four_cpus", st == 0, out)
            vm.poweroff()
        finally:
            vm.close()
        p = subprocess.run([os.path.join(HOST, "fsck.dittofs"), blank], capture_output=True, text=True)
        check("fsck_clean_after_smp", p.returncode == 0, p.stdout + p.stderr)

        print("3. q35")
        vm = Ditto(KERNEL, INITRD, mem="512M", extra=["-machine", "q35"] + nvme(0, disk, "DITTO0003"))
        try:
            dmesg, _ = vm.run("dmesg | grep nvme")
            check("q35_controller_found", "nvme0: 1b36:0010" in dmesg, dmesg)
            want = host_cksum(disk, part_start, part_len)
            check("q35_partition_reads_right", ditto_cksum(vm, "/dev/nvme0n1p1") == want)
            vm.poweroff()
        finally:
            vm.close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"nvmetest: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
