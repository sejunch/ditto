#!/usr/bin/env python3
"""ahcitest: SATA disks and an optical drive behind AHCI, end to end.

    python3 tools/ahcitest.py build/ditto.bin build/ditto-initramfs.cpio build/host

QEMU's ICH9 AHCI controller is the one a real PC from the last fifteen
years has, so this is the test for Ditto on a PC's own disks.

1. An "pc" machine with an AHCI card and three drives on it:
   - port 0: a disk with an MBR partition of random bytes: /dev/sda and
     /dev/sda1 appear, and Ditto's cksum of both equals the host's;
   - port 1: a CD drive with an ISO 9660 disc: /dev/sr0 is read-only,
     its cksum equals the image's, the disc mounts and a file on it reads
     back whole;
   - port 3: a blank disk: Ditto makes a DittoFS on /dev/sdb, writes
     files, unmounts and powers off; on the host fsck.dittofs finds it
     clean and tools/dfs.py reads the same bytes.
2. The disk Ditto wrote, again, on four CPUs: the files are still there,
   and a write and an unmount finish (an unmount used to wait for the
   file system's commit thread on another CPU while holding the kernel
   lock, and never returned).
3. A q35 machine, whose AHCI controller is built into the chipset, with
   the first disk and an empty CD drive: the disk reads right and the
   empty drive is reported, not hung on.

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
MKISO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "mkiso.py")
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
    parts = out.split()
    return parts[:2] if st == 0 else ["error", out]


def make_partitioned(path, mib=48):
    """A disk with an MBR and one partition from sector 2048, all random."""
    rnd = random.Random(1)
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


def ahci_drives(machine, drives):
    """QEMU options: drives is a list of (port, kind, path or None)."""
    opts = []
    bus = "ide" if machine == "q35" else "ahci"
    if machine != "q35":
        opts += ["-device", "ahci,id=ahci"]
    for port, kind, path in drives:
        did = f"d{port}"
        if path:
            fmt = "raw"
            ro = ",readonly=on" if kind == "cd" else ""
            opts += ["-drive", f"if=none,id={did},file={path},format={fmt}{ro}"]
            opts += ["-device", f"ide-{kind},drive={did},bus={bus}.{port}"]
        else:
            opts += ["-device", f"ide-{kind},bus={bus}.{port}"]
    return opts


def main():
    tmp = tempfile.mkdtemp(prefix="ahcitest-")
    try:
        disk = os.path.join(tmp, "data.img")
        part_start, part_len = make_partitioned(disk)

        src = os.path.join(tmp, "cdsrc")
        os.makedirs(src)
        rnd = random.Random(2)
        payload = rnd.randbytes(3 * 1024 * 1024 + 777)
        with open(os.path.join(src, "big.bin"), "wb") as f:
            f.write(payload)
        with open(os.path.join(src, "hello.txt"), "w") as f:
            f.write("안녕, 광학 드라이브\n")
        iso = os.path.join(tmp, "disc.iso")
        subprocess.run([sys.executable, MKISO, "--rock", "--joliet", src, iso], check=True,
                       capture_output=True)

        blank = os.path.join(tmp, "blank.img")
        with open(blank, "wb") as f:
            f.truncate(128 << 20)

        print("1. pc + AHCI: disk, CD, blank disk")
        vm = Ditto(KERNEL, INITRD, mem="512M",
                   extra=ahci_drives("pc", [(0, "hd", disk), (1, "cd", iso), (3, "hd", blank)]))
        try:
            dmesg, _ = vm.run("dmesg | grep -E 'ahci|block:'")
            check("controller_found", re.search(r"ahci: 8086:2922 AHCI 1\.\d+", dmesg), dmesg)
            check("three_drives", all(re.search(fr"ahci: port {p}: {n}:", dmesg)
                                      for p, n in ((0, "sda"), (1, "sr0"), (3, "sdb"))), dmesg)
            check("sata_speed_shown", "SATA " in dmesg, dmesg)
            parts, _ = vm.run("cat /proc/partitions")
            names = set(re.findall(r"\b(sd[a-z]\d*|sr\d)\b", parts))
            check("partitions_listed", {"sda", "sda1", "sdb", "sr0"} <= names, parts)

            want = host_cksum(disk)
            check("whole_disk_reads_right", ditto_cksum(vm, "/dev/sda") == want, (want, ditto_cksum(vm, "/dev/sda")))
            want = host_cksum(disk, part_start, part_len)
            check("partition_reads_right", ditto_cksum(vm, "/dev/sda1") == want)

            want = host_cksum(iso)
            got = ditto_cksum(vm, "/dev/sr0")
            check("cd_reads_right", got == want, (want, got))
            out, st = vm.run("mount /dev/sr0 /mnt && cat /mnt/hello.txt")
            check("cd_mounts", st == 0 and "안녕, 광학 드라이브" in out, out)
            out, st = vm.run("cksum /mnt/big.bin")
            want = host_cksum(os.path.join(src, "big.bin"))
            check("cd_file_reads_right", st == 0 and out.split()[:2] == want, (out, want))
            out, st = vm.run("echo x > /dev/sr0")
            check("cd_is_read_only", st != 0, out)
            vm.run("umount /mnt")

            out, st = vm.run("mkfs.dittofs /dev/sdb", 120)
            check("mkfs_on_sata", st == 0, out)
            out, st = vm.run("mount -t dittofs /dev/sdb /mnt && mkdir /mnt/keep && "
                             "seq 1 300000 > /mnt/keep/numbers && cp /bin/ditto-cmd /mnt/keep/prog && "
                             "echo '디스크에 썼습니다' > /mnt/keep/한글.txt && sync && "
                             "cksum /mnt/keep/numbers /mnt/keep/prog", 300)
            check("files_written", st == 0, out)
            sums = {line.split()[2]: line.split()[:2] for line in out.splitlines() if len(line.split()) == 3}
            out, st = vm.run("umount /mnt")
            check("unmounted", st == 0, out)
            vm.poweroff()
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
            check("host_reads_hangul_name", img.read("/keep/한글.txt") == "디스크에 썼습니다\n".encode())
        finally:
            img.close()

        print("2. the written disk after a fresh boot, on four CPUs")
        vm = Ditto(KERNEL, INITRD, mem="512M", cpus=4, extra=ahci_drives("pc", [(0, "hd", blank)]))
        try:
            out, st = vm.run("mount -t dittofs /dev/sda /mnt && cksum /mnt/keep/numbers && cat /mnt/keep/한글.txt")
            check("files_survive_reboot", st == 0 and sums.get("/mnt/keep/numbers", ["?"])[0] in out
                  and "디스크에 썼습니다" in out, out)
            out, st = vm.run("echo more >> /mnt/keep/한글.txt && umount /mnt", 60)
            check("umount_on_four_cpus", st == 0, out)
            vm.poweroff()
        finally:
            vm.close()

        print("3. q35 (AHCI in the chipset), empty CD drive")
        vm = Ditto(KERNEL, INITRD, mem="512M",
                   extra=["-machine", "q35"] + ahci_drives("q35", [(0, "hd", disk), (2, "cd", None)]))
        try:
            dmesg, _ = vm.run("dmesg | grep -E 'ahci'")
            check("q35_controller_found", "ahci: 8086:2922" in dmesg, dmesg)
            check("empty_cd_reported", re.search(r"port 2: .*디스크가 없습니다", dmesg), dmesg)
            want = host_cksum(disk)
            check("q35_disk_reads_right", ditto_cksum(vm, "/dev/sda") == want)
            vm.poweroff()
        finally:
            vm.close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"ahcitest: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
