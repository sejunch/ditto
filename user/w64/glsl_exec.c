/*
 * glsl_exec.c: runs a linked program's scalar code on GLSL_LANES lanes.
 *
 * Every register holds one float per lane, so each operation is a short
 * loop over the lanes that the C compiler turns into vector instructions.
 * The lanes are four 2x2 blocks of pixels in a fragment program (lane
 * 4q + 2y + x), which is all dFdx, dFdy and the texture level need.
 *
 * SPDX-License-Identifier: MIT
 */
#include "glsl_int.h"

#include <stdlib.h>
#include <string.h>

struct glsl_exec {
    glsl_reg *R;
    int cap;
    const struct stage_code *s;
    glsl_sample_fn fn;
    void *user;
};

#define LANES for (int l = 0; l < GLSL_LANES; l++)

glsl_exec *glsl_exec_new(void)
{
    return calloc(1, sizeof(glsl_exec));
}

void glsl_exec_free(glsl_exec *e)
{
    if (!e)
        return;
    free(e->R);
    free(e);
}

static void fill(glsl_reg r, float v)
{
    LANES r[l] = v;
}

void glsl_bind(glsl_exec *e, glsl_prog *p, int stage, glsl_sample_fn fn, void *user)
{
    const struct stage_code *s = &p->st[stage];
    if (s->nregs > e->cap) {
        int cap = s->nregs + 64;
        glsl_reg *r = aligned_alloc(64, (size_t)cap * sizeof(glsl_reg));
        if (!r)
            abort();
        memset(r, 0, (size_t)cap * sizeof(glsl_reg));
        free(e->R);
        e->R = r;
        e->cap = cap;
    }
    e->s = s;
    e->fn = fn;
    e->user = user;
    for (int i = 0; i < s->nconst; i++)
        fill(e->R[i], s->konst[i]);
    for (int i = 0; i < p->nuniform_slots; i++)
        fill(e->R[s->ubase + i], p->store[i]);
}

glsl_reg *glsl_in(glsl_exec *e) { return e->R + e->s->inbase; }
glsl_reg *glsl_out(glsl_exec *e) { return e->R + e->s->outbase; }

static int index_of(float f, int n)
{
    if (!(f > 0))          /* also NaN */
        return 0;
    if (f >= (float)(n - 1))
        return n - 1;
    return (int)f;
}

void glsl_run(glsl_exec *e)
{
    const struct stage_code *s = e->s;
    const ins *code = s->code;
    glsl_reg *R = e->R;
    long back = 0;
    int pc = 0;
    for (;;) {
        const ins *x = &code[pc++];
        /* operands that are not registers (counts, NOREG) point at register 0 */
        int cap = e->cap;
        float *d = R[(unsigned)x->d < (unsigned)cap ? x->d : 0];
        float *a = R[(unsigned)x->a < (unsigned)cap ? x->a : 0];
        float *b = R[(unsigned)x->b < (unsigned)cap ? x->b : 0];
        float *c = R[(unsigned)x->c < (unsigned)cap ? x->c : 0];
        switch (x->op) {
        case I_END:
            return;
        case I_MOV: LANES d[l] = a[l]; break;
        case I_ADD: LANES d[l] = a[l] + b[l]; break;
        case I_SUB: LANES d[l] = a[l] - b[l]; break;
        case I_MUL: LANES d[l] = a[l] * b[l]; break;
        case I_DIV: LANES d[l] = a[l] / b[l]; break;
        case I_MAD: LANES d[l] = a[l] * b[l] + c[l]; break;
        case I_NEG: LANES d[l] = -a[l]; break;
        case I_ABS: LANES d[l] = fabsf(a[l]); break;
        case I_FLOOR: LANES d[l] = floorf(a[l]); break;
        case I_FRACT: LANES d[l] = a[l] - floorf(a[l]); break;
        case I_MIN: LANES d[l] = b[l] < a[l] ? b[l] : a[l]; break;
        case I_MAX: LANES d[l] = a[l] < b[l] ? b[l] : a[l]; break;
        case I_RSQ: LANES d[l] = 1.0f / sqrtf(a[l]); break;
        case I_SQRT: LANES d[l] = sqrtf(a[l]); break;
        case I_SLT: LANES d[l] = a[l] < b[l]; break;
        case I_SLE: LANES d[l] = a[l] <= b[l]; break;
        case I_SEQ: LANES d[l] = a[l] == b[l]; break;
        case I_SNE: LANES d[l] = a[l] != b[l]; break;
        case I_SEL: LANES d[l] = a[l] != 0 ? b[l] : c[l]; break;
        case I_ANDN: LANES d[l] = b[l] == 0 ? a[l] : 0; break;
        case I_NOT: LANES d[l] = a[l] == 0; break;
        case I_DDX: case I_DDY: {
            float t[GLSL_LANES];
            for (int q = 0; q < GLSL_LANES; q += 4) {
                if (x->op == I_DDX) {
                    t[q] = t[q + 1] = a[q + 1] - a[q];
                    t[q + 2] = t[q + 3] = a[q + 3] - a[q + 2];
                } else {
                    t[q] = t[q + 2] = a[q + 2] - a[q];
                    t[q + 1] = t[q + 3] = a[q + 3] - a[q + 1];
                }
            }
            memcpy(d, t, sizeof t);
            break;
        }
        case I_LDX: {
            int n = x->c, step = x->e;
            LANES d[l] = R[x->a + index_of(b[l], n) * step][l];
            break;
        }
        case I_STX: {
            int n = x->f, step = x->e;
            LANES if (c[l] != 0) R[x->d + index_of(b[l], n) * step][l] = a[l];
            break;
        }
        case I_TEX: {
            int unit = (int)a[0];
            int kind = x->e & 15;
            unsigned flags = (unsigned)x->e >> 4;
            e->fn(e->user, unit, kind, flags, &R[x->b], x->c >= 0 ? R[x->c] : NULL, &R[x->d]);
            break;
        }
        case I_JMP:
            if (x->d < pc && ++back > 1000000)
                break;      /* a loop that never ends: fall out of it */
            pc = x->d;
            break;
        case I_JNONE: {
            bool none = true;
            LANES none &= a[l] == 0;
            if (none) {
                if (x->d < pc && ++back > 1000000)
                    break;
                pc = x->d;
            }
            break;
        }
        case I_JANY: {
            bool some = false;
            LANES some |= a[l] != 0;
            if (some) {
                if (x->d < pc && ++back > 1000000)
                    break;
                pc = x->d;
            }
            break;
        }
        default: {
            int op = x->op;
            LANES d[l] = glsl_op(op, a[l], b[l], c[l]);
        }
        }
    }
}
