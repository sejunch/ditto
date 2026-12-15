/*
 * switch.S: kernel context switch.
 *
 * void context_switch(uint64_t *save_rsp, uint64_t load_rsp)
 *
 * Saves the callee-saved registers on the current stack, stores the stack
 * pointer, loads the next task's and pops its registers.  Everything else
 * (FPU state, FS base, the TSS stack, CR3) is switched in C.
 *
 * A new task's stack is built by task_prepare_stack() so that the first
 * switch "returns" into task_trampoline with rbx = entry, r12 = argument.
 *
 * SPDX-License-Identifier: MIT
 */
    .text
    .globl context_switch
    .type context_switch, @function
context_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
    .size context_switch, . - context_switch

    .globl task_trampoline
    .type task_trampoline, @function
task_trampoline:
    call sched_finish_switch_from_new   /* drop the run queue lock, enable IRQs */
    movq %r12, %rdi
    call *%rbx
    xorl %edi, %edi
    call task_exit
    ud2
    .size task_trampoline, . - task_trampoline
