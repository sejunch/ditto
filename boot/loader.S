/*
 * loader.S: Ditto's own boot loader (BIOS, second stage).
 *
 * boot/mbr.S loads these 64 sectors at 0x8000 and jumps here in 16-bit
 * real mode with DL = the boot drive.  The loader then
 *
 *   1. greets on the screen and on the first serial port (so a machine
 *      with no screen can be booted, and so tests can watch),
 *   2. waits a moment for a key: Enter boots at once, E edits the kernel
 *      command line (keys from the keyboard or the serial line),
 *   3. turns on the A20 line and asks the BIOS for the memory map (E820),
 *   4. reads the kernel and the initramfs from the disk with INT 13h and
 *      copies them above 1 MiB through "unreal mode" (real mode with the
 *      4 GiB segment limits left over from a trip into protected mode),
 *   5. asks the VESA BIOS for a linear-framebuffer graphics mode (fb=WxH on
 *      the command line, 1024x768 by default; fb=off keeps text mode), so a
 *      real PC gets the same pixel console and window system as QEMU,
 *   6. builds a Multiboot information block and jumps to the kernel in
 *      32-bit protected mode, exactly as GRUB or QEMU's -kernel would.
 *
 * The header at offset 8 says where things are; tools/mkdisk.c fills it
 * in when it builds the disk image.  The kernel's own Multiboot header is
 * read by mkdisk too, so the loader only copies bytes where it is told.
 *
 * SPDX-License-Identifier: MIT
 */
    .code16
    .text
    .global _start
_start:
    jmp     real_start
    .org    8

/* ---- the header (filled in by tools/mkdisk.c and user/sbin/ditto.c) ----
 * The kernels to offer, the default first: each with where its bytes and
 * its initramfs lie on the disk, where they go in memory, and its own
 * command line.  ditto update keeps the one it replaces as the second
 * entry, the way back from a bad update.
 * The layout is boot/bootfmt.h's (entries of DITTO_ENTRY_SIZE bytes). */
#include "bootfmt.h"
#define ENTRY_SIZE   DITTO_ENTRY_SIZE
#define MAX_ENTRIES  DITTO_MAX_ENTRIES
#define E_NAME       DITTO_E_NAME
#define E_CMDLINE    DITTO_E_CMDLINE
#define E_FIELDS     DITTO_E_FIELDS
hdr_magic:      .ascii "DTOLDR02"
timeout:        .long 3             /* seconds to wait for a key */
n_entries:      .long 0
default_entry:  .long 0
                .long 0
entries:        .space ENTRY_SIZE * MAX_ENTRIES
/* ---- end of the header ---- */

real_start:
    cli
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movw    $0x7C00, %sp
    sti
    cld
    movb    %dl, drive

    call    serial_init
    movw    $msg_hello, %si
    call    puts

    call    countdown
    call    add_boot_id
    call    enable_a20
    call    memory_map

    /* The kernel: its bytes, then its zeroed bss. */
    movw    $msg_kernel, %si
    call    puts
    movl    kernel_lba, %eax
    movl    %eax, dap_lba
    movl    kernel_lba+4, %eax
    movl    %eax, dap_lba+4
    movl    load_addr, %edi
    movl    kernel_bytes, %ebp
    call    read_to_memory
    movl    load_addr, %edi
    addl    kernel_bytes, %edi
    movl    bss_end, %ecx
    subl    %edi, %ecx
    jbe     1f
    call    zero_memory
1:  call    newline

    /* The initramfs, on the next page after the kernel. */
    movl    initrd_bytes, %eax
    testl   %eax, %eax
    jz      2f
    movw    $msg_initrd, %si
    call    puts
    movl    bss_end, %edi
    addl    $4095, %edi
    andl    $~4095, %edi
    movl    %edi, mod_start
    movl    %edi, %eax
    addl    initrd_bytes, %eax
    movl    %eax, mod_end
    cmpl    mem_top, %eax           /* will it fit in the memory there is? */
    ja      too_big
    movl    initrd_lba, %eax
    movl    %eax, dap_lba
    movl    initrd_lba+4, %eax
    movl    %eax, dap_lba+4
    movl    initrd_bytes, %ebp
    call    read_to_memory
    call    newline
    movl    $1, mbi_mods_count
    orl     $(1 << 3), mbi_flags
