/*
 * syscall.S: the SYSCALL entry point and the first jump to user mode.
 *
 * SYSCALL leaves the user RIP in RCX and RFLAGS in R11, masks RFLAGS with
 * SFMASK (interrupts, trap flag, direction, alignment check off) and loads
 * the kernel CS, but keeps the user stack.  We swap GS, park the user RSP
 * in the per-CPU area, switch to this task's kernel stack and build the
 * same struct trap_frame an interrupt would, so signals, fork and the
 * debugger see one format.  The return path is trap_return (iretq): a
 * little slower than SYSRET, but it has none of SYSRET's traps
 * (non-canonical RIP, the SS quirk) and restores every register exactly,
 * which record/replay relies on.
 *
 * Frame markers: error = -1 says "entered by syscall"; vector holds the
 * original RAX (the system-call number) for restarts.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/percpu.h>

    .section .text
    .global syscall_entry
    .balign 16
syscall_entry:
    swapgs
    movq    %rsp, %gs:CPU_OFF_USER_RSP
    movq    %gs:CPU_OFF_KERNEL_RSP, %rsp
    pushq   $SEL_UDATA              /* ss */
    pushq   %gs:CPU_OFF_USER_RSP    /* rsp */
    pushq   %r11                    /* rflags */
    pushq   $SEL_UCODE              /* cs */
    pushq   %rcx                    /* rip */
    pushq   $-1                     /* error: syscall marker */
    pushq   %rax                    /* vector: orig_rax */
    cld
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
    xorl    %ebp, %ebp
    call    syscall_dispatch
    jmp     trap_return

/* enter_user(frame): drop everything on this kernel stack and return to
 * user mode through the frame (first exec of a task, fork children). */
    .global enter_user
enter_user:
    movq    %rdi, %rsp
    jmp     trap_return
