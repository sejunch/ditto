/*
 * glsl_int.h: what the parts of the GLSL compiler share (glsl_pp.c,
 * glsl_parse.c, glsl_gen.c, glsl_exec.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_GLSL_INT_H
#define DITTO_GLSL_INT_H

#include "glsl.h"
#include <stddef.h>
#include <setjmp.h>

/* ---------- tokens ---------- */

enum {
    TK_EOF, TK_IDENT, TK_INT, TK_FLOAT, TK_PUNCT, TK_NEWLINE, TK_HASH, TK_OTHER
};

typedef struct token {
    int kind;
    const char *s;            /* identifier or punctuator, interned */
    double v;                 /* value of a number */
    int line, file;
    unsigned char space;      /* white space before it */
    unsigned char bol;        /* first on its line */
    unsigned char noexpand;   /* a macro name that must not expand again */
} token;

typedef struct tokvec { token *t; int n, cap; } tokvec;

/* the compiler's state for one shader or one link */
typedef struct cc {
    char *log; int loglen, logcap;
    int errors;
    jmp_buf bail;             /* too many errors, or out of memory */
    /* a simple arena: everything is freed at once */
    struct arena *arena;
    /* interned strings */
    char **intern; int nintern, capintern;
    int version;
} cc;

void *cc_alloc(cc *c, size_t n);
char *cc_strdup(cc *c, const char *s, size_t n);
const char *cc_intern(cc *c, const char *s, size_t n);
void cc_error(cc *c, int line, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void cc_warn(cc *c, int line, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void cc_free(cc *c);
void tv_push(cc *c, tokvec *v, const token *t);

/* preprocess the sources into tokens (no newlines in the result) */
void glsl_preprocess(cc *c, int n, const char *const *src, const int *len, tokvec *out);

/* ---------- types ---------- */

enum { B_VOID, B_FLOAT, B_INT, B_BOOL, B_SAMPLER, B_STRUCT, B_ARRAY };

typedef struct type type;
struct type {
    int base;
    int rows, cols;           /* vectors: rows = size, cols = 1; matCxR: cols C, rows R */
    int samp;                 /* GLSL_S* for samplers */
    int len;                  /* arrays: length (0 while unsized) */
    type *elem;               /* arrays: element type */
    const char *name;         /* structs */
    int nmem;
    const char **mem;
    type **memt;
    int slots;                /* floats it takes */
};

extern type t_void, t_float, t_int, t_bool;
extern type t_vec[5], t_ivec[5], t_bvec[5];   /* [2..4] */
extern type t_mat[5][5];                       /* [cols][rows] */
extern type t_sampler[8];                      /* [GLSL_S*] */

int type_slots(const type *t);
bool type_eq(const type *a, const type *b);
bool type_scalar(const type *t);
bool type_vector(const type *t);
bool type_matrix(const type *t);
bool type_numeric(const type *t);  /* float, int, bool scalars/vectors/matrices */
const char *type_str(const type *t, char *buf, size_t n);
type *type_vecof(int base, int n);  /* base scalar of n components */
type *type_array(cc *c, type *elem, int len);
unsigned type_gl(const type *t);   /* GL_FLOAT_VEC3 etc. */

/* ---------- the tree ---------- */

enum {
    /* expressions */
    N_CONST, N_VAR, N_BIN, N_UN, N_ASSIGN, N_COND, N_CALL, N_CTOR, N_FIELD,
    N_SWIZZLE, N_INDEX, N_COMMA, N_PREINC, N_PREDEC, N_POSTINC, N_POSTDEC,
    N_BUILTIN, N_LENGTH,
    /* statements */
    S_EXPR, S_DECL, S_BLOCK, S_IF, S_FOR, S_WHILE, S_DO, S_BREAK, S_CONTINUE,
    S_RETURN, S_DISCARD, S_EMPTY
};

/* binary and unary operators */
enum {
    OP_ADD = 1, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_LT, OP_GT, OP_LE, OP_GE,
    OP_EQ, OP_NE, OP_AND, OP_OR, OP_XOR, OP_NEG, OP_NOT, OP_PLUS,
    OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR, OP_BNOT
};

/* qualifiers of a variable */
enum {
    Q_NONE, Q_CONST, Q_ATTRIBUTE, Q_VARYING, Q_UNIFORM, Q_IN, Q_OUT, Q_INOUT,
    Q_BUILTIN_IN, Q_BUILTIN_OUT, Q_BUILTIN_UNIFORM
};

typedef struct node node;
typedef struct symbol symbol;
typedef struct func func;

struct symbol {
    const char *name;
    type *ty;
    int qual;
    bool global;
    bool constant;            /* const with a value known now */
    float *val;               /* its value, type_slots floats */
    int builtin;              /* GLSL_B_* uniforms, input/output index for the others */
    int line;
    bool used, written;
    bool invariant;
    /* for the code generator */
    int reg;                  /* the code generator's variable, -1 before it has one */
    int depth;                /* scope depth it was declared at */
    unsigned char dyn;        /* indexed with a value known only when running */
};

struct func {
    const char *name;
    type *ret;
    int nparam;
    symbol **param;
    node *body;               /* NULL: a prototype */
    int builtin;              /* not 0: a built-in function */
    func *next;               /* next overload */
    int line;
    bool busy;                /* being inlined (catches recursion) */
};

struct node {
    int kind;
    int op;
    int line;
    type *ty;
    node *a, *b, *c, *d;      /* operands; for statements init/cond/step/body */
    node **arg;               /* call and constructor arguments, block statements */
    int narg;
    symbol *sym;              /* N_VAR, S_DECL */
    func *fn;                 /* N_CALL */
    int bi;                   /* N_BUILTIN: which */
    unsigned char swz[4];
    int nswz;
    int field;                /* N_FIELD: member index */
    float *val;               /* N_CONST: type_slots floats */
    bool lvalue;
};

/* built-in variables other than uniforms (symbol->builtin) */
enum {
    BV_POSITION = 1, BV_POINTSIZE, BV_CLIPVERTEX, BV_FRONTCOLOR, BV_BACKCOLOR,
    BV_FRONTSEC, BV_BACKSEC, BV_TEXCOORD, BV_FOGFRAG,      /* vertex outputs */
    BV_FRAGCOORD, BV_FRONTFACING, BV_COLOR, BV_SECCOLOR, BV_POINTCOORD,
    BV_FIN_TEXCOORD, BV_FIN_FOGFRAG,                        /* fragment inputs */
    BV_FRAGCOLOR, BV_FRAGDATA, BV_FRAGDEPTH,                /* fragment outputs */
    BV_A_VERTEX, BV_A_NORMAL, BV_A_COLOR, BV_A_SECONDARY, BV_A_FOGCOORD,
    BV_A_TEX0                                               /* .. BV_A_TEX0 + 7 */
};

/* built-in functions */
enum {
    BI_RADIANS = 1, BI_DEGREES, BI_SIN, BI_COS, BI_TAN, BI_ASIN, BI_ACOS, BI_ATAN,
    BI_SINH, BI_COSH, BI_TANH, BI_POW, BI_EXP, BI_LOG, BI_EXP2, BI_LOG2, BI_SQRT,
    BI_INVERSESQRT, BI_ABS, BI_SIGN, BI_FLOOR, BI_CEIL, BI_FRACT, BI_MOD, BI_MIN,
    BI_MAX, BI_CLAMP, BI_MIX, BI_STEP, BI_SMOOTHSTEP, BI_TRUNC, BI_ROUND,
    BI_LENGTH, BI_DISTANCE, BI_DOT, BI_CROSS, BI_NORMALIZE, BI_FTRANSFORM,
    BI_FACEFORWARD, BI_REFLECT, BI_REFRACT, BI_MATRIXCOMPMULT, BI_OUTERPRODUCT,
    BI_TRANSPOSE, BI_LESSTHAN, BI_LESSTHANEQUAL, BI_GREATERTHAN,
    BI_GREATERTHANEQUAL, BI_EQUAL, BI_NOTEQUAL, BI_ANY, BI_ALL, BI_NOT,
    BI_DFDX, BI_DFDY, BI_FWIDTH, BI_NOISE1, BI_NOISE2, BI_NOISE3, BI_NOISE4,
    BI_TEX,                   /* every texture lookup; the details in node->op */
    BI_COUNT
};

/* node->op of a BI_TEX: the sampler kind and GLSL_TEX_* flags */
#define TEX_KIND(op) ((op) & 15)
#define TEX_FLAGS(op) ((op) >> 4)

/* a parsed shader */
typedef struct unit {
    int stage;
    symbol **globals; int nglobals;
    func **funcs; int nfuncs;
    node **init;  int ninit;          /* global initializers, in order */
    func *main;
} unit;

struct glsl_shader {
    int stage;
    bool ok;
    char *log;
    cc *c;
    unit *u;
};

void glsl_parse(cc *c, tokvec *tv, int stage, unit *u);

/* ---------- the scalar code ---------- */

enum {
    I_END, I_MOV, I_ADD, I_SUB, I_MUL, I_DIV, I_MAD, I_NEG, I_ABS, I_SIGN,
    I_FLOOR, I_CEIL, I_FRACT, I_TRUNC, I_ROUND, I_MIN, I_MAX, I_SQRT, I_RSQ,
    I_EXP2, I_LOG2, I_EXP, I_LOG, I_POW, I_SIN, I_COS, I_TAN, I_ASIN, I_ACOS,
    I_ATAN, I_ATAN2, I_SINH, I_COSH, I_TANH, I_MOD, I_IDIV, I_SLT, I_SLE,
    I_SEQ, I_SNE, I_SEL,      /* d = a != 0 ? b : c */
    I_ANDN,                   /* d = a * (1 - b): mask a without b */
    I_NOT,                    /* d = a == 0 */
    I_LDX,                    /* d = reg[a + clamp(lane value of b) * e][lane], c entries */
    I_STX,                    /* reg[d + idx(b) * e] = a where mask c != 0; f entries */
    I_DDX, I_DDY,
    I_TEX,                    /* d..d+3 = sample(unit in reg a, coords from b, lod c, op e) */
    I_JMP,                    /* to d */
    I_JNONE,                  /* to d when a is 0 in every lane */
    I_JANY,                   /* to d when a is not 0 in some lane */
    I_IMOD,                   /* integer %: truncating, like C */
    I_BAND, I_BOR, I_BXOR, I_SHL, I_SHR, I_BNOT,
    I_COUNT
};

/*
 * What one operation does to one lane; the code generator folds
 * constants with it and glsl_exec.c runs it, so the two never differ.
 */
#include <math.h>
static inline float glsl_op(int op, float a, float b, float c)
{
    switch (op) {
    case I_MOV: return a;
    case I_ADD: return a + b;
    case I_SUB: return a - b;
    case I_MUL: return a * b;
    case I_DIV: return a / b;
    case I_MAD: return a * b + c;
    case I_NEG: return -a;
    case I_ABS: return fabsf(a);
    case I_SIGN: return (float)((a > 0) - (a < 0));
    case I_FLOOR: return floorf(a);
    case I_CEIL: return ceilf(a);
    case I_FRACT: return a - floorf(a);
    case I_TRUNC: return truncf(a);
    case I_ROUND: return rintf(a);
    case I_MIN: return b < a ? b : a;
    case I_MAX: return a < b ? b : a;
    case I_SQRT: return sqrtf(a);
    case I_RSQ: return 1.0f / sqrtf(a);
    case I_EXP2: return exp2f(a);
    case I_LOG2: return log2f(a);
    case I_EXP: return expf(a);
    case I_LOG: return logf(a);
    case I_POW: return powf(a, b);
    case I_SIN: return sinf(a);
    case I_COS: return cosf(a);
    case I_TAN: return tanf(a);
    case I_ASIN: return asinf(a);
    case I_ACOS: return acosf(a);
    case I_ATAN: return atanf(a);
    case I_ATAN2: return atan2f(a, b);
    case I_SINH: return sinhf(a);
    case I_COSH: return coshf(a);
    case I_TANH: return tanhf(a);
    case I_MOD: return a - b * floorf(a / b);
    case I_IDIV: return b != 0 ? truncf(a / b) : 0;
    case I_IMOD: return b != 0 ? fmodf(truncf(a), truncf(b)) : 0;
    case I_SLT: return a < b;
    case I_SLE: return a <= b;
    case I_SEQ: return a == b;
    case I_SNE: return a != b;
    case I_SEL: return a != 0 ? b : c;
    case I_ANDN: return b == 0 ? a : 0;
    case I_NOT: return a == 0;
    case I_BAND: return (float)((int)a & (int)b);
    case I_BOR: return (float)((int)a | (int)b);
    case I_BXOR: return (float)((int)a ^ (int)b);
    case I_SHL: return (float)((int)a << ((int)b & 31));
    case I_SHR: return (float)((int)a >> ((int)b & 31));
    case I_BNOT: return (float)~(int)a;
    case I_DDX: case I_DDY: return 0;   /* of a constant */
    }
    return 0;
}

typedef struct ins {
    int op;
    int d, a, b, c, e, f;
} ins;

struct glsl_prog {
    bool ok;
    char *log;
    struct stage_code {
        ins *code; int ncode;
        int nregs;
        int nconst; float *konst;     /* registers 0..nconst-1 */
        int ubase;                    /* uniforms start at this register */
        int inbase, nin;
        int outbase, nout;
        int uses_quads;
    } st[2];
    int nuniform_slots;
    float *store;
    struct glsl_uniform *uni; int nuni;
    struct glsl_loc *loc; int nloc;
    struct glsl_attrib *attr; int nattr;
    int bslot[GLSL_B_COUNT];
    int nvary;
    int ndrawbuf;
    bool depth, discard, pointsize, frontfacing;
    int out_depth, out_kill;
    struct glsl_names *names;         /* what glGetUniformLocation accepts */
};

#endif