2:
    movw    $msg_go, %si
    call    puts
    call    video_mode
    jmp     enter_kernel

too_big:
    movw    $msg_too_big, %si
    jmp     die

/* ------------------------------------------------------------------ */
/* Output: the screen (BIOS teletype) and COM1 together.               */

serial_init:
    movw    $0x3F9, %dx
    xorb    %al, %al
    outb    %al, %dx                /* no interrupts */
    movw    $0x3FB, %dx
    movb    $0x80, %al
    outb    %al, %dx                /* divisor latch */
    movw    $0x3F8, %dx
    movb    $1, %al
    outb    %al, %dx                /* 115200 baud */
    movw    $0x3F9, %dx
    xorb    %al, %al
    outb    %al, %dx
    movw    $0x3FB, %dx
    movb    $0x03, %al
    outb    %al, %dx                /* 8N1 */
    movw    $0x3FA, %dx
    movb    $0xC7, %al
    outb    %al, %dx                /* FIFO on */
    movw    $0x3FC, %dx
    movb    $0x03, %al
    outb    %al, %dx                /* DTR, RTS */
    ret

/* Print the character in AL. */
putc:
    pushw   %ax
    pushw   %bx
    pushw   %cx
    pushw   %dx
    movb    %al, %cl
    movb    $0x0E, %ah
    movw    $0x0007, %bx
    int     $0x10
    movw    $0x3FD, %dx             /* wait (a while) for the UART */
    movw    $0xFFFF, %bx
1:  inb     %dx, %al
    testb   $0x20, %al
    jnz     2f
    decw    %bx
    jnz     1b
2:  movw    $0x3F8, %dx
    movb    %cl, %al
    outb    %al, %dx
    popw    %dx
    popw    %cx
    popw    %bx
    popw    %ax
    ret

/* Print the NUL-terminated string at SI. */
puts:
    pushw   %ax
1:  lodsb
    testb   %al, %al
    jz      2f
    call    putc
    jmp     1b
2:  popw    %ax
    ret

newline:
    pushw   %si
    movw    $msg_nl, %si
    call    puts
    popw    %si
    ret

/* Print EAX in decimal. */
put_dec:
    pushal
    movl    $10, %ebx
    xorw    %cx, %cx
1:  xorl    %edx, %edx
    divl    %ebx
    pushw   %dx
    incw    %cx
    testl   %eax, %eax
    jnz     1b
2:  popw    %ax
    addb    $'0', %al
    call    putc
    loop    2b
    popal
    ret

die:
    call    puts
    movw    $msg_stop, %si
    call    puts
1:  hlt
    jmp     1b

/* ------------------------------------------------------------------ */
/* Input: a key from the keyboard or COM1, without waiting.            */
/* Returns CF=1 and AL = the character if there was one.               */

getkey:
    movb    $0x01, %ah
    int     $0x16
    jz      1f
    xorb    %ah, %ah
    int     $0x16
    stc
    ret
1:  pushw   %dx
    movw    $0x3FD, %dx
    inb     %dx, %al
    testb   $0x01, %al
    jz      2f
    movw    $0x3F8, %dx
    inb     %dx, %al
    popw    %dx
    stc
    ret
2:  popw    %dx
    clc
    ret

/* The BIOS tick count (18.2 per second) at 0040:006C. */
#define TICKS 0x46C

/* Choose entry EAX: its fields and command line become the ones booted. */
select_entry:
    pushal
    movl    %eax, chosen
    movl    $ENTRY_SIZE, %ecx
    mull    %ecx
    addl    $entries, %eax
    movl    %eax, %esi
    pushw   %si
    movw    $cur, %di
    movw    $E_FIELDS, %cx
    rep movsb
    popw    %si
    addw    $E_CMDLINE, %si
    movw    $cmdline, %di
    movw    $256, %cx
    rep movsb
    movb    $0, cmdline+255
    popal
    ret

/* The menu: each entry's number and name, the default marked. */
print_menu:
    pushal
    xorl    %ebx, %ebx
1:  cmpl    n_entries, %ebx
    jae     9f
    movw    $msg_indent, %si
    call    puts
    movb    %bl, %al
    addb    $'1', %al
    call    putc
    movw    $msg_dot, %si
    call    puts
    movl    %ebx, %eax
    movl    $ENTRY_SIZE, %ecx
    mull    %ecx
    addl    $entries+E_NAME, %eax
    movw    %ax, %si
    movb    $0, E_NAME+63-E_NAME(%si)
    call    puts
    cmpl    default_entry, %ebx
    jne     2f
    movw    $msg_default, %si
    call    puts
2:  call    newline
    incl    %ebx
    jmp     1b
9:  popal
    ret

/* Wait up to `timeout` seconds for a key.  Enter boots the default, a
 * digit boots that entry, e or E edits the command line. */
countdown:
    movl    n_entries, %eax
    testl   %eax, %eax
    jnz     1f
    movw    $msg_no_entry, %si
    jmp     die
1:  cmpl    $MAX_ENTRIES, %eax
    jbe     2f
    movl    $MAX_ENTRIES, n_entries
2:  movl    default_entry, %eax
    cmpl    n_entries, %eax
    jb      3f
    xorl    %eax, %eax
    movl    %eax, default_entry
3:  call    select_entry
    movl    timeout, %ecx
    testl   %ecx, %ecx
    jz      9f
    call    print_menu
    movw    $msg_cmdline, %si
    call    puts
    movw    $cmdline, %si
    call    puts
    call    newline
4:  movw    $msg_wait, %si
    cmpl    $1, n_entries
    jbe     5f
    movw    $msg_wait_menu, %si
5:  call    puts
    movl    %ecx, %eax
    call    put_dec
    movl    TICKS, %ebx
    addl    $18, %ebx
6:  call    getkey
    jc      7f
    cmpl    TICKS, %ebx
    ja      6b
    loop    4b
    jmp     8f
7:  cmpb    $'e', %al
    je      edit
    cmpb    $'E', %al
    je      edit
    cmpb    $'1', %al
    jb      8f
    movzbl  %al, %eax
    subl    $'1', %eax
    cmpl    n_entries, %eax
    jae     8f
    call    select_entry
    call    newline
    movw    $msg_booting, %si
    call    puts
    movl    chosen, %eax
    incl    %eax
    call    put_dec
8:  call    newline
9:  ret

/* Add " ditto.boot=N" to the command line, N the booted entry's serial
 * number, so that Ditto knows which kernel of the menu it runs (ditto
 * update keeps that one as the way back).  Left off when there is no
 * room. */
add_boot_id:
    pushal
    movw    $cmdline, %di
1:  cmpb    $0, (%di)
    je      2f
    incw    %di
    jmp     1b
2:  movw    %di, %ax
    subw    $cmdline, %ax
    cmpw    $256 - 24, %ax
    ja      9f
    movw    $msg_boot_id, %si
3:  lodsb
    testb   %al, %al
    jz      4f
    stosb
    jmp     3b
4:  movl    chosen, %eax
    movl    $ENTRY_SIZE, %ecx
    mull    %ecx
    addl    $entries+DITTO_E_SERIAL, %eax
    movw    %ax, %si
    movl    (%si), %eax
    movl    $10, %ebx
    xorw    %cx, %cx
5:  xorl    %edx, %edx
    divl    %ebx
    pushw   %dx
    incw    %cx
    testl   %eax, %eax
    jnz     5b
6:  popw    %ax
    addb    $'0', %al
    stosb
    loop    6b
    movb    $0, (%di)
9:  popal
    ret

/* Edit the command line in place. */
edit:
    call    newline
    movw    $msg_edit, %si
    call    puts
    movw    $cmdline, %si
    call    puts
    movw    $cmdline, %di           /* DI = the end of the text */
1:  cmpb    $0, (%di)
    je      2f
    incw    %di
    jmp     1b
2:  call    getkey
    jnc     2b
    cmpb    $13, %al
    je      5f
    cmpb    $10, %al
    je      5f
    cmpb    $8, %al
    je      3f
    cmpb    $0x7F, %al
    je      3f
    cmpb    $21, %al                /* Ctrl-U: clear the line */
    je      4f
    cmpb    $0x20, %al
    jb      2b
    cmpb    $0x7E, %al
    ja      2b
    cmpw    $cmdline+255, %di
    jae     2b
    movb    %al, (%di)
    incw    %di
    movb    $0, (%di)
    call    putc
    jmp     2b
3:  cmpw    $cmdline, %di
    je      2b
    decw    %di
    movb    $0, (%di)
    movw    $msg_rubout, %si
    call    puts
    jmp     2b
4:  cmpw    $cmdline, %di
    je      2b
    decw    %di
    movb    $0, (%di)
    movw    $msg_rubout, %si
    call    puts
    jmp     4b
5:  call    newline
    ret

/* ------------------------------------------------------------------ */
/* The A20 line: without it every odd megabyte is a copy of the even.  */

enable_a20:
    call    a20_check
    jnz     9f
    movw    $0x2401, %ax            /* ask the BIOS */
    int     $0x15
    call    a20_check
    jnz     9f
    inb     $0x92, %al              /* "fast A20" */
    testb   $2, %al
    jnz     1f
    orb     $2, %al
    andb    $0xFE, %al
    outb    %al, $0x92
1:  call    a20_check
    jnz     9f
    cli                             /* the keyboard controller, the old way */
    call    kbc_wait
    movb    $0xD1, %al
    outb    %al, $0x64
    call    kbc_wait
    movb    $0xDF, %al
    outb    %al, $0x60
    call    kbc_wait
    sti
    call    a20_check
    jnz     9f
    movw    $msg_a20, %si
    jmp     die
9:  ret

kbc_wait:
    inb     $0x64, %al
    testb   $2, %al
    jnz     kbc_wait
    ret

/* ZF=0 if A20 is on: 0000:0500 and FFFF:0510 are different bytes. */
a20_check:
    pushw   %ds
    pushw   %es
    pushw   %si
    pushw   %di
    pushw   %ax
    xorw    %ax, %ax
    movw    %ax, %ds
    notw    %ax
    movw    %ax, %es
    movw    $0x0500, %di
    movw    $0x0510, %si
    movb    (%di), %al
    pushw   %ax
    movb    %es:(%si), %al
    pushw   %ax
    movb    $0x00, (%di)
    movb    $0xFF, %es:(%si)
    cmpb    $0xFF, (%di)
    popw    %ax
    movb    %al, %es:(%si)
    popw    %ax
    movb    %al, (%di)
    popw    %ax
    popw    %di
    popw    %si
    popw    %es
    popw    %ds
    ret

/* ------------------------------------------------------------------ */
/* The memory map, in Multiboot's format: [size=20][base][length][type] */

#define MAX_MMAP 32
#define SMAP 0x534D4150

memory_map:
    int     $0x12                   /* KiB below 640 KiB */
    movzwl  %ax, %eax
    movl    %eax, mbi_mem_lower
    xorl    %ebx, %ebx
    movw    $mmap_buf, %di
    xorw    %bp, %bp                /* entries kept */
1:  movl    $0xE820, %eax
    movl    $24, %ecx
    movl    $SMAP, %edx
    movl    $1, 24(%di)             /* "valid", for BIOSes that answer 20 bytes */
    pushw   %di
    addw    $4, %di
    int     $0x15
    popw    %di
    jc      5f
    cmpl    $SMAP, %eax
    jne     5f
    cmpl    $24, %ecx               /* an ACPI 3 entry marked "ignore me" */
    jb      2f
    testb   $1, 24(%di)
    jz      4f
2:  movl    12(%di), %eax           /* length 0: skip */
    orl     16(%di), %eax
    jz      4f
    movl    $20, (%di)
    /* mem_upper: the usable block that starts at 1 MiB */
    cmpl    $0x100000, 4(%di)
    jne     3f
    cmpl    $0, 8(%di)
    jne     3f
    cmpl    $1, 20(%di)
    jne     3f
    movl    12(%di), %eax
    cmpl    $0, 16(%di)
    je      7f
    movl    $0xFFF00000, %eax       /* more than 4 GiB: say "a lot" */
7:  movl    %eax, %edx
    addl    $0x100000, %edx
    jc      8f
    movl    %edx, mem_top
8:  shrl    $10, %eax
    movl    %eax, mbi_mem_upper
3:  addw    $24, %di
    incw    %bp
    cmpw    $MAX_MMAP, %bp
    jae     5f
4:  testl   %ebx, %ebx
    jnz     1b
5:  testw   %bp, %bp
    jz      6f
    movw    %bp, %ax
    movw    $24, %cx
    mulw    %cx
    movzwl  %ax, %eax
    movl    %eax, mbi_mmap_length
    orl     $(1 << 6), mbi_flags
    ret
6:  /* no E820: E801 gives the size above 1 MiB in two pieces */
    movw    $0xE801, %ax
    int     $0x15
    jc      no_memory
    testw   %ax, %ax
    jnz     1f
    movw    %cx, %ax
    movw    %dx, %bx
1:  movzwl  %ax, %eax               /* KiB from 1 to 16 MiB */
    movzwl  %bx, %ebx               /* 64 KiB blocks above 16 MiB */
    shll    $6, %ebx
    addl    %ebx, %eax
    movl    %eax, mbi_mem_upper
    shll    $10, %eax
    addl    $0x100000, %eax
    movl    %eax, mem_top
    ret
no_memory:
    movw    $msg_memory, %si
    jmp     die

/* ------------------------------------------------------------------ */
/* Disk to memory: EBP bytes from the sector in dap_lba to address EDI. */

#define BOUNCE_SEG 0x2000               /* 0x20000: 32 KiB per read */
#define BOUNCE     0x20000
#define CHUNK      64

read_to_memory:
    xorw    %bx, %bx                /* reads since the last dot */
1:  testl   %ebp, %ebp
    jz      9f
    movl    %ebp, %eax
    addl    $511, %eax
    shrl    $9, %eax                /* sectors left */
    cmpl    $CHUNK, %eax
    jbe     2f
    movl    $CHUNK, %eax
2:  movw    %ax, dap_count
    movw    $3, %cx                 /* tries */
3:  pushw   %cx
    movw    $dap, %si
    movb    $0x42, %ah
    movb    drive, %dl
    int     $0x13
    popw    %cx
    jnc     4f
    xorb    %ah, %ah                /* reset the drive and try again */
    movb    drive, %dl
    int     $0x13
    loop    3b
    movw    $msg_read, %si
    jmp     die
4:  movzwl  dap_count, %ecx
    shll    $9, %ecx                /* bytes read */
    pushl   %ecx
    movl    $BOUNCE, %esi
    call    copy_memory             /* ESI -> EDI, ECX bytes; EDI moves on */
    popl    %ecx
    movzwl  dap_count, %eax
    addl    %eax, dap_lba
    adcl    $0, dap_lba+4
    cmpl    %ecx, %ebp
    jbe     5f
    subl    %ecx, %ebp
    jmp     6f
5:  xorl    %ebp, %ebp
6:  incw    %bx
    cmpw    $16, %bx                /* a dot every 512 KiB */
    jb      1b
    xorw    %bx, %bx
    movb    $'.', %al
    call    putc
    jmp     1b
9:  ret

/* Unreal mode: load DS and ES with a 4 GiB flat segment in protected
 * mode, come straight back, and keep the limits (the CPU caches them).
 * BIOS calls may undo it, so every copy enters it again. */
unreal:
    cli
    pushw   %ds
    pushw   %es
    lgdt    gdt_desc
    movl    %cr0, %eax
    orb     $1, %al
    movl    %eax, %cr0
    jmp     1f
1:  movw    $0x10, %bx
    movw    %bx, %ds
    movw    %bx, %es
    andb    $0xFE, %al
    movl    %eax, %cr0
    jmp     2f
2:  popw    %es
    popw    %ds
    ret

/* Copy ECX bytes (a multiple of 4) from ESI to EDI, anywhere in 4 GiB. */
copy_memory:
    pushw   %bx
    call    unreal
    shrl    $2, %ecx
    .byte   0x67                    /* addr32: use ESI, EDI, ECX */
    rep movsl
    sti
    popw    %bx
    ret

/* Zero ECX bytes at EDI (rounded up to 4). */
zero_memory:
    pushw   %bx
    call    unreal
    addl    $3, %ecx
    shrl    $2, %ecx
    xorl    %eax, %eax
    .byte   0x67
    rep stosl
    sti
    popw    %bx
    ret

