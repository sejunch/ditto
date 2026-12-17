/*
 * glsl_gen.c: a checked GLSL tree turned into scalar operations.
 *
 * Every vector, matrix, struct and array is split into floats, every
 * function call is inlined, and the floats are kept in registers the way
 * a compiler keeps values in SSA form: an assignment only points the
 * variable at the register holding the new value, so a constant stays a
 * constant through any number of variables and folds away.
 *
 * Branches are run the way a GPU runs them: both sides, each under a
 * mask of the lanes that take it, with a jump over a side no lane takes.
 * Assigning under a mask keeps the old value in the other lanes (SEL).
 * break, continue and return take their lanes out of the masks up to the
 * loop or function; loops jump back while any lane still loops.  Where
 * the code may be skipped or repeated, the variables it changes are kept
 * in fixed "home" registers so every path agrees where they are.  Small
 * counted loops are unrolled, which also makes their indexing constant.
 *
 * SPDX-License-Identifier: MIT
 */
#include "glsl_gen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- growing arrays in the arena ---------- */

static void *grow(cc *c, void *old, int n, int *cap, size_t size)
{
    if (n < *cap)
        return old;
    int nc = *cap ? *cap * 2 : 64;
    while (nc <= n)
        nc *= 2;
    void *p = cc_alloc(c, nc * size);
    if (old && *cap)
        memcpy(p, old, *cap * size);
    *cap = nc;
    return p;
}

static val vnew(gen *g, int n)
{
    val v = { n, cc_alloc(g->c, (n + 1) * sizeof(int)) };
    return v;
}

/* ---------- registers and constants ---------- */

static int konst(gen *g, float f)
{
    unsigned bits;
    memcpy(&bits, &f, 4);
    if (g->nk * 2 >= g->capkh) {
        int cap = g->capkh ? g->capkh * 2 : 256;
        int *h = cc_alloc(g->c, cap * sizeof *h);
        for (int i = 0; i < cap; i++)
            h[i] = -1;
        for (int i = 0; i < g->nk; i++) {
            unsigned b;
            memcpy(&b, &g->kv[i], 4);
            unsigned j = (b * 2654435761u) & (cap - 1);
            while (h[j] >= 0)
                j = (j + 1) & (cap - 1);
            h[j] = i;
        }
        g->kh = h;
        g->capkh = cap;
    }
    unsigned j = (bits * 2654435761u) & (g->capkh - 1);
    while (g->kh[j] >= 0) {
        unsigned b;
        memcpy(&b, &g->kv[g->kh[j]], 4);
        if (b == bits)
            return REG(RK_K, g->kh[j]);
        j = (j + 1) & (g->capkh - 1);
    }
    g->kv = grow(g->c, g->kv, g->nk, &g->capk, sizeof(float));
    g->kv[g->nk] = f;
    g->kh[j] = g->nk;
    return REG(RK_K, g->nk++);
}

/* n constants side by side (an array indexed at run time) */
static int konst_block(gen *g, const float *v, int n)
{
    int first = g->nk;
    for (int i = 0; i < n; i++) {
        g->kv = grow(g->c, g->kv, g->nk, &g->capk, sizeof(float));
        g->kv[g->nk++] = v ? v[i] : 0;
    }
    /* not in the hash: they must stay where they are */
    return REG(RK_K, first);
}

static bool isk(int r) { return r != NOREG && RK(r) == RK_K; }
static float kval(gen *g, int r) { return g->kv[RI(r)]; }

static int newt(gen *g)
{
    return REG(RK_T, g->nt++);
}

/* a register that is written more than once (masks, loop variables) */
static int newhome(gen *g)
{
    int r = newt(g);
    g->tmut = grow(g->c, g->tmut, RI(r), &g->captmut, 1);
    g->tmut[RI(r)] = 1;
    return r;
}

static int newm(gen *g, int n)
{
    int r = REG(RK_M, g->nm);
    g->nm += n;
    return r;
}

static bool ismut(gen *g, int r)
{
    if (RK(r) == RK_M)
        return true;
    return RK(r) == RK_T && RI(r) < g->captmut && g->tmut[RI(r)];
}

static int radd(int r, int i) { return REG(RK(r), RI(r) + i); }

/* ---------- emitting ---------- */

static void emit(gen *g, int op, int d, int a, int b, int c, int e, int f)
{
    g->code = grow(g->c, g->code, g->ncode, &g->capcode, sizeof(ins));
    g->code[g->ncode++] = (ins){ op, d, a, b, c, e, f };
}

int glsl_nsrc(int op)
{
    switch (op) {
    case I_MOV: case I_NEG: case I_ABS: case I_SIGN: case I_FLOOR: case I_CEIL: case I_FRACT:
    case I_TRUNC: case I_ROUND: case I_SQRT: case I_RSQ: case I_EXP2: case I_LOG2: case I_EXP:
    case I_LOG: case I_SIN: case I_COS: case I_TAN: case I_ASIN: case I_ACOS: case I_ATAN:
    case I_SINH: case I_COSH: case I_TANH: case I_NOT: case I_BNOT: case I_DDX: case I_DDY:
        return 1;
    case I_MAD: case I_SEL:
        return 3;
    default:
        return 2;
    }
}

/*
 * Folds or simplifies an operation; returns the register with the
 * result, or NOREG when the operation has to be emitted.
 */
static int simplify(gen *g, int op, int a, int b, int c)
{
    int n = glsl_nsrc(op);
    if (isk(a) && (n < 2 || isk(b)) && (n < 3 || isk(c)))
        return konst(g, glsl_op(op, kval(g, a), n > 1 ? kval(g, b) : 0, n > 2 ? kval(g, c) : 0));
    bool ka = isk(a), kb = isk(b);
    float va = ka ? kval(g, a) : 0, vb = kb ? kval(g, b) : 0;
    switch (op) {
    case I_MOV:
        return a;
    case I_ADD:
        if (ka && va == 0) return b;
        if (kb && vb == 0) return a;
        break;
    case I_SUB:
        if (kb && vb == 0) return a;
        if (a == b && !ismut(g, a)) return g->k0;
        break;
    case I_MUL:
        if (ka && va == 1) return b;
        if (kb && vb == 1) return a;
        if ((ka && va == 0) || (kb && vb == 0)) return g->k0;
        break;
    case I_DIV:
        if (kb && vb == 1) return a;
        break;
    case I_MAD:
        if ((ka && va == 0) || (kb && vb == 0)) return c;
        break;
    case I_SEL:
        if (ka) return va != 0 ? b : c;
        if (b == c) return b;
        if (kb && isk(c) && vb == 1 && kval(g, c) == 0) {
            /* a mask (0 or 1) selecting 1 or 0 is the mask itself */
            break;
        }
        break;
    case I_ANDN:
        if (ka && va == 0) return g->k0;
        if (kb && vb == 0) return a;
        if (kb && vb != 0) return g->k0;
        break;
    case I_MIN: case I_MAX:
        if (a == b && !ismut(g, a)) return a;
        break;
    }
    return NOREG;
}

static int alu(gen *g, int op, int a, int b, int c)
{
    int r = simplify(g, op, a, b, c);
    if (r != NOREG)
        return r;
    /* a MAD with a constant 1 is an ADD, one with 0 added a MUL */
    if (op == I_MAD) {
        if (isk(a) && kval(g, a) == 1)
            return alu(g, I_ADD, b, c, 0);
        if (isk(b) && kval(g, b) == 1)
            return alu(g, I_ADD, a, c, 0);
        if (isk(c) && kval(g, c) == 0)
            return alu(g, I_MUL, a, b, 0);
    }
    int d = newt(g);
    emit(g, op, d, a, b, c, 0, 0);
    return d;
}

static int un(gen *g, int op, int a) { return alu(g, op, a, 0, 0); }
static int bin(gen *g, int op, int a, int b) { return alu(g, op, a, b, 0); }

/* writes into a fixed register */
static void alu_into(gen *g, int op, int d, int a, int b, int c)
{
    int r = simplify(g, op, a, b, c);
    if (r == NOREG) {
        emit(g, op, d, a, b, c, 0, 0);
        return;
    }
    if (r != d)
        emit(g, I_MOV, d, r, 0, 0, 0, 0);
}

static void mov_into(gen *g, int d, int a)
{
    if (d != a)
        emit(g, I_MOV, d, a, 0, 0, 0, 0);
}

/* a copy that later writes to a can't change */
static int copy(gen *g, int a)
{
    if (!ismut(g, a))
        return a;
    int d = newt(g);
    emit(g, I_MOV, d, a, 0, 0, 0, 0);
    return d;
}

/* dst = mask ? v : dst, in place */
static void sel_into(gen *g, int dst, int mask, int v)
{
    if (isk(mask)) {
        if (kval(g, mask) != 0)
            mov_into(g, dst, v);
        return;
    }
    if (v == dst)
        return;
    emit(g, I_SEL, dst, mask, v, dst, 0, 0);
}

static int newlabel(gen *g)
{
    g->label = grow(g->c, g->label, g->nlabel, &g->caplabel, sizeof(int));
    g->label[g->nlabel] = -1;
    return g->nlabel++;
}

static void place(gen *g, int l) { g->label[l] = g->ncode; }

/* ---------- masks and contexts ---------- */

static ctx *top(gen *g) { return &g->cx[g->ncx - 1]; }
static int cm(gen *g) { return top(g)->cur; }

static ctx *push(gen *g, int kind, int mask)
{
    if (g->ncx >= (int)(sizeof g->cx / sizeof g->cx[0])) {
        cc_error(g->c, 0, "제어문이 너무 깊이 겹침 (control flow nested too deeply)");
        longjmp(g->c->bail, 1);
    }
    ctx *x = &g->cx[g->ncx++];
    memset(x, 0, sizeof *x);
    x->kind = kind;
    x->cur = mask;
    return x;
}

static void pop(gen *g) { g->ncx--; }
static void fresh_epoch(gen *g) { g->epoch = ++g->nepoch; }

/* ---------- variables ---------- */

static int member_off(const type *t, int f)
{
    int off = 0;
    for (int i = 0; i < f; i++)
        off += t->memt[i]->slots;
    return off;
}

static vinfo *vi_new(gen *g, symbol *s, const char *name, type *ty)
{
    vinfo *v = cc_alloc(g->c, sizeof *v);
    v->sym = s;
    v->name = name;
    v->ty = ty;
    v->n = ty->slots;
    v->bind = cc_alloc(g->c, (v->n + 1) * sizeof(int));
    v->base = NOREG;
    v->epoch = g->epoch;
    for (int i = 0; i < v->n; i++)
        v->bind[i] = g->k0;
    return v;
}

static void vi_contig(vinfo *v, int base)
{
    v->base = base;
    for (int i = 0; i < v->n; i++)
        v->bind[i] = radd(base, i);
}

static void vi_mem(gen *g, vinfo *v)
{
    v->mem = true;
    v->base = newm(g, v->n);
    for (int i = 0; i < v->n; i++) {
        mov_into(g, radd(v->base, i), v->bind[i]);
        v->bind[i] = radd(v->base, i);
    }
}

/* deep type equality for uniforms and varyings shared by both stages */
static bool type_same(const type *a, const type *b)
{
    if (a == b)
        return true;
    if (a->base != b->base)
        return false;
    if (a->base == B_STRUCT) {
        if (a->nmem != b->nmem || strcmp(a->name ? a->name : "", b->name ? b->name : ""))
            return false;
        for (int i = 0; i < a->nmem; i++)
            if (strcmp(a->mem[i], b->mem[i]) || !type_same(a->memt[i], b->memt[i]))
                return false;
        return true;
    }
    if (a->base == B_ARRAY)
        return a->len == b->len && type_same(a->elem, b->elem);
    return type_eq(a, b);
}

static uentry *uniform(gen *g, const char *name, type *ty, int builtin, const float *init)
{
    for (int i = 0; i < g->nuni; i++)
        if (!strcmp(g->uni[i].name, name)) {
            if (!type_same(g->uni[i].ty, ty)) {
                char a[64], b[64];
                cc_error(g->c, 0, "uniform %s의 타입이 두 셰이더에서 다름: %s, %s (uniform type mismatch)",
                         name, type_str(g->uni[i].ty, a, sizeof a), type_str(ty, b, sizeof b));
            }
            if (init && !g->uni[i].init)
                g->uni[i].init = (float *)init;
            return &g->uni[i];
        }
    g->uni = grow(g->c, g->uni, g->nuni, &g->capuni, sizeof *g->uni);
    uentry *u = &g->uni[g->nuni++];
    u->name = name;
    u->ty = ty;
    u->slot = g->nslots;
    u->builtin = builtin;
    u->init = (float *)init;
    g->nslots += ty->slots;
    return u;
}

static ventry *varying(gen *g, const char *name, type *ty)
{
    for (int i = 0; i < g->nvary; i++)
        if (!strcmp(g->vary[i].name, name)) {
            if (!type_same(g->vary[i].ty, ty)) {
                char a[64], b[64];
                cc_error(g->c, 0, "varying %s의 타입이 두 셰이더에서 다름: %s, %s (varying type mismatch)",
                         name, type_str(g->vary[i].ty, a, sizeof a), type_str(ty, b, sizeof b));
            }
            return &g->vary[i];
        }
    g->vary = grow(g->c, g->vary, g->nvary, &g->capvary, sizeof *g->vary);
    ventry *v = &g->vary[g->nvary++];
    v->name = name;
    v->ty = ty;
    v->id = g->nvf;
    g->nvf += ty->slots;
    return v;
}

static aentry *attribute(gen *g, const char *name, type *ty, int builtin)
{
    for (int i = 0; i < g->nattr; i++)
        if (!strcmp(g->attr[i].name, name))
            return &g->attr[i];
    g->attr = grow(g->c, g->attr, g->nattr, &g->capattr, sizeof *g->attr);
    aentry *a = &g->attr[g->nattr++];
    a->name = name;
    a->ty = ty;
    a->id = g->naf;
    a->builtin = builtin;
    g->naf += ty->slots;
    return a;
}

/* the varying behind a built-in: the names both stages agree on */
static const char *bv_varying(int bv)
{
    switch (bv) {
    case BV_FRONTCOLOR: case BV_COLOR: return "gl_Color";
    case BV_FRONTSEC: case BV_SECCOLOR: return "gl_SecondaryColor";
    case BV_BACKCOLOR: return "gl_BackColor";
    case BV_BACKSEC: return "gl_BackSecondaryColor";
    case BV_TEXCOORD: case BV_FIN_TEXCOORD: return "gl_TexCoord";
    case BV_FOGFRAG: case BV_FIN_FOGFRAG: return "gl_FogFragCoord";
    }
    return NULL;
}

static vinfo *global(gen *g, const char *name, type *ty, int qual, int builtin, symbol *s)
{
    for (int i = 0; i < g->ngvars; i++)
        if (!strcmp(g->gvars[i]->name, name))
            return g->gvars[i];
    int saved = g->epoch;
    g->epoch = 0;
    vinfo *v = vi_new(g, s, name, ty);
    g->epoch = saved;
    v->kind = VK_GLOBAL;
    switch (qual) {
    case Q_UNIFORM: case Q_BUILTIN_UNIFORM: {
        uentry *u = uniform(g, name, ty, qual == Q_BUILTIN_UNIFORM ? builtin : 0, s ? s->val : NULL);
        vi_contig(v, REG(RK_U, u->slot));
        v->ro = true;
        v->kind = VK_UNIFORM;
        break;
    }
    case Q_CONST:
        v->ro = true;
        v->kind = VK_CONST;
        if (s && s->dyn)
            vi_contig(v, konst_block(g, s->val, v->n));
        else
            for (int i = 0; i < v->n; i++)
                v->bind[i] = konst(g, s && s->val ? s->val[i] : 0);
        break;
    case Q_ATTRIBUTE: {
        static const int ba[] = { GLSL_A_VERTEX, GLSL_A_NORMAL, GLSL_A_COLOR, GLSL_A_SECONDARY, GLSL_A_FOGCOORD };
        int b = 0;
        if (builtin >= BV_A_VERTEX && builtin <= BV_A_FOGCOORD)
            b = ba[builtin - BV_A_VERTEX];
        else if (builtin >= BV_A_TEX0)
            b = GLSL_A_TEXCOORD0 - (builtin - BV_A_TEX0);
        aentry *a = attribute(g, name, ty, b);
        vi_contig(v, REG(RK_A, a->id));
        v->ro = true;
        v->kind = VK_INPUT;
        break;
    }
    case Q_VARYING:
        if (g->stage == GLSL_VERTEX) {
            ventry *e = varying(g, name, ty);
            e->vs = true;
            v->kind = VK_OUTPUT;
            v->vout = true;
            v->oid = e->id;
            if (s && s->dyn)
                vi_mem(g, v);
        } else {
            ventry *e = varying(g, name, ty);
            e->fs = true;
            vi_contig(v, REG(RK_V, e->id));
            v->ro = true;
            v->kind = VK_INPUT;
        }
        break;
    case Q_BUILTIN_IN:
        v->ro = true;
        v->kind = VK_INPUT;
        if (builtin >= BV_A_VERTEX)
            return global(g, name, ty, Q_ATTRIBUTE, builtin, s);
        if (builtin == BV_FRAGCOORD)
            vi_contig(v, REG(RK_FI, 0));
        else if (builtin == BV_FRONTFACING) {
            vi_contig(v, REG(RK_FI, 4));
            g->reads_frontfacing = true;
        } else if (builtin == BV_POINTCOORD)
            vi_contig(v, REG(RK_FI, 5));
        else {
            ventry *e = varying(g, bv_varying(builtin), ty);
            e->fs = true;
            vi_contig(v, REG(RK_V, e->id));
        }
        break;
    case Q_BUILTIN_OUT:
        v->kind = VK_OUTPUT;
        switch (builtin) {
        case BV_POSITION: v->oid = O_POSITION; break;
        case BV_POINTSIZE: v->oid = O_POINTSIZE; v->bind[0] = konst(g, 1); break;
        case BV_CLIPVERTEX: v->oid = O_CLIPVERTEX; break;
        case BV_FRAGCOLOR: case BV_FRAGDATA: v->oid = 0; break;
        case BV_FRAGDEPTH: v->oid = O_DEPTH; v->bind[0] = REG(RK_FI, 2); break;
        default: {
            ventry *e = varying(g, bv_varying(builtin), ty);
            e->vs = true;
            v->vout = true;
            v->oid = e->id;
            if (builtin == BV_FRONTCOLOR || builtin == BV_FRONTSEC)
                for (int i = 0; i < 4; i++)
                    v->bind[i] = konst(g, i == 3 ? 1 : 0);
        }
        }
        if (s && s->dyn)
            vi_mem(g, v);
        break;
    case Q_OUT:     /* 1.30: out vec4 colour; */
        v->kind = VK_OUTPUT;
        v->oid = 4 * (s ? s->builtin : 0);
        if (s && s->dyn)
            vi_mem(g, v);
        break;
    default:
        if (s && s->dyn)
            vi_mem(g, v);
        break;
    }
    g->gvars = grow(g->c, g->gvars, g->ngvars, &g->capgvars, sizeof *g->gvars);
    g->gvars[g->ngvars++] = v;
    return v;
}

