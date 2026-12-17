/*
 * gpu-cpu.c: hanlang's GPU part for Ditto, on the processor.
 *
 * hanc turns a function given to "GPU의 돌리다" or "GPU의 그려내다" into a
 * SPIR-V compute shader and calls __han_gpu_run(SPIR-V, count, args,
 * data, info, line).  Upstream runs it with Vulkan; Ditto has no Vulkan
 * driver yet, so this file runs the same SPIR-V on the CPU instead, with
 * the same buffers, the same results and the same error messages:
 *
 *   - the module is decoded once into a list of simple instructions on
 *     numbered slots (a slot holds one int64 or one double; a vector
 *     takes one slot per component), and kept for the next call;
 *   - each invocation (one per number, like one GPU work item) runs that
 *     list; the invocations are shared out among one thread per
 *     processor, in chunks, so a picture uses every core;
 *   - 32-bit floats (GPU32.han) are kept in doubles but rounded to float
 *     after every operation, which gives float's exact results.
 *
 * Only what hanc's SPIR-V writer emits is understood (the shader layout
 * is described in upstream's runtime/gpu.c); anything else is reported
 * as an error when the shader is first used.
 *
 * HAN_GPU_THREADS sets the number of threads (default: the number of
 * processors).
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

__attribute__((noreturn)) void __han_fail_msg(long line, const char *msg);
void *__han_lnew(long cap);
/* "그려내다" draws into the window: these exist only when the window part
 * is linked in, so they are weak, as in upstream's gpu.c. */
long __han_wdims(long line) __attribute__((weak));
void __han_wblit64(const int64_t *vals, long n, long line) __attribute__((weak));

static void gerr(long line, const char *msg)
{
    fflush(stdout);
    __han_fail_msg(line, msg);
}

/* ---------------------------------------------------------------- types */

enum { T_NONE, T_VOID, T_BOOL, T_INT, T_FLOAT, T_VEC, T_PTR, T_RARR, T_STRUCT, T_FUNC, T_ARR };

typedef struct {
    uint8_t kind;
    uint8_t width;              /* T_INT, T_FLOAT: bits */
    uint8_t sign;               /* T_INT: signed */
    uint8_t n;                  /* T_VEC: components */
    uint32_t elem;              /* T_VEC, T_RARR, T_PTR (pointee), T_STRUCT (first member) */
    uint32_t sclass;            /* T_PTR: storage class */
} Type;

/* Storage classes. */
enum { SC_INPUT = 1, SC_UNIFORM = 2, SC_PRIVATE = 6, SC_FUNCTION = 7, SC_STORAGE = 12 };

/* --------------------------------------------------------- instructions */

/* Each operation of the decoded program.  Operands a..e are slot numbers
 * (or a jump target, or a count), n a component count, r non-zero for
 * float32 rounding. */
enum {
    OP_END,
    OP_MOV, OP_MOV1,
    OP_LDGID,                   /* a = slot of uvec3 */
    OP_AC,                      /* a = dst, b = buffer, c = index slot, d = log2 stride */
    OP_LD64, OP_LDI32S, OP_LDI32U, OP_LDF32, OP_ST64, OP_STI32, OP_STF32,
    OP_FADD, OP_FSUB, OP_FMUL, OP_FDIV,             /* scalar doubles */
    OP_FADDN, OP_FSUBN, OP_FMULN, OP_FDIVN, OP_FNEGN, OP_VTS,
    OP_IADD, OP_ISUB, OP_IMUL, OP_SDIV, OP_SREM, OP_SMOD, OP_UDIV, OP_UMOD,
    OP_AND, OP_OR, OP_XOR, OP_SHL, OP_SAR, OP_SHR, OP_NOT, OP_SNEG,
    OP_NORM32S, OP_NORM32U,
    OP_IEQ, OP_INE, OP_SLT, OP_SGT, OP_SLE, OP_SGE, OP_ULT, OP_UGT, OP_ULE, OP_UGE,
    OP_FEQ, OP_FNE, OP_FLT, OP_FGT, OP_FLE, OP_FGE,
    OP_FUEQ, OP_FUNE, OP_FULT, OP_FUGT, OP_FULE, OP_FUGE,
    OP_LAND, OP_LOR, OP_LNOT, OP_LEQ, OP_LNE,
    OP_SEL,                     /* a = dst, b = cond, c = if true, d = if false, n */
    OP_FTOS, OP_FTOU, OP_STOF, OP_UTOF, OP_FCONV,
    OP_BC_I2F32, OP_BC_F322I,   /* 32-bit bitcasts between int and float */
    OP_EXT,                     /* a = dst, b = x, c = y, d = z, e = which, n, r */
    OP_JMP,                     /* a = target */
    OP_BR,                      /* a = cond, b = if true, c = if false */
    OP_CALL,                    /* a = entry, b = result slot, n = result slots */
    OP_RET,                     /* return without a value */
    OP_RETV,                    /* a = value, n */
    OP_COUNT
};

typedef struct {
    uint16_t op, n;
    uint8_t r, pad[3];
    int32_t a, b, c, d, e;
} Ins;

typedef struct {
    const void *code;           /* the blob, as the cache key */
    Ins *ins;
    int nins;
    int64_t *slots0;            /* constants and zeros: each thread starts with a copy */
    int nslots;
    int entry;                  /* first instruction of the entry point */
    int gid_slot;
    int maxdepth;
} Prog;

static Prog progs[32];
static int nprogs;
static pthread_mutex_t progs_lock = PTHREAD_MUTEX_INITIALIZER;

/* ------------------------------------------------------------ decoding */

typedef struct {
    const uint32_t *w;
    uint32_t nw, bound;
    Type *ty;
    int32_t *slot;              /* result id -> first slot, or -1 */
    uint32_t *tyof;             /* result id -> its type id */
    uint8_t *isconst;
    int32_t *buffer;            /* variable id -> binding (0..2), or -1 */
    int32_t *label;             /* label id -> instruction, -1 not yet */
    int32_t *fentry;            /* function id -> first instruction */
    int32_t *binding;           /* id -> Binding decoration, -1 none */
    uint8_t *builtin_gid;       /* id -> BuiltIn GlobalInvocationId */
    int nslots, capslots;
    int64_t *slots0;
    Ins *ins;
    int nins, capins;
    int glsl;                   /* GLSL.std.450 import id */
    char err[160];
} Dec;

static int new_slots(Dec *d, int n)
{
    if (d->nslots + n > d->capslots) {
        int cap = d->capslots ? d->capslots * 2 : 256;
        while (cap < d->nslots + n) cap *= 2;
        d->slots0 = realloc(d->slots0, (size_t)cap * 8);
        memset(d->slots0 + d->capslots, 0, (size_t)(cap - d->capslots) * 8);
        d->capslots = cap;
    }
    int s = d->nslots;
    d->nslots += n;
    return s;
}

static Ins *emit(Dec *d, int op)
{
    if (d->nins == d->capins) {
        d->capins = d->capins ? d->capins * 2 : 512;
        d->ins = realloc(d->ins, (size_t)d->capins * sizeof(Ins));
    }
    Ins *i = &d->ins[d->nins++];
    memset(i, 0, sizeof *i);
    i->op = (uint16_t)op;
    return i;
}

/* Slots a value of this type takes. */
static int type_slots(Dec *d, uint32_t t)
{
    if (t >= d->bound) return 1;
    Type *ty = &d->ty[t];
    if (ty->kind == T_VEC) return ty->n;
    return 1;
}

/* The scalar type of a value (the component type of a vector). */
static Type *scalar(Dec *d, uint32_t t)
{
    Type *ty = &d->ty[t];
    if (ty->kind == T_VEC) ty = &d->ty[ty->elem];
    return ty;
}

static int fail(Dec *d, const char *fmt, unsigned a)
{
    snprintf(d->err, sizeof d->err, fmt, a);
    return -1;
}

/* The slot of an operand id. */
static int S(Dec *d, uint32_t id)
{
    if (id >= d->bound || d->slot[id] < 0) return -1;
    return d->slot[id];
}

/* Give a result id its slots. */
static int result(Dec *d, uint32_t type, uint32_t id)
{
    if (id >= d->bound) return -1;
    d->tyof[id] = type;
    if (d->slot[id] < 0) d->slot[id] = new_slots(d, type_slots(d, type));
    return d->slot[id];
}

static void mov(Dec *d, int dst, int src, int n)
{
    if (dst == src || n <= 0) return;
    Ins *i = emit(d, n == 1 ? OP_MOV1 : OP_MOV);
    i->a = dst; i->b = src; i->n = (uint16_t)n;
}

static int log2i(int v) { int l = 0; while ((1 << l) < v) l++; return l; }

/* Bytes of one element a buffer pointer points to. */
static int elem_size(Dec *d, uint32_t t)
{
    Type *ty = &d->ty[t];
    if (ty->kind == T_INT || ty->kind == T_FLOAT) return ty->width / 8;
    return 0;
}

