/*
 * trampoline.S: where the other CPUs start.
 *
 * A CPU woken by INIT and STARTUP begins in 16-bit real mode at the start
 * of a page below 1 MiB, page:0000 (the page number travels in the
 * STARTUP message).  smp.c copies the bytes between smp_tramp_start and
 * smp_tramp_end to SMP_TRAMP_BASE and fills in the data at the end; this
 * code then takes the CPU the same way boot.S took the first one:
 *
 *   real mode -> 32-bit protected mode -> long mode (paging on, with page
 *   tables that map this page at its own address and the kernel half as
 *   the kernel sees it) -> a call to smp_ap_main(cpu) on its own stack.
 *
 * Everything here runs from the copy, so addresses are computed as
 * "offset in this file + SMP_TRAMP_BASE" (T() below); the copy in the
 * kernel image itself is never executed.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/smp.h>

#define T(x) ((x) - smp_tramp_start + SMP_TRAMP_BASE)

    .section .rodata
    .balign 16
    .global smp_tramp_start, smp_tramp_end
    .global smp_tramp_cr3, smp_tramp_efer, smp_tramp_stack, smp_tramp_entry, smp_tramp_arg

    .code16
smp_tramp_start:
    cli
    cld
    xorw    %ax, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    lgdtl   T(tramp_gdtr)
    movl    %cr0, %eax
    orl     $1, %eax                /* PE */
    movl    %eax, %cr0
    ljmpl   $0x08, $T(tramp32)

    .code32
tramp32:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movl    %cr4, %eax
    orl     $(1 << 5), %eax         /* PAE */
    movl    %eax, %cr4
    movl    T(smp_tramp_cr3), %eax
    movl    %eax, %cr3
    movl    $0xC0000080, %ecx       /* EFER: long mode (and NX if the kernel uses it) */
    rdmsr
    orl     T(smp_tramp_efer), %eax
    wrmsr
    movl    %cr0, %eax
    orl     $0x80010001, %eax       /* PG | WP | PE */
    movl    %eax, %cr0
    ljmpl   $0x18, $T(tramp64)

    .code64
tramp64:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    xorl    %eax, %eax
    movw    %ax, %fs
    movw    %ax, %gs
    movq    T(smp_tramp_stack), %rsp
    movq    T(smp_tramp_arg), %rdi
    movq    T(smp_tramp_entry), %rax
    xorl    %ebp, %ebp
    callq   *%rax                   /* smp_ap_main() does not return */
    ud2

    .balign 8
tramp_gdt:
    .quad 0
    .quad 0x00CF9A000000FFFF        /* 0x08: 32-bit code */
    .quad 0x00CF92000000FFFF        /* 0x10: data */
    .quad 0x00AF9A000000FFFF        /* 0x18: 64-bit code */
tramp_gdtr:
    .word 4 * 8 - 1
    .long T(tramp_gdt)

    .balign 8
smp_tramp_cr3:   .long 0            /* temporary page tables (below 4 GiB) */
smp_tramp_efer:  .long 0            /* bits to set in EFER */
smp_tramp_stack: .quad 0
smp_tramp_entry: .quad 0
smp_tramp_arg:   .quad 0
smp_tramp_end:
