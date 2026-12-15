/*
 * boot.S: from the Multiboot hand-off to 64-bit C.
 *
 * A Multiboot loader (GRUB, or QEMU's -kernel) jumps to `_start` in 32-bit
 * protected mode with paging off, EAX = 0x2BADB002 and EBX = the physical
 * address of the Multiboot information block.  This file:
 *
 *   1. checks that the CPU can run 64-bit code at all,
 *   2. builds a throwaway set of page tables that map the first 1 GiB of
 *      physical memory three times: at its own address (so the instruction
 *      after "enable paging" still exists), at KERNEL_VMA (-2 GiB), where
 *      the kernel is linked, and at DIRECT_MAP_BASE, so phys_to_virt()
 *      works for low memory before the real page tables exist,
 *   3. switches the CPU to long mode and jumps to the higher half,
 *   4. calls kmain(magic, info) on the boot stack.
 *
 * The real page tables are built in C (mm/vmm.c), which then drops the
 * identity mapping.
 *
 * The kernel is a flat binary using the Multiboot "a.out kludge" (header
 * flag bit 16), so the same file boots from QEMU's -kernel, which refuses
 * 64-bit ELF images, and from GRUB's `multiboot` command.
 *
 * SPDX-License-Identifier: MIT
 */

#include <arch/layout.h>

#define MB_MAGIC        0x1BADB002
#define MB_FLAG_ALIGN   (1 << 0)    /* page-align boot modules */
#define MB_FLAG_MEMINFO (1 << 1)    /* we want the memory map */
#define MB_FLAG_AOUT    (1 << 16)   /* load addresses are in the header */
#define MB_FLAGS        (MB_FLAG_ALIGN | MB_FLAG_MEMINFO | MB_FLAG_AOUT)

#define CR0_PE   (1 << 0)
#define CR0_WP   (1 << 16)
#define CR0_PG   (1 << 31)
#define CR4_PAE  (1 << 5)
#define MSR_EFER 0xC0000080
#define EFER_LME (1 << 8)
#define EFER_NXE (1 << 11)

#define PTE_P    0x001
#define PTE_W    0x002
#define PTE_PS   0x080

/* ------------------------------------------------------------------ */
    .section .boot.header, "a"
    .balign 4
multiboot_header:
    .long MB_MAGIC
    .long MB_FLAGS
    .long -(MB_MAGIC + MB_FLAGS)
    .long multiboot_header          /* header_addr   (physical) */
    .long __load_start              /* load_addr     */
    .long __load_end_phys           /* load_end_addr */
    .long __bss_end_phys            /* bss_end_addr  */
    .long _start                    /* entry_addr    */

/* ------------------------------------------------------------------ */
    .section .boot.text, "ax"
    .code32
    .global _start
_start:
    cli
    cld
    movl    $boot_stack32_top, %esp

    /* Keep the Multiboot arguments in registers that survive until C. */
    movl    %eax, %edi
    movl    %ebx, %esi

    cmpl    $0x2BADB002, %edi
    jne     .Lnot_multiboot

    /* Is CPUID available?  (EFLAGS.ID can be toggled.) */
    pushfl
    popl    %eax
    movl    %eax, %ecx
    xorl    $(1 << 21), %eax
    pushl   %eax
    popfl
    pushfl
    popl    %eax
    pushl   %ecx
    popfl
    cmpl    %eax, %ecx
    je      .Lno_long_mode

    /* Extended leaf 0x80000001 present, with the LM bit set? */
    movl    $0x80000000, %eax
    cpuid
    cmpl    $0x80000001, %eax
    jb      .Lno_long_mode
    movl    $0x80000001, %eax
    cpuid
    testl   $(1 << 29), %edx
    jz      .Lno_long_mode
    movl    %edx, %ebp              /* bit 20 = NX, checked below */

    /*
     * Boot page tables: one page directory of 2 MiB pages covering the
     * first 1 GiB, reachable from PML4[0] (identity), PML4[256] (direct
     * map) and PML4[511] -> PDPT[510] (the -2 GiB kernel window).
     */
    movl    $(PTE_P | PTE_W | PTE_PS), %eax
    xorl    %ecx, %ecx
1:  movl    %eax, boot_pd(, %ecx, 8)
    movl    $0, boot_pd + 4(, %ecx, 8)
    addl    $0x200000, %eax
    incl    %ecx
    cmpl    $512, %ecx
    jne     1b

    movl    $(boot_pd + PTE_P + PTE_W), boot_pdpt_low
    movl    $(boot_pd + PTE_P + PTE_W), boot_pdpt_high + 510 * 8
    movl    $(boot_pdpt_low + PTE_P + PTE_W), boot_pml4
    movl    $(boot_pdpt_low + PTE_P + PTE_W), boot_pml4 + 256 * 8
    movl    $(boot_pdpt_high + PTE_P + PTE_W), boot_pml4 + 511 * 8

    movl    %cr4, %eax
    orl     $CR4_PAE, %eax
    movl    %eax, %cr4

    movl    $boot_pml4, %eax
    movl    %eax, %cr3

    movl    $MSR_EFER, %ecx
    rdmsr
    orl     $EFER_LME, %eax
    testl   $(1 << 20), %ebp
    jz      2f
    orl     $EFER_NXE, %eax
2:  wrmsr

    movl    %cr0, %eax
    orl     $(CR0_PG | CR0_WP | CR0_PE), %eax
    movl    %eax, %cr0

    lgdt    boot_gdtr
    ljmp    $0x08, $long_mode_entry

/* Print the NUL-terminated string at %esi on the VGA screen and stop. */
.Lnot_multiboot:
    movl    $msg_not_multiboot, %esi
    jmp     .Lfatal
.Lno_long_mode:
    movl    $msg_no_long_mode, %esi
.Lfatal:
    movl    $0xB8000, %edi
    movb    $0x4F, %ah              /* white on red */
3:  lodsb
    testb   %al, %al
    jz      4f
    stosw
    jmp     3b
4:  cli
    hlt
    jmp     4b

    .code64
long_mode_entry:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    xorl    %eax, %eax
    movw    %ax, %fs
    movw    %ax, %gs
    movabsq $higher_half_entry, %rax
    jmp     *%rax

/* ------------------------------------------------------------------ */
    .section .boot.data, "aw"
    .balign 4096
boot_pml4:      .fill 512, 8, 0
boot_pdpt_low:  .fill 512, 8, 0
boot_pdpt_high: .fill 512, 8, 0
boot_pd:        .fill 512, 8, 0
boot_stack32:   .fill 1024, 1, 0
boot_stack32_top:

    .balign 8
boot_gdt:
    .quad 0                         /* null */
    .quad 0x00AF9A000000FFFF        /* 0x08: 64-bit code, ring 0 */
    .quad 0x00CF92000000FFFF        /* 0x10: data, ring 0 */
boot_gdt_end:
boot_gdtr:
    .word boot_gdt_end - boot_gdt - 1
    .long boot_gdt

msg_not_multiboot:
    .asciz "Ditto: not started by a Multiboot loader."
msg_no_long_mode:
    .asciz "Ditto needs a 64-bit (x86-64) CPU."

/* ------------------------------------------------------------------ */
    .section .text
higher_half_entry:
    movabsq $boot_stack_top, %rsp
    xorl    %ebp, %ebp
    movl    %edi, %edi              /* upper halves are undefined after */
    movl    %esi, %esi              /* the switch to long mode          */
    call    kmain
1:  cli
    hlt
    jmp     1b

    .section .bss
    .balign 16
    .global boot_stack, boot_stack_top
boot_stack:
    .skip KERNEL_BOOT_STACK_SIZE
boot_stack_top:
