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
