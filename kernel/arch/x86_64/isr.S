/*
 * isr.S: interrupt and exception entry points.
 *
 * Every vector gets a tiny stub that makes the stack look the same
 * (an error code, real or fake, then the vector number) and jumps to
 * `isr_common`, which saves the general registers as a struct trap_frame,
 * switches GS if we came from user mode, and calls trap_dispatch().
 *
 * SPDX-License-Identifier: MIT
 */

/* Vectors where the CPU pushes an error code. */
#define HAS_ERROR(v) ((v) == 8 || ((v) >= 10 && (v) <= 14) || (v) == 17 || (v) == 21 || (v) == 29 || (v) == 30)

    .section .text

.macro ISR vec
    .balign 16
isr_\vec:
    .if HAS_ERROR(\vec)
    .else
    pushq   $0
    .endif
    pushq   $\vec
    jmp     isr_common
.endm

.altmacro
.set i, 0
.rept 256
    ISR %i
    .set i, i + 1
.endr

    .balign 16
    .global isr_common
isr_common:
    /* The frame is: vector, error, rip, cs, rflags, rsp, ss.
     * If we came from user mode (CS & 3), switch to the kernel GS. */
    testb   $3, 24(%rsp)
    jz      1f
    swapgs
1:  cld
    pushq   %rax
    pushq   %rbx
    pushq   %rcx
    pushq   %rdx
    pushq   %rsi
    pushq   %rdi
    pushq   %rbp
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    pushq   %r12
    pushq   %r13
    pushq   %r14
    pushq   %r15

    movq    %rsp, %rdi
    xorl    %ebp, %ebp          /* end of the backtrace chain */
    call    trap_dispatch

    .global trap_return
trap_return:
    /* On the way to user mode this CPU gives up the kernel lock (smp.c).
     * The frame's CS is 18 words up; caller-saved registers are about to
     * be reloaded from the frame anyway. */
    testb   $3, 18*8(%rsp)
    jz      1f
    cli
    call    bkl_leave_user
1:
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rbp
    popq    %rdi
    popq    %rsi
    popq    %rdx
    popq    %rcx
    popq    %rbx
    popq    %rax
    addq    $16, %rsp           /* vector, error */
    testb   $3, 8(%rsp)         /* CS of the frame we return to */
    jz      2f
    swapgs
2:  iretq

/* Table of stub addresses, used by idt_init(). */
    .section .rodata
    .balign 8
    .global isr_table
isr_table:
.macro ISR_ADDR vec
    .quad isr_\vec
.endm
.set i, 0
.rept 256
    ISR_ADDR %i
    .set i, i + 1
.endr
