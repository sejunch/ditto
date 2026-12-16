/* Structured exceptions: the structures Windows code sees (CONTEXT,
 * EXCEPTION_RECORD, DISPATCHER_CONTEXT), shared by seh.c (dispatching
 * and unwinding) and cxx.c (C++ exceptions, vcruntime140).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_SEH_H
#define W64_SEH_H

#include <stddef.h>
#include <stdint.h>

#include "w64.h"
#include "pe.h"

struct m128 {
    uint64_t lo, hi;
};

struct context {
    uint64_t p1home, p2home, p3home, p4home, p5home, p6home;
    DWORD context_flags;
    DWORD mxcsr;
    WORD seg_cs, seg_ds, seg_es, seg_fs, seg_gs, seg_ss;
    DWORD eflags;
    uint64_t dr0, dr1, dr2, dr3, dr6, dr7;
    uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip;
    uint8_t fltsave[512];       /* the fxsave area; xmm0 is at 160 */
    struct m128 vector_register[26];
    uint64_t vector_control, debug_control;
    uint64_t last_branch_to_rip, last_branch_from_rip, last_exception_to_rip, last_exception_from_rip;
} __attribute__((aligned(16)));

_Static_assert(sizeof(struct context) == 0x4d0, "CONTEXT is 1232 bytes");
_Static_assert(offsetof(struct context, rip) == 0xf8, "CONTEXT.Rip");
_Static_assert(offsetof(struct context, fltsave) == 0x100, "CONTEXT.FltSave");

#define CTX_XMM(c, n) ((struct m128 *)((c)->fltsave + 160 + 16 * (n)))
#define CONTEXT_FULL_FLAGS 0x10000f

struct exception_record {
    DWORD code;
    DWORD flags;
    struct exception_record *record;
    void *address;
    DWORD nparams;
    DWORD pad;
    ULONG_PTR info[15];
};

struct exception_pointers {
    struct exception_record *rec;
    struct context *ctx;
};

struct dispatcher_context {
    uint64_t control_pc;
    uint64_t image_base;
    const struct pe_runtime_function *function_entry;
    uint64_t establisher_frame;
    uint64_t target_ip;
    struct context *context_record;
    void *language_handler;
    void *handler_data;
    void *history_table;
    DWORD scope_index;
    DWORD fill0;
};

struct nonvolatile_ptrs {
    struct m128 *xmm[16];
    uint64_t *gpr[16];
};

typedef int (WINAPI *exception_routine)(struct exception_record *, void *frame, struct context *,
                                        struct dispatcher_context *);
typedef LONG (WINAPI *veh_fn)(struct exception_pointers *);

#define EH_NONCONTINUABLE 1
#define EH_UNWINDING 2
#define EH_EXIT_UNWIND 4
#define EH_STACK_INVALID 8
#define EH_NESTED_CALL 0x10
#define EH_TARGET_UNWIND 0x20
#define EH_COLLIDED_UNWIND 0x40

#define UNW_FLAG_NHANDLER 0
#define UNW_FLAG_EHANDLER 1
#define UNW_FLAG_UHANDLER 2
#define UNW_FLAG_CHAININFO 4

enum { ExceptionContinueExecution, ExceptionContinueSearch, ExceptionNestedException, ExceptionCollidedUnwind };

#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)

#define STATUS_UNWIND 0xC0000027u
#define STATUS_NONCONTINUABLE_EXCEPTION 0xC0000025u
#define STATUS_INVALID_DISPOSITION 0xC0000026u
#define STATUS_LONGJUMP 0x80000026u
#define STATUS_UNWIND_CONSOLIDATE 0x80000029u
#define STATUS_INTEGER_OVERFLOW 0xC0000095u
#define STATUS_PRIVILEGED_INSTRUCTION 0xC0000096u
#define STATUS_SINGLE_STEP 0x80000004u
#define STATUS_CPP_EXCEPTION 0xE06D7363u

WINAPI void k32_RtlCaptureContext(struct context *c);
void w64_restore_regs(struct context *c) __attribute__((noreturn));
void *w64_call_consolidate(struct context *c, void *cb, struct exception_record *rec);
void w64_console_restore(void);

/* give an exception to the handlers, as RaiseException does; returns
 * only if a handler continues execution */
void w64_dispatch(struct exception_record *rec, struct context *c);
WINAPI void nt_RtlUnwindEx(uint64_t frame, uint64_t target_ip, struct exception_record *rec, uint64_t retval,
                           struct context *c, void *history);
WINAPI const struct pe_runtime_function *nt_RtlLookupFunctionEntry(uint64_t pc, uint64_t *base, void *history);
WINAPI void *nt_RtlPcToFileHeader(void *pc, void **base);

/* Entry points Windows code calls that need the caller's registers:
 * capture them into a CONTEXT on the stack, as if the call had returned,
 * then call the C function with that and a pointer to the arguments
 * (the four register arguments, spilled to their home slots, then the
 * ones on the stack). */
#define CAPTURE_STUB(name, cfunc)                                                                                  \
    __asm__(".text\n"                                                                                              \
            ".globl " #name "\n" #name ":\n"                                                                       \
            "    sub $0x4d8,%rsp\n"                                                                                \
            "    mov %rcx,0x4e0(%rsp)\n"                                                                           \
            "    mov %rdx,0x4e8(%rsp)\n"                                                                           \
            "    mov %r8,0x4f0(%rsp)\n"                                                                            \
            "    mov %r9,0x4f8(%rsp)\n"                                                                            \
            "    mov %rsp,%rcx\n"                                                                                  \
            "    call k32_RtlCaptureContext\n"                                                                     \
            "    mov 0x4e0(%rsp),%rax\n"                                                                           \
            "    mov %rax,0x80(%rsp)\n"                                                                            \
            "    lea 0x4e0(%rsp),%rax\n"                                                                           \
            "    mov %rax,0x98(%rsp)\n"                                                                            \
            "    mov 0x4d8(%rsp),%rax\n"                                                                           \
            "    mov %rax,0xf8(%rsp)\n"                                                                            \
            "    mov %rsp,%rdi\n"                                                                                  \
            "    lea 0x4e0(%rsp),%rsi\n"                                                                           \
            "    call " #cfunc "\n"                                                                                \
            /* rsi, rdi and xmm6-15 belong to the Windows caller, and the C                                        \
             * function (System V) may have used them: put them back */                                             \
            "    mov 0xa8(%rsp),%rsi\n"                                                                            \
            "    mov 0xb0(%rsp),%rdi\n"                                                                            \
            "    movdqu 0x200(%rsp),%xmm6\n"                                                                     \
            "    movdqu 0x210(%rsp),%xmm7\n"                                                                     \
            "    movdqu 0x220(%rsp),%xmm8\n"                                                                     \
            "    movdqu 0x230(%rsp),%xmm9\n"                                                                     \
            "    movdqu 0x240(%rsp),%xmm10\n"                                                                    \
            "    movdqu 0x250(%rsp),%xmm11\n"                                                                    \
            "    movdqu 0x260(%rsp),%xmm12\n"                                                                    \
            "    movdqu 0x270(%rsp),%xmm13\n"                                                                    \
            "    movdqu 0x280(%rsp),%xmm14\n"                                                                    \
            "    movdqu 0x290(%rsp),%xmm15\n"                                                                    \
            "    add $0x4d8,%rsp\n"                                                                                \
            "    ret\n")

#endif
