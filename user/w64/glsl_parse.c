/*
 * glsl_parse.c: GLSL 1.10/1.20 (and the common part of 1.30) parsed and
 * type-checked into a tree.
 *
 * Every expression gets its type here, with the implicit int to float
 * conversion of 1.20 made explicit, so the code generator never has to
 * think about types again.  Built-in variables, uniforms and functions
 * are declared as the specification lists them.
 *
 * SPDX-License-Identifier: MIT
 */
#include "glsl_int.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- types ---------- */

#define SCAL(b) { .base = b, .rows = 1, .cols = 1, .slots = 1 }
type t_void = { .base = B_VOID }, t_float = SCAL(B_FLOAT), t_int = SCAL(B_INT), t_bool = SCAL(B_BOOL);
type t_vec[5], t_ivec[5], t_bvec[5], t_mat[5][5], t_sampler[8];

static void init_types(void)
{
    static bool done;
    if (done)
        return;
    done = true;
    t_vec[1] = t_float;
    t_ivec[1] = t_int;
    t_bvec[1] = t_bool;
    for (int n = 2; n <= 4; n++) {
        t_vec[n] = (type){ .base = B_FLOAT, .rows = n, .cols = 1, .slots = n };
        t_ivec[n] = (type){ .base = B_INT, .rows = n, .cols = 1, .slots = n };
        t_bvec[n] = (type){ .base = B_BOOL, .rows = n, .cols = 1, .slots = n };
        for (int r = 2; r <= 4; r++)
            t_mat[n][r] = (type){ .base = B_FLOAT, .rows = r, .cols = n, .slots = n * r };
    }
    for (int s = 1; s < 8; s++)
        t_sampler[s] = (type){ .base = B_SAMPLER, .samp = s, .slots = 1, .rows = 1, .cols = 1 };
}

int type_slots(const type *t) { return t->slots; }

bool type_eq(const type *a, const type *b)
{
    if (a == b)
        return true;
    if (a->base != b->base)
        return false;
    switch (a->base) {
    case B_ARRAY:
        return a->len == b->len && type_eq(a->elem, b->elem);
    case B_STRUCT:
        return false;   /* structs are the same only when they are one */
    case B_SAMPLER:
        return a->samp == b->samp;
    default:
        return a->rows == b->rows && a->cols == b->cols;
    }
}

bool type_scalar(const type *t) { return t->base >= B_FLOAT && t->base <= B_BOOL && t->rows == 1 && t->cols == 1; }
bool type_vector(const type *t) { return t->base >= B_FLOAT && t->base <= B_BOOL && t->rows > 1 && t->cols == 1; }
bool type_matrix(const type *t) { return t->base == B_FLOAT && t->cols > 1; }
bool type_numeric(const type *t) { return t->base >= B_FLOAT && t->base <= B_BOOL; }

type *type_vecof(int base, int n)
{
    return base == B_FLOAT ? &t_vec[n] : base == B_INT ? &t_ivec[n] : &t_bvec[n];
}

type *type_array(cc *c, type *elem, int len)
{
    type *t = cc_alloc(c, sizeof *t);
    t->base = B_ARRAY;
    t->elem = elem;
    t->len = len;
    t->slots = elem->slots * len;
    t->rows = t->cols = 1;
    return t;
}

const char *type_str(const type *t, char *buf, size_t n)
{
    static const char *const sn[] = { "", "sampler1D", "sampler2D", "sampler3D", "samplerCube",
                                      "sampler1DShadow", "sampler2DShadow", "" };
    char sub[64];
    switch (t->base) {
    case B_VOID: snprintf(buf, n, "void"); break;
    case B_SAMPLER: snprintf(buf, n, "%s", sn[t->samp & 7]); break;
    case B_STRUCT: snprintf(buf, n, "%s", t->name ? t->name : "struct"); break;
    case B_ARRAY: snprintf(buf, n, "%s[%d]", type_str(t->elem, sub, sizeof sub), t->len); break;
    default:
        if (t->cols > 1) {
            if (t->cols == t->rows)
                snprintf(buf, n, "mat%d", t->cols);
            else
                snprintf(buf, n, "mat%dx%d", t->cols, t->rows);
        } else if (t->rows == 1)
            snprintf(buf, n, "%s", t->base == B_FLOAT ? "float" : t->base == B_INT ? "int" : "bool");
        else
            snprintf(buf, n, "%svec%d", t->base == B_FLOAT ? "" : t->base == B_INT ? "i" : "b", t->rows);
    }
    return buf;
}

unsigned type_gl(const type *t)
{
    switch (t->base) {
    case B_SAMPLER: {
        static const unsigned s[] = { 0, 0x8B5D, 0x8B5E, 0x8B5F, 0x8B60, 0x8B61, 0x8B62, 0 };
        return s[t->samp & 7];
    }
    case B_FLOAT:
        if (t->cols > 1) {
            static const unsigned m[5][5] = {
                [2] = { [2] = 0x8B5A, [3] = 0x8B65, [4] = 0x8B66 },
                [3] = { [2] = 0x8B67, [3] = 0x8B5B, [4] = 0x8B68 },
                [4] = { [2] = 0x8B69, [3] = 0x8B6A, [4] = 0x8B5C },
            };
            return m[t->cols][t->rows];
        }
        return t->rows == 1 ? 0x1406 : 0x8B50 + t->rows - 2;
    case B_INT:
        return t->rows == 1 ? 0x1404 : 0x8B53 + t->rows - 2;
    case B_BOOL:
        return t->rows == 1 ? 0x8B56 : 0x8B57 + t->rows - 2;
    }
    return 0;
}

/* ---------- the parser's state ---------- */

typedef struct tdef { const char *name; type *ty; int depth; } tdef;

typedef struct ps {
    cc *c;
    token *t;
    int pos;
    int stage;
    unit *u;
    symbol **syms; int nsyms, capsyms;
    int depth;
    tdef *tdefs; int ntdefs, captdefs;
    func **fns; int nfns, capfns;     /* heads of overload chains */
    func *cur;                         /* function being parsed */
    int loops;
    int nfsout;                        /* user fragment outputs (1.30 out) */
} ps;

static token *peek(ps *p) { return &p->t[p->pos]; }
static token *peek2(ps *p) { return p->t[p->pos].kind == TK_EOF ? &p->t[p->pos] : &p->t[p->pos + 1]; }
static int line(ps *p) { return p->t[p->pos].line; }
static bool tis(const token *t, const char *s) { return (t->kind == TK_PUNCT || t->kind == TK_IDENT) && !strcmp(t->s, s); }
static bool at(ps *p, const char *s) { return tis(peek(p), s); }

static bool accept(ps *p, const char *s)
{
    if (at(p, s)) {
        p->pos++;
        return true;
    }
    return false;
}

static void expect(ps *p, const char *s)
{
    if (!accept(p, s)) {
        token *t = peek(p);
        cc_error(p->c, t->line, "'%s'가 와야 하는데 '%s'가 옴 (expected '%s')", s,
                 t->kind == TK_EOF ? "끝" : t->s, s);
        /* skip one token so the parse goes on */
        if (t->kind != TK_EOF)
            p->pos++;
    }
}

static node *mk(ps *p, int kind, int ln)
{
    node *n = cc_alloc(p->c, sizeof *n);
    n->kind = kind;
    n->line = ln;
    return n;
}

/* ---------- symbols ---------- */

static void push_sym(ps *p, symbol *s)
{
    if (p->nsyms == p->capsyms) {
        int cap = p->capsyms ? p->capsyms * 2 : 256;
        symbol **n = cc_alloc(p->c, cap * sizeof *n);
        if (p->nsyms)
            memcpy(n, p->syms, p->nsyms * sizeof *n);
        p->syms = n;
        p->capsyms = cap;
    }
    p->syms[p->nsyms++] = s;
}

static symbol *lookup(ps *p, const char *name)
{
    for (int i = p->nsyms - 1; i >= 0; i--)
        if (p->syms[i]->name == name)
            return p->syms[i];
    return NULL;
}

static func *lookup_fn(ps *p, const char *name)
{
    for (int i = 0; i < p->nfns; i++)
        if (p->fns[i]->name == name)
            return p->fns[i];
    return NULL;
}

static type *lookup_type(ps *p, const char *name)
{
    for (int i = p->ntdefs - 1; i >= 0; i--)
        if (p->tdefs[i].name == name)
            return p->tdefs[i].ty;
    return NULL;
}

static symbol *declare(ps *p, const char *name, type *ty, int qual, int ln)
{
    /* a name may be declared once per scope */
    for (int i = p->nsyms - 1; i >= 0; i--) {
        symbol *o = p->syms[i];
        if (o->depth < p->depth)
            break;
        if (o->name == name) {
            cc_error(p->c, ln, "%s를 이미 선언함 (redeclared)", name);
            break;
        }
    }
    symbol *s = cc_alloc(p->c, sizeof *s);
    s->name = name;
    s->ty = ty;
    s->qual = qual;
    s->global = p->depth == 0;
    s->line = ln;
    s->reg = -1;
    s->depth = p->depth;
    push_sym(p, s);
    return s;
}

static void scope_in(ps *p) { p->depth++; }
static void scope_out(ps *p)
{
    while (p->nsyms && p->syms[p->nsyms - 1]->depth >= p->depth)
        p->nsyms--;
    while (p->ntdefs && p->tdefs[p->ntdefs - 1].depth >= p->depth)
        p->ntdefs--;
    p->depth--;
}

/* ---------- constants ---------- */

static node *mk_const(ps *p, type *t, int ln)
{
    node *n = mk(p, N_CONST, ln);
    n->ty = t;
    n->val = cc_alloc(p->c, (t->slots + 1) * sizeof(float));
    return n;
}

static node *mk_fconst(ps *p, float v, int ln)
{
    node *n = mk_const(p, &t_float, ln);
    n->val[0] = v;
    return n;
}

static node *mk_iconst(ps *p, int v, int ln)
{
    node *n = mk_const(p, &t_int, ln);
    n->val[0] = (float)v;
    return n;
}

/*
 * Works out a constant expression (array sizes, const initializers);
 * returns NULL when it isn't one.  Only what array sizes and const
 * variables need: the code generator folds everything else.
 */
static float *fold(ps *p, node *n);

static float *fold_args(ps *p, node *n, float **out)
{
    for (int i = 0; i < n->narg; i++)
        if (!(out[i] = fold(p, n->arg[i])))
            return NULL;
    return (float *)1;
}

static float *fold(ps *p, node *n)
{
    if (!n)
        return NULL;
    float *r;
    switch (n->kind) {
    case N_CONST:
        return n->val;
    case N_VAR:
        return n->sym->constant ? n->sym->val : NULL;
    case N_CTOR: {
        /* only constructors that line up component for component */
        float *v[64];
        if (n->narg > 64 || !fold_args(p, n, v))
            return NULL;
        r = cc_alloc(p->c, (n->ty->slots + 1) * sizeof *r);
        int k = 0;
        if (n->ty->base == B_STRUCT || n->ty->base == B_ARRAY) {
            /* the arguments have the members' and elements' own types */
            for (int i = 0; i < n->narg && k < n->ty->slots; i++)
                for (int j = 0; j < n->arg[i]->ty->slots && k < n->ty->slots; j++)
                    r[k++] = v[i][j];
            return r;
        }
        if (type_matrix(n->ty)) {
            if (n->narg == 1 && type_matrix(n->arg[0]->ty))
                return NULL;     /* left to the code generator */
            if (n->narg == 1 && type_scalar(n->arg[0]->ty)) {
                for (int c = 0; c < n->ty->cols; c++)
                    for (int row = 0; row < n->ty->rows; row++)
                        r[c * n->ty->rows + row] = c == row ? v[0][0] : 0;
                return r;
            }
        }
        if (n->narg == 1 && type_scalar(n->arg[0]->ty)) {
            for (int i = 0; i < n->ty->slots; i++)
                r[i] = v[0][0];
        } else
            for (int i = 0; i < n->narg && k < n->ty->slots; i++)
                for (int j = 0; j < n->arg[i]->ty->slots && k < n->ty->slots; j++)
                    r[k++] = v[i][j];
        for (int i = 0; i < n->ty->slots; i++) {
            if (n->ty->base == B_INT)
                r[i] = truncf(r[i]);
            else if (n->ty->base == B_BOOL)
                r[i] = r[i] != 0;
        }
        return r;
    }
    case N_UN: {
        float *a = fold(p, n->a);
        if (!a)
            return NULL;
        r = cc_alloc(p->c, (n->ty->slots + 1) * sizeof *r);
        for (int i = 0; i < n->ty->slots; i++)
            r[i] = n->op == OP_NEG ? -a[i] : n->op == OP_NOT ? !a[i] : a[i];
        return r;
    }
    case N_BIN: {
        if (type_matrix(n->a->ty) || type_matrix(n->b->ty))
            return NULL;
        float *a = fold(p, n->a), *b = fold(p, n->b);
        if (!a || !b)
            return NULL;
        r = cc_alloc(p->c, (n->ty->slots + 1) * sizeof *r);
        int na = n->a->ty->slots, nb = n->b->ty->slots;
        if (n->op == OP_EQ || n->op == OP_NE) {
            bool eq = na == nb;
            for (int i = 0; eq && i < na; i++)
                eq = a[i] == b[i];
            r[0] = n->op == OP_EQ ? eq : !eq;
            return r;
        }
        bool isint = n->ty->base == B_INT;
        for (int i = 0; i < n->ty->slots; i++) {
            float x = a[na == 1 ? 0 : i], y = b[nb == 1 ? 0 : i];
            switch (n->op) {
            case OP_ADD: r[i] = x + y; break;
            case OP_SUB: r[i] = x - y; break;
            case OP_MUL: r[i] = x * y; break;
            case OP_DIV:
                if (isint) {
                    if (!y) return NULL;
                    r[i] = truncf(x / y);
                } else
                    r[i] = x / y;
                break;
            case OP_MOD: if (!y) return NULL; r[i] = fmodf(x, y); break;
            case OP_LT: r[i] = x < y; break;
            case OP_GT: r[i] = x > y; break;
            case OP_LE: r[i] = x <= y; break;
            case OP_GE: r[i] = x >= y; break;
            case OP_AND: r[i] = x && y; break;
            case OP_OR: r[i] = x || y; break;
            case OP_XOR: r[i] = (x != 0) != (y != 0); break;
            default: return NULL;
            }
        }
        return r;
    }
    case N_COND: {
        float *a = fold(p, n->a);
        if (!a)
            return NULL;
        return fold(p, a[0] ? n->b : n->c);
    }
    case N_SWIZZLE: {
        float *a = fold(p, n->a);
        if (!a)
            return NULL;
        r = cc_alloc(p->c, 4 * sizeof *r);
        for (int i = 0; i < n->nswz; i++)
            r[i] = a[n->swz[i]];
        return r;
    }
    case N_INDEX: {
        float *a = fold(p, n->a), *b = fold(p, n->b);
        if (!a || !b)
            return NULL;
        int i = (int)b[0], len = n->a->ty->base == B_ARRAY ? n->a->ty->len :
                                  type_matrix(n->a->ty) ? n->a->ty->cols : n->a->ty->rows;
        if (i < 0 || i >= len)
            return NULL;
        return a + i * n->ty->slots;
    }
    case N_FIELD: {
        float *a = fold(p, n->a);
        if (!a)
            return NULL;
        int off = 0;
        for (int i = 0; i < n->field; i++)
            off += n->a->ty->memt[i]->slots;
        return a + off;
    }
    case N_BUILTIN:
        return NULL;
    }
    return NULL;
}

/* ---------- conversions ---------- */

static node *convert(ps *p, node *n, type *to)
{
    if (!n || type_eq(n->ty, to))
        return n;
    /* 1.20's implicit conversion: int to float, ivecN to vecN */
    if (to->base == B_FLOAT && n->ty->base == B_INT && to->rows == n->ty->rows && to->cols == n->ty->cols) {
        if (n->kind == N_CONST) {
            node *k = mk_const(p, to, n->line);
            memcpy(k->val, n->val, to->slots * sizeof(float));
            return k;
        }
        node *c = mk(p, N_CTOR, n->line);
        c->ty = to;
        c->arg = cc_alloc(p->c, sizeof *c->arg);
        c->arg[0] = n;
        c->narg = 1;
        return c;
    }
    return NULL;
}

static bool can_convert(const type *from, const type *to)
{
    return type_eq(from, to) ||
           (to->base == B_FLOAT && from->base == B_INT && to->rows == from->rows && to->cols == from->cols);
}

static char tb1[64], tb2[64];
#define TS(t) type_str(t, tb1, sizeof tb1)
#define TS2(t) type_str(t, tb2, sizeof tb2)

/* ---------- types in the source ---------- */

node *glsl_parse_cond(ps *p);
node *glsl_parse_expr(ps *p);

static type *parse_struct(ps *p);

static bool is_precision(const token *t)
{
    return tis(t, "lowp") || tis(t, "mediump") || tis(t, "highp");
}

/* the type a name stands for, or NULL */
static type *named_type(ps *p, const token *t)
{
    if (t->kind != TK_IDENT)
        return NULL;
    const char *s = t->s;
    static const struct { const char *n; int b, r, c, samp; } bt[] = {
        { "void", B_VOID, 0, 0, 0 }, { "float", B_FLOAT, 1, 1, 0 }, { "int", B_INT, 1, 1, 0 },
        { "bool", B_BOOL, 1, 1, 0 }, { "uint", B_INT, 1, 1, 0 },
        { "vec2", B_FLOAT, 2, 1, 0 }, { "vec3", B_FLOAT, 3, 1, 0 }, { "vec4", B_FLOAT, 4, 1, 0 },
        { "ivec2", B_INT, 2, 1, 0 }, { "ivec3", B_INT, 3, 1, 0 }, { "ivec4", B_INT, 4, 1, 0 },
        { "uvec2", B_INT, 2, 1, 0 }, { "uvec3", B_INT, 3, 1, 0 }, { "uvec4", B_INT, 4, 1, 0 },
        { "bvec2", B_BOOL, 2, 1, 0 }, { "bvec3", B_BOOL, 3, 1, 0 }, { "bvec4", B_BOOL, 4, 1, 0 },
        { "mat2", B_FLOAT, 2, 2, 0 }, { "mat3", B_FLOAT, 3, 3, 0 }, { "mat4", B_FLOAT, 4, 4, 0 },
        { "mat2x2", B_FLOAT, 2, 2, 0 }, { "mat2x3", B_FLOAT, 3, 2, 0 }, { "mat2x4", B_FLOAT, 4, 2, 0 },
        { "mat3x2", B_FLOAT, 2, 3, 0 }, { "mat3x3", B_FLOAT, 3, 3, 0 }, { "mat3x4", B_FLOAT, 4, 3, 0 },
        { "mat4x2", B_FLOAT, 2, 4, 0 }, { "mat4x3", B_FLOAT, 3, 4, 0 }, { "mat4x4", B_FLOAT, 4, 4, 0 },
        { "sampler1D", B_SAMPLER, 1, 1, GLSL_S1D }, { "sampler2D", B_SAMPLER, 1, 1, GLSL_S2D },
        { "sampler3D", B_SAMPLER, 1, 1, GLSL_S3D }, { "samplerCube", B_SAMPLER, 1, 1, GLSL_SCUBE },
        { "sampler1DShadow", B_SAMPLER, 1, 1, GLSL_S1DSHADOW },
        { "sampler2DShadow", B_SAMPLER, 1, 1, GLSL_S2DSHADOW },
        { "sampler2DRect", B_SAMPLER, 1, 1, GLSL_S2D },
        { NULL, 0, 0, 0, 0 }
    };
    for (int i = 0; bt[i].n; i++)
        if (!strcmp(s, bt[i].n)) {
            switch (bt[i].b) {
            case B_VOID: return &t_void;
            case B_SAMPLER: return &t_sampler[bt[i].samp];
            default:
                if (bt[i].c > 1)
                    return &t_mat[bt[i].c][bt[i].r];
                return type_vecof(bt[i].b, bt[i].r);
            }
        }
    return lookup_type(p, s);
}

static type *parse_type(ps *p)
{
    while (is_precision(peek(p)))
        p->pos++;
    if (at(p, "struct"))
        return parse_struct(p);
    type *t = named_type(p, peek(p));
    if (!t) {
        cc_error(p->c, line(p), "타입이 와야 하는데 '%s'가 옴 (expected a type)", peek(p)->s ? peek(p)->s : "끝");
        p->pos++;
        return &t_float;
    }
    p->pos++;
    return t;
}

static int parse_array_size(ps *p)
{
    /* after '[': returns the size, 0 when empty */
    if (accept(p, "]"))
        return 0;
    int ln = line(p);
    node *e = glsl_parse_cond(p);
    expect(p, "]");
    float *v = fold(p, e);
    if (!v || !e->ty || e->ty->base != B_INT || !type_scalar(e->ty)) {
        cc_error(p->c, ln, "배열 크기는 정수 상수여야 함 (array size must be a constant integer)");
        return 1;
    }
    if (v[0] < 1) {
        cc_error(p->c, ln, "배열 크기가 0 이하 (array size must be positive)");
        return 1;
    }
    return (int)v[0];
}

static type *parse_struct(ps *p)
{
    int ln = line(p);
    expect(p, "struct");
    type *t = cc_alloc(p->c, sizeof *t);
    t->base = B_STRUCT;
    t->rows = t->cols = 1;
    if (peek(p)->kind == TK_IDENT) {
        t->name = peek(p)->s;
        p->pos++;
    }
    expect(p, "{");
    const char *names[256];
    type *types[256];
    int n = 0;
    while (!at(p, "}") && peek(p)->kind != TK_EOF) {
        type *mt = parse_type(p);
        if (mt == &t_void)
            cc_error(p->c, line(p), "구조체 멤버가 void (void member)");
        do {
            token *id = peek(p);
            if (id->kind != TK_IDENT) {
                cc_error(p->c, id->line, "멤버 이름이 와야 함 (expected a member name)");
                break;
            }
            p->pos++;
            type *et = mt;
            if (accept(p, "[")) {
                int len = parse_array_size(p);
                et = type_array(p->c, mt, len ? len : 1);
            }
            for (int i = 0; i < n; i++)
                if (names[i] == id->s)
                    cc_error(p->c, id->line, "멤버 %s가 두 번 나옴 (duplicate member)", id->s);
            if (n < 256) {
                names[n] = id->s;
                types[n++] = et;
            }
        } while (accept(p, ","));
        expect(p, ";");
    }
    expect(p, "}");
    t->nmem = n;
    t->mem = cc_alloc(p->c, n * sizeof *t->mem + 1);
    t->memt = cc_alloc(p->c, n * sizeof *t->memt + 1);
    memcpy(t->mem, names, n * sizeof *names);
    memcpy(t->memt, types, n * sizeof *types);
    for (int i = 0; i < n; i++)
        t->slots += types[i]->slots;
    if (!n)
        cc_error(p->c, ln, "빈 구조체 (empty struct)");
    if (t->name) {
        if (p->ntdefs == p->captdefs) {
            int cap = p->captdefs ? p->captdefs * 2 : 32;
            tdef *nd = cc_alloc(p->c, cap * sizeof *nd);
            if (p->ntdefs)
                memcpy(nd, p->tdefs, p->ntdefs * sizeof *nd);
            p->tdefs = nd;
            p->captdefs = cap;
        }
        p->tdefs[p->ntdefs++] = (tdef){ t->name, t, p->depth };
    }
    return t;
}

/* ---------- expressions ---------- */

static node *parse_assign(ps *p);
static node *parse_unary(ps *p);
static node *call(ps *p, const char *name, node **args, int nargs, int ln);
static node *construct(ps *p, type *t, node **args, int nargs, int ln);

static node *bad(ps *p, int ln)
{
    /* an expression that already failed: typed float so checking goes on */
    return mk_fconst(p, 0, ln);
}

static void mark_used(node *n)
{
    while (n && (n->kind == N_SWIZZLE || n->kind == N_INDEX || n->kind == N_FIELD))
        n = n->a;
    if (n && n->kind == N_VAR)
        n->sym->used = true;
}

static bool check_lvalue(ps *p, node *n, int ln)
{
    node *b = n;
    while (b->kind == N_SWIZZLE || b->kind == N_INDEX || b->kind == N_FIELD) {
        if (b->kind == N_SWIZZLE)
            for (int i = 0; i < b->nswz; i++)
                for (int j = 0; j < i; j++)
                    if (b->swz[i] == b->swz[j]) {
                        cc_error(p->c, ln, "같은 성분을 두 번 쓰는 스위즐에 대입 (swizzle repeats a component)");
                        return false;
                    }
        b = b->a;
    }
    if (b->kind != N_VAR) {
        cc_error(p->c, ln, "대입할 수 없는 식 (not an l-value)");
        return false;
    }
    symbol *s = b->sym;
    bool ro = s->qual == Q_CONST || s->qual == Q_UNIFORM || s->qual == Q_ATTRIBUTE ||
              s->qual == Q_BUILTIN_IN || s->qual == Q_BUILTIN_UNIFORM ||
              (s->qual == Q_VARYING && p->stage == GLSL_FRAGMENT) || s->qual == Q_IN;
    if (s->qual == Q_IN && !s->global)
        ro = false;    /* a function's in parameter is a local copy */
    if (ro) {
        cc_error(p->c, ln, "%s에는 쓸 수 없음 (read-only variable)", s->name);
        return false;
    }
    s->written = true;
    return true;
}

static int swz_index(char ch, int *set)
{
    static const char *const sets[3] = { "xyzw", "rgba", "stpq" };
    for (int s = 0; s < 3; s++) {
        const char *x = strchr(sets[s], ch);
        if (x && ch) {
            *set = s;
            return (int)(x - sets[s]);
        }
    }
    return -1;
}

static node *postfix(ps *p, node *e)
{
    for (;;) {
        int ln = line(p);
        if (accept(p, "[")) {
            node *i = parse_assign(p);
            expect(p, "]");
            if (i->ty->base != B_INT || !type_scalar(i->ty)) {
                cc_error(p->c, ln, "첨자는 정수여야 함 (index must be an integer)");
                i = mk_iconst(p, 0, ln);
            }
            node *n = mk(p, N_INDEX, ln);
            n->a = e;
            n->b = i;
            int len = 0;
            if (e->ty->base == B_ARRAY) {
                n->ty = e->ty->elem;
                len = e->ty->len;
            } else if (type_matrix(e->ty)) {
                n->ty = &t_vec[e->ty->rows];
                len = e->ty->cols;
            } else if (type_vector(e->ty)) {
                n->ty = type_vecof(e->ty->base, 1);
                len = e->ty->rows;
            } else {
                char b[64];
                cc_error(p->c, ln, "%s에는 첨자를 쓸 수 없음 (cannot index)", type_str(e->ty, b, sizeof b));
                return bad(p, ln);
            }
            float *k = fold(p, i);
            if (k && len && (k[0] < 0 || k[0] >= len))
                cc_error(p->c, ln, "첨자 %d가 범위 밖 (index out of range)", (int)k[0]);
            mark_used(e);
            e = n;
        } else if (accept(p, ".")) {
            token *id = peek(p);
            if (id->kind != TK_IDENT) {
                cc_error(p->c, ln, "'.' 뒤에 이름이 와야 함 (expected a field)");
                return e;
            }
            p->pos++;
            if (tis(id, "length") && e->ty->base == B_ARRAY && at(p, "(")) {
                expect(p, "(");
                expect(p, ")");
                e = mk_iconst(p, e->ty->len, ln);
                continue;
            }
            if (e->ty->base == B_STRUCT) {
                int f = -1;
                for (int i = 0; i < e->ty->nmem; i++)
                    if (e->ty->mem[i] == id->s)
                        f = i;
                if (f < 0) {
                    cc_error(p->c, ln, "%s에 멤버 %s가 없음 (no such member)", TS(e->ty), id->s);
                    return bad(p, ln);
                }
                node *n = mk(p, N_FIELD, ln);
                n->a = e;
                n->field = f;
                n->ty = e->ty->memt[f];
                e = n;
            } else if (type_vector(e->ty) || type_scalar(e->ty)) {
                const char *s = id->s;
                size_t len = strlen(s);
                int set = -1;
                node *n = mk(p, N_SWIZZLE, ln);
                if (len > 4) {
                    cc_error(p->c, ln, "스위즐 %s가 너무 김 (swizzle too long)", s);
                    return bad(p, ln);
                }
                for (size_t i = 0; i < len; i++) {
                    int st;
                    int k = swz_index(s[i], &st);
                    if (k < 0 || k >= e->ty->rows || (set >= 0 && st != set)) {
                        cc_error(p->c, ln, "스위즐 %s가 잘못됨 (bad swizzle)", s);
                        return bad(p, ln);
                    }
                    set = st;
                    n->swz[i] = (unsigned char)k;
                }
                n->nswz = (int)len;
                n->a = e;
                n->ty = type_vecof(e->ty->base, (int)len);
                e = n;
            } else {
                cc_error(p->c, ln, "%s에는 '.%s'를 쓸 수 없음 (no fields)", TS(e->ty), id->s);
                return bad(p, ln);
            }
        } else if (at(p, "++") || at(p, "--")) {
            bool inc = at(p, "++");
            p->pos++;
            if (!(e->ty->base == B_FLOAT || e->ty->base == B_INT) || e->ty->base == B_ARRAY)
                cc_error(p->c, ln, "++/--는 수에만 씀 (++/-- on a non-number)");
            check_lvalue(p, e, ln);
            mark_used(e);
            node *n = mk(p, inc ? N_POSTINC : N_POSTDEC, ln);
            n->a = e;
            n->ty = e->ty;
            e = n;
        } else
            return e;
    }
}

static int parse_args(ps *p, node **args, int max)
{
    int n = 0;
    expect(p, "(");
    if (accept(p, ")"))
        return 0;
    if (at(p, "void") && tis(peek2(p), ")")) {
        p->pos += 2;
        return 0;
    }
    do {
        node *a = parse_assign(p);
        if (n < max)
            args[n++] = a;
        else
            cc_error(p->c, a->line, "인자가 너무 많음 (too many arguments)");
    } while (accept(p, ","));
    expect(p, ")");
    return n;
}

static node *primary(ps *p)
{
    token *t = peek(p);
    int ln = t->line;
    if (t->kind == TK_INT) {
        p->pos++;
        return mk_iconst(p, (int)(long long)t->v, ln);
    }
    if (t->kind == TK_FLOAT) {
        p->pos++;
        return mk_fconst(p, (float)t->v, ln);
    }
    if (tis(t, "true") || tis(t, "false")) {
        p->pos++;
        node *n = mk_const(p, &t_bool, ln);
        n->val[0] = tis(t, "true");
        return n;
    }
    if (accept(p, "(")) {
        node *e = glsl_parse_expr(p);
        expect(p, ")");
        return e;
    }
    if (t->kind == TK_IDENT) {
        /* a constructor: a type name, maybe with [size], then '(' */
        type *ty = NULL;
        if (!lookup(p, t->s) || named_type(p, t))
            ty = named_type(p, t);
        if (ty) {
            p->pos++;
            int alen = -1;
            if (accept(p, "["))
                alen = parse_array_size(p);
            node *args[64];
            if (!at(p, "(")) {
                cc_error(p->c, ln, "타입 %s 뒤에 '('가 와야 함 (expected a constructor call)", t->s);
                return bad(p, ln);
            }
            int n = parse_args(p, args, 64);
            if (alen >= 0) {
                if (!alen)
                    alen = n;
                ty = type_array(p->c, ty, alen);
            }
            return construct(p, ty, args, n, ln);
        }
        p->pos++;
        if (at(p, "(")) {
            node *args[64];
            int n = parse_args(p, args, 64);
            return call(p, t->s, args, n, ln);
        }
        symbol *s = lookup(p, t->s);
        if (!s) {
            cc_error(p->c, ln, "선언하지 않은 이름 %s (undeclared identifier)", t->s);
            /* declare it so the same error doesn't repeat */
            symbol *d = declare(p, t->s, &t_float, Q_NONE, ln);
            d->depth = 0;
            return bad(p, ln);
        }
        node *n = mk(p, N_VAR, ln);
        n->sym = s;
        n->ty = s->ty;
        return n;
    }
    cc_error(p->c, ln, "식이 와야 하는데 '%s'가 옴 (expected an expression)", t->kind == TK_EOF ? "끝" : t->s);
    if (t->kind != TK_EOF)
        p->pos++;
    return bad(p, ln);
}

/* ---------- operators ---------- */

/* the result of a binary arithmetic operator, NULL if it has none */
static type *arith_type(ps *p, int op, node **a, node **b)
{
    type *x = (*a)->ty, *y = (*b)->ty;
    if (!(x->base == B_FLOAT || x->base == B_INT) || !(y->base == B_FLOAT || y->base == B_INT))
        return NULL;
    /* int and float meet as float */
    if (x->base != y->base) {
        if (x->base == B_INT) {
            node *c = convert(p, *a, type_matrix(x) ? x : type_vecof(B_FLOAT, x->rows));
            if (!c) return NULL;
            *a = c;
            x = c->ty;
        } else {
            node *c = convert(p, *b, type_vecof(B_FLOAT, y->rows));
            if (!c) return NULL;
            *b = c;
            y = c->ty;
        }
    }
    if (op == OP_MUL && (type_matrix(x) || type_matrix(y)) && !type_scalar(x) && !type_scalar(y)) {
        if (type_matrix(x) && type_matrix(y))
            return x->cols == y->rows ? &t_mat[y->cols][x->rows] : NULL;
        if (type_matrix(x))   /* mat * vec */
            return y->rows == x->cols ? &t_vec[x->rows] : NULL;
        return x->rows == y->rows ? &t_vec[y->cols] : NULL;   /* vec * mat */
    }
    if (op == OP_MOD && x->base != B_INT && p->c->version < 130)
        return NULL;
    if (type_scalar(x))
        return y;
    if (type_scalar(y))
        return x;
    if (type_eq(x, y))
        return x;
    return NULL;
}

static node *binary(ps *p, int op, node *a, node *b, int ln)
{
    node *n = mk(p, N_BIN, ln);
    n->op = op;
    mark_used(a);
    mark_used(b);
    switch (op) {
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        n->ty = arith_type(p, op, &a, &b);
        break;
    case OP_LT: case OP_GT: case OP_LE: case OP_GE:
        if (type_scalar(a->ty) && type_scalar(b->ty) && a->ty->base != B_BOOL && b->ty->base != B_BOOL) {
            if (a->ty->base != b->ty->base) {
                a = convert(p, a, &t_float);
                b = convert(p, b, &t_float);
            }
            if (a && b)
                n->ty = &t_bool;
        }
        break;
    case OP_EQ: case OP_NE:
        if (a->ty->base == B_SAMPLER || b->ty->base == B_SAMPLER)
            break;
        if (!type_eq(a->ty, b->ty)) {
            node *c;
            if ((c = convert(p, a, b->ty)))
                a = c;
            else if ((c = convert(p, b, a->ty)))
                b = c;
        }
        if (type_eq(a->ty, b->ty))
            n->ty = &t_bool;
        break;
    case OP_AND: case OP_OR: case OP_XOR:
        if (type_eq(a->ty, &t_bool) && type_eq(b->ty, &t_bool))
            n->ty = &t_bool;
        break;
    case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR:
        if (a->ty->base == B_INT && b->ty->base == B_INT && p->c->version >= 130 &&
            (type_scalar(b->ty) || type_eq(a->ty, b->ty)))
            n->ty = a->ty;
        break;
    }
    if (!n->ty) {
        static const char *const ops[] = { "", "+", "-", "*", "/", "%", "<", ">", "<=", ">=", "==",
                                           "!=", "&&", "||", "^^", "-", "!", "+", "&", "|", "^", "<<", ">>", "~" };
        char b1[64], b2[64];
        cc_error(p->c, ln, "%s %s %s 연산을 할 수 없음 (no such operator)", type_str(a ? a->ty : &t_void, b1, sizeof b1),
                 ops[op], type_str(b ? b->ty : &t_void, b2, sizeof b2));
        return bad(p, ln);
    }
    n->a = a;
    n->b = b;
    float *v = fold(p, n);
    if (v && !type_matrix(n->ty)) {
        node *k = mk_const(p, n->ty, ln);
        memcpy(k->val, v, n->ty->slots * sizeof(float));
        return k;
    }
    return n;
}

static node *parse_unary(ps *p)
{
    int ln = line(p);
    if (at(p, "++") || at(p, "--")) {
        bool inc = at(p, "++");
        p->pos++;
        node *e = parse_unary(p);
        if (!(e->ty->base == B_FLOAT || e->ty->base == B_INT))
            cc_error(p->c, ln, "++/--는 수에만 씀 (++/-- on a non-number)");
        check_lvalue(p, e, ln);
        mark_used(e);
        node *n = mk(p, inc ? N_PREINC : N_PREDEC, ln);
        n->a = e;
        n->ty = e->ty;
        return n;
    }
    if (at(p, "-") || at(p, "+") || at(p, "!") || at(p, "~")) {
        char ch = peek(p)->s[0];
        p->pos++;
        node *e = parse_unary(p);
        mark_used(e);
        node *n = mk(p, N_UN, ln);
        n->a = e;
        n->ty = e->ty;
        if (ch == '!') {
            n->op = OP_NOT;
            if (!type_eq(e->ty, &t_bool)) {
                cc_error(p->c, ln, "!는 bool에만 씀 (! needs a bool)");
                return bad(p, ln);
            }
        } else if (ch == '~') {
            n->op = OP_BNOT;
            if (e->ty->base != B_INT || p->c->version < 130) {
                cc_error(p->c, ln, "~는 쓸 수 없음 (~ not allowed)");
                return bad(p, ln);
            }
        } else {
            n->op = ch == '-' ? OP_NEG : OP_PLUS;
            if (!(e->ty->base == B_FLOAT || e->ty->base == B_INT)) {
                cc_error(p->c, ln, "%c는 수에만 씀 (unary %c needs a number)", ch, ch);
                return bad(p, ln);
            }
            if (ch == '+')
                return e;
        }
        float *v = fold(p, n);
        if (v && !type_matrix(n->ty)) {
            node *k = mk_const(p, n->ty, ln);
            memcpy(k->val, v, n->ty->slots * sizeof(float));
            return k;
        }
        return n;
    }
    return postfix(p, primary(p));
}

static int bin_prec(ps *p, int *op)
{
    token *t = peek(p);
    if (t->kind != TK_PUNCT)
        return 0;
    static const struct { const char *s; int prec, op; } ops[] = {
        { "||", 1, OP_OR }, { "^^", 2, OP_XOR }, { "&&", 3, OP_AND }, { "|", 4, OP_BOR },
        { "^", 5, OP_BXOR }, { "&", 6, OP_BAND }, { "==", 7, OP_EQ }, { "!=", 7, OP_NE },
        { "<", 8, OP_LT }, { ">", 8, OP_GT }, { "<=", 8, OP_LE }, { ">=", 8, OP_GE },
        { "<<", 9, OP_SHL }, { ">>", 9, OP_SHR }, { "+", 10, OP_ADD }, { "-", 10, OP_SUB },
        { "*", 11, OP_MUL }, { "/", 11, OP_DIV }, { "%", 11, OP_MOD }, { NULL, 0, 0 }
    };
    for (int i = 0; ops[i].s; i++)
        if (!strcmp(t->s, ops[i].s)) {
            *op = ops[i].op;
            return ops[i].prec;
        }
    return 0;
}

static node *parse_binary(ps *p, int minp)
{
    node *a = parse_unary(p);
    for (;;) {
        int op, prec = bin_prec(p, &op);
        if (!prec || prec < minp)
            return a;
        int ln = line(p);
        p->pos++;
        node *b = parse_binary(p, prec + 1);
        a = binary(p, op, a, b, ln);
    }
}

node *glsl_parse_cond(ps *p)
{
    node *c = parse_binary(p, 1);
    int ln = line(p);
    if (!accept(p, "?"))
        return c;
    node *a = glsl_parse_expr(p);
    expect(p, ":");
    node *b = parse_assign(p);
    mark_used(c);
    mark_used(a);
    mark_used(b);
    if (!type_eq(c->ty, &t_bool)) {
        cc_error(p->c, ln, "?: 의 조건은 bool이어야 함 (condition must be a bool)");
        return bad(p, ln);
    }
    if (!type_eq(a->ty, b->ty)) {
        node *x;
        if ((x = convert(p, a, b->ty)))
            a = x;
        else if ((x = convert(p, b, a->ty)))
            b = x;
        else {
            cc_error(p->c, ln, "?: 의 두 값의 타입이 다름: %s, %s (types differ)", TS(a->ty), TS2(b->ty));
            return bad(p, ln);
        }
    }
    float *k = fold(p, c);
    if (k)
        return k[0] ? a : b;
    node *n = mk(p, N_COND, ln);
    n->a = c;
    n->b = a;
    n->c = b;
    n->ty = a->ty;
    return n;
}

static node *parse_assign(ps *p)
{
    node *l = glsl_parse_cond(p);
    token *t = peek(p);
    int ln = t->line;
    static const struct { const char *s; int op; } as[] = {
        { "=", 0 }, { "+=", OP_ADD }, { "-=", OP_SUB }, { "*=", OP_MUL }, { "/=", OP_DIV },
        { "%=", OP_MOD }, { "&=", OP_BAND }, { "|=", OP_BOR }, { "^=", OP_BXOR },
        { "<<=", OP_SHL }, { ">>=", OP_SHR }, { NULL, 0 }
    };
    int op = -1;
    for (int i = 0; as[i].s; i++)
        if (tis(t, as[i].s))
            op = as[i].op;
    if (op < 0)
        return l;
    p->pos++;
    node *r = parse_assign(p);
    mark_used(r);
    if (!check_lvalue(p, l, ln))
        return r;
    node *n = mk(p, N_ASSIGN, ln);
    n->op = op;
    n->ty = l->ty;
    n->a = l;
    if (op) {
        /* l op= r is l = l op r, with l evaluated once (the generator sees to that) */
        node *x = r;
        node *ll = l;
        type *rt = NULL;
        if (op <= OP_MOD)
            rt = arith_type(p, op, &ll, &x);
        else if (l->ty->base == B_INT && r->ty->base == B_INT)
            rt = l->ty;
        if (!rt || !type_eq(rt, l->ty)) {
            cc_error(p->c, ln, "%s에 %s를 %s= 할 수 없음 (bad compound assignment)", TS(l->ty), TS2(r->ty), t->s);
            return l;
        }
        n->b = x;
        mark_used(l);
    } else {
        node *c = convert(p, r, l->ty);
        if (!c) {
            cc_error(p->c, ln, "%s에 %s를 대입할 수 없음 (type mismatch)", TS(l->ty), TS2(r->ty));
            return l;
        }
        if (l->ty->base == B_SAMPLER)
            cc_error(p->c, ln, "샘플러에는 대입할 수 없음 (cannot assign a sampler)");
        n->b = c;
    }
    return n;
}

node *glsl_parse_expr(ps *p)
{
    node *e = parse_assign(p);
    while (at(p, ",")) {
        int ln = line(p);
        p->pos++;
        node *n = mk(p, N_COMMA, ln);
        n->a = e;
        n->b = parse_assign(p);
        n->ty = n->b->ty;
        e = n;
    }
    return e;
}

/* ---------- constructors ---------- */

static node *construct(ps *p, type *t, node **args, int nargs, int ln)
{
    for (int i = 0; i < nargs; i++)
        mark_used(args[i]);
    node *n = mk(p, N_CTOR, ln);
    n->ty = t;
    n->arg = cc_alloc(p->c, (nargs + 1) * sizeof *n->arg);
    n->narg = nargs;
    memcpy(n->arg, args, nargs * sizeof *args);
    if (t->base == B_VOID || t->base == B_SAMPLER) {
        cc_error(p->c, ln, "%s는 만들 수 없는 타입 (cannot construct)", TS(t));
        return bad(p, ln);
    }
    if (t->base == B_STRUCT || t->base == B_ARRAY) {
        int want = t->base == B_STRUCT ? t->nmem : t->len;
        if (nargs != want) {
            cc_error(p->c, ln, "%s 생성자에 인자 %d개를 줌, %d개여야 함 (wrong number of arguments)", TS(t), nargs, want);
            return bad(p, ln);
        }
        for (int i = 0; i < nargs; i++) {
            type *mt = t->base == B_STRUCT ? t->memt[i] : t->elem;
            node *c = convert(p, args[i], mt);
            if (!c) {
                cc_error(p->c, ln, "%s 생성자의 인자 %d이 %s가 아님 (wrong argument type)", TS(t), i + 1, TS2(mt));
                return bad(p, ln);
            }
            n->arg[i] = c;
        }
        return n;
    }
    if (!nargs) {
        cc_error(p->c, ln, "%s 생성자에 인자가 없음 (no arguments)", TS(t));
        return bad(p, ln);
    }
    int total = 0;
    for (int i = 0; i < nargs; i++) {
        type *at = args[i]->ty;
        if (!type_numeric(at)) {
            cc_error(p->c, ln, "%s 생성자의 인자로 %s를 쓸 수 없음 (bad argument)", TS(t), TS2(at));
            return bad(p, ln);
        }
        if (total >= t->slots) {
            cc_error(p->c, ln, "%s 생성자에 인자가 너무 많음 (too many arguments)", TS(t));
            return bad(p, ln);
        }
        total += at->slots;
    }
    bool one_scalar = nargs == 1 && type_scalar(args[0]->ty);
    bool from_matrix = nargs == 1 && type_matrix(args[0]->ty) && type_matrix(t);
    if (type_matrix(t) && nargs > 1)
        for (int i = 0; i < nargs; i++)
            if (type_matrix(args[i]->ty)) {
                cc_error(p->c, ln, "행렬은 행렬 하나로만 만듦 (matrix argument must be alone)");
                return bad(p, ln);
            }
    if (!one_scalar && !from_matrix && total < t->slots) {
        cc_error(p->c, ln, "%s 생성자에 성분이 모자람 (not enough components)", TS(t));
        return bad(p, ln);
    }
    float *v = fold(p, n);
    if (v) {
        node *k = mk_const(p, t, ln);
        memcpy(k->val, v, t->slots * sizeof(float));
        return k;
    }
    return n;
}

/* ---------- built-in functions ---------- */

static const struct bfn {
    const char *name;
    int bi;
    int minv;
} bfns[] = {
    { "radians", BI_RADIANS, 0 }, { "degrees", BI_DEGREES, 0 }, { "sin", BI_SIN, 0 },
    { "cos", BI_COS, 0 }, { "tan", BI_TAN, 0 }, { "asin", BI_ASIN, 0 }, { "acos", BI_ACOS, 0 },
    { "atan", BI_ATAN, 0 }, { "sinh", BI_SINH, 130 }, { "cosh", BI_COSH, 130 },
    { "tanh", BI_TANH, 130 }, { "pow", BI_POW, 0 }, { "exp", BI_EXP, 0 }, { "log", BI_LOG, 0 },
    { "exp2", BI_EXP2, 0 }, { "log2", BI_LOG2, 0 }, { "sqrt", BI_SQRT, 0 },
    { "inversesqrt", BI_INVERSESQRT, 0 }, { "abs", BI_ABS, 0 }, { "sign", BI_SIGN, 0 },
    { "floor", BI_FLOOR, 0 }, { "ceil", BI_CEIL, 0 }, { "fract", BI_FRACT, 0 },
    { "mod", BI_MOD, 0 }, { "min", BI_MIN, 0 }, { "max", BI_MAX, 0 }, { "clamp", BI_CLAMP, 0 },
    { "mix", BI_MIX, 0 }, { "step", BI_STEP, 0 }, { "smoothstep", BI_SMOOTHSTEP, 0 },
    { "trunc", BI_TRUNC, 130 }, { "round", BI_ROUND, 130 }, { "length", BI_LENGTH, 0 },
    { "distance", BI_DISTANCE, 0 }, { "dot", BI_DOT, 0 }, { "cross", BI_CROSS, 0 },
    { "normalize", BI_NORMALIZE, 0 }, { "ftransform", BI_FTRANSFORM, 0 },
    { "faceforward", BI_FACEFORWARD, 0 }, { "reflect", BI_REFLECT, 0 },
    { "refract", BI_REFRACT, 0 }, { "matrixCompMult", BI_MATRIXCOMPMULT, 0 },
    { "outerProduct", BI_OUTERPRODUCT, 120 }, { "transpose", BI_TRANSPOSE, 120 },
    { "lessThan", BI_LESSTHAN, 0 }, { "lessThanEqual", BI_LESSTHANEQUAL, 0 },
    { "greaterThan", BI_GREATERTHAN, 0 }, { "greaterThanEqual", BI_GREATERTHANEQUAL, 0 },
    { "equal", BI_EQUAL, 0 }, { "notEqual", BI_NOTEQUAL, 0 }, { "any", BI_ANY, 0 },
    { "all", BI_ALL, 0 }, { "not", BI_NOT, 0 }, { "dFdx", BI_DFDX, 0 }, { "dFdy", BI_DFDY, 0 },
    { "fwidth", BI_FWIDTH, 0 }, { "noise1", BI_NOISE1, 0 }, { "noise2", BI_NOISE2, 0 },
    { "noise3", BI_NOISE3, 0 }, { "noise4", BI_NOISE4, 0 }, { NULL, 0, 0 }
};

/* texture lookups: name, sampler kind, coordinate size, flags, which stage */
static const struct tfn {
    const char *name;
    int kind;        /* GLSL_S*, 0: any (1.30's texture()) */
    int coord;       /* components of the coordinate argument */
    int flags;       /* GLSL_TEX_PROJ, GLSL_TEX_LOD (needs a lod argument) */
    int alt;         /* proj lookups also take a vec4 */
    int shadow;      /* 1: returns the vec4 of a shadow lookup, 2: a float */
} tfns[] = {
    { "texture1D", GLSL_S1D, 1, 0, 0, 0 }, { "texture1DProj", GLSL_S1D, 2, GLSL_TEX_PROJ, 4, 0 },
    { "texture1DLod", GLSL_S1D, 1, GLSL_TEX_LOD, 0, 0 },
    { "texture1DProjLod", GLSL_S1D, 2, GLSL_TEX_PROJ | GLSL_TEX_LOD, 4, 0 },
    { "texture2D", GLSL_S2D, 2, 0, 0, 0 }, { "texture2DProj", GLSL_S2D, 3, GLSL_TEX_PROJ, 4, 0 },
    { "texture2DLod", GLSL_S2D, 2, GLSL_TEX_LOD, 0, 0 },
    { "texture2DProjLod", GLSL_S2D, 3, GLSL_TEX_PROJ | GLSL_TEX_LOD, 4, 0 },
    { "texture2DRect", GLSL_S2D, 2, 0, 0, 0 },
    { "texture3D", GLSL_S3D, 3, 0, 0, 0 }, { "texture3DProj", GLSL_S3D, 4, GLSL_TEX_PROJ, 0, 0 },
    { "texture3DLod", GLSL_S3D, 3, GLSL_TEX_LOD, 0, 0 },
    { "texture3DProjLod", GLSL_S3D, 4, GLSL_TEX_PROJ | GLSL_TEX_LOD, 0, 0 },
    { "textureCube", GLSL_SCUBE, 3, 0, 0, 0 }, { "textureCubeLod", GLSL_SCUBE, 3, GLSL_TEX_LOD, 0, 0 },
    { "shadow1D", GLSL_S1DSHADOW, 3, 0, 0, 1 }, { "shadow1DProj", GLSL_S1DSHADOW, 4, GLSL_TEX_PROJ, 0, 1 },
    { "shadow1DLod", GLSL_S1DSHADOW, 3, GLSL_TEX_LOD, 0, 1 },
    { "shadow1DProjLod", GLSL_S1DSHADOW, 4, GLSL_TEX_PROJ | GLSL_TEX_LOD, 0, 1 },
    { "shadow2D", GLSL_S2DSHADOW, 3, 0, 0, 1 }, { "shadow2DProj", GLSL_S2DSHADOW, 4, GLSL_TEX_PROJ, 0, 1 },
    { "shadow2DLod", GLSL_S2DSHADOW, 3, GLSL_TEX_LOD, 0, 1 },
    { "shadow2DProjLod", GLSL_S2DSHADOW, 4, GLSL_TEX_PROJ | GLSL_TEX_LOD, 0, 1 },
    { "shadow2DEXT", GLSL_S2DSHADOW, 3, 0, 0, 2 },
    /* 1.30: by the sampler's own kind */
    { "texture", 0, 0, 0, 0, 0 }, { "textureLod", 0, 0, GLSL_TEX_LOD, 0, 0 },
    { "textureProj", 0, 0, GLSL_TEX_PROJ, 0, 0 },
    { "textureProjLod", 0, 0, GLSL_TEX_PROJ | GLSL_TEX_LOD, 0, 0 },
    { NULL, 0, 0, 0, 0, 0 }
};

static bool gen_float(const type *t) { return t->base == B_FLOAT && t->cols == 1; }
static bool gen_num(const type *t) { return (t->base == B_FLOAT || t->base == B_INT) && t->cols == 1; }

/* turns int arguments of a float function into floats */
static void floatify(ps *p, node **args, int n)
{
    for (int i = 0; i < n; i++)
        if (args[i]->ty->base == B_INT && args[i]->ty->cols == 1)
            args[i] = convert(p, args[i], &t_vec[args[i]->ty->rows]);
}

static node *builtin_call(ps *p, const char *name, node **args, int n, int ln)
{
    node *r = mk(p, N_BUILTIN, ln);
    r->arg = cc_alloc(p->c, (n + 1) * sizeof *r->arg);
    r->narg = n;
    for (int i = 0; i < n; i++)
        mark_used(args[i]);

    for (const struct tfn *t = tfns; t->name; t++) {
        if (strcmp(t->name, name))
            continue;
        if (t->kind == 0 && p->c->version < 130)
            break;
        r->bi = BI_TEX;
        bool lod = t->flags & GLSL_TEX_LOD;
        if (n < 2 || args[0]->ty->base != B_SAMPLER) {
            cc_error(p->c, ln, "%s의 첫 인자는 샘플러여야 함 (first argument must be a sampler)", name);
            return bad(p, ln);
        }
        int kind = args[0]->ty->samp, coord = t->coord, flags = t->flags;
        if (t->kind) {
            if (kind != t->kind) {
                cc_error(p->c, ln, "%s에 %s를 줌 (wrong sampler type)", name, TS(args[0]->ty));
                return bad(p, ln);
            }
        } else {
            static const int sz[] = { 0, 1, 2, 3, 3, 3, 3 };
            coord = sz[kind] + ((flags & GLSL_TEX_PROJ) ? 1 : 0);
            if (kind == GLSL_S1DSHADOW)
                coord = 3 + ((flags & GLSL_TEX_PROJ) ? 1 : 0);
        }
        floatify(p, args + 1, n - 1);
        int have = args[1]->ty->rows;
        if (!gen_float(args[1]->ty) || (have != coord && have != t->alt)) {
            cc_error(p->c, ln, "%s의 좌표가 %s (wrong coordinate type)", name, TS(args[1]->ty));
            return bad(p, ln);
        }
        int extra = n - 2;
        if (lod ? extra != 1 : extra > 1) {
            cc_error(p->c, ln, "%s의 인자 수가 틀림 (wrong number of arguments)", name);
            return bad(p, ln);
        }
        if (extra && !type_eq(args[2]->ty, &t_float)) {
            cc_error(p->c, ln, "%s의 lod/bias는 float여야 함 (lod must be a float)", name);
            return bad(p, ln);
        }
        if (extra && !lod) {
            flags |= GLSL_TEX_BIAS;
            if (p->stage == GLSL_VERTEX)
                cc_error(p->c, ln, "꼭짓점 셰이더에서는 bias를 쓸 수 없음 (no bias in vertex shaders)");
        }
        if (lod && p->stage == GLSL_FRAGMENT && p->c->version < 130 && t->kind) {
            cc_error(p->c, ln, "%s는 꼭짓점 셰이더에서만 (Lod lookups are for vertex shaders)", name);
            return bad(p, ln);
        }
        r->op = kind | (flags << 4) | (have << 12);
        r->ty = &t_vec[4];
        if (!t->kind && (kind == GLSL_S1DSHADOW || kind == GLSL_S2DSHADOW))
            r->ty = &t_float;
        if (t->shadow == 2)
            r->ty = &t_float;
        memcpy(r->arg, args, n * sizeof *args);
        return r;
    }

    int bi = 0, minv = 0;
    for (const struct bfn *b = bfns; b->name; b++)
        if (!strcmp(b->name, name)) {
            bi = b->bi;
            minv = b->minv;
        }
    if (!bi)
        return NULL;
    if (p->c->version < minv)
        cc_warn(p->c, ln, "%s는 GLSL %d부터 있음 (needs a newer version)", name, minv);
    r->bi = bi;
    type *t0 = n > 0 ? args[0]->ty : NULL;
    type *res = NULL;
#define NARGS(k) if (n != (k)) goto wrong;
    switch (bi) {
    case BI_RADIANS: case BI_DEGREES: case BI_SIN: case BI_COS: case BI_TAN: case BI_ASIN:
    case BI_ACOS: case BI_SINH: case BI_COSH: case BI_TANH: case BI_EXP: case BI_LOG:
    case BI_EXP2: case BI_LOG2: case BI_SQRT: case BI_INVERSESQRT: case BI_FLOOR: case BI_CEIL:
    case BI_FRACT: case BI_TRUNC: case BI_ROUND: case BI_NORMALIZE: case BI_DFDX: case BI_DFDY:
    case BI_FWIDTH:
        NARGS(1);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty)) goto wrong;
        res = args[0]->ty;
        break;
    case BI_ABS: case BI_SIGN:
        NARGS(1);
        if (!gen_num(t0)) goto wrong;
        res = t0;
        break;
    case BI_ATAN:
        if (n != 1 && n != 2) goto wrong;
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || (n == 2 && !type_eq(args[0]->ty, args[1]->ty))) goto wrong;
        res = args[0]->ty;
        break;
    case BI_POW:
        NARGS(2);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || !type_eq(args[0]->ty, args[1]->ty)) goto wrong;
        res = args[0]->ty;
        break;
    case BI_MOD: case BI_MIN: case BI_MAX:
        NARGS(2);
        if (!(t0->base == B_INT && args[1]->ty->base == B_INT && bi != BI_MOD))
            floatify(p, args, n);
        if (!gen_num(args[0]->ty) || !(type_eq(args[0]->ty, args[1]->ty) ||
                                     (type_scalar(args[1]->ty) && args[1]->ty->base == args[0]->ty->base)))
            goto wrong;
        res = args[0]->ty;
        break;
    case BI_CLAMP:
        NARGS(3);
        if (!(t0->base == B_INT && args[1]->ty->base == B_INT && args[2]->ty->base == B_INT))
            floatify(p, args, n);
        if (!gen_num(args[0]->ty)) goto wrong;
        if (!(type_eq(args[1]->ty, args[0]->ty) && type_eq(args[2]->ty, args[0]->ty)) &&
            !(type_scalar(args[1]->ty) && type_scalar(args[2]->ty) &&
              args[1]->ty->base == args[0]->ty->base && args[2]->ty->base == args[0]->ty->base))
            goto wrong;
        res = args[0]->ty;
        break;
    case BI_MIX:
        NARGS(3);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || !type_eq(args[0]->ty, args[1]->ty)) goto wrong;
        if (!type_eq(args[2]->ty, args[0]->ty) && !type_eq(args[2]->ty, &t_float)) goto wrong;
        res = args[0]->ty;
        break;
    case BI_STEP:
        NARGS(2);
        floatify(p, args, n);
        if (!gen_float(args[1]->ty) || !(type_eq(args[0]->ty, args[1]->ty) || type_eq(args[0]->ty, &t_float)))
            goto wrong;
        res = args[1]->ty;
        break;
    case BI_SMOOTHSTEP:
        NARGS(3);
        floatify(p, args, n);
        if (!gen_float(args[2]->ty)) goto wrong;
        if (!((type_eq(args[0]->ty, args[2]->ty) && type_eq(args[1]->ty, args[2]->ty)) ||
              (type_eq(args[0]->ty, &t_float) && type_eq(args[1]->ty, &t_float))))
            goto wrong;
        res = args[2]->ty;
        break;
    case BI_LENGTH:
        NARGS(1);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty)) goto wrong;
        res = &t_float;
        break;
    case BI_DISTANCE: case BI_DOT:
        NARGS(2);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || !type_eq(args[0]->ty, args[1]->ty)) goto wrong;
        res = &t_float;
        break;
    case BI_CROSS:
        NARGS(2);
        floatify(p, args, n);
        if (!type_eq(args[0]->ty, &t_vec[3]) || !type_eq(args[1]->ty, &t_vec[3])) goto wrong;
        res = &t_vec[3];
        break;
    case BI_FTRANSFORM:
        NARGS(0);
        if (p->stage != GLSL_VERTEX) {
            cc_error(p->c, ln, "ftransform은 꼭짓점 셰이더에서만 (vertex shaders only)");
            return bad(p, ln);
        }
        res = &t_vec[4];
        break;
    case BI_FACEFORWARD:
        NARGS(3);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || !type_eq(args[0]->ty, args[1]->ty) || !type_eq(args[0]->ty, args[2]->ty))
            goto wrong;
        res = args[0]->ty;
        break;
    case BI_REFLECT:
        NARGS(2);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || !type_eq(args[0]->ty, args[1]->ty)) goto wrong;
        res = args[0]->ty;
        break;
    case BI_REFRACT:
        NARGS(3);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty) || !type_eq(args[0]->ty, args[1]->ty) || !type_eq(args[2]->ty, &t_float))
            goto wrong;
        res = args[0]->ty;
        break;
    case BI_MATRIXCOMPMULT:
        NARGS(2);
        if (!type_matrix(t0) || !type_eq(t0, args[1]->ty)) goto wrong;
        res = t0;
        break;
    case BI_OUTERPRODUCT:
        NARGS(2);
        floatify(p, args, n);
        if (!type_vector(args[0]->ty) || !type_vector(args[1]->ty) || args[0]->ty->base != B_FLOAT ||
            args[1]->ty->base != B_FLOAT)
            goto wrong;
        res = &t_mat[args[1]->ty->rows][args[0]->ty->rows];
        break;
    case BI_TRANSPOSE:
        NARGS(1);
        if (!type_matrix(t0)) goto wrong;
        res = &t_mat[t0->rows][t0->cols];
        break;
    case BI_LESSTHAN: case BI_LESSTHANEQUAL: case BI_GREATERTHAN: case BI_GREATERTHANEQUAL:
        NARGS(2);
        if (!type_vector(t0) || t0->base == B_BOOL || !type_eq(t0, args[1]->ty)) goto wrong;
        res = &t_bvec[t0->rows];
        break;
    case BI_EQUAL: case BI_NOTEQUAL:
        NARGS(2);
        if (!type_vector(t0) || !type_eq(t0, args[1]->ty)) goto wrong;
        res = &t_bvec[t0->rows];
        break;
    case BI_ANY: case BI_ALL:
        NARGS(1);
        if (!type_vector(t0) || t0->base != B_BOOL) goto wrong;
        res = &t_bool;
        break;
    case BI_NOT:
        NARGS(1);
        if (!type_vector(t0) || t0->base != B_BOOL) goto wrong;
        res = t0;
        break;
    case BI_NOISE1: case BI_NOISE2: case BI_NOISE3: case BI_NOISE4:
        NARGS(1);
        floatify(p, args, n);
        if (!gen_float(args[0]->ty)) goto wrong;
        res = bi == BI_NOISE1 ? &t_float : &t_vec[bi - BI_NOISE1 + 1];
        break;
    }
    if ((bi == BI_DFDX || bi == BI_DFDY || bi == BI_FWIDTH) && p->stage != GLSL_FRAGMENT) {
        cc_error(p->c, ln, "%s는 조각 셰이더에서만 (fragment shaders only)", name);
        return bad(p, ln);
    }
    r->ty = res;
    memcpy(r->arg, args, n * sizeof *args);
    return r;
wrong:
    {
        char buf[256] = "";
        for (int i = 0; i < n; i++) {
            char b[64];
            if (i)
                strcat(buf, ", ");
            strncat(buf, type_str(args[i]->ty, b, sizeof b), 60);
            if (strlen(buf) > 180)
                break;
        }
        cc_error(p->c, ln, "%s(%s)라는 함수는 없음 (no matching overload)", name, buf);
        return bad(p, ln);
    }
}

static node *call(ps *p, const char *name, node **args, int n, int ln)
{
    for (int i = 0; i < n; i++)
        mark_used(args[i]);
    func *f = lookup_fn(p, name);
    if (f) {
        /* exact match first, then with int to float */
        func *pick = NULL;
        for (int pass = 0; pass < 2 && !pick; pass++)
            for (func *g = f; g; g = g->next) {
                if (g->nparam != n)
                    continue;
                bool ok = true;
                for (int i = 0; i < n && ok; i++) {
                    type *pt = g->param[i]->ty;
                    ok = pass ? (can_convert(args[i]->ty, pt) &&
                                 (g->param[i]->qual == Q_IN || g->param[i]->qual == Q_CONST ||
                                  type_eq(args[i]->ty, pt)))
                              : type_eq(args[i]->ty, pt);
                }
                if (ok) {
                    if (pick && pass) {
                        cc_error(p->c, ln, "%s 호출이 모호함 (ambiguous call)", name);
                        break;
                    }
                    pick = g;
                    if (!pass)
                        break;
                }
            }
        if (pick) {
            node *c = mk(p, N_CALL, ln);
            c->fn = pick;
            c->ty = pick->ret;
            c->narg = n;
            c->arg = cc_alloc(p->c, (n + 1) * sizeof *c->arg);
            for (int i = 0; i < n; i++) {
                symbol *prm = pick->param[i];
                c->arg[i] = convert(p, args[i], prm->ty);
                if (prm->qual == Q_OUT || prm->qual == Q_INOUT)
                    check_lvalue(p, args[i], ln);
            }
            return c;
        }
    }
    node *b = builtin_call(p, name, args, n, ln);
    if (b)
        return b;
    if (f) {
        cc_error(p->c, ln, "%s에 맞는 함수가 없음 (no matching overload)", name);
        return bad(p, ln);
    }
    if (lookup(p, name))
        cc_error(p->c, ln, "%s는 함수가 아님 (not a function)", name);
    else
        cc_error(p->c, ln, "모르는 함수 %s (undeclared function)", name);
    return bad(p, ln);
}

/* ---------- declarations ---------- */

typedef struct quals { int q; bool invariant, centroid; } quals;

static int parse_quals(ps *p, quals *q)
{
    int any = 0;
    memset(q, 0, sizeof *q);
    for (;;) {
        token *t = peek(p);
        if (tis(t, "const")) q->q = Q_CONST;
        else if (tis(t, "attribute")) q->q = Q_ATTRIBUTE;
        else if (tis(t, "varying")) q->q = Q_VARYING;
        else if (tis(t, "uniform")) q->q = Q_UNIFORM;
        else if (tis(t, "invariant")) q->invariant = true;
        else if (tis(t, "centroid")) q->centroid = true;
        else if (tis(t, "flat") || tis(t, "smooth") || tis(t, "noperspective")) {}
        else if (tis(t, "in") && p->depth == 0) q->q = p->stage == GLSL_VERTEX ? Q_ATTRIBUTE : Q_VARYING;
        else if (tis(t, "out") && p->depth == 0) q->q = p->stage == GLSL_VERTEX ? Q_VARYING : Q_OUT;
        else if (tis(t, "precision") || is_precision(t)) {
            if (tis(t, "precision")) {
                /* precision mediump float; */
                p->pos++;
                while (!at(p, ";") && peek(p)->kind != TK_EOF)
                    p->pos++;
                expect(p, ";");
                return 2;
            }
        } else if (tis(t, "layout")) {
            p->pos++;
            int depth = 0;
            do {
                if (at(p, "(")) depth++;
                else if (at(p, ")")) depth--;
                p->pos++;
            } while (depth > 0 && peek(p)->kind != TK_EOF);
            any = 1;
            continue;
        } else
            return any;
        any = 1;
        p->pos++;
    }
}

static node *parse_initializer(ps *p, type *t, int ln)
{
    node *e = parse_assign(p);
    mark_used(e);
    if (t->base == B_ARRAY && !t->len && e->ty->base == B_ARRAY)
        t->len = e->ty->len, t->slots = e->ty->slots;
    node *c = convert(p, e, t);
    if (!c) {
        cc_error(p->c, ln, "%s를 %s로 초기화할 수 없음 (type mismatch)", TS(t), TS2(e->ty));
        return NULL;
    }
    return c;
}

/* one declarator: name [size] [= init]; pushes S_DECL statements to out */
static void declarator(ps *p, quals *q, type *base, node ***out, int *nout, int *cap)
{
    token *id = peek(p);
    int ln = id->line;
    if (id->kind != TK_IDENT) {
        cc_error(p->c, ln, "이름이 와야 함 (expected an identifier)");
        p->pos++;
        return;
    }
    p->pos++;
    type *t = base;
    if (accept(p, "[")) {
        int len = parse_array_size(p);
        t = type_array(p->c, base, len);
    }
    if (base->base == B_ARRAY && t != base) {
        cc_error(p->c, ln, "배열의 배열은 안 됨 (arrays of arrays)");
        t = base;
    }
    if (t->base == B_ARRAY && t->elem->base == B_VOID)
        cc_error(p->c, ln, "void 배열 (array of void)");
    if (t == &t_void) {
        cc_error(p->c, ln, "변수 %s가 void (void variable)", id->s);
        t = &t_float;
    }
    int qual = q->q;
    if (p->depth > 0 && (qual == Q_ATTRIBUTE || qual == Q_VARYING || qual == Q_UNIFORM)) {
        cc_error(p->c, ln, "함수 안에서 attribute/varying/uniform을 선언함 (must be global)");
        qual = Q_NONE;
    }
    if (qual == Q_ATTRIBUTE) {
        if (p->stage != GLSL_VERTEX)
            cc_error(p->c, ln, "attribute는 꼭짓점 셰이더에만 (vertex shaders only)");
        if (!(t->base == B_FLOAT && t->rows >= 1) || t->base == B_ARRAY)
            if (!(t->base == B_FLOAT))
                cc_error(p->c, ln, "attribute는 float, vec, mat만 (bad attribute type)");
    }
    if (qual == Q_VARYING && !(t->base == B_FLOAT || (t->base == B_ARRAY && t->elem->base == B_FLOAT)))
        cc_error(p->c, ln, "varying은 float, vec, mat과 그 배열만 (bad varying type)");
    if (t->base == B_SAMPLER || (t->base == B_ARRAY && t->elem->base == B_SAMPLER))
        if (qual != Q_UNIFORM)
            cc_error(p->c, ln, "샘플러는 uniform이어야 함 (samplers must be uniforms)");
    /* redeclaring a built-in (invariant gl_Position, an array size for gl_TexCoord) */
    symbol *old = lookup(p, id->s);
    if (old && old->depth == 0 && p->depth == 0 && old->qual >= Q_BUILTIN_IN) {
        if (t->base == B_ARRAY && old->ty->base == B_ARRAY)
            return;
    }
    if (!strncmp(id->s, "gl_", 3))
        cc_error(p->c, ln, "gl_로 시작하는 이름은 쓸 수 없음 (reserved name %s)", id->s);
    symbol *s = declare(p, id->s, t, qual, ln);
    s->invariant = q->invariant;
    if (qual == Q_OUT && p->stage == GLSL_FRAGMENT && p->depth == 0)
        s->builtin = p->nfsout++;
    node *init = NULL;
    if (accept(p, "=")) {
        if (qual == Q_UNIFORM && p->c->version < 120)
            cc_error(p->c, ln, "uniform 초기화는 1.20부터 (uniform initializers need 1.20)");
        if (qual == Q_ATTRIBUTE || qual == Q_VARYING || qual == Q_OUT)
            cc_error(p->c, ln, "%s는 초기화할 수 없음 (cannot initialize)", id->s);
        init = parse_initializer(p, t, ln);
        if (init && t->base == B_ARRAY && init->ty->base == B_ARRAY)
            s->ty = init->ty;
    }
    if (s->ty->base == B_ARRAY && !s->ty->len) {
        cc_error(p->c, ln, "크기 없는 배열 %s (unsized array)", id->s);
        s->ty = type_array(p->c, s->ty->elem, 1);
    }
    if (qual == Q_CONST) {
        if (!init)
            cc_error(p->c, ln, "const %s에 값이 없음 (const without initializer)", id->s);
        else {
            float *v = fold(p, init);
            if (v) {
                s->constant = true;
                s->val = cc_alloc(p->c, (s->ty->slots + 1) * sizeof(float));
                memcpy(s->val, v, s->ty->slots * sizeof(float));
            } else if (p->c->version < 120 || p->depth == 0) {
                /* 1.20 allows any expression in a local const; keep it a plain variable */
                if (p->depth == 0)
                    cc_error(p->c, ln, "const %s의 값이 상수식이 아님 (not a constant expression)", id->s);
            }
        }
    }
    if (qual == Q_UNIFORM && init) {
        float *v = fold(p, init);
        if (!v)
            cc_error(p->c, ln, "uniform %s의 값이 상수식이 아님 (not a constant expression)", id->s);
        else {
            s->val = cc_alloc(p->c, (s->ty->slots + 1) * sizeof(float));
            memcpy(s->val, v, s->ty->slots * sizeof(float));
        }
        init = NULL;
    }
    if (s->global && p->u->nglobals % 64 == 0) {
        symbol **g = cc_alloc(p->c, (p->u->nglobals + 64) * sizeof *g);
        if (p->u->nglobals)
            memcpy(g, p->u->globals, p->u->nglobals * sizeof *g);
        p->u->globals = g;
    }
    if (s->global)
        p->u->globals[p->u->nglobals++] = s;
    node *d = mk(p, S_DECL, ln);
    d->sym = s;
    d->a = init;
    if (*nout == *cap) {
        int nc = *cap ? *cap * 2 : 16;
        node **nn = cc_alloc(p->c, nc * sizeof *nn);
        if (*nout)
            memcpy(nn, *out, *nout * sizeof *nn);
        *out = nn;
        *cap = nc;
    }
    (*out)[(*nout)++] = d;
}

static void parse_declaration(ps *p, quals *q, type *t, node ***out, int *nout, int *cap)
{
    if (at(p, ";")) {
        p->pos++;      /* struct S { ... }; or just a type */
        return;
    }
    do
        declarator(p, q, t, out, nout, cap);
    while (accept(p, ","));
    expect(p, ";");
}

/* ---------- statements ---------- */

static node *statement(ps *p);

static node *block(ps *p, bool scope)
{
    int ln = line(p);
    expect(p, "{");
    if (scope)
        scope_in(p);
    node *b = mk(p, S_BLOCK, ln);
    int cap = 0;
    while (!at(p, "}") && peek(p)->kind != TK_EOF) {
        int start = p->pos;
        node *s = statement(p);
        if (s) {
            if (b->narg == cap) {
                cap = cap ? cap * 2 : 16;
                node **n = cc_alloc(p->c, cap * sizeof *n);
                if (b->narg)
                    memcpy(n, b->arg, b->narg * sizeof *n);
                b->arg = n;
            }
            b->arg[b->narg++] = s;
        }
        if (p->pos == start)
            p->pos++;
    }
    expect(p, "}");
    if (scope)
        scope_out(p);
    return b;
}

static bool is_decl_start(ps *p)
{
    token *t = peek(p);
    if (tis(t, "const") || tis(t, "struct") || tis(t, "precision") || is_precision(t) ||
        tis(t, "invariant"))
        return true;
    type *ty = named_type(p, t);
    if (!ty)
        return false;
    /* a type followed by a name or '[' : float x; float[3] x; (not a constructor) */
    token *n = peek2(p);
    return n->kind == TK_IDENT || tis(n, "[");
}

static node *decl_statement(ps *p)
{
    int ln = line(p);
    quals q;
    int r = parse_quals(p, &q);
    if (r == 2)
        return mk(p, S_EMPTY, ln);
    type *t = parse_type(p);
    if (accept(p, "[")) {
        int len = parse_array_size(p);
        t = type_array(p->c, t, len);
    }
    node **out = NULL;
    int nout = 0, cap = 0;
    parse_declaration(p, &q, t, &out, &nout, &cap);
    if (nout == 1)
        return out[0];
    node *b = mk(p, S_BLOCK, ln);
    b->arg = out;
    b->narg = nout;
    b->op = 1;   /* no scope of its own */
    return b;
}

static node *cond_expr(ps *p)
{
    int ln = line(p);
    node *c = glsl_parse_expr(p);
    mark_used(c);
    if (!type_eq(c->ty, &t_bool)) {
        cc_error(p->c, ln, "조건은 bool이어야 함 (condition must be a bool)");
        return mk_const(p, &t_bool, ln);
    }
    return c;
}

static node *statement(ps *p)
{
    token *t = peek(p);
    int ln = t->line;
    if (at(p, "{"))
        return block(p, true);
    if (accept(p, ";"))
        return mk(p, S_EMPTY, ln);
    if (accept(p, "if")) {
        expect(p, "(");
        node *n = mk(p, S_IF, ln);
        n->a = cond_expr(p);
        expect(p, ")");
        scope_in(p);
        n->b = statement(p);
        scope_out(p);
        if (accept(p, "else")) {
            scope_in(p);
            n->c = statement(p);
            scope_out(p);
        }
        return n;
    }
    if (accept(p, "while")) {
        node *n = mk(p, S_WHILE, ln);
        expect(p, "(");
        n->b = cond_expr(p);
        expect(p, ")");
        p->loops++;
        scope_in(p);
        n->d = statement(p);
        scope_out(p);
        p->loops--;
        return n;
    }
    if (accept(p, "do")) {
        node *n = mk(p, S_DO, ln);
        p->loops++;
        scope_in(p);
        n->d = statement(p);
        scope_out(p);
        p->loops--;
        expect(p, "while");
        expect(p, "(");
        n->b = cond_expr(p);
        expect(p, ")");
        expect(p, ";");
        return n;
    }
    if (accept(p, "for")) {
        node *n = mk(p, S_FOR, ln);
        expect(p, "(");
        scope_in(p);
        if (!accept(p, ";")) {
            if (is_decl_start(p))
                n->a = decl_statement(p);
            else {
                node *e = mk(p, S_EXPR, ln);
                e->a = glsl_parse_expr(p);
                n->a = e;
                expect(p, ";");
            }
        }
        if (!at(p, ";"))
            n->b = cond_expr(p);
        expect(p, ";");
        if (!at(p, ")"))
            n->c = glsl_parse_expr(p);
        expect(p, ")");
        p->loops++;
        scope_in(p);
        n->d = statement(p);
        scope_out(p);
        p->loops--;
        scope_out(p);
        return n;
    }
    if (accept(p, "break") || accept(p, "continue")) {
        bool brk = tis(t, "break");
        if (!p->loops)
            cc_error(p->c, ln, "%s가 반복문 밖에 있음 (outside a loop)", t->s);
        expect(p, ";");
        return mk(p, brk ? S_BREAK : S_CONTINUE, ln);
    }
    if (accept(p, "discard")) {
        if (p->stage != GLSL_FRAGMENT)
            cc_error(p->c, ln, "discard는 조각 셰이더에서만 (fragment shaders only)");
        expect(p, ";");
        return mk(p, S_DISCARD, ln);
    }
    if (accept(p, "return")) {
        node *n = mk(p, S_RETURN, ln);
        type *rt = p->cur ? p->cur->ret : &t_void;
        if (!at(p, ";")) {
            node *e = glsl_parse_expr(p);
            mark_used(e);
            if (rt == &t_void)
                cc_error(p->c, ln, "void 함수가 값을 돌려줌 (void function returns a value)");
            else {
                n->a = convert(p, e, rt);
                if (!n->a)
                    cc_error(p->c, ln, "%s를 돌려줘야 하는데 %s (wrong return type)", TS(rt), TS2(e->ty));
            }
        } else if (rt != &t_void)
            cc_error(p->c, ln, "값 없이 return (missing return value)");
        expect(p, ";");
        return n;
    }
    if (is_decl_start(p))
        return decl_statement(p);
    node *n = mk(p, S_EXPR, ln);
    n->a = glsl_parse_expr(p);
    expect(p, ";");
    return n;
}

/* ---------- functions and the whole unit ---------- */

static void add_fn(ps *p, func *f)
{
    func *head = lookup_fn(p, f->name);
    if (head) {
        f->next = head->next;
        head->next = f;
        return;
    }
    if (p->nfns == p->capfns) {
        int cap = p->capfns ? p->capfns * 2 : 64;
        func **n = cc_alloc(p->c, cap * sizeof *n);
        if (p->nfns)
            memcpy(n, p->fns, p->nfns * sizeof *n);
        p->fns = n;
        p->capfns = cap;
    }
    p->fns[p->nfns++] = f;
}

static void function(ps *p, type *ret, const char *name, int ln)
{
    func *f = cc_alloc(p->c, sizeof *f);
    f->name = name;
    f->ret = ret;
    f->line = ln;
    symbol *params[64];
    int np = 0;
    expect(p, "(");
    scope_in(p);
    if (at(p, "void") && tis(peek2(p), ")"))
        p->pos++;
    if (!at(p, ")"))
        do {
            int qual = Q_IN;
            for (;;) {
                if (accept(p, "const")) continue;
                if (accept(p, "in")) { qual = Q_IN; continue; }
                if (accept(p, "out")) { qual = Q_OUT; continue; }
                if (accept(p, "inout")) { qual = Q_INOUT; continue; }
                if (is_precision(peek(p))) { p->pos++; continue; }
                break;
            }
            int pl = line(p);
            type *t = parse_type(p);
            if (accept(p, "[")) {
                int len = parse_array_size(p);
                t = type_array(p->c, t, len ? len : 1);
            }
            const char *pn = NULL;
            if (peek(p)->kind == TK_IDENT) {
                pn = peek(p)->s;
                p->pos++;
                if (accept(p, "[")) {
                    int len = parse_array_size(p);
                    t = type_array(p->c, t, len ? len : 1);
                }
            }
            if (t == &t_void) {
                cc_error(p->c, pl, "매개변수가 void (void parameter)");
                t = &t_float;
            }
            symbol *s;
            if (pn)
                s = declare(p, pn, t, qual, pl);
            else {
                s = cc_alloc(p->c, sizeof *s);
                s->ty = t;
                s->qual = qual;
                s->reg = -1;
                s->name = "";
            }
            if (t->base == B_SAMPLER && qual != Q_IN)
                cc_error(p->c, pl, "샘플러 매개변수는 in만 (sampler parameters are in)");
            if (np < 64)
                params[np++] = s;
        } while (accept(p, ","));
    expect(p, ")");
    f->nparam = np;
    f->param = cc_alloc(p->c, (np + 1) * sizeof *f->param);
    memcpy(f->param, params, np * sizeof *params);
    /* the same signature declared before? */
    func *prev = NULL;
    for (func *g = lookup_fn(p, name); g; g = g->next) {
        if (g->nparam != np)
            continue;
        bool same = true;
        for (int i = 0; i < np && same; i++)
            same = type_eq(g->param[i]->ty, params[i]->ty);
        if (same)
            prev = g;
    }
    if (prev && !type_eq(prev->ret, ret))
        cc_error(p->c, ln, "%s의 돌려주는 타입이 앞의 선언과 다름 (return type differs)", name);
    if (accept(p, ";")) {
        scope_out(p);
        if (!prev)
            add_fn(p, f);
        return;
    }
    if (prev && prev->body)
        cc_error(p->c, ln, "함수 %s를 두 번 정의함 (function redefined)", name);
    if (!prev) {
        add_fn(p, f);
        prev = f;
    }
    /* the definition's parameters (names may differ from the prototype's) */
    prev->param = f->param;
    p->cur = prev;
    prev->body = block(p, false);
    p->cur = NULL;
    scope_out(p);
    if (p->u->nfuncs % 64 == 0) {
        func **n = cc_alloc(p->c, (p->u->nfuncs + 64) * sizeof *n);
        if (p->u->nfuncs)
            memcpy(n, p->u->funcs, p->u->nfuncs * sizeof *n);
        p->u->funcs = n;
    }
    p->u->funcs[p->u->nfuncs++] = prev;
    if (!strcmp(name, "main")) {
        if (np || ret != &t_void)
            cc_error(p->c, ln, "main은 void main()이어야 함 (main must be void main())");
        p->u->main = prev;
    }
}

static void external(ps *p)
{
    int ln = line(p);
    if (accept(p, ";"))
        return;
    if (at(p, "invariant") && peek2(p)->kind == TK_IDENT && !named_type(p, peek2(p))) {
        /* invariant gl_Position, var; */
        p->pos++;
        do {
            token *id = peek(p);
            if (id->kind == TK_IDENT) {
                symbol *s = lookup(p, id->s);
                if (!s)
                    cc_error(p->c, ln, "선언하지 않은 이름 %s (undeclared)", id->s);
                else
                    s->invariant = true;
                p->pos++;
            }
        } while (accept(p, ","));
        expect(p, ";");
        return;
    }
    quals q;
    int r = parse_quals(p, &q);
    if (r == 2)
        return;
    type *t = parse_type(p);
    if (accept(p, "[")) {
        int len = parse_array_size(p);
        t = type_array(p->c, t, len);
    }
    if (peek(p)->kind == TK_IDENT && tis(peek2(p), "(")) {
        const char *name = peek(p)->s;
        p->pos++;
        if (q.q)
            cc_error(p->c, ln, "함수에 한정자를 붙일 수 없음 (qualifier on a function)");
        function(p, t, name, ln);
        return;
    }
    node **out = NULL;
    int nout = 0, cap = 0;
    parse_declaration(p, &q, t, &out, &nout, &cap);
    for (int i = 0; i < nout; i++) {
        if (!out[i]->a)
            continue;
        if (p->u->ninit % 64 == 0) {
            node **n = cc_alloc(p->c, (p->u->ninit + 64) * sizeof *n);
            if (p->u->ninit)
                memcpy(n, p->u->init, p->u->ninit * sizeof *n);
            p->u->init = n;
        }
        p->u->init[p->u->ninit++] = out[i];
    }
}

/* ---------- built-ins ---------- */

static symbol *bvar(ps *p, const char *name, type *t, int qual, int builtin)
{
    symbol *s = declare(p, cc_intern(p->c, name, strlen(name)), t, qual, 0);
    s->builtin = builtin;
    return s;
}

static type *bstruct(ps *p, const char *name, const char *const *mem, type *const *mt, int n)
{
    type *t = cc_alloc(p->c, sizeof *t);
    t->base = B_STRUCT;
    t->rows = t->cols = 1;
    t->name = cc_intern(p->c, name, strlen(name));
    t->nmem = n;
    t->mem = cc_alloc(p->c, n * sizeof *t->mem);
    t->memt = cc_alloc(p->c, n * sizeof *t->memt);
    for (int i = 0; i < n; i++) {
        t->mem[i] = cc_intern(p->c, mem[i], strlen(mem[i]));
        t->memt[i] = mt[i];
        t->slots += mt[i]->slots;
    }
    p->tdefs = p->tdefs;
    if (p->ntdefs == p->captdefs) {
        int cap = p->captdefs ? p->captdefs * 2 : 32;
        tdef *nd = cc_alloc(p->c, cap * sizeof *nd);
        if (p->ntdefs)
            memcpy(nd, p->tdefs, p->ntdefs * sizeof *nd);
        p->tdefs = nd;
        p->captdefs = cap;
    }
    p->tdefs[p->ntdefs++] = (tdef){ t->name, t, 0 };
    return t;
}

static void builtins(ps *p)
{
    cc *c = p->c;
    type *v4 = &t_vec[4], *v3 = &t_vec[3], *f = &t_float;
    static const struct { const char *n; int v; } consts[] = {
        { "gl_MaxLights", 8 }, { "gl_MaxClipPlanes", 6 }, { "gl_MaxTextureUnits", 2 },
        { "gl_MaxTextureCoords", 8 }, { "gl_MaxVertexAttribs", 16 },
        { "gl_MaxVertexUniformComponents", 4096 }, { "gl_MaxVaryingFloats", 64 },
        { "gl_MaxVaryingComponents", 64 },
        { "gl_MaxVertexTextureImageUnits", 16 }, { "gl_MaxCombinedTextureImageUnits", 16 },
        { "gl_MaxTextureImageUnits", 16 }, { "gl_MaxFragmentUniformComponents", 4096 },
        { "gl_MaxDrawBuffers", 4 }, { NULL, 0 }
    };
    for (int i = 0; consts[i].n; i++) {
        symbol *s = bvar(p, consts[i].n, &t_int, Q_CONST, 0);
        s->constant = true;
        s->val = cc_alloc(c, sizeof(float));
        s->val[0] = (float)consts[i].v;
    }
    type *mat4 = &t_mat[4][4];
    static const char *const mats[] = {
        "gl_ModelViewProjectionMatrix", "gl_ModelViewMatrix", "gl_ProjectionMatrix",
        "gl_ModelViewMatrixInverse", "gl_ProjectionMatrixInverse",
        "gl_ModelViewProjectionMatrixInverse", "gl_ModelViewMatrixTranspose",
        "gl_ProjectionMatrixTranspose", "gl_ModelViewProjectionMatrixTranspose",
        "gl_ModelViewMatrixInverseTranspose", "gl_ProjectionMatrixInverseTranspose",
        "gl_ModelViewProjectionMatrixInverseTranspose"
    };
    for (int i = 0; i < 12; i++)
        bvar(p, mats[i], mat4, Q_BUILTIN_UNIFORM, GLSL_B_MVP + i);
    bvar(p, "gl_NormalMatrix", &t_mat[3][3], Q_BUILTIN_UNIFORM, GLSL_B_NORMAL);
    bvar(p, "gl_TextureMatrix", type_array(c, mat4, 8), Q_BUILTIN_UNIFORM, GLSL_B_TEXMAT);
    bvar(p, "gl_ClipPlane", type_array(c, v4, 6), Q_BUILTIN_UNIFORM, GLSL_B_CLIPPLANE);
    {
        static const char *const m[] = { "near", "far", "diff" };
        type *mt[] = { f, f, f };
        bvar(p, "gl_DepthRange", bstruct(p, "gl_DepthRangeParameters", m, mt, 3), Q_BUILTIN_UNIFORM, GLSL_B_DEPTHRANGE);
    }
    {
        static const char *const m[] = { "color", "density", "start", "end", "scale" };
        type *mt[] = { v4, f, f, f, f };
        bvar(p, "gl_Fog", bstruct(p, "gl_FogParameters", m, mt, 5), Q_BUILTIN_UNIFORM, GLSL_B_FOG);
    }
    {
        static const char *const m[] = { "ambient" };
        type *mt[] = { v4 };
        bvar(p, "gl_LightModel", bstruct(p, "gl_LightModelParameters", m, mt, 1), Q_BUILTIN_UNIFORM, GLSL_B_LIGHTMODEL);
    }
    {
        static const char *const m[] = { "emission", "ambient", "diffuse", "specular", "shininess" };
        type *mt[] = { v4, v4, v4, v4, f };
        type *st = bstruct(p, "gl_MaterialParameters", m, mt, 5);
        bvar(p, "gl_FrontMaterial", st, Q_BUILTIN_UNIFORM, GLSL_B_FRONTMAT);
        bvar(p, "gl_BackMaterial", st, Q_BUILTIN_UNIFORM, GLSL_B_BACKMAT);
    }
    {
        static const char *const m[] = { "ambient", "diffuse", "specular", "position", "halfVector",
                                         "spotDirection", "spotExponent", "spotCutoff", "spotCosCutoff",
                                         "constantAttenuation", "linearAttenuation", "quadraticAttenuation" };
        type *mt[] = { v4, v4, v4, v4, v4, v3, f, f, f, f, f, f };
        bvar(p, "gl_LightSource", type_array(c, bstruct(p, "gl_LightSourceParameters", m, mt, 12), 8),
             Q_BUILTIN_UNIFORM, GLSL_B_LIGHT);
    }
    {
        static const char *const m[] = { "size", "sizeMin", "sizeMax", "fadeThresholdSize",
                                         "distanceConstantAttenuation", "distanceLinearAttenuation",
                                         "distanceQuadraticAttenuation" };
        type *mt[] = { f, f, f, f, f, f, f };
        bvar(p, "gl_Point", bstruct(p, "gl_PointParameters", m, mt, 7), Q_BUILTIN_UNIFORM, GLSL_B_POINT);
    }
    if (p->stage == GLSL_VERTEX) {
        bvar(p, "gl_Vertex", v4, Q_BUILTIN_IN, BV_A_VERTEX);
        bvar(p, "gl_Normal", v3, Q_BUILTIN_IN, BV_A_NORMAL);
        bvar(p, "gl_Color", v4, Q_BUILTIN_IN, BV_A_COLOR);
        bvar(p, "gl_SecondaryColor", v4, Q_BUILTIN_IN, BV_A_SECONDARY);
        bvar(p, "gl_FogCoord", f, Q_BUILTIN_IN, BV_A_FOGCOORD);
        for (int i = 0; i < 8; i++) {
            char n[32];
            snprintf(n, sizeof n, "gl_MultiTexCoord%d", i);
            bvar(p, n, v4, Q_BUILTIN_IN, BV_A_TEX0 + i);
        }
        bvar(p, "gl_Position", v4, Q_BUILTIN_OUT, BV_POSITION);
        bvar(p, "gl_PointSize", f, Q_BUILTIN_OUT, BV_POINTSIZE);
        bvar(p, "gl_ClipVertex", v4, Q_BUILTIN_OUT, BV_CLIPVERTEX);
        bvar(p, "gl_FrontColor", v4, Q_BUILTIN_OUT, BV_FRONTCOLOR);
        bvar(p, "gl_BackColor", v4, Q_BUILTIN_OUT, BV_BACKCOLOR);
        bvar(p, "gl_FrontSecondaryColor", v4, Q_BUILTIN_OUT, BV_FRONTSEC);
        bvar(p, "gl_BackSecondaryColor", v4, Q_BUILTIN_OUT, BV_BACKSEC);
        bvar(p, "gl_TexCoord", type_array(c, v4, 8), Q_BUILTIN_OUT, BV_TEXCOORD);
        bvar(p, "gl_FogFragCoord", f, Q_BUILTIN_OUT, BV_FOGFRAG);
    } else {
        bvar(p, "gl_FragCoord", v4, Q_BUILTIN_IN, BV_FRAGCOORD);
        bvar(p, "gl_FrontFacing", &t_bool, Q_BUILTIN_IN, BV_FRONTFACING);
        bvar(p, "gl_PointCoord", &t_vec[2], Q_BUILTIN_IN, BV_POINTCOORD);
        bvar(p, "gl_Color", v4, Q_BUILTIN_IN, BV_COLOR);
        bvar(p, "gl_SecondaryColor", v4, Q_BUILTIN_IN, BV_SECCOLOR);
        bvar(p, "gl_TexCoord", type_array(c, v4, 8), Q_BUILTIN_IN, BV_FIN_TEXCOORD);
        bvar(p, "gl_FogFragCoord", f, Q_BUILTIN_IN, BV_FIN_FOGFRAG);
        bvar(p, "gl_FragColor", v4, Q_BUILTIN_OUT, BV_FRAGCOLOR);
        bvar(p, "gl_FragData", type_array(c, v4, 4), Q_BUILTIN_OUT, BV_FRAGDATA);
        bvar(p, "gl_FragDepth", f, Q_BUILTIN_OUT, BV_FRAGDEPTH);
    }
}

void glsl_parse(cc *c, tokvec *tv, int stage, unit *u)
{
    init_types();
    ps p = { .c = c, .t = tv->t, .stage = stage, .u = u };
    u->stage = stage;
    builtins(&p);
    /* the built-ins are a scope of their own: user globals may not hide them, but
       they live at depth 0 like the globals */
    while (peek(&p)->kind != TK_EOF) {
        int start = p.pos;
        external(&p);
        if (p.pos == start)
            p.pos++;
    }
    for (int i = 0; i < p.nfns; i++)
        for (func *f = p.fns[i]; f; f = f->next)
            if (!f->body && f->name != cc_intern(c, "main", 4)) {
                /* a prototype without a body: an error only if it is called (found at link) */
            }
    if (!u->main)
        cc_error(c, 0, "main 함수가 없음 (no main function)");
}

/* ---------- the public face of compiling ---------- */

glsl_shader *glsl_compile(int stage, int n, const char *const *src, const int *len)
{
    glsl_shader *volatile s = calloc(1, sizeof(glsl_shader));   /* survives the longjmp */
    cc *c = calloc(1, sizeof *c);
    if (!s || !c) {
        free(s);
        free(c);
        return NULL;
    }
    s->stage = stage;
    s->c = c;
    s->u = cc_alloc(c, sizeof *s->u);
    if (!setjmp(c->bail)) {
        tokvec tv = { 0 };
        glsl_preprocess(c, n, src, len, &tv);
        if (!c->errors)
            glsl_parse(c, &tv, stage, s->u);
    }
    s->ok = !c->errors;
    s->log = c->log;
    return s;
}

bool glsl_shader_ok(const glsl_shader *s) { return s && s->ok; }
const char *glsl_shader_log(const glsl_shader *s) { return s && s->c->log ? s->c->log : ""; }
int glsl_shader_stage(const glsl_shader *s) { return s->stage; }

void glsl_shader_free(glsl_shader *s)
{
    if (!s)
        return;
    cc_free(s->c);
    free(s);
}
