/*
 * bootfmt.h: where Ditto's boot loaders find their kernels on a Ditto disk.
 * Only #defines, so that boot/loader.S, boot/efi.c, tools/mkdisk.c and
 * user/sbin/ditto.c (ditto update) all take them from here.
 *
 *   LBA 0           boot/mbr.S and the partition table.  Its Disk Address
 *                   Packet (byte 416) names the loader copy in use; "DTMB"
 *                   at byte 432 marks this layout.
 *   LBA 1..64       loader copy A (boot/loader.S, its header filled in)
 *   LBA 65..128     loader copy B
 *   partition 1     (type 0xDA, and partition 4 when ditto update had to
 *                   add room) the kernels and initramfs images, as raw
 *                   bytes wherever the header says
 *   partition 3     (type 0xEF) the EFI system partition: BOOTX64.EFI, which
 *                   reads the same header through the firmware's disk
 *                   access, and \DITTO\ with the kernel the disk was made
 *                   with, for a firmware where that fails
 *
 * The header of a loader copy lists up to four kernels, the default first
 * (the one before the last update is kept second).  An update writes the
 * new kernel where no entry points, then the copy not in use, then sector
 * 0 alone: a disk loses power before or after that one write, never in the
 * middle of a switch.
 *
 * A GPT disk Ditto was installed on (ditto install, user/sbin/install.h)
 * has the same pieces inside Ditto's boot partition (GPT type
 * D1770B00-7DA0-4C0F-9E5A-0B0071D0DA01): its first sector holds what
 * sector 0 holds above, the two loader copies follow at partition sectors
 * 1..64 and 65..128, the kernels from 1 MiB in.  Every LBA in them (the
 * loader copy in use, the entries' kernel and initramfs) counts from the
 * start of the disk.  BOOTX64.EFI, as \EFI\Ditto\dittox64.efi on the ESP,
 * finds the partition by the GUID that \EFI\Ditto\DITTO.CFG's bootpart=
 * names.  Only the UEFI loader boots such a disk.  ditto update finds the
 * partition by its type and updates it as above, writing nowhere else on
 * the disk; on the ESP it changes only \EFI\Ditto\dittox64.efi (keeping
 * the one before as dittox64.old.efi).
 *
 * Disks made before this layout have one loader at LBA 1 with a header
 * "DTOLDR01" for one kernel (the DITTO_V1_ offsets) and sector 0 without
 * "DTMB"; ditto update reads them and moves them over.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_BOOTFMT_H
#define DITTO_BOOTFMT_H

#define DITTO_SECTOR            512
#define DITTO_LOADER_SECTORS    64
#define DITTO_LOADER_A          1
#define DITTO_LOADER_B          65
#define DITTO_FIRST_PART_LBA    2048    /* 1 MiB: the gap ends here */

/* sector 0 */
#define DITTO_MBR_DAP           416     /* 16 bytes: the BIOS's Disk Address Packet */
#define DITTO_MBR_LOADER_LBA    424     /* u64 in the packet: the loader copy in use */
#define DITTO_MBR_MAGIC         432     /* "DTMB" */
#define DITTO_MBR_CODE_END      440     /* the disk signature and the table follow */
#define DITTO_PART_TABLE        446
#define DITTO_PART_BOOT         0xDA    /* where the kernels live */
#define DITTO_PART_ESP          0xEF

/* a loader copy's header */
#define DITTO_HDR_MAGIC         8       /* "DTOLDR02" */
#define DITTO_HDR_TIMEOUT       16      /* u32 seconds */
#define DITTO_HDR_COUNT         20      /* u32 entries */
#define DITTO_HDR_DEFAULT       24      /* u32 the entry booted without a key */
#define DITTO_HDR_ENTRIES       32
#define DITTO_ENTRY_SIZE        368
#define DITTO_MAX_ENTRIES       4

/* an entry */
#define DITTO_E_KERNEL_LBA      0       /* u64: the kernel's load image (what its
                                           Multiboot header says to load) */
#define DITTO_E_KERNEL_BYTES    8       /* u32 */
#define DITTO_E_LOAD_ADDR       12      /* u32: where those bytes go */
#define DITTO_E_BSS_END         16      /* u32: zero from their end to here */
#define DITTO_E_ENTRY           20      /* u32: where to jump */
#define DITTO_E_INITRD_LBA      24      /* u64 */
#define DITTO_E_INITRD_BYTES    32      /* u32 */
#define DITTO_E_KERNEL_CRC      36      /* u32: CRC-32 (zlib's) of the load image */
#define DITTO_E_INITRD_CRC      40      /* u32 */
#define DITTO_E_SERIAL          44      /* u32: a number no other entry of the menu has;
                                           the loaders pass it on as ditto.boot=N */
#define DITTO_E_NAME            48      /* 64 bytes, NUL-ended ASCII: the menu's line */
#define DITTO_E_NAME_MAX        64
#define DITTO_E_CMDLINE         112     /* 256 bytes, NUL-ended */
#define DITTO_E_CMDLINE_MAX     256
#define DITTO_E_FIELDS          40      /* what the BIOS loader copies to boot */

/* the old header, "DTOLDR01" at 8 */
#define DITTO_V1_KERNEL_LBA     16
#define DITTO_V1_KERNEL_BYTES   24
#define DITTO_V1_LOAD_ADDR      28
#define DITTO_V1_BSS_END        32
#define DITTO_V1_ENTRY          36
#define DITTO_V1_INITRD_LBA     40
#define DITTO_V1_INITRD_BYTES   48
#define DITTO_V1_TIMEOUT        52
#define DITTO_V1_CMDLINE        56

/* ---- an update file (tools/mkupdate.c, read by user/sbin/ditto.c) ----
 * One 512-byte header, then the parts, each from a 4 KiB boundary: the
 * kernel file as built, the initramfs, mbr.bin, loader.bin and BOOTX64.EFI
 * (the last three optional), each with its SHA-256.  Little-endian. */
#define DITTO_UPD_MAGIC         "DTUPDATE"  /* at 0 */
#define DITTO_UPD_VERSION       8       /* u32: 1 */
#define DITTO_UPD_COUNT         12      /* u32: parts */
#define DITTO_UPD_LABEL         16      /* 64 bytes, NUL-ended ASCII: the menu's name for it */
#define DITTO_UPD_ITEMS         80
#define DITTO_UPD_ITEM_SIZE     64
#define DITTO_UPD_MAX_ITEMS     6
#define DITTO_UPD_I_NAME        0       /* 16 bytes: kernel, initrd, mbr, loader, efi */
#define DITTO_UPD_I_OFFSET      16      /* u64 bytes from the start */
#define DITTO_UPD_I_SIZE        24      /* u64 */
#define DITTO_UPD_I_SHA256      32      /* 32 bytes */
#define DITTO_UPD_CRC           508     /* u32: CRC-32 of bytes 0..507 */

#endif
