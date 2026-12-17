/*
 * glsl_link.c: one vertex and one fragment shader made into a program.
 *
 * glsl_gen.c turns each stage into scalar code with as many working
 * registers as it likes.  Here the code is cleaned and laid out to run:
 * operations whose results nobody reads are removed (repeatedly, since
 * each removal can make more dead), the varyings the fragment shader
 * really reads decide what the vertex shader has to write, attributes
 * get their locations, uniforms their locations for glGetUniformLocation,
 * and the working registers are packed by linear scan over their live
 * ranges, so a long shader runs in a register file that fits in cache.
 *
 * SPDX-License-Identifier: MIT
 */
#include "glsl_gen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- reading what an operation reads and writes ---------- */

typedef struct rw {
    int use[64]; int nuse;
    int def[8]; int ndef;
    bool kills;               /* the defs are written whole (not under a lane mask or index) */
    int stx_base, stx_n, stx_step;   /* STX: the floats it may write */
    int ldx_base, ldx_n, ldx_step;   /* LDX: the floats it may read */
} rw;

static void rw_of(const ins *x, rw *r)
{
    r->nuse = r->ndef = 0;
    r->kills = true;
    r->stx_n = r->ldx_n = 0;
    switch (x->op) {
    case I_END: case I_JMP:
        return;
    case I_JNONE: case I_JANY:
        r->use[r->nuse++] = x->a;
        return;
    case I_LDX:
        r->use[r->nuse++] = x->b;
        r->ldx_base = x->a;
        r->ldx_n = x->c;
        r->ldx_step = x->e;
        r->def[r->ndef++] = x->d;
        return;
    case I_STX:
        r->use[r->nuse++] = x->a;
        r->use[r->nuse++] = x->b;
        r->use[r->nuse++] = x->c;
        r->stx_base = x->d;
        r->stx_n = x->f;
        r->stx_step = x->e;
        r->kills = false;
        return;
    case I_TEX:
        r->use[r->nuse++] = x->a;
        for (int i = 0; i < x->f && i < 8; i++)
            r->use[r->nuse++] = x->b + i;
        if (x->c != NOREG)
            r->use[r->nuse++] = x->c;
        for (int i = 0; i < 4; i++)
            r->def[r->ndef++] = x->d + i;
        return;
    }
    int n = glsl_nsrc(x->op);
    r->use[r->nuse++] = x->a;
    if (n > 1)
        r->use[r->nuse++] = x->b;
    if (n > 2)
        r->use[r->nuse++] = x->c;
    r->def[r->ndef++] = x->d;
}

static bool is_jump(int op) { return op == I_JMP || op == I_JNONE || op == I_JANY; }

/* side effects: never removed */
static bool keep(const ins *x)
{
    if (is_jump(x->op) || x->op == I_END)
        return true;
    if (x->op == I_STX)
        return false;
    int k = RK(x->d);
    return k == RK_O || k == RK_VO;
}

/* ---------- liveness over working and memory registers ---------- */

typedef struct flow {
    ins *code; int n;
    int nt, nm, nbits, words;
    int nb;
    int *bstart;              /* block b is [bstart[b], bstart[b+1]) */
    int *blockof;
    int succ[2];
    unsigned long *in, *out;  /* nb * words each */
    bool *dead;
} flow;

static int bit_of(const flow *f, int r)
{
    if (r == NOREG)
        return -1;
    if (RK(r) == RK_T)
        return RI(r) < f->nt ? RI(r) : -1;
    if (RK(r) == RK_M)
        return RI(r) < f->nm ? f->nt + RI(r) : -1;
    return -1;
}

#define BW (8 * (int)sizeof(unsigned long))
static void bset(unsigned long *s, int b) { if (b >= 0) s[b / BW] |= 1UL << (b % BW); }
static void bclr(unsigned long *s, int b) { if (b >= 0) s[b / BW] &= ~(1UL << (b % BW)); }
static bool btest(const unsigned long *s, int b) { return b >= 0 && (s[b / BW] >> (b % BW)) & 1; }

static void blocks(flow *f)
{
    bool *lead = calloc(f->n + 1, 1);
    lead[0] = true;
    for (int i = 0; i < f->n; i++)
        if (is_jump(f->code[i].op) || f->code[i].op == I_END) {
            if (f->code[i].op != I_END)
                lead[f->code[i].d] = true;
            lead[i + 1] = true;
        }
    f->nb = 0;
    for (int i = 0; i < f->n; i++)
        f->nb += lead[i];
    f->bstart = malloc((f->nb + 1) * sizeof(int));
    f->blockof = malloc((f->n + 1) * sizeof(int));
    int b = -1;
    for (int i = 0; i < f->n; i++) {
        if (lead[i])
            f->bstart[++b] = i;
        f->blockof[i] = b;
    }
    f->bstart[f->nb] = f->n;
    f->blockof[f->n] = f->nb;
    free(lead);
}

static void succs(const flow *f, int b, int s[2])
{
    s[0] = s[1] = -1;
    int last = f->bstart[b + 1] - 1;
    const ins *x = &f->code[last];
    if (x->op == I_END)
        return;
    if (x->op == I_JMP) {
        s[0] = f->blockof[x->d];
        return;
    }
    if (b + 1 < f->nb)
        s[0] = b + 1;
    if (x->op == I_JNONE || x->op == I_JANY)
        s[1] = f->blockof[x->d];
}

/* live before one operation, from live after it */
static void step_back(const flow *f, const ins *x, unsigned long *live)
{
    rw r;
    rw_of(x, &r);
    if (r.kills)
        for (int i = 0; i < r.ndef; i++)
            bclr(live, bit_of(f, r.def[i]));
    for (int i = 0; i < r.nuse; i++)
        bset(live, bit_of(f, r.use[i]));
    for (int k = 0; k < r.ldx_n; k++)
        bset(live, bit_of(f, r.ldx_base + k * r.ldx_step));
}

static bool removable(const flow *f, const ins *x, const unsigned long *live)
{
    if (keep(x))
        return false;
    rw r;
    rw_of(x, &r);
    for (int i = 0; i < r.ndef; i++) {
        int b = bit_of(f, r.def[i]);
        if (b < 0 || btest(live, b))
            return false;
    }
    for (int k = 0; k < r.stx_n; k++) {
        int b = bit_of(f, r.stx_base + k * r.stx_step);
        if (b < 0 || btest(live, b))
            return false;
    }
    return true;
}

static void liveness(flow *f)
{
    int w = f->words;
    memset(f->in, 0, (size_t)f->nb * w * sizeof(long));
    memset(f->out, 0, (size_t)f->nb * w * sizeof(long));
    unsigned long *live = malloc(w * sizeof(long));
    bool changed = true;
    while (changed) {
        changed = false;
        for (int b = f->nb - 1; b >= 0; b--) {
            int s[2];
            succs(f, b, s);
            unsigned long *o = f->out + (size_t)b * w;
            for (int k = 0; k < 2; k++)
                if (s[k] >= 0)
                    for (int i = 0; i < w; i++)
                        o[i] |= f->in[(size_t)s[k] * w + i];
            memcpy(live, o, w * sizeof(long));
            for (int i = f->bstart[b + 1] - 1; i >= f->bstart[b]; i--)
                if (!f->dead[i])
                    step_back(f, &f->code[i], live);
            unsigned long *in = f->in + (size_t)b * w;
            if (memcmp(in, live, w * sizeof(long))) {
                memcpy(in, live, w * sizeof(long));
                changed = true;
            }
        }
    }
    free(live);
}

/* removes what nobody reads, until nothing more goes; returns the new length */
static int dce(ins *code, int n, int nt, int nm)
{
    for (;;) {
        flow f = { .code = code, .n = n, .nt = nt, .nm = nm };
        f.nbits = nt + nm;
        f.words = (f.nbits + BW - 1) / BW + 1;
        blocks(&f);
        f.in = malloc((size_t)f.nb * f.words * sizeof(long));
        f.out = malloc((size_t)f.nb * f.words * sizeof(long));
        f.dead = calloc(n + 1, 1);
        liveness(&f);
        unsigned long *live = malloc(f.words * sizeof(long));
        int removed = 0;
        for (int b = 0; b < f.nb; b++) {
            memcpy(live, f.out + (size_t)b * f.words, f.words * sizeof(long));
            for (int i = f.bstart[b + 1] - 1; i >= f.bstart[b]; i--) {
                if (removable(&f, &code[i], live)) {
                    f.dead[i] = true;
                    removed++;
                    continue;
                }
                step_back(&f, &code[i], live);
            }
        }
        if (removed) {
            /* compact, and move jump targets to the next kept operation */
            int *newpos = malloc((n + 1) * sizeof(int));
            int k = 0;
            for (int i = 0; i < n; i++) {
                newpos[i] = k;
                if (!f.dead[i])
                    code[k++] = code[i];
            }
            newpos[n] = k;
            for (int i = 0; i < k; i++)
                if (is_jump(code[i].op))
                    code[i].d = newpos[code[i].d];
            free(newpos);
            n = k;
        }
        free(live);
        free(f.in);
        free(f.out);
        free(f.dead);
        free(f.bstart);
        free(f.blockof);
        if (!removed)
            return n;
    }
}

/* ---------- packing working registers ---------- */

typedef struct ivl { int start, end, reg; } ivl;

static int cmp_start(const void *a, const void *b)
{
    const ivl *x = a, *y = b;
    return x->start != y->start ? x->start - y->start : x->reg - y->reg;
}

/* map[t] = packed index of working register t; returns how many */
static int pack(ins *code, int n, int nt, int nm, int *map)
{
    flow f = { .code = code, .n = n, .nt = nt, .nm = nm };
    f.nbits = nt + nm;
    f.words = (f.nbits + BW - 1) / BW + 1;
    blocks(&f);
    f.in = malloc((size_t)f.nb * f.words * sizeof(long));
    f.out = malloc((size_t)f.nb * f.words * sizeof(long));
    f.dead = calloc(n + 1, 1);
    liveness(&f);
    ivl *iv = malloc((nt + 1) * sizeof *iv);
    for (int t = 0; t < nt; t++)
        iv[t] = (ivl){ 1 << 30, -1, t };
    for (int b = 0; b < f.nb; b++) {
        int s = f.bstart[b], e = f.bstart[b + 1] - 1;
        for (int t = 0; t < nt; t++) {
            if (btest(f.in + (size_t)b * f.words, t)) {
                if (s < iv[t].start) iv[t].start = s;
                if (s > iv[t].end) iv[t].end = s;
            }
            if (btest(f.out + (size_t)b * f.words, t)) {
                if (e < iv[t].start) iv[t].start = e;
                if (e > iv[t].end) iv[t].end = e;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        rw r;
        rw_of(&code[i], &r);
        for (int k = 0; k < r.nuse + r.ndef; k++) {
            int reg = k < r.nuse ? r.use[k] : r.def[k - r.nuse];
            if (reg == NOREG || RK(reg) != RK_T || RI(reg) >= nt)
                continue;
            ivl *v = &iv[RI(reg)];
            if (i < v->start) v->start = i;
            if (i > v->end) v->end = i;
        }
    }
    free(f.in);
    free(f.out);
    free(f.dead);
    free(f.bstart);
    free(f.blockof);

    int m = 0;
    for (int t = 0; t < nt; t++) {
        map[t] = -1;
        if (iv[t].end >= 0)
            iv[m++] = iv[t];
    }
    qsort(iv, m, sizeof *iv, cmp_start);
    /* active intervals by end, in a simple array; free registers on a stack */
    int *act = malloc((m + 1) * sizeof(int));     /* indexes into iv */
    int nact = 0;
    int *freer = malloc((m + 1) * sizeof(int));
    int nfree = 0, nregs = 0;
    for (int i = 0; i < m; i++) {
        int st = iv[i].start;
        /* expire what ends here or earlier: the operation reads its
           operands before it writes, so the register may be reused */
        int k = 0;
        for (int j = 0; j < nact; j++) {
            if (iv[act[j]].end <= st)
                freer[nfree++] = map[iv[act[j]].reg];
            else
                act[k++] = act[j];
        }
        nact = k;
        map[iv[i].reg] = nfree ? freer[--nfree] : nregs++;
        act[nact++] = i;
    }
    free(act);
    free(freer);
    free(iv);
    return nregs;
}

/* ---------- the program ---------- */

static char *dupstr(const char *s)
{
    size_t n = strlen(s);
    char *d = malloc(n + 1);
    if (d)
        memcpy(d, s, n + 1);
    return d;
}

static glsl_prog *fail(glsl_prog *p, const char *log)
{
    p->ok = false;
    free(p->log);
    p->log = dupstr(log ? log : "");
    return p;
}

/* the uniforms' locations, one per element of each leaf */
typedef struct locname { char *name; int loc; } locname;

typedef struct lbuild {
    glsl_prog *p;
    struct glsl_uniform *uni; int nuni, capuni;
    struct glsl_loc *loc; int nloc, caploc;
    locname *names; int nnames, capnames;
} lbuild;

static void *xgrow(void *p, int n, int *cap, size_t size)
{
    if (n < *cap)
        return p;
    int nc = *cap ? *cap * 2 : 16;
    while (nc <= n)
        nc *= 2;
    void *q = realloc(p, nc * size);
    if (!q)
        abort();
    *cap = nc;
    return q;
}

static void add_name(lbuild *b, const char *name, int loc)
{
    b->names = xgrow(b->names, b->nnames, &b->capnames, sizeof *b->names);
    b->names[b->nnames++] = (locname){ dupstr(name), loc };
}

static int member_off(const type *t, int f)
{
    int off = 0;
    for (int i = 0; i < f; i++)
        off += t->memt[i]->slots;
    return off;
}

static void leaves(lbuild *b, const char *name, type *t, int slot)
{
    char buf[256];
    if (t->base == B_STRUCT) {
        for (int i = 0; i < t->nmem; i++) {
            snprintf(buf, sizeof buf, "%s.%s", name, t->mem[i]);
            leaves(b, buf, t->memt[i], slot + member_off(t, i));
        }
        return;
    }
    if (t->base == B_ARRAY && t->elem->base == B_STRUCT) {
        for (int k = 0; k < t->len; k++) {
            snprintf(buf, sizeof buf, "%s[%d]", name, k);
            leaves(b, buf, t->elem, slot + k * t->elem->slots);
        }
        return;
    }
    bool arr = t->base == B_ARRAY;
    type *et = arr ? t->elem : t;
    int len = arr ? t->len : 1;
    b->uni = xgrow(b->uni, b->nuni, &b->capuni, sizeof *b->uni);
    struct glsl_uniform *u = &b->uni[b->nuni++];
    memset(u, 0, sizeof *u);
    snprintf(u->name, sizeof u->name, arr ? "%s[0]" : "%s", name);
    u->gltype = type_gl(et);
    u->size = len;
    u->slot = slot;
    u->comps = et->slots;
    u->location = b->nloc;
    for (int k = 0; k < len; k++) {
        b->loc = xgrow(b->loc, b->nloc, &b->caploc, sizeof *b->loc);
        b->loc[b->nloc] = (struct glsl_loc){ slot + k * et->slots, u->gltype, et->slots, len - k,
                                             et->base == B_SAMPLER };
        if (arr)
            snprintf(buf, sizeof buf, "%s[%d]", name, k);
        else
            snprintf(buf, sizeof buf, "%s", name);
        add_name(b, buf, b->nloc);
        b->nloc++;
    }
}

/* the names glGetUniformLocation accepts, kept beside the program */
struct glsl_names { locname *n; int count; };

/* final register numbers for one stage */
typedef struct layout {
    int nk, ubase, inbase, nin, outbase, nout, tbase, mbase, nregs;
    int *amap;                /* attribute float id -> input index, -1 if unused */
    int *vmap;                /* varying float id -> varying index, -1 if not interpolated */
    int ndrawbuf;
    int *tmap;
} layout;

static int remap(const layout *L, int stage, int r)
{
    if (r == NOREG)
        return NOREG;
    int i = RI(r);
    switch (RK(r)) {
    case RK_K: return i;
    case RK_U: return L->ubase + i;
    case RK_A: return L->inbase + (L->amap[i] >= 0 ? L->amap[i] : 0);
    case RK_FI: return L->inbase + i;
    case RK_V: return L->inbase + GLSL_FS_VARY + (L->vmap[i] >= 0 ? L->vmap[i] : 0);
    case RK_O:
        if (stage == GLSL_VERTEX)
            return L->outbase + i;
        if (i == O_DEPTH) return L->outbase + 4 * L->ndrawbuf;
        if (i == O_KILL) return L->outbase + 4 * L->ndrawbuf + 1;
        return L->outbase + i;
    case RK_VO: return L->outbase + GLSL_VS_VARY + (L->vmap[i] >= 0 ? L->vmap[i] : 0);
    case RK_T: return L->tbase + (L->tmap[i] >= 0 ? L->tmap[i] : 0);
    case RK_M: return L->mbase + i;
    }
    return 0;
}

static void remap_code(ins *code, int n, const layout *L, int stage)
{
    for (int i = 0; i < n; i++) {
        ins *x = &code[i];
        switch (x->op) {
        case I_END: case I_JMP:
            break;
        case I_JNONE: case I_JANY:
            x->a = remap(L, stage, x->a);
            break;
        case I_LDX:
            x->d = remap(L, stage, x->d);
            x->a = remap(L, stage, x->a);
            x->b = remap(L, stage, x->b);
            break;
        case I_STX:
            x->d = remap(L, stage, x->d);
            x->a = remap(L, stage, x->a);
            x->b = remap(L, stage, x->b);
            x->c = remap(L, stage, x->c);
            break;
        case I_TEX:
            x->d = remap(L, stage, x->d);
            x->a = remap(L, stage, x->a);
            x->b = remap(L, stage, x->b);
            x->c = remap(L, stage, x->c);
            break;
        default: {
            int ns = glsl_nsrc(x->op);
            x->d = remap(L, stage, x->d);
            x->a = remap(L, stage, x->a);
            x->b = ns > 1 ? remap(L, stage, x->b) : 0;
            x->c = ns > 2 ? remap(L, stage, x->c) : 0;
        }
        }
    }
}

/* calls fn on every register an operation names, with a span for LDX */
static void each_reg(const ins *x, void (*fn)(void *u, int r, int span, int step), void *u)
{
    rw r;
    rw_of(x, &r);
    for (int i = 0; i < r.nuse; i++)
        fn(u, r.use[i], 1, 1);
    for (int i = 0; i < r.ndef; i++)
        fn(u, r.def[i], 1, 1);
    if (r.ldx_n)
        fn(u, r.ldx_base, r.ldx_n, r.ldx_step);
    if (r.stx_n)
        fn(u, r.stx_base, r.stx_n, r.stx_step);
}

typedef struct usage {
    unsigned char *v;    int nv;     /* varyings read (by float id) */
    unsigned char *vo;               /* varyings written */
    unsigned char *a;    int na;     /* attributes read */
    unsigned char *u;    int nu;     /* uniform slots read */
    bool frontfacing;
} usage;

static void note_reg(void *up, int r, int span, int step)
{
    usage *u = up;
    if (r == NOREG)
        return;
    int i = RI(r);
    int last = i + (span - 1) * step;
    switch (RK(r)) {
    case RK_V:
        for (int k = i; k <= last && k < u->nv; k++)    /* the whole span: indexing needs it whole */
            u->v[k] = 1;
        break;
    case RK_A:
        for (int k = i; k <= last && k < u->na; k++)
            u->a[k] = 1;
        break;
    case RK_U:
        for (int k = i; k <= last && k < u->nu; k++)
            u->u[k] = 1;
        break;
    case RK_FI:
        if (i == 4)
            u->frontfacing = true;
        break;
    }
}

static void scan_usage(const ins *code, int n, usage *u)
{
    for (int i = 0; i < n; i++)
        each_reg(&code[i], note_reg, u);
}

static bool any(const unsigned char *b, int from, int n)
{
    for (int i = from; i < from + n; i++)
        if (b[i])
            return true;
    return false;
}

static void stage_out(glsl_prog *p, int stage, struct vcode *v, const layout *L, int nt_packed)
{
    struct stage_code *s = &p->st[stage];
    s->code = malloc((v->ncode + 1) * sizeof(ins));
    memcpy(s->code, v->code, v->ncode * sizeof(ins));
    s->ncode = v->ncode;
    s->nconst = v->nk;
    s->konst = malloc((v->nk + 1) * sizeof(float));
    memcpy(s->konst, v->kv, v->nk * sizeof(float));
    s->ubase = L->ubase;
    s->inbase = L->inbase;
    s->nin = L->nin;
    s->outbase = L->outbase;
    s->nout = L->nout;
    s->nregs = L->mbase + v->nm;
    s->uses_quads = v->quads;
    (void)nt_packed;
}

static void link_stages(cc *c, glsl_prog *p, unit *units[2][32], const int nu[2],
                        int (*bind)(void *u, const char *name), void *bu, usage us[2])
{
    gen *g;
    layout L[2];
    memset(L, 0, sizeof L);
    g = cc_alloc(c, sizeof *g);
    g->c = c;
    g->p = p;
    /* symbols of a shader may have been used by an earlier link */
    for (int st = 0; st < 2; st++)
        for (int u = 0; u < nu[st]; u++) {
            unit *x = units[st][u];
            for (int i = 0; i < x->nfuncs; i++)
                x->funcs[i]->busy = false;
        }
    glsl_gen_stage(g, GLSL_VERTEX, units[GLSL_VERTEX], nu[GLSL_VERTEX]);
    if (!c->errors)
        glsl_gen_stage(g, GLSL_FRAGMENT, units[GLSL_FRAGMENT], nu[GLSL_FRAGMENT]);
    for (int i = 0; i < g->nvary && !c->errors; i++) {
        ventry *v = &g->vary[i];
        if (v->fs && !v->vs && strncmp(v->name, "gl_", 3))
            cc_error(c, 0, "varying %s를 조각 셰이더가 읽지만 꼭짓점 셰이더에 없음 (varying not written by the vertex shader)",
                     v->name);
    }
    if (c->errors) {
        fail(p, c->log);
        return;
    }

    /* the fragment stage first: what it reads decides the varyings */
    struct vcode *fs = &g->out[GLSL_FRAGMENT], *vs = &g->out[GLSL_VERTEX];
    fs->ncode = dce(fs->code, fs->ncode, fs->nt, fs->nm);
    for (int st = 0; st < 2; st++) {
        us[st].nv = g->nvf;
        us[st].v = calloc(g->nvf + 1, 1);
        us[st].vo = calloc(g->nvf + 1, 1);
        us[st].na = g->naf;
        us[st].a = calloc(g->naf + 1, 1);
        us[st].nu = g->nslots;
        us[st].u = calloc(g->nslots + 1, 1);
    }
    scan_usage(fs->code, fs->ncode, &us[GLSL_FRAGMENT]);
    int *vmap = cc_alloc(c, (g->nvf + 1) * sizeof(int));
    int nvary = 0;
    for (int i = 0; i < g->nvf; i++)
        vmap[i] = us[GLSL_FRAGMENT].v[i] ? nvary++ : -1;
    /* the vertex shader's writes to varyings nobody reads go */
    for (int i = 0; i < vs->ncode; i++) {
        ins *x = &vs->code[i];
        if (x->op == I_MOV && RK(x->d) == RK_VO && vmap[RI(x->d)] < 0)
            x->d = REG(RK_T, vs->nt);      /* a register nobody reads */
    }
    vs->nt++;
    vs->ncode = dce(vs->code, vs->ncode, vs->nt, vs->nm);
    scan_usage(vs->code, vs->ncode, &us[GLSL_VERTEX]);

    /* attributes: the ones the vertex shader reads, with locations */
    int *amap = cc_alloc(c, (g->naf + 1) * sizeof(int));
    for (int i = 0; i < g->naf; i++)
        amap[i] = -1;
    p->attr = calloc(g->nattr + 1, sizeof *p->attr);
    unsigned used_locs = 0;
    bool vertex0 = false;
    for (int i = 0; i < g->nattr; i++) {
        aentry *a = &g->attr[i];
        if (!any(us[GLSL_VERTEX].a, a->id, a->ty->slots))
            continue;
        if (a->builtin == GLSL_A_VERTEX)
            vertex0 = true;
        if (!a->builtin) {
            int locs = a->ty->cols > 1 ? a->ty->cols : 1;
            int loc = bind ? bind(bu, a->name) : -1;
            if (loc >= 0) {
                if (loc + locs > 16) {
                    cc_error(c, 0, "속성 %s의 위치 %d가 범위 밖 (attribute location out of range)", a->name, loc);
                    continue;
                }
                for (int k = 0; k < locs; k++)
                    used_locs |= 1u << (loc + k);
            }
        }
    }
    int nin_v = 0;
    for (int i = 0; i < g->nattr; i++) {
        aentry *a = &g->attr[i];
        if (!any(us[GLSL_VERTEX].a, a->id, a->ty->slots))
            continue;
        struct glsl_attrib *at = &p->attr[p->nattr++];
        snprintf(at->name, sizeof at->name, "%s", a->name);
        at->gltype = type_gl(a->ty);
        at->size = 1;
        at->locs = a->ty->cols > 1 ? a->ty->cols : 1;
        at->comps = a->ty->rows;
        at->in = nin_v;
        for (int k = 0; k < a->ty->slots; k++)
            amap[a->id + k] = nin_v++;
        if (a->builtin) {
            at->location = a->builtin;
            continue;
        }
        int loc = bind ? bind(bu, a->name) : -1;
        if (loc < 0 || loc + at->locs > 16) {
            /* the lowest free run of locations, keeping 0 for gl_Vertex */
            loc = -1;
            for (int l = vertex0 ? 1 : 0; l + at->locs <= 16 && loc < 0; l++) {
                bool ok = true;
                for (int k = 0; k < at->locs; k++)
                    if (used_locs & (1u << (l + k)))
                        ok = false;
                if (ok)
                    loc = l;
            }
            if (loc < 0) {
                cc_error(c, 0, "속성이 너무 많음 (too many vertex attributes)");
                break;
            }
            for (int k = 0; k < at->locs; k++)
                used_locs |= 1u << (loc + k);
        }
        at->location = loc;
    }
    if (c->errors) {
        fail(p, c->log);
        return;
    }

    /* fragment outputs */
    p->ndrawbuf = g->ndrawbuf ? g->ndrawbuf : 1;
    p->depth = g->writes_depth;
    p->discard = g->uses_discard;
    p->pointsize = g->writes_pointsize;
    p->frontfacing = us[GLSL_FRAGMENT].frontfacing;
    p->nvary = nvary;
    p->out_depth = 4 * p->ndrawbuf;
    p->out_kill = 4 * p->ndrawbuf + 1;

    /* the uniforms both stages read */
    unsigned char *uused = calloc(g->nslots + 1, 1);
    for (int s = 0; s < g->nslots; s++)
        uused[s] = us[0].u[s] | us[1].u[s];
    p->nuniform_slots = g->nslots;
    p->store = calloc(g->nslots + 1, sizeof(float));
    lbuild lb = { .p = p };
    for (int i = 0; i < g->nuni; i++) {
        uentry *u = &g->uni[i];
        if (u->init)
            memcpy(p->store + u->slot, u->init, u->ty->slots * sizeof(float));
        if (!any(uused, u->slot, u->ty->slots))
            continue;
        if (u->builtin) {
            p->bslot[u->builtin] = u->slot;
            continue;
        }
        if (!strncmp(u->name, "gl_", 3))
            continue;
        leaves(&lb, u->name, u->ty, u->slot);
    }
    free(uused);
    p->uni = lb.uni;
    p->nuni = lb.nuni;
    p->loc = lb.loc;
    p->nloc = lb.nloc;
    p->names = calloc(1, sizeof *p->names);
    p->names->n = lb.names;
    p->names->count = lb.nnames;

    /* the register files */
    for (int st = 0; st < 2; st++) {
        struct vcode *v = &g->out[st];
        layout *l = &L[st];
        l->nk = v->nk;
        l->ubase = v->nk;
        l->inbase = l->ubase + g->nslots;
        l->nin = st == GLSL_VERTEX ? nin_v : GLSL_FS_VARY + nvary;
        l->outbase = l->inbase + l->nin;
        l->nout = st == GLSL_VERTEX ? GLSL_VS_VARY + nvary : 4 * p->ndrawbuf + 2;
        l->tbase = l->outbase + l->nout;
        l->amap = amap;
        l->vmap = vmap;
        l->ndrawbuf = p->ndrawbuf;
        l->tmap = calloc(v->nt + 1, sizeof(int));
        int nt = pack(v->code, v->ncode, v->nt, v->nm, l->tmap);
        l->mbase = l->tbase + nt;
        remap_code(v->code, v->ncode, l, st);
        stage_out(p, st, v, l, nt);
        free(l->tmap);
    }
    p->ok = true;
    p->log = dupstr(c->log ? c->log : "");

}

glsl_prog *glsl_link(glsl_shader *const *sh, int n, int (*bind)(void *u, const char *name), void *bu)
{
    glsl_prog *volatile p = calloc(1, sizeof(glsl_prog));   /* survives the longjmp */
    if (!p)
        return NULL;
    for (int b = 0; b < GLSL_B_COUNT; b++)
        p->bslot[b] = -1;
    unit *units[2][32];
    int nu[2] = { 0, 0 };
    for (int i = 0; i < n; i++) {
        if (!sh[i])
            continue;
        if (!sh[i]->ok)
            return fail(p, "error: 컴파일되지 않은 셰이더가 붙어 있음 (attached shader not compiled)\n");
        int st = sh[i]->stage;
        if (nu[st] < 32)
            units[st][nu[st]++] = sh[i]->u;
    }
    if (!nu[GLSL_VERTEX] || !nu[GLSL_FRAGMENT])
        return fail(p, "error: 꼭짓점 셰이더와 조각 셰이더가 모두 있어야 함 (both a vertex and a fragment shader are needed)\n");

    cc *c = calloc(1, sizeof *c);
    if (!c)
        return fail(p, "error: 메모리 부족 (out of memory)\n");
    usage us[2];
    memset(us, 0, sizeof us);
    if (!setjmp(c->bail))
        link_stages(c, p, units, nu, bind, bu, us);
    else
        fail(p, c->log ? c->log : "error: 링크 실패 (link failed)\n");
    for (int st = 0; st < 2; st++) {
        free(us[st].v);
        free(us[st].vo);
        free(us[st].a);
        free(us[st].u);
    }
    cc_free(c);
    return p;
}

bool glsl_prog_ok(const glsl_prog *p) { return p && p->ok; }
const char *glsl_prog_log(const glsl_prog *p) { return p && p->log ? p->log : ""; }

void glsl_prog_free(glsl_prog *p)
{
    if (!p)
        return;
    struct glsl_names *nm = p->names;
    if (nm) {
        for (int i = 0; i < nm->count; i++)
            free(nm->n[i].name);
        free(nm->n);
        free(nm);
    }
    for (int st = 0; st < 2; st++) {
        free(p->st[st].code);
        free(p->st[st].konst);
    }
    free(p->store);
    free(p->uni);
    free(p->loc);
    free(p->attr);
    free(p->log);
    free(p);
}

int glsl_uniforms(const glsl_prog *p, const struct glsl_uniform **out)
{
    *out = p->uni;
    return p->nuni;
}

int glsl_attribs(const glsl_prog *p, const struct glsl_attrib **out)
{
    *out = p->attr;
    return p->nattr;
}

int glsl_uniform_location(const glsl_prog *p, const char *name)
{
    if (!p || !p->ok || !name)
        return -1;
    struct glsl_names *nm = p->names;
    if (!nm)
        return -1;
    for (int i = 0; i < nm->count; i++)
        if (!strcmp(nm->n[i].name, name))
            return nm->n[i].loc;
    /* "a" for an array means "a[0]" */
    char buf[300];
    snprintf(buf, sizeof buf, "%s[0]", name);
    for (int i = 0; i < nm->count; i++)
        if (!strcmp(nm->n[i].name, buf))
            return nm->n[i].loc;
    return -1;
}

const struct glsl_loc *glsl_location(const glsl_prog *p, int loc)
{
    if (!p || loc < 0 || loc >= p->nloc)
        return NULL;
    return &p->loc[loc];
}

float *glsl_store(glsl_prog *p) { return p->store; }

int glsl_builtin_slot(const glsl_prog *p, int b)
{
    return b > 0 && b < GLSL_B_COUNT ? p->bslot[b] : -1;
}

int glsl_varyings(const glsl_prog *p) { return p->nvary; }
bool glsl_writes_depth(const glsl_prog *p) { return p->depth; }
bool glsl_uses_discard(const glsl_prog *p) { return p->discard; }
int glsl_draw_buffers(const glsl_prog *p) { return p->ndrawbuf; }
bool glsl_writes_pointsize(const glsl_prog *p) { return p->pointsize; }
bool glsl_reads_frontfacing(const glsl_prog *p) { return p->frontfacing; }
int glsl_out_depth(const glsl_prog *p) { return p->out_depth; }
int glsl_out_kill(const glsl_prog *p) { return p->out_kill; }
