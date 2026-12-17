/*
 * glsl.h: the OpenGL Shading Language (1.10 and 1.20) compiled for the
 * CPU, for gl.c's OpenGL 2.0.
 *
 * A shader is preprocessed, parsed and type-checked into a tree, then
 * turned into a list of scalar operations: every vector and matrix is
 * split into its components, every function is inlined, and what is
 * known at compile time is folded.  The operations run on GLSL_LANES
 * vertices or pixels at once (16, four 2x2 blocks of pixels, so dFdx and
 * dFdy are differences inside a block); branches and loops that some
 * lanes take and others don't are run under a mask, as a GPU does.
 *
 * The register file a program runs on is laid out as constants, then
 * uniforms, then inputs, then outputs, then working registers; constants
 * and uniforms are copied in once per draw (glsl_bind), inputs are
 * written by the caller, outputs read back after glsl_run.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_GLSL_H
#define DITTO_GLSL_H

#include <stdbool.h>
#include <stdint.h>

#define GLSL_LANES 16

typedef float glsl_reg[GLSL_LANES];

enum { GLSL_VERTEX, GLSL_FRAGMENT };

typedef struct glsl_shader glsl_shader;
typedef struct glsl_prog glsl_prog;
typedef struct glsl_exec glsl_exec;

/* sampler kinds, as declared in the shader */
enum { GLSL_S1D = 1, GLSL_S2D, GLSL_S3D, GLSL_SCUBE, GLSL_S1DSHADOW, GLSL_S2DSHADOW };

/* what a texture lookup asks for, given to the sampler callback */
enum {
    GLSL_TEX_PROJ = 1,     /* coordinates divided by the last one */
    GLSL_TEX_BIAS = 2,     /* lod[] is a bias added to the computed level */
    GLSL_TEX_LOD = 4,      /* lod[] is the level itself */
    GLSL_TEX_QUADS = 8,    /* lanes are 2x2 blocks: work the level out from them */
};

/*
 * The sampler callback: kind is a GLSL_S*, coord points at the
 * coordinates (one register per component; for shadow lookups the
 * reference value comes after the texture's own coordinates, then q when
 * projected), lod at a register or NULL.  It writes RGBA to out[0..3].
 */
typedef void (*glsl_sample_fn)(void *user, int unit, int kind, unsigned flags,
                               glsl_reg *coord, const float *lod, glsl_reg *out);

/* the built-in uniforms a program may read; gl.c fills them in */
enum {
    GLSL_B_MVP = 1,           /* gl_ModelViewProjectionMatrix (mat4) */
    GLSL_B_MV,                /* gl_ModelViewMatrix */
    GLSL_B_P,                 /* gl_ProjectionMatrix */
    GLSL_B_MVI,               /* gl_ModelViewMatrixInverse */
    GLSL_B_PI,                /* gl_ProjectionMatrixInverse */
    GLSL_B_MVPI,              /* gl_ModelViewProjectionMatrixInverse */
    GLSL_B_MVT,               /* the same three and the three above transposed */
    GLSL_B_PT,
    GLSL_B_MVPT,
    GLSL_B_MVIT,
    GLSL_B_PIT,
    GLSL_B_MVPIT,
    GLSL_B_NORMAL,            /* gl_NormalMatrix (mat3) */
    GLSL_B_TEXMAT,            /* gl_TextureMatrix[8] */
    GLSL_B_FOG,               /* gl_Fog: color, density, start, end, scale */
    GLSL_B_DEPTHRANGE,        /* gl_DepthRange: near, far, diff */
    GLSL_B_LIGHTMODEL,        /* gl_LightModel.ambient */
    GLSL_B_FRONTMAT,          /* gl_FrontMaterial: emission, ambient, diffuse, specular, shininess */
    GLSL_B_BACKMAT,
    GLSL_B_LIGHT,             /* gl_LightSource[8]: ambient diffuse specular position halfVector
                                 spotDirection spotExponent spotCutoff spotCosCutoff
                                 constant linear quadraticAttenuation (29 floats each) */
    GLSL_B_CLIPPLANE,         /* gl_ClipPlane[6] */
    GLSL_B_POINT,             /* gl_Point: size, sizeMin, sizeMax, fadeThresholdSize,
                                 distanceConstant, distanceLinear, distanceQuadratic */
    GLSL_B_COUNT
};