static int decode(Dec *d)
{
    const uint32_t *w = d->w;
    uint32_t nw = d->nw;
    if (nw < 5 || w[0] != 0x07230203) return fail(d, "SPIR-V 머리가 이상함 (%u)", w[0]);
    d->bound = w[3];
    uint32_t B = d->bound;
    d->ty = calloc(B, sizeof(Type));
    d->slot = malloc(B * sizeof(int32_t));
    d->tyof = calloc(B, sizeof(uint32_t));
    d->isconst = calloc(B, 1);
    d->buffer = malloc(B * sizeof(int32_t));
    d->label = malloc(B * sizeof(int32_t));
    d->fentry = malloc(B * sizeof(int32_t));
    d->binding = malloc(B * sizeof(int32_t));
    d->builtin_gid = calloc(B, 1);
    for (uint32_t k = 0; k < B; k++)
        d->slot[k] = d->buffer[k] = d->label[k] = d->fentry[k] = d->binding[k] = -1;
    new_slots(d, 1);            /* slot 0: scratch for void results */

    /* Pass 1: decorations, types, constants, global variables, and each
     * function's parameters and local variables (which get fixed slots:
     * hanc's shaders never recurse). */
    uint32_t entry_fn = 0;
    for (uint32_t p = 5; p < nw;) {
        uint32_t wc = w[p] >> 16, op = w[p] & 0xffff;
        if (wc == 0 || p + wc > nw) return fail(d, "SPIR-V 명령 길이가 이상함 (%u)", p);
        const uint32_t *o = w + p + 1;
        switch (op) {
        case 11: d->glsl = (int)o[0]; break;                        /* ExtInstImport */
        case 15: entry_fn = o[1]; break;                            /* EntryPoint */
        case 71:                                                    /* Decorate */
            if (o[0] < B && o[1] == 33) d->binding[o[0]] = (int32_t)o[2];
            if (o[0] < B && o[1] == 11 && o[2] == 28) d->builtin_gid[o[0]] = 1;
            break;
        case 19: d->ty[o[0]].kind = T_VOID; break;
        case 20: d->ty[o[0]].kind = T_BOOL; break;
        case 21: d->ty[o[0]] = (Type){ T_INT, (uint8_t)o[1], (uint8_t)o[2], 1, 0, 0 }; break;
        case 22: d->ty[o[0]] = (Type){ T_FLOAT, (uint8_t)o[1], 0, 1, 0, 0 }; break;
        case 23: d->ty[o[0]] = (Type){ T_VEC, 0, 0, (uint8_t)o[2], o[1], 0 }; break;
        case 28: d->ty[o[0]] = (Type){ T_ARR, 0, 0, 1, o[1], 0 }; break;
        case 29: d->ty[o[0]] = (Type){ T_RARR, 0, 0, 1, o[1], 0 }; break;
        case 30: d->ty[o[0]] = (Type){ T_STRUCT, 0, 0, 1, wc > 2 ? o[1] : 0, 0 }; break;
        case 32: d->ty[o[0]] = (Type){ T_PTR, 0, 0, 1, o[2], o[1] }; break;
        case 33: d->ty[o[0]].kind = T_FUNC; break;
        case 41: case 42: {                                         /* ConstantTrue/False */
            int s = result(d, o[0], o[1]);
            d->slots0[s] = op == 41;
            d->isconst[o[1]] = 1;
            break;
        }
        case 43: {                                                  /* Constant */
            Type *t = &d->ty[o[0]];
            int s = result(d, o[0], o[1]);
            d->isconst[o[1]] = 1;
            if (t->kind == T_INT) {
                if (t->width == 64) d->slots0[s] = (int64_t)((uint64_t)o[2] | (uint64_t)o[3] << 32);
                else d->slots0[s] = t->sign ? (int64_t)(int32_t)o[2] : (int64_t)o[2];
            } else if (t->kind == T_FLOAT) {
                double v;
                if (t->width == 64) {
                    uint64_t bits = (uint64_t)o[2] | (uint64_t)o[3] << 32;
                    memcpy(&v, &bits, 8);
                } else {
                    float f;
                    memcpy(&f, &o[2], 4);
                    v = f;
                }
                memcpy(&d->slots0[s], &v, 8);
            } else return fail(d, "알 수 없는 상수 타입 (%u)", o[0]);
            break;
        }
        case 44: {                                                  /* ConstantComposite */
            int s = result(d, o[0], o[1]);
            d->isconst[o[1]] = 1;
            for (uint32_t k = 2; k < wc - 1; k++) {
                int c = S(d, o[k]);
                if (c < 0) return fail(d, "상수 묶음의 칸이 없음 (%u)", o[k]);
                d->slots0[s + (int)k - 2] = d->slots0[c];
            }
            break;
        }
        case 59: {                                                  /* Variable */
            uint32_t pt = o[0], id = o[1], sc = o[2];
            d->tyof[id] = pt;
            if (sc == SC_STORAGE || sc == SC_UNIFORM) {
                if (d->binding[id] < 0 || d->binding[id] > 2) return fail(d, "버퍼 묶음 번호가 이상함 (%u)", id);
                d->buffer[id] = d->binding[id];
            } else if (sc == SC_INPUT) {
                if (!d->builtin_gid[id]) return fail(d, "모르는 입력 변수 (%u)", id);
            } else if (sc == SC_FUNCTION || sc == SC_PRIVATE) {
                d->slot[id] = new_slots(d, type_slots(d, d->ty[pt].elem));
            } else return fail(d, "모르는 저장 공간 (%u)", sc);
            break;
        }
        case 55: result(d, o[0], o[1]); break;                      /* FunctionParameter */
        }
        p += wc;
    }
    if (!entry_fn) return fail(d, "진입점이 없음 (%u)", 0);

    /* Pass 2: function bodies. */
    struct fix { int ins; uint32_t which, label; } *fixes = NULL;
    int nfix = 0, capfix = 0;
#define FIX(which_, label_) do { \
        if (nfix == capfix) { capfix = capfix ? capfix * 2 : 256; fixes = realloc(fixes, capfix * sizeof *fixes); } \
        fixes[nfix++] = (struct fix){ d->nins - 1, which_, label_ }; } while (0)
    struct cfix { int ins; uint32_t fn; } *cfixes = NULL;
    int ncfix = 0, capcfix = 0;
    uint32_t cur_fn = 0;

    for (uint32_t p = 5; p < nw;) {
        uint32_t wc = w[p] >> 16, op = w[p] & 0xffff;
        const uint32_t *o = w + p + 1;
        uint32_t rt = o[0], id = wc > 2 ? o[1] : 0;
        Ins *i;
        int dst, a, b, c, n;
#define NEED(x) do { if ((x) < 0) { free(fixes); free(cfixes); return fail(d, "값이 없는 피연산자 (명령 %u)", op); } } while (0)
        switch (op) {
        case 11: case 14: case 15: case 16: case 17: case 3: case 5: case 6: case 71: case 72:
        case 19: case 20: case 21: case 22: case 23: case 28: case 29: case 30: case 32: case 33:
        case 41: case 42: case 43: case 44: case 55: case 246: case 247: case 1: case 7: case 8:
            break;
        case 59: {                                                  /* local variable: initializer */
            if (wc > 4) {
                int s = S(d, o[1]), v = S(d, o[3]);
                NEED(v);
                mov(d, s, v, type_slots(d, d->ty[o[0]].elem));
            }
            break;
        }
        case 54:                                                    /* Function */
            cur_fn = id;
            d->fentry[id] = d->nins;
            if (d->ty[rt].kind != T_VOID) result(d, rt, id);       /* (unused) */
            break;
        case 56: cur_fn = 0; break;                                 /* FunctionEnd */
        case 248: d->label[o[0]] = d->nins; break;                  /* Label */
        case 249: i = emit(d, OP_JMP); FIX(0, o[0]); (void)i; break;
        case 250:
            a = S(d, o[0]); NEED(a);
            i = emit(d, OP_BR); i->a = a;
            FIX(1, o[1]); FIX(2, o[2]);
            break;
        case 253: emit(d, OP_RET); break;
        case 254:
            a = S(d, o[0]); NEED(a);
            i = emit(d, OP_RETV); i->a = a; i->n = (uint16_t)type_slots(d, d->tyof[o[0]]);
            break;
        case 57: {                                                  /* FunctionCall */
            uint32_t fn = o[2];
            /* Arguments go into the callee's parameter slots: find them. */
            uint32_t q = 5, k = 0;
            int found = 0;
            for (; q < nw; q += w[q] >> 16) {
                uint32_t op2 = w[q] & 0xffff;
                if (op2 == 54 && w[q + 2] == fn) { found = 1; continue; }
                if (found && op2 == 55) {
                    if (3 + k >= wc - 1) break;
                    uint32_t pid = w[q + 2], arg = o[3 + k];
                    int ps = S(d, pid), as = S(d, arg);
                    NEED(as);
                    mov(d, ps, as, type_slots(d, w[q + 1]));
                    k++;
                    continue;
                }
                if (found && op2 != 55) break;
            }
            if (!found) { free(fixes); free(cfixes); return fail(d, "부를 함수가 없음 (%u)", fn); }
            dst = d->ty[rt].kind == T_VOID ? 0 : result(d, rt, id);
            i = emit(d, OP_CALL);
            i->b = dst; i->n = (uint16_t)(d->ty[rt].kind == T_VOID ? 0 : type_slots(d, rt));
            if (ncfix == capcfix) { capcfix = capcfix ? capcfix * 2 : 64; cfixes = realloc(cfixes, capcfix * sizeof *cfixes); }
            cfixes[ncfix++] = (struct cfix){ d->nins - 1, fn };
            break;
        }
        case 61: {                                                  /* Load */
            uint32_t ptr = o[2];
            dst = result(d, rt, id);
            Type *pt = &d->ty[d->tyof[ptr]];
            if (pt->kind != T_PTR) { free(fixes); free(cfixes); return fail(d, "포인터가 아닌 것을 읽음 (%u)", ptr); }
            if (pt->sclass == SC_INPUT) { i = emit(d, OP_LDGID); i->a = dst; break; }
            if (pt->sclass == SC_FUNCTION || pt->sclass == SC_PRIVATE) {
                a = S(d, ptr); NEED(a);
                mov(d, dst, a, type_slots(d, rt));
                break;
            }
            a = S(d, ptr); NEED(a);
            Type *t = &d->ty[rt];
            int k2 = t->kind == T_FLOAT ? (t->width == 64 ? OP_LD64 : OP_LDF32)
                   : t->kind == T_INT ? (t->width == 64 ? OP_LD64 : t->sign ? OP_LDI32S : OP_LDI32U) : -1;
            if (k2 < 0) { free(fixes); free(cfixes); return fail(d, "버퍼에서 이 타입은 못 읽음 (%u)", rt); }
            i = emit(d, k2); i->a = dst; i->b = a;
            break;
        }
        case 62: {                                                  /* Store */
            uint32_t ptr = o[0], val = o[1];
            Type *pt = &d->ty[d->tyof[ptr]];
            a = S(d, ptr); b = S(d, val);
            NEED(a); NEED(b);
            if (pt->sclass == SC_FUNCTION || pt->sclass == SC_PRIVATE) {
                mov(d, a, b, type_slots(d, pt->elem));
                break;
            }
            Type *t = &d->ty[pt->elem];
            int k2 = t->kind == T_FLOAT ? (t->width == 64 ? OP_ST64 : OP_STF32)
                   : t->kind == T_INT ? (t->width == 64 ? OP_ST64 : OP_STI32) : -1;
            if (k2 < 0) { free(fixes); free(cfixes); return fail(d, "버퍼에 이 타입은 못 씀 (%u)", pt->elem); }
            i = emit(d, k2); i->a = a; i->b = b;
            break;
        }
        case 65: {                                                  /* AccessChain */
            uint32_t base = o[2];
            dst = result(d, rt, id);
            if (base < B && d->buffer[base] >= 0) {
                /* [buffer, member 0, element] */
                if (wc != 6) { free(fixes); free(cfixes); return fail(d, "버퍼 칸 고르기 모양이 이상함 (%u)", wc); }
                int es = elem_size(d, d->ty[rt].elem);
                if (es != 4 && es != 8) { free(fixes); free(cfixes); return fail(d, "버퍼 칸 크기가 이상함 (%u)", es); }
                c = S(d, o[4]); NEED(c);
                i = emit(d, OP_AC); i->a = dst; i->b = d->buffer[base]; i->c = c; i->d = log2i(es);
                break;
            }
            free(fixes); free(cfixes);
            return fail(d, "버퍼가 아닌 곳의 칸 고르기는 못 함 (%u)", base);
        }
        case 80: {                                                  /* CompositeConstruct */
            dst = result(d, rt, id);
            int off = 0;
            for (uint32_t k = 2; k < wc - 1; k++) {
                int s = S(d, o[k]); NEED(s);
                int m = type_slots(d, d->tyof[o[k]]);
                mov(d, dst + off, s, m);
                off += m;
            }
            break;
        }
        case 81:                                                    /* CompositeExtract */
            dst = result(d, rt, id);
            a = S(d, o[2]); NEED(a);
            if (wc != 5) { free(fixes); free(cfixes); return fail(d, "여러 단계 칸 꺼내기는 못 함 (%u)", wc); }
            mov(d, dst, a + (int)o[3], 1);
            break;
        case 82:                                                    /* CompositeInsert */
            dst = result(d, rt, id);
            a = S(d, o[2]); b = S(d, o[3]);
            NEED(a); NEED(b);
            if (wc != 6) { free(fixes); free(cfixes); return fail(d, "여러 단계 칸 넣기는 못 함 (%u)", wc); }
            mov(d, dst, b, type_slots(d, rt));
            mov(d, dst + (int)o[4], a, 1);
            break;
        case 83:                                                    /* CopyObject */
            dst = result(d, rt, id);
            a = S(d, o[2]); NEED(a);
            mov(d, dst, a, type_slots(d, rt));
            break;
        case 110: case 109: case 111: case 112: case 115: {         /* conversions to/from float */
            dst = result(d, rt, id);
            a = S(d, o[2]); NEED(a);
            Type *t = scalar(d, rt);
            n = type_slots(d, rt);
            int k2 = op == 110 ? OP_FTOS : op == 109 ? OP_FTOU : op == 111 ? OP_STOF : op == 112 ? OP_UTOF : OP_FCONV;
            for (int k = 0; k < n; k++) {
                i = emit(d, k2); i->a = dst + k; i->b = a + k;
                i->r = t->kind == T_FLOAT && t->width == 32;
                if (t->kind == T_INT && t->width == 32) {
                    Ins *j = emit(d, t->sign ? OP_NORM32S : OP_NORM32U);
                    j->a = dst + k; j->b = dst + k;
                }
            }
            break;
        }
        case 113: case 114: {                                       /* UConvert, SConvert */
            dst = result(d, rt, id);
            a = S(d, o[2]); NEED(a);
            Type *t = scalar(d, rt), *ft = scalar(d, d->tyof[o[2]]);
            n = type_slots(d, rt);
            for (int k = 0; k < n; k++) {
                if (t->width == 32) {
                    i = emit(d, t->sign ? OP_NORM32S : OP_NORM32U);
                    i->a = dst + k; i->b = a + k;
                } else if (ft->width == 32 && op == 113) {
                    /* u32 -> 64 bits: zero-extend (slots of unsigned values already are) */
                    i = emit(d, OP_NORM32U); i->a = dst + k; i->b = a + k;
                } else mov(d, dst + k, a + k, 1);
            }
            break;
        }
        case 124: {                                                 /* Bitcast */
            dst = result(d, rt, id);
            a = S(d, o[2]); NEED(a);
            Type *t = scalar(d, rt), *ft = scalar(d, d->tyof[o[2]]);
            n = type_slots(d, rt);
            for (int k = 0; k < n; k++) {
                if (t->width == 64 && ft->width == 64) mov(d, dst + k, a + k, 1);
                else if (t->width == 32 && ft->width == 32) {
                    if (t->kind == T_FLOAT && ft->kind == T_INT) { i = emit(d, OP_BC_I2F32); i->a = dst + k; i->b = a + k; }
                    else if (t->kind == T_INT && ft->kind == T_FLOAT) {
                        i = emit(d, OP_BC_F322I); i->a = dst + k; i->b = a + k;
                        if (t->sign) { i = emit(d, OP_NORM32S); i->a = dst + k; i->b = dst + k; }
                    } else {
                        i = emit(d, t->sign ? OP_NORM32S : OP_NORM32U); i->a = dst + k; i->b = a + k;
                    }
                } else { free(fixes); free(cfixes); return fail(d, "크기가 다른 비트 바꾸기는 못 함 (%u)", t->width); }
            }
            break;
        }
        case 127: case 126: case 200: case 168: {                   /* FNegate, SNegate, Not, LogicalNot */
            dst = result(d, rt, id);
            a = S(d, o[2]); NEED(a);
            n = type_slots(d, rt);
            Type *t = scalar(d, rt);
            if (op == 127) { i = emit(d, OP_FNEGN); i->a = dst; i->b = a; i->n = (uint16_t)n; i->r = t->width == 32; break; }
            for (int k = 0; k < n; k++) {
                i = emit(d, op == 126 ? OP_SNEG : op == 200 ? OP_NOT : OP_LNOT);
                i->a = dst + k; i->b = a + k;
                if (t->kind == T_INT && t->width == 32) {
                    Ins *j = emit(d, t->sign ? OP_NORM32S : OP_NORM32U); j->a = dst + k; j->b = dst + k;
                }
            }
            break;
        }
        case 129: case 131: case 133: case 136: {                   /* float arithmetic */
            dst = result(d, rt, id);
            a = S(d, o[2]); b = S(d, o[3]);
            NEED(a); NEED(b);
            n = type_slots(d, rt);
            Type *t = scalar(d, rt);
            if (n == 1 && t->width == 64) {
                i = emit(d, op == 129 ? OP_FADD : op == 131 ? OP_FSUB : op == 133 ? OP_FMUL : OP_FDIV);
            } else {
                i = emit(d, op == 129 ? OP_FADDN : op == 131 ? OP_FSUBN : op == 133 ? OP_FMULN : OP_FDIVN);
                i->n = (uint16_t)n; i->r = t->width == 32;
            }
            i->a = dst; i->b = a; i->c = b;
            break;
        }
        case 142: {                                                 /* VectorTimesScalar */
            dst = result(d, rt, id);
            a = S(d, o[2]); b = S(d, o[3]);
            NEED(a); NEED(b);
            i = emit(d, OP_VTS); i->a = dst; i->b = a; i->c = b;
            i->n = (uint16_t)type_slots(d, rt); i->r = scalar(d, rt)->width == 32;
            break;
        }
        case 128: case 130: case 132: case 134: case 135: case 137: case 138: case 139:
        case 194: case 195: case 196: case 197: case 198: case 199: {      /* integer arithmetic */
            dst = result(d, rt, id);
            a = S(d, o[2]); b = S(d, o[3]);
            NEED(a); NEED(b);
            n = type_slots(d, rt);
            Type *t = scalar(d, rt);
            int k2 = op == 128 ? OP_IADD : op == 130 ? OP_ISUB : op == 132 ? OP_IMUL : op == 134 ? OP_UDIV
                   : op == 135 ? OP_SDIV : op == 137 ? OP_UMOD : op == 138 ? OP_SREM : op == 139 ? OP_SMOD
                   : op == 194 ? OP_SHR : op == 195 ? OP_SAR : op == 196 ? OP_SHL : op == 197 ? OP_OR
                   : op == 198 ? OP_XOR : OP_AND;
            for (int k = 0; k < n; k++) {
                i = emit(d, k2); i->a = dst + k; i->b = a + k; i->c = b + k;
                if (t->width == 32) {
                    i->r = 1;           /* 32-bit: shifts count mod 32, logical right shift of the low 32 bits */
                    Ins *j = emit(d, t->sign ? OP_NORM32S : OP_NORM32U); j->a = dst + k; j->b = dst + k;
                }
            }
            break;
        }
        case 164: case 165: case 166: case 167: case 170: case 171: case 172: case 173: case 174:
        case 175: case 176: case 177: case 178: case 179: case 180: case 181: case 182: case 183:
        case 184: case 185: case 186: case 187: case 188: case 189: case 190: case 191: {   /* comparisons */
            dst = result(d, rt, id);
            a = S(d, o[2]); b = S(d, o[3]);
            NEED(a); NEED(b);
            n = type_slots(d, rt);
            static const uint16_t map[] = {
                [164] = OP_LEQ, [165] = OP_LNE, [166] = OP_LOR, [167] = OP_LAND,
                [170] = OP_IEQ, [171] = OP_INE, [172] = OP_UGT, [173] = OP_SGT, [174] = OP_UGE,
                [175] = OP_SGE, [176] = OP_ULT, [177] = OP_SLT, [178] = OP_ULE, [179] = OP_SLE,
                [180] = OP_FEQ, [181] = OP_FUEQ, [182] = OP_FNE, [183] = OP_FUNE, [184] = OP_FLT,
                [185] = OP_FULT, [186] = OP_FGT, [187] = OP_FUGT, [188] = OP_FLE, [189] = OP_FULE,
                [190] = OP_FGE, [191] = OP_FUGE,
            };
            for (int k = 0; k < n; k++) { i = emit(d, map[op]); i->a = dst + k; i->b = a + k; i->c = b + k; }
            break;
        }
        case 169: {                                                 /* Select */
            dst = result(d, rt, id);
            a = S(d, o[2]); b = S(d, o[3]); c = S(d, o[4]);
            NEED(a); NEED(b); NEED(c);
            n = type_slots(d, rt);
            int scalar_cond = type_slots(d, d->tyof[o[2]]) == 1;
            for (int k = 0; k < n; k++) {
                i = emit(d, OP_SEL); i->a = dst + k; i->b = a + (scalar_cond ? 0 : k); i->c = b + k; i->d = c + k;
            }
            break;
        }
        case 12: {                                                  /* ExtInst (GLSL.std.450) */
            dst = result(d, rt, id);
            if ((int)o[2] != d->glsl) { free(fixes); free(cfixes); return fail(d, "모르는 확장 명령 모음 (%u)", o[2]); }
            uint32_t which = o[3];
            int x = wc > 5 ? S(d, o[4]) : 0, y = wc > 6 ? S(d, o[5]) : 0, z = wc > 7 ? S(d, o[6]) : 0;
            NEED(x); NEED(y); NEED(z);
            switch (which) {
            case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 13:
            case 14: case 15: case 16: case 17: case 18: case 25: case 26: case 27: case 28: case 29:
            case 30: case 31: case 32: case 37: case 38: case 39: case 40: case 41: case 42: case 43:
            case 44: case 45: case 46: case 48:
                break;
            default:
                free(fixes); free(cfixes);
                return fail(d, "GPU 확장 명령 %u 은 아직 못 함", which);
            }
            n = type_slots(d, rt);
            Type *t = scalar(d, rt);
            /* Per component; a scalar argument (y of mix, edge of step) is spread. */
            int ny = wc > 6 ? type_slots(d, d->tyof[o[5]]) : 1, nz = wc > 7 ? type_slots(d, d->tyof[o[6]]) : 1;
            for (int k = 0; k < n; k++) {
                i = emit(d, OP_EXT);
                i->a = dst + k; i->b = x + k; i->c = y + (ny > 1 ? k : 0); i->d = z + (nz > 1 ? k : 0);
                i->e = (int32_t)which; i->r = t->kind == T_FLOAT && t->width == 32;
                i->n = t->kind == T_INT;
            }
            break;
        }
        default:
            free(fixes); free(cfixes);
            return fail(d, "GPU 명령 %u 은 아직 못 함", op);
        }
        (void)cur_fn;
        p += wc;
    }

    /* Resolve jumps and calls. */
    for (int k = 0; k < nfix; k++) {
        int32_t t = fixes[k].label < B ? d->label[fixes[k].label] : -1;
        if (t < 0) { free(fixes); free(cfixes); return fail(d, "없는 곳으로 건너뜀 (%u)", fixes[k].label); }
        Ins *i = &d->ins[fixes[k].ins];
        if (fixes[k].which == 2) i->c = t;
        else if (fixes[k].which == 1) i->b = t;
        else i->a = t;
    }
    for (int k = 0; k < ncfix; k++) {
        int32_t t = d->fentry[cfixes[k].fn];
        if (t < 0) { free(fixes); free(cfixes); return fail(d, "부를 함수가 없음 (%u)", cfixes[k].fn); }
        d->ins[cfixes[k].ins].a = t;
    }
    free(fixes);
    free(cfixes);
    int e = d->fentry[entry_fn];
    if (e < 0) return fail(d, "진입점 함수가 없음 (%u)", entry_fn);
    emit(d, OP_END);
    return e;
#undef NEED
#undef FIX
}

static Prog *program(const uint64_t *blob, long line)
{
    pthread_mutex_lock(&progs_lock);
    for (int k = 0; k < nprogs; k++)
        if (progs[k].code == blob) { pthread_mutex_unlock(&progs_lock); return &progs[k]; }
    if (nprogs == 32) { pthread_mutex_unlock(&progs_lock); gerr(line, "GPU 로 돌리는 함수가 너무 많음 (32개까지)"); }
    Dec d;
    memset(&d, 0, sizeof d);
    d.w = (const uint32_t *)(blob + 1);
    d.nw = (uint32_t)blob[0];
    int entry = decode(&d);
    free(d.ty); free(d.slot); free(d.tyof); free(d.isconst); free(d.buffer);
    free(d.label); free(d.fentry); free(d.binding); free(d.builtin_gid);
    if (entry < 0) {
        pthread_mutex_unlock(&progs_lock);
        char m[240];
        snprintf(m, sizeof m, "GPU 셰이더를 CPU 로 돌릴 수 없음: %s", d.err);
        free(d.ins); free(d.slots0);
        gerr(line, m);
    }
    Prog *p = &progs[nprogs];
    p->code = blob;
    p->ins = d.ins;
    p->nins = d.nins;
    p->slots0 = d.slots0;
    p->nslots = d.nslots;
    p->entry = entry;
    p->maxdepth = 64;
    nprogs++;
    pthread_mutex_unlock(&progs_lock);
    return p;
}

/* ------------------------------------------------------------- running */

typedef struct {
    Prog *p;
    uint8_t *buf[3];
    size_t len[3];              /* bytes */
    long n;
    long next;                  /* the next chunk to take */
    long chunk;
    const char *err;            /* first runtime error */
} Job;

static inline double r32(double x) { return (double)(float)x; }

static double ext(int which, double x, double y, double z)
{
    switch (which) {
    case 1: return round(x);
    case 2: return nearbyint(x);
    case 3: return trunc(x);
    case 4: return fabs(x);
    case 6: return x > 0 ? 1.0 : x < 0 ? -1.0 : 0.0;
    case 8: return floor(x);
    case 9: return ceil(x);
    case 10: return x - floor(x);
    case 13: return sin(x);
    case 14: return cos(x);
    case 15: return tan(x);
    case 16: return asin(x);
    case 17: return acos(x);
    case 18: return atan(x);
    case 25: return atan2(x, y);
    case 26: return pow(x, y);
    case 27: return exp(x);
    case 28: return log(x);
    case 29: return exp2(x);
    case 30: return log2(x);
    case 31: return sqrt(x);
    case 32: return 1.0 / sqrt(x);
    case 37: return fmin(x, y);
    case 40: return fmax(x, y);
    case 43: return fmin(fmax(x, y), z);
    case 46: return x * (1.0 - z) + y * z;
    case 48: return x < y ? 0.0 : 1.0;          /* Step(edge = x, x = y) */
    }
    return 0;
}

static int64_t exti(int which, int64_t x, int64_t y, int64_t z)
{
    switch (which) {
    case 5: return x < 0 ? (int64_t)(0 - (uint64_t)x) : x;
    case 7: return x > 0 ? 1 : x < 0 ? -1 : 0;
    case 38: return (uint64_t)x < (uint64_t)y ? x : y;
    case 39: return x < y ? x : y;
    case 41: return (uint64_t)x > (uint64_t)y ? x : y;
    case 42: return x > y ? x : y;
    case 44: { uint64_t v = (uint64_t)x > (uint64_t)y ? (uint64_t)x : (uint64_t)y; return (int64_t)(v < (uint64_t)z ? v : (uint64_t)z); }
    case 45: { int64_t v = x > y ? x : y; return v < z ? v : z; }
    }
    return 0;
}

/* double -> int64 the way hardware does it for values in range; out of
 * range (undefined in SPIR-V) gives the nearest end instead of trapping. */
static inline int64_t f2i(double x)
{
    if (x != x) return 0;
    if (x >= 9223372036854775807.0) return INT64_MAX;
    if (x <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)x;
}
static inline uint64_t f2u(double x)
{
    if (!(x > 0)) return 0;
    if (x >= 18446744073709551615.0) return UINT64_MAX;
    return (uint64_t)x;
}

#define D(s) (*(double *)&R[s])

/* Run invocations [from, to) of the program.  Returns NULL or an error. */
static const char *run(Job *job, int64_t *R, int32_t (*stack)[3], long from, long to)
{
    static void *const labels[OP_COUNT] = {
        [OP_END] = &&L_END, [OP_MOV] = &&L_MOV, [OP_MOV1] = &&L_MOV1, [OP_LDGID] = &&L_LDGID,
        [OP_AC] = &&L_AC, [OP_LD64] = &&L_LD64, [OP_LDI32S] = &&L_LDI32S, [OP_LDI32U] = &&L_LDI32U,
        [OP_LDF32] = &&L_LDF32, [OP_ST64] = &&L_ST64, [OP_STI32] = &&L_STI32, [OP_STF32] = &&L_STF32,
        [OP_FADD] = &&L_FADD, [OP_FSUB] = &&L_FSUB, [OP_FMUL] = &&L_FMUL, [OP_FDIV] = &&L_FDIV,
        [OP_FADDN] = &&L_FADDN, [OP_FSUBN] = &&L_FSUBN, [OP_FMULN] = &&L_FMULN, [OP_FDIVN] = &&L_FDIVN,
        [OP_FNEGN] = &&L_FNEGN, [OP_VTS] = &&L_VTS,
        [OP_IADD] = &&L_IADD, [OP_ISUB] = &&L_ISUB, [OP_IMUL] = &&L_IMUL, [OP_SDIV] = &&L_SDIV,
        [OP_SREM] = &&L_SREM, [OP_SMOD] = &&L_SMOD, [OP_UDIV] = &&L_UDIV, [OP_UMOD] = &&L_UMOD,
        [OP_AND] = &&L_AND, [OP_OR] = &&L_OR, [OP_XOR] = &&L_XOR, [OP_SHL] = &&L_SHL,
        [OP_SAR] = &&L_SAR, [OP_SHR] = &&L_SHR, [OP_NOT] = &&L_NOT, [OP_SNEG] = &&L_SNEG,
        [OP_NORM32S] = &&L_NORM32S, [OP_NORM32U] = &&L_NORM32U,
        [OP_IEQ] = &&L_IEQ, [OP_INE] = &&L_INE, [OP_SLT] = &&L_SLT, [OP_SGT] = &&L_SGT,
        [OP_SLE] = &&L_SLE, [OP_SGE] = &&L_SGE, [OP_ULT] = &&L_ULT, [OP_UGT] = &&L_UGT,
        [OP_ULE] = &&L_ULE, [OP_UGE] = &&L_UGE,
        [OP_FEQ] = &&L_FEQ, [OP_FNE] = &&L_FNE, [OP_FLT] = &&L_FLT, [OP_FGT] = &&L_FGT,
        [OP_FLE] = &&L_FLE, [OP_FGE] = &&L_FGE, [OP_FUEQ] = &&L_FUEQ, [OP_FUNE] = &&L_FUNE,
        [OP_FULT] = &&L_FULT, [OP_FUGT] = &&L_FUGT, [OP_FULE] = &&L_FULE, [OP_FUGE] = &&L_FUGE,
        [OP_LAND] = &&L_LAND, [OP_LOR] = &&L_LOR, [OP_LNOT] = &&L_LNOT, [OP_LEQ] = &&L_LEQ,
        [OP_LNE] = &&L_LNE, [OP_SEL] = &&L_SEL,
        [OP_FTOS] = &&L_FTOS, [OP_FTOU] = &&L_FTOU, [OP_STOF] = &&L_STOF, [OP_UTOF] = &&L_UTOF,
        [OP_FCONV] = &&L_FCONV, [OP_BC_I2F32] = &&L_BC_I2F32, [OP_BC_F322I] = &&L_BC_F322I,
        [OP_EXT] = &&L_EXT, [OP_JMP] = &&L_JMP, [OP_BR] = &&L_BR, [OP_CALL] = &&L_CALL,
        [OP_RET] = &&L_RET, [OP_RETV] = &&L_RETV,
    };
    Prog *p = job->p;
    const Ins *code = p->ins, *ip;
    int sp;
    uint8_t *const *buf = job->buf;
    const size_t *len = job->len;
    long gid;
#define NEXT goto *labels[(++ip)->op]
#define JUMP(t) do { ip = code + (t); goto *labels[ip->op]; } while (0)

    for (gid = from; gid < to; gid++) {
        sp = 0;
        ip = code + p->entry;
        goto *labels[ip->op];

    L_MOV: memcpy(&R[ip->a], &R[ip->b], (size_t)ip->n * 8); NEXT;
    L_MOV1: R[ip->a] = R[ip->b]; NEXT;
    L_LDGID: R[ip->a] = gid; R[ip->a + 1] = 0; R[ip->a + 2] = 0; NEXT;
    L_AC: {
        uint64_t idx = (uint64_t)R[ip->c];
        int sh = ip->d;
        /* out of the buffer: the first element (robust access, never a crash) */
        if (idx >= len[ip->b] >> sh) idx = 0;
        R[ip->a] = (int64_t)(uintptr_t)(buf[ip->b] + (idx << sh));
        NEXT;
    }
    L_LD64: memcpy(&R[ip->a], (void *)(uintptr_t)R[ip->b], 8); NEXT;
    L_LDI32S: { int32_t v; memcpy(&v, (void *)(uintptr_t)R[ip->b], 4); R[ip->a] = v; NEXT; }
    L_LDI32U: { uint32_t v; memcpy(&v, (void *)(uintptr_t)R[ip->b], 4); R[ip->a] = v; NEXT; }
    L_LDF32: { float v; memcpy(&v, (void *)(uintptr_t)R[ip->b], 4); D(ip->a) = v; NEXT; }
    L_ST64: memcpy((void *)(uintptr_t)R[ip->a], &R[ip->b], 8); NEXT;
    L_STI32: { uint32_t v = (uint32_t)R[ip->b]; memcpy((void *)(uintptr_t)R[ip->a], &v, 4); NEXT; }
    L_STF32: { float v = (float)D(ip->b); memcpy((void *)(uintptr_t)R[ip->a], &v, 4); NEXT; }

    L_FADD: D(ip->a) = D(ip->b) + D(ip->c); NEXT;
    L_FSUB: D(ip->a) = D(ip->b) - D(ip->c); NEXT;
    L_FMUL: D(ip->a) = D(ip->b) * D(ip->c); NEXT;
    L_FDIV: D(ip->a) = D(ip->b) / D(ip->c); NEXT;
#define FLOOP(expr) do { \
        int n_ = ip->n; double *o_ = &D(ip->a), *x_ = &D(ip->b), *y_ = &D(ip->c); \
        double t_[8]; \
        for (int k = 0; k < n_; k++) t_[k] = (expr); \
        if (ip->r) for (int k = 0; k < n_; k++) t_[k] = r32(t_[k]); \
        for (int k = 0; k < n_; k++) o_[k] = t_[k]; \
        (void)x_; (void)y_; } while (0)
    L_FADDN: FLOOP(x_[k] + y_[k]); NEXT;
    L_FSUBN: FLOOP(x_[k] - y_[k]); NEXT;
    L_FMULN: FLOOP(x_[k] * y_[k]); NEXT;
    L_FDIVN: FLOOP(x_[k] / y_[k]); NEXT;
    L_FNEGN: FLOOP(-x_[k]); NEXT;
    L_VTS: FLOOP(x_[k] * y_[0]); NEXT;

    L_IADD: R[ip->a] = (int64_t)((uint64_t)R[ip->b] + (uint64_t)R[ip->c]); NEXT;
    L_ISUB: R[ip->a] = (int64_t)((uint64_t)R[ip->b] - (uint64_t)R[ip->c]); NEXT;
    L_IMUL: R[ip->a] = (int64_t)((uint64_t)R[ip->b] * (uint64_t)R[ip->c]); NEXT;
    L_SDIV: {
        int64_t x = R[ip->b], y = R[ip->c];
        R[ip->a] = y == 0 ? 0 : (y == -1 ? (int64_t)(0 - (uint64_t)x) : x / y);
        NEXT;
    }
    L_SREM: {
        int64_t x = R[ip->b], y = R[ip->c];
        R[ip->a] = (y == 0 || y == -1) ? 0 : x % y;
        NEXT;
    }
    L_SMOD: {
        int64_t x = R[ip->b], y = R[ip->c];
        int64_t m = (y == 0 || y == -1) ? 0 : x % y;
        if (m != 0 && ((m < 0) != (y < 0))) m += y;
        R[ip->a] = m;
        NEXT;
    }
    L_UDIV: { uint64_t y = (uint64_t)R[ip->c]; R[ip->a] = y ? (int64_t)((uint64_t)R[ip->b] / y) : 0; NEXT; }
    L_UMOD: { uint64_t y = (uint64_t)R[ip->c]; R[ip->a] = y ? (int64_t)((uint64_t)R[ip->b] % y) : 0; NEXT; }
    L_AND: R[ip->a] = R[ip->b] & R[ip->c]; NEXT;
    L_OR: R[ip->a] = R[ip->b] | R[ip->c]; NEXT;
    L_XOR: R[ip->a] = R[ip->b] ^ R[ip->c]; NEXT;
    L_SHL: R[ip->a] = (int64_t)((uint64_t)R[ip->b] << (R[ip->c] & (ip->r ? 31 : 63))); NEXT;
    L_SAR: R[ip->a] = R[ip->b] >> (R[ip->c] & (ip->r ? 31 : 63)); NEXT;
    L_SHR:
        if (ip->r) R[ip->a] = (int64_t)((uint32_t)R[ip->b] >> (R[ip->c] & 31));
        else R[ip->a] = (int64_t)((uint64_t)R[ip->b] >> (R[ip->c] & 63));
        NEXT;
    L_NOT: R[ip->a] = ~R[ip->b]; NEXT;
    L_SNEG: R[ip->a] = (int64_t)(0 - (uint64_t)R[ip->b]); NEXT;
    L_NORM32S: R[ip->a] = (int32_t)R[ip->b]; NEXT;
    L_NORM32U: R[ip->a] = (uint32_t)R[ip->b]; NEXT;

    L_IEQ: R[ip->a] = R[ip->b] == R[ip->c]; NEXT;
    L_INE: R[ip->a] = R[ip->b] != R[ip->c]; NEXT;
    L_SLT: R[ip->a] = R[ip->b] < R[ip->c]; NEXT;
    L_SGT: R[ip->a] = R[ip->b] > R[ip->c]; NEXT;
    L_SLE: R[ip->a] = R[ip->b] <= R[ip->c]; NEXT;
    L_SGE: R[ip->a] = R[ip->b] >= R[ip->c]; NEXT;
    L_ULT: R[ip->a] = (uint64_t)R[ip->b] < (uint64_t)R[ip->c]; NEXT;
    L_UGT: R[ip->a] = (uint64_t)R[ip->b] > (uint64_t)R[ip->c]; NEXT;
    L_ULE: R[ip->a] = (uint64_t)R[ip->b] <= (uint64_t)R[ip->c]; NEXT;
    L_UGE: R[ip->a] = (uint64_t)R[ip->b] >= (uint64_t)R[ip->c]; NEXT;
    L_FEQ: R[ip->a] = D(ip->b) == D(ip->c); NEXT;
    L_FNE: { double x = D(ip->b), y = D(ip->c); R[ip->a] = x == x && y == y && x != y; NEXT; }
    L_FLT: R[ip->a] = D(ip->b) < D(ip->c); NEXT;
    L_FGT: R[ip->a] = D(ip->b) > D(ip->c); NEXT;
    L_FLE: R[ip->a] = D(ip->b) <= D(ip->c); NEXT;
    L_FGE: R[ip->a] = D(ip->b) >= D(ip->c); NEXT;
    L_FUEQ: R[ip->a] = !(D(ip->b) != D(ip->c)); NEXT;
    L_FUNE: R[ip->a] = D(ip->b) != D(ip->c); NEXT;
    L_FULT: R[ip->a] = !(D(ip->b) >= D(ip->c)); NEXT;
    L_FUGT: R[ip->a] = !(D(ip->b) <= D(ip->c)); NEXT;
    L_FULE: R[ip->a] = !(D(ip->b) > D(ip->c)); NEXT;
    L_FUGE: R[ip->a] = !(D(ip->b) < D(ip->c)); NEXT;
    L_LAND: R[ip->a] = R[ip->b] && R[ip->c]; NEXT;
    L_LOR: R[ip->a] = R[ip->b] || R[ip->c]; NEXT;
    L_LNOT: R[ip->a] = !R[ip->b]; NEXT;
    L_LEQ: R[ip->a] = !R[ip->b] == !R[ip->c]; NEXT;
    L_LNE: R[ip->a] = !R[ip->b] != !R[ip->c]; NEXT;
    L_SEL: R[ip->a] = R[ip->b] ? R[ip->c] : R[ip->d]; NEXT;

    L_FTOS: R[ip->a] = f2i(D(ip->b)); NEXT;
    L_FTOU: R[ip->a] = (int64_t)f2u(D(ip->b)); NEXT;
    L_STOF: D(ip->a) = ip->r ? (double)(float)R[ip->b] : (double)R[ip->b]; NEXT;
    L_UTOF: D(ip->a) = ip->r ? (double)(float)(uint64_t)R[ip->b] : (double)(uint64_t)R[ip->b]; NEXT;
    L_FCONV: D(ip->a) = ip->r ? r32(D(ip->b)) : D(ip->b); NEXT;
    L_BC_I2F32: { uint32_t u = (uint32_t)R[ip->b]; float f; memcpy(&f, &u, 4); D(ip->a) = f; NEXT; }
    L_BC_F322I: { float f = (float)D(ip->b); uint32_t u; memcpy(&u, &f, 4); R[ip->a] = u; NEXT; }
    L_EXT:
        if (ip->n) R[ip->a] = exti(ip->e, R[ip->b], R[ip->c], R[ip->d]);
        else {
            double v = ext(ip->e, D(ip->b), D(ip->c), D(ip->d));
            D(ip->a) = ip->r ? r32(v) : v;
        }
        NEXT;

    L_JMP: JUMP(ip->a);
    L_BR: JUMP(R[ip->a] ? ip->b : ip->c);
    L_CALL:
        if (sp == p->maxdepth) return "GPU 함수 부르기가 너무 깊음";
        stack[sp][0] = (int32_t)(ip - code) + 1;
        stack[sp][1] = ip->b;
        stack[sp][2] = ip->n;
        sp++;
        JUMP(ip->a);
    L_RETV:
        if (sp == 0) goto L_END;
        sp--;
        memcpy(&R[stack[sp][1]], &R[ip->a], (size_t)stack[sp][2] * 8);
        JUMP(stack[sp][0]);
    L_RET:
        if (sp == 0) goto L_END;
        sp--;
        JUMP(stack[sp][0]);
    L_END:;
    }
    return NULL;
