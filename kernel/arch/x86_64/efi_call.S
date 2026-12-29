/*
 * efi_call.S: one call into the firmware's runtime services, on the
 * firmware's own page table and a stack of its own, in a way a fault can
 * be recovered from (kernel/core/efi.c).
 *
 *   uint64_t efi_call_stub(uint64_t fn, const uint64_t args[5],
 *                          void *stack_top, uint64_t root, struct efi_jmp *jb)
 *
 * The kernel's callee-saved registers, its stack pointer and CR3 go into
 * jb first.  A CPU exception inside the call (efi_fault in efi.c) does
 * not come back to the firmware: it puts the kernel's CR3 back and
 * returns from the exception to efi_call_recover with jb in %r15 and the
 * status (EFI_ABORTED) in %rax, which unwinds exactly as a normal return
 * does.  Layout of struct efi_jmp: rbx rbp r12 r13 r14 r15 rsp cr3.
 *
 * The firmware is called with the Microsoft x64 convention: four
 * arguments in rcx, rdx, r8, r9, the fifth on the stack above 32 bytes of
 * home space, the stack 16-byte aligned at the call.
 *
 * SPDX-License-Identifier: MIT
 */

    .section .text
    .balign 16
    .global efi_call_stub
efi_call_stub:
    movq    %rbx, 0(%r8)
    movq    %rbp, 8(%r8)
    movq    %r12, 16(%r8)
    movq    %r13, 24(%r8)
    movq    %r14, 32(%r8)
    movq    %r15, 40(%r8)
    movq    %rsp, 48(%r8)           /* at the return address */
    movq    %cr3, %rax
    movq    %rax, 56(%r8)

    movq    %r8, %r15               /* jb (callee-saved in both conventions) */
    movq    %rdi, %r12              /* fn */
    movq    %rsi, %r13              /* args */
    andq    $-16, %rdx
    movq    %rdx, %rsp              /* the firmware's stack */
    movq    %rcx, %cr3              /* the firmware's page table */
    subq    $48, %rsp               /* home space, the fifth argument, alignment */
    movq    32(%r13), %rax
    movq    %rax, 32(%rsp)
    movq    0(%r13), %rcx
    movq    8(%r13), %rdx
    movq    16(%r13), %r8
    movq    24(%r13), %r9
    xorl    %ebp, %ebp              /* backtraces stop here */
    call    *%r12
    movq    56(%r15), %rcx
    movq    %rcx, %cr3              /* the kernel's page table again */

    .global efi_call_recover
efi_call_recover:
    cld
    movq    48(%r15), %rsp
    movq    0(%r15), %rbx
    movq    8(%r15), %rbp
    movq    16(%r15), %r12
    movq    24(%r15), %r13
    movq    32(%r15), %r14
    movq    40(%r15), %r15
    ret