/* the built-in vertex attributes (which fixed-function array feeds them) */
enum {
    GLSL_A_VERTEX = -1, GLSL_A_NORMAL = -2, GLSL_A_COLOR = -3, GLSL_A_SECONDARY = -4,
    GLSL_A_FOGCOORD = -5, GLSL_A_TEXCOORD0 = -16  /* .. -23 for units 0..7 */
};

/* an active uniform, as glGetActiveUniform reports it */
struct glsl_uniform {
    char name[96];
    unsigned gltype;          /* GL_FLOAT_VEC3, GL_SAMPLER_2D... */
    int size;                 /* array length, 1 if not an array */
    int slot;                 /* first float in the uniform store */
    int comps;                /* floats per element */
    int location;             /* location of element 0 */
};

/* a location given out by glGetUniformLocation */
struct glsl_loc {
    int slot;
    unsigned gltype;
    int comps;
    int left;                 /* elements from here to the array's end */
    int sampler;              /* a sampler: holds a texture unit */
};

/* an active attribute */
struct glsl_attrib {
    char name[64];
    unsigned gltype;
    int size;
    int location;             /* generic location, or a GLSL_A_* for gl_Vertex etc. */
    int in;                   /* first input register (relative to glsl_in()) */
    int comps;                /* 1..4 per location; a matrix takes columns locations */
    int locs;                 /* locations taken (columns of a matrix) */
};

glsl_shader *glsl_compile(int stage, int n, const char *const *src, const int *len);
bool glsl_shader_ok(const glsl_shader *s);
const char *glsl_shader_log(const glsl_shader *s);
int glsl_shader_stage(const glsl_shader *s);
void glsl_shader_free(glsl_shader *s);

/*
 * Links one vertex and one fragment shader (either may be NULL for the
 * fixed function in its place, but gl.c asks for both).  bind gives the
 * location glBindAttribLocation set for a name, or -1.
 */
glsl_prog *glsl_link(glsl_shader *const *sh, int n, int (*bind)(void *u, const char *name), void *u);
bool glsl_prog_ok(const glsl_prog *p);
const char *glsl_prog_log(const glsl_prog *p);
void glsl_prog_free(glsl_prog *p);

int glsl_uniforms(const glsl_prog *p, const struct glsl_uniform **out);
int glsl_attribs(const glsl_prog *p, const struct glsl_attrib **out);
int glsl_uniform_location(const glsl_prog *p, const char *name);
const struct glsl_loc *glsl_location(const glsl_prog *p, int loc);
float *glsl_store(glsl_prog *p);             /* uniform values, by slot */
int glsl_builtin_slot(const glsl_prog *p, int b); /* slot of a GLSL_B_*, -1 if unused */
int glsl_varyings(const glsl_prog *p);       /* floats interpolated between the stages */
bool glsl_writes_depth(const glsl_prog *p);
bool glsl_uses_discard(const glsl_prog *p);
int glsl_draw_buffers(const glsl_prog *p);   /* gl_FragData[] outputs written (1 for gl_FragColor) */
bool glsl_writes_pointsize(const glsl_prog *p);
bool glsl_reads_frontfacing(const glsl_prog *p);

/* running: one glsl_exec per thread */
glsl_exec *glsl_exec_new(void);
void glsl_exec_free(glsl_exec *e);
/* fills constants and uniforms for one stage; call again after a uniform changes */
void glsl_bind(glsl_exec *e, glsl_prog *p, int stage, glsl_sample_fn fn, void *user);
/*
 * Input registers:
 *   vertex:   the attributes, at each glsl_attrib's in
 *   fragment: gl_FragCoord (4), gl_FrontFacing (1), gl_PointCoord (2),
 *             then the varyings (glsl_varyings of them)
 */
glsl_reg *glsl_in(glsl_exec *e);
/*
 * Output registers:
 *   vertex:   gl_Position (4), gl_PointSize (1), gl_ClipVertex (4), then the varyings
 *   fragment: colour 0 (4), colours 1.. (4 each), depth (1), then
 *             one register that is 1 where the pixel was discarded
 */
glsl_reg *glsl_out(glsl_exec *e);
void glsl_run(glsl_exec *e);
int glsl_out_depth(const glsl_prog *p);   /* index of depth in the fragment outputs */
int glsl_out_kill(const glsl_prog *p);    /* index of the discard register */

/* the fragment inputs before the varyings, and vertex outputs before them */
#define GLSL_FS_VARY 7
#define GLSL_VS_VARY 9

#endif