#undef NEXT
#undef JUMP
}

static void *worker(void *arg)
{
    Job *job = arg;
    Prog *p = job->p;
    int64_t *R = malloc((size_t)p->nslots * 8);
    int32_t (*stack)[3] = malloc((size_t)p->maxdepth * sizeof *stack);
    if (!R || !stack) {
        free(R); free(stack);
        __atomic_store_n(&job->err, "GPU(CPU) 를 돌릴 메모리가 모자람", __ATOMIC_RELAXED);
        return NULL;
    }
    memcpy(R, p->slots0, (size_t)p->nslots * 8);
    for (;;) {
        long from = __atomic_fetch_add(&job->next, job->chunk, __ATOMIC_RELAXED);
        if (from >= job->n || __atomic_load_n(&job->err, __ATOMIC_RELAXED)) break;
        long to = from + job->chunk < job->n ? from + job->chunk : job->n;
        const char *e = run(job, R, stack, from, to);
        if (e) { __atomic_store_n(&job->err, e, __ATOMIC_RELAXED); break; }
    }
    free(R);
    free(stack);
    return NULL;
}

static int nthreads(void)
{
    const char *e = getenv("HAN_GPU_THREADS");
    long t = e && *e ? atol(e) : sysconf(_SC_NPROCESSORS_ONLN);
    if (t < 1) t = 1;
    if (t > 64) t = 64;
    return (int)t;
}

/* Buffers kept between calls (games call this every frame). */
typedef struct { uint8_t *p; size_t cap; } Keep;
static Keep keepIn, keepOut, keepData;
static uint8_t *ensure(Keep *k, size_t size, long line)
{
    if (size < 64) size = 64;
    if (k->cap >= size) return k->p;
    size_t cap = k->cap ? k->cap : 4096;
    while (cap < size) cap *= 2;
    free(k->p);
    k->p = malloc(cap);
    if (!k->p) { k->cap = 0; gerr(line, "GPU 버퍼를 잡을 메모리가 모자람"); }
    k->cap = cap;
    return k->p;
}

static uint32_t toF32(int64_t bits)
{
    double d; float f; uint32_t u;
    memcpy(&d, &bits, 8); f = (float)d; memcpy(&u, &f, 4);
    return u;
}
static int64_t fromF32(uint32_t u)
{
    float f; double d; int64_t bits;
    memcpy(&f, &u, 4); d = (double)f; memcpy(&bits, &d, 8);
    return bits;
}

void *__han_gpu_run(const uint64_t *blob, long n, long *args, long *data, long info, long line)
{
    long nparams = info & 255, flags = info >> 8;
    int f32 = (flags & 1) != 0;
    int draw = (flags & 32) != 0;
    if (draw) {
        if (!__han_wdims) gerr(line, "'그려내다' 는 창을 연 뒤에 쓸 수 있음 (창 640과 480을 열다.)");
        long dm = __han_wdims(line);
        n = (dm >> 32) * (dm & 0xffffffff);
    }
    long argc = args[0];
    long *argv = (long *)args[2];
    if (argc != nparams) {
        char m[200];
        snprintf(m, sizeof m, "GPU 함수는 번호 말고 인자 %ld개를 받는데 인자목록에 %ld개가 있음", nparams, argc);
        gerr(line, m);
    }
    if (n < 0) gerr(line, "GPU 로 돌릴 개수가 음수임");
    if (n == 0) return draw ? 0 : __han_lnew(1);
    if (n > 0x7fffffffL) gerr(line, "GPU 로 한 번에 돌릴 수 있는 개수는 2147483647개까지");
    Prog *p = program(blob, line);

    long dlen = (flags & 8) ? data[0] : 0;
    long *dvals = (flags & 8) ? (long *)data[2] : NULL;
    int dsmall = (flags & 16) && f32;
    Job job;
    memset(&job, 0, sizeof job);
    job.p = p;
    job.n = n;
    job.len[0] = (size_t)(8 * (2 + argc));
    job.len[1] = (size_t)(8 * n);
    job.len[2] = (size_t)((dlen > 0 ? dlen : 1) * (dsmall ? 4 : 8));
    job.buf[0] = ensure(&keepIn, job.len[0], line);
    job.buf[1] = ensure(&keepOut, job.len[1], line);
    job.buf[2] = ensure(&keepData, job.len[2], line);
    int64_t *in = (int64_t *)job.buf[0];
    in[0] = n;
    for (long k = 0; k < argc; k++) in[1 + k] = (f32 && (flags & 4)) ? (int64_t)toF32(argv[k]) : argv[k];
    in[1 + argc] = dlen;
    if (dsmall) for (long k = 0; k < dlen; k++) ((uint32_t *)job.buf[2])[k] = toF32(dvals[k]);
    else if (dlen > 0) memcpy(job.buf[2], dvals, (size_t)dlen * 8);
    else memset(job.buf[2], 0, 8);

    int nt = nthreads();
    if (nt > n) nt = (int)n;
    job.chunk = n / ((long)nt * 16);
    if (job.chunk < 16) job.chunk = 16;
    if (job.chunk > 4096) job.chunk = 4096;
    pthread_t th[64];
    int started = 0;
    for (int k = 1; k < nt; k++) {
        if (pthread_create(&th[started], NULL, worker, &job) != 0) break;
        started++;
    }
    worker(&job);
    for (int k = 0; k < started; k++) pthread_join(th[k], NULL);
    if (job.err) gerr(line, job.err);

    int64_t *outp = (int64_t *)job.buf[1];
    if (draw) {
        __han_wblit64(outp, n, line);
        return 0;
    }
    long *res = __han_lnew(n);
    if (f32 && (flags & 2)) {
        int64_t *dd = (int64_t *)res[2];
        for (long k = 0; k < n; k++) dd[k] = fromF32((uint32_t)outp[k]);
    } else memcpy((void *)res[2], outp, (size_t)n * 8);
    res[0] = n;
    return res;
}
