/*
 * seh.c: Windows exceptions (structured exception handling) on x64.
 *
 * A Windows program finds its exception handlers by walking its own
 * stack with the unwind information the compiler put in .pdata and
 * .xdata.  This file does what ntdll does: RtlVirtualUnwind reads that
 * information; the dispatcher calls vectored handlers, then each frame's
 * handler; RtlUnwindEx calls the frames' termination handlers on the way
 * to a catch; RtlRestoreContext lands there.
 *
 * Hardware faults (SIGSEGV, SIGILL, SIGFPE, SIGTRAP) become exceptions:
 * the signal handler copies the registers into a CONTEXT and makes the
 * thread continue in the dispatcher, on its own stack below the fault,
 * as Windows' KiUserExceptionDispatcher does.
 *
 * winrun's own code has no unwind information.  When a walk reaches it,
 * the walk continues from the context that code was dispatching for (or
 * calling back from), which plays the part of the machine frame Windows
 * has at the same place.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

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

/* ---- registers, in and out of CONTEXT ---- */

__asm__(
    ".text\n"
    ".globl k32_RtlCaptureContext\n"
    "k32_RtlCaptureContext:\n"
    "    mov %rax,0x78(%rcx)\n"
    "    mov %rcx,0x80(%rcx)\n"
    "    mov %rdx,0x88(%rcx)\n"
    "    mov %rbx,0x90(%rcx)\n"
    "    mov %rbp,0xa0(%rcx)\n"
    "    mov %rsi,0xa8(%rcx)\n"
    "    mov %rdi,0xb0(%rcx)\n"
    "    mov %r8,0xb8(%rcx)\n"
    "    mov %r9,0xc0(%rcx)\n"
    "    mov %r10,0xc8(%rcx)\n"
    "    mov %r11,0xd0(%rcx)\n"
    "    mov %r12,0xd8(%rcx)\n"
    "    mov %r13,0xe0(%rcx)\n"
    "    mov %r14,0xe8(%rcx)\n"
    "    mov %r15,0xf0(%rcx)\n"
    "    lea 8(%rsp),%rax\n"
    "    mov %rax,0x98(%rcx)\n"
    "    mov (%rsp),%rax\n"
    "    mov %rax,0xf8(%rcx)\n"
    "    fxsave 0x100(%rcx)\n"
    "    stmxcsr 0x34(%rcx)\n"
    "    movw %cs,0x38(%rcx)\n"
    "    movw %ds,0x3a(%rcx)\n"
    "    movw %es,0x3c(%rcx)\n"
    "    movw %fs,0x3e(%rcx)\n"
    "    movw %gs,0x40(%rcx)\n"
    "    movw %ss,0x42(%rcx)\n"
    "    movl $0x10000f,0x30(%rcx)\n"
    "    pushfq\n"
    "    pop %rax\n"
    "    mov %eax,0x44(%rcx)\n"
    "    mov 0x78(%rcx),%rax\n"
    "    ret\n"

    /* w64_restore_regs(ctx in rdi): load every register and jump */
    ".globl w64_restore_regs\n"
    "w64_restore_regs:\n"
    "    fxrstor 0x100(%rdi)\n"
    "    ldmxcsr 0x34(%rdi)\n"
    "    mov 0x98(%rdi),%rax\n"
    "    sub $16,%rax\n"
    "    mov 0xf8(%rdi),%rdx\n"
    "    mov %rdx,8(%rax)\n"
    "    mov 0x78(%rdi),%rdx\n"
    "    mov %rdx,(%rax)\n"
    "    mov 0x44(%rdi),%edx\n"
    "    and $0xcd5,%edx\n"         /* the arithmetic flags and DF */
    "    or $0x202,%edx\n"
    "    push %rdx\n"
    "    popfq\n"
    "    mov 0x80(%rdi),%rcx\n"
    "    mov 0x88(%rdi),%rdx\n"
    "    mov 0x90(%rdi),%rbx\n"
    "    mov 0xa0(%rdi),%rbp\n"
    "    mov 0xa8(%rdi),%rsi\n"
    "    mov 0xb8(%rdi),%r8\n"
    "    mov 0xc0(%rdi),%r9\n"
    "    mov 0xc8(%rdi),%r10\n"
    "    mov 0xd0(%rdi),%r11\n"
    "    mov 0xd8(%rdi),%r12\n"
    "    mov 0xe0(%rdi),%r13\n"
    "    mov 0xe8(%rdi),%r14\n"
    "    mov 0xf0(%rdi),%r15\n"
    "    mov %rax,%rsp\n"
    "    mov 0xb0(%rdi),%rdi\n"
    "    pop %rax\n"
    "    ret\n"

    /* w64_call_consolidate(ctx rdi, callback rsi, rec rdx): call the
     * callback (ms_abi) with the context's nonvolatile registers loaded */
    ".globl w64_call_consolidate\n"
    "w64_call_consolidate:\n"
    "    push %rbp\n"
    "    push %rbx\n"
    "    push %r12\n"
    "    push %r13\n"
    "    push %r14\n"
    "    push %r15\n"
    "    sub $0x28,%rsp\n"
    "    mov %rsi,%rax\n"
    "    mov %rdx,%rcx\n"
    "    mov 0x90(%rdi),%rbx\n"
    "    mov 0xa0(%rdi),%rbp\n"
    "    mov 0xd8(%rdi),%r12\n"
    "    mov 0xe0(%rdi),%r13\n"
    "    mov 0xe8(%rdi),%r14\n"
    "    mov 0xf0(%rdi),%r15\n"
    "    movdqa 0x200(%rdi),%xmm6\n"
    "    movdqa 0x210(%rdi),%xmm7\n"
    "    movdqa 0x220(%rdi),%xmm8\n"
    "    movdqa 0x230(%rdi),%xmm9\n"
    "    movdqa 0x240(%rdi),%xmm10\n"
    "    movdqa 0x250(%rdi),%xmm11\n"
    "    movdqa 0x260(%rdi),%xmm12\n"
    "    movdqa 0x270(%rdi),%xmm13\n"
    "    movdqa 0x280(%rdi),%xmm14\n"
    "    movdqa 0x290(%rdi),%xmm15\n"
    "    mov 0xa8(%rdi),%rsi\n"
    "    mov 0xb0(%rdi),%rdi\n"
    "    call *%rax\n"
    "    add $0x28,%rsp\n"
    "    pop %r15\n"
    "    pop %r14\n"
    "    pop %r13\n"
    "    pop %r12\n"
    "    pop %rbx\n"
    "    pop %rbp\n"
    "    ret\n");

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

