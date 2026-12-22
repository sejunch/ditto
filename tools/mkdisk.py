#!/usr/bin/env python3
"""mkdisk.py: build a bootable Ditto disk image (BIOS and UEFI, MBR).

    mkdisk.py --mbr mbr.bin --loader loader.bin --kernel ditto.bin \\
              --initrd ditto-initramfs.cpio [--cmdline "..."] [--timeout 3] \\
              [--efi BOOTX64.EFI] [--data data.img] -o ditto.img

The image:

    LBA 0            boot/mbr.S, with the partition table
    LBA 1..64        boot/loader.S, its header filled in here
    1 MiB            partition 1 (type 0xDA, "non-file-system data",
                     marked active): the kernel's bytes, then the
                     initramfs on the next 4 KiB boundary
    after it         partition 3 (type 0xEF), only with --efi: the EFI
                     system partition, FAT32, with \\EFI\\BOOT\\BOOTX64.EFI
                     (boot/efi.c) and \\DITTO\\ holding the kernel, the
                     initramfs and DITTO.CFG (the command line and the
                     countdown); tools/fat32.py writes it
    after that       partition 2 (type 0x83), only with --data: a file
                     system image to carry along, such as DittoFS

The EFI partition takes slot 3 so that the data partition keeps its
number (/dev/vda2 and the like) with or without it.

The kernel's own Multiboot header (the "a.out kludge" kind, which
boot/loader.S relies on) says where its bytes go and where to jump;
this script reads it so that the loader only has to copy.

Write the image to a USB stick with dd and a PC boots it, with a BIOS
through partition 1 and with UEFI through partition 3; QEMU boots it
with -drive file=ditto.img, and with OVMF as its firmware the UEFI way.

SPDX-License-Identifier: MIT
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fat32 import make_fat32  # noqa: E402

SECTOR = 512
LOADER_SECTORS = 64
PART1_LBA = 2048                    # 1 MiB, where partitioners put the first one
MB_MAGIC = 0x1BADB002
MB_AOUT = 1 << 16


def die(msg):
    print(f"mkdisk: {msg}", file=sys.stderr)
    sys.exit(1)


def multiboot_header(kernel):
    """Find the Multiboot header in the first 8 KiB; return its fields."""
    for off in range(0, min(len(kernel), 8192) - 32, 4):
        magic, flags, check = struct.unpack_from("<III", kernel, off)
        if magic == MB_MAGIC and (magic + flags + check) & 0xFFFFFFFF == 0:
            if not flags & MB_AOUT:
                die("the kernel's Multiboot header has no load addresses (flag 16)")
            header_addr, load_addr, load_end, bss_end, entry = struct.unpack_from("<5I", kernel, off + 12)
            start = off - (header_addr - load_addr)
            if start < 0:
                die("the kernel's Multiboot header puts its load address before the file")
            size = (load_end - load_addr) if load_end else len(kernel) - start
            if start + size > len(kernel):
                die("the kernel file is shorter than its Multiboot header says")
            return start, size, load_addr, max(bss_end, load_addr + size), entry
    die("no Multiboot header in the kernel's first 8 KiB")


def sectors(n):
    return (n + SECTOR - 1) // SECTOR


def chs(lba):
    """The old cylinder/head/sector form, saturated as everyone does."""
    heads, spt = 255, 63
    c = lba // (heads * spt)
    if c > 1023:
        return bytes([254, 255, 255])
    h = (lba // spt) % heads
    s = lba % spt + 1
    return bytes([h, ((c >> 2) & 0xC0) | s, c & 0xFF])


def part_entry(active, ptype, lba, count):
    return struct.pack("<B3sB3sII", 0x80 if active else 0, chs(lba), ptype, chs(lba + count - 1), lba, count)


def main():
    ap = argparse.ArgumentParser(description="Build a bootable Ditto disk image.")
    ap.add_argument("--mbr", required=True)
    ap.add_argument("--loader", required=True)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--initrd")
    ap.add_argument("--cmdline", default="")
    ap.add_argument("--timeout", type=int, default=3)
    ap.add_argument("--data", help="a file system image for partition 2")
    ap.add_argument("--efi", help="BOOTX64.EFI: add an EFI system partition (partition 3)")
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args()

    mbr = open(a.mbr, "rb").read()
    loader = bytearray(open(a.loader, "rb").read())
    kernel = open(a.kernel, "rb").read()
    initrd = open(a.initrd, "rb").read() if a.initrd else b""
    data_size = os.path.getsize(a.data) if a.data else 0     # copied in pieces below, holes kept

    if len(mbr) > 446:
        die(f"the MBR code is {len(mbr)} bytes; it must fit in 446")
    if len(loader) > LOADER_SECTORS * SECTOR:
        die(f"the loader is {len(loader)} bytes; it must fit in {LOADER_SECTORS * SECTOR}")
    if loader[8:16] != b"DTOLDR01":
        die("the loader has no DTOLDR01 header at offset 8")
    cmd = a.cmdline.encode()
    if len(cmd) > 255:
        die("the command line is longer than 255 bytes")

    kstart, ksize, load_addr, bss_end, entry = multiboot_header(kernel)
    kernel_lba = PART1_LBA
    initrd_lba = kernel_lba + ((sectors(ksize) + 7) // 8) * 8
    part1_end = initrd_lba + sectors(len(initrd))
    part1_end = (part1_end + 2047) // 2048 * 2048
    part1_len = part1_end - PART1_LBA

    struct.pack_into("<QIIIIQII", loader, 16, kernel_lba, ksize, load_addr, bss_end, entry,
                     initrd_lba if initrd else 0, len(initrd), a.timeout)
    loader[56:56 + 256] = cmd + bytes(256 - len(cmd))

    slots = [part_entry(True, 0xDA, PART1_LBA, part1_len), bytes(16), bytes(16), bytes(16)]
    total = part1_end
    esp = b""
    if a.efi:
        esp_lba = total
        cfg = f"# Ditto's UEFI boot loader reads this (boot/efi.c)\ncmdline={a.cmdline}\ntimeout={a.timeout}\n"
        files = {
            "EFI/BOOT/BOOTX64.EFI": open(a.efi, "rb").read(),
            "DITTO/DITTO.BIN": kernel,
            "DITTO/INITRD.CPI": initrd,
            "DITTO/DITTO.CFG": cfg.encode(),
        }
        need = sum(len(v) for v in files.values())
        esp_mib = max(34, (need * 5 // 4 >> 20) + 2)
        esp = make_fat32(esp_mib << 20, files, label="DITTO EFI", hidden=esp_lba)
        slots[2] = part_entry(False, 0xEF, esp_lba, len(esp) // SECTOR)
        total = esp_lba + len(esp) // SECTOR
    if data_size:
        data_lba = total
        data_len = (sectors(data_size) + 2047) // 2048 * 2048
        slots[1] = part_entry(False, 0x83, data_lba, data_len)
        total = data_lba + data_len
    table = b"".join(slots)

    head = data_lba if data_size else total
    img = bytearray(head * SECTOR)
    img[0:len(mbr)] = mbr
    img[440:444] = struct.pack("<I", 0x44545430)          # disk signature "0TTD"
    img[446:510] = table
    img[510:512] = b"\x55\xAA"
    img[SECTOR:SECTOR + len(loader)] = loader
    k = kernel[kstart:kstart + ksize]
    img[kernel_lba * SECTOR:kernel_lba * SECTOR + len(k)] = k
    img[initrd_lba * SECTOR:initrd_lba * SECTOR + len(initrd)] = initrd
    if esp:
        img[esp_lba * SECTOR:esp_lba * SECTOR + len(esp)] = esp
    with open(a.output, "wb") as out:
        out.write(img)
        if data_size:
            # A big file system (the Linux programs' one is gigabytes, mostly
            # empty): a mebibyte at a time, and runs of zeros left as holes.
            zero = bytes(1 << 20)
            with open(a.data, "rb") as f:
                while True:
                    chunk = f.read(1 << 20)
                    if not chunk:
                        break
                    if chunk == zero[:len(chunk)]:
                        out.seek(len(chunk), 1)
                    else:
                        out.write(chunk)
        out.truncate(total * SECTOR)
    print(f"mkdisk: {a.output}: {total * SECTOR // (1024 * 1024)} MiB, kernel {ksize // 1024} KiB at "
          f"{load_addr:#x}, initramfs {len(initrd) // 1024} KiB" + (f", EFI partition {len(esp) >> 20} MiB" if esp else "")
          + (f", data {data_size // 1024} KiB" if data_size else ""))


if __name__ == "__main__":
    main()