/* ------------------------------------------------------------------ */
/* A graphics screen through the VESA BIOS Extensions (VBE 2.0 and up), */
/* so the kernel's console and the window system have pixels on a real */
/* PC, where there is no QEMU "std VGA" for the kernel to program.      */
/*                                                                      */
/* The command line decides, as it does for the kernel:  fb=off keeps   */
/* the text screen, fb=WxH asks for a size (default 1024x768).  The     */
/* asked size at 32 (else 24) bits a pixel wins; otherwise the largest   */
/* mode that fits inside it.  Only linear-framebuffer, direct-colour     */
/* modes count.  Any failure leaves text mode, which the kernel handles. */

#define MAX_MODES 255

video_mode:
    pushal
    movl    $1024, want_w
    movl    $768, want_h
    call    find_fb_option
    jc      1f
    cmpb    $'o', (%si)
    je      9f                      /* fb=off */
    call    parse_dec
    cmpb    $'x', (%si)
    jne     1f
    movl    %eax, %edx
    incw    %si
    call    parse_dec
    cmpl    $320, %edx
    jb      1f
    cmpl    $4096, %edx
    ja      1f
    cmpl    $200, %eax
    jb      1f
    cmpl    $4096, %eax
    ja      1f
    movl    %edx, want_w
    movl    %eax, want_h
1:
    xorw    %ax, %ax
    movw    %ax, %es
    movw    $vbe_info, %di
    movl    $0x32454256, (%di)      /* "VBE2": ask for the 2.0 block */
    movw    $0x4F00, %ax
    int     $0x10
    cmpw    $0x004F, %ax
    jne     8f
    cmpl    $0x41534556, vbe_info   /* "VESA" */
    jne     8f
    cmpw    $0x0200, vbe_info+4
    jb      8f

    /* Copy the mode list out first: it may live inside the info block,
     * or in a buffer the next BIOS call reuses. */
    xorw    %ax, %ax
    movw    %ax, %es
    pushw   %ds
    movw    vbe_info+14, %si
    movw    vbe_info+16, %ax
    movw    %ax, %ds
    movw    $mode_list, %di
    movw    $MAX_MODES, %cx
2:  lodsw
    stosw
    cmpw    $0xFFFF, %ax
    je      3f
    loop    2b
    movw    $0xFFFF, %ax
    stosw
3:  popw    %ds

    movl    $0, best_score
    movw    $mode_list, %si
4:  movw    (%si), %cx
    addw    $2, %si
    cmpw    $0xFFFF, %cx
    je      6f
    pushw   %si
    call    get_mode_info
    jc      5f
    call    mode_score
    cmpl    best_score, %eax
    jbe     5f
    movl    %eax, best_score
    movw    cur_mode, %ax
    movw    %ax, best_mode
5:  popw    %si
    jmp     4b

6:  cmpl    $0, best_score
    je      8f
    movw    best_mode, %cx
    call    get_mode_info
    jc      8f
    movw    $msg_screen, %si
    call    puts
    movzwl  mode_info+18, %eax
    call    put_dec
    movb    $'x', %al
    call    putc
    movzwl  mode_info+20, %eax
    call    put_dec
    movb    $',', %al
    call    putc
    movb    $' ', %al
    call    putc
    movzbl  mode_info+25, %eax
    call    put_dec
    movw    $msg_bits, %si
    call    puts

    xorw    %ax, %ax
    movw    %ax, %es
    movw    best_mode, %bx
    orw     $0x4000, %bx            /* the linear framebuffer */
    movw    $0x4F02, %ax
    int     $0x10
    cmpw    $0x004F, %ax
    jne     8f

    movl    mode_info+40, %eax
    movl    %eax, mbi_fb_addr
    movzwl  mode_info+16, %eax      /* bytes a line (VBE 2) */
    cmpw    $0x0300, vbe_info+4
    jb      7f
    movzwl  mode_info+50, %eax      /* bytes a line, linear (VBE 3) */
7:  movl    %eax, mbi_fb_pitch
    movzwl  mode_info+18, %eax
    movl    %eax, mbi_fb_width
    movzwl  mode_info+20, %eax
    movl    %eax, mbi_fb_height
    movb    mode_info+25, %al
    movb    %al, mbi_fb_bpp
    movb    $1, mbi_fb_type         /* RGB */
    movb    mode_info+32, %al
    movb    %al, mbi_fb_rpos
    movb    mode_info+31, %al
    movb    %al, mbi_fb_rsize
    movb    mode_info+34, %al
    movb    %al, mbi_fb_gpos
    movb    mode_info+33, %al
    movb    %al, mbi_fb_gsize
    movb    mode_info+36, %al
    movb    %al, mbi_fb_bpos
    movb    mode_info+35, %al
    movb    %al, mbi_fb_bsize
    orl     $(1 << 12), mbi_flags
    jmp     9f