/* ---- the program's function table ---- */

static int in_image(uint64_t pc)
{
    return pc >= (uint64_t)w64_image.base && pc < (uint64_t)w64_image.base + w64_image.size;
}

static const struct pe_runtime_function *lookup(uint64_t pc, uint64_t *base)
{
    if (!in_image(pc)) return NULL;
    *base = (uint64_t)w64_image.base;
    const struct pe_runtime_function *t = w64_image.pdata;
    uint32_t rva = pc - *base;
    long lo = 0, hi = (long)w64_image.pdata_count - 1;
    while (lo <= hi) {
        long mid = (lo + hi) / 2;
        if (rva < t[mid].begin) hi = mid - 1;
        else if (rva >= t[mid].end) lo = mid + 1;
        else return &t[mid];
    }
    return NULL;
}

WINAPI const struct pe_runtime_function *nt_RtlLookupFunctionEntry(uint64_t pc, uint64_t *base, void *history)
{
    *base = 0;
    const struct pe_runtime_function *f = lookup(pc, base);
    if (!f) *base = in_image(pc) ? (uint64_t)w64_image.base : 0;
    return f;
}

WINAPI void *nt_RtlPcToFileHeader(void *pc, void **base)
{
    *base = in_image((uint64_t)pc) ? w64_image.base : NULL;
    return *base;
}

/* ---- RtlVirtualUnwind ---- */

struct unwind_info {
    uint8_t version_flags;      /* version:3, flags:5 */
    uint8_t prolog;
    uint8_t count;
    uint8_t frame;              /* register:4, offset:4 */
    uint16_t codes[];
};

enum {
    UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG, UWOP_SAVE_NONVOL,
    UWOP_SAVE_NONVOL_FAR, UWOP_EPILOG, UWOP_SPARE_CODE, UWOP_SAVE_XMM128, UWOP_SAVE_XMM128_FAR,
    UWOP_PUSH_MACHFRAME
};

#define UC_OFFSET(c) ((c) & 0xff)
#define UC_OP(c) (((c) >> 8) & 0xf)
#define UC_INFO(c) ((c) >> 12)

static int opcode_slots(uint16_t c)
{
    switch (UC_OP(c)) {
    case UWOP_ALLOC_LARGE: return UC_INFO(c) ? 3 : 2;
    case UWOP_SAVE_NONVOL:
    case UWOP_SAVE_XMM128:
    case UWOP_EPILOG: return 2;
    case UWOP_SAVE_NONVOL_FAR:
    case UWOP_SAVE_XMM128_FAR:
    case UWOP_SPARE_CODE: return 3;
    default: return 1;
    }
}