static vinfo *getvar(gen *g, symbol *s, int line)
{
    if (s->global)
        return global(g, s->name, s->ty, s->qual, s->builtin, s);
    if (s->reg >= 0 && s->reg < g->nvars && g->vars[s->reg]->sym == s)
        return g->vars[s->reg];
    cc_error(g->c, line, "%s를 쓸 수 없음: 선언이 보이지 않음 (internal: variable has no storage)", s->name);
    longjmp(g->c->bail, 1);
}

/* a local or parameter comes to life; init NULL: undefined (zeros) */
static vinfo *declare_local(gen *g, symbol *s, const val *init)
{
    vinfo *v = vi_new(g, s, s->name, s->ty);
    v->kind = VK_LOCAL;
    g->vars = grow(g->c, g->vars, g->nvars, &g->capvars, sizeof *g->vars);
    s->reg = g->nvars;
    g->vars[g->nvars++] = v;
    if (s->constant && s->val) {
        v->ro = true;
        v->kind = VK_CONST;
        if (s->dyn)
            vi_contig(v, konst_block(g, s->val, v->n));
        else
            for (int i = 0; i < v->n; i++)
                v->bind[i] = konst(g, s->val[i]);
        return v;
    }
    if (init)
        for (int i = 0; i < v->n && i < init->n; i++)
            v->bind[i] = init->r[i];
    if (s->dyn)
        vi_mem(g, v);
    return v;
}

/* ---------- reading and writing through l-values ---------- */

typedef struct lpath {
    vinfo *v;
    int off;          /* static offset */
    int dyn;          /* index register, NOREG for none */
    int stride, count;
    int n;
    int *comp;        /* offsets of the selected floats */
} lpath;

static bool need_sel(gen *g, vinfo *v)
{
    int m = cm(g);
    if (isk(m) && kval(g, m) != 0)
        return false;
    return v->epoch != g->epoch;
}

static val expr(gen *g, node *n);

static int *ident(gen *g, int base, int n)
{
    int *c = cc_alloc(g->c, (n + 1) * sizeof(int));
    for (int i = 0; i < n; i++)
        c[i] = base + i;
    return c;
}

static int scalar(gen *g, node *n)
{
    val v = expr(g, n);
    return v.r[0];
}

static lpath path(gen *g, node *n)
{
    lpath p;
    switch (n->kind) {
    case N_VAR:
        memset(&p, 0, sizeof p);
        p.v = getvar(g, n->sym, n->line);
        p.dyn = NOREG;
        p.n = p.v->n;
        p.comp = ident(g, 0, p.n);
        return p;
    case N_FIELD: {
        p = path(g, n->a);
        int mo = member_off(n->a->ty, n->field);
        p.comp = p.comp + mo;
        p.n = n->ty->slots;
        return p;
    }
    case N_SWIZZLE: {
        p = path(g, n->a);
        int *c = cc_alloc(g->c, 5 * sizeof(int));
        for (int i = 0; i < n->nswz; i++)
            c[i] = p.comp[n->swz[i]];
        p.comp = c;
        p.n = n->nswz;
        return p;
    }
    case N_INDEX: {
        p = path(g, n->a);
        int es = n->ty->slots;
        type *at = n->a->ty;
        int len = at->base == B_ARRAY ? at->len : type_matrix(at) ? at->cols : at->rows;
        int idx = scalar(g, n->b);
        if (isk(idx)) {
            int k = (int)kval(g, idx);
            if (k < 0) k = 0;
            if (k >= len) k = len - 1;
            p.comp = p.comp + k * es;
            p.n = es;
            return p;
        }
        for (int i = 1; i < p.n; i++)
            if (p.comp[i] != p.comp[0] + i) {
                cc_error(g->c, n->line, "스위즐한 벡터를 변수 첨자로 고를 수 없음 (dynamic index of a swizzle is not supported)");
                p.n = es;
                return p;
            }
        int base = p.off + p.comp[0];
        idx = copy(g, idx);
        if (p.dyn == NOREG) {
            p.off = base;
            p.dyn = idx;
            p.stride = es;
            p.count = len;
        } else {
            /* a second index at run time: one flat index in floats */
            int d = alu(g, I_MAD, p.dyn, konst(g, (float)p.stride), konst(g, (float)(base - p.off)));
            d = alu(g, I_MAD, idx, konst(g, (float)es), d);
            p.dyn = d;
            p.stride = 1;
            p.count = p.v->n - p.off - es + 1;   /* index in floats, clamped by LDX */
            if (p.count < 1)
                p.count = 1;
        }
        p.comp = ident(g, 0, es);
        p.n = es;
        return p;
    }
    }
    cc_error(g->c, n->line, "대입할 수 없는 식 (internal: not an l-value)");
    longjmp(g->c->bail, 1);
}

/* the variable's floats side by side, made so if they aren't */
static int contiguous(gen *g, vinfo *v)
{
    if (v->base != NOREG)
        return v->base;
    int m = newm(g, v->n);
    for (int i = 0; i < v->n; i++)
        mov_into(g, radd(m, i), v->bind[i]);
    return m;
}

static val read_path(gen *g, lpath *p)
{
    val r = vnew(g, p->n);
    int base = p->dyn != NOREG ? contiguous(g, p->v) : NOREG;
    for (int j = 0; j < p->n; j++) {
        int a = p->off + p->comp[j];
        if (p->dyn == NOREG)
            r.r[j] = copy(g, p->v->bind[a]);
        else {
            int d = newt(g);
            emit(g, I_LDX, d, radd(base, a), p->dyn, p->count, p->stride, 0);
            r.r[j] = d;
        }
    }
    return r;
}

static void write_path(gen *g, lpath *p, val v)
{
    vinfo *x = p->v;
    x->written = true;
    if (x->ro) {
        cc_error(g->c, 0, "%s에 쓸 수 없음 (internal: read-only)", x->name);
        return;
    }
    bool sel = need_sel(g, x);
    int m = cm(g);
    if (p->dyn == NOREG) {
        for (int j = 0; j < p->n && j < v.n; j++) {
            int a = p->off + p->comp[j];
            int s = copy(g, v.r[j]);
            if (x->mem) {
                if (sel)
                    sel_into(g, x->bind[a], m, s);
                else
                    mov_into(g, x->bind[a], s);
            } else
                x->bind[a] = sel ? alu(g, I_SEL, m, s, x->bind[a]) : s;
        }
        return;
    }
    if (x->mem) {
        for (int j = 0; j < p->n && j < v.n; j++)
            emit(g, I_STX, radd(x->base, p->off + p->comp[j]), copy(g, v.r[j]), p->dyn,
                 sel ? m : g->k1, p->stride, p->count);
        return;
    }
    /* not in memory: pick the element by comparing */
    for (int e = 0; e < p->count; e++) {
        int hit = bin(g, I_SEQ, p->dyn, konst(g, (float)e));
        if (sel)
            hit = bin(g, I_MUL, hit, m);
        for (int j = 0; j < p->n && j < v.n; j++) {
            int a = p->off + e * p->stride + p->comp[j];
            if (a < x->n)
                x->bind[a] = alu(g, I_SEL, hit, copy(g, v.r[j]), x->bind[a]);
        }
    }
}

/* ---------- the code: forward declarations ---------- */

static void stmt(gen *g, node *s);
static val inline_call(gen *g, node *n);
static val builtin(gen *g, node *n);

static bool lchain(node *n)
{
    while (n->kind == N_SWIZZLE || n->kind == N_INDEX || n->kind == N_FIELD)
        n = n->a;
    return n->kind == N_VAR;
}

static symbol *root_sym(node *n)
{
    while (n && (n->kind == N_SWIZZLE || n->kind == N_INDEX || n->kind == N_FIELD))
        n = n->a;
    return n && n->kind == N_VAR ? n->sym : NULL;
}

/* does evaluating it change anything? */
static bool side_effects(node *n)
{
    if (!n)
        return false;
    switch (n->kind) {
    case N_ASSIGN: case N_PREINC: case N_PREDEC: case N_POSTINC: case N_POSTDEC:
        return true;
    case N_CALL:
        return true;    /* may write globals or out parameters */
    case N_CONST: case N_VAR:
        return false;
    }
    if (side_effects(n->a) || side_effects(n->b) || side_effects(n->c))
        return true;
    for (int i = 0; i < n->narg; i++)
        if (side_effects(n->arg[i]))
            return true;
    return false;
}

/* evaluates n only in the lanes of mask */
static val masked(gen *g, node *n, int mask)
{
    int saved = g->epoch;
    push(g, CX_IF, mask);
    fresh_epoch(g);
    val v = expr(g, n);
    pop(g);
    g->epoch = saved;
    return v;
}

/* ---------- expressions ---------- */

static val konsts(gen *g, const float *f, int n)
{
    val v = vnew(g, n);
    for (int i = 0; i < n; i++)
        v.r[i] = konst(g, f[i]);
    return v;
}

static val zeros(gen *g, int n)
{
    val v = vnew(g, n);
    for (int i = 0; i < n; i++)
        v.r[i] = g->k0;
    return v;
}

/* a component of a value that may be a scalar */
static int at(val v, int i) { return v.r[v.n == 1 ? 0 : i]; }

static val map1(gen *g, int op, val a)
{
    val r = vnew(g, a.n);
    for (int i = 0; i < a.n; i++)
        r.r[i] = un(g, op, a.r[i]);
    return r;
}

static val map2(gen *g, int op, val a, val b)
{
    int n = a.n > b.n ? a.n : b.n;
    val r = vnew(g, n);
    for (int i = 0; i < n; i++)
        r.r[i] = bin(g, op, at(a, i), at(b, i));
    return r;
}

static val map3(gen *g, int op, val a, val b, val c)
{
    int n = a.n > b.n ? a.n : b.n;
    if (c.n > n)
        n = c.n;
    val r = vnew(g, n);
    for (int i = 0; i < n; i++)
        r.r[i] = alu(g, op, at(a, i), at(b, i), at(c, i));
    return r;
}

static int dot(gen *g, val a, val b, int n)
{
    int acc = bin(g, I_MUL, a.r[0], b.r[0]);
    for (int i = 1; i < n; i++)
        acc = alu(g, I_MAD, a.r[i], b.r[i], acc);
    return acc;
}

static val matmul(gen *g, val a, type *ta, val b, type *tb)
{
    if (type_matrix(ta) && type_matrix(tb)) {
        int m = ta->rows, k = ta->cols, n = tb->cols;
        val r = vnew(g, n * m);
        for (int c = 0; c < n; c++)
            for (int row = 0; row < m; row++) {
                int acc = bin(g, I_MUL, a.r[0 * m + row], b.r[c * k + 0]);
                for (int i = 1; i < k; i++)
                    acc = alu(g, I_MAD, a.r[i * m + row], b.r[c * k + i], acc);
                r.r[c * m + row] = acc;
            }
        return r;
    }
    if (type_matrix(ta)) {       /* mat * column vector */
        int m = ta->rows, k = ta->cols;
        val r = vnew(g, m);
        for (int row = 0; row < m; row++) {
            int acc = bin(g, I_MUL, a.r[row], b.r[0]);
            for (int i = 1; i < k; i++)
                acc = alu(g, I_MAD, a.r[i * m + row], b.r[i], acc);
            r.r[row] = acc;
        }
        return r;
    }
    /* row vector * mat */
    int m = tb->rows, n = tb->cols;
    val r = vnew(g, n);
    for (int c = 0; c < n; c++) {
        int acc = bin(g, I_MUL, a.r[0], b.r[c * m]);
        for (int i = 1; i < m; i++)
            acc = alu(g, I_MAD, a.r[i], b.r[c * m + i], acc);
        r.r[c] = acc;
    }
    return r;
}

static int all_of(gen *g, val v)
{
    int r = v.r[0];
    for (int i = 1; i < v.n; i++)
        r = bin(g, I_MUL, r, v.r[i]);
    return r;
}

static int any_of(gen *g, val v)
{
    int r = v.r[0];
    for (int i = 1; i < v.n; i++)
        r = bin(g, I_MAX, r, v.r[i]);
    return r;
}

static val arith(gen *g, int op, val a, type *ta, val b, type *tb, type *rt)
{
    bool isint = rt->base == B_INT;
    switch (op) {
    case OP_ADD: return map2(g, I_ADD, a, b);
    case OP_SUB: return map2(g, I_SUB, a, b);
    case OP_MUL:
        if ((type_matrix(ta) || type_matrix(tb)) && !type_scalar(ta) && !type_scalar(tb))
            return matmul(g, a, ta, b, tb);
        return map2(g, I_MUL, a, b);
    case OP_DIV: return map2(g, isint ? I_IDIV : I_DIV, a, b);
    case OP_MOD: return map2(g, isint ? I_IMOD : I_MOD, a, b);
    case OP_BAND: return map2(g, I_BAND, a, b);
    case OP_BOR: return map2(g, I_BOR, a, b);
    case OP_BXOR: return map2(g, I_BXOR, a, b);
    case OP_SHL: return map2(g, I_SHL, a, b);
    case OP_SHR: return map2(g, I_SHR, a, b);
    }
    return zeros(g, rt->slots);
}

static val one(gen *g, int r)
{
    val v = vnew(g, 1);
    v.r[0] = r;
    return v;
}

static val binary(gen *g, node *n)
{
    int op = n->op;
    if (op == OP_AND || op == OP_OR) {
        int a = scalar(g, n->a);
        if (isk(a)) {
            bool t = kval(g, a) != 0;
            if (op == OP_AND ? !t : t)
                return one(g, a);
            return one(g, scalar(g, n->b));
        }
        if (side_effects(n->b)) {
            int m = op == OP_AND ? bin(g, I_MUL, cm(g), a) : bin(g, I_ANDN, cm(g), a);
            int b = masked(g, n->b, m).r[0];
            return one(g, op == OP_AND ? bin(g, I_MUL, a, b) : bin(g, I_MAX, a, b));
        }
        int b = scalar(g, n->b);
        return one(g, op == OP_AND ? bin(g, I_MUL, a, b) : bin(g, I_MAX, a, b));
    }
    val a = expr(g, n->a), b = expr(g, n->b);
    switch (op) {
    case OP_LT: return one(g, bin(g, I_SLT, a.r[0], b.r[0]));
    case OP_GT: return one(g, bin(g, I_SLT, b.r[0], a.r[0]));
    case OP_LE: return one(g, bin(g, I_SLE, a.r[0], b.r[0]));
    case OP_GE: return one(g, bin(g, I_SLE, b.r[0], a.r[0]));
    case OP_EQ: return one(g, all_of(g, map2(g, I_SEQ, a, b)));
    case OP_NE: return one(g, any_of(g, map2(g, I_SNE, a, b)));
    case OP_XOR: return one(g, bin(g, I_SNE, a.r[0], b.r[0]));
    }
    return arith(g, op, a, n->a->ty, b, n->b->ty, n->ty);
}

static int convert1(gen *g, int r, int from, int to)
{
    if (from == to)
        return r;
    if (to == B_INT && from == B_FLOAT)
        return un(g, I_TRUNC, r);
    if (to == B_BOOL)
        return bin(g, I_SNE, r, g->k0);
    return r;    /* int and bool are already numbers */
}

static val construct(gen *g, node *n)
{
    type *t = n->ty;
    if (t->base == B_STRUCT || t->base == B_ARRAY) {
        val r = vnew(g, t->slots);
        int k = 0;
        for (int i = 0; i < n->narg; i++) {
            val a = expr(g, n->arg[i]);
            for (int j = 0; j < a.n && k < r.n; j++)
                r.r[k++] = a.r[j];
        }
        return r;
    }
    int base = t->base;
    val r = vnew(g, t->slots);
    if (n->narg == 1 && type_scalar(n->arg[0]->ty)) {
        int s = convert1(g, scalar(g, n->arg[0]), n->arg[0]->ty->base, base);
        if (type_matrix(t))
            for (int c = 0; c < t->cols; c++)
                for (int row = 0; row < t->rows; row++)
                    r.r[c * t->rows + row] = c == row ? s : g->k0;
        else
            for (int i = 0; i < r.n; i++)
                r.r[i] = s;
        return r;
    }
    if (n->narg == 1 && type_matrix(t) && type_matrix(n->arg[0]->ty)) {
        type *st = n->arg[0]->ty;
        val a = expr(g, n->arg[0]);
        for (int c = 0; c < t->cols; c++)
            for (int row = 0; row < t->rows; row++)
                r.r[c * t->rows + row] = c < st->cols && row < st->rows ? a.r[c * st->rows + row]
                                         : c == row ? g->k1 : g->k0;
        return r;
    }
    int k = 0;
    for (int i = 0; i < n->narg && k < r.n; i++) {
        val a = expr(g, n->arg[i]);
        for (int j = 0; j < a.n && k < r.n; j++)
            r.r[k++] = convert1(g, a.r[j], n->arg[i]->ty->base, base);
    }
    while (k < r.n)
        r.r[k++] = g->k0;
    return r;
}

static val assign(gen *g, node *n)
{
    lpath p = path(g, n->a);
    val r;
    if (!n->op)
        r = expr(g, n->b);
    else {
        val old = read_path(g, &p);
        val b = expr(g, n->b);
        r = arith(g, n->op, old, n->a->ty, b, n->b->ty, n->a->ty);
    }
    write_path(g, &p, r);
    return r;
}

static val incdec(gen *g, node *n)
{
    lpath p = path(g, n->a);
    val old = read_path(g, &p);
    bool inc = n->kind == N_PREINC || n->kind == N_POSTINC;
    val r = vnew(g, old.n);
    for (int i = 0; i < old.n; i++)
        r.r[i] = bin(g, inc ? I_ADD : I_SUB, old.r[i], g->k1);
    write_path(g, &p, r);
    return n->kind == N_PREINC || n->kind == N_PREDEC ? r : old;
}

/* picks floats out of a value that is not a variable */
static val select_val(gen *g, node *n)
{
    switch (n->kind) {
    case N_SWIZZLE: {
        val a = expr(g, n->a);
        val r = vnew(g, n->nswz);
        for (int i = 0; i < n->nswz; i++)
            r.r[i] = a.r[n->swz[i]];
        return r;
    }
    case N_FIELD: {
        val a = expr(g, n->a);
        int mo = member_off(n->a->ty, n->field);
        val r = { n->ty->slots, a.r + mo };
        return r;
    }
    default: {   /* N_INDEX */
        val a = expr(g, n->a);
        int es = n->ty->slots;
        type *at = n->a->ty;
        int len = at->base == B_ARRAY ? at->len : type_matrix(at) ? at->cols : at->rows;
        int idx = scalar(g, n->b);
        if (isk(idx)) {
            int k = (int)kval(g, idx);
            if (k < 0) k = 0;
            if (k >= len) k = len - 1;
            val r = { es, a.r + k * es };
            return r;
        }
        int m = newm(g, a.n);
        for (int i = 0; i < a.n; i++)
            mov_into(g, radd(m, i), a.r[i]);
        val r = vnew(g, es);
        for (int i = 0; i < es; i++) {
            r.r[i] = newt(g);
            emit(g, I_LDX, r.r[i], radd(m, i), idx, len, es, 0);
        }
        return r;
    }
    }
}

static val expr(gen *g, node *n)
{
    switch (n->kind) {
    case N_CONST:
        return konsts(g, n->val, n->ty->slots);
    case N_VAR: case N_FIELD: case N_INDEX: case N_SWIZZLE:
        if (lchain(n)) {
            lpath p = path(g, n);
            return read_path(g, &p);
        }
        return select_val(g, n);
    case N_BIN:
        return binary(g, n);
    case N_UN: {
        val a = expr(g, n->a);
        if (n->op == OP_NEG) return map1(g, I_NEG, a);
        if (n->op == OP_NOT) return map1(g, I_NOT, a);
        if (n->op == OP_BNOT) return map1(g, I_BNOT, a);
        return a;
    }
    case N_ASSIGN:
        return assign(g, n);
    case N_COND: {
        int c = scalar(g, n->a);
        if (isk(c))
            return expr(g, kval(g, c) != 0 ? n->b : n->c);
        val a, b;
        if (side_effects(n->b) || side_effects(n->c)) {
            a = masked(g, n->b, bin(g, I_MUL, cm(g), c));
            b = masked(g, n->c, bin(g, I_ANDN, cm(g), c));
        } else {
            a = expr(g, n->b);
            b = expr(g, n->c);
        }
        val r = vnew(g, a.n);
        for (int i = 0; i < a.n; i++)
            r.r[i] = alu(g, I_SEL, c, a.r[i], b.r[i]);
        return r;
    }
    case N_COMMA:
        expr(g, n->a);
        return expr(g, n->b);
    case N_PREINC: case N_PREDEC: case N_POSTINC: case N_POSTDEC:
        return incdec(g, n);
    case N_CTOR:
        return construct(g, n);
    case N_CALL:
        return inline_call(g, n);
    case N_BUILTIN:
        return builtin(g, n);
    }
    return zeros(g, n->ty ? n->ty->slots : 1);
}

/* ---------- built-in functions ---------- */

static val tex(gen *g, node *n)
{
    int kind = n->op & 15, flags = (n->op >> 4) & 255, have = n->op >> 12;
    int unit = scalar(g, n->arg[0]);
    val c = expr(g, n->arg[1]);
    static const int natural[] = { 0, 1, 2, 3, 3, 1, 2 };
    int co[6], nc = 0;
    for (int i = 0; i < natural[kind]; i++)
        co[nc++] = c.r[i];
    if (kind == GLSL_S1DSHADOW || kind == GLSL_S2DSHADOW)
        co[nc++] = c.r[2 < have ? 2 : have - 1];
    if (flags & GLSL_TEX_PROJ)
        co[nc++] = c.r[have - 1];
    int lod = n->narg > 2 ? copy(g, scalar(g, n->arg[2])) : NOREG;
    if (g->stage == GLSL_FRAGMENT && !(flags & GLSL_TEX_LOD)) {
        flags |= GLSL_TEX_QUADS;
        g->quads = true;
    }
    if (g->texs == NOREG)
        g->texs = newm(g, 10);
    for (int i = 0; i < nc; i++)
        mov_into(g, radd(g->texs, i), co[i]);
    emit(g, I_TEX, radd(g->texs, 6), copy(g, unit), g->texs, lod, kind | (flags << 4), nc);
    val r = vnew(g, n->ty->slots);
    for (int i = 0; i < r.n; i++) {
        r.r[i] = newt(g);
        emit(g, I_MOV, r.r[i], radd(g->texs, 6 + i), 0, 0, 0, 0);
    }
    return r;
}

static val vmk1(gen *g, int n, int r)
{
    val v = vnew(g, n);
    for (int i = 0; i < n; i++)
        v.r[i] = r;
    return v;
}

static val builtin(gen *g, node *n)
{
    if (n->bi == BI_TEX)
        return tex(g, n);
    if (n->bi == BI_FTRANSFORM) {
        vinfo *mvp = global(g, "gl_ModelViewProjectionMatrix", &t_mat[4][4], Q_BUILTIN_UNIFORM, GLSL_B_MVP, NULL);
        vinfo *vtx = global(g, "gl_Vertex", &t_vec[4], Q_ATTRIBUTE, BV_A_VERTEX, NULL);
        val m = { 16, mvp->bind }, v = { 4, vtx->bind };
        return matmul(g, m, &t_mat[4][4], v, &t_vec[4]);
    }
    val a[3];
    int na = n->narg > 3 ? 3 : n->narg;
    for (int i = 0; i < na; i++)
        a[i] = expr(g, n->arg[i]);
    int sz = n->ty->slots;
    switch (n->bi) {
    case BI_RADIANS: return map2(g, I_MUL, a[0], one(g, konst(g, 0.017453292519943295f)));
    case BI_DEGREES: return map2(g, I_MUL, a[0], one(g, konst(g, 57.29577951308232f)));
    case BI_SIN: return map1(g, I_SIN, a[0]);
    case BI_COS: return map1(g, I_COS, a[0]);
    case BI_TAN: return map1(g, I_TAN, a[0]);
    case BI_ASIN: return map1(g, I_ASIN, a[0]);
    case BI_ACOS: return map1(g, I_ACOS, a[0]);
    case BI_ATAN: return na == 2 ? map2(g, I_ATAN2, a[0], a[1]) : map1(g, I_ATAN, a[0]);
    case BI_SINH: return map1(g, I_SINH, a[0]);
    case BI_COSH: return map1(g, I_COSH, a[0]);
    case BI_TANH: return map1(g, I_TANH, a[0]);
    case BI_POW: return map2(g, I_POW, a[0], a[1]);
    case BI_EXP: return map1(g, I_EXP, a[0]);
    case BI_LOG: return map1(g, I_LOG, a[0]);
    case BI_EXP2: return map1(g, I_EXP2, a[0]);
    case BI_LOG2: return map1(g, I_LOG2, a[0]);
    case BI_SQRT: return map1(g, I_SQRT, a[0]);
    case BI_INVERSESQRT: return map1(g, I_RSQ, a[0]);
    case BI_ABS: return map1(g, I_ABS, a[0]);
    case BI_SIGN: return map1(g, I_SIGN, a[0]);
    case BI_FLOOR: return map1(g, I_FLOOR, a[0]);
    case BI_CEIL: return map1(g, I_CEIL, a[0]);
    case BI_FRACT: return map1(g, I_FRACT, a[0]);
    case BI_TRUNC: return map1(g, I_TRUNC, a[0]);
    case BI_ROUND: return map1(g, I_ROUND, a[0]);
    case BI_MOD: return map2(g, I_MOD, a[0], a[1]);
    case BI_MIN: return map2(g, I_MIN, a[0], a[1]);
    case BI_MAX: return map2(g, I_MAX, a[0], a[1]);
    case BI_CLAMP: return map2(g, I_MIN, map2(g, I_MAX, a[0], a[1]), a[2]);
    case BI_MIX: {
        /* x + (y - x) * a */
        val d = map2(g, I_SUB, a[1], a[0]);
        return map3(g, I_MAD, d, a[2], a[0]);
    }
    case BI_STEP: {
        /* 0 if x < edge, else 1 */
        val r = vnew(g, sz);
        for (int i = 0; i < sz; i++)
            r.r[i] = bin(g, I_SLE, at(a[0], i), at(a[1], i));
        return r;
    }
    case BI_SMOOTHSTEP: {
        val r = vnew(g, sz);
        for (int i = 0; i < sz; i++) {
            int e0 = at(a[0], i), e1 = at(a[1], i), x = a[2].r[i];
            int t = bin(g, I_DIV, bin(g, I_SUB, x, e0), bin(g, I_SUB, e1, e0));
            t = bin(g, I_MIN, bin(g, I_MAX, t, g->k0), g->k1);
            /* t * t * (3 - 2t) */
            int s = alu(g, I_MAD, t, konst(g, -2), konst(g, 3));
            r.r[i] = bin(g, I_MUL, bin(g, I_MUL, t, t), s);
        }
        return r;
    }
    case BI_LENGTH:
        return one(g, a[0].n == 1 ? un(g, I_ABS, a[0].r[0]) : un(g, I_SQRT, dot(g, a[0], a[0], a[0].n)));
    case BI_DISTANCE: {
        val d = map2(g, I_SUB, a[0], a[1]);
        return one(g, d.n == 1 ? un(g, I_ABS, d.r[0]) : un(g, I_SQRT, dot(g, d, d, d.n)));
    }
    case BI_DOT:
        return one(g, dot(g, a[0], a[1], a[0].n));
    case BI_CROSS: {
        val r = vnew(g, 3);
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3, k = (i + 2) % 3;
            r.r[i] = bin(g, I_SUB, bin(g, I_MUL, a[0].r[j], a[1].r[k]), bin(g, I_MUL, a[0].r[k], a[1].r[j]));
        }
        return r;
    }
    case BI_NORMALIZE: {
        if (a[0].n == 1)
            return one(g, un(g, I_SIGN, a[0].r[0]));
        int l = un(g, I_RSQ, dot(g, a[0], a[0], a[0].n));
        return map2(g, I_MUL, a[0], one(g, l));
    }
    case BI_FACEFORWARD: {
        /* dot(Nref, I) < 0 ? N : -N */
        int d = bin(g, I_SLT, dot(g, a[2], a[1], a[2].n), g->k0);
        val r = vnew(g, sz);
        for (int i = 0; i < sz; i++)
            r.r[i] = alu(g, I_SEL, d, a[0].r[i], un(g, I_NEG, a[0].r[i]));
        return r;
    }
    case BI_REFLECT: {
        /* I - 2 dot(N, I) N */
        int d = bin(g, I_MUL, dot(g, a[1], a[0], sz), konst(g, -2));
        return map3(g, I_MAD, a[1], one(g, d), a[0]);
    }
    case BI_REFRACT: {
        int d = dot(g, a[1], a[0], sz), eta = a[2].r[0];
        /* k = 1 - eta^2 (1 - d^2) */
        int k = bin(g, I_SUB, g->k1, bin(g, I_MUL, bin(g, I_MUL, eta, eta), bin(g, I_SUB, g->k1, bin(g, I_MUL, d, d))));
        int ok = bin(g, I_SLE, g->k0, k);
        int f = alu(g, I_MAD, eta, d, un(g, I_SQRT, bin(g, I_MAX, k, g->k0)));
        val r = vnew(g, sz);
        for (int i = 0; i < sz; i++)
            r.r[i] = alu(g, I_SEL, ok, bin(g, I_SUB, bin(g, I_MUL, eta, a[0].r[i]), bin(g, I_MUL, f, a[1].r[i])), g->k0);
        return r;
    }
    case BI_MATRIXCOMPMULT:
        return map2(g, I_MUL, a[0], a[1]);
    case BI_OUTERPRODUCT: {
        int rows = a[0].n, cols = a[1].n;
        val r = vnew(g, rows * cols);
        for (int c = 0; c < cols; c++)
            for (int row = 0; row < rows; row++)
                r.r[c * rows + row] = bin(g, I_MUL, a[0].r[row], a[1].r[c]);
        return r;
    }
    case BI_TRANSPOSE: {
        type *t = n->arg[0]->ty;
        val r = vnew(g, sz);
        for (int c = 0; c < t->cols; c++)
            for (int row = 0; row < t->rows; row++)
                r.r[row * t->cols + c] = a[0].r[c * t->rows + row];
        return r;
    }
    case BI_LESSTHAN: return map2(g, I_SLT, a[0], a[1]);
    case BI_LESSTHANEQUAL: return map2(g, I_SLE, a[0], a[1]);
    case BI_GREATERTHAN: return map2(g, I_SLT, a[1], a[0]);
    case BI_GREATERTHANEQUAL: return map2(g, I_SLE, a[1], a[0]);
    case BI_EQUAL: return map2(g, I_SEQ, a[0], a[1]);
    case BI_NOTEQUAL: return map2(g, I_SNE, a[0], a[1]);
    case BI_ANY: return one(g, any_of(g, a[0]));
    case BI_ALL: return one(g, all_of(g, a[0]));
    case BI_NOT: return map1(g, I_NOT, a[0]);
    case BI_DFDX:
        g->quads = true;
        return map1(g, I_DDX, a[0]);
    case BI_DFDY:
        g->quads = true;
        return map1(g, I_DDY, a[0]);
    case BI_FWIDTH:
        g->quads = true;
        return map2(g, I_ADD, map1(g, I_ABS, map1(g, I_DDX, a[0])), map1(g, I_ABS, map1(g, I_DDY, a[0])));
    case BI_NOISE1: case BI_NOISE2: case BI_NOISE3: case BI_NOISE4:
        return vmk1(g, sz, g->k0);
    }
    return zeros(g, sz);
}

/* ---------- what a piece of code writes ---------- */

typedef struct vlist { vinfo **v; int n, cap; } vlist;
typedef struct slist { symbol **s; int n, cap; } slist;

static void vl_add(gen *g, vlist *l, vinfo *v)
{
    if (v->ro || v->mem)
        return;
    for (int i = 0; i < l->n; i++)
        if (l->v[i] == v)
            return;
    l->v = grow(g->c, l->v, l->n, &l->cap, sizeof *l->v);
    l->v[l->n++] = v;
}

static bool sl_has(slist *l, symbol *s)
{
    for (int i = 0; i < l->n; i++)
        if (l->s[i] == s)
            return true;
    return false;
}

static func *resolve(gen *g, func *f, int line);

static void scan_writes(gen *g, node *n, vlist *out, slist *decl, bool globals_only, int depth);

static void scan_target(gen *g, node *n, vlist *out, slist *decl, bool globals_only)
{
    symbol *s = root_sym(n);
    if (!s || sl_has(decl, s))
        return;
    if (s->global) {
        vl_add(g, out, getvar(g, s, n->line));
        return;
    }
    if (globals_only)
        return;
    if (s->reg >= 0 && s->reg < g->nvars && g->vars[s->reg]->sym == s)
        vl_add(g, out, g->vars[s->reg]);
}

static void scan_writes(gen *g, node *n, vlist *out, slist *decl, bool globals_only, int depth)
{
    if (!n || depth > 64)
        return;
    switch (n->kind) {
    case N_ASSIGN: case N_PREINC: case N_PREDEC: case N_POSTINC: case N_POSTDEC:
        scan_target(g, n->a, out, decl, globals_only);
        break;
    case N_CALL: {
        func *f = resolve(g, n->fn, n->line);
        for (int i = 0; i < n->narg && i < f->nparam; i++)
            if (f->param[i]->qual == Q_OUT || f->param[i]->qual == Q_INOUT)
                scan_target(g, n->arg[i], out, decl, globals_only);
        if (f->body) {
            slist d2 = { 0 };
            scan_writes(g, f->body, out, &d2, true, depth + 1);
        }
        break;
    }
    case S_DECL:
        decl->s = grow(g->c, decl->s, decl->n, &decl->cap, sizeof *decl->s);
        decl->s[decl->n++] = n->sym;
        break;
    }
    scan_writes(g, n->a, out, decl, globals_only, depth);
    scan_writes(g, n->b, out, decl, globals_only, depth);
    scan_writes(g, n->c, out, decl, globals_only, depth);
    scan_writes(g, n->d, out, decl, globals_only, depth);
    for (int i = 0; i < n->narg; i++)
        scan_writes(g, n->arg[i], out, decl, globals_only, depth);
}

/* break, continue or return anywhere inside */
static bool has_jump(node *n)
{
    if (!n)
        return false;
    if (n->kind == S_BREAK || n->kind == S_CONTINUE || n->kind == S_RETURN)
        return true;
    if (n->kind < S_EXPR)
        return false;     /* expressions hold no statements */
    if (has_jump(n->a) || has_jump(n->b) || has_jump(n->c) || has_jump(n->d))
        return true;
    for (int i = 0; i < n->narg; i++)
        if (has_jump(n->arg[i]))
            return true;
    return false;
}

static bool has_return(node *n)
{
    if (!n)
        return false;
    if (n->kind == S_RETURN)
        return true;
    if (n->kind < S_EXPR)
        return false;
    if (has_return(n->a) || has_return(n->b) || has_return(n->c) || has_return(n->d))
        return true;
    for (int i = 0; i < n->narg; i++)
        if (has_return(n->arg[i]))
            return true;
    return false;
}

/* a return somewhere other than the function's own statement list */
static bool nested_return(node *n, bool topl)
{
    if (!n)
        return false;
    if (n->kind == S_RETURN)
        return !topl;
    if (n->kind == S_BLOCK) {
        for (int i = 0; i < n->narg; i++)
            if (nested_return(n->arg[i], topl))
                return true;
        return false;
    }
    if (n->kind == S_IF || n->kind == S_FOR || n->kind == S_WHILE || n->kind == S_DO)
        return has_return(n);
    return false;
}

/* a rough size, to decide on jumps over code and unrolling */
static int cost(node *n)
{
    if (!n)
        return 0;
    int c = 1;
    if (n->kind == N_BUILTIN && n->bi == BI_TEX)
        c += 16;
    if (n->kind == N_CALL && n->fn && n->fn->body)
        c += 8;
    if (n->kind == S_FOR || n->kind == S_WHILE || n->kind == S_DO)
        c += 32;
    c += cost(n->a) + cost(n->b) + cost(n->c) + cost(n->d);
    for (int i = 0; i < n->narg; i++)
        c += cost(n->arg[i]);
    return c;
}

/* ---------- homes: where variables live across jumps ---------- */

typedef struct homes { vinfo **v; int *h; int n; } homes;

static homes make_homes(gen *g, vlist *w)
{
    homes hs = { 0 };
    int total = 0;
    for (int i = 0; i < w->n; i++)
        total += w->v[i]->n;
    hs.v = cc_alloc(g->c, (total + 1) * sizeof *hs.v);
    hs.h = cc_alloc(g->c, (total + 1) * 2 * sizeof(int));
    for (int i = 0; i < w->n; i++) {
        vinfo *v = w->v[i];
        for (int s = 0; s < v->n; s++) {
            int h = newhome(g);
            mov_into(g, h, v->bind[s]);
            v->bind[s] = h;
            hs.v[hs.n] = v;
            hs.h[2 * hs.n] = s;
            hs.h[2 * hs.n + 1] = h;
            hs.n++;
        }
    }
    return hs;
}

static void sync_homes(gen *g, homes *hs)
{
    for (int i = 0; i < hs->n; i++) {
        vinfo *v = hs->v[i];
        int s = hs->h[2 * i], h = hs->h[2 * i + 1];
        if (v->bind[s] != h) {
            mov_into(g, h, v->bind[s]);
            v->bind[s] = h;
        }
    }
}

static homes region(gen *g, node *a, node *b, node *c, node *d)
{
    vlist w = { 0 };
    slist decl = { 0 };
    scan_writes(g, a, &w, &decl, false, 0);
    scan_writes(g, b, &w, &decl, false, 0);
    scan_writes(g, c, &w, &decl, false, 0);
    scan_writes(g, d, &w, &decl, false, 0);
    return make_homes(g, &w);
}

/* ---------- statements ---------- */

/* takes the lanes now running out of every mask up to what the jump leaves */
static void jump(gen *g, int kind, int line)
{
    int m = cm(g);
    if (isk(m) && kval(g, m) == 0) {
        top(g)->dead = true;
        return;
    }
    m = copy(g, m);
    for (int i = g->ncx - 1; i >= 0; i--) {
        ctx *x = &g->cx[i];
        if (x->kind == CX_IF) {
            if (x->home)
                alu_into(g, I_ANDN, x->cur, x->cur, m, 0);
            continue;
        }
        if (x->kind == CX_LOOP) {
            if (kind != S_CONTINUE)
                alu_into(g, I_ANDN, x->L, x->L, m, 0);
            if (x->cur != x->L)
                alu_into(g, I_ANDN, x->cur, x->cur, m, 0);
            if (kind == S_RETURN)
                continue;
            break;
        }
        /* the function */
        if (kind != S_RETURN)
            cc_error(g->c, line, "반복문 밖의 break/continue (internal)");
        if (x->home)
            alu_into(g, I_ANDN, x->cur, x->cur, m, 0);
        break;
    }
    top(g)->dead = true;
}

static void do_return(gen *g, node *s)
{
    ctx *f = NULL;
    for (int i = g->ncx - 1; i >= 0; i--)
        if (g->cx[i].kind == CX_FUNC) {
            f = &g->cx[i];
            break;
        }
    if (s->a && f && f->ret) {
        val v = expr(g, s->a);
        lpath p = { f->ret, 0, NOREG, 0, 0, f->ret->n, ident(g, 0, f->ret->n) };
        write_path(g, &p, v);
    }
    if (top(g)->kind == CX_FUNC) {
        top(g)->dead = true;
        return;
    }
    jump(g, S_RETURN, s->line);
}

static void block(gen *g, node *b)
{
    for (int i = 0; i < b->narg && !top(g)->dead; i++)
        stmt(g, b->arg[i]);
}

static void decl(gen *g, node *s)
{
    val init, *ip = NULL;
    if (s->a && !(s->sym->constant && s->sym->val)) {
        init = expr(g, s->a);
        ip = &init;
    }
    declare_local(g, s->sym, ip);
}

static void if_stmt(gen *g, node *s)
{
    int c = scalar(g, s->a);
    if (isk(c)) {
        node *t = kval(g, c) != 0 ? s->b : s->c;
        if (t)
            stmt(g, t);
        return;
    }
    c = copy(g, c);
    int saved = g->epoch;
    bool jumps = has_jump(s->b) || has_jump(s->c);
    bool skip = cost(s->b) + cost(s->c) > 24;
    homes hs = { 0 };
    if (skip)
        hs = region(g, s->b, s->c, NULL, NULL);
    int parent = g->ncx - 1;
    int m = bin(g, I_MUL, cm(g), c);
    if (jumps || skip) {
        int h = newhome(g);
        mov_into(g, h, m);
        m = h;
    }
    int lelse = newlabel(g), lend = newlabel(g);
    ctx *x = push(g, CX_IF, m);
    x->home = jumps;
    fresh_epoch(g);
    if (skip)
        emit(g, I_JNONE, lelse, m, 0, 0, 0, 0);
    stmt(g, s->b);
    if (skip)
        sync_homes(g, &hs);
    pop(g);
    place(g, lelse);
    if (s->c) {
        int pm = g->cx[parent].cur;
        int me = bin(g, I_ANDN, pm, c);
        if (jumps || skip) {
            int h = newhome(g);
            mov_into(g, h, me);
            me = h;
        }
        x = push(g, CX_IF, me);
        x->home = jumps;
        fresh_epoch(g);
        if (skip)
            emit(g, I_JNONE, lend, me, 0, 0, 0, 0);
        stmt(g, s->c);
        if (skip)
            sync_homes(g, &hs);
        pop(g);
    }
    place(g, lend);
    if (jumps)
        fresh_epoch(g);
    else
        g->epoch = saved;
}

/* for (int i = A; i < B; i++) with constants and nothing else changing i */
static bool unrollable(gen *g, node *s, symbol **iv, float *vals, int *n)
{
    node *in = s->a, *c = s->b, *st = s->c;
    if (!in || !c || !st || in->kind != S_DECL || !in->a || in->a->kind != N_CONST)
        return false;
    symbol *v = in->sym;
    if (!type_scalar(v->ty) || v->ty->base == B_BOOL)
        return false;
    if (c->kind != N_BIN || c->a->kind != N_VAR || c->a->sym != v || c->b->kind != N_CONST)
        return false;
    float step;
    if ((st->kind == N_POSTINC || st->kind == N_PREINC) && st->a->kind == N_VAR && st->a->sym == v)
        step = 1;
    else if ((st->kind == N_POSTDEC || st->kind == N_PREDEC) && st->a->kind == N_VAR && st->a->sym == v)
        step = -1;
    else if (st->kind == N_ASSIGN && (st->op == OP_ADD || st->op == OP_SUB) && st->a->kind == N_VAR &&
             st->a->sym == v && st->b->kind == N_CONST)
        step = st->op == OP_ADD ? st->b->val[0] : -st->b->val[0];
    else
        return false;
    if (step == 0)
        return false;
    /* the body must not change i */
    {
        /* a small walk for writes to v */
        node *todo[512];
        int nt = 0;
        todo[nt++] = s->d;
        while (nt) {
            node *x = todo[--nt];
            if (!x)
                continue;
            if ((x->kind == N_ASSIGN || x->kind == N_PREINC || x->kind == N_PREDEC || x->kind == N_POSTINC ||
                 x->kind == N_POSTDEC) && root_sym(x->a) == v)
                return false;
            if (x->kind == N_CALL)
                for (int i = 0; i < x->narg; i++)
                    if (root_sym(x->arg[i]) == v && x->fn &&
                        (x->fn->param[i]->qual == Q_OUT || x->fn->param[i]->qual == Q_INOUT))
                        return false;
            if (nt + 4 + x->narg > 512)
                return false;
            todo[nt++] = x->a;
            todo[nt++] = x->b;
            todo[nt++] = x->c;
            todo[nt++] = x->d;
            for (int i = 0; i < x->narg; i++)
                todo[nt++] = x->arg[i];
        }
    }
    float x = in->a->val[0], end = c->b->val[0];
    bool isint = v->ty->base == B_INT;
    int k = 0;
    for (;;) {
        bool go;
        switch (c->op) {
        case OP_LT: go = x < end; break;
        case OP_LE: go = x <= end; break;
        case OP_GT: go = x > end; break;
        case OP_GE: go = x >= end; break;
        case OP_NE: go = x != end; break;
        default: return false;
        }
        if (!go)
            break;
        if (k >= 64)
            return false;
        vals[k++] = x;
        x += step;
        if (isint)
            x = truncf(x);
    }
    int body = cost(s->d);
    if (k * body > 6000)
        return false;
    *iv = v;
    *n = k;
    return true;
}

static void loop_stmt(gen *g, node *s)
{
    int saved = g->epoch;
    if (s->kind == S_FOR) {
        symbol *iv;
        float vals[64];
        int nv;
        if (unrollable(g, s, &iv, vals, &nv)) {
            bool jumps = has_jump(s->d);
            vinfo *v = declare_local(g, iv, NULL);
            if (!jumps) {
                for (int i = 0; i < nv && !top(g)->dead; i++) {
                    v->bind[0] = konst(g, vals[i]);
                    v->ro = true;
                    stmt(g, s->d);
                }
                v->bind[0] = konst(g, nv ? vals[nv - 1] : 0);
                return;
            }
            homes hs = region(g, s->d, NULL, NULL, NULL);
            int L = newhome(g), I = newhome(g);
            mov_into(g, L, cm(g));
            ctx *x = push(g, CX_LOOP, I);
            x->L = L;
            x->home = true;
            int lexit = newlabel(g);
            for (int i = 0; i < nv; i++) {
                if (i) {
                    sync_homes(g, &hs);
                    emit(g, I_JNONE, lexit, L, 0, 0, 0, 0);
                }
                mov_into(g, I, L);
                top(g)->cur = I;
                top(g)->dead = false;
                fresh_epoch(g);
                v->bind[0] = konst(g, vals[i]);
                v->ro = true;
                stmt(g, s->d);
            }
            sync_homes(g, &hs);
            place(g, lexit);
            pop(g);
            if (has_return(s->d))
                fresh_epoch(g);
            else
                g->epoch = saved;
            return;
        }
    }
    if (s->kind == S_FOR && s->a)
        stmt(g, s->a);
    homes hs = region(g, s->b, s->c, s->d, NULL);
    int L = newhome(g), I = newhome(g);
    mov_into(g, L, cm(g));
    ctx *x = push(g, CX_LOOP, L);
    x->L = L;
    x->home = true;
    int ltop = newlabel(g), lexit = newlabel(g);
    fresh_epoch(g);
    place(g, ltop);
    if (s->kind == S_DO) {
        mov_into(g, I, L);
        x->cur = I;
        fresh_epoch(g);
        stmt(g, s->d);
        x = top(g);
        x->cur = L;
        x->dead = false;
        fresh_epoch(g);
        int c = scalar(g, s->b);
        alu_into(g, I_MUL, L, L, c, 0);
        sync_homes(g, &hs);
        emit(g, I_JANY, ltop, L, 0, 0, 0, 0);
    } else {
        if (s->b) {
            int c = scalar(g, s->b);
            alu_into(g, I_MUL, L, L, c, 0);
        }
        sync_homes(g, &hs);
        emit(g, I_JNONE, lexit, L, 0, 0, 0, 0);
        mov_into(g, I, L);
        x->cur = I;
        fresh_epoch(g);
        stmt(g, s->d);
        x = top(g);
        x->cur = L;
        x->dead = false;
        fresh_epoch(g);
        if (s->kind == S_FOR && s->c)
            expr(g, s->c);
        sync_homes(g, &hs);
        emit(g, I_JMP, ltop, 0, 0, 0, 0, 0);
    }
    place(g, lexit);
    pop(g);
    if (has_return(s->d))
        fresh_epoch(g);
    else
        g->epoch = saved;
}

static void stmt(gen *g, node *s)
{
    if (!s || top(g)->dead)
        return;
    switch (s->kind) {
    case S_EXPR:
        if (s->a)
            expr(g, s->a);
        break;
    case S_DECL:
        decl(g, s);
        break;
    case S_BLOCK:
        block(g, s);
        break;
    case S_IF:
        if_stmt(g, s);
        break;
    case S_FOR: case S_WHILE: case S_DO:
        loop_stmt(g, s);
        break;
    case S_BREAK: case S_CONTINUE:
        if (top(g)->kind == CX_LOOP && s->kind == S_BREAK) {
            /* at the loop's own level: those lanes leave the loop */
            alu_into(g, I_ANDN, top(g)->L, top(g)->L, copy(g, cm(g)), 0);
            top(g)->dead = true;
        } else if (top(g)->kind == CX_LOOP)
            top(g)->dead = true;
        else
            jump(g, s->kind, s->line);
        break;
    case S_RETURN:
        do_return(g, s);
        break;
    case S_DISCARD: {
        g->uses_discard = true;
        int m = cm(g);
        if (isk(m)) {
            if (kval(g, m) != 0) {
                mov_into(g, g->kill->base, g->k1);
                top(g)->dead = true;
            }
        } else
            alu_into(g, I_MAX, g->kill->base, g->kill->base, m, 0);
        break;
    }
    case S_EMPTY:
        break;
    }
}

/* ---------- functions ---------- */

static bool same_sig(func *a, func *b)
{
    if (a->nparam != b->nparam || strcmp(a->name, b->name))
        return false;
    for (int i = 0; i < a->nparam; i++)
        if (!type_same(a->param[i]->ty, b->param[i]->ty))
            return false;
    return true;
}

/* a prototype's body, perhaps in another shader of the same stage */
static func *resolve(gen *g, func *f, int line)
{
    if (f->body)
        return f;
    for (int u = 0; u < g->nunits; u++)
        for (int i = 0; i < g->units[u]->nfuncs; i++) {
            func *h = g->units[u]->funcs[i];
            if (h->body && same_sig(h, f))
                return h;
        }
    cc_error(g->c, line, "함수 %s의 본문이 없음 (function declared but not defined)", f->name);
    longjmp(g->c->bail, 1);
}

static val inline_call(gen *g, node *n)
{
    func *f = resolve(g, n->fn, n->line);
    if (f->busy) {
        cc_error(g->c, n->line, "함수 %s가 자기 자신을 부름: 재귀는 안 됨 (recursion)", f->name);
        longjmp(g->c->bail, 1);
    }
    if (++g->inl > 64) {
        cc_error(g->c, n->line, "함수 호출이 너무 깊음 (calls nested too deeply)");
        longjmp(g->c->bail, 1);
    }
    /* arguments first, in the caller's lanes */
    int np = f->nparam;
    val *in = cc_alloc(g->c, (np + 1) * sizeof *in);
    lpath *outp = cc_alloc(g->c, (np + 1) * sizeof *outp);
    for (int i = 0; i < np; i++) {
        symbol *prm = f->param[i];
        if (prm->qual == Q_OUT || prm->qual == Q_INOUT) {
            outp[i] = path(g, n->arg[i]);
            if (prm->qual == Q_INOUT)
                in[i] = read_path(g, &outp[i]);
        } else
            in[i] = expr(g, n->arg[i]);
    }
    int callmask = cm(g);
    int callepoch = g->epoch;
    f->busy = true;
    for (int i = 0; i < np; i++) {
        symbol *prm = f->param[i];
        vinfo *v = declare_local(g, prm, prm->qual == Q_OUT ? NULL : &in[i]);
        v->ro = false;
    }
    vinfo *ret = NULL;
    bool nested = nested_return(f->body, true);
    if (f->ret != &t_void) {
        ret = vi_new(g, NULL, "<return>", f->ret);
        if (nested)
            vi_mem(g, ret);
    }
    int F = callmask;
    if (nested) {
        F = newhome(g);
        mov_into(g, F, callmask);
    }
    ctx *x = push(g, CX_FUNC, F);
    x->home = nested;
    x->ret = ret;
    stmt(g, f->body);
    pop(g);
    f->busy = false;
    g->inl--;
    g->epoch = callepoch;
    /* out parameters go back in the caller's lanes */
    for (int i = 0; i < np; i++) {
        symbol *prm = f->param[i];
        if (prm->qual == Q_OUT || prm->qual == Q_INOUT) {
            vinfo *v = getvar(g, prm, n->line);
            val pv = { v->n, v->bind };
            val cp = vnew(g, v->n);
            for (int k = 0; k < v->n; k++)
                cp.r[k] = copy(g, pv.r[k]);
            write_path(g, &outp[i], cp);
        }
    }
    if (!ret)
        return zeros(g, 1);
    val r = vnew(g, ret->n);
    for (int i = 0; i < ret->n; i++)
        r.r[i] = copy(g, ret->bind[i]);
    return r;
}

/* ---------- a whole stage ---------- */

static void mark_dyn(node *n, int depth)
{
    if (!n || depth > 200)
        return;
    if (n->kind == N_INDEX && n->b && n->b->kind != N_CONST) {
        symbol *s = root_sym(n->a);
        if (s)
            s->dyn = 1;
    }
    mark_dyn(n->a, depth + 1);
    mark_dyn(n->b, depth + 1);
    mark_dyn(n->c, depth + 1);
    mark_dyn(n->d, depth + 1);
    for (int i = 0; i < n->narg; i++)
        mark_dyn(n->arg[i], depth + 1);
}

void glsl_gen_stage(gen *g, int stage, unit **units, int nu)
{
    g->stage = stage;
    g->units = units;
    g->nunits = nu;
    g->code = NULL;
    g->ncode = g->capcode = 0;
    g->label = NULL;
    g->nlabel = g->caplabel = 0;
    g->kv = NULL;
    g->nk = g->capk = 0;
    g->kh = NULL;
    g->capkh = 0;
    g->nt = g->nm = 0;
    g->tmut = NULL;
    g->captmut = 0;
    g->texs = NOREG;
    g->vars = NULL;
    g->nvars = g->capvars = 0;
    g->gvars = NULL;
    g->ngvars = g->capgvars = 0;
    g->ncx = 0;
    g->epoch = g->nepoch = 0;
    g->inl = 0;
    g->quads = false;
    g->k0 = konst(g, 0);
    g->k1 = konst(g, 1);

    func *mainf = NULL;
    for (int u = 0; u < nu; u++) {
        unit *x = units[u];
        for (int i = 0; i < x->nfuncs; i++)
            mark_dyn(x->funcs[i]->body, 0);
        for (int i = 0; i < x->ninit; i++)
            mark_dyn(x->init[i], 0);
        if (x->main) {
            if (mainf)
                cc_error(g->c, 0, "%s 셰이더에 main이 둘 (two main functions)",
                         stage == GLSL_VERTEX ? "꼭짓점" : "조각");
            mainf = x->main;
        }
    }
    if (!mainf) {
        cc_error(g->c, 0, "%s 셰이더에 main이 없음 (no main function)", stage == GLSL_VERTEX ? "꼭짓점" : "조각");
        longjmp(g->c->bail, 1);
    }
    int F = g->k1;
    bool nested = nested_return(mainf->body, true);
    if (nested) {
        F = newhome(g);
        mov_into(g, F, g->k1);
    }
    ctx *fx = push(g, CX_FUNC, F);
    fx->home = nested;

    /* globals exist from the start, so loops see them */
    for (int u = 0; u < nu; u++)
        for (int i = 0; i < units[u]->nglobals; i++) {
            symbol *s = units[u]->globals[i];
            global(g, s->name, s->ty, s->qual, s->builtin, s);
        }
    g->kill = NULL;
    if (stage == GLSL_FRAGMENT) {
        g->kill = vi_new(g, NULL, "<kill>", &t_float);
        vi_mem(g, g->kill);
    }
    for (int u = 0; u < nu; u++)
        for (int i = 0; i < units[u]->ninit; i++) {
            node *d = units[u]->init[i];
            symbol *s = d->sym;
            if (s->qual == Q_CONST && s->constant)
                continue;
            vinfo *v = getvar(g, s, d->line);
            val iv = expr(g, d->a);
            lpath p = { v, 0, NOREG, 0, 0, v->n, ident(g, 0, v->n) };
            write_path(g, &p, iv);
        }
    mainf->busy = true;
    stmt(g, mainf->body);
    mainf->busy = false;
    g->cx[0].dead = false;
    g->cx[0].cur = g->k1;

    /* the outputs */
    for (int i = 0; i < g->ngvars; i++) {
        vinfo *v = g->gvars[i];
        if (v->kind != VK_OUTPUT)
            continue;
        if (stage == GLSL_VERTEX && v->oid == O_POINTSIZE && !v->vout && v->written)
            g->writes_pointsize = true;
        if (stage == GLSL_FRAGMENT && !v->written)
            continue;
        if (stage == GLSL_FRAGMENT) {
            if (v->oid == O_DEPTH)
                g->writes_depth = true;
            else {
                int bufs = (v->oid + v->n + 3) / 4;
                if (bufs > g->ndrawbuf)
                    g->ndrawbuf = bufs;
            }
        }
        for (int k = 0; k < v->n; k++) {
            int o = v->vout ? REG(RK_VO, v->oid + k) : REG(RK_O, v->oid + k);
            mov_into(g, o, v->bind[k]);
        }
    }
    if (stage == GLSL_FRAGMENT) {
        mov_into(g, REG(RK_O, O_KILL), g->kill->base);
        if (!g->ndrawbuf)
            g->ndrawbuf = 1;
    }
    emit(g, I_END, 0, 0, 0, 0, 0, 0);

    /* labels to positions */
    for (int i = 0; i < g->ncode; i++) {
        ins *x = &g->code[i];
        if (x->op == I_JMP || x->op == I_JNONE || x->op == I_JANY)
            x->d = g->label[x->d];
    }
    struct vcode *o = &g->out[stage];
    o->code = g->code;
    o->ncode = g->ncode;
    o->kv = g->kv;
    o->nk = g->nk;
    o->nt = g->nt;
    o->nm = g->nm;
    o->quads = g->quads;
}