8:  movw    $msg_no_vbe, %si
    call    puts
9:  popal
    ret

/* SI -> the text after "fb=" on the command line; CF set if none. */
find_fb_option:
    movw    $cmdline, %si
1:  cmpb    $0, (%si)
    je      8f
    cmpw    $cmdline, %si
    je      2f
    cmpb    $' ', -1(%si)
    jne     3f
2:  cmpw    $0x6266, (%si)          /* "fb" */
    jne     3f
    cmpb    $'=', 2(%si)
    jne     3f
    addw    $3, %si
    clc
    ret
3:  incw    %si
    jmp     1b
8:  stc
    ret

/* EAX = the decimal number at SI; SI moves past it. */
parse_dec:
    pushl   %ebx
    xorl    %eax, %eax
1:  movzbl  (%si), %ebx
    subl    $'0', %ebx
    cmpl    $9, %ebx
    ja      2f
    imull   $10, %eax, %eax
    addl    %ebx, %eax
    incw    %si
    jmp     1b
2:  popl    %ebx
    ret

/* Mode CX's information into mode_info; CF set if the BIOS refuses. */
get_mode_info:
    movw    %cx, cur_mode
    xorw    %ax, %ax
    movw    %ax, %es
    movw    $mode_info, %di
    movw    $0x4F01, %ax
    int     $0x10
    cmpw    $0x004F, %ax
    jne     1f
    clc
    ret
1:  stc
    ret

/* EAX = how much we like mode_info (0: not at all).  The asked size
 * scores above everything; a smaller mode scores by its area; 32 bits
 * a pixel beats 24 at the same size. */
mode_score:
    pushl   %ebx
    pushl   %ecx
    pushl   %edx
    xorl    %eax, %eax
    movw    mode_info, %bx
    andw    $0x99, %bx              /* supported, colour, graphics, linear */
    cmpw    $0x99, %bx
    jne     9f
    cmpb    $6, mode_info+27        /* direct colour */
    jne     9f
    xorl    %edx, %edx
    cmpb    $32, mode_info+25
    jne     1f
    incl    %edx
    jmp     2f
1:  cmpb    $24, mode_info+25
    jne     9f
2:  cmpl    $0, mode_info+40        /* a linear framebuffer address */
    je      9f
    movzwl  mode_info+18, %ebx
    movzwl  mode_info+20, %ecx
    cmpl    want_w, %ebx
    jne     3f
    cmpl    want_h, %ecx
    jne     3f
    movl    $0x40000000, %eax
    addl    %edx, %eax
    jmp     9f
3:  cmpl    want_w, %ebx
    ja      9f
    cmpl    want_h, %ecx
    ja      9f
    imull   %ecx, %ebx
    leal    (%edx,%ebx,2), %eax
9:  popl    %edx
    popl    %ecx
    popl    %ebx
    ret

    .balign 4
want_w:     .long 0
want_h:     .long 0
best_score: .long 0
best_mode:  .word 0
cur_mode:   .word 0

/* ------------------------------------------------------------------ */
/* Into 32-bit protected mode and the kernel, the Multiboot way.       */

enter_kernel:
    cli
    movl    $cmdline, mbi_cmdline
    movl    $mbi_module, mbi_mods_addr
    movl    $mmap_buf, mbi_mmap_addr
    movl    $loader_name, mbi_loader_name
    movzbl  drive, %eax
    shll    $24, %eax
    orl     $0x00FFFFFF, %eax
    movl    %eax, mbi_boot_device
    lgdt    gdt_desc
    movl    %cr0, %eax
    orb     $1, %al
    movl    %eax, %cr0
    ljmpl   $0x08, $pm32

    .code32
pm32:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %fs
    movw    %ax, %gs
    movw    %ax, %ss
    movl    $0x7C00, %esp
    movl    kernel_entry, %ecx
    movl    $0x2BADB002, %eax
    movl    $mbi, %ebx
    jmp     *%ecx
    .code16

/* ------------------------------------------------------------------ */

    .data
    .balign 8
gdt:
    .quad   0
    .quad   0x00CF9A000000FFFF      /* 0x08: 32-bit code, 4 GiB */
    .quad   0x00CF92000000FFFF      /* 0x10: data, 4 GiB */
gdt_desc:
    .word   gdt_desc - gdt - 1
    .long   gdt

    .balign 4
dap:
    .byte   16, 0
dap_count:
    .word   0
    .word   0, BOUNCE_SEG
dap_lba:
    .quad   0

drive:      .byte 0
    .balign 4
mem_top:    .long 0x100000      /* the end of usable memory above 1 MiB */

/* The entry being booted: its first E_FIELDS bytes, laid out as in the
 * header, then its command line, which E edits. */
    .balign 8
cur:
kernel_lba:     .quad 0
kernel_bytes:   .long 0
load_addr:      .long 0
bss_end:        .long 0
kernel_entry:   .long 0
initrd_lba:     .quad 0
initrd_bytes:   .long 0
                .long 0
cmdline:        .space 256
chosen:         .long 0

/* The Multiboot information block. */
    .balign 4
mbi:
mbi_flags:          .long (1 << 0) | (1 << 1) | (1 << 2) | (1 << 9)
mbi_mem_lower:      .long 0
mbi_mem_upper:      .long 0
mbi_boot_device:    .long 0
mbi_cmdline:        .long 0
mbi_mods_count:     .long 0
mbi_mods_addr:      .long 0
                    .long 0, 0, 0, 0
mbi_mmap_length:    .long 0
mbi_mmap_addr:      .long 0
                    .long 0, 0, 0       /* drives, config table */
mbi_loader_name:    .long 0
                    .long 0             /* APM */
mbi_vbe:            .space 16           /* VBE tables: not given */
mbi_fb_addr:        .quad 0             /* the framebuffer, when video_mode set one */
mbi_fb_pitch:       .long 0
mbi_fb_width:       .long 0
mbi_fb_height:      .long 0
mbi_fb_bpp:         .byte 0
mbi_fb_type:        .byte 0
mbi_fb_rpos:        .byte 0
mbi_fb_rsize:       .byte 0
mbi_fb_gpos:        .byte 0
mbi_fb_gsize:       .byte 0
mbi_fb_bpos:        .byte 0
mbi_fb_bsize:       .byte 0

mbi_module:
mod_start:  .long 0
mod_end:    .long 0
            .long mod_name
            .long 0

loader_name:    .asciz "Ditto boot loader"
mod_name:       .asciz "initramfs"

msg_hello:   .asciz "\r\nDitto boot loader (Ditto OS, designed by Sejun Cheon)\r\n"
msg_cmdline: .asciz "Kernel command line: "
msg_wait:    .asciz "\rEnter: boot now   E: edit the command line   ... "
msg_wait_menu: .asciz "\rEnter: boot 1   2-4: boot that one   E: edit the command line   ... "
msg_booting: .asciz "Booting entry "
msg_boot_id: .asciz " ditto.boot="
msg_indent:  .asciz "  "
msg_dot:     .asciz ". "
msg_default: .asciz "   (default)"
msg_no_entry: .asciz "The boot loader lists no kernel"
msg_edit:    .asciz "Command line (Enter to boot, Ctrl-U to clear): "
msg_rubout:  .asciz "\b \b"
msg_kernel:  .asciz "Loading the kernel "
msg_initrd:  .asciz "Loading the initramfs "
msg_go:      .asciz "Starting Ditto.\r\n"
msg_screen:  .asciz "Screen: "
msg_bits:    .asciz " bits a pixel\r\n"
msg_no_vbe:  .asciz "No VESA graphics mode; the kernel keeps the text screen\r\n"
msg_nl:      .asciz "\r\n"
msg_a20:     .asciz "Cannot turn on the A20 line"
msg_memory:  .asciz "The BIOS gave no memory map"
msg_read:    .asciz "\r\nDisk read error"
msg_too_big: .asciz "\r\nNot enough memory for the initramfs"
msg_stop:    .asciz ". Stopped.\r\n"

    .bss
    .balign 8
mmap_buf:   .space MAX_MMAP * 24 + 8
    .balign 16
vbe_info:   .space 512
mode_info:  .space 256
mode_list:  .space (MAX_MODES + 1) * 2