static uint32_t u32at(const uint16_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint64_t *gpr(struct context *c, int r)
{
    return &c->rax + r;
}

static void set_gpr(struct context *c, struct nonvolatile_ptrs *p, int r, uint64_t *from)
{
    *gpr(c, r) = *from;
    if (p) p->gpr[r] = from;
}

static void set_xmm(struct context *c, struct nonvolatile_ptrs *p, int r, struct m128 *from)
{
    memcpy(CTX_XMM(c, r), from, 16);
    if (p) p->xmm[r] = from;
}

static int is_inside_epilog(const uint8_t *pc, uint64_t base, const struct pe_runtime_function *f)
{
    if ((pc[0] & 0xf8) == 0x48) {
        switch (pc[1]) {
        case 0x81:      /* add $nnnn,%rsp */
            if (pc[0] == 0x48 && pc[2] == 0xc4) {
                pc += 7;
                break;
            }
            return 0;
        case 0x83:      /* add $n,%rsp */
            if (pc[0] == 0x48 && pc[2] == 0xc4) {
                pc += 4;
                break;
            }
            return 0;
        case 0x8d:      /* lea n(reg),%rsp */
            if (pc[0] & 0x06) return 0;
            if (((pc[2] >> 3) & 7) != 4) return 0;
            if ((pc[2] & 7) == 4) return 0;
            if ((pc[2] >> 6) == 1) {
                pc += 4;
                break;
            }
            if ((pc[2] >> 6) == 2) {
                pc += 7;
                break;
            }
            return 0;
        }
    }
    for (;;) {
        if ((*pc & 0xf0) == 0x40) pc++;
        switch (*pc) {
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
            pc++;
            continue;
        case 0xc2:
        case 0xc3:
            return 1;
        case 0xe9:
            pc += 5 + *(int32_t *)(pc + 1);
            if ((uint64_t)pc - base >= f->begin && (uint64_t)pc - base < f->end) continue;
            return 0;
        case 0xeb:
            pc += 2 + (int8_t)pc[1];
            if ((uint64_t)pc - base >= f->begin && (uint64_t)pc - base < f->end) continue;
            return 0;
        case 0xf3:
            return pc[1] == 0xc3;
        }
        return 0;
    }
}

static void interpret_epilog(const uint8_t *pc, struct context *c, struct nonvolatile_ptrs *p)
{
    for (;;) {
        uint8_t rex = 0;
        if ((*pc & 0xf0) == 0x40) rex = *pc++ & 0x0f;
        switch (*pc) {
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
            set_gpr(c, p, *pc - 0x58 + (rex & 1) * 8, (uint64_t *)c->rsp);
            c->rsp += 8;
            pc++;
            continue;
        case 0x81:
            c->rsp += *(int32_t *)(pc + 2);
            pc += 6;
            continue;
        case 0x83:
            c->rsp += (int8_t)pc[2];
            pc += 3;
            continue;
        case 0x8d:
            if ((pc[1] >> 6) == 1) {
                c->rsp = *gpr(c, (pc[1] & 7) + (rex & 1) * 8) + (int8_t)pc[2];
                pc += 3;
            } else {
                c->rsp = *gpr(c, (pc[1] & 7) + (rex & 1) * 8) + *(int32_t *)(pc + 2);
                pc += 6;
            }
            continue;
        case 0xc2:
            c->rip = *(uint64_t *)c->rsp;
            c->rsp += 8 + *(uint16_t *)(pc + 1);
            return;
        case 0xc3:
        case 0xf3:
            c->rip = *(uint64_t *)c->rsp;
            c->rsp += 8;
            return;
        case 0xe9:
            pc += 5 + *(int32_t *)(pc + 1);
            continue;
        case 0xeb:
            pc += 2 + (int8_t)pc[1];
            continue;
        }
        return;
    }
}

WINAPI void *nt_RtlVirtualUnwind(ULONG type, uint64_t base, uint64_t pc, const struct pe_runtime_function *f,
                                 struct context *c, void **data, uint64_t *frame_ret,
                                 struct nonvolatile_ptrs *ptrs)
{
    struct unwind_info *info = NULL;
    uint64_t frame = c->rsp, prolog_offset = 0;
    int mach_frame = 0;
    *frame_ret = frame;
    for (;;) {
        info = (struct unwind_info *)(base + f->unwind_info);
        uint8_t ver = info->version_flags & 7;
        if (ver != 1 && ver != 2) return NULL;
        if (info->frame & 0xf) *frame_ret = frame = *gpr(c, info->frame & 0xf) - (info->frame >> 4) * 16;
        if (pc >= base + f->begin && pc < base + f->begin + info->prolog) {
            prolog_offset = pc - base - f->begin;
        } else {
            prolog_offset = ~0ull;
            if (is_inside_epilog((const uint8_t *)pc, base, f)) {
                interpret_epilog((const uint8_t *)pc, c, ptrs);
                *frame_ret = frame;
                return NULL;
            }
        }
        for (int i = 0; i < info->count; i += opcode_slots(info->codes[i])) {
            uint16_t code = info->codes[i];
            if (prolog_offset < UC_OFFSET(code)) continue;
            int r = UC_INFO(code);
            switch (UC_OP(code)) {
            case UWOP_PUSH_NONVOL:
                set_gpr(c, ptrs, r, (uint64_t *)c->rsp);
                c->rsp += 8;
                break;
            case UWOP_ALLOC_LARGE:
                if (r) c->rsp += u32at(&info->codes[i + 1]);
                else c->rsp += info->codes[i + 1] * 8;
                break;
            case UWOP_ALLOC_SMALL:
                c->rsp += r * 8 + 8;
                break;
            case UWOP_SET_FPREG:
                c->rsp = *gpr(c, info->frame & 0xf) - (info->frame >> 4) * 16;
                break;
            case UWOP_SAVE_NONVOL:
                set_gpr(c, ptrs, r, (uint64_t *)(frame + info->codes[i + 1] * 8));
                break;
            case UWOP_SAVE_NONVOL_FAR:
                set_gpr(c, ptrs, r, (uint64_t *)(frame + u32at(&info->codes[i + 1])));
                break;
            case UWOP_SAVE_XMM128:
                set_xmm(c, ptrs, r, (struct m128 *)(frame + info->codes[i + 1] * 16));
                break;
            case UWOP_SAVE_XMM128_FAR:
                set_xmm(c, ptrs, r, (struct m128 *)(frame + u32at(&info->codes[i + 1])));
                break;
            case UWOP_PUSH_MACHFRAME:
                if (r) c->rsp += 8;     /* an error code */
                c->rip = *(uint64_t *)c->rsp;
                c->rsp = *(uint64_t *)(c->rsp + 24);
                mach_frame = 1;
                break;
            case UWOP_EPILOG:
            default:
                break;
            }
        }
        if (!(info->version_flags >> 3 & UNW_FLAG_CHAININFO)) break;
        f = (const struct pe_runtime_function *)&info->codes[(info->count + 1) & ~1];
    }
    if (!mach_frame) {
        c->rip = *(uint64_t *)c->rsp;
        c->rsp += 8;
    }
    if (!(info->version_flags >> 3 & type)) return NULL;
    if (prolog_offset != ~0ull) return NULL;
    uint32_t *h = (uint32_t *)&info->codes[(info->count + 1) & ~1];
    if (data) *data = h + 1;
    return (void *)(base + *h);
}

/* ---- where winrun's own frames sit on the stack ---- */

/* A dispatcher (or a callback trampoline) that calls Windows code
 * registers the context it stands for.  A walk that reaches winrun's
 * code continues from the innermost such context above it. */
struct frame_rec {
    struct frame_rec *next;
    struct context *ctx;
};

static __thread struct frame_rec *frames;

static void push_rec(struct frame_rec *r, struct context *c)
{
    r->ctx = c;
    r->next = frames;
    frames = r;
}

static void pop_rec(struct frame_rec *r)
{
    struct frame_rec **pp = &frames;
    while (*pp && *pp != r) pp = &(*pp)->next;
    if (*pp) *pp = r->next;
}

/* forget the records of frames that a jump to rsp abandons */
static void drop_recs_below(uint64_t rsp)
{
    while (frames && (uint64_t)frames < rsp) frames = frames->next;
}

static struct context *rec_above(uint64_t rsp)
{
    struct frame_rec *best = NULL;
    for (struct frame_rec *r = frames; r; r = r->next)
        if ((uint64_t)r > rsp && (!best || r < best)) best = r;
    return best ? best->ctx : NULL;
}

/* One frame up.  Returns 0 at the top of what can be walked. */
static int virtual_unwind(ULONG type, struct dispatcher_context *d, struct context *c)
{
    d->image_base = 0;
    d->scope_index = 0;
    d->control_pc = c->rip;
    d->language_handler = NULL;
    d->handler_data = NULL;
    if (in_image(c->rip)) {
        d->function_entry = lookup(c->rip, &d->image_base);
        if (d->function_entry) {
            d->language_handler = nt_RtlVirtualUnwind(type, d->image_base, c->rip, d->function_entry, c,
                                                      &d->handler_data, &d->establisher_frame, NULL);
            return 1;
        }
        /* a leaf function: only the return address is on the stack */
        d->image_base = (uint64_t)w64_image.base;
        d->establisher_frame = c->rsp;
        c->rip = *(uint64_t *)c->rsp;
        c->rsp += 8;
        return 1;
    }
    struct context *up = rec_above(c->rsp);
    if (!up) return 0;
    d->function_entry = NULL;
    d->establisher_frame = c->rsp;
    DWORD flags = c->context_flags;
    *c = *up;
    c->context_flags = flags;
    return 1;
}

static int frame_ok(uint64_t frame)
{
    struct teb *t = w64_teb();
    return !(frame & 7) && frame >= (uint64_t)t->stack_limit && frame <= (uint64_t)t->stack_base;
}

/* ---- landing ---- */

struct jump_buffer {
    uint64_t frame, rbx, rsp, rbp, rsi, rdi, r12, r13, r14, r15, rip;
    uint32_t mxcsr;
    uint16_t fpcsr, spare;
    struct m128 xmm[10];
};

static _Noreturn void restore(struct context *c, struct exception_record *rec)
{
    if (rec && rec->code == STATUS_LONGJUMP && rec->nparams >= 1) {
        struct jump_buffer *j = (struct jump_buffer *)rec->info[0];
        c->rbx = j->rbx;
        c->rsp = j->rsp;
        c->rbp = j->rbp;
        c->rsi = j->rsi;
        c->rdi = j->rdi;
        c->r12 = j->r12;
        c->r13 = j->r13;
        c->r14 = j->r14;
        c->r15 = j->r15;
        c->rip = j->rip;
        c->mxcsr = j->mxcsr;
        *(uint16_t *)c->fltsave = j->fpcsr;
        for (int i = 0; i < 10; i++) *CTX_XMM(c, 6 + i) = j->xmm[i];
    } else if (rec && rec->code == STATUS_UNWIND_CONSOLIDATE && rec->nparams >= 1) {
        /* a C++ catch block: run it, then continue where it says */
        struct frame_rec r;
        push_rec(&r, c);
        c->rip = (uint64_t)w64_call_consolidate(c, (void *)rec->info[0], rec);
        pop_rec(&r);
    }
    drop_recs_below(c->rsp);
    *(uint32_t *)(c->fltsave + 24) = c->mxcsr;      /* fxrstor takes MXCSR from here */
    w64_restore_regs(c);
}

WINAPI void nt_RtlRestoreContext(struct context *c, struct exception_record *rec)
{
    restore(c, rec);
}

/* ---- unwinding ---- */

static _Noreturn void unwind_ex(uint64_t end_frame, uint64_t target_ip, struct exception_record *rec,
                                uint64_t retval, struct context *c, void *history);

static _Noreturn void report(struct exception_record *rec, struct context *c);

typedef int (WINAPI *unwind_handler)(struct exception_record *, void *, struct context *,
                                     struct dispatcher_context *);

static _Noreturn void unwind_ex(uint64_t end_frame, uint64_t target_ip, struct exception_record *rec,
                                uint64_t retval, struct context *c, void *history)
{
    struct exception_record local;
    struct context newc;
    struct dispatcher_context d;
    if (!rec) {
        memset(&local, 0, sizeof local);
        local.code = STATUS_UNWIND;
        local.address = (void *)c->rip;
        rec = &local;
    }
    rec->flags |= EH_UNWINDING | (end_frame ? 0 : EH_EXIT_UNWIND);
    newc = *c;
    memset(&d, 0, sizeof d);
    d.target_ip = target_ip;
    d.context_record = c;
    d.history_table = history;
    for (;;) {
        if (!virtual_unwind(UNW_FLAG_UHANDLER, &d, &newc)) {
            if (end_frame) {
                rec->flags |= EH_STACK_INVALID;
                report(rec, c);
            }
            break;
        }
        if (!frame_ok(d.establisher_frame)) {
            rec->flags |= EH_STACK_INVALID;
            break;
        }
        if (d.language_handler) {
            if (end_frame && d.establisher_frame > end_frame) {
                rec->code = 0xC0000029;     /* STATUS_INVALID_UNWIND_TARGET */
                report(rec, c);
            }
            if (d.establisher_frame == end_frame) rec->flags |= EH_TARGET_UNWIND;
            struct frame_rec fr;
            push_rec(&fr, c);
            int r = ((unwind_handler)d.language_handler)(rec, (void *)d.establisher_frame, d.context_record, &d);
            pop_rec(&fr);
            if (r == ExceptionCollidedUnwind) {
                /* the handler's own unwind met this one: carry on from its context */
                *c = newc = *d.context_record;
                d.context_record = c;
                uint64_t frame;
                nt_RtlVirtualUnwind(UNW_FLAG_NHANDLER, d.image_base, d.control_pc, d.function_entry, &newc, NULL,
                                    &frame, NULL);
                rec->flags |= EH_COLLIDED_UNWIND;
            } else {
                rec->flags &= ~EH_COLLIDED_UNWIND;
            }
        }
        if (d.establisher_frame == end_frame) break;
        *c = newc;
    }
    c->rax = retval;
    c->rip = target_ip;
    restore(c, rec);
}

void w64_unwind_ex_c(struct context *c, uint64_t *args)
{
    struct context *user = (struct context *)args[4];
    if (user) {
        /* the caller's CONTEXT is scratch space Windows fills in */
        *user = *c;
        c = user;
    }
    unwind_ex(args[0], args[1], (struct exception_record *)args[2], args[3], c, (void *)args[5]);
}
CAPTURE_STUB(nt_RtlUnwindEx, w64_unwind_ex_c);

void w64_unwind_c(struct context *c, uint64_t *args)
{
    unwind_ex(args[0], args[1], (struct exception_record *)args[2], args[3], c, NULL);
}
CAPTURE_STUB(nt_RtlUnwind, w64_unwind_c);

/* ---- dispatching ---- */

struct veh {
    veh_fn fn;
    int cont;           /* a continue handler (called after handled exceptions) */
    struct veh *next;
};
static struct veh *vehs;
static pthread_mutex_t veh_lock = PTHREAD_MUTEX_INITIALIZER;
typedef LONG (WINAPI *top_filter)(struct exception_pointers *);
static top_filter unhandled_filter;

WINAPI void *k32_AddVectoredExceptionHandler(ULONG first, veh_fn fn)
{
    struct veh *v = calloc(1, sizeof *v), **pp = &vehs;
    v->fn = fn;
    pthread_mutex_lock(&veh_lock);
    if (!first)
        while (*pp) pp = &(*pp)->next;
    v->next = *pp;
    *pp = v;
    pthread_mutex_unlock(&veh_lock);
    return v;
}

WINAPI void *k32_AddVectoredContinueHandler(ULONG first, veh_fn fn)
{
    struct veh *v = k32_AddVectoredExceptionHandler(first, fn);
    v->cont = 1;
    return v;
}

WINAPI ULONG k32_RemoveVectoredExceptionHandler(void *h)
{
    pthread_mutex_lock(&veh_lock);
    for (struct veh **pp = &vehs; *pp; pp = &(*pp)->next) {
        if (*pp == h) {
            *pp = (*pp)->next;
            pthread_mutex_unlock(&veh_lock);
            return 1;   /* not freed: another thread may be calling it */
        }
    }
    pthread_mutex_unlock(&veh_lock);
    return 0;
}

WINAPI ULONG k32_RemoveVectoredContinueHandler(void *h)
{
    return k32_RemoveVectoredExceptionHandler(h);
}

static int call_vehs(struct exception_record *rec, struct context *c, int cont)
{
    struct exception_pointers ep = {rec, c};
    for (struct veh *v = vehs; v; v = v->next) {
        if (v->cont != cont) continue;
        if (v->fn(&ep) == EXCEPTION_CONTINUE_EXECUTION) return 1;
    }
    return 0;
}

WINAPI top_filter k32_SetUnhandledExceptionFilter(top_filter f)
{
    top_filter old = unhandled_filter;
    unhandled_filter = f;
    return old;
}

static void out(const char *s)
{
    if (write(2, s, strlen(s)) < 0) return;
}

static int english(void)
{
    const char *l = getenv("LANG");
    return l && !strncmp(l, "en", 2);
}

static const char *exception_name(DWORD code)
{
    int en = english();
    switch (code) {
    case STATUS_ACCESS_VIOLATION: return en ? "access violation" : "메모리 접근 위반";
    case STATUS_ILLEGAL_INSTRUCTION: return en ? "illegal instruction" : "잘못된 명령";
    case STATUS_PRIVILEGED_INSTRUCTION: return en ? "privileged instruction" : "특권 명령";
    case STATUS_INTEGER_DIVIDE_BY_ZERO: return en ? "integer division by zero" : "0으로 나누기";
    case STATUS_INTEGER_OVERFLOW: return en ? "integer overflow" : "정수 넘침";
    case STATUS_STACK_OVERFLOW: return en ? "stack overflow" : "스택 넘침";
    case STATUS_BREAKPOINT: return en ? "breakpoint" : "중단점";
    case STATUS_STACK_BUFFER_OVERRUN: return en ? "the program stopped itself (fail fast)" : "프로그램이 스스로 멈춤";
    case STATUS_CPP_EXCEPTION: return en ? "C++ exception (or a Rust panic)" : "C++ 예외(또는 Rust 패닉)";
    case STATUS_NONCONTINUABLE_EXCEPTION: return en ? "continued after a noncontinuable exception" : "계속할 수 없는 예외에서 계속함";
    default: return en ? "exception" : "예외";
    }
}

static void where(char *buf, size_t n, uint64_t a)
{
    if (in_image(a)) {
        const char *me = strrchr(w64_image.path, '/');
        snprintf(buf, n, "%.200s+0x%lx", me ? me + 1 : w64_image.path, (unsigned long)(a - (uint64_t)w64_image.base));
    } else {
        snprintf(buf, n, "0x%lx", (unsigned long)a);
    }
}

/* the last word on an exception nobody handled */
static _Noreturn void report(struct exception_record *rec, struct context *c)
{
    char msg[512], at[300];
    where(at, sizeof at, (uint64_t)rec->address);
    int en = english();
    if (rec->code == STATUS_ACCESS_VIOLATION && rec->nparams >= 2) {
        const char *what = rec->info[0] == 1   ? (en ? "writing" : "쓰기")
                           : rec->info[0] == 8 ? (en ? "running" : "실행")
                                               : (en ? "reading" : "읽기");
        if (en)
            snprintf(msg, sizeof msg, "winrun: unhandled exception 0x%08X (%s: %s 0x%lx) at %s\n", rec->code,
                     exception_name(rec->code), what, (unsigned long)rec->info[1], at);
        else
            snprintf(msg, sizeof msg, "winrun: 처리되지 않은 예외 0x%08X (%s: 0x%lx %s) 위치 %s\n", rec->code,
                     exception_name(rec->code), (unsigned long)rec->info[1], what, at);
    } else if (rec->code == STATUS_STACK_BUFFER_OVERRUN && rec->nparams >= 1) {
        snprintf(msg, sizeof msg,
                 en ? "winrun: unhandled exception 0x%08X (%s, code %lu) at %s\n"
                    : "winrun: 처리되지 않은 예외 0x%08X (%s, 코드 %lu) 위치 %s\n",
                 rec->code, exception_name(rec->code), (unsigned long)rec->info[0], at);
    } else {
        snprintf(msg, sizeof msg, en ? "winrun: unhandled exception 0x%08X (%s) at %s\n"
                                     : "winrun: 처리되지 않은 예외 0x%08X (%s) 위치 %s\n",
                 rec->code, exception_name(rec->code), at);
    }
    out(msg);
    if (getenv("WINRUN_VERBOSE")) {
        snprintf(msg, sizeof msg,
                 "  rax=%lx rbx=%lx rcx=%lx rdx=%lx\n  rsi=%lx rdi=%lx rbp=%lx rsp=%lx\n"
                 "  r8=%lx r9=%lx r10=%lx r11=%lx\n  r12=%lx r13=%lx r14=%lx r15=%lx rip=%lx\n",
                 c->rax, c->rbx, c->rcx, c->rdx, c->rsi, c->rdi, c->rbp, c->rsp, c->r8, c->r9, c->r10, c->r11,
                 c->r12, c->r13, c->r14, c->r15, c->rip);
        out(msg);
    }
    w64_console_restore();
    DWORD code = rec->code;
    _exit(code & 0xff ? code & 0xff : 1);
}

WINAPI LONG k32_UnhandledExceptionFilter(struct exception_pointers *ep)
{
    if (unhandled_filter) {
        LONG r = unhandled_filter(ep);
        if (r != EXCEPTION_CONTINUE_SEARCH) return r;
    }
    report(ep->rec, ep->ctx);
}

/* Find a handler.  Returns when the exception is to continue where it
 * happened (with the context as the handlers left it); never returns if
 * a handler takes it. */
static void dispatch(struct exception_record *rec, struct context *c)
{
    if (call_vehs(rec, c, 0)) goto handled;
    struct context walk = *c;
    struct dispatcher_context d;
    memset(&d, 0, sizeof d);
    struct frame_rec fr;
    push_rec(&fr, c);
    while (virtual_unwind(UNW_FLAG_EHANDLER, &d, &walk)) {
        if (!frame_ok(d.establisher_frame)) {
            rec->flags |= EH_STACK_INVALID;
            break;
        }
        if (!d.language_handler) continue;
        d.context_record = c;
        d.target_ip = 0;
        int r = ((exception_routine)d.language_handler)(rec, (void *)d.establisher_frame, c, &d);
        if (r == ExceptionContinueExecution) {
            if (rec->flags & EH_NONCONTINUABLE) {
                pop_rec(&fr);
                struct exception_record r2 = {.code = STATUS_NONCONTINUABLE_EXCEPTION, .flags = EH_NONCONTINUABLE,
                                              .record = rec, .address = rec->address};
                report(&r2, c);
            }
            pop_rec(&fr);
            goto handled;
        }
        if (r == ExceptionNestedException) rec->flags |= EH_NESTED_CALL;
        else if (r != ExceptionContinueSearch) {
            /* ExceptionCollidedUnwind and unknown answers: keep looking */
        }
    }
    pop_rec(&fr);
    /* nobody took it: the top-level filter */
    struct exception_pointers ep = {rec, c};
    LONG r = k32_UnhandledExceptionFilter(&ep);
    if (r == EXCEPTION_CONTINUE_EXECUTION) goto handled;
    /* EXCEPTION_EXECUTE_HANDLER: Windows ends the process with the code */
    w64_console_restore();
    _exit(rec->code & 0xff ? rec->code & 0xff : 1);
handled:
    call_vehs(rec, c, 1);
}

void w64_raise_c(struct context *c, uint64_t *args)
{
    struct exception_record rec;
    memset(&rec, 0, sizeof rec);
    rec.code = args[0];
    rec.flags = args[1] & EH_NONCONTINUABLE;
    rec.address = (void *)c->rip;
    DWORD n = args[2];
    if (n > 15) n = 15;
    if (args[3] && n) {
        rec.nparams = n;
        memcpy(rec.info, (void *)args[3], n * sizeof(ULONG_PTR));
    }
    dispatch(&rec, c);
    restore(c, NULL);
}
CAPTURE_STUB(k32_RaiseException, w64_raise_c);

/* RtlRaiseException(record): the record is the caller's */
void w64_rtl_raise_c(struct context *c, uint64_t *args)
{
    struct exception_record *rec = (struct exception_record *)args[0];
    rec->address = (void *)c->rip;
    dispatch(rec, c);
    restore(c, NULL);
}
CAPTURE_STUB(nt_RtlRaiseException, w64_rtl_raise_c);

/* __C_specific_handler: the handler of __try blocks in C */
struct scope_table {
    ULONG count;
    struct {
        ULONG begin, end, handler, target;
    } rec[];
};

typedef LONG (WINAPI *seh_filter)(struct exception_pointers *, void *frame);
typedef void (WINAPI *seh_finally)(BOOL abnormal, void *frame);

WINAPI int nt___C_specific_handler(struct exception_record *rec, void *frame, struct context *c,
                                   struct dispatcher_context *d)
{
    struct scope_table *t = d->handler_data;
    uint64_t pc = d->control_pc, base = d->image_base;
    if (rec->flags & (EH_UNWINDING | EH_EXIT_UNWIND)) {
        for (ULONG i = d->scope_index; i < t->count; i++) {
            if (pc < base + t->rec[i].begin || pc >= base + t->rec[i].end) continue;
            if (t->rec[i].target) continue;
            if ((rec->flags & EH_TARGET_UNWIND) && d->target_ip >= base + t->rec[i].begin &&
                d->target_ip < base + t->rec[i].end)
                break;
            d->scope_index = i + 1;
            ((seh_finally)(base + t->rec[i].handler))(TRUE, frame);
        }
        return ExceptionContinueSearch;
    }
    for (ULONG i = d->scope_index; i < t->count; i++) {
        if (pc < base + t->rec[i].begin || pc >= base + t->rec[i].end) continue;
        if (!t->rec[i].target) continue;
        if (t->rec[i].handler != EXCEPTION_EXECUTE_HANDLER) {
            struct exception_pointers ep = {rec, c};
            LONG r = ((seh_filter)(base + t->rec[i].handler))(&ep, frame);
            if (r == EXCEPTION_CONTINUE_SEARCH) continue;
            if (r == EXCEPTION_CONTINUE_EXECUTION) return ExceptionContinueExecution;
        }
        /* unwind from the exception's context to this frame, then jump */
        struct context *uc = aligned_alloc(16, sizeof *uc);
        *uc = *d->context_record;
        unwind_ex((uint64_t)frame, base + t->rec[i].target, rec, rec->code, uc, d->history_table);
    }
    return ExceptionContinueSearch;
}

/* ---- backtraces ---- */

WINAPI WORD nt_RtlCaptureStackBackTrace(ULONG skip, ULONG n, void **out, ULONG *hash);
void w64_backtrace_c(struct context *c, uint64_t *args)
{
    ULONG skip = args[0], n = args[1];
    void **outp = (void **)args[2];
    ULONG *hash = (ULONG *)args[3];
    struct dispatcher_context d;
    ULONG got = 0, h = 0;
    memset(&d, 0, sizeof d);
    /* walk a copy: the stub gives the caller back its registers from c */
    static __thread struct context w;
    w = *c;
    /* the first frame is the caller's */
    for (ULONG i = 0; got < n && w.rip && i < 4096; i++) {
        if (i >= skip) {
            outp[got++] = (void *)w.rip;
            h += (ULONG)w.rip;
        }
        if (!in_image(w.rip) || !virtual_unwind(UNW_FLAG_NHANDLER, &d, &w)) break;
    }
    if (hash) *hash = h;
    c->rax = got;
}
/* the count goes back in rax: a stub of its own */
__asm__(".text\n"
        ".globl nt_RtlCaptureStackBackTrace\n"
        "nt_RtlCaptureStackBackTrace:\n"
        "    sub $0x4d8,%rsp\n"
        "    mov %rcx,0x4e0(%rsp)\n"
        "    mov %rdx,0x4e8(%rsp)\n"
        "    mov %r8,0x4f0(%rsp)\n"
        "    mov %r9,0x4f8(%rsp)\n"
        "    mov %rsp,%rcx\n"
        "    call k32_RtlCaptureContext\n"
        "    lea 0x4e0(%rsp),%rax\n"
        "    mov %rax,0x98(%rsp)\n"
        "    mov 0x4d8(%rsp),%rax\n"
        "    mov %rax,0xf8(%rsp)\n"
        "    mov %rsp,%rdi\n"
        "    lea 0x4e0(%rsp),%rsi\n"
        "    call w64_backtrace_c\n"
        "    mov 0x78(%rsp),%rax\n"
        "    mov 0xa8(%rsp),%rsi\n"
        "    mov 0xb0(%rsp),%rdi\n"
        "    movdqu 0x200(%rsp),%xmm6\n"
        "    movdqu 0x210(%rsp),%xmm7\n"
        "    movdqu 0x220(%rsp),%xmm8\n"
        "    movdqu 0x230(%rsp),%xmm9\n"
        "    movdqu 0x240(%rsp),%xmm10\n"
        "    movdqu 0x250(%rsp),%xmm11\n"
        "    movdqu 0x260(%rsp),%xmm12\n"
        "    movdqu 0x270(%rsp),%xmm13\n"
        "    movdqu 0x280(%rsp),%xmm14\n"
        "    movdqu 0x290(%rsp),%xmm15\n"
        "    add $0x4d8,%rsp\n"
        "    ret\n");

/* ---- hardware faults ---- */

static void ctx_from_uc(struct context *c, const ucontext_t *uc)
{
    const greg_t *g = uc->uc_mcontext.gregs;
    memset(c, 0, sizeof *c);
    c->context_flags = CONTEXT_FULL_FLAGS;
    c->rax = g[REG_RAX];
    c->rcx = g[REG_RCX];
    c->rdx = g[REG_RDX];
    c->rbx = g[REG_RBX];
    c->rsp = g[REG_RSP];
    c->rbp = g[REG_RBP];
    c->rsi = g[REG_RSI];
    c->rdi = g[REG_RDI];
    c->r8 = g[REG_R8];
    c->r9 = g[REG_R9];
    c->r10 = g[REG_R10];
    c->r11 = g[REG_R11];
    c->r12 = g[REG_R12];
    c->r13 = g[REG_R13];
    c->r14 = g[REG_R14];
    c->r15 = g[REG_R15];
    c->rip = g[REG_RIP];
    c->eflags = g[REG_EFL];
    c->seg_cs = 0x33;
    c->seg_ss = c->seg_ds = c->seg_es = 0x2b;
    c->seg_gs = 0x2b;
    c->seg_fs = 0x53;
    if (uc->uc_mcontext.fpregs) {
        memcpy(c->fltsave, uc->uc_mcontext.fpregs, 512);
        c->mxcsr = *(uint32_t *)(c->fltsave + 24);
    } else {
        c->mxcsr = 0x1f80;
    }
}

static void ctx_to_uc(const struct context *c, ucontext_t *uc)
{
    greg_t *g = uc->uc_mcontext.gregs;
    g[REG_RAX] = c->rax;
    g[REG_RCX] = c->rcx;
    g[REG_RDX] = c->rdx;
    g[REG_RBX] = c->rbx;
    g[REG_RSP] = c->rsp;
    g[REG_RBP] = c->rbp;
    g[REG_RSI] = c->rsi;
    g[REG_RDI] = c->rdi;
    g[REG_R8] = c->r8;
    g[REG_R9] = c->r9;
    g[REG_R10] = c->r10;
    g[REG_R11] = c->r11;
    g[REG_R12] = c->r12;
    g[REG_R13] = c->r13;
    g[REG_R14] = c->r14;
    g[REG_R15] = c->r15;
    g[REG_RIP] = c->rip;
    g[REG_EFL] = (g[REG_EFL] & ~0xcd5ull) | (c->eflags & 0xcd5);
    if (uc->uc_mcontext.fpregs) memcpy(uc->uc_mcontext.fpregs, c->fltsave, 512);
}

/* the dispatcher's entry on the faulting thread's own stack */
void w64_fault_dispatch(struct context *c, struct exception_record *rec)
{
    dispatch(rec, c);
    restore(c, NULL);
}

static void fault(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    int saved = errno;
    greg_t *g = uc->uc_mcontext.gregs;
    const uint8_t *pc = (const uint8_t *)g[REG_RIP];
    struct teb *t = w64_teb();
    /* a fault in winrun's own code is a bug in winrun, not the program's */
    if (!in_image((uint64_t)pc) && !rec_above(g[REG_RSP]) && sig != SIGTRAP) {
        char m[160];
        snprintf(m, sizeof m, "winrun: %s at %p, inside winrun (a bug in Ditto's Windows layer)\n",
                 strsignal(sig), pc);
        out(m);
        w64_console_restore();
        signal(sig, SIG_DFL);
        return;     /* fault again, this time fatally */
    }
    struct exception_record rec;
    memset(&rec, 0, sizeof rec);
    rec.address = (void *)pc;
    switch (sig) {
    case SIGSEGV:
    case SIGBUS:
        if (pc[0] == 0xcd && pc[1] == 0x29) {
            /* __fastfail: the program ends itself, no handlers */
            rec.code = STATUS_STACK_BUFFER_OVERRUN;
            rec.flags = EH_NONCONTINUABLE;
            rec.nparams = 1;
            rec.info[0] = g[REG_RCX];
            struct context c;
            ctx_from_uc(&c, uc);
            report(&rec, &c);
        }
        if (pc[0] == 0xf4 || (pc[0] == 0xfa || pc[0] == 0xfb)) {
            rec.code = STATUS_PRIVILEGED_INSTRUCTION;
            break;
        }
        rec.code = STATUS_ACCESS_VIOLATION;
        rec.nparams = 2;
        rec.info[0] = (g[REG_ERR] & 16) ? 8 : (g[REG_ERR] & 2) ? 1 : 0;
        rec.info[1] = (ULONG_PTR)si->si_addr;
        break;
    case SIGILL:
        rec.code = STATUS_ILLEGAL_INSTRUCTION;
        break;
    case SIGFPE:
        rec.code = si->si_code == FPE_INTOVF ? STATUS_INTEGER_OVERFLOW : STATUS_INTEGER_DIVIDE_BY_ZERO;
        break;
    case SIGTRAP:
        rec.code = STATUS_BREAKPOINT;
        rec.nparams = 1;
        g[REG_RIP]--;           /* Windows reports the int3 itself */
        rec.address = (void *)g[REG_RIP];
        break;
    }
    uint64_t rsp = g[REG_RSP];
    uint64_t limit = (uint64_t)t->stack_limit;
    int overflow = rec.code == STATUS_ACCESS_VIOLATION &&
                   ((uint64_t)si->si_addr < limit + 4096 && (uint64_t)si->si_addr + 65536 >= limit);
    if (overflow || rsp < limit + 16384) {
        /* no room on the thread's stack: run the vectored handlers here,
         * on the signal stack, and end if none fixes it */
        if (overflow) {
            rec.code = STATUS_STACK_OVERFLOW;
            rec.nparams = 2;
            rec.info[0] = 1;
            rec.info[1] = (ULONG_PTR)si->si_addr;
        }
        static __thread struct context c;
        ctx_from_uc(&c, uc);
        if (call_vehs(&rec, &c, 0)) {
            ctx_to_uc(&c, uc);
            errno = saved;
            return;
        }
        report(&rec, &c);
    }
    /* continue in the dispatcher, on the thread's stack below the fault */
    uint64_t sp = (rsp - 256 - sizeof(struct context) - sizeof(struct exception_record)) & ~15ull;
    struct context *c = (struct context *)sp;
    struct exception_record *r = (struct exception_record *)(sp + sizeof(struct context));
    ctx_from_uc(c, uc);
    *r = rec;
    g[REG_RDI] = (greg_t)c;
    g[REG_RSI] = (greg_t)r;
    g[REG_RSP] = sp - 8;
    *(uint64_t *)(sp - 8) = 0;
    g[REG_RIP] = (greg_t)w64_fault_dispatch;
    g[REG_EFL] &= ~0x400ull;        /* the C code wants DF clear */
    errno = saved;
}

/* ---- Ctrl+C ---- */

typedef BOOL (WINAPI *ctrl_handler)(DWORD type);
extern ctrl_handler w64_ctrl_handlers[16];
extern int w64_ctrl_ignore;
static int ctrl_pipe[2] = {-1, -1};

WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD (WINAPI *fn)(void *), void *arg, DWORD flags,
                               DWORD *tid);
