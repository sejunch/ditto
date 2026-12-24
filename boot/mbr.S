/*
 * mbr.S: the first sector of a Ditto disk.
 *
 * The BIOS loads this sector at 0x7C00 and jumps to it in 16-bit real
 * mode with DL = the drive it came from.  All it does is read the second
 * stage (boot/loader.S, 64 sectors in the gap before the first partition)
 * to 0x8000 with the BIOS's LBA read (INT 13h, AH=42h) and jump there,
 * still with DL = the drive.
 *
 * The gap holds two copies of the loader, at LBA 1 and LBA 65, each with
 * its own list of kernels (the boot menu).  This sector says which one is
 * in use: the Disk Address Packet at byte 416 names its first sector, and
 * "DTMB" at byte 432 marks a disk laid out so.  `ditto update` writes the
 * other copy, then this one sector, so that the switch to a new kernel
 * happens all at once or not at all (user/sbin/ditto.c, docs/booting.md).
 *
 * Bytes 440..445 are the disk signature and 446..509 the partition table,
 * which tools/mkdisk.c and ditto update write; this code stays out of
 * them.
 *
 * SPDX-License-Identifier: MIT
 */
    .code16
    .text
    .global _start
_start:
    cli
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movw    $0x7C00, %sp
    ljmp    $0, $1f                 /* some BIOSes jump to 07C0:0000 */
1:  sti
    cld
    movb    %dl, drive

    /* The LBA extensions are there on everything since the late 1990s. */
    movb    $0x41, %ah
    movw    $0x55AA, %bx
    int     $0x13
    jc      no_lba
    cmpw    $0xAA55, %bx
    jne     no_lba

    movw    $dap, %si
    movb    $0x42, %ah
    movb    drive, %dl
    int     $0x13
    jc      read_error
    cmpl    $0x4C4F5444, 0x8008     /* "DTOL": the loader's magic */
    jne     no_loader

    movb    drive, %dl
    ljmp    $0, $0x8000

no_lba:
    movw    $msg_lba, %si
    jmp     fail
read_error:
    movw    $msg_read, %si
    jmp     fail
no_loader:
    movw    $msg_loader, %si
fail:
    call    puts
    movw    $msg_halt, %si
    call    puts
2:  hlt
    jmp     2b

/* Print the NUL-terminated string at DS:SI on the screen. */
puts:
    lodsb
    testb   %al, %al
    jz      3f
    movb    $0x0E, %ah
    movw    $0x0007, %bx
    int     $0x10
    jmp     puts
3:  ret

drive:
    .byte   0

msg_lba:    .asciz "Ditto: this BIOS cannot read disks by LBA"
msg_read:   .asciz "Ditto: disk read error"
msg_loader: .asciz "Ditto: the boot loader is missing"
msg_halt:   .asciz ". Stopped.\r\n"

    .org    416
dap:                                /* Disk Address Packet for AH=42h */
    .byte   16, 0
    .word   64                      /* sectors */
    .word   0x8000, 0               /* offset, segment */
    .quad   1                       /* starting LBA: the loader in use */
    .ascii  "DTMB"                  /* at 432: a disk with two loader copies */
    .org    446                     /* the partition table goes here */
