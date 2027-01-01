/*
 * uaccess.S: user memory access with fault recovery.
 *
 * Each instruction that may fault on a user address has an entry in the
 * __ex_table section: (faulting address, recovery address).  The page
 * fault handler looks the faulting RIP up there and resumes at the
 * recovery code, which returns how much was left undone.
 *
 * STAC/CLAC are only executed when SMAP is enabled; smap_enabled is set
 * by cpu_init_bsp.
 *
 * SPDX-License-Identifier: MIT
 */
    .macro USER_BEGIN
    cmpb $0, smap_enabled(%rip)
    je 98f
    stac
98:
    .endm
    .macro USER_END
    cmpb $0, smap_enabled(%rip)
    je 99f
    clac
99:
    .endm

    .macro EXTABLE from, to
    .pushsection __ex_table, "a"
    .balign 8
    .quad \from, \to
    .popsection
    .endm

    .text
/* size_t __copy_user(void *dst, const void *src, size_t n) */
    .globl __copy_user
    .type __copy_user, @function
__copy_user:
    USER_BEGIN
    movq %rdx, %rcx
1:  rep movsb
    USER_END
    xorl %eax, %eax
    ret
2:  USER_END
    movq %rcx, %rax
    ret
    EXTABLE 1b, 2b
    .size __copy_user, . - __copy_user

/* size_t __clear_user(void *dst, size_t n) */
    .globl __clear_user
    .type __clear_user, @function
__clear_user:
    USER_BEGIN
    movq %rsi, %rcx
    xorl %eax, %eax
1:  rep stosb
    USER_END
    xorl %eax, %eax
    ret
2:  USER_END
    movq %rcx, %rax
    ret
    EXTABLE 1b, 2b
    .size __clear_user, . - __clear_user

/* long __strncpy_from_user(char *dst, const char *src, size_t n) */
    .globl __strncpy_from_user
    .type __strncpy_from_user, @function
__strncpy_from_user:
    USER_BEGIN
    xorl %eax, %eax
3:  cmpq %rdx, %rax
    je 5f
1:  movb (%rsi,%rax), %cl
    movb %cl, (%rdi,%rax)
    testb %cl, %cl
    je 5f
    incq %rax
    jmp 3b
5:  USER_END
    ret
2:  USER_END
    movq $-1, %rax
    ret
    EXTABLE 1b, 2b
    .size __strncpy_from_user, . - __strncpy_from_user

/* int rdmsr_safe(uint32_t msr, uint64_t *val): 0, or -1 when the CPU
 * does not have the MSR (the #GP lands on the fixup, as a user fault does). */
    .globl rdmsr_safe
    .type rdmsr_safe, @function
rdmsr_safe:
    movl %edi, %ecx
1:  rdmsr
    shlq $32, %rdx
    movl %eax, %eax
    orq %rdx, %rax
    movq %rax, (%rsi)
    xorl %eax, %eax
    ret
2:  movl $-1, %eax
    ret
    EXTABLE 1b, 2b
    .size rdmsr_safe, . - rdmsr_safe

/* int wrmsr_safe(uint32_t msr, uint64_t val): 0, or -1 on #GP. */
    .globl wrmsr_safe
    .type wrmsr_safe, @function
wrmsr_safe:
    movl %edi, %ecx
    movl %esi, %eax
    movq %rsi, %rdx
    shrq $32, %rdx
1:  wrmsr
    xorl %eax, %eax
    ret
2:  movl $-1, %eax
    ret
    EXTABLE 1b, 2b
    .size wrmsr_safe, . - wrmsr_safe