WINAPI _Noreturn void k32_ExitProcess(UINT code);

/* Windows calls console control handlers on a new thread, newest first */
static WINAPI DWORD ctrl_thread(void *arg)
{
    DWORD type = (DWORD)(uintptr_t)arg;
    for (int i = 15; i >= 0; i--)
        if (w64_ctrl_handlers[i] && w64_ctrl_handlers[i](type)) return 0;
    w64_console_restore();
    _exit(130);
}

static WINAPI DWORD ctrl_watch(void *arg)
{
    for (;;) {
        uint8_t type;
        ssize_t r = read(ctrl_pipe[0], &type, 1);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            return 0;
        }
        HANDLE h = k32_CreateThread(NULL, 0, ctrl_thread, (void *)(uintptr_t)type, 0, NULL);
        if (h) {
            BOOL h_close(HANDLE);
            h_close(h);
        }
    }
}

static int any_ctrl_handler(void)
{
    for (int i = 0; i < 16; i++)
        if (w64_ctrl_handlers[i]) return 1;
    return 0;
}

static void on_interrupt(int sig)
{
    if (w64_ctrl_ignore && sig == SIGINT) return;
    if (!any_ctrl_handler() || ctrl_pipe[1] < 0) {
        w64_console_restore();
        _exit(130);
    }
    uint8_t type = sig == SIGINT ? 0 : sig == SIGQUIT ? 1 : 2;     /* CTRL_C, CTRL_BREAK, CTRL_CLOSE */
    if (write(ctrl_pipe[1], &type, 1) < 0) _exit(130);
}

/* the watcher starts with the first handler */
void w64_ctrl_start(void)
{
    static int started;
    if (__atomic_exchange_n(&started, 1, __ATOMIC_SEQ_CST)) return;
    if (pipe2(ctrl_pipe, O_CLOEXEC) < 0) return;
    HANDLE h = k32_CreateThread(NULL, 0, ctrl_watch, NULL, 0, NULL);
    if (h) {
        BOOL h_close(HANDLE);
        h_close(h);
    }
}

/* ---- setting it up ---- */

void w64_altstack(void)
{
    stack_t ss;
    ss.ss_size = 64 * 1024;
    ss.ss_sp = mmap(NULL, ss.ss_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ss.ss_flags = 0;
    if (ss.ss_sp != MAP_FAILED) sigaltstack(&ss, NULL);
}

void w64_signals(void)
{
    w64_altstack();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_interrupt;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);       /* Windows reports a closed pipe as an error, not a signal */
}
