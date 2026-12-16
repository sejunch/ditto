/*
 * efitramp.S: from UEFI's long mode to a Multiboot kernel.
 *
 * boot/efi.c copies these bytes 256 bytes into a page below 1 GiB whose
 * first bytes hold struct tramp_args, and calls them, after
 * ExitBootServices, with that page's address in RCX:
 *
 *    0  src       where the kernel's bytes wait (0 len: already in place)
 *    8  dst       the kernel's load address
 *   16  len       bytes to copy
 *   24  zero_len  bytes of .bss to clear after them
 *   32  mbi       the Multiboot information block (32-bit)
 *   36  entry     the kernel's entry point (32-bit)
 *   40  gdt[3]    null, 32-bit code (0x08), 32-bit data (0x10)
 *
 * It loads that GDT, far-returns into 32-bit code, turns paging off (which
 * leaves long mode), clears EFER.LME, and only then copies the kernel:
 * the firmware's page tables may well sit where the kernel goes, so
 * nothing may touch that memory while they are in use.  It enters the
 * kernel as a Multiboot loader would, EAX = 0x2BADB002 and EBX = mbi.
 *
 * Everything is position independent: the code runs wherever the page is.
 *
 * SPDX-License-Identifier: MIT
 */

    .text
    .global efi_tramp_start
    .global efi_tramp_end

    .code64
efi_tramp_start:
    cli
    cld
    movq    %rcx, %rbx              /* the page: args, then this code */
    leaq    4096(%rbx), %rsp        /* a stack at the page's top */

    subq    $16, %rsp               /* GDTR: limit, then base */
    movw    $23, (%rsp)
    leaq    40(%rbx), %rax
    movq    %rax, 2(%rsp)
    lgdt    (%rsp)
    addq    $16, %rsp

    pushq   $0x08
    leaq    1f(%rip), %rax
    pushq   %rax
    lretq

    .code32
1:  movl    $0x10, %eax
    movl    %eax, %ds
    movl    %eax, %es
    movl    %eax, %ss
    movl    %eax, %fs
    movl    %eax, %gs

    movl    %cr0, %eax              /* paging off: out of long mode */
    andl    $0x7FFFFFFF, %eax
    movl    %eax, %cr0
    movl    $0xC0000080, %ecx       /* EFER.LME off */
    rdmsr
    andl    $~0x100, %eax
    wrmsr
    xorl    %eax, %eax              /* no PAE, no global pages: a clean start */
    movl    %eax, %cr4

    movl    0(%ebx), %esi           /* the kernel into place */
    movl    8(%ebx), %edi
    movl    16(%ebx), %ecx
    rep movsb
    movl    24(%ebx), %ecx
    xorl    %eax, %eax
    rep stosb

    movl    36(%ebx), %edx
    movl    32(%ebx), %ebx
    movl    $0x2BADB002, %eax
    jmp     *%edx
efi_tramp_end:
