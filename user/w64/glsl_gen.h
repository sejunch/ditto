/*
 * glsl_gen.h: what glsl_gen.c (the tree to scalar code) and glsl_link.c
 * (linking, liveness, registers, the public program calls) share.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_GLSL_GEN_H
#define DITTO_GLSL_GEN_H

#include "glsl_int.h"

/*
 * Registers while generating: a kind and an index.  They are laid out
 * for running only at the end (glsl_link.c), when it is known which
 * inputs, outputs and uniforms are left and how few working registers
 * the code can live with.
 */
enum {
    RK_K = 1,     /* a constant */
    RK_U,         /* a uniform, by its slot in the store */
    RK_A,         /* a vertex attribute, by float id */
    RK_FI,        /* fragment inputs before the varyings: gl_FragCoord, gl_FrontFacing, gl_PointCoord */
    RK_V,         /* a varying read by the fragment shader, by float id */
    RK_O,         /* a fixed output: vertex position etc., fragment colours, depth, kill */
    RK_VO,        /* a varying written by the vertex shader, by float id */
    RK_T,         /* a working register (allocated at the end) */
    RK_M,         /* memory: working registers that must stay together (arrays indexed at run time) */
};
#define REG(k, i) ((int)(((unsigned)(k) << 24) | (unsigned)(i)))
#define RK(r) ((int)((unsigned)(r) >> 24))
#define RI(r) ((int)((unsigned)(r) & 0xffffff))
#define NOREG (-1)

/* fixed outputs */
enum { O_POSITION = 0, O_POINTSIZE = 4, O_CLIPVERTEX = 5 };   /* vertex */
enum { O_DEPTH = 16, O_KILL = 17 };                            /* fragment, after 4 colours */

typedef struct val { int n; int *r; } val;

/* a uniform of the linked program (both stages share one store) */
typedef struct uentry {
    const char *name;
    type *ty;
    int slot;
    int builtin;              /* GLSL_B_*, 0 for the program's own */
    float *init;              /* initializer, or NULL */
} uentry;

/* a vertex attribute */
typedef struct aentry {
    const char *name;
    type *ty;
    int id;                   /* first float id */
    int builtin;              /* GLSL_A_* for gl_Vertex etc., 0 for the program's own */
} aentry;

/* a varying (and gl_Color, gl_TexCoord... between the stages) */
typedef struct ventry {
    const char *name;
    type *ty;
    int id;                   /* first float id */
    bool vs, fs;              /* declared by the vertex / fragment shader */
} ventry;

enum { VK_LOCAL, VK_GLOBAL, VK_UNIFORM, VK_INPUT, VK_OUTPUT, VK_CONST };

typedef struct vinfo {
    symbol *sym;
    const char *name;
    type *ty;
    int n;                    /* floats */
    int *bind;                /* the register holding each float now */
    int base;                 /* contiguous storage, NOREG if none */
    bool mem;                 /* lives in memory registers, written in place */
    bool ro;
    bool written;
    int epoch;                /* the mask it was declared under */
    int kind;                 /* VK_* */
    int oid;                  /* outputs: first RK_O index, or with vout the first RK_VO id */
    bool vout;
} vinfo;

enum { CX_FUNC, CX_LOOP, CX_IF };

typedef struct ctx {
    int kind;
    int cur;                  /* the lanes running here */
    int L;                    /* loops: lanes still looping */
    bool home;                /* cur may be changed in place by break/continue/return */
    bool dead;                /* nothing after this point runs */
    vinfo *ret;               /* functions: the value returned */
} ctx;

typedef struct gen {
    cc *c;
    glsl_prog *p;
    int stage;
    unit **units; int nunits;
    /* the code */
    ins *code; int ncode, capcode;
    int *label; int nlabel, caplabel;
    /* constants */
    float *kv; int nk, capk;
    int *kh; int capkh;
    int k0, k1;
    /* working and memory registers */
    int nt, nm;
    unsigned char *tmut; int captmut;
    int texs;                 /* the texture lookup scratch block */
    /* variables */
    vinfo **vars; int nvars, capvars;
    vinfo **gvars; int ngvars, capgvars;
    vinfo *kill;
    /* control */
    ctx cx[96]; int ncx;
    int epoch, nepoch;
    int inl;                  /* inlining depth */
    bool quads;
    /* the linked program's tables */
    uentry *uni; int nuni, capuni; int nslots;
    aentry *attr; int nattr, capattr; int naf;
    ventry *vary; int nvary, capvary; int nvf;
    /* per stage results, handed to glsl_link.c */
    struct vcode {
        ins *code; int ncode;
        float *kv; int nk;
        int nt, nm;
        bool quads;
    } out[2];
    int ndrawbuf;
    bool writes_depth, uses_discard, writes_pointsize, reads_frontfacing;
} gen;

void glsl_gen_stage(gen *g, int stage, unit **units, int n);
int glsl_nsrc(int op);   /* register operands a, b, c an ALU op reads */

#endif
