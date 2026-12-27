/*
 * gl.c: opengl32 and glu32: OpenGL 1.1 drawn by the CPU, for Windows
 * programs.
 *
 * Ditto has no GPU driver, so a program's OpenGL calls are carried out
 * here: the fixed-function pipeline of OpenGL 1.1 (matrices, lighting,
 * fog, textures with mipmaps, blending, alpha and depth tests, display
 * lists, vertex arrays) drawn into a buffer of the context's own, which
 * SwapBuffers shows in the window through gdi32.  wgl* binds a context
 * to a window's DC; glu32's matrix helpers, mipmap builder and quadrics
 * are here too.
 *
 * Triangles are clipped in clip space against the six planes of the view
 * volume, then filled with edge functions (8 bits under the pixel, the
 * top-left rule, so meshes have neither gaps nor pixels drawn twice),
 * colours and texture coordinates interpolated with perspective
 * correction, the mipmap level chosen per pixel.  Everything is plain C,
 * so the same program draws the same pixels on every run.
 *
 * The common case (no alpha test, colour mask, trilinear filter or
 * colour sum, a power-of-two texture repeating or clamped, blending off,
 * additive or by alpha) takes a
 * faster road: the attributes are exact every SPAN pixels of a row and
 * stepped in 16.16 fixed point between, texels mixed two channels at a
 * time.  It differs from the exact road by a step or two of 255; with
 * DITTO_GL_EXACT=1 every pixel takes the exact road.  Depth is kept as
 * 24-bit integers either way.
 *
 * All of OpenGL 1.1 is here, colour index mode aside (an RGBA window
 * only): the accumulation buffer, feedback and selection, evaluators,
 * texture coordinate generation, 1D textures, stipples, logic ops, pixel
 * transfer and pixel maps.
 *
 * Past 1.1, as a Windows driver gives them, by wglGetProcAddress (core
 * names and the extensions' names both) and in glGetString(GL_EXTENSIONS),
 * all of 1.2 to 1.5 but the optional imaging subset, so GL_VERSION is 1.5:
 *   1.2  3D textures, packed pixel types, BGRA, edge clamping, the base and max level
 *        and LOD clamps, separate specular colour, rescaled normals,
 *        glDrawRangeElements, the blend colour and equations of the
 *        imaging subset (MIN, MAX, SUBTRACT, REVERSE_SUBTRACT)
 *   1.3  two texture units (also GL_SGIS_multitexture, as GLQuake asks),
 *        cube maps with NORMAL_MAP and REFLECTION_MAP texgen,
 *        GL_COMBINE with DOT3 and the crossbar, compressed textures (S3TC
 *        DXT1, 3 and 5, decoded when given), the border clamp, transposed matrices, sample coverage kept
 *   1.4  mirrored repeat, the LOD bias, glBlendFuncSeparate, the
 *        secondary colour, fog coordinates, glWindowPos, point size
 *        attenuation, glMultiDrawArrays/Elements, automatic mipmaps,
 *        depth textures and the shadow comparison (with PCF when linear)
 *   1.5  vertex and index buffer objects, occlusion queries, the
 *        shadow functions past LEQUAL and GEQUAL
 *   and texture coordinates divided by q at each pixel, for projected
 *   textures
 *   wgl  WGL_EXT_swap_control, WGL_ARB/EXT_extensions_string
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "gui.h"
#include <limits.h>

typedef uint32_t GLenum, GLbitfield, GLuint;
typedef int32_t GLint, GLsizei;
typedef float GLfloat, GLclampf;
typedef double GLdouble, GLclampd;
typedef uint8_t GLubyte, GLboolean;
typedef int8_t GLbyte;
typedef int16_t GLshort;
typedef uint16_t GLushort;

/* ---- constants ---- */
enum {
    GL_POINTS = 0, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN,
    GL_QUADS, GL_QUAD_STRIP, GL_POLYGON,
    GL_DEPTH_BUFFER_BIT = 0x100, GL_STENCIL_BUFFER_BIT = 0x400, GL_COLOR_BUFFER_BIT = 0x4000, GL_ACCUM_BUFFER_BIT = 0x200,
    GL_ACCUM = 0x100, GL_LOAD = 0x101, GL_RETURN = 0x102, GL_MULT = 0x103,
    GL_RENDER = 0x1C00, GL_FEEDBACK = 0x1C01, GL_SELECT = 0x1C02,
    GL_PASS_THROUGH_TOKEN = 0x700, GL_POINT_TOKEN, GL_LINE_TOKEN, GL_POLYGON_TOKEN, GL_BITMAP_TOKEN,
    GL_DRAW_PIXEL_TOKEN, GL_COPY_PIXEL_TOKEN, GL_LINE_RESET_TOKEN,
    GL_2D = 0x600, GL_3D, GL_3D_COLOR, GL_3D_COLOR_TEXTURE, GL_4D_COLOR_TEXTURE,
    GL_NEVER = 0x200, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS,
    GL_ZERO = 0, GL_ONE = 1, GL_SRC_COLOR = 0x300, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
    GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE,
    GL_FRONT = 0x404, GL_BACK = 0x405, GL_FRONT_AND_BACK = 0x408,
    GL_INVALID_ENUM = 0x500, GL_INVALID_VALUE, GL_INVALID_OPERATION, GL_STACK_OVERFLOW, GL_STACK_UNDERFLOW,
    GL_OUT_OF_MEMORY,
    GL_EXP = 0x800, GL_EXP2 = 0x801,
    GL_CW = 0x900, GL_CCW = 0x901,
    GL_CURRENT_COLOR = 0xB00, GL_CURRENT_NORMAL = 0xB02, GL_CURRENT_TEXTURE_COORDS = 0xB03,
    GL_POINT_SIZE = 0xB11, GL_LINE_SMOOTH = 0xB20, GL_LINE_WIDTH = 0xB21, GL_LINE_STIPPLE = 0xB24,
    GL_POLYGON_MODE = 0xB40, GL_POLYGON_SMOOTH = 0xB41, GL_CULL_FACE = 0xB44, GL_CULL_FACE_MODE = 0xB45,
    GL_FRONT_FACE = 0xB46, GL_LIGHTING = 0xB50, GL_LIGHT_MODEL_LOCAL_VIEWER = 0xB51, GL_LIGHT_MODEL_TWO_SIDE = 0xB52,
    GL_LIGHT_MODEL_AMBIENT = 0xB53, GL_SHADE_MODEL = 0xB54, GL_COLOR_MATERIAL = 0xB57, GL_FOG = 0xB60,
    GL_FOG_DENSITY = 0xB62, GL_FOG_START = 0xB63, GL_FOG_END = 0xB64, GL_FOG_MODE = 0xB65, GL_FOG_COLOR = 0xB66,
    GL_DEPTH_RANGE = 0xB70, GL_DEPTH_TEST = 0xB71, GL_DEPTH_WRITEMASK = 0xB72, GL_DEPTH_CLEAR_VALUE = 0xB73,
    GL_DEPTH_FUNC = 0xB74, GL_STENCIL_TEST = 0xB90, GL_MATRIX_MODE = 0xBA0, GL_NORMALIZE = 0xBA1,
    GL_VIEWPORT = 0xBA2, GL_MODELVIEW_STACK_DEPTH = 0xBA3, GL_PROJECTION_STACK_DEPTH = 0xBA4,
    GL_MODELVIEW_MATRIX = 0xBA6, GL_PROJECTION_MATRIX = 0xBA7, GL_TEXTURE_MATRIX = 0xBA8,
    GL_ALPHA_TEST = 0xBC0, GL_ALPHA_TEST_FUNC = 0xBC1, GL_ALPHA_TEST_REF = 0xBC2, GL_DITHER = 0xBD0,
    GL_BLEND_DST = 0xBE0, GL_BLEND_SRC = 0xBE1, GL_BLEND = 0xBE2, GL_SCISSOR_BOX = 0xC10, GL_SCISSOR_TEST = 0xC11,
    GL_COLOR_CLEAR_VALUE = 0xC22, GL_COLOR_WRITEMASK = 0xC23, GL_DOUBLEBUFFER = 0xC32,
    GL_PERSPECTIVE_CORRECTION_HINT = 0xC50, GL_UNPACK_ROW_LENGTH = 0xCF2, GL_UNPACK_SKIP_ROWS = 0xCF3,
    GL_UNPACK_SKIP_PIXELS = 0xCF4, GL_UNPACK_ALIGNMENT = 0xCF5, GL_PACK_ROW_LENGTH = 0xD02,
    GL_PACK_ALIGNMENT = 0xD05, GL_MAX_LIGHTS = 0xD31, GL_MAX_CLIP_PLANES = 0xD32, GL_MAX_TEXTURE_SIZE = 0xD33,
    GL_MAX_MODELVIEW_STACK_DEPTH = 0xD36, GL_MAX_PROJECTION_STACK_DEPTH = 0xD38, GL_MAX_TEXTURE_STACK_DEPTH = 0xD39,
    GL_MAX_VIEWPORT_DIMS = 0xD3A, GL_MAX_LIST_NESTING = 0xB31, GL_RED_BITS = 0xD52, GL_GREEN_BITS = 0xD53,
    GL_BLUE_BITS = 0xD54, GL_ALPHA_BITS = 0xD55, GL_DEPTH_BITS = 0xD56, GL_STENCIL_BITS = 0xD57,
    GL_TEXTURE_2D = 0xDE1, GL_TEXTURE_WIDTH = 0x1000, GL_TEXTURE_HEIGHT = 0x1001,
    GL_DONT_CARE = 0x1100, GL_FASTEST = 0x1101, GL_NICEST = 0x1102,
    GL_AMBIENT = 0x1200, GL_DIFFUSE, GL_SPECULAR, GL_POSITION, GL_SPOT_DIRECTION, GL_SPOT_EXPONENT, GL_SPOT_CUTOFF,
    GL_CONSTANT_ATTENUATION, GL_LINEAR_ATTENUATION, GL_QUADRATIC_ATTENUATION,
    GL_COMPILE = 0x1300, GL_COMPILE_AND_EXECUTE = 0x1301,
    GL_BYTE = 0x1400, GL_UNSIGNED_BYTE, GL_SHORT, GL_UNSIGNED_SHORT, GL_INT, GL_UNSIGNED_INT, GL_FLOAT,
    GL_2_BYTES, GL_3_BYTES, GL_4_BYTES, GL_DOUBLE,
    GL_EMISSION = 0x1600, GL_SHININESS = 0x1601, GL_AMBIENT_AND_DIFFUSE = 0x1602,
    GL_MODELVIEW = 0x1700, GL_PROJECTION = 0x1701, GL_TEXTURE = 0x1702,
    GL_COLOR = 0x1800, GL_DEPTH = 0x1801, GL_STENCIL = 0x1802,
    GL_ALPHA = 0x1906, GL_RGB = 0x1907, GL_RGBA = 0x1908, GL_LUMINANCE = 0x1909, GL_LUMINANCE_ALPHA = 0x190A,
    GL_POINT = 0x1B00, GL_LINE = 0x1B01, GL_FILL = 0x1B02,
    GL_FLAT = 0x1D00, GL_SMOOTH = 0x1D01,
    GL_KEEP = 0x1E00, GL_REPLACE = 0x1E01, GL_INCR = 0x1E02, GL_DECR = 0x1E03, GL_INVERT = 0x150A, GL_ADD = 0x0104,
    GL_STENCIL_INDEX = 0x1901, GL_STENCIL_CLEAR_VALUE = 0xB91, GL_STENCIL_FUNC = 0xB92, GL_STENCIL_VALUE_MASK = 0xB93,
    GL_STENCIL_FAIL = 0xB94, GL_STENCIL_PASS_DEPTH_FAIL = 0xB95, GL_STENCIL_PASS_DEPTH_PASS = 0xB96,
    GL_STENCIL_REF = 0xB97, GL_STENCIL_WRITEMASK = 0xB98,
    GL_VENDOR = 0x1F00, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02, GL_EXTENSIONS = 0x1F03,
    GL_MODULATE = 0x2100, GL_DECAL = 0x2101, GL_TEXTURE_ENV_MODE = 0x2200, GL_TEXTURE_ENV_COLOR = 0x2201,
    GL_TEXTURE_ENV = 0x2300,
    GL_NEAREST = 0x2600, GL_LINEAR = 0x2601,
    GL_NEAREST_MIPMAP_NEAREST = 0x2700, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR,
    GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T,
    GL_CLAMP = 0x2900, GL_REPEAT = 0x2901,
    GL_POLYGON_OFFSET_UNITS = 0x2A00, GL_POLYGON_OFFSET_POINT = 0x2A01, GL_POLYGON_OFFSET_LINE = 0x2A02,
    GL_CLIP_PLANE0 = 0x3000, GL_LIGHT0 = 0x4000,
    GL_POLYGON_OFFSET_FILL = 0x8037, GL_POLYGON_OFFSET_FACTOR = 0x8038, GL_RESCALE_NORMAL = 0x803A,
    GL_TEXTURE_BINDING_2D = 0x8069, GL_VERTEX_ARRAY = 0x8074, GL_NORMAL_ARRAY = 0x8075, GL_COLOR_ARRAY = 0x8076,
    GL_INDEX_ARRAY = 0x8077, GL_TEXTURE_COORD_ARRAY = 0x8078, GL_EDGE_FLAG_ARRAY = 0x8079,
    GL_BGR = 0x80E0, GL_BGRA = 0x80E1, GL_CLAMP_TO_EDGE = 0x812F, GL_GENERATE_MIPMAP = 0x8191,
    GL_COLOR_MATERIAL_FACE = 0xB55, GL_COLOR_MATERIAL_PARAMETER = 0xB56,
};

#define MAX_LIGHTS 8
#define MAX_LEVELS 13                   /* textures up to 4096x4096 */
#define MAX_3D_SIZE 256                 /* 3D textures up to 256x256x256 */
#define MAX_CUBE_SIZE 2048
#define STACK_MV 32
#define STACK_OTHER 4
#define MAX_NAMES 64                   /* the selection name stack */
#define MAX_EVAL_ORDER 30              /* the most control points a map takes along one direction */
#define MAX_LIST_DEPTH 64
#define DEPTH_MAX 0xffffffu

/* ---- the state ---- */

typedef struct {
    float m[16];                        /* column-major, as OpenGL */
} mat4;

typedef struct {
    int w, h;
    uint32_t *px;                       /* 0xAARRGGBB, row 0 at the bottom (t = 0) */
    uint8_t *blob;                      /* a compressed image as given, for glGetCompressedTexImage */
    int blob_size;
    GLenum blob_fmt;                    /* its S3TC format; 0: not compressed */
    int d;                              /* a 3D texture's depth in slices (px holds them one after
                                         * another, the nearest first); 0 for the others */
    int depth;                          /* the texels are depths, 0 .. DEPTH_MAX (ARB_depth_texture) */
    GLenum ifmt;                        /* a depth level's internal format, as given */
} level;

static void lv_free(level *l)
{
    free(l->px), free(l->blob);
    memset(l, 0, sizeof *l);
}

typedef struct texture {
    GLuint name;
    int used;
    level lv[MAX_LEVELS];
    int nlevels;                        /* levels given, from 0 */
    GLenum min, mag, wrap_s, wrap_t;
    int gen_mipmap;
    int one_d;                          /* a 1D texture: t is not wrapped */
    GLenum target;                      /* what it was first bound to (1D, 2D, 3D, cube map); 0 not yet */
    float border[4];                    /* GL_TEXTURE_BORDER_COLOR, for GL_CLAMP_TO_BORDER */
    uint32_t border_px;
    int base, max_level;                /* the levels used (GL_TEXTURE_BASE_LEVEL, _MAX_LEVEL) */
    float min_lod, max_lod, lod_bias;   /* (GL_TEXTURE_MIN_LOD, _MAX_LOD, _LOD_BIAS) */
    GLenum wrap_r;                      /* 3D textures (1.2) */
    level *faces;                       /* a cube map's six faces (+X, -X, +Y, -Y, +Z, -Z), MAX_LEVELS
                                         * each, made when the first is given; lv is not used */
    GLenum cmp_mode, cmp_func;          /* ARB_shadow: TEXTURE_COMPARE_MODE and _FUNC */
    GLenum depth_mode;                  /* ARB_depth_texture: DEPTH_TEXTURE_MODE */
} texture;

static void tex_defaults(texture *t)
{
    t->min = GL_NEAREST_MIPMAP_LINEAR, t->mag = GL_LINEAR;
    t->wrap_s = t->wrap_t = t->wrap_r = GL_REPEAT;
    t->base = 0, t->max_level = 1000;
    t->cmp_mode = 0, t->cmp_func = GL_LEQUAL, t->depth_mode = 0x1909;  /* NONE, LEQUAL, LUMINANCE */
    t->min_lod = -1000, t->max_lod = 1000, t->lod_bias = 0;
    memset(t->border, 0, sizeof t->border);
    t->border_px = 0;
}

typedef struct {
    float ambient[4], diffuse[4], specular[4], position[4], spot_dir[3];
    float spot_exp, spot_cut, att[3];
    int on;
} light;

typedef struct {
    float ambient[4], diffuse[4], specular[4], emission[4], shininess;
} material;

/* a recorded call of a display list */
typedef struct {
    int op;
    GLenum e[3];
    float f[16];
    void *data;                         /* glBitmap's bits, owned by the list */
} lop;

typedef struct {
    GLuint name;
    lop *ops;
    int n, cap;
    int used;
} dlist;

/* a buffer object (ARB_vertex_buffer_object, OpenGL 1.5): bytes kept
 * here that vertex arrays and glDrawElements read by offset.  Each is
 * allocated on its own so arrays can point at it; a deleted one stays
 * (empty, dead) for arrays in other contexts that still name it. */
typedef struct gbuf {
    GLuint name;
    uint8_t *data;
    size_t size;
    GLenum usage, access;
    int mapped, dead;
} gbuf;

/* Where the bytes live: a 32-bit program maps them (glMapBuffer), so for
 * one they are below 4 GiB (gl32.c points these at its 32-bit heap). */
static void *gl_malloc(size_t n) { return malloc(n); }
void *(*gl_buf_alloc)(size_t n) = gl_malloc;
void (*gl_buf_free)(void *p) = free;

typedef struct {
    int on, size;
    GLenum type;
    GLsizei stride;
    const void *ptr;                    /* where the data is now */
    const void *uptr;                   /* as given: an offset when buf is set */
    gbuf *buf;                          /* the buffer it was given in, NULL none */
} array;

/* an occlusion query (ARB_occlusion_query): samples that passed */
typedef struct {
    GLuint name;
    int used, begun;
    uint64_t samples;
} gquery;

/* a vertex on its way to the screen */
typedef struct {
    float c[4];                         /* clip coordinates */
    float col[8];                       /* colour, 0..1: the primary, then the secondary (1.4 colour sum) */
    float s, t, r, q;                   /* texture coordinates, not yet divided by q */
    float s1, t1, r1, q1;               /* unit 1's, when it is on */
    int edge;                           /* the edge flag: an edge starts here */
    float fog;                          /* fog factor: 1 none, 0 all fog */
    float psize;                        /* a point's size after 1.4's attenuation; 0: glPointSize's */
    float x, y, z, iw;                  /* window coordinates after the divide */
} vtx;

/* texture coordinate generation, for s, t, r and q */
typedef struct {
    int on[4];
    GLenum mode[4];                     /* EYE_LINEAR, OBJECT_LINEAR, SPHERE_MAP, NORMAL_MAP, REFLECTION_MAP */
    float obj[4][4], eye[4][4];         /* the eye planes as kept: times the modelview's inverse */
} texgen;

/* GL_ARB_texture_env_combine (1.3): the function for colour and for
 * alpha, three sources and operands each (0..2 colour, 3..5 alpha) */
typedef struct {
    GLenum rgb, alpha, src[6], op[6];
    float scale_rgb, scale_a;
} combine;

static void comb_defaults(combine *c)
{
    c->rgb = c->alpha = 0x2100;         /* MODULATE */
    static const GLenum src[6] = { 0x1702, 0x8578, 0x8576, 0x1702, 0x8578, 0x8576 };   /* TEXTURE, PREVIOUS, CONSTANT */
    static const GLenum op[6] = { 0x300, 0x300, 0x302, 0x302, 0x302, 0x302 };          /* SRC_COLOR, .., SRC_ALPHA */
    memcpy(c->src, src, sizeof src);
    memcpy(c->op, op, sizeof op);
    c->scale_rgb = c->scale_a = 1;
}

/* what a texture unit keeps (GL_ARB_multitexture) */
typedef struct {
    texgen gen;
    int tex2d, tex1d, tex3d, texcube, tex_ident, ntx;
    GLuint bound, bound1d, bound3d, boundcube;
    GLenum env_mode;
    float env_color[4];
    float env_lod_bias;                 /* GL_TEXTURE_FILTER_CONTROL's GL_TEXTURE_LOD_BIAS */
    combine comb;
    mat4 tx[STACK_OTHER];
} texunit;

/* an evaluator's map: control points, k values each, along one direction
 * (map1) or a u by v grid of them, u first (map2) */
typedef struct {
    int order;
    float u1, u2;
    float *pts;                         /* NULL: the single default point */
} map1;

typedef struct {
    int uorder, vorder;
    float u1, u2, v1, v2;
    float *pts;
} map2;

typedef struct glctx {
    HANDLE hwnd;
    /* the buffers */
    int w, h;
    uint32_t *color;                    /* the buffer drawn into: the back buffer unless glDrawBuffer moved it */
    uint32_t *front, *scratch;          /* made when first needed; swapped with color while drawn into */
    int target;                         /* in color: 0 the back buffer, 1 the front, 2 none (scratch) */
    GLenum draw_buffer, read_buffer;
    uint32_t *depth;                /* 24 bits: 0 near .. DEPTH_MAX far */
    uint8_t *stencil;               /* 8 bits */
    float *accum;                   /* the accumulation buffer, RGBA in [-1,1]; made when first used */
    float clear_accum[4];
    /* matrices */
    mat4 mv[STACK_MV], pr[STACK_OTHER], tx[STACK_OTHER];
    int nmv, npr, ntx;
    GLenum mode;
    int mv_inv_ok;                      /* the normal matrix is up to date */
    float nrm[9];
    /* the viewport and depth range */
    int vx, vy, vw, vh;
    float zn, zf;
    int scissor[4];
    /* what is on */
    int depth_test, depth_write, blend, cull, tex2d, alpha_test, fog, lighting, color_material, normalize,
        scissor_test, poly_offset_fill, two_side, local_viewer;
    GLenum blend_src_a, blend_dst_a, blend_eq, blend_eq_a; /* 1.4 separate factors; 1.2 imaging equation */
    float blend_color[4];
    GLenum depth_func, blend_src, blend_dst, cull_face, front_face, shade, alpha_func, fog_mode, cm_face, cm_mode;
    GLenum poly_mode[2];                /* front, back */
    float alpha_ref, fog_density, fog_start, fog_end, fog_color[4];
    float clear_color[4], clear_depth;
    int color_mask[4];
    /* the stencil buffer's state */
    int stencil_test, stencil_ref, clear_stencil;
    GLuint stencil_mask, stencil_write;
    GLenum stencil_func, stencil_fail, stencil_zfail, stencil_zpass;
    /* user clip planes: in eye space as given, in clip space for drawing */
    int clip_on[6];
    double clip_eye[6][4];
    float uplane[6][4];
    int nuplane;
    float point_size, line_width, offset_factor, offset_units;
    float point_min, point_max, point_fade, point_att[3];   /* 1.4 point parameters */
    int swap_interval;
    GLenum compress_hint;
    float sample_cov;
    int sample_inv;
    GLenum env_mode;
    float env_color[4];
    float env_lod_bias;
    combine comb;
    float light_ambient[4];
    light lights[MAX_LIGHTS];
    material mat[2];                    /* front, back */
    /* the current vertex attributes */
    float cur_sec[4], cur_fogc;         /* EXT_secondary_color, EXT_fog_coord */
    int color_sum_on, rescale_normal;
    GLenum light_color_ctl, fog_src;    /* LIGHT_MODEL_COLOR_CONTROL, FOG_COORDINATE_SOURCE */
    array sa, fa;                       /* the secondary colour and fog coordinate arrays */
    float cur_col[4], cur_nrm[3], cur_tex[4];
    /* glBegin/glEnd */
    GLenum prim;
    int in_begin;
    mat4 mvp;                       /* projection x modelview, from glBegin on */
    int tex_ident;                  /* the texture matrix is the identity */
    vtx *vb;
    int nvb, capvb;
    /* textures */
    texture *tex;
    int ntex;
    int *tex_slot, ntex_slot;           /* name -> index + 1 for small names, checked on use */
    GLuint bound;                       /* 0: the default texture */
    texture tex0;
    int tex1d;                          /* GL_TEXTURE_1D: on (GL_TEXTURE_2D comes first) */
    GLuint bound1d;
    texture tex0_1d;                    /* the default 1D texture */
    int tex3d, texcube;                 /* GL_TEXTURE_3D, GL_TEXTURE_CUBE_MAP on: a cube map comes
                                         * before 3D, 3D before 2D */
    GLuint bound3d, boundcube;
    texture tex0_3d, tex0_cube;         /* the default 3D texture and cube map */
    texgen gen;                         /* the active unit's */
    int gen_any, gen1_any;              /* while drawing: unit 0's, unit 1's on */
    /* stipples, logical operations, edge flags, colour index (kept only) */
    int line_stipple_on, stipple_factor, stipple_count;
    unsigned stipple_pattern;
    int poly_stipple_on;
    uint8_t poly_stipple[128];          /* 32 rows of 32 bits, the bottom row first */
    int logic_on, index_logic_on;
    GLenum logic_op;
    int edge_flag, use_edges;
    array ea, ia;                       /* edge flag and colour index arrays */
    float cur_index, clear_index;
    GLuint index_mask;
    /* selection and feedback: GL_RENDER draws, the others only report */
    GLenum render_mode;
    GLuint *sel_buf;
    int sel_size, sel_used, sel_hits, sel_over;
    GLuint names[MAX_NAMES];
    int nnames, hit;
    float hit_zmin, hit_zmax;
    GLfloat *fb_buf;
    int fb_size, fb_used, fb_over;
    GLenum fb_type;
    int line_reset;                     /* the next line in feedback starts a stipple */
    /* evaluators: GL_MAP1_COLOR_4 .. GL_MAP1_VERTEX_4 and the MAP2 ones */
    map1 m1[9];
    map2 m2[9];
    int m1_on[9], m2_on[9], auto_normal;
    int grid1_n, grid2_un, grid2_vn;
    float grid1[2], grid2[4];
    /* display lists */
    dlist *lists;
    int nlists;
    GLuint compiling;                   /* the list being compiled, 0 none */
    GLenum compile_mode;
    int list_depth;
    /* vertex arrays */
    array va, na, ca, ta;
    /* pixel store */
    int unpack_align, pack_align, unpack_row;
    int unpack_skip_rows, unpack_skip_pixels, unpack_swap, unpack_lsb;
    int pack_row, pack_skip_rows, pack_skip_pixels, pack_swap, pack_lsb;
    int unpack_image_height, unpack_skip_images, pack_image_height, pack_skip_images;  /* 3D images (1.2) */
    struct proxy_answer { int w, h, d, border; GLenum ifmt; } proxy[4];  /* the last proxy asked for: 1D, 2D, 3D, cube */
    /* pixel transfer: scale and bias, index shift and offset, the maps */
    float px_scale[4], px_bias[4], depth_scale, depth_bias;
    int map_color, map_stencil, index_shift, index_offset;
    int pmap_n[10];                     /* I_TO_I, S_TO_S, I_TO_R .. I_TO_A, R_TO_R .. A_TO_A */
    float *pmap[10];
    int no_transfer;                    /* unpacking for a display list: transfer on replay */
    float zoom[2];                  /* glPixelZoom */
    GLenum error;
    struct glctx *share;                /* wglShareLists: textures and lists from here */
    GLuint next_tex, next_list;
    GLuint list_base;                   /* glListBase */         /* names handed out (in the sharing context) */
    dlist build;                        /* the list being compiled */
    int replaying;                      /* running a list: record nothing */
    /* the raster position, for glBitmap and glDrawPixels */
    float raster[4], raster_col[4];
    int raster_valid;
    /* glPushAttrib, glPushClientAttrib */
    struct saved *attr;
    int nattr;
    array client[4][9];                 /* vertex, normal, colour, unit 0's, unit 1's texture, edge, index, secondary, fog */
    int client_saved_unit[4], client_store[4][16];
    GLbitfield client_mask[4];
    int nclient;
    /* GL_ARB_multitexture, two units. The texture fields above (tex2d,
     * bound, env_mode, env_color, tx, ntx, tex_ident) are the active
     * unit's, and ta is the client unit's; the other unit's are kept here.
     * While a primitive is drawn, unit 0 is brought in, so other is unit 1. */
    int active_unit, client_unit;
    int swapped;                        /* 1: units swapped for drawing, 2: arrays */
    texunit other;
    array ta_other;
    float cur_tex1[4];                  /* unit 1's current texture coordinates */
    const texture *t1;                  /* unit 1's texture while drawing, NULL off */
    int tex1_ident;
    int begin_did;                      /* what glBegin swapped, for glEnd */
    /* buffer objects: kept in the sharing context, as textures are */
    gbuf **bufs;
    int nbufs;
    GLuint next_buf;
    unsigned buf_gen;                   /* bumped when a buffer's bytes move */
    unsigned arrays_gen;                /* the generation the arrays were fixed at */
    gbuf *array_buf, *elem_buf;         /* GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER */
    /* occlusion queries, this context's */
    gquery *queries;
    int nqueries;
    GLuint next_query;
    gquery *query;                      /* counting now, NULL none */
    struct glctx *next;                 /* every context, for SwapBuffers */
} glctx;

static __thread glctx *C;               /* the current context */
static void rq_flush(void);              /* draws what is queued (the fast path's threads) */
static __thread HANDLE cur_dc;

static void err(GLenum e)
{
    if (C && !C->error) C->error = e;
}

/* ---- matrices ---- */

static void m_ident(mat4 *a)
{
    memset(a, 0, sizeof *a);
    a->m[0] = a->m[5] = a->m[10] = a->m[15] = 1;
}

static void m_mul(mat4 *r, const mat4 *a, const mat4 *b)
{
    mat4 t;
    for (int c = 0; c < 4; c++)
        for (int i = 0; i < 4; i++)
            t.m[c * 4 + i] = a->m[i] * b->m[c * 4] + a->m[4 + i] * b->m[c * 4 + 1] + a->m[8 + i] * b->m[c * 4 + 2] +
                             a->m[12 + i] * b->m[c * 4 + 3];
    *r = t;
}

static void m_apply(const mat4 *a, const float v[4], float out[4])
{
    for (int i = 0; i < 4; i++)
        out[i] = a->m[i] * v[0] + a->m[4 + i] * v[1] + a->m[8 + i] * v[2] + a->m[12 + i] * v[3];
}

static mat4 *top(void)
{
    switch (C->mode) {
    case GL_PROJECTION: return &C->pr[C->npr - 1];
    case GL_TEXTURE: return &C->tx[C->ntx - 1];
    default: return &C->mv[C->nmv - 1];
    }
}

static void changed(void)
{
    if (C->mode == GL_MODELVIEW) C->mv_inv_ok = 0;
}

/* the inverse transpose of the modelview's upper 3x3, for normals */
static void normal_matrix(void)
{
    if (C->mv_inv_ok) return;
    const float *m = C->mv[C->nmv - 1].m;
    float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    float A = e * i - f * h, B = -(d * i - f * g), Cc = d * h - e * g;
    float det = a * A + b * B + c * Cc;
    float id = fabsf(det) > 1e-30f ? 1.0f / det : 0;
    /* inverse transposed: n' = N n with N rows = cofactors / det */
    float *n = C->nrm;
    n[0] = A * id, n[1] = B * id, n[2] = Cc * id;
    n[3] = -(b * i - c * h) * id, n[4] = (a * i - c * g) * id, n[5] = -(a * h - b * g) * id;
    n[6] = (b * f - c * e) * id, n[7] = -(a * f - c * d) * id, n[8] = (a * e - b * d) * id;
    C->mv_inv_ok = 1;
}

/* ---- contexts and their buffers ---- */

static void defaults(glctx *g)
{
    for (int i = 0; i < STACK_MV; i++) m_ident(&g->mv[i]);
    for (int i = 0; i < STACK_OTHER; i++) m_ident(&g->pr[i]), m_ident(&g->tx[i]);
    g->nmv = g->npr = g->ntx = 1;
    g->mode = GL_MODELVIEW;
    g->zn = 0, g->zf = 1;
    g->depth_write = 1;
    g->depth_func = GL_LESS;
    g->render_mode = GL_RENDER;
    g->draw_buffer = g->read_buffer = GL_BACK;
    for (int i = 0; i < 4; i++) g->px_scale[i] = 1;
    g->depth_scale = 1;
    for (int i = 0; i < 10; i++) g->pmap_n[i] = 1;
    for (int i = 0; i < 9; i++) {
        g->m1[i].order = 1, g->m1[i].u2 = 1;
        g->m2[i].uorder = g->m2[i].vorder = 1, g->m2[i].u2 = g->m2[i].v2 = 1;
    }
    g->grid1_n = g->grid2_un = g->grid2_vn = 1;
    g->grid1[1] = g->grid2[1] = g->grid2[3] = 1;
    g->stencil_func = GL_ALWAYS, g->stencil_mask = g->stencil_write = 0xff;
    g->stencil_fail = g->stencil_zfail = g->stencil_zpass = GL_KEEP;
    g->blend_src = g->blend_src_a = GL_ONE, g->blend_dst = g->blend_dst_a = GL_ZERO;
    g->blend_eq = g->blend_eq_a = 0x8006;  /* FUNC_ADD */
    g->light_color_ctl = 0x81F9, g->fog_src = 0x8452;  /* SINGLE_COLOR, FRAGMENT_DEPTH */
    g->cur_sec[3] = 1;
    g->cull_face = GL_BACK, g->front_face = GL_CCW, g->shade = GL_SMOOTH;
    g->alpha_func = GL_ALWAYS;
    g->fog_mode = GL_EXP, g->fog_density = 1, g->fog_start = 0, g->fog_end = 1;
    g->cm_face = GL_FRONT_AND_BACK, g->cm_mode = GL_AMBIENT_AND_DIFFUSE;
    g->poly_mode[0] = g->poly_mode[1] = GL_FILL;
    g->clear_depth = 1;
    for (int i = 0; i < 4; i++) g->color_mask[i] = 1;
    g->point_size = g->line_width = 1;
    g->sample_cov = 1;
    g->compress_hint = 0x1100;
    g->point_min = 0, g->point_max = 64, g->point_fade = 1, g->point_att[0] = 1;
    g->env_mode = GL_MODULATE;
    g->other.env_mode = GL_MODULATE;
    comb_defaults(&g->comb);
    comb_defaults(&g->other.comb);
    for (int c = 0; c < 4; c++) {
        g->gen.mode[c] = g->other.gen.mode[c] = 0x2400;         /* GL_EYE_LINEAR */
        if (c < 2) {
            g->gen.obj[c][c] = g->gen.eye[c][c] = 1;
            g->other.gen.obj[c][c] = g->other.gen.eye[c][c] = 1;
        }
    }
    g->other.ntx = 1, g->other.tex_ident = 1;
    for (int i = 0; i < STACK_OTHER; i++) m_ident(&g->other.tx[i]);
    g->cur_tex1[3] = 1;
    g->stipple_factor = 1, g->stipple_pattern = 0xffff;
    memset(g->poly_stipple, 0xff, sizeof g->poly_stipple);
    g->logic_op = 0x1503;                       /* GL_COPY */
    g->edge_flag = 1;
    g->cur_index = 1, g->index_mask = 0xffffffffu;
    g->light_ambient[0] = g->light_ambient[1] = g->light_ambient[2] = 0.2f, g->light_ambient[3] = 1;
    for (int i = 0; i < MAX_LIGHTS; i++) {
        light *l = &g->lights[i];
        l->ambient[3] = 1;
        if (i == 0) l->diffuse[0] = l->diffuse[1] = l->diffuse[2] = l->specular[0] = l->specular[1] = l->specular[2] = 1;
        l->diffuse[3] = l->specular[3] = 1;
        l->position[2] = 1;
        l->spot_dir[2] = -1;
        l->spot_cut = 180;
        l->att[0] = 1;
    }
    for (int f = 0; f < 2; f++) {
        material *m = &g->mat[f];
        m->ambient[0] = m->ambient[1] = m->ambient[2] = 0.2f, m->ambient[3] = 1;
        m->diffuse[0] = m->diffuse[1] = m->diffuse[2] = 0.8f, m->diffuse[3] = 1;
        m->specular[3] = m->emission[3] = 1;
    }
    g->cur_col[0] = g->cur_col[1] = g->cur_col[2] = g->cur_col[3] = 1;
    g->cur_nrm[2] = 1;
    g->cur_tex[3] = 1;
    tex_defaults(&g->tex0);
    tex_defaults(&g->tex0_1d);
    tex_defaults(&g->tex0_3d);
    tex_defaults(&g->tex0_cube);
    g->tex0_1d.one_d = 1;
    g->tex0.target = GL_TEXTURE_2D, g->tex0_1d.target = 0xDE0, g->tex0_3d.target = 0x806F, g->tex0_cube.target = 0x8513;
    g->unpack_align = g->pack_align = 4;
    g->zoom[0] = g->zoom[1] = 1;
}

/* ---- front and back buffers ----
 * Drawing always goes to C->color; glDrawBuffer(GL_FRONT) swaps the front
 * buffer into that place, GL_NONE a scratch buffer nobody sees. */
static void unswap_target(void)
{
    rq_flush();
    uint32_t *t;
    if (C->target == 1) t = C->color, C->color = C->front, C->front = t;
    if (C->target == 2) t = C->color, C->color = C->scratch, C->scratch = t;
    C->target = 0;
}

static uint32_t *back_buffer(void) { return C->target == 1 ? C->front : C->target == 2 ? C->scratch : C->color; }
static uint32_t *front_buffer(void) { return C->target == 1 ? C->color : C->front; }

static int is_front(GLenum b) { return b == GL_FRONT || b == 0x400 /* FRONT_LEFT */ || b == 0x406 /* LEFT */; }

/* the front buffer, made when first wanted: until then the window shows
 * what the last swap put there, which was the back buffer */
static void need_front(void)
{
    rq_flush();
    if (C->front || C->target == 1) return;
    C->front = malloc((size_t)C->w * C->h * 4);
    if (!C->front) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    memcpy(C->front, C->color, (size_t)C->w * C->h * 4);
}

static void apply_buffers(void)
{
    rq_flush();
    if (!C->color) return;
    unswap_target();
    if (is_front(C->read_buffer)) need_front();
    uint32_t *t;
    if (is_front(C->draw_buffer)) {
        need_front();
        if (C->front) t = C->color, C->color = C->front, C->front = t, C->target = 1;
    } else if (C->draw_buffer == 0 /* NONE */) {
        if (!C->scratch) C->scratch = calloc((size_t)C->w * C->h, 4);
        if (C->scratch) t = C->color, C->color = C->scratch, C->scratch = t, C->target = 2;
    }
}

static const uint32_t *read_buffer(void)
{
    if (!C->color) return NULL;
    if (is_front(C->read_buffer)) {
        need_front();
        return front_buffer() ? front_buffer() : C->color;
    }
    return back_buffer();
}

static int buffer_ok(GLenum b, int draw)
{
    switch (b) {
    case GL_FRONT: case GL_BACK: case 0x400: case 0x402: case 0x406: return 1;   /* FRONT_LEFT, BACK_LEFT, LEFT */
    case GL_FRONT_AND_BACK: case 0 /* NONE */: return draw;
    case 0x401: case 0x403: case 0x407: case 0x409: case 0x40A: case 0x40B: case 0x40C:
        return -1;                      /* RIGHT and AUX buffers: there are none */
    }
    return 0;
}


/* the window's client size; the buffers follow it */
static void fit(void)
{
    RECT r = { 0, 0, 0, 0 };
    extern WINAPI BOOL user32_GetClientRect(HANDLE, RECT *);
    if (!C->hwnd || !user32_GetClientRect(C->hwnd, &r)) r.right = C->w > 0 ? C->w : 1, r.bottom = C->h > 0 ? C->h : 1;
    int w = r.right > 0 ? r.right : 1, h = r.bottom > 0 ? r.bottom : 1;
    if (w == C->w && h == C->h && C->color) return;
    rq_flush();
    uint32_t *c = calloc((size_t)w * h, 4);
    uint32_t *d = malloc((size_t)w * h * sizeof *d);
    uint8_t *st = calloc((size_t)w * h, 1);
    if (!c || !d || !st) {
        free(c);
        free(d);
        free(st);
        err(GL_OUT_OF_MEMORY);
        return;
    }
    for (size_t i = 0; i < (size_t)w * h; i++) d[i] = DEPTH_MAX;
    int first = !C->color;
    unswap_target();
    free(C->front), free(C->scratch);
    C->front = C->scratch = NULL;
    free(C->color);
    free(C->depth);
    free(C->stencil);
    free(C->accum);                     /* its contents are undefined after a resize */
    C->accum = NULL;
    C->color = c, C->depth = d, C->stencil = st, C->w = w, C->h = h;
    apply_buffers();
    if (first) {
        /* as on Windows, the viewport and scissor start as the window */
        C->vx = C->vy = 0, C->vw = w, C->vh = h;
        C->scissor[0] = C->scissor[1] = 0, C->scissor[2] = w, C->scissor[3] = h;
    }
}

/* ---- textures ---- */

static void tex_slot_set(glctx *g, GLuint name, int i)
{
    if (name >= 65536) return;
    if (name >= (GLuint)g->ntex_slot) {
        int n = g->ntex_slot ? g->ntex_slot : 256;
        while ((GLuint)n <= name) n *= 2;
        int *s = realloc(g->tex_slot, (size_t)n * sizeof *s);
        if (!s) return;
        memset(s + g->ntex_slot, 0, (size_t)(n - g->ntex_slot) * sizeof *s);
        g->tex_slot = s, g->ntex_slot = n;
    }
    g->tex_slot[name] = i + 1;
}

static texture *tex_find(GLuint name, int make)
{
    glctx *g = C->share ? C->share : C;
    if (!name) return &C->tex0;
    /* GLQuake binds a texture thousands of times a frame: look the name up
     * directly, the table only a hint that the scan below fills */
    if (name < (GLuint)g->ntex_slot) {
        int k = g->tex_slot[name] - 1;
        if (k >= 0 && k < g->ntex && g->tex[k].used && g->tex[k].name == name) return &g->tex[k];
    }
    for (int i = 0; i < g->ntex; i++)
        if (g->tex[i].used && g->tex[i].name == name) {
            tex_slot_set(g, name, i);
            return &g->tex[i];
        }
    if (!make) return NULL;
    int k = -1;
    for (int i = 0; i < g->ntex; i++)
        if (!g->tex[i].used) k = i;
    if (k < 0) {
        rq_flush();                     /* the queue points into the old array */
        texture *t = realloc(g->tex, (size_t)(g->ntex + 16) * sizeof *t);
        if (!t) return NULL;
        memset(t + g->ntex, 0, 16 * sizeof *t);
        g->tex = t;
        k = g->ntex;
        g->ntex += 16;
    }
    texture *t = &g->tex[k];
    memset(t, 0, sizeof *t);
    t->used = 1;
    t->name = name;
    tex_defaults(t);
    tex_slot_set(g, name, k);
    return t;
}

static texture *bound_tex(void)
{
    texture *t = tex_find(C->bound, 0);
    return t ? t : &C->tex0;
}

/* a 1D texture is a row of texels: a 2D texture one texel high, bound
 * apart from the 2D one */
static texture *bound_tex1d(GLuint name)
{
    if (!name) return &C->tex0_1d;
    texture *t = tex_find(name, 0);
    return t ? t : &C->tex0_1d;
}

static int is_3d(const texture *t) { return t->target == 0x806F; }
static int is_cube(const texture *t) { return t->target == 0x8513; }

/* the texture bound to a target under this name: the target's default
 * texture for 0 or a name that is gone */
static texture *bound_of(GLenum target, GLuint name)
{
    texture *def = target == 0xDE0 ? &C->tex0_1d : target == 0x806F ? &C->tex0_3d : target == 0x8513 ? &C->tex0_cube
                                                                                                      : &C->tex0;
    if (!name) return def;
    texture *t = tex_find(name, 0);
    return t && (t->target == target || (!t->target && target == GL_TEXTURE_2D)) ? t : def;
}

/* the texture a call with this target works on, NULL for a bad target */
static texture *target_tex(GLenum target)
{
    if (target == GL_TEXTURE_2D) return bound_tex();
    if (target == 0xDE0) return bound_tex1d(C->bound1d);
    if (target == 0x806F) return bound_of(0x806F, C->bound3d);
    if (target == 0x8513) return bound_of(0x8513, C->boundcube);   /* GL_TEXTURE_CUBE_MAP */
    return NULL;
}

/* a texture's levels: face f's (0 .. 5) of a cube map, the texture's own
 * of the others. A cube map with no face given has none. */
static level *tex_levels(const texture *t, int f)
{
    static level none[MAX_LEVELS];
    if (!is_cube(t)) return (level *)t->lv;
    return t->faces ? t->faces + f * MAX_LEVELS : none;
}

/* the levels an image call (glTexImage2D and the like) on this target
 * works on, and their texture in *tp: a cube map face's for the six face
 * targets, made on first use. NULL for another target, with no error. */
static level *image_levels(GLenum target, texture **tp)
{
    if (target >= 0x8515 && target <= 0x851A) {     /* TEXTURE_CUBE_MAP_POSITIVE_X .. NEGATIVE_Z */
        texture *t = bound_of(0x8513, C->boundcube);
        if (!t->faces && !(t->faces = calloc(6 * MAX_LEVELS, sizeof *t->faces))) {
            err(GL_OUT_OF_MEMORY);
            return NULL;
        }
        *tp = t;
        return t->faces + (target - 0x8515) * MAX_LEVELS;
    }
    if (target != GL_TEXTURE_2D && target != 0xDE0 && target != 0x806F) return NULL;
    *tp = target_tex(target);
    return (*tp)->lv;
}

static void tex_free(texture *t)
{
    rq_flush();
    for (int l = 0; l < MAX_LEVELS; l++) lv_free(&t->lv[l]);
    if (t->faces) {
        for (int i = 0; i < 6 * MAX_LEVELS; i++) lv_free(&t->faces[i]);
        free(t->faces);
        t->faces = NULL;
    }
}

static int mipmapped(GLenum f) { return f >= GL_NEAREST_MIPMAP_NEAREST && f <= GL_LINEAR_MIPMAP_LINEAR; }

/* a texture is complete when it has its base level and, if its filter
 * wants mipmaps, every level down to 1x1 (1x1x1); a cube map when each
 * face is, square and the same size */
static int levels_ready(const texture *t, const level *lv)
{
    if (t->base < 0 || t->base >= MAX_LEVELS || t->max_level < t->base || !lv[t->base].px) return 0;
    if (!mipmapped(t->min)) return 1;
    int w = lv[t->base].w, h = lv[t->base].h, d = lv[t->base].d, n = t->base + 1;
    while ((w > 1 || h > 1 || d > 1) && n <= t->max_level) {
        w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1, d = d > 1 ? d / 2 : d;
        if (n >= MAX_LEVELS || !lv[n].px || lv[n].w != w || lv[n].h != h || lv[n].d != d) return 0;
        n++;
    }
    return 1;
}

static int tex_ready(const texture *t)
{
    if (!is_cube(t)) return levels_ready(t, t->lv);
    if (!t->faces) return 0;
    for (int f = 0; f < 6; f++) {
        const level *b = &t->faces[f * MAX_LEVELS + (t->base >= 0 && t->base < MAX_LEVELS ? t->base : 0)];
        if (!levels_ready(t, t->faces + f * MAX_LEVELS) || b->w != b->h || b->w != t->faces[t->base].w) return 0;
    }
    return 1;
}

/* the size of a texture's base level, as the rasterizer scales texture
 * coordinate slopes by: a cube map's face size on each axis, as its
 * coordinates are a direction */
static void tex_dims(const texture *t, float *w, float *h, float *d)
{
    const level *b = &tex_levels(t, 0)[t->base];
    *w = (float)b->w, *h = (float)b->h;
    *d = is_3d(t) ? (float)b->d : is_cube(t) ? (float)b->w : 0;
}

/* r is needed per pixel: a 3D texture's or a cube map's third coordinate,
 * a depth texture's reference value */
static int tex_uses_r(const texture *t)
{
    return t && (is_3d(t) || is_cube(t) || tex_levels(t, 0)[t->base].depth);
}

/* the texture's levels and filtering are the plain ones, which the fast
 * path assumes: from level 0 down, no bias or clamp of the LOD, wrapping
 * by repeating or clamping to the edge */
static int plain_sampling(const texture *t)
{
    return !is_3d(t) && !is_cube(t) && !t->lv[0].depth && t->base == 0 && t->max_level >= MAX_LEVELS && t->min_lod <= -1000 && t->max_lod >= 1000 &&
           t->lod_bias == 0 && (t->wrap_s == GL_REPEAT || t->wrap_s == GL_CLAMP || t->wrap_s == 0x812F) &&
           (t->one_d || t->wrap_t == GL_REPEAT || t->wrap_t == GL_CLAMP || t->wrap_t == 0x812F);
}

/* ---- texture units ---- */

#define SWAP_FIELD(a, b) do { __typeof__(a) tmp_ = (a); (a) = (b); (b) = tmp_; } while (0)

/* the active unit's state for the other unit's */
static void swap_units(void)
{
    texunit *o = &C->other;
    SWAP_FIELD(C->gen, o->gen);
    SWAP_FIELD(C->tex2d, o->tex2d);
    SWAP_FIELD(C->tex1d, o->tex1d);
    SWAP_FIELD(C->bound1d, o->bound1d);
    SWAP_FIELD(C->tex3d, o->tex3d);
    SWAP_FIELD(C->texcube, o->texcube);
    SWAP_FIELD(C->bound3d, o->bound3d);
    SWAP_FIELD(C->boundcube, o->boundcube);
    SWAP_FIELD(C->tex_ident, o->tex_ident);
    SWAP_FIELD(C->ntx, o->ntx);
    SWAP_FIELD(C->bound, o->bound);
    SWAP_FIELD(C->env_mode, o->env_mode);
    for (int i = 0; i < 4; i++) SWAP_FIELD(C->env_color[i], o->env_color[i]);
    SWAP_FIELD(C->env_lod_bias, o->env_lod_bias);
    SWAP_FIELD(C->comb, o->comb);
    for (int i = 0; i < STACK_OTHER; i++) SWAP_FIELD(C->tx[i], o->tx[i]);
}

static void swap_arrays(void) { SWAP_FIELD(C->ta, C->ta_other); }

/* before drawing: unit 0 in the fields, unit 1 in other (and the same for
 * the arrays). What was swapped is returned, for units_out. */
static int units_in(void)
{
    int did = 0;
    if (C->active_unit == 1 && !(C->swapped & 1)) swap_units(), C->swapped |= 1, did |= 1;
    if (C->client_unit == 1 && !(C->swapped & 2)) swap_arrays(), C->swapped |= 2, did |= 2;
    return did;
}

static void units_out(int did)
{
    if (did & 1) swap_units(), C->swapped &= ~1;
    if (did & 2) swap_arrays(), C->swapped &= ~2;
}

/* the texture a unit's enables pick, if it is complete: a cube map
 * before 3D, 3D before 2D, 2D before 1D */
static const texture *enabled_tex(int cube, int t3, int t2, int t1, GLuint bc, GLuint b3, GLuint b2, GLuint b1)
{
    texture *t;
    if (cube) t = bound_of(0x8513, bc);
    else if (t3) t = bound_of(0x806F, b3);
    else if (t2) t = bound_of(GL_TEXTURE_2D, b2);
    else if (t1) t = bound_tex1d(b1);
    else return NULL;
    return tex_ready(t) ? t : NULL;
}

/* unit 1's texture, if it is on and complete; with units_in done */
static const texture *unit1_texture(void)
{
    const texunit *o = &C->other;
    return enabled_tex(o->texcube, o->tex3d, o->tex2d, o->tex1d, o->boundcube, o->bound3d, o->bound, o->bound1d);
}

/* a unit's name (ARB or SGIS) as 0 or 1, or -1 */
static int unit_of(GLenum u)
{
    if (u == 0x84C0 || u == 0x835E) return 0;  /* GL_TEXTURE0_ARB, GL_TEXTURE0_SGIS */
    if (u == 0x84C1 || u == 0x835F) return 1;
    return -1;
}

/* the levels below level 0, each the box-filtered half of the one above
 * (2x2 texels, 2x2x2 for 3D; depths averaged as depths) */
static void make_mipmaps_lv(level *lv)
{
    for (int l = 1; l < MAX_LEVELS; l++) {
        level *a = &lv[l - 1];
        int ad = a->d > 1 ? a->d : 1;
        if (a->w <= 1 && a->h <= 1 && ad <= 1) break;
        int w = a->w > 1 ? a->w / 2 : 1, h = a->h > 1 ? a->h / 2 : 1, d = ad > 1 ? ad / 2 : 1;
        uint32_t *p = malloc((size_t)w * h * d * 4);
        if (!p) return;
        int nz = a->d > 0 ? 2 : 1;
        for (int z = 0; z < d; z++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    int x0 = a->w > 1 ? 2 * x : 0, y0 = a->h > 1 ? 2 * y : 0, z0 = ad > 1 ? 2 * z : 0;
                    int xs[2] = { x0, a->w > 1 ? x0 + 1 : x0 }, ys[2] = { y0, a->h > 1 ? y0 + 1 : y0 };
                    int zs[2] = { z0, ad > 1 ? z0 + 1 : z0 };
                    uint32_t q[8];
                    int n = 0;
                    for (int k = 0; k < nz; k++)
                        for (int j = 0; j < 2; j++)
                            for (int i = 0; i < 2; i++) q[n++] = a->px[((size_t)zs[k] * a->h + ys[j]) * a->w + xs[i]];
                    uint32_t out = 0;
                    if (a->depth) {
                        uint64_t s = 0;
                        for (int k = 0; k < n; k++) s += q[k] & DEPTH_MAX;
                        out = (uint32_t)((s + (uint64_t)n / 2) / (uint64_t)n);
                    } else {
                        for (int sh = 0; sh < 32; sh += 8) {
                            unsigned s = 0;
                            for (int k = 0; k < n; k++) s += q[k] >> sh & 255;
                            out |= (uint32_t)((s + (unsigned)n / 2) / (unsigned)n) << sh;
                        }
                    }
                    p[((size_t)z * h + y) * w + x] = out;
                }
        int depth = a->depth;
        GLenum ifmt = a->ifmt;
        int three = a->d > 0;
        lv_free(&lv[l]);
        lv[l] = (level){ .w = w, .h = h, .d = three ? d : 0, .px = p, .depth = depth, .ifmt = ifmt };
    }
}

static void make_mipmaps(texture *t) { make_mipmaps_lv(t->lv); }

/* a texel index wrapped into 0 .. n - 1; -1 for the border colour */
static int wrap(int i, int n, GLenum mode)
{
    switch (mode) {
    case GL_REPEAT:
        i %= n;
        return i < 0 ? i + n : i;
    case 0x8370: {                              /* MIRRORED_REPEAT (1.4) */
        int p = 2 * n;
        i %= p;
        if (i < 0) i += p;
        return i < n ? i : p - 1 - i;
    }
    case 0x812D:                                /* CLAMP_TO_BORDER (1.3) */
        return i < 0 || i >= n ? -1 : i;
    }
    /* CLAMP and CLAMP_TO_EDGE: the edge texel. (GL_CLAMP proper would
     * mix in the border colour at the edge; drivers of the time, and the
     * games written for them, took it to mean the edge.) */
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static uint32_t texel(const level *l, const texture *t, int x, int y)
{
    int wx = wrap(x, l->w, t->wrap_s), wy = t->one_d ? 0 : wrap(y, l->h, t->wrap_t);
    if (wx < 0 || wy < 0) return t->border_px;
    return l->px[wy * l->w + wx];
}

static void unpack4(uint32_t p, float o[4])
{
    o[0] = (p >> 16 & 255) * (1 / 255.0f);
    o[1] = (p >> 8 & 255) * (1 / 255.0f);
    o[2] = (p & 255) * (1 / 255.0f);
    o[3] = (p >> 24) * (1 / 255.0f);
}

static void sample_level(const texture *t, const level *l, float s, float tt, int linear, float o[4])
{
    float u = s * l->w, v = tt * l->h;
    if (!linear) {
        unpack4(texel(l, t, (int)floorf(u), (int)floorf(v)), o);
        return;
    }
    u -= 0.5f, v -= 0.5f;
    float fu = floorf(u), fv = floorf(v);
    int x = (int)fu, y = (int)fv;
    float a = u - fu, b = v - fv;
    float c00[4], c10[4], c01[4], c11[4];
    unpack4(texel(l, t, x, y), c00);
    unpack4(texel(l, t, x + 1, y), c10);
    unpack4(texel(l, t, x, y + 1), c01);
    unpack4(texel(l, t, x + 1, y + 1), c11);
    for (int i = 0; i < 4; i++)
        o[i] = (c00[i] * (1 - a) + c10[i] * a) * (1 - b) + (c01[i] * (1 - a) + c11[i] * a) * b;
}

static int compare(GLenum f, float a, float b);

/* one texel of a 3D or depth texture as a colour: a depth compared with
 * the reference value r (ARB_shadow) or as it is, spread over the
 * channels as DEPTH_TEXTURE_MODE says */
static void texel4(const texture *t, const level *l, int x, int y, int z, float r, float o[4])
{
    int wx = wrap(x, l->w, t->wrap_s), wy = t->one_d ? 0 : wrap(y, l->h, t->wrap_t);
    int wz = l->d > 0 ? wrap(z, l->d, t->wrap_r) : 0;
    float d;
    if (wx < 0 || wy < 0 || wz < 0) {
        if (!l->depth) {
            unpack4(t->border_px, o);
            return;
        }
        d = t->border[0];
    } else {
        uint32_t p = l->px[((size_t)wz * l->h + wy) * l->w + wx];
        if (!l->depth) {
            unpack4(p, o);
            return;
        }
        d = (float)p * (1.0f / (float)DEPTH_MAX);
    }
    float v = t->cmp_mode == 0x884E ? (compare(t->cmp_func, r, d) ? 1.0f : 0.0f) : d;   /* COMPARE_R_TO_TEXTURE */
    switch (t->depth_mode) {
    case 0x8049: o[0] = o[1] = o[2] = o[3] = v; break;          /* INTENSITY */
    case 0x1906: o[0] = o[1] = o[2] = 1, o[3] = v; break;       /* ALPHA, white as alpha textures are */
    default: o[0] = o[1] = o[2] = v, o[3] = 1; break;           /* LUMINANCE */
    }
}

/* a level of a 3D or depth texture: nearest, or linear in each direction
 * (with a depth comparison, the share of the four texels that pass) */
static void sample_level_x(const texture *t, const level *l, float s, float tt, float rr, float cr, int linear, float o[4])
{
    int three = l->d > 0;
    float u = s * l->w, v = tt * l->h, w = three ? rr * l->d : 0;
    if (!linear) {
        texel4(t, l, (int)floorf(u), (int)floorf(v), (int)floorf(w), cr, o);
        return;
    }
    u -= 0.5f, v -= 0.5f;
    if (three) w -= 0.5f;
    float fu = floorf(u), fv = floorf(v), fw = floorf(w);
    int x = (int)fu, y = (int)fv, z = (int)fw;
    float a = u - fu, b = v - fv, c = three ? w - fw : 0;
    for (int i = 0; i < 4; i++) o[i] = 0;
    for (int k = 0; k < (three ? 2 : 1); k++) {
        float wk = three ? (k ? c : 1 - c) : 1;
        for (int j = 0; j < 2; j++)
            for (int i = 0; i < 2; i++) {
                float wt = wk * (j ? b : 1 - b) * (i ? a : 1 - a), q[4];
                texel4(t, l, x + i, y + j, z + k, cr, q);
                for (int n = 0; n < 4; n++) o[n] += q[n] * wt;
            }
    }
}

static void sample_lv(const texture *t, const level *all, float s, float tt, float rr, float cr, float rho, float bias,
                      float o[4]);

static void sample_one(const texture *t, const level *l, float s, float tt, float rr, float cr, int lin, float o[4])
{
    if (l->d > 0 || l->depth) sample_level_x(t, l, s, tt, rr, cr, lin, o);
    else sample_level(t, l, s, tt, lin, o);
}

/* u: s, t, r and rho, the texels of the base level per pixel along the
 * longer screen axis; bias: the texture unit's LOD bias. A cube map's
 * s, t, r is a direction: its longest axis picks the face, and the face
 * is sampled as a 2D texture. */
static void sample(const texture *t, const float *u, float bias, float o[4])
{
    float s = u[0], tt = u[1], rr = u[2], rho = u[3];
    float cr = rr < 0 ? 0 : rr > 1 ? 1 : rr;    /* a depth comparison's reference value, clamped */
    const level *all = t->lv;
    if (is_cube(t)) {
        float ax = fabsf(s), ay = fabsf(tt), az = fabsf(rr), sc, tc, ma;
        int f;
        if (ax >= ay && ax >= az) ma = ax, f = s >= 0 ? 0 : 1, sc = s >= 0 ? -rr : rr, tc = -tt;
        else if (ay >= az) ma = ay, f = tt >= 0 ? 2 : 3, sc = s, tc = tt >= 0 ? rr : -rr;
        else ma = az, f = rr >= 0 ? 4 : 5, sc = rr >= 0 ? s : -s, tc = -tt;
        if (ma == 0) ma = 1;
        s = (sc / ma + 1) * 0.5f, tt = (tc / ma + 1) * 0.5f, rr = 0;
        rho /= 2 * ma;                  /* the direction's slope, scaled to the face */
        all = tex_levels(t, f);
    }
    sample_lv(t, all, s, tt, rr, cr, rho, bias, o);
}

static void sample_lv(const texture *t, const level *all, float s, float tt, float rr, float cr, float rho, float bias,
                      float o[4])
{
    int base = t->base;
    float lod = (rho > 0 ? log2f(rho) : -1000.0f) + t->lod_bias + bias;
    if (lod < t->min_lod) lod = t->min_lod;
    if (lod > t->max_lod) lod = t->max_lod;
    if (lod <= 0 || !mipmapped(t->min)) {
        GLenum f = lod <= 0 ? t->mag : t->min;
        sample_one(t, &all[base], s, tt, rr, cr, f == GL_LINEAR || f == GL_LINEAR_MIPMAP_NEAREST || f == GL_LINEAR_MIPMAP_LINEAR, o);
        return;
    }
    int top = 0;
    while (base + top + 1 < MAX_LEVELS && base + top + 1 <= t->max_level && all[base + top + 1].px) top++;
    const level *lv = &all[base];       /* the levels below are counted from base */
    int lin = t->min == GL_LINEAR_MIPMAP_NEAREST || t->min == GL_LINEAR_MIPMAP_LINEAR;
    if (t->min == GL_NEAREST_MIPMAP_NEAREST || t->min == GL_LINEAR_MIPMAP_NEAREST) {
        int l = (int)(lod + 0.5f);
        if (l > top) l = top;
        sample_one(t, &lv[l], s, tt, rr, cr, lin, o);
        return;
    }
    int l0 = (int)lod;
    if (l0 >= top) {
        sample_one(t, &lv[top], s, tt, rr, cr, lin, o);
        return;
    }
    float f = lod - l0, a[4], b[4];
    sample_one(t, &lv[l0], s, tt, rr, cr, lin, a);
    sample_one(t, &lv[l0 + 1], s, tt, rr, cr, lin, b);
    for (int i = 0; i < 4; i++) o[i] = a[i] + (b[i] - a[i]) * f;
}

/* ---- vertices: transform, light, fog ---- */

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* out: the primary colour, then the secondary: the specular part when
 * LIGHT_MODEL_COLOR_CONTROL keeps it apart, else 0 */
static void lit(const float eye[4], const float nrm_in[3], const float col[4], float out[8])
{
    int sep = C->light_color_ctl == 0x81FA;     /* SEPARATE_SPECULAR_COLOR */
    float sr = 0, sg = 0, sb = 0;
    float n[3];
    normal_matrix();
    const float *N = C->nrm;
    n[0] = N[0] * nrm_in[0] + N[1] * nrm_in[1] + N[2] * nrm_in[2];
    n[1] = N[3] * nrm_in[0] + N[4] * nrm_in[1] + N[5] * nrm_in[2];
    n[2] = N[6] * nrm_in[0] + N[7] * nrm_in[1] + N[8] * nrm_in[2];
    if (C->normalize || C->rescale_normal) {   /* rescaling: unit normals, as normalizing gives */
        float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
    }
    material m = C->mat[0];
    if (C->color_material) {
        switch (C->cm_mode) {
        case GL_AMBIENT: memcpy(m.ambient, col, 16); break;
        case GL_DIFFUSE: memcpy(m.diffuse, col, 16); break;
        case GL_SPECULAR: memcpy(m.specular, col, 16); break;
        case GL_EMISSION: memcpy(m.emission, col, 16); break;
        default: memcpy(m.ambient, col, 16), memcpy(m.diffuse, col, 16); break;
        }
    }
    float e = eye[3] != 0 ? 1.0f / eye[3] : 1;
    float p[3] = { eye[0] * e, eye[1] * e, eye[2] * e };
    float r = m.emission[0] + m.ambient[0] * C->light_ambient[0];
    float g = m.emission[1] + m.ambient[1] * C->light_ambient[1];
    float b = m.emission[2] + m.ambient[2] * C->light_ambient[2];
    for (int i = 0; i < MAX_LIGHTS; i++) {
        const light *L = &C->lights[i];
        if (!L->on) continue;
        float d[3], att = 1, spot = 1;
        if (L->position[3] != 0) {
            d[0] = L->position[0] / L->position[3] - p[0];
            d[1] = L->position[1] / L->position[3] - p[1];
            d[2] = L->position[2] / L->position[3] - p[2];
            float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (dist > 0) d[0] /= dist, d[1] /= dist, d[2] /= dist;
            float k = L->att[0] + L->att[1] * dist + L->att[2] * dist * dist;
            att = k > 0 ? 1.0f / k : 1;
            if (L->spot_cut != 180) {
                float sd[3] = { L->spot_dir[0], L->spot_dir[1], L->spot_dir[2] };
                float sl = sqrtf(sd[0] * sd[0] + sd[1] * sd[1] + sd[2] * sd[2]);
                if (sl > 0) sd[0] /= sl, sd[1] /= sl, sd[2] /= sl;
                float c = -(d[0] * sd[0] + d[1] * sd[1] + d[2] * sd[2]);
                spot = c < cosf(L->spot_cut * 3.14159265f / 180) ? 0 : powf(c > 0 ? c : 0, L->spot_exp);
            }
        } else {
            float l = sqrtf(L->position[0] * L->position[0] + L->position[1] * L->position[1] + L->position[2] * L->position[2]);
            d[0] = L->position[0], d[1] = L->position[1], d[2] = L->position[2];
            if (l > 0) d[0] /= l, d[1] /= l, d[2] /= l;
        }
        float k = att * spot;
        float nd = n[0] * d[0] + n[1] * d[1] + n[2] * d[2];
        r += k * m.ambient[0] * L->ambient[0];
        g += k * m.ambient[1] * L->ambient[1];
        b += k * m.ambient[2] * L->ambient[2];
        if (nd > 0) {
            r += k * nd * m.diffuse[0] * L->diffuse[0];
            g += k * nd * m.diffuse[1] * L->diffuse[1];
            b += k * nd * m.diffuse[2] * L->diffuse[2];
            /* the half vector, to a viewer far away along +z unless local */
            float h[3] = { d[0], d[1], d[2] + 1 };
            if (C->local_viewer) {
                float pl = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                if (pl > 0) h[0] = d[0] - p[0] / pl, h[1] = d[1] - p[1] / pl, h[2] = d[2] - p[2] / pl;
            }
            float hl = sqrtf(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
            float nh = hl > 0 ? (n[0] * h[0] + n[1] * h[1] + n[2] * h[2]) / hl : 0;
            if (nh > 0 && (m.specular[0] > 0 || m.specular[1] > 0 || m.specular[2] > 0)) {
                float sp = k * powf(nh, m.shininess);
                float *R = sep ? &sr : &r, *G = sep ? &sg : &g, *B = sep ? &sb : &b;
                *R += sp * m.specular[0] * L->specular[0];
                *G += sp * m.specular[1] * L->specular[1];
                *B += sp * m.specular[2] * L->specular[2];
            }
        }
    }
    out[0] = clamp01(r), out[1] = clamp01(g), out[2] = clamp01(b), out[3] = clamp01(m.diffuse[3]);
    out[4] = clamp01(sr), out[5] = clamp01(sg), out[6] = clamp01(sb), out[7] = 0;
}

/* whether fragments get the secondary colour added */
static int color_sum(void) { return C->lighting ? C->light_color_ctl == 0x81FA : C->color_sum_on; }

static float fog_factor(float z)
{
    z = fabsf(z);
    switch (C->fog_mode) {
    case GL_LINEAR: return C->fog_end != C->fog_start ? clamp01((C->fog_end - z) / (C->fog_end - C->fog_start)) : 1;
    case GL_EXP2: return clamp01(expf(-(C->fog_density * z) * (C->fog_density * z)));
    default: return clamp01(expf(-C->fog_density * z));
    }
}

/* the generated texture coordinates, into out, for those of s, t, r, q
 * that are on; the others as given */
static const float *gen_coords(const texgen *g, const float obj[4], const float eye[4], const float ne[3],
                               const float tc[4], float out[4])
{
    float sphere[2] = { 0, 0 }, refl[3] = { 0, 0, 0 }, nm[3] = { ne[0], ne[1], ne[2] };
    int want_refl = 0;
    for (int c = 0; c < 3; c++) want_refl |= g->on[c] && g->mode[c] == 0x8512;
    if (want_refl) {
        /* REFLECTION_MAP (1.3): the view reflected about the unit normal */
        float u[3] = { eye[0], eye[1], eye[2] };
        float l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (l > 0) u[0] /= l, u[1] /= l, u[2] /= l;
        float n[3] = { ne[0], ne[1], ne[2] };
        float nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (nl > 0) n[0] /= nl, n[1] /= nl, n[2] /= nl;
        float d = 2 * (n[0] * u[0] + n[1] * u[1] + n[2] * u[2]);
        for (int i = 0; i < 3; i++) refl[i] = u[i] - d * n[i];
    }
    if (C->normalize || C->rescale_normal) {   /* NORMAL_MAP: the eye normal, as lighting would see it */
        float nl = sqrtf(nm[0] * nm[0] + nm[1] * nm[1] + nm[2] * nm[2]);
        if (nl > 0) nm[0] /= nl, nm[1] /= nl, nm[2] /= nl;
    }
    if (g->mode[0] == 0x2402 || g->mode[1] == 0x2402) {
        /* the reflection of the view about the normal, folded onto a sphere */
        float u[3] = { eye[0], eye[1], eye[2] };
        float l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (l > 0) u[0] /= l, u[1] /= l, u[2] /= l;
        float n[3] = { ne[0], ne[1], ne[2] };
        float nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (nl > 0) n[0] /= nl, n[1] /= nl, n[2] /= nl;
        float d = 2 * (n[0] * u[0] + n[1] * u[1] + n[2] * u[2]);
        float r[3] = { u[0] - d * n[0], u[1] - d * n[1], u[2] - d * n[2] };
        float m = 2 * sqrtf(r[0] * r[0] + r[1] * r[1] + (r[2] + 1) * (r[2] + 1));
        if (m > 0) sphere[0] = r[0] / m + 0.5f, sphere[1] = r[1] / m + 0.5f;
    }
    for (int c = 0; c < 4; c++) {
        if (!g->on[c]) {
            out[c] = tc[c];
            continue;
        }
        switch (g->mode[c]) {
        case 0x2401: {                          /* OBJECT_LINEAR */
            const float *p = g->obj[c];
            out[c] = p[0] * obj[0] + p[1] * obj[1] + p[2] * obj[2] + p[3] * obj[3];
            break;
        }
        case 0x2402: out[c] = c < 2 ? sphere[c] : tc[c]; break;    /* SPHERE_MAP: s and t only */
        case 0x8511: out[c] = c < 3 ? nm[c] : tc[c]; break;        /* NORMAL_MAP: s, t and r */
        case 0x8512: out[c] = c < 3 ? refl[c] : tc[c]; break;      /* REFLECTION_MAP */
        default: {                              /* EYE_LINEAR */
            const float *p = g->eye[c];
            out[c] = p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2] + p[3] * eye[3];
            break;
        }
        }
    }
    return out;
}

/* a vertex as given: transformed and lit, into the vertex buffer */
static void emit(const float obj[4], const float col[4], const float nrm[3], const float tc[4], const float tc1[4])
{
    if (C->nvb == C->capvb) {
        int cap = C->capvb ? C->capvb * 2 : 256;
        vtx *v = realloc(C->vb, (size_t)cap * sizeof *v);
        if (!v) {
            err(GL_OUT_OF_MEMORY);
            return;
        }
        C->vb = v, C->capvb = cap;
    }
    vtx *v = &C->vb[C->nvb++];
    v->edge = C->edge_flag;
    float eye[4];
    if (C->lighting) {
        m_apply(&C->mv[C->nmv - 1], obj, eye);
        m_apply(&C->pr[C->npr - 1], eye, v->c);
        lit(eye, nrm, col, v->col);
    } else {
        /* one matrix, and of the eye position only what fog needs */
        m_apply(&C->mvp, obj, v->c);
        for (int i = 0; i < 4; i++) v->col[i] = clamp01(col[i]);
        for (int i = 0; i < 3; i++) v->col[4 + i] = clamp01(C->cur_sec[i]);
        v->col[7] = 0;
        if (C->fog) {
            const float *m = C->mv[C->nmv - 1].m;
            eye[2] = m[2] * obj[0] + m[6] * obj[1] + m[10] * obj[2] + m[14] * obj[3];
            eye[3] = m[3] * obj[0] + m[7] * obj[1] + m[11] * obj[2] + m[15] * obj[3];
        }
    }
    float t[4], g0[4], g1[4];
    if (C->gen_any | C->gen1_any) {
        /* what texture coordinate generation needs: the eye position and normal */
        float ne[3] = { 0, 0, 0 };
        if (!C->lighting) m_apply(&C->mv[C->nmv - 1], obj, eye);
        normal_matrix();
        const float *N = C->nrm;
        for (int i = 0; i < 3; i++) ne[i] = N[i * 3] * nrm[0] + N[i * 3 + 1] * nrm[1] + N[i * 3 + 2] * nrm[2];
        if (C->gen_any) tc = gen_coords(&C->gen, obj, eye, ne, tc, g0);
        if (C->gen1_any) tc1 = gen_coords(&C->other.gen, obj, eye, ne, tc1, g1);
    }
    if (C->tex_ident)
        memcpy(t, tc, sizeof t);
    else
        m_apply(&C->tx[C->ntx - 1], tc, t);
    /* divided by q at each pixel; q = 0 is taken as no division at all */
    v->s = t[0], v->t = t[1], v->r = t[2], v->q = t[3] != 0 ? t[3] : 1;
    if (C->t1) {
        if (C->tex1_ident)
            memcpy(t, tc1, sizeof t);
        else
            m_apply(&C->other.tx[C->other.ntx - 1], tc1, t);
        v->s1 = t[0], v->t1 = t[1], v->r1 = t[2], v->q1 = t[3] != 0 ? t[3] : 1;
    } else {
        v->s1 = v->t1 = v->r1 = 0, v->q1 = 1;
    }
    v->psize = 0;
    if (C->point_att[0] != 1 || C->point_att[1] != 0 || C->point_att[2] != 0) {
        /* the size falls off with the distance to the eye */
        float e[4];
        m_apply(&C->mv[C->nmv - 1], obj, e);
        float d = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        float k = C->point_att[0] + C->point_att[1] * d + C->point_att[2] * d * d;
        float sz = k > 0 ? C->point_size * sqrtf(1 / k) : C->point_max;
        if (sz < C->point_min) sz = C->point_min;
        if (sz > C->point_max) sz = C->point_max;
        v->psize = sz > 0 ? sz : 1e-3f;
    }
    v->fog = !C->fog ? 1 : C->fog_src == 0x8451 ? fog_factor(C->cur_fogc)   /* FOG_COORDINATE */
             : fog_factor(eye[3] != 0 && eye[3] != 1 ? eye[2] / eye[3] : eye[2]);
}

static int invert4(const double *m, double *inv);
static void x_clip_plane(GLenum which, const float *eq);
static void x_tex_gen(GLenum coord, GLenum pname, const float *v);
WINAPI void opengl32_glLineStipple(GLint factor, GLushort pattern);
static void x_polygon_stipple(const uint8_t *rows);
WINAPI void opengl32_glLogicOp(GLenum op);
WINAPI void opengl32_glClearAccum(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
WINAPI void opengl32_glAccum(GLenum op, GLfloat v);
WINAPI void opengl32_glInitNames(void);
WINAPI void opengl32_glLoadName(GLuint n);
WINAPI void opengl32_glPushName(GLuint n);
WINAPI void opengl32_glPopName(void);
WINAPI void opengl32_glPassThrough(GLfloat t);
WINAPI void opengl32_glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type);
static void draw_pixels_bgra(int w, int h, const uint32_t *p, int transfer);
static void draw_values(int w, int h, GLenum format, const float *v);
static void pixel_transfer(GLenum p, float v);
static void x_draw_buffer(GLenum b);
static void x_read_buffer(GLenum b);
static void present(glctx *g, HANDLE dc, const uint32_t *px);
static void pixel_map(GLenum map, int n, const float *v);
WINAPI void opengl32_glPixelZoom(GLfloat x, GLfloat y);
static void map1_set(GLenum target, float u1, float u2, int order, const float *pts);
static void map2_set(GLenum target, float u1, float u2, int uorder, float v1, float v2, int vorder, const float *pts);
static void map_grid1(int n, float u1, float u2);
static void map_grid2(int un, float u1, float u2, int vn, float v1, float v2);
static void eval_coord1(float u);
static void eval_coord2(float u, float v);
static void eval_point1(int i);
static void eval_point2(int i, int j);
static void eval_mesh1(GLenum mode, int i1, int i2);
static void eval_mesh2(GLenum mode, int i1, int i2, int j1, int j2);
static void x_edge_flag(int f);
static void x_index(float c);

/* the enabled user clip planes, carried from eye into clip space:
 * plane . eye = (plane . P^-1) . clip */
static void clip_planes(void)
{
    C->nuplane = 0;
    int any = 0;
    for (int k = 0; k < 6; k++) any |= C->clip_on[k];
    if (!any) return;
    double pm[16], pi[16];
    for (int i = 0; i < 16; i++) pm[i] = C->pr[C->npr - 1].m[i];
    if (!invert4(pm, pi)) return;
    for (int k = 0; k < 6; k++) {
        if (!C->clip_on[k]) continue;
        float *u = C->uplane[C->nuplane++];
        for (int c = 0; c < 4; c++) {
            double d = 0;
            for (int r = 0; r < 4; r++) d += C->clip_eye[k][r] * pi[c * 4 + r];
            u[c] = (float)d;
        }
    }
}

/* before vertices: the matrices don't change between glBegin and glEnd */
static void prepare_vertices(void)
{
    m_mul(&C->mvp, &C->pr[C->npr - 1], &C->mv[C->nmv - 1]);
    clip_planes();
    const float *m = C->tx[C->ntx - 1].m;
    C->tex_ident = 1;
    for (int i = 0; i < 16; i++)
        if (m[i] != (i % 5 == 0 ? 1.0f : 0.0f)) C->tex_ident = 0;
    C->gen_any = C->gen.on[0] | C->gen.on[1] | C->gen.on[2] | C->gen.on[3];
    C->t1 = unit1_texture();
    const texgen *g1 = &C->other.gen;
    C->gen1_any = C->t1 && (g1->on[0] | g1->on[1] | g1->on[2] | g1->on[3]);
    if (C->t1) {
        m = C->other.tx[C->other.ntx - 1].m;
        C->tex1_ident = 1;
        for (int i = 0; i < 16; i++)
            if (m[i] != (i % 5 == 0 ? 1.0f : 0.0f)) C->tex1_ident = 0;
    }
}

/* ---- fragments ---- */

static float blend_factor(GLenum f, const float s[4], const float d[4], int i)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_COLOR: return s[i];
    case GL_ONE_MINUS_SRC_COLOR: return 1 - s[i];
    case GL_DST_COLOR: return d[i];
    case GL_ONE_MINUS_DST_COLOR: return 1 - d[i];
    case GL_SRC_ALPHA: return s[3];
    case GL_ONE_MINUS_SRC_ALPHA: return 1 - s[3];
    case GL_DST_ALPHA: return d[3];
    case GL_ONE_MINUS_DST_ALPHA: return 1 - d[3];
    case GL_SRC_ALPHA_SATURATE: {
        if (i == 3) return 1;
        float a = s[3], b = 1 - d[3];
        return a < b ? a : b;
    }
    case 0x8001: return C->blend_color[i];             /* CONSTANT_COLOR */
    case 0x8002: return 1 - C->blend_color[i];         /* ONE_MINUS_CONSTANT_COLOR */
    case 0x8003: return C->blend_color[3];             /* CONSTANT_ALPHA */
    case 0x8004: return 1 - C->blend_color[3];         /* ONE_MINUS_CONSTANT_ALPHA */
    }
    return 1;
}

static int compare(GLenum f, float a, float b)
{
    switch (f) {
    case GL_NEVER: return 0;
    case GL_LESS: return a < b;
    case GL_EQUAL: return a == b;
    case GL_LEQUAL: return a <= b;
    case GL_GREATER: return a > b;
    case GL_NOTEQUAL: return a != b;
    case GL_GEQUAL: return a >= b;
    default: return 1;
    }
}

/* a depth in 0..1 as the depth buffer keeps it */
static uint32_t zfix(float z)
{
    uint32_t v = (uint32_t)(clamp01(z) * (float)DEPTH_MAX + 0.5f);  /* 1.0 rounds up to 2^24 in float */
    return v > DEPTH_MAX ? DEPTH_MAX : v;
}

static uint32_t pack4(const float c[4])
{
    int r = (int)(clamp01(c[0]) * 255 + 0.5f), g = (int)(clamp01(c[1]) * 255 + 0.5f);
    int b = (int)(clamp01(c[2]) * 255 + 0.5f), a = (int)(clamp01(c[3]) * 255 + 0.5f);
    return (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

/* the stencil test: (ref & mask) against (stored & mask) */
static int stencil_passes(uint8_t v)
{
    unsigned m = C->stencil_mask & 0xff, r = (unsigned)C->stencil_ref & m, d = v & m;
    switch (C->stencil_func) {
    case GL_NEVER: return 0;
    case GL_LESS: return r < d;
    case GL_LEQUAL: return r <= d;
    case GL_GREATER: return r > d;
    case GL_GEQUAL: return r >= d;
    case GL_EQUAL: return r == d;
    case GL_NOTEQUAL: return r != d;
    default: return 1;
    }
}

/* a stencil operation, through the write mask */
static void stencil_apply(uint8_t *p, GLenum op)
{
    unsigned v = *p, n;
    switch (op) {
    case GL_ZERO: n = 0; break;
    case GL_REPLACE: n = (unsigned)C->stencil_ref & 0xff; break;
    case GL_INCR: n = v < 255 ? v + 1 : 255; break;
    case GL_DECR: n = v > 0 ? v - 1 : 0; break;
    case GL_INVERT: n = ~v & 0xff; break;
    case 0x8507: n = (v + 1) & 0xff; break;  /* INCR_WRAP (1.4, harmless here) */
    case 0x8508: n = (v - 1) & 0xff; break;  /* DECR_WRAP */
    default: return;                         /* KEEP */
    }
    unsigned w = C->stencil_write & 0xff;
    *p = (uint8_t)((v & ~w) | (n & w));
}

/* a texture unit's colour k applied to the fragment's c */
static void tex_env(float c[4], const float k[4], GLenum mode, const float env[4])
{
    switch (mode) {
    case GL_REPLACE: c[0] = k[0], c[1] = k[1], c[2] = k[2], c[3] = k[3]; break;
    case GL_DECAL:
        for (int j = 0; j < 3; j++) c[j] = c[j] * (1 - k[3]) + k[j] * k[3];
        break;
    case GL_BLEND:
        for (int j = 0; j < 3; j++) c[j] = c[j] * (1 - k[j]) + env[j] * k[j];
        c[3] *= k[3];
        break;
    case GL_ADD:                                /* GL_EXT_texture_env_add */
        for (int j = 0; j < 3; j++) c[j] = c[j] + k[j] > 1 ? 1 : c[j] + k[j];
        c[3] *= k[3];
        break;
    default:
        for (int j = 0; j < 4; j++) c[j] *= k[j];
        break;
    }
}

/* one argument of a combiner: source n of the colour (a = 0) or alpha (a = 1) */
static void comb_arg(const combine *cb, int n, int a, const float c[4], const float k[4], const float env[4],
                     const float prim[4], const float *const units[2], float o[4])
{
    const float *v;
    GLenum src = cb->src[a * 3 + n];
    switch (src) {
    case 0x1702: v = k; break;                  /* TEXTURE */
    case 0x8576: v = env; break;                /* CONSTANT */
    case 0x8577: v = prim; break;               /* PRIMARY_COLOR */
    case 0x84C0: case 0x84C1:                   /* TEXTURE0, TEXTURE1 (ARB_texture_env_crossbar) */
        v = units[src - 0x84C0] ? units[src - 0x84C0] : k;
        break;
    default: v = c; break;                      /* PREVIOUS */
    }
    switch (cb->op[a * 3 + n]) {
    case 0x301: for (int j = 0; j < 3; j++) o[j] = 1 - v[j]; break;     /* ONE_MINUS_SRC_COLOR */
    case 0x302: o[0] = o[1] = o[2] = v[3]; break;                       /* SRC_ALPHA */
    case 0x303: o[0] = o[1] = o[2] = 1 - v[3]; break;                   /* ONE_MINUS_SRC_ALPHA */
    default: for (int j = 0; j < 3; j++) o[j] = v[j]; break;            /* SRC_COLOR */
    }
    o[3] = cb->op[a * 3 + n] == 0x303 || cb->op[a * 3 + n] == 0x301 ? 1 - v[3] : v[3];
}

static float comb_fn(GLenum f, float a, float b, float c)
{
    switch (f) {
    case GL_REPLACE: return a;
    case 0x0104: return a + b;                  /* ADD */
    case 0x8574: return a + b - 0.5f;           /* ADD_SIGNED */
    case 0x8575: return a * c + b * (1 - c);    /* INTERPOLATE */
    case 0x84E7: return a - b;                  /* SUBTRACT */
    default: return a * b;                      /* MODULATE */
    }
}

/* GL_COMBINE: the colour and alpha combiners, then their scales */
static void tex_combine(float c[4], const float k[4], const combine *cb, const float env[4], const float prim[4],
                        const float *const units[2])
{
    float a[3][4], b[3][4], out[4];
    int n = cb->rgb == GL_REPLACE ? 1 : cb->rgb == 0x8575 ? 3 : 2;
    int m = cb->alpha == GL_REPLACE ? 1 : cb->alpha == 0x8575 ? 3 : 2;
    for (int i = 0; i < n; i++) comb_arg(cb, i, 0, c, k, env, prim, units, a[i]);
    for (int i = 0; i < m; i++) comb_arg(cb, i, 1, c, k, env, prim, units, b[i]);
    for (int i = n; i < 3; i++) memset(a[i], 0, sizeof a[i]);
    for (int i = m; i < 3; i++) memset(b[i], 0, sizeof b[i]);
    if (cb->rgb == 0x86AE || cb->rgb == 0x86AF || cb->rgb == 0x8740 || cb->rgb == 0x8741) {
        /* DOT3: the two colours as vectors in -1..1 */
        float d = 4 * ((a[0][0] - 0.5f) * (a[1][0] - 0.5f) + (a[0][1] - 0.5f) * (a[1][1] - 0.5f) +
                       (a[0][2] - 0.5f) * (a[1][2] - 0.5f));
        out[0] = out[1] = out[2] = d;
        out[3] = cb->rgb == 0x86AF || cb->rgb == 0x8741 ? d : comb_fn(cb->alpha, b[0][3], b[1][3], b[2][3]);
        if (cb->rgb == 0x86AF || cb->rgb == 0x8741) {
            for (int j = 0; j < 4; j++) c[j] = clamp01(out[j] * cb->scale_rgb);
            return;
        }
    } else {
        for (int j = 0; j < 3; j++) out[j] = comb_fn(cb->rgb, a[0][j], a[1][j], a[2][j]);
        out[3] = comb_fn(cb->alpha, b[0][3], b[1][3], b[2][3]);
    }
    for (int j = 0; j < 3; j++) c[j] = clamp01(out[j] * cb->scale_rgb);
    c[3] = clamp01(out[3] * cb->scale_a);
}

/* the per-fragment operations, from the texture on; c is changed. u0
 * and u1 are units 0's and 1's s, t, r and rho (u1 NULL when the
 * primitive has none) */
static void fragment(int x, int y, float z, float c[4], const texture *t, const float *u0, float fog, const float *u1,
                     const float *spec)
{
    size_t i = (size_t)y * C->w + x;
    uint32_t zi = zfix(z);
    int zpass = !C->depth_test || compare(C->depth_func, (float)zi, (float)C->depth[i]);
    if (!zpass && !C->stencil_test) return;
    float k0[4], k1[4], prim[4];
    const float *units[2] = { NULL, NULL };
    if (t) sample(t, u0, C->env_lod_bias, k0), units[0] = k0;
    if (u1 && C->t1) sample(C->t1, u1, C->other.env_lod_bias, k1), units[1] = k1;
    memcpy(prim, c, sizeof prim);
    if (t) {
        if (C->env_mode == 0x8570) tex_combine(c, k0, &C->comb, C->env_color, prim, units);    /* COMBINE */
        else tex_env(c, k0, C->env_mode, C->env_color);
    }
    if (units[1]) {
        if (C->other.env_mode == 0x8570) tex_combine(c, k1, &C->other.comb, C->other.env_color, prim, units);
        else tex_env(c, k1, C->other.env_mode, C->other.env_color);
    }
    if (spec)                           /* colour sum, after texturing and before fog */
        for (int j = 0; j < 3; j++) c[j] = clamp01(c[j] + spec[j]);
    if (C->fog)
        for (int j = 0; j < 3; j++) c[j] = c[j] * fog + C->fog_color[j] * (1 - fog);
    if (C->alpha_test && !compare(C->alpha_func, c[3], C->alpha_ref)) return;
    if (C->stencil_test) {
        uint8_t *sp = C->stencil + i;
        if (!stencil_passes(*sp)) {
            stencil_apply(sp, C->stencil_fail);
            return;
        }
        if (!zpass) {
            stencil_apply(sp, C->stencil_zfail);
            return;
        }
        stencil_apply(sp, C->stencil_zpass);
    }
    if (C->query) C->query->samples++;
    if (C->depth_test && C->depth_write) C->depth[i] = zi;
    uint32_t old = C->color[i];
    if (C->logic_on) {
        /* in RGBA, the logical operation takes blending's place */
        uint32_t s = pack4(c), d = old, r;
        switch (C->logic_op) {
        case 0x1500: r = 0; break;              /* CLEAR */
        case 0x1501: r = s & d; break;          /* AND */
        case 0x1502: r = s & ~d; break;         /* AND_REVERSE */
        case 0x1504: r = ~s & d; break;         /* AND_INVERTED */
        case 0x1505: r = d; break;              /* NOOP */
        case 0x1506: r = s ^ d; break;          /* XOR */
        case 0x1507: r = s | d; break;          /* OR */
        case 0x1508: r = ~(s | d); break;       /* NOR */
        case 0x1509: r = ~(s ^ d); break;       /* EQUIV */
        case 0x150A: r = ~d; break;             /* INVERT */
        case 0x150B: r = s | ~d; break;         /* OR_REVERSE */
        case 0x150C: r = ~s; break;             /* COPY_INVERTED */
        case 0x150D: r = ~s | d; break;         /* OR_INVERTED */
        case 0x150E: r = ~(s & d); break;       /* NAND */
        case 0x150F: r = 0xffffffffu; break;    /* SET */
        default: r = s; break;                  /* COPY */
        }
        if (!(C->color_mask[0] & C->color_mask[1] & C->color_mask[2] & C->color_mask[3])) {
            uint32_t keep = (C->color_mask[0] ? 0 : 0xff0000u) | (C->color_mask[1] ? 0 : 0xff00u) |
                            (C->color_mask[2] ? 0 : 0xffu) | (C->color_mask[3] ? 0 : 0xff000000u);
            r = (r & ~keep) | (old & keep);
        }
        C->color[i] = r;
        return;
    }
    if (C->blend) {
        float d[4], o[4];
        unpack4(old, d);
        for (int j = 0; j < 4; j++) {
            GLenum eq = j < 3 ? C->blend_eq : C->blend_eq_a;
            float a = c[j] * blend_factor(j < 3 ? C->blend_src : C->blend_src_a, c, d, j);
            float b = d[j] * blend_factor(j < 3 ? C->blend_dst : C->blend_dst_a, c, d, j);
            switch (eq) {
            case 0x8007: o[j] = c[j] < d[j] ? c[j] : d[j]; break;   /* MIN: the factors are not used */
            case 0x8008: o[j] = c[j] > d[j] ? c[j] : d[j]; break;   /* MAX */
            case 0x800A: o[j] = a - b; break;                       /* FUNC_SUBTRACT */
            case 0x800B: o[j] = b - a; break;                       /* FUNC_REVERSE_SUBTRACT */
            default: o[j] = a + b; break;
            }
        }
        memcpy(c, o, sizeof o);
    }
    uint32_t p = pack4(c);
    if (!(C->color_mask[0] & C->color_mask[1] & C->color_mask[2] & C->color_mask[3])) {
        uint32_t keep = (C->color_mask[0] ? 0 : 0xff0000u) | (C->color_mask[1] ? 0 : 0xff00u) |
                        (C->color_mask[2] ? 0 : 0xffu) | (C->color_mask[3] ? 0 : 0xff000000u);
        p = (p & ~keep) | (old & keep);
    }
    C->color[i] = p;
}

static const texture *active_texture(void)
{
    return enabled_tex(C->texcube, C->tex3d, C->tex2d, C->tex1d, C->boundcube, C->bound3d, C->bound, C->bound1d);
}

/* the area to draw in: the window, the scissor box if on */
static void limits(int *x0, int *y0, int *x1, int *y1)
{
    *x0 = 0, *y0 = 0, *x1 = C->w, *y1 = C->h;
    if (C->scissor_test) {
        if (C->scissor[0] > *x0) *x0 = C->scissor[0];
        if (C->scissor[1] > *y0) *y0 = C->scissor[1];
        if (C->scissor[0] + C->scissor[2] < *x1) *x1 = C->scissor[0] + C->scissor[2];
        if (C->scissor[1] + C->scissor[3] < *y1) *y1 = C->scissor[1] + C->scissor[3];
    }
}

/* ---- triangles ---- */

/* ---- the fast path: whole spans in fixed point ----
 *
 * For the state games draw with nearly always (MODULATE or REPLACE, one
 * mipmap level at a time, any depth test, the alpha test, blending by
 * any of the usual factors), each row's run inside the triangle
 * is found from the edge functions at once, and drawn in pieces of up to
 * 16 pixels: everything is computed exactly, with perspective, at both
 * ends of a piece (and the mipmap level at its start), and stepped in
 * fixed point between, as the graphics cards of OpenGL 1.1's time did.
 * Results differ from the exact path by a step of 1/255 at most. */

enum { SPAN = 16 };

static int exact_only = -1;             /* DITTO_GL_EXACT=1: every pixel on the exact path */

/* whether a unit's texture and environment can be read on the fast road */
static int fast_unit(const texture *t, GLenum mode, float lod_bias, int second)
{
    if (mode != GL_MODULATE && mode != GL_REPLACE && !(second && (mode == GL_BLEND || mode == GL_ADD))) return 0;
    if (!plain_sampling(t) || lod_bias != 0) return 0;
    int w = t->lv[0].w, h = t->lv[0].h;
    return !(w & (w - 1) || h & (h - 1));
}

/* the blend factors the fast path knows: all but the constant colour,
 * and SRC_ALPHA_SATURATE only for the source, as OpenGL has it */
static int fast_factor(GLenum f, int src)
{
    return f == GL_ZERO || f == GL_ONE || (f >= GL_SRC_COLOR && f <= GL_ONE_MINUS_DST_COLOR) ||
           (src && f == GL_SRC_ALPHA_SATURATE);
}

static int fast_ok(const texture *t)
{
    if (exact_only < 0) {
        const char *e = getenv("DITTO_GL_EXACT");
        exact_only = e && *e == '1';
    }
    if (exact_only) return 0;
    if (color_sum()) return 0;
    if (C->stencil_test || C->poly_stipple_on || C->logic_on) return 0;
    if (!(C->color_mask[0] & C->color_mask[1] & C->color_mask[2] & C->color_mask[3])) return 0;
    if (C->blend && (C->blend_eq != 0x8006 || C->blend_eq_a != 0x8006 || C->blend_src_a != C->blend_src ||
                     C->blend_dst_a != C->blend_dst))
        return 0;
    if (C->blend && (!fast_factor(C->blend_src, 1) || !fast_factor(C->blend_dst, 0))) return 0;
    if (!t) return !C->t1;
    if (!fast_unit(t, C->env_mode, C->env_lod_bias, 0)) return 0;
    /* a second unit (GLQuake's light maps): MODULATE, REPLACE, BLEND or ADD */
    return !C->t1 || fast_unit(C->t1, C->other.env_mode, C->other.env_lod_bias, 1);
}

/* What the fast path reads of the context while it draws, taken when a
 * primitive is queued: the queue then holds many primitives, each drawn
 * with the state it had, while the program goes on changing the state. */
typedef struct {
    uint32_t *color, *depth;
    int w;
    int ztest, zwrite, blend, fog, replace, atest;
    GLenum zf, bsrc, bdst, mode1, afunc;
    int E[3], F[3];                     /* unit 1's environment colour (for BLEND), the fog colour */
    float aref;
    gquery *query;
    const texture *t, *t1;              /* the units' textures */
    int lx0, ly0, lx1, ly1;             /* the window and scissor box */
    int offset;                         /* POLYGON_OFFSET_FILL, and its factor and units */
    float ofactor, ounits;
} fstate;

static void fstate_take(fstate *s, const texture *t, const texture *t1)
{
    s->color = C->color, s->depth = C->depth, s->w = C->w;
    s->ztest = C->depth_test && C->depth_func != GL_ALWAYS;
    s->zf = C->depth_func;
    s->zwrite = C->depth_test && C->depth_write;
    /* 1: ONE, ONE; 2: SRC_ALPHA, ONE_MINUS_SRC_ALPHA; 3: any other pair */
    s->bsrc = C->blend_src, s->bdst = C->blend_dst;
    s->blend = !C->blend ? 0 : s->bsrc == GL_ONE && s->bdst == GL_ONE ? 1
               : s->bsrc == GL_SRC_ALPHA && s->bdst == GL_ONE_MINUS_SRC_ALPHA ? 2 : 3;
    s->fog = C->fog, s->replace = t && C->env_mode == GL_REPLACE;
    s->mode1 = t1 ? C->other.env_mode : 0;
    for (int j = 0; j < 3; j++) {
        s->E[j] = (int)(clamp01(C->other.env_color[j]) * 255 + 0.5f);
        s->F[j] = (int)(clamp01(C->fog_color[j]) * 255 + 0.5f);
    }
    s->atest = C->alpha_test && C->alpha_func != GL_ALWAYS;
    s->afunc = C->alpha_func;
    s->aref = C->alpha_ref * 255.0f;
    s->query = C->query;
    s->t = t, s->t1 = t1;
    limits(&s->lx0, &s->ly0, &s->lx1, &s->ly1);
    s->offset = C->poly_offset_fill, s->ofactor = C->offset_factor, s->ounits = C->offset_units;
}

/* four texels mixed by fx, fy (0..255), two channels at a time */
static inline uint32_t bilerp(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t fx, uint32_t fy)
{
    uint32_t gx = 256 - fx, gy = 256 - fy;
    uint32_t rb0 = ((a & 0xff00ff) * gx + (b & 0xff00ff) * fx) >> 8 & 0xff00ff;
    uint32_t ag0 = ((a >> 8 & 0xff00ff) * gx + (b >> 8 & 0xff00ff) * fx) >> 8 & 0xff00ff;
    uint32_t rb1 = ((c & 0xff00ff) * gx + (d & 0xff00ff) * fx) >> 8 & 0xff00ff;
    uint32_t ag1 = ((c >> 8 & 0xff00ff) * gx + (d >> 8 & 0xff00ff) * fx) >> 8 & 0xff00ff;
    uint32_t rb = (rb0 * gy + rb1 * fy) >> 8 & 0xff00ff;
    uint32_t ag = (ag0 * gy + ag1 * fy) >> 8 & 0xff00ff;
    return rb | ag << 8;
}

typedef struct {
    const vtx *v[3];
    float iw[3], inv;
    int64_t ex[3];
    float zoff;
    int flat;
    const float *fc;
    const texture *t;
    float tw, th, S_x, S_y, T_x, T_y, W_x, W_y;
    int top;                            /* the texture's smallest level */
    const texture *t1;                  /* unit 1, or NULL */
    float tw1, th1, S1_x, S1_y, T1_x, T1_y;
    int top1;
    const fstate *fs;                   /* the state it is drawn with */
} tri_setup;

/* the attributes at a pixel whose edge values are e (rho: only if asked) */
typedef struct {
    float z, c[4], fog, s, t, rho, s1, t1, rho1;
} attrs;

static void attrs_at(const tri_setup *ts, const int64_t e[3], attrs *a, int want_rho)
{
    float l0 = (float)e[0] * ts->inv, l1 = (float)e[1] * ts->inv, l2 = (float)e[2] * ts->inv;
    const vtx *const *v = ts->v;
    a->z = l0 * v[0]->z + l1 * v[1]->z + l2 * v[2]->z + ts->zoff;
    float W = l0 * ts->iw[0] + l1 * ts->iw[1] + l2 * ts->iw[2];
    float r = W > 0 ? 1.0f / W : 0;
    float q0 = l0 * ts->iw[0] * r, q1 = l1 * ts->iw[1] * r, q2 = l2 * ts->iw[2] * r;
    if (ts->flat)
        memcpy(a->c, ts->fc, sizeof a->c);
    else
        for (int j = 0; j < 4; j++) a->c[j] = q0 * v[0]->col[j] + q1 * v[1]->col[j] + q2 * v[2]->col[j];
    a->fog = ts->fs->fog ? q0 * v[0]->fog + q1 * v[1]->fog + q2 * v[2]->fog : 1;
    a->s = a->t = a->rho = 0;
    if (ts->t) {
        float S = l0 * v[0]->s * ts->iw[0] + l1 * v[1]->s * ts->iw[1] + l2 * v[2]->s * ts->iw[2];
        float T = l0 * v[0]->t * ts->iw[0] + l1 * v[1]->t * ts->iw[1] + l2 * v[2]->t * ts->iw[2];
        a->s = S * r, a->t = T * r;
        if (want_rho) {
            float r2 = r * r;
            float dsx = (ts->S_x * W - S * ts->W_x) * r2 * ts->tw, dtx = (ts->T_x * W - T * ts->W_x) * r2 * ts->th;
            float dsy = (ts->S_y * W - S * ts->W_y) * r2 * ts->tw, dty = (ts->T_y * W - T * ts->W_y) * r2 * ts->th;
            float ax = dsx * dsx + dtx * dtx, ay = dsy * dsy + dty * dty;
            a->rho = ax > ay ? ax : ay;     /* squared */
        }
    }
    a->s1 = a->t1 = a->rho1 = 0;
    if (ts->t1) {
        float S = l0 * v[0]->s1 * ts->iw[0] + l1 * v[1]->s1 * ts->iw[1] + l2 * v[2]->s1 * ts->iw[2];
        float T = l0 * v[0]->t1 * ts->iw[0] + l1 * v[1]->t1 * ts->iw[1] + l2 * v[2]->t1 * ts->iw[2];
        a->s1 = S * r, a->t1 = T * r;
        if (want_rho) {
            float r2 = r * r;
            float dsx = (ts->S1_x * W - S * ts->W_x) * r2 * ts->tw1, dtx = (ts->T1_x * W - T * ts->W_x) * r2 * ts->th1;
            float dsy = (ts->S1_y * W - S * ts->W_y) * r2 * ts->tw1, dty = (ts->T1_y * W - T * ts->W_y) * r2 * ts->th1;
            float ax = dsx * dsx + dtx * dtx, ay = dsy * dsy + dty * dty;
            a->rho1 = ax > ay ? ax : ay;
        }
    }
}

static int fix16(float v, int max)
{
    int i = (int)(v * 65536.0f + 0.5f);
    return i < 0 ? 0 : i > max ? max : i;
}

/* the mipmap level for rho squared: log2(rho) rounded, as the exact path */
static int level_of(float rho2, int top)
{
    /* rho >= 2^(l - 0.5)  <=>  rho2 >= 2^(2l - 1) */
    int l = 0;
    float lim = 2.0f;
    while (l < top && rho2 >= lim) l++, lim *= 4.0f;
    return l;
}

/* how one unit reads its texture along a piece of n pixels */
typedef struct {
    const level *lv;
    int linear, mw, mh, rep_s, rep_t;
    int64_t u, du, v, dv;
} span_tex;

static void span_level(span_tex *o, const texture *t, int l, int linear, float s0, float t0, float s1, float t1, int n)
{
    o->linear = linear;
    o->lv = &t->lv[l];
    o->mw = o->lv->w - 1, o->mh = o->lv->h - 1;
    o->rep_s = t->wrap_s == GL_REPEAT, o->rep_t = t->wrap_t == GL_REPEAT;
    float fw = (float)o->lv->w * 65536.0f, fh = (float)o->lv->h * 65536.0f;
    o->u = llrintf(s0 * fw), o->v = llrintf(t0 * fh);
    o->du = (llrintf(s1 * fw) - o->u) / n, o->dv = (llrintf(t1 * fh) - o->v) / n;
    if (o->linear) o->u -= 32768, o->v -= 32768;
}

/* sets o (and o2 when two levels are mixed); answers o2's weight, 0..256 */
static int span_setup(span_tex *o, span_tex *o2, const texture *t, int top, float rho, float s0, float t0, float s1,
                      float t1, int n)
{
    /* !(rho > 1) also takes a NaN rho (a piece with no area) as magnified */
    if (!(rho > 1.0f)) {
        span_level(o, t, 0, t->mag == GL_LINEAR, s0, t0, s1, t1, n);
    } else if (t->min == GL_NEAREST_MIPMAP_LINEAR || t->min == GL_LINEAR_MIPMAP_LINEAR) {
        /* between two levels, as the exact path: lod = log2(rho) */
        int lin = t->min == GL_LINEAR_MIPMAP_LINEAR;
        float lod = 0.5f * log2f(rho);
        /* an infinite rho would make (int)lod INT_MIN: compare as floats first */
        if (!(lod < (float)top)) {
            span_level(o, t, top, lin, s0, t0, s1, t1, n);
            return 0;
        }
        int l0 = (int)lod;
        if (l0 >= top) {
            span_level(o, t, top, lin, s0, t0, s1, t1, n);
            return 0;
        }
        int w = (int)((lod - l0) * 256.0f + 0.5f);
        span_level(o, t, l0, lin, s0, t0, s1, t1, n);
        if (w <= 0) return 0;
        span_level(o2, t, l0 + 1, lin, s0, t0, s1, t1, n);
        return w;
    } else if (mipmapped(t->min)) {
        span_level(o, t, level_of(rho, top), t->min == GL_LINEAR_MIPMAP_NEAREST, s0, t0, s1, t1, n);
    } else {
        span_level(o, t, 0, t->min == GL_LINEAR, s0, t0, s1, t1, n);
    }
    return 0;
}

/* a + (b - a) * w / 256 per channel */
static inline uint32_t lerp4(uint32_t a, uint32_t b, int w)
{
    uint32_t rb = a & 0x00FF00FF, ag = a >> 8 & 0x00FF00FF;
    uint32_t rb2 = b & 0x00FF00FF, ag2 = b >> 8 & 0x00FF00FF;
    rb = (rb * (uint32_t)(256 - w) + rb2 * (uint32_t)w + 0x00800080) >> 8 & 0x00FF00FF;
    ag = (ag * (uint32_t)(256 - w) + ag2 * (uint32_t)w + 0x00800080) & 0xFF00FF00;
    return rb | ag;
}

/* the texel at the piece's current point */
static inline uint32_t span_fetch(const span_tex *o)
{
    int ix = (int)(o->u >> 16), iy = (int)(o->v >> 16), mw = o->mw, mh = o->mh;
    const level *lv = o->lv;
    if (o->linear) {
        int ix1 = ix + 1, iy1 = iy + 1;
        if (o->rep_s)
            ix &= mw, ix1 &= mw;
        else
            ix = ix < 0 ? 0 : ix > mw ? mw : ix, ix1 = ix1 < 0 ? 0 : ix1 > mw ? mw : ix1;
        if (o->rep_t)
            iy &= mh, iy1 &= mh;
        else
            iy = iy < 0 ? 0 : iy > mh ? mh : iy, iy1 = iy1 < 0 ? 0 : iy1 > mh ? mh : iy1;
        const uint32_t *r0 = lv->px + (size_t)iy * lv->w, *r1 = lv->px + (size_t)iy1 * lv->w;
        return bilerp(r0[ix], r0[ix1], r1[ix], r1[ix1], (uint32_t)(o->u >> 8) & 255, (uint32_t)(o->v >> 8) & 255);
    }
    if (o->rep_s)
        ix &= mw;
    else
        ix = ix < 0 ? 0 : ix > mw ? mw : ix;
    if (o->rep_t)
        iy &= mh;
    else
        iy = iy < 0 ? 0 : iy > mh ? mh : iy;
    return lv->px[(size_t)iy * lv->w + ix];
}

/* a * b / 255, rounded, for a and b in 0..255 */
static inline int mul255(int a, int b)
{
    int p = a * b + 128;
    return (p + (p >> 8)) >> 8;
}

/* a blend factor, 0..255, for channel j of source s and destination d */
static inline int fast_blend_factor(GLenum f, const int s[4], const int d[4], int j)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_SRC_COLOR: return s[j];
    case GL_ONE_MINUS_SRC_COLOR: return 255 - s[j];
    case GL_SRC_ALPHA: return s[3];
    case GL_ONE_MINUS_SRC_ALPHA: return 255 - s[3];
    case GL_DST_ALPHA: return d[3];
    case GL_ONE_MINUS_DST_ALPHA: return 255 - d[3];
    case GL_DST_COLOR: return d[j];
    case GL_ONE_MINUS_DST_COLOR: return 255 - d[j];
    case GL_SRC_ALPHA_SATURATE: return j == 3 ? 255 : s[3] < 255 - d[3] ? s[3] : 255 - d[3];
    default: return 255;
    }
}

/* one run of a row, pixels x0 .. x1 - 1, its edge values at x0 being e:
 * pieces of up to SPAN pixels from one exact point to the next, the end
 * of a piece being the start of the next */
static void fast_run(const tri_setup *ts, int y, int x0, int x1, const int64_t e_in[3])
{
    const texture *t = ts->t;
    const fstate *fs = ts->fs;
    uint32_t *crow = fs->color + (size_t)y * fs->w;
    uint32_t *drow = fs->depth + (size_t)y * fs->w;
    int ztest = fs->ztest, zwrite = fs->zwrite, blend = fs->blend, fog = fs->fog, replace = fs->replace;
    GLenum zf = fs->zf, bsrc = fs->bsrc, bdst = fs->bdst;
    const texture *t1 = ts->t1;
    GLenum mode1 = fs->mode1;
    const int *E = fs->E;
    int atest = fs->atest;
    GLenum afunc = fs->afunc;
    float aref = fs->aref;
    int FR = fs->F[0], FG = fs->F[1], FB = fs->F[2];
    int64_t e[3] = { e_in[0], e_in[1], e_in[2] };
    uint64_t passed = 0;
    attrs a, b;
    attrs_at(ts, e, &a, 1);
    for (int x = x0; x < x1;) {
        int n = x1 - x > SPAN ? SPAN : x1 - x;
        for (int i = 0; i < 3; i++) e[i] += ts->ex[i] * n;
        attrs_at(ts, e, &b, x + n < x1);
        /* the levels, and how they are read */
        span_tex s0, s1, s0b, s1b;
        int w0 = 0, w1 = 0;
        if (t) w0 = span_setup(&s0, &s0b, t, ts->top, a.rho, a.s, a.t, b.s, b.t, n);
        if (t1) w1 = span_setup(&s1, &s1b, t1, ts->top1, a.rho1, a.s1, a.t1, b.s1, b.t1, n);
        int cr = fix16(a.c[0], 65536), cg = fix16(a.c[1], 65536), cb = fix16(a.c[2], 65536), ca = fix16(a.c[3], 65536);
        int dcr = (fix16(b.c[0], 65536) - cr) / n, dcg = (fix16(b.c[1], 65536) - cg) / n;
        int dcb = (fix16(b.c[2], 65536) - cb) / n, dca = (fix16(b.c[3], 65536) - ca) / n;
        int f = fix16(a.fog, 65536), df = (fix16(b.fog, 65536) - f) / n;
        /* depth, 24 bits and 8 more below */
        int64_t z = llrintf(a.z * (float)DEPTH_MAX * 256.0f), dz = (llrintf(b.z * (float)DEPTH_MAX * 256.0f) - z) / n;
        for (int k = 0; k < n; k++, z += dz, cr += dcr, cg += dcg, cb += dcb, ca += dca, f += df) {
            if (k) {
                if (t) s0.u += s0.du, s0.v += s0.dv;
                if (w0) s0b.u += s0b.du, s0b.v += s0b.dv;
                if (t1) s1.u += s1.du, s1.v += s1.dv;
                if (w1) s1b.u += s1b.du, s1b.v += s1b.dv;
            }
            int px = x + k;
            int64_t zr = (z + 128) >> 8;
            uint32_t zz = zr < 0 ? 0 : zr > DEPTH_MAX ? DEPTH_MAX : (uint32_t)zr;
            if (ztest) {
                uint32_t d = drow[px];
                int ok;
                switch (zf) {
                case GL_LESS: ok = zz < d; break;
                case GL_LEQUAL: ok = zz <= d; break;
                case GL_GREATER: ok = zz > d; break;
                case GL_GEQUAL: ok = zz >= d; break;
                case GL_EQUAL: ok = zz == d; break;
                case GL_NOTEQUAL: ok = zz != d; break;
                default: ok = 0; break;
                }
                if (!ok) continue;
            }
            int R, G, B, A;
            if (t) {
                uint32_t tx = span_fetch(&s0);
                if (w0) tx = lerp4(tx, span_fetch(&s0b), w0);
                if (replace) {
                    R = tx >> 16 & 255, G = tx >> 8 & 255, B = tx & 255, A = tx >> 24;
                } else {
                    R = (int)(((tx >> 16 & 255) * (uint32_t)cr + 32768) >> 16);
                    G = (int)(((tx >> 8 & 255) * (uint32_t)cg + 32768) >> 16);
                    B = (int)(((tx & 255) * (uint32_t)cb + 32768) >> 16);
                    A = (int)(((tx >> 24) * (uint32_t)ca + 32768) >> 16);
                }
            } else {
                R = (cr * 255 + 32768) >> 16, G = (cg * 255 + 32768) >> 16, B = (cb * 255 + 32768) >> 16;
                A = (ca * 255 + 32768) >> 16;
            }
            if (t1) {
                uint32_t k1 = span_fetch(&s1);
                if (w1) k1 = lerp4(k1, span_fetch(&s1b), w1);
                int kR = k1 >> 16 & 255, kG = k1 >> 8 & 255, kB = k1 & 255, kA = k1 >> 24;
                switch (mode1) {
                case GL_REPLACE: R = kR, G = kG, B = kB, A = kA; break;
                case GL_BLEND:
                    R = mul255(R, 255 - kR) + mul255(E[0], kR), G = mul255(G, 255 - kG) + mul255(E[1], kG);
                    B = mul255(B, 255 - kB) + mul255(E[2], kB), A = mul255(A, kA);
                    break;
                case GL_ADD:
                    R += kR, G += kG, B += kB, A = mul255(A, kA);
                    R = R > 255 ? 255 : R, G = G > 255 ? 255 : G, B = B > 255 ? 255 : B;
                    break;
                default: R = mul255(R, kR), G = mul255(G, kG), B = mul255(B, kB), A = mul255(A, kA); break;
                }
            }
            if (fog) {
                int g = f < 0 ? 0 : f > 65536 ? 65536 : f;
                R = (R * g + FR * (65536 - g) + 32768) >> 16;
                G = (G * g + FG * (65536 - g) + 32768) >> 16;
                B = (B * g + FB * (65536 - g) + 32768) >> 16;
            }
            if (atest && !compare(afunc, (float)A, aref)) continue;
            passed++;
            if (zwrite) drow[px] = zz;
            if (blend) {
                uint32_t o = crow[px];
                int oR = o >> 16 & 255, oG = o >> 8 & 255, oB = o & 255, oA = o >> 24;
                if (blend == 1) {
                    R += oR, G += oG, B += oB, A += oA;
                } else if (blend == 3) {
                    int sc[4] = { R, G, B, A }, dc[4] = { oR, oG, oB, oA };
                    for (int j = 0; j < 4; j++) {
                        int v = sc[j] * fast_blend_factor(bsrc, sc, dc, j) + dc[j] * fast_blend_factor(bdst, sc, dc, j);
                        sc[j] = (v + 127) / 255;
                    }
                    R = sc[0], G = sc[1], B = sc[2], A = sc[3];
                } else {
                    int sa = A, na = 255 - A;
                    R = (R * sa + oR * na + 127) / 255, G = (G * sa + oG * na + 127) / 255;
                    B = (B * sa + oB * na + 127) / 255, A = (A * sa + oA * na + 127) / 255;
                }
                R = R > 255 ? 255 : R, G = G > 255 ? 255 : G, B = B > 255 ? 255 : B, A = A > 255 ? 255 : A;
            }
            crow[px] = (uint32_t)A << 24 | (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
        }
        a = b;
        x += n;
    }
    if (fs->query && passed) __atomic_fetch_add(&fs->query->samples, passed, __ATOMIC_RELAXED);
}

/* ---- the fast path on every processor ----
 *
 * Fast triangles are queued, each with its corners in window space and
 * its primitive's state (fstate), and the queue is drawn by the other
 * threads while the program goes on: like a GPU's command buffer, there
 * are two queues, one filled while the other is drawn.  The threads take
 * the drawn queue's work in pieces from one counter: first chunks of
 * triangles to set up (box, edges, attribute planes), then, once all are
 * set up, bands of BAND rows, each drawn with every triangle that reaches
 * it in the queue's order.  So every pixel is still drawn by one thread,
 * in the triangles' order, and the picture is the same, bit for bit, as on
 * one thread.  A queue is handed over when full; it is waited for, the
 * caller helping, before anything else reads or writes the buffers or the
 * textures (rq_flush): the exact path, lines and points, clears, pixel
 * calls, texture changes, buffer changes, swaps, queries.  A queue that
 * covers few pixels, with nothing being drawn, is drawn by the caller
 * alone.  DITTO_GL_THREADS=n sets the number of threads (1: none, nothing
 * queued); the default is one per processor, at most 8.  DITTO_GL_STATS=1
 * prints where the time goes, every 30 frames. */

enum { BAND = 8, RQ_MAX = 2048, RQ_MAX_ST = 512, RQ_MAX_THREADS = 8, RQ_MIN_AREA = 6000, RQ_CHUNK = 64 };

typedef struct {
    tri_setup ts;                       /* its v and fc point into this job */
    vtx v[3];
    float fc[4];
    int flat;
    const fstate *fs;
    int bx0, bx1, by0, by1;             /* by0 >= by1: nothing to draw */
    int64_t e0[3], ey[3];
    int bias[3];
} rjob;

static struct {
    int n;                              /* threads, the caller included; 0: not decided */
    int started;                        /* workers running */
    int queuing;                        /* inside a primitive, with n > 1 */
    rjob *q[2];                         /* two queues: one filled while the other is drawn */
    fstate *st[2];                      /* their primitives' states */
    int fill;                           /* the queue being filled */
    int nq;
    int nst, cur;                       /* cur: this primitive's, -1 not taken yet */
    long area;
    int y0, y1;                         /* the rows the queue's boxes span */
    int busy;                           /* the other queue is given to the workers */
    /* the queue being drawn, as the threads see it: its bands b0..b1-1 */
    glctx *ctx;
    rjob *bq;
    int bnq, nchunks, b0, b1;
    /* each on its own cache line: the caller writes gen; everyone takes
     * pieces of work from ticket (the queue's gen above, the piece below:
     * first the chunks of RQ_CHUNK triangles to set up, then the bands)
     * and counts them in sfin and fin */
    _Alignas(64) int gen;
    int sleepers;
    _Alignas(64) uint64_t ticket;
    _Alignas(64) int sfin;
    _Alignas(64) int fin;
    int waiting;
    _Alignas(64) char end;
} R;

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_PRIVATE_FLAG 128

static long rq_futex(int *addr, int op, int val)
{
    return syscall(SYS_futex, addr, op | FUTEX_PRIVATE_FLAG, val, NULL, NULL, 0);
}

/* a queued triangle's setup, from its window-space corners: its box,
 * edges and attribute planes; the same arithmetic as raster_tri's, so the
 * same pixels on any thread */
static void rq_setup(rjob *j)
{
    const fstate *fs = j->fs;
    int64_t X[3], Y[3];
    for (int i = 0; i < 3; i++) {
        X[i] = (int64_t)llrintf(j->v[i].x * 256.0f);
        Y[i] = (int64_t)llrintf(j->v[i].y * 256.0f);
    }
    j->by0 = j->by1 = 0;
    int64_t area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0) return;
    if (area < 0) {
        vtx t = j->v[1];
        j->v[1] = j->v[2], j->v[2] = t;
        int64_t tx = X[1], ty = Y[1];
        X[1] = X[2], Y[1] = Y[2], X[2] = tx, Y[2] = ty;
        area = -area;
    }
    const vtx *v[3] = { &j->v[0], &j->v[1], &j->v[2] };
    int64_t mnx = X[0], mxx = X[0], mny = Y[0], mxy = Y[0];
    for (int i = 1; i < 3; i++) {
        if (X[i] < mnx) mnx = X[i];
        if (X[i] > mxx) mxx = X[i];
        if (Y[i] < mny) mny = Y[i];
        if (Y[i] > mxy) mxy = Y[i];
    }
    int bx0 = (int)(mnx >> 8), bx1 = (int)((mxx + 255) >> 8), by0 = (int)(mny >> 8), by1 = (int)((mxy + 255) >> 8);
    if (bx0 < fs->lx0) bx0 = fs->lx0;
    if (by0 < fs->ly0) by0 = fs->ly0;
    if (bx1 > fs->lx1) bx1 = fs->lx1;
    if (by1 > fs->ly1) by1 = fs->ly1;
    if (bx0 >= bx1 || by0 >= by1) return;
    int64_t ex[3];
    for (int i = 0; i < 3; i++) {
        int k1 = (i + 1) % 3, k2 = (i + 2) % 3;
        int64_t dx = X[k2] - X[k1], dy = Y[k2] - Y[k1];
        ex[i] = -dy * 256, j->ey[i] = dx * 256;
        int64_t px = (int64_t)bx0 * 256 + 128, py = (int64_t)by0 * 256 + 128;
        j->e0[i] = dx * (py - Y[k1]) - dy * (px - X[k1]);
        j->bias[i] = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1;
    }
    float inv = 1.0f / (float)area;
    const texture *t = fs->t, *t1 = fs->t1;
    float iw[3] = { v[0]->iw, v[1]->iw, v[2]->iw };
    float dldx[3], dldy[3];
    for (int i = 0; i < 3; i++) dldx[i] = (float)ex[i] * inv, dldy[i] = (float)j->ey[i] * inv;
    float W_x = 0, W_y = 0, S_x = 0, S_y = 0, T_x = 0, T_y = 0, S1_x = 0, S1_y = 0, T1_x = 0, T1_y = 0;
    for (int i = 0; i < 3; i++) {
        W_x += dldx[i] * iw[i], W_y += dldy[i] * iw[i];
        S_x += dldx[i] * v[i]->s * iw[i], S_y += dldy[i] * v[i]->s * iw[i];
        T_x += dldx[i] * v[i]->t * iw[i], T_y += dldy[i] * v[i]->t * iw[i];
        S1_x += dldx[i] * v[i]->s1 * iw[i], S1_y += dldy[i] * v[i]->s1 * iw[i];
        T1_x += dldx[i] * v[i]->t1 * iw[i], T1_y += dldy[i] * v[i]->t1 * iw[i];
    }
    float tw1 = 0, th1 = 0, td1 = 0;
    if (t1) tex_dims(t1, &tw1, &th1, &td1);
    float zoff = 0;
    if (fs->offset) {
        float zx = 0, zy = 0;
        for (int i = 0; i < 3; i++) zx += dldx[i] * v[i]->z, zy += dldy[i] * v[i]->z;
        float m = fabsf(zx) > fabsf(zy) ? fabsf(zx) : fabsf(zy);
        zoff = fs->ofactor * m + fs->ounits * (1.0f / 16777216.0f);
    }
    float tw = 0, th = 0, td = 0;
    if (t) tex_dims(t, &tw, &th, &td);
    j->ts = (tri_setup){ { v[0], v[1], v[2] }, { iw[0], iw[1], iw[2] }, inv, { ex[0], ex[1], ex[2] },
                         zoff, j->flat, j->fc,
                         t, tw, th, S_x, S_y, T_x, T_y, W_x, W_y, 0,
                         t1, tw1, th1, S1_x, S1_y, T1_x, T1_y, 0, fs };
    if (t)
        while (j->ts.top + 1 < MAX_LEVELS && t->lv[j->ts.top + 1].px) j->ts.top++;
    if (t1)
        while (j->ts.top1 + 1 < MAX_LEVELS && t1->lv[j->ts.top1 + 1].px) j->ts.top1++;
    j->bx0 = bx0, j->bx1 = bx1, j->by0 = by0, j->by1 = by1;
}

/* one row of a queued triangle */
static void rq_row(const rjob *j, int y)
{
    int64_t e[3];
    int xs = j->bx0, xe = j->bx1;
    for (int i = 0; i < 3; i++) {
        e[i] = j->e0[i] + j->ey[i] * (y - j->by0);
        int64_t ex = j->ts.ex[i], have = e[i] + j->bias[i];     /* inside where have + ex * k >= 0 */
        if (ex > 0) {
            if (have < 0) {
                int64_t k = (-have + ex - 1) / ex;
                if (j->bx0 + k > xs) xs = (int)(j->bx0 + k < j->bx1 ? j->bx0 + k : j->bx1);
            }
        } else if (ex < 0) {
            if (have < 0) {
                xe = xs;
            } else {
                int64_t k = have / -ex + 1;
                if (j->bx0 + k < xe) xe = (int)(j->bx0 + k);
            }
        } else if (have < 0) {
            xe = xs;
        }
    }
    if (xs >= xe) return;
    int64_t es[3];
    for (int i = 0; i < 3; i++) es[i] = e[i] + j->ts.ex[i] * (xs - j->bx0);
    fast_run(&j->ts, y, xs, xe, es);
}

/* the queued triangles set up and drawn, on this thread */
static void rq_all(rjob *jobs, int nq)
{
    for (int q = 0; q < nq; q++) {
        rq_setup(&jobs[q]);
        for (int y = jobs[q].by0; y < jobs[q].by1; y++) rq_row(&jobs[q], y);
    }
}

/* band b's rows of every queued triangle that reaches it, in order */
static void rq_band(const rjob *jobs, int nq, int b)
{
    int y0 = b * BAND, y1 = y0 + BAND;
    for (int q = 0; q < nq; q++) {
        const rjob *j = &jobs[q];
        if (j->by1 <= y0 || j->by0 >= y1) continue;
        int a = j->by0 > y0 ? j->by0 : y0, e = j->by1 < y1 ? j->by1 : y1;
        for (int y = a; y < e; y++) rq_row(j, y);
    }
}

static void rq_wake_waiter(void);

/* takes the given queue's pieces one by one until none is left: chunks
 * of triangles to set up, then, once every chunk is done, bands to draw;
 * the thread that draws the last band wakes the caller if it waits */
static void rq_take(unsigned gen)
{
    for (;;) {
        uint64_t w = __atomic_load_n(&R.ticket, __ATOMIC_ACQUIRE);
        if ((unsigned)(w >> 32) != gen) return;             /* another queue already */
        int i = (int)(uint32_t)w;
        if (i >= R.nchunks + R.b1 - R.b0) return;
        if (!__atomic_compare_exchange_n(&R.ticket, &w, w + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        /* piece i is ours: the queue cannot change before it is counted */
        if (i < R.nchunks) {
            int e = (i + 1) * RQ_CHUNK < R.bnq ? (i + 1) * RQ_CHUNK : R.bnq;
            for (int q = i * RQ_CHUNK; q < e; q++) rq_setup(&R.bq[q]);
            __atomic_add_fetch(&R.sfin, 1, __ATOMIC_ACQ_REL);
            continue;
        }
        for (int spin = 0; __atomic_load_n(&R.sfin, __ATOMIC_ACQUIRE) != R.nchunks; spin++) {
            if (spin < 20000) __builtin_ia32_pause();
            else sched_yield();
        }
        rq_band(R.bq, R.bnq, i - R.nchunks + R.b0);
        if (__atomic_add_fetch(&R.fin, 1, __ATOMIC_ACQ_REL) == R.b1 - R.b0) rq_wake_waiter();
    }
}

static void *rq_worker(void *p)
{
    (void)p;
    int seen = 0;
    for (;;) {
        int g, spin = 0;
        while ((g = __atomic_load_n(&R.gen, __ATOMIC_ACQUIRE)) == seen) {
            if (spin++ < 2000) {
                __builtin_ia32_pause();
                continue;
            }
            __atomic_fetch_add(&R.sleepers, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&R.gen, __ATOMIC_SEQ_CST) == seen) rq_futex(&R.gen, FUTEX_WAIT, seen);
            __atomic_fetch_sub(&R.sleepers, 1, __ATOMIC_SEQ_CST);
        }
        seen = g;
        C = R.ctx;
        rq_take((unsigned)g);
    }
    return NULL;
}

/* DITTO_GL_STATS=1: where the drawing time goes, on stderr every 30 swaps
 * (a program that ends with ExitProcess runs no atexit) */
static struct {
    int on;
    long flushes, parallel, tris, area, frames;
    double rows, wait, first, last;     /* seconds: the caller's own rows, waiting for the others */
    double prims;                       /* in glEnd and the draw calls, the queue's drawing left out */
    double swap, clear, exact;          /* showing frames, clearing, the exact (slow) path */
    long exact_px;
} RS;

static double rq_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void rq_report(void)
{
    double all = RS.last - RS.first;
    fprintf(stderr, "gl: %ld frames, %d threads, %ld queues drawn (%ld on all threads), %ld triangles, %ld pixels of boxes\n"
            "gl: %.2f s from the first queue to the last: %.2f s drawing on this thread, %.2f s waiting for the others, "
            "%.2f s elsewhere, of it %.2f s making triangles of primitives\n"
            "gl: %.2f s showing frames, %.2f s clearing, %.2f s on the exact path (%ld pixels of boxes)\n",
            RS.frames, R.n, RS.flushes, RS.parallel, RS.tris, RS.area, all, RS.rows, RS.wait,
            all - RS.rows - RS.wait, RS.prims, RS.swap, RS.clear, RS.exact, RS.exact_px);
}

static void rq_decide(void)
{
    const char *st = getenv("DITTO_GL_STATS");
    if (st && *st == '1') RS.on = 1;
    const char *e = getenv("DITTO_GL_THREADS");
    int n = 0;
    if (e && *e) {
        n = atoi(e);
    } else {
        cpu_set_t set;
        if (sched_getaffinity(0, sizeof set, &set) == 0) n = CPU_COUNT(&set);
    }
    if (n < 1) n = 1;
    if (n > RQ_MAX_THREADS) n = RQ_MAX_THREADS;
    for (int i = 0; i < 2 && n > 1; i++)
        if (!(R.q[i] = malloc(RQ_MAX * sizeof *R.q[i])) || !(R.st[i] = malloc(RQ_MAX_ST * sizeof *R.st[i]))) n = 1;
    R.n = n;
    R.y0 = INT_MAX, R.y1 = 0;
}

static void rq_wake_waiter(void)
{
    if (__atomic_load_n(&R.waiting, __ATOMIC_SEQ_CST)) rq_futex(&R.fin, FUTEX_WAKE, 1);
}

/* until the queue given to the workers is drawn, drawing bands of it here too */
static void rq_wait(void)
{
    if (!R.busy) return;
    double t0 = RS.on ? rq_now() : 0;
    glctx *mine = C;
    C = R.ctx;
    rq_take((unsigned)R.gen);
    C = mine;
    double t1 = RS.on ? rq_now() : 0;
    int all = R.b1 - R.b0, d, spin = 0;
    while ((d = __atomic_load_n(&R.fin, __ATOMIC_SEQ_CST)) != all) {
        if (spin++ < 20000) {
            __builtin_ia32_pause();
            continue;
        }
        __atomic_store_n(&R.waiting, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&R.fin, __ATOMIC_SEQ_CST) == d) rq_futex(&R.fin, FUTEX_WAIT, d);
        __atomic_store_n(&R.waiting, 0, __ATOMIC_SEQ_CST);
    }
    R.busy = 0;
    if (RS.on) {
        double t2 = rq_now();
        RS.rows += t1 - t0, RS.wait += t2 - t1, RS.last = t2;
    }
}

/* gives the queue to the workers and goes on filling the other one; a
 * queue that covers few pixels, with nothing being drawn, is quicker drawn
 * here than handed over */
static void rq_submit(void)
{
    if (!R.nq) return;
    if (RS.on) {
        double t = rq_now();
        if (!RS.flushes) RS.first = t;
        RS.flushes++, RS.tris += R.nq, RS.area += R.area;
    }
    if (R.area >= RQ_MIN_AREA || R.busy) {
        if (!R.started) {
            R.started = 1;
            for (int k = 1; k < R.n; k++) {
                pthread_t t;
                pthread_attr_t a;
                pthread_attr_init(&a);
                pthread_attr_setstacksize(&a, 256u << 10);
                pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
                if (pthread_create(&t, &a, rq_worker, (void *)(intptr_t)k)) R.n = k;    /* fewer, then */
                pthread_attr_destroy(&a);
            }
        }
        rq_wait();
    }
    if ((R.area >= RQ_MIN_AREA || R.busy) && R.n > 1) {
        if (RS.on) RS.parallel++;
        unsigned g = (unsigned)R.gen + 1;
        /* closed first: a thread still looking at the last queue's ticket
         * must not take a piece of it by the new queue's sizes */
        __atomic_store_n(&R.ticket, (uint64_t)g << 32 | INT32_MAX, __ATOMIC_SEQ_CST);
        R.ctx = C, R.bq = R.q[R.fill], R.bnq = R.nq;
        R.nchunks = (R.nq + RQ_CHUNK - 1) / RQ_CHUNK;
        R.b0 = R.y0 / BAND, R.b1 = (R.y1 + BAND - 1) / BAND;
        if (R.b1 <= R.b0) R.b1 = R.b0 + 1;
        __atomic_store_n(&R.sfin, 0, __ATOMIC_SEQ_CST);
        __atomic_store_n(&R.fin, 0, __ATOMIC_SEQ_CST);
        __atomic_store_n(&R.ticket, (uint64_t)g << 32, __ATOMIC_SEQ_CST);
        __atomic_store_n(&R.gen, (int)g, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&R.sleepers, __ATOMIC_SEQ_CST)) rq_futex(&R.gen, FUTEX_WAKE, INT32_MAX);
        R.busy = 1;
        R.fill ^= 1;
    } else {
        double t0 = RS.on ? rq_now() : 0;
        rq_all(R.q[R.fill], R.nq);
        if (RS.on) RS.rows += rq_now() - t0, RS.last = rq_now();
    }
    R.nq = 0, R.area = 0, R.nst = 0, R.cur = -1, R.y0 = INT_MAX, R.y1 = 0;
}

/* everything queued drawn, before the buffers or textures are touched */
static void rq_flush(void)
{
    rq_submit();
    rq_wait();
}

/* around a primitive's triangles */
static void rq_begin(void)
{
    if (!R.n) rq_decide();
    R.queuing = R.n > 1;
    R.cur = -1;
}

/* the primitive's triangles stay queued: they are drawn with the next ones */
static void rq_end(void)
{
    R.queuing = 0;
}

static void raster_tri(const vtx *a, const vtx *b, const vtx *c, int flat_col, const float *fc)
{
    const texture *t = active_texture(), *t1 = C->t1;
    /* q other than 1 (projected textures, as shadow maps use) is divided
     * out at each pixel; with q = 1 everywhere that is W, already known */
    int proj = a->q != 1 || b->q != 1 || c->q != 1;
    int proj1 = a->q1 != 1 || b->q1 != 1 || c->q1 != 1;
    if (fast_ok(t) && !proj && !(t1 && proj1)) {
        rjob local, *j = &local;
        fstate here;
        if (R.queuing) {
            if (R.nq == RQ_MAX) rq_submit();
            if (R.cur < 0) {
                if (R.nst == RQ_MAX_ST) rq_submit();
                fstate_take(&R.st[R.fill][R.nst], t, t1);
                R.cur = R.nst++;
            }
            j = &R.q[R.fill][R.nq];
            j->fs = &R.st[R.fill][R.cur];
        } else {
            fstate_take(&here, t, t1);
            j->fs = &here;
        }
        j->v[0] = *a, j->v[1] = *b, j->v[2] = *c;
        j->flat = flat_col;
        if (flat_col) memcpy(j->fc, fc, sizeof j->fc);
        if (j == &local) {
            rq_setup(j);
            for (int y = j->by0; y < j->by1; y++) rq_row(j, y);
            return;
        }
        /* set up later, on whichever thread: for now the rows and pixels
         * it may cover, from its corners */
        float x0 = a->x, x1 = a->x, y0 = a->y, y1 = a->y;
        if (b->x < x0) x0 = b->x;
        if (b->x > x1) x1 = b->x;
        if (c->x < x0) x0 = c->x;
        if (c->x > x1) x1 = c->x;
        if (b->y < y0) y0 = b->y;
        if (b->y > y1) y1 = b->y;
        if (c->y < y0) y0 = c->y;
        if (c->y > y1) y1 = c->y;
        int iy0 = y0 > 0 ? (int)y0 : 0, iy1 = y1 < (float)C->h ? (int)y1 + 1 : C->h;
        if (iy0 < R.y0) R.y0 = iy0;
        if (iy1 > R.y1) R.y1 = iy1;
        R.nq++;
        R.area += (long)((x1 - x0 + 1) * (y1 - y0 + 1));
        return;
    }
    const vtx *v[3] = { a, b, c };
    int64_t X[3], Y[3];
    for (int i = 0; i < 3; i++) {
        X[i] = (int64_t)llrintf(v[i]->x * 256.0f);
        Y[i] = (int64_t)llrintf(v[i]->y * 256.0f);
    }
    int64_t area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0) return;
    if (area < 0) {
        const vtx *tv = v[1];
        v[1] = v[2], v[2] = tv;
        int64_t tx = X[1], ty = Y[1];
        X[1] = X[2], Y[1] = Y[2], X[2] = tx, Y[2] = ty;
        area = -area;
    }
    int lx0, ly0, lx1, ly1;
    limits(&lx0, &ly0, &lx1, &ly1);
    int64_t mnx = X[0], mxx = X[0], mny = Y[0], mxy = Y[0];
    for (int i = 1; i < 3; i++) {
        if (X[i] < mnx) mnx = X[i];
        if (X[i] > mxx) mxx = X[i];
        if (Y[i] < mny) mny = Y[i];
        if (Y[i] > mxy) mxy = Y[i];
    }
    int bx0 = (int)(mnx >> 8), bx1 = (int)((mxx + 255) >> 8), by0 = (int)(mny >> 8), by1 = (int)((mxy + 255) >> 8);
    if (bx0 < lx0) bx0 = lx0;
    if (by0 < ly0) by0 = ly0;
    if (bx1 > lx1) bx1 = lx1;
    if (by1 > ly1) by1 = ly1;
    if (bx0 >= bx1 || by0 >= by1) return;
    /* edge i is opposite vertex i: from v[i+1] to v[i+2] */
    int64_t ex[3], ey[3], e0[3];
    int bias[3];
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        int64_t dx = X[k] - X[j], dy = Y[k] - Y[j];
        /* E(p) = dx * (py - Yj) - dy * (px - Xj), positive inside */
        ex[i] = -dy * 256, ey[i] = dx * 256;
        int64_t px = (int64_t)bx0 * 256 + 128, py = (int64_t)by0 * 256 + 128;
        e0[i] = dx * (py - Y[j]) - dy * (px - X[j]);
        bias[i] = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1;
    }
    float inv = 1.0f / (float)area;
    /* attribute planes: value at the pixel = sum l_i * a_i, l_i = E_i / area */
    float iw[3] = { v[0]->iw, v[1]->iw, v[2]->iw };
    float dldx[3], dldy[3];
    for (int i = 0; i < 3; i++) dldx[i] = (float)ex[i] * inv, dldy[i] = (float)ey[i] * inv;
    float W_x = 0, W_y = 0, S_x = 0, S_y = 0, T_x = 0, T_y = 0, S1_x = 0, S1_y = 0, T1_x = 0, T1_y = 0;
    float R_x = 0, R_y = 0, Q_x = 0, Q_y = 0, R1_x = 0, R1_y = 0, Q1_x = 0, Q1_y = 0;
    for (int i = 0; i < 3; i++) {
        W_x += dldx[i] * iw[i], W_y += dldy[i] * iw[i];
        S_x += dldx[i] * v[i]->s * iw[i], S_y += dldy[i] * v[i]->s * iw[i];
        T_x += dldx[i] * v[i]->t * iw[i], T_y += dldy[i] * v[i]->t * iw[i];
        R_x += dldx[i] * v[i]->r * iw[i], R_y += dldy[i] * v[i]->r * iw[i];
        Q_x += dldx[i] * v[i]->q * iw[i], Q_y += dldy[i] * v[i]->q * iw[i];
        S1_x += dldx[i] * v[i]->s1 * iw[i], S1_y += dldy[i] * v[i]->s1 * iw[i];
        T1_x += dldx[i] * v[i]->t1 * iw[i], T1_y += dldy[i] * v[i]->t1 * iw[i];
        R1_x += dldx[i] * v[i]->r1 * iw[i], R1_y += dldy[i] * v[i]->r1 * iw[i];
        Q1_x += dldx[i] * v[i]->q1 * iw[i], Q1_y += dldy[i] * v[i]->q1 * iw[i];
    }
    float tw1 = 0, th1 = 0, td1 = 0;
    if (t1) tex_dims(t1, &tw1, &th1, &td1);
    int want_r = tex_uses_r(t), want_r1 = tex_uses_r(t1);
    float zoff = 0;
    if (C->poly_offset_fill) {
        float zx = 0, zy = 0;
        for (int i = 0; i < 3; i++) zx += dldx[i] * v[i]->z, zy += dldy[i] * v[i]->z;
        float m = fabsf(zx) > fabsf(zy) ? fabsf(zx) : fabsf(zy);
        zoff = C->offset_factor * m + C->offset_units * (1.0f / 16777216.0f);
    }
    float tw = 0, th = 0, td = 0;
    if (t) tex_dims(t, &tw, &th, &td);
    int sum = color_sum();
    rq_flush();                         /* the exact path draws now: what was queued goes first */
    double tx = RS.on ? rq_now() : 0;
    if (RS.on) RS.exact_px += (long)(bx1 - bx0) * (by1 - by0);
    for (int y = by0; y < by1; y++) {
        int64_t e[3] = { e0[0], e0[1], e0[2] };
        for (int i = 0; i < 3; i++) e[i] += ey[i] * (y - by0);
        for (int x = bx0; x < bx1; x++, e[0] += ex[0], e[1] += ex[1], e[2] += ex[2]) {
            if (e[0] + bias[0] < 0 || e[1] + bias[1] < 0 || e[2] + bias[2] < 0) continue;
            if (C->poly_stipple_on && !(C->poly_stipple[(y & 31) * 4 + ((x & 31) >> 3)] >> (7 - (x & 7)) & 1)) continue;
            float l0 = (float)e[0] * inv, l1 = (float)e[1] * inv, l2 = (float)e[2] * inv;
            float z = l0 * v[0]->z + l1 * v[1]->z + l2 * v[2]->z + zoff;
            if (z < 0) z = 0;
            if (z > 1) z = 1;
            float W = l0 * iw[0] + l1 * iw[1] + l2 * iw[2];
            float r = W != 0 ? 1.0f / W : 0;
            float q0 = l0 * iw[0] * r, q1 = l1 * iw[1] * r, q2 = l2 * iw[2] * r;
            float c[8];
            if (flat_col) memcpy(c, fc, sum ? 8 * sizeof *c : 4 * sizeof *c);
            else for (int j = 0; j < (sum ? 7 : 4); j++) c[j] = q0 * v[0]->col[j] + q1 * v[1]->col[j] + q2 * v[2]->col[j];
            float u0[4] = { 0, 0, 0, 0 };
            if (t) {
                float S = l0 * v[0]->s * iw[0] + l1 * v[1]->s * iw[1] + l2 * v[2]->s * iw[2];
                float T = l0 * v[0]->t * iw[0] + l1 * v[1]->t * iw[1] + l2 * v[2]->t * iw[2];
                float Q = W, Qx = W_x, Qy = W_y, iq = r;
                if (proj) {
                    Q = l0 * v[0]->q * iw[0] + l1 * v[1]->q * iw[1] + l2 * v[2]->q * iw[2];
                    Qx = Q_x, Qy = Q_y, iq = Q != 0 ? 1.0f / Q : 0;
                }
                float iq2 = iq * iq;
                float dsx = (S_x * Q - S * Qx) * iq2 * tw, dtx = (T_x * Q - T * Qx) * iq2 * th;
                float dsy = (S_y * Q - S * Qy) * iq2 * tw, dty = (T_y * Q - T * Qy) * iq2 * th;
                float ax = dsx * dsx + dtx * dtx, ay = dsy * dsy + dty * dty;
                u0[0] = S * iq, u0[1] = T * iq;
                if (want_r) {
                    float R = l0 * v[0]->r * iw[0] + l1 * v[1]->r * iw[1] + l2 * v[2]->r * iw[2];
                    float drx = (R_x * Q - R * Qx) * iq2 * td, dry = (R_y * Q - R * Qy) * iq2 * td;
                    ax += drx * drx, ay += dry * dry;
                    u0[2] = R * iq;
                }
                u0[3] = sqrtf(ax > ay ? ax : ay);
            }
            float fog = q0 * v[0]->fog + q1 * v[1]->fog + q2 * v[2]->fog;
            float u1[4] = { 0, 0, 0, 0 };
            if (t1) {
                float S = l0 * v[0]->s1 * iw[0] + l1 * v[1]->s1 * iw[1] + l2 * v[2]->s1 * iw[2];
                float T = l0 * v[0]->t1 * iw[0] + l1 * v[1]->t1 * iw[1] + l2 * v[2]->t1 * iw[2];
                float Q = W, Qx = W_x, Qy = W_y, iq = r;
                if (proj1) {
                    Q = l0 * v[0]->q1 * iw[0] + l1 * v[1]->q1 * iw[1] + l2 * v[2]->q1 * iw[2];
                    Qx = Q1_x, Qy = Q1_y, iq = Q != 0 ? 1.0f / Q : 0;
                }
                float iq2 = iq * iq;
                float dsx = (S1_x * Q - S * Qx) * iq2 * tw1, dtx = (T1_x * Q - T * Qx) * iq2 * th1;
                float dsy = (S1_y * Q - S * Qy) * iq2 * tw1, dty = (T1_y * Q - T * Qy) * iq2 * th1;
                float ax = dsx * dsx + dtx * dtx, ay = dsy * dsy + dty * dty;
                u1[0] = S * iq, u1[1] = T * iq;
                if (want_r1) {
                    float R = l0 * v[0]->r1 * iw[0] + l1 * v[1]->r1 * iw[1] + l2 * v[2]->r1 * iw[2];
                    float drx = (R1_x * Q - R * Qx) * iq2 * td1, dry = (R1_y * Q - R * Qy) * iq2 * td1;
                    ax += drx * drx, ay += dry * dry;
                    u1[2] = R * iq;
                }
                u1[3] = sqrtf(ax > ay ? ax : ay);
            }
            fragment(x, y, z, c, t, u0, fog, t1 ? u1 : NULL, sum ? c + 4 : NULL);
        }
    }
    if (RS.on) RS.exact += rq_now() - tx;
}

/* clip space to window space */
static void to_window(vtx *v)
{
    float iw = v->c[3] != 0 ? 1.0f / v->c[3] : 0;
    v->iw = iw;
    v->x = C->vx + (v->c[0] * iw + 1) * 0.5f * C->vw;
    v->y = C->vy + (v->c[1] * iw + 1) * 0.5f * C->vh;
    v->z = C->zn + (C->zf - C->zn) * (v->c[2] * iw * 0.5f + 0.5f);
}

static void lerp_vtx(vtx *o, const vtx *a, const vtx *b, float t)
{
    for (int i = 0; i < 4; i++) o->c[i] = a->c[i] + (b->c[i] - a->c[i]) * t;
    for (int i = 0; i < 8; i++) o->col[i] = a->col[i] + (b->col[i] - a->col[i]) * t;
    o->s = a->s + (b->s - a->s) * t;
    o->t = a->t + (b->t - a->t) * t;
    o->r = a->r + (b->r - a->r) * t;
    o->q = a->q + (b->q - a->q) * t;
    o->s1 = a->s1 + (b->s1 - a->s1) * t;
    o->t1 = a->t1 + (b->t1 - a->t1) * t;
    o->r1 = a->r1 + (b->r1 - a->r1) * t;
    o->q1 = a->q1 + (b->q1 - a->q1) * t;
    o->edge = 1;
    o->fog = a->fog + (b->fog - a->fog) * t;
    o->psize = a->psize;
}

/* distance to clip plane p (0..5: x>=-w, x<=w, y.., z..), inside >= 0 */
static float plane(const vtx *v, int p)
{
    if (p >= 6) {
        const float *u = C->uplane[p - 6];
        return u[0] * v->c[0] + u[1] * v->c[1] + u[2] * v->c[2] + u[3] * v->c[3];
    }
    float s = (p & 1) ? -1.0f : 1.0f;
    return v->c[3] + s * v->c[p >> 1];
}

static int clip_poly(vtx *in, int n, vtx *tmp)
{
    vtx *a = in, *b = tmp;
    for (int p = 0; p < 6 + C->nuplane && n; p++) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            const vtx *u = &a[i], *w = &a[(i + 1) % n];
            float du = plane(u, p), dw = plane(w, p);
            if (du >= 0) b[m++] = *u;
            if ((du >= 0) != (dw >= 0)) lerp_vtx(&b[m++], u, w, du / (du - dw));
        }
        vtx *t = a;
        a = b, b = t;
        n = m;
    }
    if (a != in) memcpy(in, a, (size_t)n * sizeof *a);
    return n;
}

static void line_seg(const vtx *a, const vtx *b, int flat, const float *fc);
static void point(const vtx *v0);

/* ---- selection and feedback ---- */

/* a primitive reached the window in selection mode: it hits the names */
static void sel_touch(float z)
{
    if (!C->hit) C->hit = 1, C->hit_zmin = C->hit_zmax = z;
    if (z < C->hit_zmin) C->hit_zmin = z;
    if (z > C->hit_zmax) C->hit_zmax = z;
}

static void sel_word(GLuint w)
{
    if (C->sel_used < C->sel_size) C->sel_buf[C->sel_used++] = w;
    else C->sel_over = 1;
}

/* the hit record for the names as they stand, before they change */
static void sel_flush(void)
{
    if (!C->hit) return;
    float lo = C->hit_zmin < 0 ? 0 : C->hit_zmin > 1 ? 1 : C->hit_zmin;
    float hi = C->hit_zmax < 0 ? 0 : C->hit_zmax > 1 ? 1 : C->hit_zmax;
    sel_word((GLuint)C->nnames);
    sel_word((GLuint)((double)lo * 4294967295.0 + 0.5));
    sel_word((GLuint)((double)hi * 4294967295.0 + 0.5));
    for (int i = 0; i < C->nnames; i++) sel_word(C->names[i]);
    if (!C->sel_over) C->sel_hits++;
    C->hit = 0;
}

static void fb_put(float f)
{
    if (C->fb_used < C->fb_size) C->fb_buf[C->fb_used++] = f;
    else C->fb_over = 1;
}

/* a vertex as the feedback type asks: window x y (z) (w), colour, texture */
static void fb_vertex(const vtx *v)
{
    fb_put(v->x), fb_put(v->y);
    if (C->fb_type == GL_2D) return;
    fb_put(v->z);
    if (C->fb_type == GL_4D_COLOR_TEXTURE) fb_put(v->c[3]);
    if (C->fb_type == GL_3D) return;
    for (int i = 0; i < 4; i++) fb_put(v->col[i]);
    if (C->fb_type == GL_3D_COLOR) return;
    fb_put(v->s), fb_put(v->t), fb_put(v->r), fb_put(v->q);
}

/* a clipped primitive in window coordinates, reported instead of drawn */
static void report(GLenum token, const vtx *v, int n)
{
    if (C->render_mode == GL_SELECT) {
        for (int i = 0; i < n; i++) sel_touch(v[i].z);
        return;
    }
    fb_put((float)token);
    if (token == GL_POLYGON_TOKEN) fb_put((float)n);
    for (int i = 0; i < n; i++) fb_vertex(&v[i]);
}

/* the raster position as a feedback vertex, for bitmaps and pixels */
static void report_raster(GLenum token)
{
    if (!C->raster_valid) return;
    vtx v;
    memset(&v, 0, sizeof v);
    v.x = C->raster[0], v.y = C->raster[1], v.z = C->raster[2], v.c[3] = C->raster[3];
    memcpy(v.col, C->raster_col, sizeof v.col);
    v.s = C->cur_tex[0], v.t = C->cur_tex[1], v.r = C->cur_tex[2], v.q = C->cur_tex[3];
    report(token, &v, 1);
}

/* a triangle as given (clip coordinates), culled, clipped and filled */
static unsigned outcode(const vtx *v)
{
    float w = v->c[3];
    unsigned o = (w + v->c[0] < 0) | (w - v->c[0] < 0) << 1 | (w + v->c[1] < 0) << 2 | (w - v->c[1] < 0) << 3 |
                 (w + v->c[2] < 0) << 4 | (w - v->c[2] < 0) << 5;
    for (int p = 6; p < 6 + C->nuplane; p++)
        if (plane(v, p) < 0) o |= 1u << p;
    return o;
}

static void draw_tri(const vtx *a, const vtx *b, const vtx *c, const vtx *prov)
{
    unsigned oa = outcode(a), ob = outcode(b), oc = outcode(c);
    if (oa & ob & oc) return;               /* all beyond one plane */
    vtx p[3] = { *a, *b, *c };
    /* which way it faces, from the window positions when all are ahead */
    int front = 1;
    if (a->c[3] > 0 && b->c[3] > 0 && c->c[3] > 0) {
        for (int i = 0; i < 3; i++) to_window(&p[i]);
        float ar = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
        front = (ar > 0) == (C->front_face == GL_CCW);
    } else {
        /* the signed volume in homogeneous coordinates gives the same */
        float d = a->c[0] * (b->c[1] * c->c[3] - c->c[1] * b->c[3]) - b->c[0] * (a->c[1] * c->c[3] - c->c[1] * a->c[3]) +
                  c->c[0] * (a->c[1] * b->c[3] - b->c[1] * a->c[3]);
        front = (d > 0) == (C->front_face == GL_CCW);
    }
    if (C->cull && (C->cull_face == GL_FRONT_AND_BACK || (C->cull_face == GL_FRONT) == front)) return;
    GLenum pm = C->poly_mode[front ? 0 : 1];
    int flat = C->shade == GL_FLAT;
    float fc[8];
    if (flat) memcpy(fc, prov->col, sizeof fc);
    vtx q[16], tmp[16];
    q[0] = *a, q[1] = *b, q[2] = *c;
    int ea = !C->use_edges || a->edge, eb = !C->use_edges || b->edge, ec = !C->use_edges || c->edge;
    if (pm == GL_LINE) {
        if (ea) line_seg(a, b, flat, fc);
        if (eb) line_seg(b, c, flat, fc);
        if (ec) line_seg(c, a, flat, fc);
        return;
    }
    if (pm == GL_POINT) {
        /* the vertices that start an edge, as points */
        const vtx *pv[3] = { a, b, c };
        int on[3] = { ea, eb, ec };
        for (int i = 0; i < 3; i++) {
            if (!on[i]) continue;
            vtx w = *pv[i];
            if (flat) memcpy(w.col, fc, sizeof fc);
            point(&w);
        }
        return;
    }
    if (C->render_mode != GL_RENDER) {
        int n = clip_poly(q, 3, tmp);
        if (n < 3) return;
        for (int i = 0; i < n; i++) to_window(&q[i]);
        if (flat)
            for (int i = 0; i < n; i++) memcpy(q[i].col, fc, sizeof fc);
        report(GL_POLYGON_TOKEN, q, n);
        return;
    }
    if (!(oa | ob | oc) && a->c[3] > 0 && b->c[3] > 0 && c->c[3] > 0) {
        /* inside every plane: no clipping, and p is in the window already */
        raster_tri(&p[0], &p[1], &p[2], flat, fc);
        return;
    }
    int n = clip_poly(q, 3, tmp);
    if (n < 3) return;
    for (int i = 0; i < n; i++) to_window(&q[i]);
    for (int i = 1; i + 1 < n; i++) raster_tri(&q[0], &q[i], &q[i + 1], flat, fc);
}

/* ---- lines and points ---- */

static void line_seg(const vtx *a0, const vtx *b0, int flat, const float *fc)
{
    rq_flush();
    vtx a = *a0, b = *b0;
    /* clip against the six planes */
    float t0 = 0, t1 = 1;
    for (int p = 0; p < 6 + C->nuplane; p++) {
        float da = plane(&a, p), db = plane(&b, p);
        if (da < 0 && db < 0) return;
        if (da < 0) {
            float t = da / (da - db);
            if (t > t0) t0 = t;
        } else if (db < 0) {
            float t = da / (da - db);
            if (t < t1) t1 = t;
        }
    }
    if (t0 > t1) return;
    vtx A, B;
    lerp_vtx(&A, &a, &b, t0);
    lerp_vtx(&B, &a, &b, t1);
    to_window(&A);
    to_window(&B);
    if (C->render_mode != GL_RENDER) {
        if (flat) memcpy(A.col, fc, 4 * sizeof *fc), memcpy(B.col, fc, 4 * sizeof *fc);
        vtx ab[2] = { A, B };
        report(C->line_reset ? GL_LINE_RESET_TOKEN : GL_LINE_TOKEN, ab, 2);
        C->line_reset = 0;
        return;
    }
    C->line_reset = 0;
    const texture *t = active_texture();
    int sum = color_sum();
    float dx = B.x - A.x, dy = B.y - A.y;
    int steps = (int)ceilf(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy));
    if (steps < 1) steps = 1;
    int lx0, ly0, lx1, ly1;
    limits(&lx0, &ly0, &lx1, &ly1);
    int wide = (int)(C->line_width + 0.5f);
    if (wide < 1) wide = 1;
    int xmajor = fabsf(dx) >= fabsf(dy);
    for (int i = 0; i < steps; i++) {
        float f = (i + 0.5f) / steps;
        float x = A.x + dx * f, y = A.y + dy * f;
        float c[8];
        for (int j = 0; j < 7; j++) c[j] = flat ? fc[j] : A.col[j] + (B.col[j] - A.col[j]) * f;
        float z = A.z + (B.z - A.z) * f;
        float iq = 1 / (A.q + (B.q - A.q) * f), iq1 = 1 / (A.q1 + (B.q1 - A.q1) * f);
        float u0[4] = { (A.s + (B.s - A.s) * f) * iq, (A.t + (B.t - A.t) * f) * iq, (A.r + (B.r - A.r) * f) * iq, 1 };
        float u1[4] = { (A.s1 + (B.s1 - A.s1) * f) * iq1, (A.t1 + (B.t1 - A.t1) * f) * iq1,
                        (A.r1 + (B.r1 - A.r1) * f) * iq1, 1 };
        float fog = A.fog + (B.fog - A.fog) * f;
        if (C->line_stipple_on) {
            int bit = (C->stipple_count++ / C->stipple_factor) & 15;
            if (!(C->stipple_pattern >> bit & 1)) continue;
        }
        for (int k = 0; k < wide; k++) {
            int px = (int)floorf(x), py = (int)floorf(y);
            if (xmajor) py += k - (wide - 1) / 2;
            else px += k - (wide - 1) / 2;
            if (px < lx0 || py < ly0 || px >= lx1 || py >= ly1) continue;
            float cc[4] = { c[0], c[1], c[2], c[3] };
            fragment(px, py, z, cc, t, u0, fog, u1, sum ? c + 4 : NULL);
        }
    }
}

static void point(const vtx *v0)
{
    rq_flush();
    vtx v = *v0;
    for (int p = 0; p < 6 + C->nuplane; p++)
        if (plane(&v, p) < 0) return;
    to_window(&v);
    if (C->render_mode != GL_RENDER) {
        report(GL_POINT_TOKEN, &v, 1);
        return;
    }
    const texture *t = active_texture();
    int sum = color_sum();
    float fsize = v.psize > 0 ? v.psize : C->point_size;
    int size = (int)(fsize + 0.5f);
    if (size < 1) size = 1;
    int lx0, ly0, lx1, ly1;
    limits(&lx0, &ly0, &lx1, &ly1);
    int x0 = (int)floorf(v.x - (size - 1) * 0.5f), y0 = (int)floorf(v.y - (size - 1) * 0.5f);
    for (int y = y0; y < y0 + size; y++)
        for (int x = x0; x < x0 + size; x++) {
            if (x < lx0 || y < ly0 || x >= lx1 || y >= ly1) continue;
            float c[4] = { v.col[0], v.col[1], v.col[2], v.col[3] };
            float u0[4] = { v.s / v.q, v.t / v.q, v.r / v.q, 1 }, u1[4] = { v.s1 / v.q1, v.t1 / v.q1, v.r1 / v.q1, 1 };
            fragment(x, y, v.z, c, t, u0, v.fog, u1, sum ? v.col + 4 : NULL);
        }
}

/* glEnd: the vertices gathered since glBegin, as the primitive */
static void flush_prim(void)
{
    vtx *v = C->vb;
    int n = C->nvb;
    int flat = C->shade == GL_FLAT;
    C->stipple_count = 0, C->line_reset = 1;
    C->use_edges = C->prim == GL_TRIANGLES || C->prim == GL_QUADS || C->prim == GL_POLYGON;
    rq_begin();
    double t0 = RS.on ? rq_now() - RS.rows - RS.wait : 0;
    switch (C->prim) {
    case GL_POINTS:
        for (int i = 0; i < n; i++) point(&v[i]);
        break;
    case GL_LINES:
        for (int i = 0; i + 1 < n; i += 2) {
            C->stipple_count = 0, C->line_reset = 1;
            line_seg(&v[i], &v[i + 1], flat, v[i + 1].col);
        }
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (int i = 0; i + 1 < n; i++) line_seg(&v[i], &v[i + 1], flat, v[i + 1].col);
        if (C->prim == GL_LINE_LOOP && n > 2) line_seg(&v[n - 1], &v[0], flat, v[0].col);
        break;
    case GL_TRIANGLES:
        for (int i = 0; i + 2 < n; i += 3) draw_tri(&v[i], &v[i + 1], &v[i + 2], &v[i + 2]);
        break;
    case GL_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < n; i++) {
            if (i & 1) draw_tri(&v[i + 1], &v[i], &v[i + 2], &v[i + 2]);
            else draw_tri(&v[i], &v[i + 1], &v[i + 2], &v[i + 2]);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (int i = 1; i + 1 < n; i++) draw_tri(&v[0], &v[i], &v[i + 1], &v[i + 1]);
        break;
    case GL_QUADS:
        for (int i = 0; i + 3 < n; i += 4) {
            if (C->poly_mode[0] == GL_LINE || C->poly_mode[1] == GL_LINE) {
                /* the outline, not the diagonal */
                float fc[8];
                memcpy(fc, v[i + 3].col, sizeof fc);
                C->stipple_count = 0, C->line_reset = 1;
                for (int k = 0; k < 4; k++)
                    if (v[i + k].edge) line_seg(&v[i + k], &v[i + (k + 1) % 4], flat, fc);
                continue;
            }
            draw_tri(&v[i], &v[i + 1], &v[i + 2], &v[i + 3]);
            draw_tri(&v[i], &v[i + 2], &v[i + 3], &v[i + 3]);
        }
        break;
    case GL_QUAD_STRIP:
        for (int i = 0; i + 3 < n; i += 2) {
            draw_tri(&v[i], &v[i + 1], &v[i + 3], &v[i + 3]);
            draw_tri(&v[i], &v[i + 3], &v[i + 2], &v[i + 3]);
        }
        break;
    case GL_POLYGON:
        if (n >= 3 && (C->poly_mode[0] == GL_LINE || C->poly_mode[1] == GL_LINE)) {
            for (int k = 0; k < n; k++)
                if (v[k].edge) line_seg(&v[k], &v[(k + 1) % n], flat, v[0].col);
            break;
        }
        for (int i = 1; i + 1 < n; i++) draw_tri(&v[0], &v[i], &v[i + 1], &v[0]);
        break;
    }
    rq_end();
    if (RS.on) RS.prims += rq_now() - RS.rows - RS.wait - t0;
    C->nvb = 0;
}

/* ---- display lists: recording ---- */

enum {
    OP_BEGIN = 1, OP_END, OP_VERTEX, OP_COLOR, OP_NORMAL, OP_TEXCOORD, OP_MATRIXMODE, OP_LOADIDENT, OP_LOADMAT,
    OP_MULTMAT, OP_PUSH, OP_POP, OP_ENABLE, OP_DISABLE, OP_BINDTEX, OP_MATERIAL, OP_LIGHT, OP_LIGHTMODEL, OP_SHADE,
    OP_BLENDFUNC, OP_DEPTHFUNC, OP_DEPTHMASK, OP_CALLLIST, OP_FOG, OP_TEXENV, OP_ALPHAFUNC, OP_COLORMAT, OP_CULLFACE,
    OP_FRONTFACE, OP_LINEWIDTH, OP_POINTSIZE, OP_POLYMODE, OP_POLYOFFSET, OP_SCISSOR, OP_VIEWPORT, OP_CLEAR,
    OP_CLEARCOLOR, OP_CLEARDEPTH, OP_COLORMASK, OP_TEXPARAM, OP_RASTERPOS, OP_BITMAP, OP_LISTBASE, OP_DEPTHRANGE,
    OP_HINT, OP_CLIPPLANE, OP_STENCILFUNC, OP_STENCILMASK, OP_STENCILOP, OP_CLEARSTENCIL, OP_ACTIVETEX, OP_MULTITEX,
    OP_TEXGEN, OP_LINESTIPPLE, OP_POLYSTIPPLE, OP_LOGICOP, OP_EDGEFLAG, OP_INDEX, OP_CLEARACCUM, OP_ACCUM,
    OP_INITNAMES, OP_LOADNAME, OP_PUSHNAME, OP_POPNAME, OP_PASSTHROUGH, OP_DRAWPIXELS, OP_COPYPIXELS,
    OP_MAP1, OP_MAP2, OP_MAPGRID1, OP_MAPGRID2, OP_EVALCOORD1, OP_EVALCOORD2, OP_EVALPOINT1, OP_EVALPOINT2,
    OP_EVALMESH1, OP_EVALMESH2, OP_DRAWBUFFER, OP_READBUFFER, OP_PIXELTRANSFER, OP_PIXELMAP, OP_PIXELZOOM,
    OP_BLENDSEP, OP_BLENDEQ, OP_BLENDCOLOR, OP_SECCOLOR, OP_FOGCOORD, OP_WINDOWPOS, OP_POINTPARAM,
};

static glctx *owner(void) { return C->share ? C->share : C; }

/* while a list is compiled, keep the call in it; 1: compile only, so
 * the caller does nothing more */
static int rec(int op, GLenum a, GLenum b, GLenum c, const float *f, int nf, void *data)
{
    if (!C->compiling || C->replaying) return 0;
    dlist *l = &C->build;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        lop *o = realloc(l->ops, (size_t)cap * sizeof *o);
        if (!o) {
            err(GL_OUT_OF_MEMORY);
            return C->compile_mode == GL_COMPILE;
        }
        l->ops = o, l->cap = cap;
    }
    lop *o = &l->ops[l->n++];
    memset(o, 0, sizeof *o);
    o->op = op, o->e[0] = a, o->e[1] = b, o->e[2] = c, o->data = data;
    if (nf) memcpy(o->f, f, (size_t)nf * sizeof *f);
    return C->compile_mode == GL_COMPILE;
}

#define REC0(op) if (rec(op, 0, 0, 0, NULL, 0, NULL)) return
#define RECE(op, a, b, c) if (rec(op, a, b, c, NULL, 0, NULL)) return
#define RECF(op, a, b, f, n) if (rec(op, a, b, 0, f, n, NULL)) return

static dlist *list_find(GLuint name)
{
    glctx *g = owner();
    for (int i = 0; i < g->nlists; i++)
        if (g->lists[i].used && g->lists[i].name == name) return &g->lists[i];
    return NULL;
}

static void list_free(dlist *l)
{
    for (int i = 0; i < l->n; i++) free(l->ops[i].data);
    free(l->ops);
    memset(l, 0, sizeof *l);
}

static void run_list(GLuint name);

/* ---- the calls as they are carried out ---- */

static void x_vertex(float x, float y, float z, float w)
{
    if (!C) return;
    float f[4] = { x, y, z, w };
    RECF(OP_VERTEX, 0, 0, f, 4);
    if (!C->in_begin) return;
    emit(f, C->cur_col, C->cur_nrm, C->cur_tex, C->cur_tex1);
}

static void x_color(float r, float g, float b, float a)
{
    if (!C) return;
    float f[4] = { r, g, b, a };
    RECF(OP_COLOR, 0, 0, f, 4);
    memcpy(C->cur_col, f, sizeof f);
}

static void x_normal(float x, float y, float z)
{
    if (!C) return;
    float f[3] = { x, y, z };
    RECF(OP_NORMAL, 0, 0, f, 3);
    memcpy(C->cur_nrm, f, sizeof f);
}

static void x_texcoord(float s, float t, float r, float q)
{
    if (!C) return;
    float f[4] = { s, t, r, q };
    RECF(OP_TEXCOORD, 0, 0, f, 4);
    memcpy(C->cur_tex, f, sizeof f);
}

/* glMultiTexCoord: unit 0's are glTexCoord's */
static void x_multi_texcoord(GLenum unit, float s, float t, float r, float q)
{
    if (!C) return;
    int u = unit_of(unit);
    if (u < 0) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (u == 0) {
        x_texcoord(s, t, r, q);
        return;
    }
    float f[4] = { s, t, r, q };
    RECF(OP_MULTITEX, 1, 0, f, 4);
    memcpy(C->cur_tex1, f, sizeof f);
}

/* glActiveTextureARB: which unit the texture calls change */
static void x_active_texture(GLenum unit)
{
    if (!C) return;
    RECE(OP_ACTIVETEX, unit, 0, 0);
    int u = unit_of(unit);
    if (u < 0) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (C->in_begin) {
        err(GL_INVALID_OPERATION);
        return;
    }
    if (u != C->active_unit) swap_units(), C->active_unit = u;
}

static void x_client_active_texture(GLenum unit)
{
    if (!C) return;
    int u = unit_of(unit);
    if (u < 0) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (u != C->client_unit) swap_arrays(), C->client_unit = u;
}

static void x_begin(GLenum mode)
{
    if (!C) return;
    RECE(OP_BEGIN, mode, 0, 0);
    if (C->in_begin) {
        err(GL_INVALID_OPERATION);
        return;
    }
    if (mode > GL_POLYGON) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (!C->color) fit();
    C->prim = mode;
    C->nvb = 0;
    C->in_begin = 1;
    C->begin_did = units_in();
    prepare_vertices();
}

static void x_end(void)
{
    if (!C) return;
    REC0(OP_END);
    if (!C->in_begin) {
        err(GL_INVALID_OPERATION);
        return;
    }
    C->in_begin = 0;
    if (C->color) flush_prim();
    C->nvb = 0;
    units_out(C->begin_did);
    C->begin_did = 0;
    C->t1 = NULL;
}

/* ---- evaluators ---- */

/* how many values a point of each map has: COLOR_4, INDEX, NORMAL,
 * TEXTURE_COORD_1..4, VERTEX_3, VERTEX_4 */
static const int map_k[9] = { 4, 1, 3, 1, 2, 3, 4, 3, 4 };
static const float map_default[9][4] = {
    { 1, 1, 1, 1 }, { 1 }, { 0, 0, 1 }, { 0 }, { 0, 0 }, { 0, 0, 0 }, { 0, 0, 0, 1 }, { 0, 0, 0 }, { 0, 0, 0, 1 },
};

/* the Bernstein polynomials of degree order-1 at t, and their derivatives */
static void bernstein(int order, float t, float *b, float *db)
{
    int d = order - 1;
    b[0] = 1;
    for (int deg = 1; deg <= d; deg++) {
        if (deg == d && db) {
            /* b holds degree d-1 now: d (B[i-1] - B[i]) */
            for (int i = 0; i <= d; i++) db[i] = d * ((i > 0 ? b[i - 1] : 0) - (i < d ? b[i] : 0));
        }
        for (int i = deg; i >= 0; i--) b[i] = (i < deg ? (1 - t) * b[i] : 0) + (i > 0 ? t * b[i - 1] : 0);
    }
    if (d == 0 && db) db[0] = 0;
}

static void map1_eval(int m, float u, float *out)
{
    const map1 *p = &C->m1[m];
    int k = map_k[m];
    if (!p->pts) {
        memcpy(out, map_default[m], (size_t)k * sizeof *out);
        return;
    }
    float b[MAX_EVAL_ORDER];
    bernstein(p->order, (u - p->u1) / (p->u2 - p->u1), b, NULL);
    for (int c = 0; c < k; c++) {
        float s = 0;
        for (int i = 0; i < p->order; i++) s += b[i] * p->pts[i * k + c];
        out[c] = s;
    }
}

/* a map2 point and, when du is given, its derivatives along u and v */
static void map2_eval(int m, float u, float v, float *out, float *du, float *dv)
{
    const map2 *p = &C->m2[m];
    int k = map_k[m];
    if (!p->pts) {
        memcpy(out, map_default[m], (size_t)k * sizeof *out);
        if (du) memset(du, 0, (size_t)k * sizeof *du), memset(dv, 0, (size_t)k * sizeof *dv);
        return;
    }
    float bu[MAX_EVAL_ORDER], bv[MAX_EVAL_ORDER], dbu[MAX_EVAL_ORDER], dbv[MAX_EVAL_ORDER];
    float su = 1 / (p->u2 - p->u1), sv = 1 / (p->v2 - p->v1);
    bernstein(p->uorder, (u - p->u1) * su, bu, dbu);
    bernstein(p->vorder, (v - p->v1) * sv, bv, dbv);
    for (int c = 0; c < k; c++) {
        float s = 0, su_ = 0, sv_ = 0;
        for (int i = 0; i < p->uorder; i++)
            for (int j = 0; j < p->vorder; j++) {
                float q = p->pts[(i * p->vorder + j) * k + c];
                s += bu[i] * bv[j] * q;
                su_ += dbu[i] * bv[j] * q;
                sv_ += bu[i] * dbv[j] * q;
            }
        out[c] = s;
        if (du) du[c] = su_ * su, dv[c] = sv_ * sv;
    }
}

static int map_check(GLenum target, GLenum base)
{
    if (target < base || target > base + 8) {
        err(GL_INVALID_ENUM);
        return -1;
    }
    return (int)(target - base);
}

/* control points, packed k values apart */
static void map1_set(GLenum target, float u1, float u2, int order, const float *pts)
{
    int m = map_check(target, 0xD90);
    if (m < 0) return;
    if (u1 == u2 || order < 1 || order > MAX_EVAL_ORDER) {
        err(GL_INVALID_VALUE);
        return;
    }
    int k = map_k[m];
    float *copy = malloc((size_t)order * k * sizeof *copy);
    if (!copy) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    memcpy(copy, pts, (size_t)order * k * sizeof *copy);
    free(C->m1[m].pts);
    C->m1[m] = (map1){ order, u1, u2, copy };
}

static void map2_set(GLenum target, float u1, float u2, int uorder, float v1, float v2, int vorder, const float *pts)
{
    int m = map_check(target, 0xDB0);
    if (m < 0) return;
    if (u1 == u2 || v1 == v2 || uorder < 1 || uorder > MAX_EVAL_ORDER || vorder < 1 || vorder > MAX_EVAL_ORDER) {
        err(GL_INVALID_VALUE);
        return;
    }
    int k = map_k[m];
    size_t n = (size_t)uorder * vorder * k;
    float *copy = malloc(n * sizeof *copy);
    if (!copy) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    memcpy(copy, pts, n * sizeof *copy);
    free(C->m2[m].pts);
    C->m2[m] = (map2){ uorder, vorder, u1, u2, v1, v2, copy };
}

/* glMap1: the points as the caller lays them out, stride values apart */
static void map1_call(GLenum target, double u1, double u2, int stride, int order, const float *pf, const double *pd)
{
    if (!C) return;
    int m = target >= 0xD90 && target <= 0xD98 ? (int)(target - 0xD90) : -1;
    if (m < 0) {
        err(GL_INVALID_ENUM);
        return;
    }
    int k = map_k[m];
    if (stride < k || order < 1 || order > MAX_EVAL_ORDER || u1 == u2 || (!pf && !pd)) {
        err(GL_INVALID_VALUE);
        return;
    }
    float *pts = malloc((size_t)order * k * sizeof *pts);
    if (!pts) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    for (int i = 0; i < order; i++)
        for (int c = 0; c < k; c++) pts[i * k + c] = pf ? pf[i * stride + c] : (float)pd[i * stride + c];
    float f[3] = { (float)u1, (float)u2, (float)order };
    if (C->compiling && !C->replaying) {
        if (rec(OP_MAP1, target, 0, 0, f, 3, pts)) return;
        map1_set(target, f[0], f[1], order, pts);
        return;
    }
    map1_set(target, f[0], f[1], order, pts);
    free(pts);
}

static void map2_call(GLenum target, double u1, double u2, int ustride, int uorder, double v1, double v2, int vstride,
                      int vorder, const float *pf, const double *pd)
{
    if (!C) return;
    int m = target >= 0xDB0 && target <= 0xDB8 ? (int)(target - 0xDB0) : -1;
    if (m < 0) {
        err(GL_INVALID_ENUM);
        return;
    }
    int k = map_k[m];
    if (ustride < k || vstride < k || uorder < 1 || uorder > MAX_EVAL_ORDER || vorder < 1 ||
        vorder > MAX_EVAL_ORDER || u1 == u2 || v1 == v2 || (!pf && !pd)) {
        err(GL_INVALID_VALUE);
        return;
    }
    float *pts = malloc((size_t)uorder * vorder * k * sizeof *pts);
    if (!pts) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    for (int i = 0; i < uorder; i++)
        for (int j = 0; j < vorder; j++)
            for (int c = 0; c < k; c++) {
                size_t at = (size_t)i * ustride + (size_t)j * vstride + c;
                pts[(i * vorder + j) * k + c] = pf ? pf[at] : (float)pd[at];
            }
    float f[6] = { (float)u1, (float)u2, (float)uorder, (float)v1, (float)v2, (float)vorder };
    if (C->compiling && !C->replaying) {
        if (rec(OP_MAP2, target, 0, 0, f, 6, pts)) return;
        map2_set(target, f[0], f[1], uorder, f[3], f[4], vorder, pts);
        return;
    }
    map2_set(target, f[0], f[1], uorder, f[3], f[4], vorder, pts);
    free(pts);
}

static void map_grid1(int n, float u1, float u2)
{
    if (!C) return;
    float f[3] = { (float)n, u1, u2 };
    RECF(OP_MAPGRID1, 0, 0, f, 3);
    if (n < 1) {
        err(GL_INVALID_VALUE);
        return;
    }
    C->grid1_n = n, C->grid1[0] = u1, C->grid1[1] = u2;
}

static void map_grid2(int un, float u1, float u2, int vn, float v1, float v2)
{
    if (!C) return;
    float f[6] = { (float)un, u1, u2, (float)vn, v1, v2 };
    RECF(OP_MAPGRID2, 0, 0, f, 6);
    if (un < 1 || vn < 1) {
        err(GL_INVALID_VALUE);
        return;
    }
    C->grid2_un = un, C->grid2_vn = vn;
    C->grid2[0] = u1, C->grid2[1] = u2, C->grid2[2] = v1, C->grid2[3] = v2;
}

/* the evaluated values are issued as glColor, glNormal and so on would
 * be, then the current values go back to what they were */
typedef struct {
    float col[4], nrm[3], tex[4], index;
} current_save;

static void save_current(current_save *s)
{
    memcpy(s->col, C->cur_col, sizeof s->col);
    memcpy(s->nrm, C->cur_nrm, sizeof s->nrm);
    memcpy(s->tex, C->cur_tex, sizeof s->tex);
    s->index = C->cur_index;
}

static void restore_current(const current_save *s)
{
    memcpy(C->cur_col, s->col, sizeof s->col);
    memcpy(C->cur_nrm, s->nrm, sizeof s->nrm);
    memcpy(C->cur_tex, s->tex, sizeof s->tex);
    C->cur_index = s->index;
}

/* the texture map to use: the one with the most coordinates that is on */
static int tex_map(const int *on)
{
    for (int m = 6; m >= 3; m--)
        if (on[m]) return m;
    return -1;
}

static void set_tex(int m, const float *t)
{
    float q[4] = { 0, 0, 0, 1 };
    for (int i = 0; i < map_k[m]; i++) q[i] = t[i];
    memcpy(C->cur_tex, q, sizeof q);
}

static void eval_coord1(float u)
{
    if (!C) return;
    RECF(OP_EVALCOORD1, 0, 0, &u, 1);
    current_save sv;
    save_current(&sv);
    float o[4];
    if (C->m1_on[1]) map1_eval(1, u, o), C->cur_index = o[0];
    if (C->m1_on[0]) map1_eval(0, u, C->cur_col);
    if (C->m1_on[2]) map1_eval(2, u, C->cur_nrm);
    int t = tex_map(C->m1_on);
    if (t >= 0) map1_eval(t, u, o), set_tex(t, o);
    int vm = C->m1_on[8] ? 8 : C->m1_on[7] ? 7 : -1;
    if (vm >= 0) {
        float p[4] = { 0, 0, 0, 1 };
        map1_eval(vm, u, p);
        C->replaying++;
        x_vertex(p[0], p[1], p[2], p[3]);
        C->replaying--;
    }
    restore_current(&sv);
}

static void eval_coord2(float u, float v)
{
    if (!C) return;
    float f[2] = { u, v };
    RECF(OP_EVALCOORD2, 0, 0, f, 2);
    current_save sv;
    save_current(&sv);
    float o[4];
    if (C->m2_on[1]) map2_eval(1, u, v, o, NULL, NULL), C->cur_index = o[0];
    if (C->m2_on[0]) map2_eval(0, u, v, C->cur_col, NULL, NULL);
    int t = tex_map(C->m2_on);
    if (t >= 0) map2_eval(t, u, v, o, NULL, NULL), set_tex(t, o);
    int vm = C->m2_on[8] ? 8 : C->m2_on[7] ? 7 : -1;
    float p[4] = { 0, 0, 0, 1 }, du[4] = { 0, 0, 0, 0 }, dv[4] = { 0, 0, 0, 0 };
    if (vm >= 0) map2_eval(vm, u, v, p, du, dv);
    if (vm >= 0 && C->auto_normal) {
        /* the surface's normal: dP/du x dP/dv, through the divide by w */
        float a[3], b[3];
        for (int i = 0; i < 3; i++) {
            if (vm == 8 && p[3] != 0) {
                a[i] = (du[i] * p[3] - p[i] * du[3]) / (p[3] * p[3]);
                b[i] = (dv[i] * p[3] - p[i] * dv[3]) / (p[3] * p[3]);
            } else
                a[i] = du[i], b[i] = dv[i];
        }
        float n[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
        float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0)
            for (int i = 0; i < 3; i++) n[i] /= l;
        memcpy(C->cur_nrm, n, sizeof n);
    } else if (C->m2_on[2])
        map2_eval(2, u, v, C->cur_nrm, NULL, NULL);
    if (vm >= 0) {
        C->replaying++;
        x_vertex(p[0], p[1], p[2], p[3]);
        C->replaying--;
    }
    restore_current(&sv);
}

static float grid_at(float a, float b, int n, int i) { return i == n ? b : a + (b - a) * i / n; }

static void eval_point1(int i)
{
    if (!C) return;
    RECE(OP_EVALPOINT1, (GLenum)i, 0, 0);
    C->replaying++;
    eval_coord1(grid_at(C->grid1[0], C->grid1[1], C->grid1_n, i));
    C->replaying--;
}

static void eval_point2(int i, int j)
{
    if (!C) return;
    RECE(OP_EVALPOINT2, (GLenum)i, (GLenum)j, 0);
    C->replaying++;
    eval_coord2(grid_at(C->grid2[0], C->grid2[1], C->grid2_un, i), grid_at(C->grid2[2], C->grid2[3], C->grid2_vn, j));
    C->replaying--;
}

static void eval_mesh1(GLenum mode, int i1, int i2)
{
    if (!C) return;
    float f[2] = { (float)i1, (float)i2 };
    RECF(OP_EVALMESH1, mode, 0, f, 2);
    if (mode != GL_POINT && mode != GL_LINE) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (C->in_begin) {
        err(GL_INVALID_OPERATION);
        return;
    }
    C->replaying++;
    x_begin(mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP);
    for (int i = i1; i <= i2; i++) eval_coord1(grid_at(C->grid1[0], C->grid1[1], C->grid1_n, i));
    x_end();
    C->replaying--;
}

static void eval_mesh2(GLenum mode, int i1, int i2, int j1, int j2)
{
    if (!C) return;
    float f[4] = { (float)i1, (float)i2, (float)j1, (float)j2 };
    RECF(OP_EVALMESH2, mode, 0, f, 4);
    if (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (C->in_begin) {
        err(GL_INVALID_OPERATION);
        return;
    }
    float u1 = C->grid2[0], u2 = C->grid2[1], v1 = C->grid2[2], v2 = C->grid2[3];
    int un = C->grid2_un, vn = C->grid2_vn;
    C->replaying++;
    if (mode == GL_POINT) {
        x_begin(GL_POINTS);
        for (int j = j1; j <= j2; j++)
            for (int i = i1; i <= i2; i++) eval_coord2(grid_at(u1, u2, un, i), grid_at(v1, v2, vn, j));
        x_end();
    } else if (mode == GL_LINE) {
        for (int j = j1; j <= j2; j++) {
            x_begin(GL_LINE_STRIP);
            for (int i = i1; i <= i2; i++) eval_coord2(grid_at(u1, u2, un, i), grid_at(v1, v2, vn, j));
            x_end();
        }
        for (int i = i1; i <= i2; i++) {
            x_begin(GL_LINE_STRIP);
            for (int j = j1; j <= j2; j++) eval_coord2(grid_at(u1, u2, un, i), grid_at(v1, v2, vn, j));
            x_end();
        }
    } else
        for (int j = j1; j < j2; j++) {
            x_begin(GL_QUAD_STRIP);
            for (int i = i1; i <= i2; i++) {
                eval_coord2(grid_at(u1, u2, un, i), grid_at(v1, v2, vn, j + 1));
                eval_coord2(grid_at(u1, u2, un, i), grid_at(v1, v2, vn, j));
            }
            x_end();
        }
    C->replaying--;
}

/* glGetMap: the points, the order or the domain */
static int get_map(GLenum target, GLenum q, double *o)
{
    if (!C) return 0;
    int one = target >= 0xD90 && target <= 0xD98, two = target >= 0xDB0 && target <= 0xDB8;
    if ((!one && !two) || q < 0xA00 || q > 0xA02) {
        err(GL_INVALID_ENUM);
        return 0;
    }
    int m = (int)(target - (one ? 0xD90 : 0xDB0)), k = map_k[m];
    if (one) {
        const map1 *p = &C->m1[m];
        if (q == 0xA01) return o[0] = p->order, 1;
        if (q == 0xA02) return o[0] = p->u1, o[1] = p->u2, 2;
        for (int i = 0; i < p->order * k; i++) o[i] = p->pts ? p->pts[i] : map_default[m][i % k];
        return p->order * k;
    }
    const map2 *p = &C->m2[m];
    if (q == 0xA01) return o[0] = p->uorder, o[1] = p->vorder, 2;
    if (q == 0xA02) return o[0] = p->u1, o[1] = p->u2, o[2] = p->v1, o[3] = p->v2, 4;
    for (int i = 0; i < p->uorder * p->vorder * k; i++) o[i] = p->pts ? p->pts[i] : map_default[m][i % k];
    return p->uorder * p->vorder * k;
}

static void x_matrix_mode(GLenum m)
{
    if (!C) return;
    RECE(OP_MATRIXMODE, m, 0, 0);
    if (m != GL_MODELVIEW && m != GL_PROJECTION && m != GL_TEXTURE) {
        err(GL_INVALID_ENUM);
        return;
    }
    C->mode = m;
}

static void x_load_identity(void)
{
    if (!C) return;
    REC0(OP_LOADIDENT);
    m_ident(top());
    changed();
}

static void x_load_matrix(const float *m)
{
    if (!C) return;
    RECF(OP_LOADMAT, 0, 0, m, 16);
    memcpy(top()->m, m, 16 * sizeof *m);
    changed();
}

static void x_mult_matrix(const float *m)
{
    if (!C) return;
    RECF(OP_MULTMAT, 0, 0, m, 16);
    mat4 b;
    memcpy(b.m, m, sizeof b.m);
    m_mul(top(), top(), &b);
    changed();
}

static void x_push(void)
{
    if (!C) return;
    REC0(OP_PUSH);
    int *n = C->mode == GL_PROJECTION ? &C->npr : C->mode == GL_TEXTURE ? &C->ntx : &C->nmv;
    mat4 *s = C->mode == GL_PROJECTION ? C->pr : C->mode == GL_TEXTURE ? C->tx : C->mv;
    int max = C->mode == GL_MODELVIEW ? STACK_MV : STACK_OTHER;
    if (*n >= max) {
        err(GL_STACK_OVERFLOW);
        return;
    }
    s[*n] = s[*n - 1];
    (*n)++;
}

static void x_pop(void)
{
    if (!C) return;
    REC0(OP_POP);
    int *n = C->mode == GL_PROJECTION ? &C->npr : C->mode == GL_TEXTURE ? &C->ntx : &C->nmv;
    if (*n <= 1) {
        err(GL_STACK_UNDERFLOW);
        return;
    }
    (*n)--;
    changed();
}

static int *cap_flag(GLenum cap)
{
    switch (cap) {
    case GL_DEPTH_TEST: return &C->depth_test;
    case GL_STENCIL_TEST: return &C->stencil_test;
    case GL_BLEND: return &C->blend;
    case GL_CULL_FACE: return &C->cull;
    case GL_TEXTURE_2D: return &C->tex2d;
    case 0xDE0: return &C->tex1d;               /* GL_TEXTURE_1D */
    case 0x806F: return &C->tex3d;              /* GL_TEXTURE_3D */
    case 0x8513: return &C->texcube;            /* GL_TEXTURE_CUBE_MAP */
    case 0xC60: case 0xC61: case 0xC62: case 0xC63: return &C->gen.on[cap - 0xC60];  /* TEXTURE_GEN_S..Q */
    case GL_LINE_STIPPLE: return &C->line_stipple_on;
    case 0xB42: return &C->poly_stipple_on;     /* GL_POLYGON_STIPPLE */
    case 0xBF2: return &C->logic_on;            /* GL_COLOR_LOGIC_OP */
    case 0xBF1: return &C->index_logic_on;      /* GL_LOGIC_OP: colour index only, kept for glIsEnabled */
    case 0xD80: return &C->auto_normal;         /* GL_AUTO_NORMAL */
    case GL_ALPHA_TEST: return &C->alpha_test;
    case GL_FOG: return &C->fog;
    case GL_LIGHTING: return &C->lighting;
    case GL_COLOR_MATERIAL: return &C->color_material;
    case GL_NORMALIZE: return &C->normalize;
    case 0x803A: return &C->rescale_normal;    /* RESCALE_NORMAL */
    case 0x8458: return &C->color_sum_on;      /* COLOR_SUM */
    case GL_SCISSOR_TEST: return &C->scissor_test;
    case GL_POLYGON_OFFSET_FILL: return &C->poly_offset_fill;
    }
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + MAX_LIGHTS) return &C->lights[cap - GL_LIGHT0].on;
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6) return &C->clip_on[cap - GL_CLIP_PLANE0];
    if (cap >= 0xD90 && cap <= 0xD98) return &C->m1_on[cap - 0xD90];     /* GL_MAP1_* */
    if (cap >= 0xDB0 && cap <= 0xDB8) return &C->m2_on[cap - 0xDB0];     /* GL_MAP2_* */
    return NULL;
}

/* caps that are accepted and do nothing here */
static int quiet_cap(GLenum cap)
{
    switch (cap) {
    case GL_DITHER: case GL_LINE_SMOOTH: case GL_POLYGON_SMOOTH:
    case GL_POLYGON_OFFSET_LINE: case GL_POLYGON_OFFSET_POINT: case 0xB10 /* POINT_SMOOTH */:
    case 0x809D /* MULTISAMPLE */:
        return 1;
    }
    return 0;
}

static void x_enable(GLenum cap, int on)
{
    if (!C) return;
    RECE(on ? OP_ENABLE : OP_DISABLE, cap, 0, 0);
    int *f = cap_flag(cap);
    if (f) *f = on;
    else if (!quiet_cap(cap)) err(GL_INVALID_ENUM);
}

static void x_bind_texture(GLenum target, GLuint name)
{
    if (!C) return;
    RECE(OP_BINDTEX, target, name, 0);
    if (target != GL_TEXTURE_2D && target != 0xDE0 && target != 0x806F && target != 0x8513) {
        err(GL_INVALID_ENUM);
        return;
    }
    texture *t = NULL;
    if (name && !(t = tex_find(name, 1))) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    if (t) {
        /* a texture is of the kind it was first bound as */
        if (t->target && t->target != target) {
            err(GL_INVALID_OPERATION);
            return;
        }
        t->target = target, t->one_d = target == 0xDE0;
    }
    glctx *g = owner();
    if (name >= g->next_tex) g->next_tex = name + 1;
    if (target == 0xDE0) C->bound1d = name;
    else if (target == 0x806F) C->bound3d = name;
    else if (target == 0x8513) C->boundcube = name;
    else C->bound = name;
}

static void x_material(GLenum face, GLenum pname, const float *v)
{
    if (!C) return;
    RECF(OP_MATERIAL, face, pname, v, 4);
    for (int f = 0; f < 2; f++) {
        if (face == GL_FRONT && f == 1) continue;
        if (face == GL_BACK && f == 0) continue;
        material *m = &C->mat[f];
        switch (pname) {
        case GL_AMBIENT: memcpy(m->ambient, v, 16); break;
        case GL_DIFFUSE: memcpy(m->diffuse, v, 16); break;
        case GL_SPECULAR: memcpy(m->specular, v, 16); break;
        case GL_EMISSION: memcpy(m->emission, v, 16); break;
        case GL_SHININESS: m->shininess = v[0] < 0 ? 0 : v[0] > 128 ? 128 : v[0]; break;
        case GL_AMBIENT_AND_DIFFUSE: memcpy(m->ambient, v, 16), memcpy(m->diffuse, v, 16); break;
        default: err(GL_INVALID_ENUM); return;
        }
    }
}

static void x_light(GLenum li, GLenum pname, const float *v)
{
    if (!C) return;
    RECF(OP_LIGHT, li, pname, v, 4);
    if (li < GL_LIGHT0 || li >= GL_LIGHT0 + MAX_LIGHTS) {
        err(GL_INVALID_ENUM);
        return;
    }
    light *l = &C->lights[li - GL_LIGHT0];
    const mat4 *mv = &C->mv[C->nmv - 1];
    switch (pname) {
    case GL_AMBIENT: memcpy(l->ambient, v, 16); break;
    case GL_DIFFUSE: memcpy(l->diffuse, v, 16); break;
    case GL_SPECULAR: memcpy(l->specular, v, 16); break;
    case GL_POSITION: m_apply(mv, v, l->position); break;      /* kept in eye coordinates */
    case GL_SPOT_DIRECTION: {
        float d[4] = { v[0], v[1], v[2], 0 }, e[4];
        m_apply(mv, d, e);
        memcpy(l->spot_dir, e, 12);
        break;
    }
    case GL_SPOT_EXPONENT: l->spot_exp = v[0]; break;
    case GL_SPOT_CUTOFF: l->spot_cut = v[0]; break;
    case GL_CONSTANT_ATTENUATION: l->att[0] = v[0]; break;
    case GL_LINEAR_ATTENUATION: l->att[1] = v[0]; break;
    case GL_QUADRATIC_ATTENUATION: l->att[2] = v[0]; break;
    default: err(GL_INVALID_ENUM);
    }
}

static void x_light_model(GLenum pname, const float *v)
{
    if (!C) return;
    RECF(OP_LIGHTMODEL, pname, 0, v, 4);
    switch (pname) {
    case GL_LIGHT_MODEL_AMBIENT: memcpy(C->light_ambient, v, 16); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: C->local_viewer = v[0] != 0; break;
    case GL_LIGHT_MODEL_TWO_SIDE: C->two_side = v[0] != 0; break;
    case 0x81F8:                        /* LIGHT_MODEL_COLOR_CONTROL */
        if (v[0] != 0x81F9 && v[0] != 0x81FA) {
            err(GL_INVALID_ENUM);
            return;
        }
        C->light_color_ctl = (GLenum)v[0];
        break;
    default: err(GL_INVALID_ENUM);
    }
}

static void x_fog(GLenum pname, const float *v)
{
    if (!C) return;
    RECF(OP_FOG, pname, 0, v, 4);
    switch (pname) {
    case GL_FOG_MODE: C->fog_mode = (GLenum)v[0]; break;
    case GL_FOG_DENSITY: C->fog_density = v[0]; break;
    case GL_FOG_START: C->fog_start = v[0]; break;
    case GL_FOG_END: C->fog_end = v[0]; break;
    case GL_FOG_COLOR: memcpy(C->fog_color, v, 16); break;
    case 0xB61: break;                  /* FOG_INDEX */
    case 0x8450:                        /* FOG_COORDINATE_SOURCE */
        if (v[0] != 0x8451 && v[0] != 0x8452) {
            err(GL_INVALID_ENUM);
            return;
        }
        C->fog_src = (GLenum)v[0];
        break;
    default: err(GL_INVALID_ENUM);
    }
}

static int comb_fn_ok(GLenum f, int alpha)
{
    if (f == GL_REPLACE || f == GL_MODULATE || f == 0x0104 || f == 0x8574 || f == 0x8575 || f == 0x84E7) return 1;
    return !alpha && (f == 0x86AE || f == 0x86AF || f == 0x8740 || f == 0x8741);    /* DOT3 */
}

/* a parameter of GL_COMBINE; 0 when pname is not one */
static int comb_param(combine *cb, GLenum pname, const float *v)
{
    GLenum e = (GLenum)v[0];
    if (pname == 0x8571 || pname == 0x8572) {   /* COMBINE_RGB, COMBINE_ALPHA */
        if (!comb_fn_ok(e, pname == 0x8572)) err(GL_INVALID_ENUM);
        else *(pname == 0x8571 ? &cb->rgb : &cb->alpha) = e;
        return 1;
    }
    if (pname == 0x8573 || pname == 0xD1C) {   /* RGB_SCALE, ALPHA_SCALE */
        if (v[0] != 1 && v[0] != 2 && v[0] != 4) err(GL_INVALID_VALUE);
        else *(pname == 0x8573 ? &cb->scale_rgb : &cb->scale_a) = v[0];
        return 1;
    }
    int i = pname >= 0x8580 && pname <= 0x8582 ? (int)(pname - 0x8580)          /* SOURCE0..2_RGB */
            : pname >= 0x8588 && pname <= 0x858A ? 3 + (int)(pname - 0x8588)    /* SOURCE0..2_ALPHA */
            : -1;
    if (i >= 0) {
        if (e != 0x1702 && e != 0x8576 && e != 0x8577 && e != 0x8578 && e != 0x84C0 && e != 0x84C1) err(GL_INVALID_ENUM);
        else cb->src[i] = e;
        return 1;
    }
    i = pname >= 0x8590 && pname <= 0x8592 ? (int)(pname - 0x8590)              /* OPERAND0..2_RGB */
        : pname >= 0x8598 && pname <= 0x859A ? 3 + (int)(pname - 0x8598)        /* OPERAND0..2_ALPHA */
        : -1;
    if (i >= 0) {
        if (e < 0x300 || e > 0x303 || (i >= 3 && e < 0x302)) err(GL_INVALID_ENUM);
        else cb->op[i] = e;
        return 1;
    }
    return 0;
}

static float comb_get(const combine *cb, GLenum p, int *ok)
{
    *ok = 1;
    switch (p) {
    case 0x8571: return (float)cb->rgb;
    case 0x8572: return (float)cb->alpha;
    case 0x8573: return cb->scale_rgb;
    case 0xD1C: return cb->scale_a;
    }
    if (p >= 0x8580 && p <= 0x8582) return (float)cb->src[p - 0x8580];
    if (p >= 0x8588 && p <= 0x858A) return (float)cb->src[3 + p - 0x8588];
    if (p >= 0x8590 && p <= 0x8592) return (float)cb->op[p - 0x8590];
    if (p >= 0x8598 && p <= 0x859A) return (float)cb->op[3 + p - 0x8598];
    *ok = 0;
    return 0;
}

static void x_tex_env(GLenum pname, const float *v)
{
    if (!C) return;
    RECF(OP_TEXENV, pname, 0, v, 4);
    if (pname == GL_TEXTURE_ENV_MODE) C->env_mode = (GLenum)v[0];
    else if (pname == GL_TEXTURE_ENV_COLOR) memcpy(C->env_color, v, 16);
    else if (pname == 0x8501) C->env_lod_bias = v[0];  /* TEXTURE_LOD_BIAS of TEXTURE_FILTER_CONTROL */
    else if (!comb_param(&C->comb, pname, v)) err(GL_INVALID_ENUM);
}

static int wrap_mode_ok(GLenum e)
{
    return e == GL_REPEAT || e == GL_CLAMP || e == 0x812F /* CLAMP_TO_EDGE */ || e == 0x812D /* CLAMP_TO_BORDER */ ||
           e == 0x8370 /* MIRRORED_REPEAT */;
}

/* v: one value, four for the border colour */
static void x_tex_param(GLenum target, GLenum pname, const float *v)
{
    rq_flush();
    if (!C) return;
    RECF(OP_TEXPARAM, target, pname, v, pname == 0x1004 ? 4 : 1);
    texture *t = target_tex(target);
    if (!t) {
        err(GL_INVALID_ENUM);
        return;
    }
    GLenum e = (GLenum)v[0];
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR && !mipmapped(e)) goto bad_enum;
        t->min = e;
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR) goto bad_enum;
        t->mag = e;
        break;
    case GL_TEXTURE_WRAP_S:
        if (!wrap_mode_ok(e)) goto bad_enum;
        t->wrap_s = e;
        break;
    case GL_TEXTURE_WRAP_T:
        if (!wrap_mode_ok(e)) goto bad_enum;
        t->wrap_t = e;
        break;
    case 0x8072:                        /* TEXTURE_WRAP_R */
        if (!wrap_mode_ok(e)) goto bad_enum;
        t->wrap_r = e;
        break;
    case 0x884C:                        /* TEXTURE_COMPARE_MODE: NONE or COMPARE_R_TO_TEXTURE */
        if (e != 0 && e != 0x884E) goto bad_enum;
        t->cmp_mode = e;
        break;
    case 0x884D:                        /* TEXTURE_COMPARE_FUNC: any of the eight (EXT_shadow_funcs) */
        if (e < GL_NEVER || e > GL_ALWAYS) goto bad_enum;
        t->cmp_func = e;
        break;
    case 0x884B:                        /* DEPTH_TEXTURE_MODE: LUMINANCE, INTENSITY, ALPHA */
        if (e != 0x1909 && e != 0x8049 && e != 0x1906) goto bad_enum;
        t->depth_mode = e;
        break;
    case GL_GENERATE_MIPMAP: t->gen_mipmap = v[0] != 0; break;
    case 0x1004:                        /* BORDER_COLOR */
        for (int i = 0; i < 4; i++) t->border[i] = clamp01(v[i]);
        t->border_px = pack4(t->border);
        break;
    case 0x813C:                        /* BASE_LEVEL */
    case 0x813D:                        /* MAX_LEVEL */
        if (v[0] < 0) {
            err(GL_INVALID_VALUE);
            return;
        }
        if (pname == 0x813C) t->base = (int)v[0];
        else t->max_level = v[0] > 1000 ? 1000 : (int)v[0];
        break;
    case 0x813A: t->min_lod = v[0]; break;      /* MIN_LOD */
    case 0x813B: t->max_lod = v[0]; break;      /* MAX_LOD */
    case 0x8501: t->lod_bias = v[0]; break;     /* LOD_BIAS (1.4) */
    case 0x8066: case 0x84FE: break;    /* PRIORITY; MAX_ANISOTROPY_EXT: one sample is all there is */
    default:
    bad_enum:
        err(GL_INVALID_ENUM);
    }
}

static void x_viewport(int x, int y, int w, int h)
{
    if (!C) return;
    float f[4] = { (float)x, (float)y, (float)w, (float)h };
    RECF(OP_VIEWPORT, 0, 0, f, 4);
    if (w < 0 || h < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    C->vx = x, C->vy = y, C->vw = w, C->vh = h;
}

static void x_scissor(int x, int y, int w, int h)
{
    if (!C) return;
    float f[4] = { (float)x, (float)y, (float)w, (float)h };
    RECF(OP_SCISSOR, 0, 0, f, 4);
    C->scissor[0] = x, C->scissor[1] = y, C->scissor[2] = w, C->scissor[3] = h;
}

/* the accumulation buffer, made on first use at the window's size */
static float *accum_buffer(void)
{
    if (!C->accum && C->color) {
        C->accum = calloc((size_t)C->w * C->h * 4, sizeof(float));
        if (!C->accum) err(GL_OUT_OF_MEMORY);
    }
    return C->accum;
}

static void x_clear_now(GLbitfield mask);

static void x_clear(GLbitfield mask)
{
    rq_flush();
    double t0 = RS.on ? rq_now() : 0;
    x_clear_now(mask);
    if (RS.on) RS.clear += rq_now() - t0;
}

static void x_clear_now(GLbitfield mask)
{
    if (!C) return;
    RECE(OP_CLEAR, mask, 0, 0);
    if (C->render_mode != GL_RENDER) return;     /* selection and feedback draw nothing */
    fit();
    if (!C->color) return;
    int x0, y0, x1, y1;
    limits(&x0, &y0, &x1, &y1);
    if (mask & GL_COLOR_BUFFER_BIT) {
        uint32_t p = pack4(C->clear_color);
        uint32_t keep = (C->color_mask[0] ? 0 : 0xff0000u) | (C->color_mask[1] ? 0 : 0xff00u) |
                        (C->color_mask[2] ? 0 : 0xffu) | (C->color_mask[3] ? 0 : 0xff000000u);
        for (int y = y0; y < y1; y++) {
            uint32_t *row = C->color + (size_t)y * C->w;
            if (!keep)
                for (int x = x0; x < x1; x++) row[x] = p;
            else
                for (int x = x0; x < x1; x++) row[x] = (p & ~keep) | (row[x] & keep);
        }
    }
    if ((mask & GL_DEPTH_BUFFER_BIT) && C->depth_write) {
        uint32_t d = zfix(C->clear_depth);
        for (int y = y0; y < y1; y++) {
            uint32_t *row = C->depth + (size_t)y * C->w;
            for (int x = x0; x < x1; x++) row[x] = d;
        }
    }
    if ((mask & GL_STENCIL_BUFFER_BIT) && (C->stencil_write & 0xff)) {
        unsigned w = C->stencil_write & 0xff, v = (unsigned)C->clear_stencil & w;
        for (int y = y0; y < y1; y++) {
            uint8_t *row = C->stencil + (size_t)y * C->w;
            for (int x = x0; x < x1; x++) row[x] = (uint8_t)((row[x] & ~w) | v);
        }
    }
    if ((mask & GL_ACCUM_BUFFER_BIT) && accum_buffer()) {
        for (int y = y0; y < y1; y++) {
            float *row = C->accum + (size_t)y * C->w * 4;
            for (int x = x0; x < x1; x++) memcpy(row + 4 * x, C->clear_accum, sizeof C->clear_accum);
        }
    }
}

/* the raster position: a point through the pipeline, kept in window
 * coordinates */
static void x_raster_pos(float x, float y, float z, float w)
{
    if (!C) return;
    float f[4] = { x, y, z, w };
    RECF(OP_RASTERPOS, 0, 0, f, 4);
    float eye[4], clip[4];
    m_apply(&C->mv[C->nmv - 1], f, eye);
    m_apply(&C->pr[C->npr - 1], eye, clip);
    C->raster_valid = 1;
    for (int i = 0; i < 3; i++)
        if (clip[i] < -clip[3] || clip[i] > clip[3]) C->raster_valid = 0;
    if (!C->raster_valid) return;
    float iw = 1.0f / clip[3];
    C->raster[0] = C->vx + (clip[0] * iw + 1) * 0.5f * C->vw;
    C->raster[1] = C->vy + (clip[1] * iw + 1) * 0.5f * C->vh;
    C->raster[2] = C->zn + (C->zf - C->zn) * (clip[2] * iw * 0.5f + 0.5f);
    C->raster[3] = clip[3];
    if (C->lighting) {
        float lc[8];
        lit(eye, C->cur_nrm, C->cur_col, lc);
        memcpy(C->raster_col, lc, sizeof C->raster_col);
    }
    else memcpy(C->raster_col, C->cur_col, sizeof C->raster_col);
}

/* 1.4 (ARB_window_pos): the raster position straight in window
 * coordinates, valid, with the current colour as it is */
static void x_window_pos(float x, float y, float z)
{
    if (!C) return;
    float f[3] = { x, y, z };
    RECF(OP_WINDOWPOS, 0, 0, f, 3);
    C->raster[0] = x, C->raster[1] = y;
    C->raster[2] = C->zn + (C->zf - C->zn) * clamp01(z);
    C->raster[3] = 1;
    C->raster_valid = 1;
    memcpy(C->raster_col, C->cur_col, sizeof C->raster_col);
}

static void x_secondary_color(float r, float g, float b)
{
    if (!C) return;
    float f[3] = { r, g, b };
    RECF(OP_SECCOLOR, 0, 0, f, 3);
    C->cur_sec[0] = r, C->cur_sec[1] = g, C->cur_sec[2] = b;
}

static void x_fog_coord(float v)
{
    if (!C) return;
    RECF(OP_FOGCOORD, 0, 0, &v, 1);
    C->cur_fogc = v;
}

static void x_point_param(GLenum p, const float *v)
{
    if (!C) return;
    RECF(OP_POINTPARAM, p, 0, v, p == 0x8129 ? 3 : 1);
    switch (p) {
    case 0x8126:                        /* POINT_SIZE_MIN */
    case 0x8127:                        /* POINT_SIZE_MAX */
    case 0x8128:                        /* POINT_FADE_THRESHOLD_SIZE */
        if (v[0] < 0) {
            err(GL_INVALID_VALUE);
            return;
        }
        *(p == 0x8126 ? &C->point_min : p == 0x8127 ? &C->point_max : &C->point_fade) = v[0];
        break;
    case 0x8129: memcpy(C->point_att, v, sizeof C->point_att); break;  /* POINT_DISTANCE_ATTENUATION */
    default: err(GL_INVALID_ENUM);
    }
}

/* bits: rows from the bottom, each padded to unpack_align */
/* glBitmap's bits, unpacked already: rows of (w + 7) / 8 bytes, the most
 * significant bit first, the bottom row first */
static void x_bitmap(int w, int h, float xo, float yo, float xm, float ym, const uint8_t *bits)
{
    rq_flush();
    if (!C) return;
    int bpr = (w + 7) / 8;
    if (C->compiling && !C->replaying) {
        uint8_t *copy = NULL;
        if (bits && w > 0 && h > 0 && (copy = malloc((size_t)bpr * h))) memcpy(copy, bits, (size_t)bpr * h);
        float f[6] = { (float)w, (float)h, xo, yo, xm, ym };
        if (rec(OP_BITMAP, 1, 0, 0, f, 6, copy)) return;
    }
    if (!C->color) fit();
    if (C->render_mode != GL_RENDER) report_raster(GL_BITMAP_TOKEN);
    else if (C->raster_valid && bits && C->color) {
        int x0 = (int)floorf(C->raster[0] - xo), y0 = (int)floorf(C->raster[1] - yo);
        int lx0, ly0, lx1, ly1;
        limits(&lx0, &ly0, &lx1, &ly1);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (!(bits[(size_t)y * bpr + x / 8] >> (7 - x % 8) & 1)) continue;
                int px = x0 + x, py = y0 + y;
                if (px < lx0 || py < ly0 || px >= lx1 || py >= ly1) continue;
                float c[4];
                memcpy(c, C->raster_col, sizeof c);
                fragment(px, py, C->raster[2], c, NULL, NULL, 1, NULL, NULL);
            }
    }
    if (C->raster_valid) C->raster[0] += xm, C->raster[1] += ym;
}

static void run_op(const lop *o)
{
    const float *f = o->f;
    switch (o->op) {
    case OP_BEGIN: x_begin(o->e[0]); break;
    case OP_END: x_end(); break;
    case OP_VERTEX: x_vertex(f[0], f[1], f[2], f[3]); break;
    case OP_COLOR: x_color(f[0], f[1], f[2], f[3]); break;
    case OP_NORMAL: x_normal(f[0], f[1], f[2]); break;
    case OP_TEXCOORD: x_texcoord(f[0], f[1], f[2], f[3]); break;
    case OP_MATRIXMODE: x_matrix_mode(o->e[0]); break;
    case OP_LOADIDENT: x_load_identity(); break;
    case OP_LOADMAT: x_load_matrix(f); break;
    case OP_MULTMAT: x_mult_matrix(f); break;
    case OP_PUSH: x_push(); break;
    case OP_POP: x_pop(); break;
    case OP_ENABLE: x_enable(o->e[0], 1); break;
    case OP_DISABLE: x_enable(o->e[0], 0); break;
    case OP_BINDTEX: x_bind_texture(o->e[0], o->e[1]); break;
    case OP_MATERIAL: x_material(o->e[0], o->e[1], f); break;
    case OP_LIGHT: x_light(o->e[0], o->e[1], f); break;
    case OP_LIGHTMODEL: x_light_model(o->e[0], f); break;
    case OP_SHADE: C->shade = o->e[0]; break;
    case OP_BLENDFUNC: C->blend_src = C->blend_src_a = o->e[0], C->blend_dst = C->blend_dst_a = o->e[1]; break;
    case OP_BLENDSEP:
        C->blend_src = (GLenum)f[0], C->blend_dst = (GLenum)f[1], C->blend_src_a = (GLenum)f[2], C->blend_dst_a = (GLenum)f[3];
        break;
    case OP_BLENDEQ: C->blend_eq = o->e[0], C->blend_eq_a = o->e[1]; break;
    case OP_BLENDCOLOR: memcpy(C->blend_color, f, sizeof C->blend_color); break;
    case OP_DEPTHFUNC: C->depth_func = o->e[0]; break;
    case OP_DEPTHMASK: C->depth_write = o->e[0] != 0; break;
    case OP_STENCILFUNC:
        C->stencil_func = o->e[0], C->stencil_mask = o->e[2];
        C->stencil_ref = (GLint)o->e[1] < 0 ? 0 : (GLint)o->e[1] > 255 ? 255 : (GLint)o->e[1];
        break;
    case OP_STENCILMASK: C->stencil_write = o->e[0]; break;
    case OP_STENCILOP: C->stencil_fail = o->e[0], C->stencil_zfail = o->e[1], C->stencil_zpass = o->e[2]; break;
    case OP_CLEARSTENCIL: C->clear_stencil = (GLint)o->e[0]; break;
    case OP_ACTIVETEX: x_active_texture(o->e[0]); break;
    case OP_TEXGEN: x_tex_gen(o->e[0], o->e[1], f); break;
    case OP_LINESTIPPLE: opengl32_glLineStipple((GLint)o->e[0], (GLushort)o->e[1]); break;
    case OP_POLYSTIPPLE: x_polygon_stipple(o->data); break;
    case OP_LOGICOP: opengl32_glLogicOp(o->e[0]); break;
    case OP_EDGEFLAG: x_edge_flag((int)o->e[0]); break;
    case OP_INDEX: x_index(f[0]); break;
    case OP_CLEARACCUM: opengl32_glClearAccum(f[0], f[1], f[2], f[3]); break;
    case OP_ACCUM: opengl32_glAccum(o->e[0], f[0]); break;
    case OP_INITNAMES: opengl32_glInitNames(); break;
    case OP_LOADNAME: opengl32_glLoadName(o->e[0]); break;
    case OP_PUSHNAME: opengl32_glPushName(o->e[0]); break;
    case OP_POPNAME: opengl32_glPopName(); break;
    case OP_PASSTHROUGH: opengl32_glPassThrough(f[0]); break;
    case OP_DRAWPIXELS:
        if (!o->data) break;
        if (o->e[0]) draw_values((int)f[0], (int)f[1], o->e[0], o->data);
        else draw_pixels_bgra((int)f[0], (int)f[1], o->data, 1);
        break;
    case OP_MAP1: map1_set(o->e[0], f[0], f[1], (int)f[2], o->data); break;
    case OP_MAP2: map2_set(o->e[0], f[0], f[1], (int)f[2], f[3], f[4], (int)f[5], o->data); break;
    case OP_MAPGRID1: map_grid1((int)f[0], f[1], f[2]); break;
    case OP_MAPGRID2: map_grid2((int)f[0], f[1], f[2], (int)f[3], f[4], f[5]); break;
    case OP_EVALCOORD1: eval_coord1(f[0]); break;
    case OP_EVALCOORD2: eval_coord2(f[0], f[1]); break;
    case OP_EVALPOINT1: eval_point1((int)o->e[0]); break;
    case OP_EVALPOINT2: eval_point2((int)o->e[0], (int)o->e[1]); break;
    case OP_EVALMESH1: eval_mesh1(o->e[0], (int)f[0], (int)f[1]); break;
    case OP_EVALMESH2: eval_mesh2(o->e[0], (int)f[0], (int)f[1], (int)f[2], (int)f[3]); break;
    case OP_DRAWBUFFER: x_draw_buffer(o->e[0]); break;
    case OP_READBUFFER: x_read_buffer(o->e[0]); break;
    case OP_PIXELTRANSFER: pixel_transfer(o->e[0], f[0]); break;
    case OP_PIXELMAP: pixel_map(o->e[0], (int)f[0], o->data); break;
    case OP_PIXELZOOM: opengl32_glPixelZoom(f[0], f[1]); break;
    case OP_COPYPIXELS: opengl32_glCopyPixels((GLint)f[0], (GLint)f[1], (GLsizei)f[2], (GLsizei)f[3], o->e[0]); break;
    case OP_MULTITEX: x_multi_texcoord(0x84C1, f[0], f[1], f[2], f[3]); break;
    case OP_SECCOLOR: x_secondary_color(f[0], f[1], f[2]); break;
    case OP_FOGCOORD: x_fog_coord(f[0]); break;
    case OP_WINDOWPOS: x_window_pos(f[0], f[1], f[2]); break;
    case OP_POINTPARAM: x_point_param(o->e[0], f); break;
    case OP_CALLLIST: run_list(o->e[0]); break;
    case OP_FOG: x_fog(o->e[0], f); break;
    case OP_TEXENV: x_tex_env(o->e[0], f); break;
    case OP_ALPHAFUNC: C->alpha_func = o->e[0], C->alpha_ref = f[0]; break;
    case OP_COLORMAT: C->cm_face = o->e[0], C->cm_mode = o->e[1]; break;
    case OP_CULLFACE: C->cull_face = o->e[0]; break;
    case OP_FRONTFACE: C->front_face = o->e[0]; break;
    case OP_LINEWIDTH: C->line_width = f[0]; break;
    case OP_POINTSIZE: C->point_size = f[0]; break;
    case OP_POLYMODE:
        if (o->e[0] != GL_BACK) C->poly_mode[0] = o->e[1];
        if (o->e[0] != GL_FRONT) C->poly_mode[1] = o->e[1];
        break;
    case OP_POLYOFFSET: C->offset_factor = f[0], C->offset_units = f[1]; break;
    case OP_SCISSOR: x_scissor((int)f[0], (int)f[1], (int)f[2], (int)f[3]); break;
    case OP_VIEWPORT: x_viewport((int)f[0], (int)f[1], (int)f[2], (int)f[3]); break;
    case OP_CLEAR: x_clear(o->e[0]); break;
    case OP_CLEARCOLOR: memcpy(C->clear_color, f, 16); break;
    case OP_CLEARDEPTH: C->clear_depth = f[0]; break;
    case OP_COLORMASK: for (int i = 0; i < 4; i++) C->color_mask[i] = (o->e[0] >> i) & 1; break;
    case OP_TEXPARAM: x_tex_param(o->e[0], o->e[1], f); break;
    case OP_RASTERPOS: x_raster_pos(f[0], f[1], f[2], f[3]); break;
    case OP_BITMAP: x_bitmap((int)f[0], (int)f[1], f[2], f[3], f[4], f[5], o->data); break;
    case OP_DEPTHRANGE: C->zn = clamp01(f[0]), C->zf = clamp01(f[1]); break;
    case OP_HINT: break;
    case OP_CLIPPLANE: x_clip_plane(o->e[0], f); break;
    }
}



static void run_list(GLuint name)
{
    if (!C) return;
    if (C->compiling && !C->replaying) {
        if (rec(OP_CALLLIST, name, 0, 0, NULL, 0, NULL)) return;
    }
    if (C->list_depth >= MAX_LIST_DEPTH) return;
    dlist *l = list_find(name);
    if (!l) return;
    C->list_depth++;
    C->replaying++;
    /* the list may be replaced while it runs (a list that rebuilds a
     * list): run what it was */
    int n = l->n;
    lop *ops = l->ops;
    for (int i = 0; i < n; i++) run_op(&ops[i]);
    C->replaying--;
    C->list_depth--;
}

/* ---- pixels in and out ---- */

/* ---- pixel storage and transfer ---- */

/* glBitmap and glPolygonStipple images: unpacked into rows of (w + 7) / 8
 * bytes, most significant bit first, as the unpack state says */
static uint8_t *unpack_bits(int w, int h, const uint8_t *bits)
{
    int bpr = (w + 7) / 8;
    uint8_t *o = calloc((size_t)(bpr ? bpr : 1) * (h > 0 ? h : 1), 1);
    if (!o) {
        err(GL_OUT_OF_MEMORY);
        return NULL;
    }
    int rowlen = C->unpack_row > 0 ? C->unpack_row : w;
    size_t al = (size_t)(C->unpack_align > 0 ? C->unpack_align : 1);
    size_t stride = ((size_t)(rowlen + 7) / 8 + al - 1) / al * al;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = bits + (size_t)(y + C->unpack_skip_rows) * stride;
        for (int x = 0; x < w; x++) {
            int at = x + C->unpack_skip_pixels;
            int bit = C->unpack_lsb ? row[at / 8] >> (at % 8) & 1 : row[at / 8] >> (7 - at % 8) & 1;
            if (bit) o[(size_t)y * bpr + x / 8] |= (uint8_t)(0x80 >> (x % 8));
        }
    }
    return o;
}

/* and back, as the pack state says */
static void pack_bits(int w, int h, const uint8_t *bits, uint8_t *out)
{
    int bpr = (w + 7) / 8, rowlen = C->pack_row > 0 ? C->pack_row : w;
    size_t al = (size_t)(C->pack_align > 0 ? C->pack_align : 1);
    size_t stride = ((size_t)(rowlen + 7) / 8 + al - 1) / al * al;
    for (int y = 0; y < h; y++) {
        uint8_t *row = out + (size_t)(y + C->pack_skip_rows) * stride;
        for (int x = 0; x < w; x++) {
            int at = x + C->pack_skip_pixels;
            uint8_t m = (uint8_t)(C->pack_lsb ? 1u << (at % 8) : 0x80u >> (at % 8));
            if (bits[(size_t)y * bpr + x / 8] >> (7 - x % 8) & 1) row[at / 8] |= m;
            else row[at / 8] &= (uint8_t)~m;
        }
    }
}

/* where the program's pixel (x, y) is: rows stride bytes apart after the
 * skips; with SWAP_BYTES, a copy with each component's bytes reversed */
static const uint8_t *unpack_src(const void *pixels, int w, int nc, int ts, int x, int y, uint8_t *tmp)
{
    int rowlen = C->unpack_row > 0 ? C->unpack_row : w;
    size_t al = (size_t)(C->unpack_align > 0 ? C->unpack_align : 1);
    size_t stride = ((size_t)rowlen * nc * ts + al - 1) / al * al;
    const uint8_t *p = (const uint8_t *)pixels + (size_t)(y + C->unpack_skip_rows) * stride +
                       (size_t)(x + C->unpack_skip_pixels) * nc * ts;
    if (!C->unpack_swap || ts == 1) return p;
    for (int c = 0; c < nc; c++)
        for (int b = 0; b < ts; b++) tmp[c * ts + b] = p[c * ts + ts - 1 - b];
    return tmp;
}

static uint8_t *pack_dst(void *out, int w, int nc, int ts, int x, int y)
{
    int rowlen = C->pack_row > 0 ? C->pack_row : w;
    size_t al = (size_t)(C->pack_align > 0 ? C->pack_align : 1);
    size_t stride = ((size_t)rowlen * nc * ts + al - 1) / al * al;
    return (uint8_t *)out + (size_t)(y + C->pack_skip_rows) * stride + (size_t)(x + C->pack_skip_pixels) * nc * ts;
}

static void swap_out(uint8_t *q, int ts)
{
    if (!C->pack_swap)
        return;
    for (int b = 0; b < ts / 2; b++) {
        uint8_t t = q[b];
        q[b] = q[ts - 1 - b], q[ts - 1 - b] = t;
    }
}

static int color_transfer_on(void)
{
    if (C->no_transfer) return 0;
    if (C->map_color) return 1;
    for (int i = 0; i < 4; i++)
        if (C->px_scale[i] != 1 || C->px_bias[i] != 0) return 1;
    return 0;
}

static float pmap_at(int m, float v)
{
    int n = C->pmap_n[m], i = (int)(v * (n - 1) + 0.5f);
    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    return C->pmap[m] ? C->pmap[m][i] : 0;
}

/* scale, bias, clamp and RGBA to RGBA lookup */
static void color_transfer(float *c)
{
    for (int i = 0; i < 4; i++) c[i] = clamp01(c[i] * C->px_scale[i] + C->px_bias[i]);
    if (C->map_color)
        for (int i = 0; i < 4; i++) c[i] = clamp01(pmap_at(6 + i, c[i]));
}

/* an index shifted and offset, then looked up (I_TO_I or S_TO_S) */
static long index_transfer(long i, int map, int on)
{
    if (C->no_transfer) return i;
    if (C->index_shift > 0) i = (long)((unsigned long)i << (C->index_shift > 31 ? 31 : C->index_shift));
    else if (C->index_shift < 0) i >>= (-C->index_shift > 31 ? 31 : -C->index_shift);
    i += C->index_offset;
    if (on) {
        int n = C->pmap_n[map];
        i = C->pmap[map] ? (long)C->pmap[map][i & (n - 1)] : 0;
    }
    return i;
}

/* a colour index to RGBA through I_TO_R .. I_TO_A, as RGBA mode does */
static uint32_t index_to_argb(float v)
{
    long i = index_transfer((long)floorf(v), 0, C->map_color && !C->no_transfer);
    float c[4];
    for (int k = 0; k < 4; k++) {
        int n = C->pmap_n[2 + k];
        c[k] = C->pmap[2 + k] ? clamp01(C->pmap[2 + k][i & (n - 1)]) : 0;
    }
    return pack4(c);
}

/* one component as an index: integers as they are */
static float index_value(const uint8_t *p, GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return *p;
    case GL_BYTE: return *(const int8_t *)p;
    case GL_UNSIGNED_SHORT: return *(const uint16_t *)p;
    case GL_SHORT: return *(const int16_t *)p;
    case GL_UNSIGNED_INT: return (float)*(const uint32_t *)p;
    case GL_INT: return (float)*(const int32_t *)p;
    case GL_FLOAT: return *(const float *)p;
    }
    return 0;
}

static float comp_value(const uint8_t *p, GLenum type);
static int type_size(GLenum type);

/* single values of a DEPTH_COMPONENT, STENCIL_INDEX or COLOR_INDEX image:
 * depths in [0,1], indices as they are */
static float *unpack_values(int w, int h, GLenum format, GLenum type, const void *pixels)
{
    int ts = type_size(type);
    if (!ts) {
        err(GL_INVALID_ENUM);
        return NULL;
    }
    float *o = calloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1), sizeof *o);
    if (!o) {
        err(GL_OUT_OF_MEMORY);
        return NULL;
    }
    if (!pixels) return o;
    uint8_t tmp[8];
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *q = unpack_src(pixels, w, 1, ts, x, y, tmp);
            o[(size_t)y * w + x] = format == 0x1902 ? comp_value(q, type) : index_value(q, type);
        }
    return o;
}

/* OpenGL 1.2's packed pixel types: one element of 1, 2 or 4 bytes holds
 * a whole pixel, its components in the format's order from the most
 * significant bits down, or (the _REV types) from the least up */
typedef struct {
    GLenum type;
    uint8_t bytes, n, rev, bits[4];
} packed_type;

static const packed_type packed_types[] = {
    { 0x8032, 1, 3, 0, { 3, 3, 2 } },           /* UNSIGNED_BYTE_3_3_2 */
    { 0x8362, 1, 3, 1, { 3, 3, 2 } },           /* UNSIGNED_BYTE_2_3_3_REV */
    { 0x8363, 2, 3, 0, { 5, 6, 5 } },           /* UNSIGNED_SHORT_5_6_5 */
    { 0x8364, 2, 3, 1, { 5, 6, 5 } },           /* UNSIGNED_SHORT_5_6_5_REV */
    { 0x8033, 2, 4, 0, { 4, 4, 4, 4 } },        /* UNSIGNED_SHORT_4_4_4_4 */
    { 0x8365, 2, 4, 1, { 4, 4, 4, 4 } },        /* UNSIGNED_SHORT_4_4_4_4_REV */
    { 0x8034, 2, 4, 0, { 5, 5, 5, 1 } },        /* UNSIGNED_SHORT_5_5_5_1 */
    { 0x8366, 2, 4, 1, { 5, 5, 5, 1 } },        /* UNSIGNED_SHORT_1_5_5_5_REV */
    { 0x8035, 4, 4, 0, { 8, 8, 8, 8 } },        /* UNSIGNED_INT_8_8_8_8 */
    { 0x8367, 4, 4, 1, { 8, 8, 8, 8 } },        /* UNSIGNED_INT_8_8_8_8_REV */
    { 0x8036, 4, 4, 0, { 10, 10, 10, 2 } },     /* UNSIGNED_INT_10_10_10_2 */
    { 0x8368, 4, 4, 1, { 10, 10, 10, 2 } },     /* UNSIGNED_INT_2_10_10_10_REV */
};

static const packed_type *packed(GLenum type)
{
    for (size_t i = 0; i < sizeof packed_types / sizeof *packed_types; i++)
        if (packed_types[i].type == type) return &packed_types[i];
    return NULL;
}

/* where component k of a packed element sits */
static int packed_shift(const packed_type *pt, int k)
{
    int below = 0, total = 0;
    for (int i = 0; i < pt->n; i++) total += pt->bits[i];
    for (int i = 0; i < k; i++) below += pt->bits[i];
    return pt->rev ? below : total - below - pt->bits[k];
}

static uint32_t packed_read(const uint8_t *p, int bytes)
{
    if (bytes == 1) return *p;
    if (bytes == 2) return *(const uint16_t *)p;
    return *(const uint32_t *)p;
}

/* the components of one packed element, 0..1, in the format's order */
static void packed_decode(const packed_type *pt, const uint8_t *p, float v[4])
{
    uint32_t e = packed_read(p, pt->bytes);
    for (int k = 0; k < pt->n; k++) {
        uint32_t max = (1u << pt->bits[k]) - 1;
        v[k] = (float)(e >> packed_shift(pt, k) & max) / (float)max;
    }
}

static void packed_encode(const packed_type *pt, const float v[4], uint8_t *q)
{
    uint32_t e = 0;
    for (int k = 0; k < pt->n; k++) {
        uint32_t max = (1u << pt->bits[k]) - 1;
        e |= (uint32_t)(clamp01(v[k]) * (float)max + 0.5f) << packed_shift(pt, k);
    }
    if (pt->bytes == 1) *q = (uint8_t)e;
    else if (pt->bytes == 2) *(uint16_t *)q = (uint16_t)e;
    else *(uint32_t *)q = e;
}

static int comps(GLenum format);
static int type_size(GLenum type);

/* how a pixel of format and type lies in memory: nc values of ts bytes
 * (a packed type: one element of its size). 0 when they go together,
 * else the error to raise */
static GLenum layout(GLenum format, GLenum type, int *nc, int *ts)
{
    *nc = comps(format), *ts = type_size(type);
    const packed_type *pt = packed(type);
    if (pt) {
        int ok = pt->n == 3 ? (format == GL_RGB || format == GL_BGR) : (format == GL_RGBA || format == GL_BGRA);
        if (!ok) return GL_INVALID_OPERATION;
        *nc = 1, *ts = pt->bytes;
        return 0;
    }
    if (!*nc || !*ts) return GL_INVALID_ENUM;
    return 0;
}

static int comps(GLenum format)
{
    switch (format) {
    case GL_RGB: case GL_BGR: return 3;
    case GL_RGBA: case GL_BGRA: return 4;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_LUMINANCE: case GL_ALPHA: case 0x1903 /* RED */: case 0x1904: case 0x1905: case 0x1902 /* DEPTH */:
    case 0x1900 /* COLOR_INDEX */: case 0x1901 /* STENCIL_INDEX */:
        return 1;
    }
    return 0;
}

static int type_size(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    }
    return 0;
}

static float comp_value(const uint8_t *p, GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return *p * (1 / 255.0f);
    case GL_BYTE: return *(const int8_t *)p * (1 / 127.0f);
    case GL_UNSIGNED_SHORT: return *(const uint16_t *)p * (1 / 65535.0f);
    case GL_SHORT: return *(const int16_t *)p * (1 / 32767.0f);
    case GL_UNSIGNED_INT: return (float)(*(const uint32_t *)p * (1 / 4294967295.0));
    case GL_INT: return (float)(*(const int32_t *)p * (1 / 2147483647.0));
    case GL_FLOAT: return *(const float *)p;
    }
    return 0;
}

static void to_rgba(const uint8_t *p, GLenum format, GLenum type, float *c);

/* one pixel of a program's image to 0xAARRGGBB; formats without alpha
 * get 1, ALPHA gets white, so MODULATE does what OpenGL's table says */
static uint32_t to_argb(const uint8_t *p, GLenum format, GLenum type)
{
    if (type == GL_UNSIGNED_BYTE && !color_transfer_on()) {
        /* the common case, without floats */
        switch (format) {
        case GL_RGB: return 0xff000000u | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        case GL_RGBA: return (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        case GL_BGR: return 0xff000000u | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
        case GL_BGRA: return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
        case GL_LUMINANCE: return 0xff000000u | (uint32_t)p[0] * 0x010101u;
        case GL_LUMINANCE_ALPHA: return (uint32_t)p[1] << 24 | (uint32_t)p[0] * 0x010101u;
        case GL_ALPHA: return (uint32_t)p[0] << 24 | 0xffffffu;
        }
    }
    float c[4];
    to_rgba(p, format, type, c);
    if (color_transfer_on()) color_transfer(c);
    return pack4(c);
}

/* the same as floats, before transfer */
static void to_rgba(const uint8_t *p, GLenum format, GLenum type, float *c)
{
    float v[4] = { 0, 0, 0, 0 };
    const packed_type *pt = packed(type);
    if (pt) {
        packed_decode(pt, p, v);
    } else {
        int ts = type_size(type), n = comps(format);
        for (int k = 0; k < n && k < 4; k++) v[k] = comp_value(p + k * ts, type);
    }
    float r = 1, g = 1, b = 1, a = 1;
    switch (format) {
    case GL_RGB: r = v[0], g = v[1], b = v[2]; break;
    case GL_BGR: b = v[0], g = v[1], r = v[2]; break;
    case GL_RGBA: r = v[0], g = v[1], b = v[2], a = v[3]; break;
    case GL_BGRA: b = v[0], g = v[1], r = v[2], a = v[3]; break;
    case GL_LUMINANCE: r = g = b = v[0]; break;
    case GL_LUMINANCE_ALPHA: r = g = b = v[0], a = v[1]; break;
    case GL_ALPHA: a = v[0]; break;
    case 0x1903: r = v[0], g = b = 0; break;
    case 0x1904: g = v[0], r = b = 0; break;
    case 0x1905: b = v[0], r = g = 0; break;
    }
    c[0] = r, c[1] = g, c[2] = b, c[3] = a;
}

/* the program's image as rows of 0xAARRGGBB, bottom row first; NULL
 * pixels: zeros */
static uint32_t *unpack_image(int w, int h, GLenum format, GLenum type, const void *pixels)
{
    int nc, ts;
    GLenum e = layout(format, type, &nc, &ts);
    if (!e && (format == 0x1902 || format == 0x1901)) e = GL_INVALID_ENUM;
    if (e) {
        err(e);
        return NULL;
    }
    uint32_t *out = calloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1), 4);
    if (!out) {
        err(GL_OUT_OF_MEMORY);
        return NULL;
    }
    if (!pixels) return out;
    if (format == 0x1900) {
        /* colour indices: through the index maps to RGBA */
        float *v = unpack_values(w, h, format, type, pixels);
        if (!v) {
            free(out);
            return NULL;
        }
        for (size_t i = 0; i < (size_t)w * h; i++) out[i] = index_to_argb(v[i]);
        free(v);
        return out;
    }
    int xfer = color_transfer_on();
    int quick = format == GL_BGRA && type == GL_UNSIGNED_BYTE && !xfer;
    int bytes = type == GL_UNSIGNED_BYTE && !xfer && (format == GL_RGBA || format == GL_RGB || format == GL_LUMINANCE);
    uint8_t tmp[16];
    for (int y = 0; y < h; y++) {
        if (quick) {                    /* already 0xAARRGGBB in memory */
            memcpy(out + (size_t)y * w, unpack_src(pixels, w, nc, ts, 0, y, tmp), (size_t)w * 4);
            continue;
        }
        if (bytes) {                    /* a row of bytes, as GLQuake's light maps each frame */
            const uint8_t *p = unpack_src(pixels, w, nc, ts, 0, y, tmp);
            uint32_t *o = out + (size_t)y * w;
            if (format == GL_RGBA)
                for (int x = 0; x < w; x++, p += 4)
                    o[x] = (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            else if (format == GL_RGB)
                for (int x = 0; x < w; x++, p += 3) o[x] = 0xff000000u | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            else
                for (int x = 0; x < w; x++) o[x] = 0xff000000u | (uint32_t)p[x] * 0x010101u;
            continue;
        }
        for (int x = 0; x < w; x++) out[(size_t)y * w + x] = to_argb(unpack_src(pixels, w, nc, ts, x, y, tmp), format, type);
    }
    return out;
}

static int is_face(GLenum target) { return target >= 0x8515 && target <= 0x851A; }

/* PROXY_TEXTURE_1D, _2D, _3D, _CUBE_MAP: the slot their answer is kept in */
static int proxy_slot(GLenum target)
{
    switch (target) {
    case 0x8063: return 0;
    case 0x8064: return 1;
    case 0x8070: return 2;
    case 0x851B: return 3;
    }
    return -1;
}

/* a texture image tried on a proxy: kept when it would fit, all zero
 * when it wouldn't; only the level and border are errors */
static void proxy_image(GLenum target, int lvl, GLint internal, int w, int h, int d, int border)
{
    int slot = proxy_slot(target), max = slot == 2 ? MAX_3D_SIZE : slot == 3 ? MAX_CUBE_SIZE : 4096;
    if (lvl < 0 || lvl >= MAX_LEVELS || border < 0 || border > 1 || w < 0 || h < 0 || d < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    int bh = slot == 0 ? 0 : border, bd = slot == 2 ? border : 0;
    int fits = w - 2 * border <= max >> lvl && h - 2 * bh <= max >> lvl && d - 2 * bd <= max >> lvl &&
               (slot != 3 || w == h);
    C->proxy[slot].w = fits ? w : 0;
    C->proxy[slot].h = fits ? h : 0;
    C->proxy[slot].d = fits ? d : 0;
    C->proxy[slot].border = fits ? border : 0;
    C->proxy[slot].ifmt = fits ? (GLenum)internal : 0;
}
static int depth_ifmt(GLint f) { return f == 0x1902 || (f >= 0x81A5 && f <= 0x81A7); }  /* DEPTH_COMPONENT, 16, 24, 32 */

/* the levels a read of this image target sees (a cube map face's, or the
 * texture's own), NULL for another target */
static const level *read_levels(GLenum target)
{
    if (is_face(target)) return tex_levels(bound_of(0x8513, C->boundcube), (int)(target - 0x8515));
    texture *t = target == GL_TEXTURE_2D || target == 0xDE0 || target == 0x806F ? target_tex(target) : NULL;
    return t ? t->lv : NULL;
}

/* a DEPTH_COMPONENT image as depths 0 .. DEPTH_MAX, through the depth
 * scale and bias */
static uint32_t *unpack_depths(int w, int h, GLenum type, const void *pixels)
{
    if (packed(type) || type == 0x1A00) {       /* a packed type or GL_BITMAP: not for depths */
        err(packed(type) ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
        return NULL;
    }
    float *v = unpack_values(w, h, 0x1902, type, pixels);
    if (!v) return NULL;
    uint32_t *o = malloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1) * 4);
    if (!o) {
        free(v);
        err(GL_OUT_OF_MEMORY);
        return NULL;
    }
    for (size_t i = 0; i < (size_t)w * h; i++) o[i] = zfix(v[i] * C->depth_scale + C->depth_bias);
    free(v);
    return o;
}

/* glTexImage1D and 2D, for 1D, 2D and the cube map faces; a depth
 * format makes a depth texture (ARB_depth_texture, 1D and 2D only) */
static void tex_image(GLenum target, int lvl, GLint internal, int w, int h, int border, GLenum format, GLenum type,
                      const void *pixels)
{
    if (!C) return;
    int face = is_face(target);
    if (target != GL_TEXTURE_2D && target != 0xDE0 && !face) {
        if (proxy_slot(target) >= 0 && target != 0x8070) proxy_image(target, lvl, internal, w, h, 1, border);
        else err(GL_INVALID_ENUM);
        return;
    }
    int max = (face ? MAX_CUBE_SIZE : 4096) + 2 * border;
    if (lvl < 0 || lvl >= MAX_LEVELS || w < 0 || h < 0 || w > max || h > max || border < 0 || border > 1 ||
        (face && w != h)) {
        err(GL_INVALID_VALUE);
        return;
    }
    int depth = format == 0x1902;
    if (depth != depth_ifmt(internal) || (depth && face)) {
        err(GL_INVALID_OPERATION);
        return;
    }
    uint32_t *px = NULL;
    int bh = target == 0xDE0 ? 0 : border;      /* a 1D texture's border is at its ends only */
    int iw = w - 2 * border, ih = h - 2 * bh;
    if (iw > 0 && ih > 0) {
        uint32_t *all = depth ? unpack_depths(w, h, type, pixels) : unpack_image(w, h, format, type, pixels);
        if (!all) return;
        if (border) {
            /* the border is dropped: the texture is the inner part */
            px = malloc((size_t)iw * ih * 4);
            if (px)
                for (int y = 0; y < ih; y++) memcpy(px + (size_t)y * iw, all + (size_t)(y + bh) * w + 1, (size_t)iw * 4);
            free(all);
            if (!px) {
                err(GL_OUT_OF_MEMORY);
                return;
            }
        } else
            px = all;
    }
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv) {
        free(px);
        return;
    }
    if (!face) t->one_d = target == 0xDE0;
    lv_free(&lv[lvl]);
    lv[lvl] = (level){ .w = px ? iw : 0, .h = px ? ih : 0, .px = px, .depth = depth, .ifmt = depth ? (GLenum)internal : 0 };
    if (lvl == 0 && t->gen_mipmap && px) make_mipmaps_lv(lv);
}

static void tex_sub_image(GLenum target, int lvl, int xo, int yo, int w, int h, GLenum format, GLenum type,
                          const void *pixels)
{
    if (!C) return;
    if (target != GL_TEXTURE_2D && target != 0xDE0 && !is_face(target)) {
        err(GL_INVALID_ENUM);
        return;
    }
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv) return;
    if (lvl < 0 || lvl >= MAX_LEVELS || !lv[lvl].px) {
        err(GL_INVALID_OPERATION);
        return;
    }
    level *l = &lv[lvl];
    if (xo < 0 || yo < 0 || w < 0 || h < 0 || xo + w > l->w || yo + h > l->h) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (l->depth != (format == 0x1902)) {
        err(GL_INVALID_OPERATION);
        return;
    }
    if (!w || !h) return;
    uint32_t *p = l->depth ? unpack_depths(w, h, type, pixels) : unpack_image(w, h, format, type, pixels);
    if (!p) return;
    free(l->blob);                      /* no longer the blocks as given */
    l->blob = NULL, l->blob_size = 0, l->blob_fmt = 0;
    for (int y = 0; y < h; y++) memcpy(l->px + (size_t)(yo + y) * l->w + xo, p + (size_t)y * w, (size_t)w * 4);
    free(p);
    if (lvl == 0 && t->gen_mipmap) make_mipmaps_lv(lv);
}

/* ---- 3D textures (1.2, EXT_texture3D) ----
 * A 3D image is d images of w x h, one after another; UNPACK_IMAGE_HEIGHT
 * and UNPACK_SKIP_IMAGES say where each starts. */

/* slice z of a 3D image given to glTexImage3D and the like, w x h */
static uint32_t *unpack_slice(int w, int h, int z, GLenum format, GLenum type, const void *pixels)
{
    int ih = C->unpack_image_height > 0 ? C->unpack_image_height : h, save = C->unpack_skip_rows;
    C->unpack_skip_rows = save + (C->unpack_skip_images + z) * ih;
    uint32_t *p = unpack_image(w, h, format, type, pixels);
    C->unpack_skip_rows = save;
    return p;
}

static void tex_image_3d(GLenum target, int lvl, GLint internal, int w, int h, int d, int border, GLenum format,
                         GLenum type, const void *pixels)
{
    if (!C) return;
    if (target != 0x806F) {
        if (target == 0x8070) proxy_image(target, lvl, internal, w, h, d, border);    /* PROXY_TEXTURE_3D */
        else err(GL_INVALID_ENUM);
        return;
    }
    int max = MAX_3D_SIZE + 2 * border;
    if (lvl < 0 || lvl >= MAX_LEVELS || w < 0 || h < 0 || d < 0 || w > max || h > max || d > max || border < 0 ||
        border > 1) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (format == 0x1902 || depth_ifmt(internal)) {     /* no 3D depth textures */
        err(GL_INVALID_OPERATION);
        return;
    }
    int iw = w - 2 * border, ih = h - 2 * border, id = d - 2 * border;
    uint32_t *px = NULL;
    if (iw > 0 && ih > 0 && id > 0) {
        px = malloc((size_t)iw * ih * id * 4);
        if (!px) {
            err(GL_OUT_OF_MEMORY);
            return;
        }
        for (int z = 0; z < id; z++) {
            uint32_t *sl = unpack_slice(w, h, z + border, format, type, pixels);
            if (!sl) {
                free(px);
                return;
            }
            for (int y = 0; y < ih; y++)
                memcpy(px + ((size_t)z * ih + y) * iw, sl + (size_t)(y + border) * w + border, (size_t)iw * 4);
            free(sl);
        }
    }
    texture *t = target_tex(0x806F);
    lv_free(&t->lv[lvl]);
    t->lv[lvl] = (level){ .w = px ? iw : 0, .h = px ? ih : 0, .d = px ? id : 0, .px = px };
    if (lvl == 0 && t->gen_mipmap && px) make_mipmaps_lv(t->lv);
}

/* level lvl of the bound 3D texture, if it has one; else an error */
static level *level_3d(GLenum target, int lvl)
{
    if (target != 0x806F) {
        err(GL_INVALID_ENUM);
        return NULL;
    }
    if (lvl < 0 || lvl >= MAX_LEVELS) {
        err(GL_INVALID_VALUE);
        return NULL;
    }
    level *l = &target_tex(0x806F)->lv[lvl];
    if (!l->px) {
        err(GL_INVALID_OPERATION);
        return NULL;
    }
    return l;
}

static void tex_sub_image_3d(GLenum target, int lvl, int xo, int yo, int zo, int w, int h, int d, GLenum format,
                             GLenum type, const void *pixels)
{
    if (!C) return;
    level *l = level_3d(target, lvl);
    if (!l) return;
    if (xo < 0 || yo < 0 || zo < 0 || w < 0 || h < 0 || d < 0 || xo + w > l->w || yo + h > l->h || zo + d > l->d) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (format == 0x1902) {
        err(GL_INVALID_OPERATION);
        return;
    }
    if (!w || !h || !d) return;
    for (int z = 0; z < d; z++) {
        uint32_t *sl = unpack_slice(w, h, z, format, type, pixels);
        if (!sl) return;
        for (int y = 0; y < h; y++)
            memcpy(l->px + ((size_t)(zo + z) * l->h + yo + y) * l->w + xo, sl + (size_t)y * w, (size_t)w * 4);
        free(sl);
    }
    texture *t = target_tex(0x806F);
    if (lvl == 0 && t->gen_mipmap) make_mipmaps_lv(t->lv);
}

static uint32_t *grab(int x, int y, int w, int h);

static void copy_tex_sub_image_3d(GLenum target, int lvl, int xo, int yo, int zo, int x, int y, int w, int h)
{
    if (!C) return;
    level *l = level_3d(target, lvl);
    if (!l) return;
    if (xo < 0 || yo < 0 || zo < 0 || w < 0 || h < 0 || xo + w > l->w || yo + h > l->h || zo >= l->d) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (!w || !h) return;
    uint32_t *p = grab(x, y, w, h);
    if (!p) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    for (int j = 0; j < h; j++)
        memcpy(l->px + ((size_t)zo * l->h + yo + j) * l->w + xo, p + (size_t)j * w, (size_t)w * 4);
    free(p);
    texture *t = target_tex(0x806F);
    if (lvl == 0 && t->gen_mipmap) make_mipmaps_lv(t->lv);
}

/* ---- compressed textures: S3TC (EXT_texture_compression_s3tc) ----
 *
 * The blocks are decoded into the level's pixels when given; the blocks
 * as given are kept too, for glGetCompressedTexImage. */

static int s3tc_block_bytes(GLenum f)
{
    switch (f) {
    case 0x83F0: case 0x83F1: return 8;         /* COMPRESSED_RGB_S3TC_DXT1, RGBA_DXT1 */
    case 0x83F2: case 0x83F3: return 16;        /* RGBA_DXT3, RGBA_DXT5 */
    }
    return 0;
}

static int s3tc_size(GLenum f, int w, int h) { return ((w + 3) / 4) * ((h + 3) / 4) * s3tc_block_bytes(f); }

static void rgb565(unsigned c, int o[3])
{
    int r = c >> 11 & 31, g = c >> 5 & 63, b = c & 31;
    o[0] = r << 3 | r >> 2, o[1] = g << 2 | g >> 4, o[2] = b << 3 | b >> 2;
}

/* one 4x4 block into out (16 pixels, rows from the first) */
static void s3tc_block(GLenum f, const uint8_t *b, uint32_t out[16])
{
    int alpha[16];
    for (int i = 0; i < 16; i++) alpha[i] = 255;
    if (f == 0x83F2) {                          /* DXT3: four bits of alpha a texel */
        for (int i = 0; i < 16; i++) {
            int v = b[i / 2] >> ((i & 1) * 4) & 15;
            alpha[i] = v * 17;
        }
        b += 8;
    } else if (f == 0x83F3) {                   /* DXT5: two alphas and 3-bit steps between */
        int a0 = b[0], a1 = b[1], pal[8];
        pal[0] = a0, pal[1] = a1;
        if (a0 > a1)
            for (int i = 1; i < 7; i++) pal[i + 1] = ((7 - i) * a0 + i * a1 + 3) / 7;
        else {
            for (int i = 1; i < 5; i++) pal[i + 1] = ((5 - i) * a0 + i * a1 + 2) / 5;
            pal[6] = 0, pal[7] = 255;
        }
        uint64_t bits = 0;
        for (int i = 0; i < 6; i++) bits |= (uint64_t)b[2 + i] << (8 * i);
        for (int i = 0; i < 16; i++) alpha[i] = pal[bits >> (3 * i) & 7];
        b += 8;
    }
    unsigned c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    uint32_t idx = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    int p[4][4], e0[3], e1[3];
    rgb565(c0, e0), rgb565(c1, e1);
    for (int j = 0; j < 3; j++) {
        p[0][j] = e0[j], p[1][j] = e1[j];
        if (c0 > c1 || (f != 0x83F0 && f != 0x83F1)) {
            p[2][j] = (2 * e0[j] + e1[j] + 1) / 3;
            p[3][j] = (e0[j] + 2 * e1[j] + 1) / 3;
        } else {
            p[2][j] = (e0[j] + e1[j]) / 2;
            p[3][j] = 0;
        }
    }
    for (int k = 0; k < 4; k++) p[k][3] = 255;
    if (f == 0x83F1 && c0 <= c1) p[3][3] = 0;  /* DXT1 with alpha: the fourth is transparent */
    for (int i = 0; i < 16; i++) {
        const int *c = p[idx >> (2 * i) & 3];
        int a = f == 0x83F2 || f == 0x83F3 ? alpha[i] : c[3];
        out[i] = (uint32_t)a << 24 | (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | (uint32_t)c[2];
    }
}

/* the blocks of a w by h image into px (w by h), at block (bx0, by0) of a
 * level stride pixels wide */
static void s3tc_decode(GLenum f, const uint8_t *data, int w, int h, uint32_t *px, int stride, int x0, int y0, int lh)
{
    int bs = s3tc_block_bytes(f), bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            uint32_t o[16];
            s3tc_block(f, data + ((size_t)by * bw + bx) * bs, o);
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++) {
                    int X = bx * 4 + x, Y = by * 4 + y;
                    if (X >= w || Y >= h || x0 + X >= stride || y0 + Y >= lh) continue;
                    px[(size_t)(y0 + Y) * stride + x0 + X] = o[y * 4 + x];
                }
        }
}

static void compressed_image(GLenum target, int lvl, GLenum fmt, int w, int h, int border, int size, const void *data)
{
    if (!C) return;
    if (target != GL_TEXTURE_2D && !is_face(target)) {
        if (target != 0x8064 && target != 0x851B) err(GL_INVALID_ENUM);   /* PROXY_TEXTURE_2D, _CUBE_MAP */
        return;
    }
    if (!s3tc_block_bytes(fmt)) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (is_face(target) && w != h) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (lvl < 0 || lvl >= MAX_LEVELS || w < 0 || h < 0 || w > 4096 || h > 4096 || border != 0 ||
        size != s3tc_size(fmt, w, h)) {
        err(GL_INVALID_VALUE);
        return;
    }
    uint32_t *px = NULL;
    uint8_t *blob = NULL;
    if (w && h) {
        if (!data) return;
        px = malloc((size_t)w * h * 4), blob = malloc((size_t)size);
        if (!px || !blob) {
            free(px), free(blob);
            err(GL_OUT_OF_MEMORY);
            return;
        }
        memcpy(blob, data, (size_t)size);
        s3tc_decode(fmt, blob, w, h, px, w, 0, 0, h);
    }
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv) {
        free(px), free(blob);
        return;
    }
    lv_free(&lv[lvl]);
    if (!is_face(target)) t->one_d = 0;
    lv[lvl] = (level){ .w = px ? w : 0, .h = px ? h : 0, .px = px, .blob = blob, .blob_size = px ? size : 0,
                       .blob_fmt = px ? fmt : 0 };
    if (lvl == 0 && t->gen_mipmap && px) make_mipmaps_lv(lv);
}

static void compressed_sub_image(GLenum target, int lvl, int xo, int yo, int w, int h, GLenum fmt, int size, const void *data)
{
    if (!C) return;
    if (target != GL_TEXTURE_2D && !is_face(target)) {
        err(GL_INVALID_ENUM);
        return;
    }
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv) return;
    if (lvl < 0 || lvl >= MAX_LEVELS || !lv[lvl].px || lv[lvl].blob_fmt != fmt) {
        err(GL_INVALID_OPERATION);
        return;
    }
    level *l = &lv[lvl];
    /* whole blocks only, but for the edge of the level */
    if (xo < 0 || yo < 0 || w < 0 || h < 0 || xo + w > l->w || yo + h > l->h || (xo & 3) || (yo & 3) ||
        ((w & 3) && xo + w != l->w) || ((h & 3) && yo + h != l->h)) {
        err(GL_INVALID_OPERATION);
        return;
    }
    if (size != s3tc_size(fmt, w, h)) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (!w || !h || !data) return;
    s3tc_decode(fmt, data, w, h, l->px, l->w, xo, yo, l->h);
    /* and into the kept blocks */
    int bs = s3tc_block_bytes(fmt), lbw = (l->w + 3) / 4, bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++)
        memcpy(l->blob + ((size_t)(yo / 4 + by) * lbw + xo / 4) * bs, (const uint8_t *)data + (size_t)by * bw * bs,
               (size_t)bw * bs);
    if (lvl == 0 && t->gen_mipmap) make_mipmaps_lv(lv);
}


/* a rectangle of the colour buffer, as 0xAARRGGBB, bottom row first */
static uint32_t *grab(int x, int y, int w, int h)
{
    uint32_t *p = calloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1), 4);
    if (!p) return NULL;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            if (C->color && sx >= 0 && sy >= 0 && sx < C->w && sy < C->h) p[(size_t)j * w + i] = C->color[(size_t)sy * C->w + sx];
        }
    if (color_transfer_on())            /* copies go through pixel transfer once */
        for (size_t i = 0; i < (size_t)w * h; i++) {
            float c[4];
            unpack4(p[i], c);
            color_transfer(c);
            p[i] = pack4(c);
        }
    return p;
}

/* one value to the program's type: colours and depths clamped and scaled
 * to the type's range, indices as they are */
static void put_value(uint8_t *q, GLenum type, float c, int index)
{
    if (index) {
        long v = (long)c;
        switch (type) {
        case GL_UNSIGNED_BYTE: case GL_BYTE: *q = (uint8_t)v; break;
        case GL_UNSIGNED_SHORT: case GL_SHORT: *(uint16_t *)q = (uint16_t)v; break;
        case GL_UNSIGNED_INT: case GL_INT: *(uint32_t *)q = (uint32_t)v; break;
        case GL_FLOAT: *(float *)q = (float)v; break;
        }
        return;
    }
    if (type != GL_FLOAT) c = clamp01(c);
    switch (type) {
    case GL_UNSIGNED_BYTE: *q = (uint8_t)(c * 255 + 0.5f); break;
    case GL_BYTE: *(int8_t *)q = (int8_t)(c * 127 + 0.5f); break;
    case GL_UNSIGNED_SHORT: *(uint16_t *)q = (uint16_t)(c * 65535 + 0.5f); break;
    case GL_SHORT: *(int16_t *)q = (int16_t)(c * 32767 + 0.5f); break;
    case GL_UNSIGNED_INT: *(uint32_t *)q = (uint32_t)(c * 4294967295.0 + 0.5); break;
    case GL_INT: *(int32_t *)q = (int32_t)(c * 2147483647.0 + 0.5); break;
    case GL_FLOAT: *(float *)q = c; break;
    }
}

static void read_pixels(int x, int y, int w, int h, GLenum format, GLenum type, void *out)
{
    rq_flush();
    if (!C || !out || w <= 0 || h <= 0) return;
    int nc, ts;
    GLenum e = layout(format, type, &nc, &ts);
    if (e) {
        err(e);
        return;
    }
    const packed_type *pt = packed(type);
    if (format == 0x1900) {             /* COLOR_INDEX: there are no indices in RGBA mode */
        err(GL_INVALID_OPERATION);
        return;
    }
    const uint32_t *src = read_buffer();
    int plain = !C->pack_row && !C->pack_skip_rows && !C->pack_skip_pixels && !C->pack_swap && !color_transfer_on();
    if (format == GL_BGRA && type == GL_UNSIGNED_BYTE && plain && src && x >= 0 && y >= 0 && x + w <= C->w &&
        y + h <= C->h) {
        /* the colour buffer's own layout: rows of 0xAARRGGBB */
        for (int j = 0; j < h; j++)
            memcpy(pack_dst(out, w, 4, 1, 0, j), src + (size_t)(y + j) * C->w + x, (size_t)w * 4);
        return;
    }
    int xfer = color_transfer_on();
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j, in = src && sx >= 0 && sy >= 0 && sx < C->w && sy < C->h;
            size_t at = (size_t)sy * C->w + sx;
            float o[4];
            int index = 0;
            if (format == 0x1902) {     /* DEPTH_COMPONENT */
                float d = in ? (float)C->depth[at] / (float)DEPTH_MAX : 1;
                o[0] = clamp01(d * C->depth_scale + C->depth_bias);
            } else if (format == GL_STENCIL_INDEX) {
                o[0] = (float)index_transfer(in && C->stencil ? C->stencil[at] : 0, 1, C->map_stencil);
                index = 1;
            } else {
                float v[4] = { 0, 0, 0, 0 };
                if (in) unpack4(src[at], v);
                if (xfer) color_transfer(v);
                switch (format) {
                case GL_RGB: o[0] = v[0], o[1] = v[1], o[2] = v[2]; break;
                case GL_BGR: o[0] = v[2], o[1] = v[1], o[2] = v[0]; break;
                case GL_RGBA: memcpy(o, v, 16); break;
                case GL_BGRA: o[0] = v[2], o[1] = v[1], o[2] = v[0], o[3] = v[3]; break;
                case GL_LUMINANCE: o[0] = clamp01(v[0] + v[1] + v[2]); break;
                case GL_LUMINANCE_ALPHA: o[0] = clamp01(v[0] + v[1] + v[2]), o[1] = v[3]; break;
                case GL_ALPHA: o[0] = v[3]; break;
                case 0x1903: o[0] = v[0]; break;
                case 0x1904: o[0] = v[1]; break;
                case 0x1905: o[0] = v[2]; break;
                }
            }
            uint8_t *q = pack_dst(out, w, nc, ts, i, j);
            if (pt) {
                packed_encode(pt, o, q);
                swap_out(q, ts);
                continue;
            }
            for (int k = 0; k < nc; k++, q += ts) {
                put_value(q, type, o[k], index);
                swap_out(q, ts);
            }
        }
}

/* glDrawPixels: image pixel (x, y) covers the window rectangle from
 * raster + zoom * (x, y) to raster + zoom * (x + 1, y + 1), and makes a
 * fragment for each pixel whose centre is in it (zoom may be negative:
 * glPixelZoom(1, -1) draws a top-down image) */
static void zoom_span(float r, float z, int i, int *a, int *b)
{
    float p = r + z * i, q = r + z * (i + 1);
    if (p > q) {
        float t = p;
        p = q, q = t;
    }
    *a = (int)ceilf(p - 0.5f);
    *b = (int)ceilf(q - 0.5f);      /* centres in [p, q) */
}

static void draw_pixels(int w, int h, GLenum format, GLenum type, const void *pixels)
{
    rq_flush();
    if (!C || !C->raster_valid || w <= 0 || h <= 0) return;
    if (C->render_mode != GL_RENDER) {
        report_raster(GL_DRAW_PIXEL_TOKEN);
        return;
    }
    if (!C->color) fit();
    if (format == 0x1902 || format == GL_STENCIL_INDEX) {
        float *v = unpack_values(w, h, format, type, pixels);
        if (v) draw_values(w, h, format, v);
        free(v);
        return;
    }
    uint32_t *p = unpack_image(w, h, format, type, pixels);
    if (!p) return;
    int lx0, ly0, lx1, ly1;
    limits(&lx0, &ly0, &lx1, &ly1);
    float zx = C->zoom[0], zy = C->zoom[1];
    /* nothing per fragment but the write: copy */
    int plain = !C->depth_test && !C->blend && !C->alpha_test && !C->fog && !C->query &&
                (C->color_mask[0] & C->color_mask[1] & C->color_mask[2] & C->color_mask[3]);
    int *xa = malloc((size_t)w * 2 * sizeof(int));
    if (!xa) {
        free(p);
        err(GL_OUT_OF_MEMORY);
        return;
    }
    for (int x = 0; x < w; x++) {
        zoom_span(C->raster[0], zx, x, &xa[2 * x], &xa[2 * x + 1]);
        if (xa[2 * x] < lx0) xa[2 * x] = lx0;
        if (xa[2 * x + 1] > lx1) xa[2 * x + 1] = lx1;
    }
    for (int y = 0; y < h; y++) {
        int y0, y1;
        zoom_span(C->raster[1], zy, y, &y0, &y1);
        if (y0 < ly0) y0 = ly0;
        if (y1 > ly1) y1 = ly1;
        const uint32_t *src = p + (size_t)y * w;
        for (int py = y0; py < y1; py++) {
            uint32_t *dst = C->color + (size_t)py * C->w;
            if (plain && zx == 1) {
                /* one to one across: a whole run */
                int x0 = (int)ceilf(C->raster[0] - 0.5f), xs = lx0 - x0 > 0 ? lx0 - x0 : 0;
                int xe = lx1 - x0 < w ? lx1 - x0 : w;
                if (xe > xs) memcpy(dst + x0 + xs, src + xs, (size_t)(xe - xs) * 4);
                continue;
            }
            for (int x = 0; x < w; x++)
                for (int px = xa[2 * x]; px < xa[2 * x + 1]; px++) {
                    if (plain) {
                        dst[px] = src[x];
                        continue;
                    }
                    float c[4];
                    unpack4(src[x], c);
                    fragment(px, py, C->raster[2], c, NULL, NULL, 1, NULL, NULL);
                }
        }
    }
    free(xa);
    free(p);
}

/* ---- vertex arrays ---- */

/* where an array's data is: in its buffer object at its offset, or
 * where the program said */
static void array_fix(array *a)
{
    if (!a->buf) a->ptr = a->uptr;
    else if (a->buf->dead || !a->buf->data) a->ptr = NULL;
    else a->ptr = a->buf->data + (uintptr_t)a->uptr;
}

/* after a buffer's bytes moved (glBufferData) or it went away: the
 * current context's arrays, before they are read */
static void arrays_fresh(void)
{
    glctx *g = C->share ? C->share : C;
    if (C->arrays_gen == g->buf_gen) return;
    array *all[] = { &C->va, &C->na, &C->ca, &C->ta, &C->ta_other, &C->ea, &C->ia, &C->sa, &C->fa };
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) array_fix(all[i]);
    C->arrays_gen = g->buf_gen;
}

static float array_comp(const array *a, int i, int k, int norm)
{
    int ts = a->type == GL_DOUBLE ? 8 : type_size(a->type);
    size_t stride = a->stride ? (size_t)a->stride : (size_t)a->size * ts;
    const uint8_t *p = (const uint8_t *)a->ptr + (size_t)i * stride + (size_t)k * ts;
    switch (a->type) {
    case GL_FLOAT: return *(const float *)p;
    case GL_DOUBLE: return (float)*(const double *)p;
    case GL_SHORT: return norm ? *(const int16_t *)p * (1 / 32767.0f) : *(const int16_t *)p;
    case GL_INT: return norm ? (float)(*(const int32_t *)p / 2147483647.0) : (float)*(const int32_t *)p;
    case GL_BYTE: return norm ? *(const int8_t *)p * (1 / 127.0f) : *(const int8_t *)p;
    case GL_UNSIGNED_BYTE: return norm ? *p * (1 / 255.0f) : *p;
    case GL_UNSIGNED_SHORT: return norm ? *(const uint16_t *)p * (1 / 65535.0f) : *(const uint16_t *)p;
    case GL_UNSIGNED_INT: return norm ? (float)(*(const uint32_t *)p / 4294967295.0) : (float)*(const uint32_t *)p;
    }
    return 0;
}

static void array_element(int i)
{
    if (i < 0) return;
    arrays_fresh();
    int did = units_in();
    if (C->ea.on && C->ea.ptr) x_edge_flag(array_comp(&C->ea, i, 0, 0) != 0);
    if (C->ia.on && C->ia.ptr) x_index(array_comp(&C->ia, i, 0, 0));
    if (C->ta_other.on && C->ta_other.ptr) {
        const array *a = &C->ta_other;
        x_multi_texcoord(0x84C1, array_comp(a, i, 0, 0), a->size > 1 ? array_comp(a, i, 1, 0) : 0,
                         a->size > 2 ? array_comp(a, i, 2, 0) : 0, a->size > 3 ? array_comp(a, i, 3, 0) : 1);
    }
    if (C->ca.on && C->ca.ptr)
        x_color(array_comp(&C->ca, i, 0, 1), array_comp(&C->ca, i, 1, 1), array_comp(&C->ca, i, 2, 1),
                C->ca.size > 3 ? array_comp(&C->ca, i, 3, 1) : 1);
    if (C->sa.on && C->sa.ptr)
        x_secondary_color(array_comp(&C->sa, i, 0, 1), array_comp(&C->sa, i, 1, 1), array_comp(&C->sa, i, 2, 1));
    if (C->fa.on && C->fa.ptr) x_fog_coord(array_comp(&C->fa, i, 0, 0));
    if (C->na.on && C->na.ptr) x_normal(array_comp(&C->na, i, 0, 1), array_comp(&C->na, i, 1, 1), array_comp(&C->na, i, 2, 1));
    if (C->ta.on && C->ta.ptr)
        x_texcoord(array_comp(&C->ta, i, 0, 0), C->ta.size > 1 ? array_comp(&C->ta, i, 1, 0) : 0,
                   C->ta.size > 2 ? array_comp(&C->ta, i, 2, 0) : 0, C->ta.size > 3 ? array_comp(&C->ta, i, 3, 0) : 1);
    if (C->va.on && C->va.ptr)
        x_vertex(array_comp(&C->va, i, 0, 0), array_comp(&C->va, i, 1, 0), C->va.size > 2 ? array_comp(&C->va, i, 2, 0) : 0,
                 C->va.size > 3 ? array_comp(&C->va, i, 3, 0) : 1);
    units_out(did);
}

static void set_array(array *a, int size, GLenum type, GLsizei stride, const void *ptr)
{
    if (!C) return;
    if (stride < 0 || size < 1 || size > 4) {
        err(GL_INVALID_VALUE);
        return;
    }
    a->size = size, a->type = type, a->stride = stride, a->uptr = ptr;
    a->buf = C->array_buf;
    array_fix(a);
}

static array *client_array(GLenum e)
{
    switch (e) {
    case GL_VERTEX_ARRAY: return &C->va;
    case GL_NORMAL_ARRAY: return &C->na;
    case GL_COLOR_ARRAY: return &C->ca;
    case GL_TEXTURE_COORD_ARRAY: return &C->ta;
    case GL_EDGE_FLAG_ARRAY: return &C->ea;
    case GL_INDEX_ARRAY: return &C->ia;
    case 0x845E: return &C->sa;         /* SECONDARY_COLOR_ARRAY */
    case 0x8457: return &C->fa;         /* FOG_COORDINATE_ARRAY */
    }
    return NULL;
}

/* ---- glPushAttrib ---- */

struct saved {
    GLbitfield mask;
    glctx s;
};

#define ATTR_MAX 16

static void push_attrib(GLbitfield mask)
{
    if (!C) return;
    if (C->nattr >= ATTR_MAX) {
        err(GL_STACK_OVERFLOW);
        return;
    }
    if (!C->attr && !(C->attr = calloc(ATTR_MAX, sizeof *C->attr))) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    C->attr[C->nattr].mask = mask;
    C->attr[C->nattr].s = *C;
    C->nattr++;
}

#define RESTORE(field) memcpy(&C->field, &s->field, sizeof C->field)

static void pop_attrib(void)
{
    if (!C) return;
    if (C->nattr <= 0) {
        err(GL_STACK_UNDERFLOW);
        return;
    }
    C->nattr--;
    GLbitfield m = C->attr[C->nattr].mask;
    const glctx *s = &C->attr[C->nattr].s;
    /* the units in the order they were saved in, the active one back with
     * the texture bit, as it is part of it */
    int turned = s->active_unit != C->active_unit;
    if (turned) swap_units(), C->active_unit = s->active_unit;
    if (m & 0x40000) {
        texunit *o = &C->other;
        const texunit *so = &s->other;
        o->tex2d = so->tex2d, o->bound = so->bound, o->env_mode = so->env_mode;
        o->tex1d = so->tex1d, o->bound1d = so->bound1d, o->gen = so->gen, o->env_lod_bias = so->env_lod_bias;
        o->tex3d = so->tex3d, o->bound3d = so->bound3d, o->texcube = so->texcube, o->boundcube = so->boundcube;
        o->comb = so->comb;
        memcpy(o->env_color, so->env_color, sizeof o->env_color);
        turned = 0;
    }
    if (m & 0x2000) {
        C->other.tex2d = s->other.tex2d, C->other.tex1d = s->other.tex1d;
        C->other.tex3d = s->other.tex3d, C->other.texcube = s->other.texcube;
        memcpy(C->other.gen.on, s->other.gen.on, sizeof C->other.gen.on);
        memcpy(C->gen.on, s->gen.on, sizeof C->gen.on);
    }
    if (m & 0x1) memcpy(C->cur_tex1, s->cur_tex1, sizeof C->cur_tex1), RESTORE(edge_flag), RESTORE(cur_index);
    if (m & 0x4) RESTORE(line_stipple_on), RESTORE(stipple_factor), RESTORE(stipple_pattern);
    if (m & 0x8) RESTORE(poly_stipple_on);
    if (m & 0x10) RESTORE(poly_stipple);
    if (m & 0x2000) RESTORE(line_stipple_on), RESTORE(poly_stipple_on), RESTORE(logic_on), RESTORE(index_logic_on);
    if (m & 0x200) RESTORE(clear_accum);
    if (m & 0x20) {                     /* PIXEL_MODE */
        RESTORE(px_scale), RESTORE(px_bias), RESTORE(depth_scale), RESTORE(depth_bias), RESTORE(map_color);
        RESTORE(map_stencil), RESTORE(index_shift), RESTORE(index_offset), RESTORE(zoom), RESTORE(read_buffer);
    }
    if (m & 0x4000) RESTORE(draw_buffer);
    if (m & 0x4020) apply_buffers();
    if (m & 0x12000) RESTORE(m1_on), RESTORE(m2_on), RESTORE(auto_normal);    /* ENABLE, EVAL */
    if (m & 0x10000) RESTORE(grid1_n), RESTORE(grid2_un), RESTORE(grid2_vn), RESTORE(grid1), RESTORE(grid2);
    if (m & 0x4000) RESTORE(logic_on), RESTORE(index_logic_on), RESTORE(logic_op), RESTORE(clear_index), RESTORE(index_mask);
    if (m & 0x1) RESTORE(cur_col), RESTORE(cur_nrm), RESTORE(cur_tex), RESTORE(raster), RESTORE(raster_col), RESTORE(raster_valid);
    if (m & 0x2) RESTORE(point_size), RESTORE(point_min), RESTORE(point_max), RESTORE(point_fade), RESTORE(point_att);
    if (m & 0x1) RESTORE(cur_sec), RESTORE(cur_fogc);
    if (m & 0x40) RESTORE(light_color_ctl);
    if (m & 0x80) RESTORE(fog_src), RESTORE(color_sum_on);
    if (m & 0x2000) RESTORE(color_sum_on), RESTORE(rescale_normal);
    if (m & 0x1000) RESTORE(rescale_normal);
    if (m & 0x4) RESTORE(line_width);
    if (m & 0x8) {
        RESTORE(cull), RESTORE(cull_face), RESTORE(front_face), RESTORE(poly_mode), RESTORE(poly_offset_fill);
        RESTORE(offset_factor), RESTORE(offset_units);
    }
    if (m & 0x40) {
        RESTORE(lighting), RESTORE(color_material), RESTORE(cm_face), RESTORE(cm_mode), RESTORE(light_ambient);
        RESTORE(two_side), RESTORE(local_viewer), RESTORE(lights), RESTORE(mat), RESTORE(shade);
    }
    if (m & 0x80) RESTORE(fog), RESTORE(fog_mode), RESTORE(fog_density), RESTORE(fog_start), RESTORE(fog_end), RESTORE(fog_color);
    if (m & 0x100) RESTORE(depth_test), RESTORE(depth_func), RESTORE(depth_write), RESTORE(clear_depth);
    if (m & 0x400) {
        RESTORE(stencil_test), RESTORE(stencil_func), RESTORE(stencil_ref), RESTORE(stencil_mask);
        RESTORE(stencil_write), RESTORE(stencil_fail), RESTORE(stencil_zfail), RESTORE(stencil_zpass);
        RESTORE(clear_stencil);
    }
    if (m & 0x800) RESTORE(vx), RESTORE(vy), RESTORE(vw), RESTORE(vh), RESTORE(zn), RESTORE(zf);
    if (m & 0x1000) RESTORE(mode), RESTORE(normalize), RESTORE(clip_on), RESTORE(clip_eye);
    if (m & 0x2000) {
        RESTORE(depth_test), RESTORE(blend), RESTORE(cull), RESTORE(tex2d), RESTORE(alpha_test), RESTORE(fog);
        RESTORE(lighting), RESTORE(color_material), RESTORE(normalize), RESTORE(scissor_test), RESTORE(poly_offset_fill);
        RESTORE(stencil_test), RESTORE(clip_on), RESTORE(tex1d), RESTORE(tex3d), RESTORE(texcube);
        for (int i = 0; i < MAX_LIGHTS; i++) C->lights[i].on = s->lights[i].on;
    }
    if (m & 0x4000) {
        RESTORE(alpha_test), RESTORE(alpha_func), RESTORE(alpha_ref), RESTORE(blend), RESTORE(blend_src);
        RESTORE(blend_dst), RESTORE(clear_color), RESTORE(color_mask), RESTORE(blend_src_a), RESTORE(blend_dst_a);
        RESTORE(blend_eq), RESTORE(blend_eq_a), RESTORE(blend_color);
    }
    if (m & 0x40000) RESTORE(tex2d), RESTORE(bound), RESTORE(env_mode), RESTORE(env_color), RESTORE(tex1d), RESTORE(bound1d), RESTORE(gen);
    if (m & 0x40000) RESTORE(env_lod_bias), RESTORE(comb), RESTORE(tex3d), RESTORE(bound3d), RESTORE(texcube), RESTORE(boundcube);
    if (m & 0x80000) RESTORE(scissor_test), RESTORE(scissor);
    if (turned) swap_units(), C->active_unit ^= 1;
    C->mv_inv_ok = 0;
}

/* ---- queries ---- */

static int get_values(GLenum p, double *o)
{
    if (!C) return 0;
    int *f = cap_flag(p);
    if (f) {
        o[0] = *f;
        return 1;
    }
    const float *m = NULL;
    switch (p) {
    case GL_VIEWPORT: o[0] = C->vx, o[1] = C->vy, o[2] = C->vw, o[3] = C->vh; return 4;
    case GL_SCISSOR_BOX: for (int i = 0; i < 4; i++) o[i] = C->scissor[i]; return 4;
    case GL_DEPTH_RANGE: o[0] = C->zn, o[1] = C->zf; return 2;
    case GL_MATRIX_MODE: o[0] = C->mode; return 1;
    case GL_MODELVIEW_MATRIX: m = C->mv[C->nmv - 1].m; break;
    case GL_PROJECTION_MATRIX: m = C->pr[C->npr - 1].m; break;
    case GL_TEXTURE_MATRIX: m = C->tx[C->ntx - 1].m; break;
    case GL_MODELVIEW_STACK_DEPTH: o[0] = C->nmv; return 1;
    case GL_PROJECTION_STACK_DEPTH: o[0] = C->npr; return 1;
    case 0xBA5: o[0] = C->ntx; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: o[0] = STACK_MV; return 1;
    case GL_MAX_PROJECTION_STACK_DEPTH: case GL_MAX_TEXTURE_STACK_DEPTH: o[0] = STACK_OTHER; return 1;
    case GL_MAX_TEXTURE_SIZE: o[0] = 4096; return 1;
    case GL_MAX_LIGHTS: o[0] = MAX_LIGHTS; return 1;
    case GL_MAX_CLIP_PLANES: o[0] = 6; return 1;
    case GL_MAX_LIST_NESTING: o[0] = MAX_LIST_DEPTH; return 1;
    case GL_MAX_VIEWPORT_DIMS: o[0] = o[1] = 4096; return 2;
    case 0xD35: o[0] = ATTR_MAX; return 1;           /* MAX_ATTRIB_STACK_DEPTH */
    case 0xD3B: o[0] = 4; return 1;                  /* MAX_CLIENT_ATTRIB_STACK_DEPTH */
    case 0xBB1: o[0] = C->nclient; return 1;         /* CLIENT_ATTRIB_STACK_DEPTH */
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: o[0] = 8; return 1;
    case GL_DEPTH_BITS: o[0] = 24; return 1;
    case GL_STENCIL_BITS: o[0] = 8; return 1;
    case 0xD58: case 0xD59: case 0xD5A: case 0xD5B: o[0] = 16; return 1;   /* ACCUM_{RED..ALPHA}_BITS */
    case 0xB80: for (int i = 0; i < 4; i++) o[i] = C->clear_accum[i]; return 4;        /* ACCUM_CLEAR_VALUE */
    case GL_STENCIL_CLEAR_VALUE: o[0] = (float)C->clear_stencil; return 1;
    case GL_STENCIL_FUNC: o[0] = (float)C->stencil_func; return 1;
    case GL_STENCIL_VALUE_MASK: o[0] = (float)C->stencil_mask; return 1;
    case GL_STENCIL_FAIL: o[0] = (float)C->stencil_fail; return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL: o[0] = (float)C->stencil_zfail; return 1;
    case GL_STENCIL_PASS_DEPTH_PASS: o[0] = (float)C->stencil_zpass; return 1;
    case GL_STENCIL_REF: o[0] = (float)C->stencil_ref; return 1;
    case GL_STENCIL_WRITEMASK: o[0] = (float)C->stencil_write; return 1;
    case GL_STENCIL_TEST: o[0] = (float)C->stencil_test; return 1;
    case 0xD50: o[0] = 0; return 1;                  /* SUBPIXEL_BITS (well, 8; few ask) */
    case GL_DOUBLEBUFFER: o[0] = 1; return 1;
    case 0xC31: o[0] = 1; return 1;                  /* RGBA_MODE */
    case GL_TEXTURE_BINDING_2D: o[0] = C->bound; return 1;
    case 0x8068: o[0] = C->bound1d; return 1;              /* GL_TEXTURE_BINDING_1D */
    case 0x806A: o[0] = C->bound3d; return 1;              /* GL_TEXTURE_BINDING_3D */
    case 0x8514: o[0] = C->boundcube; return 1;            /* GL_TEXTURE_BINDING_CUBE_MAP */
    case 0x8073: o[0] = MAX_3D_SIZE; return 1;             /* GL_MAX_3D_TEXTURE_SIZE */
    case 0x851C: o[0] = MAX_CUBE_SIZE; return 1;           /* GL_MAX_CUBE_MAP_TEXTURE_SIZE */
    case 0x806D: o[0] = C->unpack_skip_images; return 1;   /* UNPACK_SKIP_IMAGES */
    case 0x806E: o[0] = C->unpack_image_height; return 1;  /* UNPACK_IMAGE_HEIGHT */
    case 0x806B: o[0] = C->pack_skip_images; return 1;     /* PACK_SKIP_IMAGES */
    case 0x806C: o[0] = C->pack_image_height; return 1;    /* PACK_IMAGE_HEIGHT */
    case GL_CURRENT_COLOR: for (int i = 0; i < 4; i++) o[i] = C->cur_col[i]; return 4;
    case GL_CURRENT_NORMAL: for (int i = 0; i < 3; i++) o[i] = C->cur_nrm[i]; return 3;
    case GL_CURRENT_TEXTURE_COORDS:
        for (int i = 0; i < 4; i++) o[i] = C->active_unit ? C->cur_tex1[i] : C->cur_tex[i];
        return 4;
    case 0x84E0: o[0] = 0x84C0 + C->active_unit; return 1;     /* GL_ACTIVE_TEXTURE_ARB */
    case 0x84E1: o[0] = 0x84C0 + C->client_unit; return 1;     /* GL_CLIENT_ACTIVE_TEXTURE_ARB */
    case 0x84E2: o[0] = 2; return 1;                           /* GL_MAX_TEXTURE_UNITS_ARB */
    case 0x835C: o[0] = 0x835E + C->active_unit; return 1;     /* GL_SELECTED_TEXTURE_SGIS */
    case 0x835D: o[0] = 2; return 1;                           /* GL_MAX_TEXTURES_SGIS */
    /* 1.5 buffer object bindings: the target's, then each array's */
    case 0x8894: o[0] = C->array_buf ? C->array_buf->name : 0; return 1;   /* ARRAY_BUFFER_BINDING */
    case 0x8895: o[0] = C->elem_buf ? C->elem_buf->name : 0; return 1;     /* ELEMENT_ARRAY_BUFFER_BINDING */
    case 0x8896: o[0] = C->va.buf ? C->va.buf->name : 0; return 1;
    case 0x8897: o[0] = C->na.buf ? C->na.buf->name : 0; return 1;
    case 0x8898: o[0] = C->ca.buf ? C->ca.buf->name : 0; return 1;
    case 0x8899: o[0] = C->ia.buf ? C->ia.buf->name : 0; return 1;
    case 0x889A: o[0] = C->ta.buf ? C->ta.buf->name : 0; return 1;
    case 0x889B: o[0] = C->ea.buf ? C->ea.buf->name : 0; return 1;
    case 0x889C: o[0] = C->sa.buf ? C->sa.buf->name : 0; return 1;
    case 0x889D: o[0] = C->fa.buf ? C->fa.buf->name : 0; return 1;
    case 0xB07: for (int i = 0; i < 4; i++) o[i] = C->raster[i]; return 4;   /* CURRENT_RASTER_POSITION */
    case 0xB08: o[0] = C->raster_valid; return 1;
    case GL_DEPTH_FUNC: o[0] = C->depth_func; return 1;
    case GL_DEPTH_WRITEMASK: o[0] = C->depth_write; return 1;
    case GL_DEPTH_CLEAR_VALUE: o[0] = C->clear_depth; return 1;
    case GL_BLEND_SRC: o[0] = C->blend_src; return 1;
    case GL_BLEND_DST: o[0] = C->blend_dst; return 1;
    case 0x80C8: o[0] = C->blend_dst; return 1;                /* BLEND_DST_RGB */
    case 0x80C9: o[0] = C->blend_src; return 1;                /* BLEND_SRC_RGB */
    case 0x80CA: o[0] = C->blend_dst_a; return 1;              /* BLEND_DST_ALPHA */
    case 0x80CB: o[0] = C->blend_src_a; return 1;              /* BLEND_SRC_ALPHA */
    case 0x8009: o[0] = C->blend_eq; return 1;                 /* BLEND_EQUATION(_RGB) */
    case 0x883D: o[0] = C->blend_eq_a; return 1;               /* BLEND_EQUATION_ALPHA */
    case 0x8005: for (int i = 0; i < 4; i++) o[i] = C->blend_color[i]; return 4;   /* BLEND_COLOR */
    case GL_CULL_FACE_MODE: o[0] = C->cull_face; return 1;
    case GL_FRONT_FACE: o[0] = C->front_face; return 1;
    case GL_SHADE_MODEL: o[0] = C->shade; return 1;
    case GL_POLYGON_MODE: o[0] = C->poly_mode[0], o[1] = C->poly_mode[1]; return 2;
    case GL_ALPHA_TEST_FUNC: o[0] = C->alpha_func; return 1;
    case GL_ALPHA_TEST_REF: o[0] = C->alpha_ref; return 1;
    case GL_COLOR_CLEAR_VALUE: for (int i = 0; i < 4; i++) o[i] = C->clear_color[i]; return 4;
    case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; i++) o[i] = C->color_mask[i]; return 4;
    case GL_FOG_MODE: o[0] = C->fog_mode; return 1;
    case GL_FOG_DENSITY: o[0] = C->fog_density; return 1;
    case 0x8450: o[0] = C->fog_src; return 1;                  /* FOG_COORDINATE_SOURCE */
    case 0x8453: o[0] = C->cur_fogc; return 1;                 /* CURRENT_FOG_COORDINATE */
    case 0x8459: for (int i = 0; i < 4; i++) o[i] = C->cur_sec[i]; return 4;   /* CURRENT_SECONDARY_COLOR */
    case 0x81F8: o[0] = C->light_color_ctl; return 1;          /* LIGHT_MODEL_COLOR_CONTROL */
    case 0x845E: o[0] = C->sa.on; return 1;                    /* SECONDARY_COLOR_ARRAY */
    case 0x845A: o[0] = C->sa.size; return 1;
    case 0x845B: o[0] = C->sa.type; return 1;
    case 0x845C: o[0] = C->sa.stride; return 1;
    case 0x8457: o[0] = C->fa.on; return 1;                    /* FOG_COORDINATE_ARRAY */
    case 0x8454: o[0] = C->fa.type; return 1;
    case 0x8455: o[0] = C->fa.stride; return 1;
    case 0x8126: o[0] = C->point_min; return 1;                /* POINT_SIZE_MIN */
    case 0x8127: o[0] = C->point_max; return 1;                /* POINT_SIZE_MAX */
    case 0x8128: o[0] = C->point_fade; return 1;               /* POINT_FADE_THRESHOLD_SIZE */
    case 0x8129: for (int i = 0; i < 3; i++) o[i] = C->point_att[i]; return 3;  /* POINT_DISTANCE_ATTENUATION */
    case 0x80E8: o[0] = 1 << 20; return 1;                     /* MAX_ELEMENTS_VERTICES */
    case 0x86A2: o[0] = 4; return 1;                           /* NUM_COMPRESSED_TEXTURE_FORMATS */
    case 0x86A3: for (int i = 0; i < 4; i++) o[i] = 0x83F0 + i; return 4;   /* COMPRESSED_TEXTURE_FORMATS */
    case 0x84EF: o[0] = C->compress_hint; return 1;            /* TEXTURE_COMPRESSION_HINT */
    case 0x80E9: o[0] = 1 << 20; return 1;                     /* MAX_ELEMENTS_INDICES */
    case 0x80A8: o[0] = 0; return 1;                           /* SAMPLE_BUFFERS */
    case 0x80A9: o[0] = 0; return 1;                           /* SAMPLES */
    case 0x80AA: o[0] = C->sample_cov; return 1;               /* SAMPLE_COVERAGE_VALUE */
    case 0x80AB: o[0] = C->sample_inv; return 1;               /* SAMPLE_COVERAGE_INVERT */
    case GL_FOG_START: o[0] = C->fog_start; return 1;
    case GL_FOG_END: o[0] = C->fog_end; return 1;
    case GL_FOG_COLOR: for (int i = 0; i < 4; i++) o[i] = C->fog_color[i]; return 4;
    case GL_LIGHT_MODEL_AMBIENT: for (int i = 0; i < 4; i++) o[i] = C->light_ambient[i]; return 4;
    case GL_LIGHT_MODEL_TWO_SIDE: o[0] = C->two_side; return 1;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: o[0] = C->local_viewer; return 1;
    case GL_COLOR_MATERIAL_FACE: o[0] = C->cm_face; return 1;
    case GL_COLOR_MATERIAL_PARAMETER: o[0] = C->cm_mode; return 1;
    case GL_LINE_WIDTH: o[0] = C->line_width; return 1;
    case GL_POINT_SIZE: o[0] = C->point_size; return 1;
    case 0xB12: case 0xB22: o[0] = 1, o[1] = 64; return 2;    /* POINT_SIZE_RANGE, LINE_WIDTH_RANGE */
    case GL_POLYGON_OFFSET_FACTOR: o[0] = C->offset_factor; return 1;
    case GL_POLYGON_OFFSET_UNITS: o[0] = C->offset_units; return 1;
    case GL_UNPACK_ALIGNMENT: o[0] = C->unpack_align; return 1;
    case GL_PACK_ALIGNMENT: o[0] = C->pack_align; return 1;
    case 0x0D16: o[0] = C->zoom[0]; return 1;  /* GL_ZOOM_X */
    case 0x0D17: o[0] = C->zoom[1]; return 1;  /* GL_ZOOM_Y */
    case GL_UNPACK_ROW_LENGTH: o[0] = C->unpack_row; return 1;
    case 0xCF0: o[0] = C->unpack_swap; return 1;
    case 0xCF1: o[0] = C->unpack_lsb; return 1;
    case 0xCF3: o[0] = C->unpack_skip_rows; return 1;
    case 0xCF4: o[0] = C->unpack_skip_pixels; return 1;
    case 0xD00: o[0] = C->pack_swap; return 1;
    case 0xD01: o[0] = C->pack_lsb; return 1;
    case 0xD02: o[0] = C->pack_row; return 1;
    case 0xD03: o[0] = C->pack_skip_rows; return 1;
    case 0xD04: o[0] = C->pack_skip_pixels; return 1;
    case 0xD10: o[0] = C->map_color; return 1;
    case 0xD11: o[0] = C->map_stencil; return 1;
    case 0xD12: o[0] = C->index_shift; return 1;
    case 0xD13: o[0] = C->index_offset; return 1;
    case 0xD14: o[0] = C->px_scale[0]; return 1;
    case 0xD15: o[0] = C->px_bias[0]; return 1;
    case 0xD18: o[0] = C->px_scale[1]; return 1;
    case 0xD19: o[0] = C->px_bias[1]; return 1;
    case 0xD1A: o[0] = C->px_scale[2]; return 1;
    case 0xD1B: o[0] = C->px_bias[2]; return 1;
    case 0xD1C: o[0] = C->px_scale[3]; return 1;
    case 0xD1D: o[0] = C->px_bias[3]; return 1;
    case 0xD1E: o[0] = C->depth_scale; return 1;
    case 0xD1F: o[0] = C->depth_bias; return 1;
    case 0xD34: o[0] = 256; return 1;                /* MAX_PIXEL_MAP_TABLE */
    case 0xCB0: case 0xCB1: case 0xCB2: case 0xCB3: case 0xCB4: case 0xCB5: case 0xCB6: case 0xCB7: case 0xCB8:
    case 0xCB9: o[0] = C->pmap_n[p - 0xCB0]; return 1;   /* PIXEL_MAP_*_SIZE */
    case 0xC01: o[0] = C->draw_buffer; return 1;     /* DRAW_BUFFER */
    case 0xC02: o[0] = C->read_buffer; return 1;     /* READ_BUFFER */
    case 0xC00: o[0] = 0; return 1;                  /* AUX_BUFFERS */
    case 0xC33: o[0] = 0; return 1;                  /* STEREO */
    case 0xB30: o[0] = C->compiling ? C->compile_mode : 0; return 1;  /* LIST_MODE */
    case 0xB32: o[0] = C->list_base; return 1;       /* LIST_BASE */
    case 0xB33: o[0] = C->compiling; return 1;       /* LIST_INDEX */
    case 0xBB0: o[0] = C->nattr; return 1;           /* ATTRIB_STACK_DEPTH */
    case GL_VERTEX_ARRAY: o[0] = C->va.on; return 1;
    case GL_NORMAL_ARRAY: o[0] = C->na.on; return 1;
    case GL_COLOR_ARRAY: o[0] = C->ca.on; return 1;
    case GL_TEXTURE_COORD_ARRAY: o[0] = C->ta.on; return 1;
    case GL_EDGE_FLAG_ARRAY: o[0] = C->ea.on; return 1;
    case GL_INDEX_ARRAY: o[0] = C->ia.on; return 1;
    case 0xB43: o[0] = C->edge_flag; return 1;                 /* GL_EDGE_FLAG */
    case 0xB25: o[0] = C->stipple_pattern; return 1;           /* GL_LINE_STIPPLE_PATTERN */
    case 0xB26: o[0] = C->stipple_factor; return 1;            /* GL_LINE_STIPPLE_REPEAT */
    case 0xBF0: o[0] = C->logic_op; return 1;                  /* GL_LOGIC_OP_MODE */
    case 0xB01: o[0] = C->cur_index; return 1;                 /* GL_CURRENT_INDEX */
    case 0xC20: o[0] = C->clear_index; return 1;                /* GL_INDEX_CLEAR_VALUE */
    case 0xD30: o[0] = MAX_EVAL_ORDER; return 1;                       /* GL_MAX_EVAL_ORDER */
    case 0xDD0: o[0] = C->grid1[0], o[1] = C->grid1[1]; return 2;      /* GL_MAP1_GRID_DOMAIN */
    case 0xDD1: o[0] = (float)C->grid1_n; return 1;                    /* GL_MAP1_GRID_SEGMENTS */
    case 0xDD2: for (int i = 0; i < 4; i++) o[i] = C->grid2[i]; return 4;          /* GL_MAP2_GRID_DOMAIN */
    case 0xDD3: o[0] = (float)C->grid2_un, o[1] = (float)C->grid2_vn; return 2;
    case 0xC40: o[0] = (float)C->render_mode; return 1;                /* GL_RENDER_MODE */
    case 0xD70: o[0] = (float)C->nnames; return 1;                     /* GL_NAME_STACK_DEPTH */
    case 0xD37: o[0] = MAX_NAMES; return 1;                            /* GL_MAX_NAME_STACK_DEPTH */
    case 0xDF4: o[0] = (float)C->sel_size; return 1;                   /* GL_SELECTION_BUFFER_SIZE */
    case 0xDF1: o[0] = (float)C->fb_size; return 1;                    /* GL_FEEDBACK_BUFFER_SIZE */
    case 0xDF2: o[0] = (float)C->fb_type; return 1;                    /* GL_FEEDBACK_BUFFER_TYPE */
    case 0xC21: o[0] = C->index_mask; return 1;                /* GL_INDEX_WRITEMASK */
    case GL_PERSPECTIVE_CORRECTION_HINT: case 0xC51: case 0xC52: case 0xC53: case 0xC54: o[0] = GL_DONT_CARE; return 1;
    case GL_TEXTURE_ENV_MODE: o[0] = C->env_mode; return 1;
    }
    if (m) {
        for (int i = 0; i < 16; i++) o[i] = m[i];
        return 16;
    }
    if (quiet_cap(p)) {
        o[0] = 0;
        return 1;
    }
    err(GL_INVALID_ENUM);
    return 0;
}

/* ---- opengl32: the calls a program makes ---- */

static float cv_b(GLbyte v) { return (2.0f * v + 1) * (1 / 255.0f); }
static float cv_ub(GLubyte v) { return v * (1 / 255.0f); }
static float cv_s(GLshort v) { return (2.0f * v + 1) * (1 / 65535.0f); }
static float cv_us(GLushort v) { return v * (1 / 65535.0f); }
static float cv_i(GLint v) { return (float)((2.0 * v + 1) / 4294967295.0); }
static float cv_ui(GLuint v) { return (float)(v / 4294967295.0); }
static float cv_f(GLfloat v) { return v; }
static float cv_d(GLdouble v) { return (float)v; }

#define VTX2(fn, T) WINAPI void fn(T x, T y) { x_vertex((float)x, (float)y, 0, 1); }
#define VTX3(fn, T) WINAPI void fn(T x, T y, T z) { x_vertex((float)x, (float)y, (float)z, 1); }
#define VTX4(fn, T) WINAPI void fn(T x, T y, T z, T w) { x_vertex((float)x, (float)y, (float)z, (float)w); }
#define VTXV(fn, T, n) \
    WINAPI void fn(const T *v) { x_vertex((float)v[0], (float)v[1], n > 2 ? (float)v[n > 2 ? 2 : 0] : 0, n > 3 ? (float)v[n > 3 ? 3 : 0] : 1); }

VTX2(opengl32_glVertex2f, GLfloat)
VTX2(opengl32_glVertex2d, GLdouble)
VTX2(opengl32_glVertex2i, GLint)
VTX2(opengl32_glVertex2s, GLshort)
VTX3(opengl32_glVertex3f, GLfloat)
VTX3(opengl32_glVertex3d, GLdouble)
VTX3(opengl32_glVertex3i, GLint)
VTX3(opengl32_glVertex3s, GLshort)
VTX4(opengl32_glVertex4f, GLfloat)
VTX4(opengl32_glVertex4d, GLdouble)
VTX4(opengl32_glVertex4i, GLint)
VTX4(opengl32_glVertex4s, GLshort)
VTXV(opengl32_glVertex2fv, GLfloat, 2)
VTXV(opengl32_glVertex2dv, GLdouble, 2)
VTXV(opengl32_glVertex2iv, GLint, 2)
VTXV(opengl32_glVertex2sv, GLshort, 2)
VTXV(opengl32_glVertex3fv, GLfloat, 3)
VTXV(opengl32_glVertex3dv, GLdouble, 3)
VTXV(opengl32_glVertex3iv, GLint, 3)
VTXV(opengl32_glVertex3sv, GLshort, 3)
VTXV(opengl32_glVertex4fv, GLfloat, 4)
VTXV(opengl32_glVertex4dv, GLdouble, 4)
VTXV(opengl32_glVertex4iv, GLint, 4)
VTXV(opengl32_glVertex4sv, GLshort, 4)

#define COL3(fn, T, cv) WINAPI void fn(T r, T g, T b) { x_color(cv(r), cv(g), cv(b), 1); }
#define COL4(fn, T, cv) WINAPI void fn(T r, T g, T b, T a) { x_color(cv(r), cv(g), cv(b), cv(a)); }
#define COL3V(fn, T, cv) WINAPI void fn(const T *v) { x_color(cv(v[0]), cv(v[1]), cv(v[2]), 1); }
#define COL4V(fn, T, cv) WINAPI void fn(const T *v) { x_color(cv(v[0]), cv(v[1]), cv(v[2]), cv(v[3])); }

COL3(opengl32_glColor3b, GLbyte, cv_b)
COL3(opengl32_glColor3ub, GLubyte, cv_ub)
COL3(opengl32_glColor3s, GLshort, cv_s)
COL3(opengl32_glColor3us, GLushort, cv_us)
COL3(opengl32_glColor3i, GLint, cv_i)
COL3(opengl32_glColor3ui, GLuint, cv_ui)
COL3(opengl32_glColor3f, GLfloat, cv_f)
COL3(opengl32_glColor3d, GLdouble, cv_d)
COL4(opengl32_glColor4b, GLbyte, cv_b)
COL4(opengl32_glColor4ub, GLubyte, cv_ub)
COL4(opengl32_glColor4s, GLshort, cv_s)
COL4(opengl32_glColor4us, GLushort, cv_us)
COL4(opengl32_glColor4i, GLint, cv_i)
COL4(opengl32_glColor4ui, GLuint, cv_ui)
COL4(opengl32_glColor4f, GLfloat, cv_f)
COL4(opengl32_glColor4d, GLdouble, cv_d)
COL3V(opengl32_glColor3bv, GLbyte, cv_b)
COL3V(opengl32_glColor3ubv, GLubyte, cv_ub)
COL3V(opengl32_glColor3sv, GLshort, cv_s)
COL3V(opengl32_glColor3usv, GLushort, cv_us)
COL3V(opengl32_glColor3iv, GLint, cv_i)
COL3V(opengl32_glColor3uiv, GLuint, cv_ui)
COL3V(opengl32_glColor3fv, GLfloat, cv_f)
COL3V(opengl32_glColor3dv, GLdouble, cv_d)
COL4V(opengl32_glColor4bv, GLbyte, cv_b)
COL4V(opengl32_glColor4ubv, GLubyte, cv_ub)
COL4V(opengl32_glColor4sv, GLshort, cv_s)
COL4V(opengl32_glColor4usv, GLushort, cv_us)
COL4V(opengl32_glColor4iv, GLint, cv_i)
COL4V(opengl32_glColor4uiv, GLuint, cv_ui)
COL4V(opengl32_glColor4fv, GLfloat, cv_f)
COL4V(opengl32_glColor4dv, GLdouble, cv_d)

#define NRM(fn, T, cv) WINAPI void fn(T x, T y, T z) { x_normal(cv(x), cv(y), cv(z)); }
#define NRMV(fn, T, cv) WINAPI void fn(const T *v) { x_normal(cv(v[0]), cv(v[1]), cv(v[2])); }

NRM(opengl32_glNormal3b, GLbyte, cv_b)
NRM(opengl32_glNormal3s, GLshort, cv_s)
NRM(opengl32_glNormal3i, GLint, cv_i)
NRM(opengl32_glNormal3f, GLfloat, cv_f)
NRM(opengl32_glNormal3d, GLdouble, cv_d)
NRMV(opengl32_glNormal3bv, GLbyte, cv_b)
NRMV(opengl32_glNormal3sv, GLshort, cv_s)
NRMV(opengl32_glNormal3iv, GLint, cv_i)
NRMV(opengl32_glNormal3fv, GLfloat, cv_f)
NRMV(opengl32_glNormal3dv, GLdouble, cv_d)

#define TC1(fn, T) WINAPI void fn(T s) { x_texcoord((float)s, 0, 0, 1); }
#define TC2(fn, T) WINAPI void fn(T s, T t) { x_texcoord((float)s, (float)t, 0, 1); }
#define TC3(fn, T) WINAPI void fn(T s, T t, T r) { x_texcoord((float)s, (float)t, (float)r, 1); }
#define TC4(fn, T) WINAPI void fn(T s, T t, T r, T q) { x_texcoord((float)s, (float)t, (float)r, (float)q); }
#define TCV(fn, T, n) \
    WINAPI void fn(const T *v) \
    { x_texcoord((float)v[0], n > 1 ? (float)v[n > 1] : 0, n > 2 ? (float)v[n > 2 ? 2 : 0] : 0, n > 3 ? (float)v[n > 3 ? 3 : 0] : 1); }

TC1(opengl32_glTexCoord1f, GLfloat)
TC1(opengl32_glTexCoord1d, GLdouble)
TC1(opengl32_glTexCoord1i, GLint)
TC1(opengl32_glTexCoord1s, GLshort)
TC2(opengl32_glTexCoord2f, GLfloat)
TC2(opengl32_glTexCoord2d, GLdouble)
TC2(opengl32_glTexCoord2i, GLint)
TC2(opengl32_glTexCoord2s, GLshort)
TC3(opengl32_glTexCoord3f, GLfloat)
TC3(opengl32_glTexCoord3d, GLdouble)
TC3(opengl32_glTexCoord3i, GLint)
TC3(opengl32_glTexCoord3s, GLshort)
TC4(opengl32_glTexCoord4f, GLfloat)
TC4(opengl32_glTexCoord4d, GLdouble)
TC4(opengl32_glTexCoord4i, GLint)
TC4(opengl32_glTexCoord4s, GLshort)
TCV(opengl32_glTexCoord1fv, GLfloat, 1)
TCV(opengl32_glTexCoord1dv, GLdouble, 1)
TCV(opengl32_glTexCoord1iv, GLint, 1)
TCV(opengl32_glTexCoord1sv, GLshort, 1)
TCV(opengl32_glTexCoord2fv, GLfloat, 2)
TCV(opengl32_glTexCoord2dv, GLdouble, 2)
TCV(opengl32_glTexCoord2iv, GLint, 2)
TCV(opengl32_glTexCoord2sv, GLshort, 2)
TCV(opengl32_glTexCoord3fv, GLfloat, 3)
TCV(opengl32_glTexCoord3dv, GLdouble, 3)
TCV(opengl32_glTexCoord3iv, GLint, 3)
TCV(opengl32_glTexCoord3sv, GLshort, 3)
TCV(opengl32_glTexCoord4fv, GLfloat, 4)
TCV(opengl32_glTexCoord4dv, GLdouble, 4)
TCV(opengl32_glTexCoord4iv, GLint, 4)
TCV(opengl32_glTexCoord4sv, GLshort, 4)

#define RP2(fn, T) WINAPI void fn(T x, T y) { x_raster_pos((float)x, (float)y, 0, 1); }
#define RP3(fn, T) WINAPI void fn(T x, T y, T z) { x_raster_pos((float)x, (float)y, (float)z, 1); }
#define RP4(fn, T) WINAPI void fn(T x, T y, T z, T w) { x_raster_pos((float)x, (float)y, (float)z, (float)w); }
#define RPV(fn, T, n) \
    WINAPI void fn(const T *v) { x_raster_pos((float)v[0], (float)v[1], n > 2 ? (float)v[n > 2 ? 2 : 0] : 0, n > 3 ? (float)v[n > 3 ? 3 : 0] : 1); }

RP2(opengl32_glRasterPos2f, GLfloat)
RP2(opengl32_glRasterPos2d, GLdouble)
RP2(opengl32_glRasterPos2i, GLint)
RP2(opengl32_glRasterPos2s, GLshort)
RP3(opengl32_glRasterPos3f, GLfloat)
RP3(opengl32_glRasterPos3d, GLdouble)
RP3(opengl32_glRasterPos3i, GLint)
RP3(opengl32_glRasterPos3s, GLshort)
RP4(opengl32_glRasterPos4f, GLfloat)
RP4(opengl32_glRasterPos4d, GLdouble)
RP4(opengl32_glRasterPos4i, GLint)
RP4(opengl32_glRasterPos4s, GLshort)
RPV(opengl32_glRasterPos2fv, GLfloat, 2)
RPV(opengl32_glRasterPos2dv, GLdouble, 2)
RPV(opengl32_glRasterPos2iv, GLint, 2)
RPV(opengl32_glRasterPos2sv, GLshort, 2)
RPV(opengl32_glRasterPos3fv, GLfloat, 3)
RPV(opengl32_glRasterPos3dv, GLdouble, 3)
RPV(opengl32_glRasterPos3iv, GLint, 3)
RPV(opengl32_glRasterPos3sv, GLshort, 3)
RPV(opengl32_glRasterPos4fv, GLfloat, 4)
RPV(opengl32_glRasterPos4dv, GLdouble, 4)
RPV(opengl32_glRasterPos4iv, GLint, 4)
RPV(opengl32_glRasterPos4sv, GLshort, 4)

#define RECT_(fn, T) \
    WINAPI void fn(T x1, T y1, T x2, T y2) \
    { \
        x_begin(GL_POLYGON); \
        x_vertex((float)x1, (float)y1, 0, 1), x_vertex((float)x2, (float)y1, 0, 1); \
        x_vertex((float)x2, (float)y2, 0, 1), x_vertex((float)x1, (float)y2, 0, 1); \
        x_end(); \
    }
#define RECTV(fn, T) \
    WINAPI void fn(const T *a, const T *b) \
    { \
        x_begin(GL_POLYGON); \
        x_vertex((float)a[0], (float)a[1], 0, 1), x_vertex((float)b[0], (float)a[1], 0, 1); \
        x_vertex((float)b[0], (float)b[1], 0, 1), x_vertex((float)a[0], (float)b[1], 0, 1); \
        x_end(); \
    }
RECT_(opengl32_glRectf, GLfloat)
RECT_(opengl32_glRectd, GLdouble)
RECT_(opengl32_glRecti, GLint)
RECT_(opengl32_glRects, GLshort)
RECTV(opengl32_glRectfv, GLfloat)
RECTV(opengl32_glRectdv, GLdouble)
RECTV(opengl32_glRectiv, GLint)
RECTV(opengl32_glRectsv, GLshort)

WINAPI void opengl32_glBegin(GLenum mode) { x_begin(mode); }
WINAPI void opengl32_glEnd(void) { x_end(); }

/* matrices */
WINAPI void opengl32_glMatrixMode(GLenum m) { x_matrix_mode(m); }
WINAPI void opengl32_glLoadIdentity(void) { x_load_identity(); }
WINAPI void opengl32_glLoadMatrixf(const GLfloat *m) { x_load_matrix(m); }
WINAPI void opengl32_glMultMatrixf(const GLfloat *m) { x_mult_matrix(m); }
WINAPI void opengl32_glPushMatrix(void) { x_push(); }
WINAPI void opengl32_glPopMatrix(void) { x_pop(); }

WINAPI void opengl32_glLoadMatrixd(const GLdouble *m)
{
    float f[16];
    for (int i = 0; i < 16; i++) f[i] = (float)m[i];
    x_load_matrix(f);
}

WINAPI void opengl32_glMultMatrixd(const GLdouble *m)
{
    float f[16];
    for (int i = 0; i < 16; i++) f[i] = (float)m[i];
    x_mult_matrix(f);
}

static void translate(double x, double y, double z)
{
    float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, (float)x, (float)y, (float)z, 1 };
    x_mult_matrix(m);
}

static void scale(double x, double y, double z)
{
    float m[16] = { (float)x, 0, 0, 0, 0, (float)y, 0, 0, 0, 0, (float)z, 0, 0, 0, 0, 1 };
    x_mult_matrix(m);
}

static void rotate(double deg, double x, double y, double z)
{
    double l = sqrt(x * x + y * y + z * z);
    if (l == 0) return;
    x /= l, y /= l, z /= l;
    double a = deg * (3.14159265358979323846 / 180), c = cos(a), s = sin(a), t = 1 - c;
    float m[16] = {
        (float)(t * x * x + c),     (float)(t * x * y + s * z), (float)(t * x * z - s * y), 0,
        (float)(t * x * y - s * z), (float)(t * y * y + c),     (float)(t * y * z + s * x), 0,
        (float)(t * x * z + s * y), (float)(t * y * z - s * x), (float)(t * z * z + c),     0,
        0,                          0,                          0,                          1,
    };
    x_mult_matrix(m);
}

static void frustum(double l, double r, double b, double t, double n, double f)
{
    if (n <= 0 || f <= 0 || l == r || b == t || n == f) {
        if (C) err(GL_INVALID_VALUE);
        return;
    }
    float m[16] = {
        (float)(2 * n / (r - l)), 0, 0, 0,
        0, (float)(2 * n / (t - b)), 0, 0,
        (float)((r + l) / (r - l)), (float)((t + b) / (t - b)), (float)(-(f + n) / (f - n)), -1,
        0, 0, (float)(-2 * f * n / (f - n)), 0,
    };
    x_mult_matrix(m);
}

static void ortho(double l, double r, double b, double t, double n, double f)
{
    if (l == r || b == t || n == f) {
        if (C) err(GL_INVALID_VALUE);
        return;
    }
    float m[16] = {
        (float)(2 / (r - l)), 0, 0, 0,
        0, (float)(2 / (t - b)), 0, 0,
        0, 0, (float)(-2 / (f - n)), 0,
        (float)(-(r + l) / (r - l)), (float)(-(t + b) / (t - b)), (float)(-(f + n) / (f - n)), 1,
    };
    x_mult_matrix(m);
}

WINAPI void opengl32_glTranslatef(GLfloat x, GLfloat y, GLfloat z) { translate(x, y, z); }
WINAPI void opengl32_glTranslated(GLdouble x, GLdouble y, GLdouble z) { translate(x, y, z); }
WINAPI void opengl32_glScalef(GLfloat x, GLfloat y, GLfloat z) { scale(x, y, z); }
WINAPI void opengl32_glScaled(GLdouble x, GLdouble y, GLdouble z) { scale(x, y, z); }
WINAPI void opengl32_glRotatef(GLfloat a, GLfloat x, GLfloat y, GLfloat z) { rotate(a, x, y, z); }
WINAPI void opengl32_glRotated(GLdouble a, GLdouble x, GLdouble y, GLdouble z) { rotate(a, x, y, z); }
WINAPI void opengl32_glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) { frustum(l, r, b, t, n, f); }
WINAPI void opengl32_glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) { ortho(l, r, b, t, n, f); }

/* state */
WINAPI void opengl32_glEnable(GLenum cap) { x_enable(cap, 1); }
WINAPI void opengl32_glDisable(GLenum cap) { x_enable(cap, 0); }

WINAPI GLboolean opengl32_glIsEnabled(GLenum cap)
{
    if (!C) return 0;
    int *f = cap_flag(cap);
    if (f) return *f != 0;
    array *a = client_array(cap);
    if (a) return a->on != 0;
    if (!quiet_cap(cap)) err(GL_INVALID_ENUM);
    return 0;
}

WINAPI void opengl32_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { x_viewport(x, y, w, h); }
WINAPI void opengl32_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { x_scissor(x, y, w, h); }
WINAPI void opengl32_glClear(GLbitfield mask) { x_clear(mask); }

WINAPI void opengl32_glDepthRange(GLclampd n, GLclampd f)
{
    if (!C) return;
    float v[2] = { (float)n, (float)f };
    RECF(OP_DEPTHRANGE, 0, 0, v, 2);
    C->zn = clamp01(v[0]), C->zf = clamp01(v[1]);
}

WINAPI void opengl32_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    if (!C) return;
    float v[4] = { clamp01(r), clamp01(g), clamp01(b), clamp01(a) };
    RECF(OP_CLEARCOLOR, 0, 0, v, 4);
    memcpy(C->clear_color, v, sizeof v);
}

WINAPI void opengl32_glClearDepth(GLclampd d)
{
    if (!C) return;
    float v = (float)d;
    RECF(OP_CLEARDEPTH, 0, 0, &v, 1);
    C->clear_depth = v;
}

WINAPI void opengl32_glClearStencil(GLint s)
{
    if (!C) return;
    RECE(OP_CLEARSTENCIL, (GLenum)s, 0, 0);
    C->clear_stencil = s;
}
WINAPI void opengl32_glClearIndex(GLfloat c) { if (C) C->clear_index = c; }
static float clamp_pm1(float v) { return v < -1 ? -1 : v > 1 ? 1 : v; }

WINAPI void opengl32_glClearAccum(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (!C) return;
    float f[4] = { r, g, b, a };
    RECF(OP_CLEARACCUM, 0, 0, f, 4);
    for (int i = 0; i < 4; i++) C->clear_accum[i] = clamp_pm1(f[i]);
}

WINAPI void opengl32_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    if (!C) return;
    GLenum m = (r != 0) | (g != 0) << 1 | (b != 0) << 2 | (a != 0) << 3;
    RECE(OP_COLORMASK, m, 0, 0);
    for (int i = 0; i < 4; i++) C->color_mask[i] = m >> i & 1;
}

WINAPI void opengl32_glDepthFunc(GLenum f)
{
    if (!C) return;
    RECE(OP_DEPTHFUNC, f, 0, 0);
    C->depth_func = f;
}

WINAPI void opengl32_glDepthMask(GLboolean on)
{
    if (!C) return;
    RECE(OP_DEPTHMASK, on, 0, 0);
    C->depth_write = on != 0;
}

WINAPI void opengl32_glBlendFunc(GLenum s, GLenum d)
{
    if (!C) return;
    RECE(OP_BLENDFUNC, s, d, 0);
    C->blend_src = C->blend_src_a = s, C->blend_dst = C->blend_dst_a = d;
}

WINAPI void opengl32_glAlphaFunc(GLenum f, GLclampf ref)
{
    if (!C) return;
    float r = clamp01(ref);
    RECF(OP_ALPHAFUNC, f, 0, &r, 1);
    C->alpha_func = f, C->alpha_ref = r;
}

WINAPI void opengl32_glCullFace(GLenum m)
{
    if (!C) return;
    RECE(OP_CULLFACE, m, 0, 0);
    C->cull_face = m;
}

WINAPI void opengl32_glFrontFace(GLenum m)
{
    if (!C) return;
    RECE(OP_FRONTFACE, m, 0, 0);
    C->front_face = m;
}

WINAPI void opengl32_glShadeModel(GLenum m)
{
    if (!C) return;
    RECE(OP_SHADE, m, 0, 0);
    C->shade = m;
}

WINAPI void opengl32_glPolygonMode(GLenum face, GLenum mode)
{
    if (!C) return;
    RECE(OP_POLYMODE, face, mode, 0);
    if (face != GL_BACK) C->poly_mode[0] = mode;
    if (face != GL_FRONT) C->poly_mode[1] = mode;
}

WINAPI void opengl32_glPolygonOffset(GLfloat factor, GLfloat units)
{
    if (!C) return;
    float v[2] = { factor, units };
    RECF(OP_POLYOFFSET, 0, 0, v, 2);
    C->offset_factor = factor, C->offset_units = units;
}

WINAPI void opengl32_glLineWidth(GLfloat w)
{
    if (!C) return;
    RECF(OP_LINEWIDTH, 0, 0, &w, 1);
    if (w <= 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    C->line_width = w;
}

WINAPI void opengl32_glPointSize(GLfloat s)
{
    if (!C) return;
    RECF(OP_POINTSIZE, 0, 0, &s, 1);
    if (s <= 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    C->point_size = s;
}

WINAPI void opengl32_glHint(GLenum target, GLenum mode)
{
    if (!C) return;
    if (mode != 0x1100 && mode != 0x1101 && mode != 0x1102) {     /* DONT_CARE, FASTEST, NICEST */
        err(GL_INVALID_ENUM);
        return;
    }
    if (target == 0x84EF) C->compress_hint = mode;              /* TEXTURE_COMPRESSION_HINT; the others change nothing */
}
WINAPI void opengl32_glLineStipple(GLint factor, GLushort pattern)
{
    if (!C) return;
    RECE(OP_LINESTIPPLE, (GLenum)factor, pattern, 0);
    C->stipple_factor = factor < 1 ? 1 : factor > 256 ? 256 : factor;
    C->stipple_pattern = pattern;
}

/* the 32x32 pattern as rows of 4 bytes, most significant bit first */
static void x_polygon_stipple(const uint8_t *rows)
{
    if (!C) return;
    if (C->compiling && !C->replaying) {
        uint8_t *copy = malloc(128);
        if (copy) memcpy(copy, rows, 128);
        if (rec(OP_POLYSTIPPLE, 0, 0, 0, NULL, 0, copy)) return;
    }
    memcpy(C->poly_stipple, rows, 128);
}

WINAPI void opengl32_glPolygonStipple(const GLubyte *mask)
{
    if (!C || !mask) return;
    uint8_t *rows = unpack_bits(32, 32, mask);
    if (rows) x_polygon_stipple(rows);
    free(rows);
}

WINAPI void opengl32_glGetPolygonStipple(GLubyte *mask)
{
    if (!C || !mask) return;
    pack_bits(32, 32, C->poly_stipple, mask);
}
static void x_clip_plane(GLenum which, const float *eq)
{
    if (!C) return;
    if (which < GL_CLIP_PLANE0 || which >= GL_CLIP_PLANE0 + 6) {
        err(GL_INVALID_ENUM);
        return;
    }
    RECF(OP_CLIPPLANE, which, 0, eq, 4);
    /* kept in eye space: the plane times the inverse of the modelview */
    double mm[16], mi[16];
    for (int i = 0; i < 16; i++) mm[i] = C->mv[C->nmv - 1].m[i];
    if (!invert4(mm, mi)) return;
    double *e = C->clip_eye[which - GL_CLIP_PLANE0];
    for (int c = 0; c < 4; c++) {
        double d = 0;
        for (int r = 0; r < 4; r++) d += eq[r] * mi[c * 4 + r];
        e[c] = d;
    }
}

WINAPI void opengl32_glClipPlane(GLenum which, const GLdouble *eq)
{
    if (!eq) return;
    float f[4] = { (float)eq[0], (float)eq[1], (float)eq[2], (float)eq[3] };
    x_clip_plane(which, f);
}

WINAPI void opengl32_glGetClipPlane(GLenum which, GLdouble *eq)
{
    if (!C || !eq) return;
    if (which < GL_CLIP_PLANE0 || which >= GL_CLIP_PLANE0 + 6) {
        err(GL_INVALID_ENUM);
        return;
    }
    memcpy(eq, C->clip_eye[which - GL_CLIP_PLANE0], 4 * sizeof *eq);
}
WINAPI void opengl32_glStencilFunc(GLenum f, GLint ref, GLuint mask)
{
    if (!C) return;
    if (f < GL_NEVER || f > GL_ALWAYS) {
        err(GL_INVALID_ENUM);
        return;
    }
    RECE(OP_STENCILFUNC, f, (GLenum)ref, mask);
    C->stencil_func = f, C->stencil_ref = ref < 0 ? 0 : ref > 255 ? 255 : ref, C->stencil_mask = mask;
}

WINAPI void opengl32_glStencilMask(GLuint mask)
{
    if (!C) return;
    RECE(OP_STENCILMASK, mask, 0, 0);
    C->stencil_write = mask;
}

WINAPI void opengl32_glStencilOp(GLenum fail, GLenum zfail, GLenum zpass)
{
    if (!C) return;
    RECE(OP_STENCILOP, fail, zfail, zpass);
    C->stencil_fail = fail, C->stencil_zfail = zfail, C->stencil_zpass = zpass;
}
WINAPI void opengl32_glLogicOp(GLenum op)
{
    if (!C) return;
    RECE(OP_LOGICOP, op, 0, 0);
    if (op < 0x1500 || op > 0x150F) {
        err(GL_INVALID_ENUM);
        return;
    }
    C->logic_op = op;
}
static void x_draw_buffer(GLenum b)
{
    rq_flush();
    if (!C) return;
    RECE(OP_DRAWBUFFER, b, 0, 0);
    int ok = buffer_ok(b, 1);
    if (ok <= 0) {
        err(ok < 0 ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
        return;
    }
    C->draw_buffer = b == 0x402 ? GL_BACK : b;
    apply_buffers();
}

static void x_read_buffer(GLenum b)
{
    rq_flush();
    if (!C) return;
    RECE(OP_READBUFFER, b, 0, 0);
    int ok = buffer_ok(b, 0);
    if (ok <= 0) {
        err(ok < 0 ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
        return;
    }
    C->read_buffer = b == 0x402 ? GL_BACK : b;
    apply_buffers();
}

WINAPI void opengl32_glDrawBuffer(GLenum b) { x_draw_buffer(b); }
WINAPI void opengl32_glReadBuffer(GLenum b) { x_read_buffer(b); }
static void x_edge_flag(int f)
{
    if (!C) return;
    RECE(OP_EDGEFLAG, f != 0, 0, 0);
    C->edge_flag = f != 0;
}

WINAPI void opengl32_glEdgeFlag(GLboolean f) { x_edge_flag(f); }
WINAPI void opengl32_glEdgeFlagv(const GLboolean *f) { if (f) x_edge_flag(*f); }

/* the colour index: kept, as there are no colour index pixel formats */
static void x_index(float c)
{
    if (!C) return;
    RECF(OP_INDEX, 0, 0, &c, 1);
    C->cur_index = c;
}

WINAPI void opengl32_glIndexi(GLint c) { x_index((float)c); }
WINAPI void opengl32_glIndexf(GLfloat c) { x_index(c); }
WINAPI void opengl32_glIndexd(GLdouble c) { x_index((float)c); }
WINAPI void opengl32_glIndexs(GLshort c) { x_index((float)c); }
WINAPI void opengl32_glIndexub(GLubyte c) { x_index((float)c); }
WINAPI void opengl32_glIndexiv(const GLint *c) { if (c) x_index((float)*c); }
WINAPI void opengl32_glIndexfv(const GLfloat *c) { if (c) x_index(*c); }
WINAPI void opengl32_glIndexdv(const GLdouble *c) { if (c) x_index((float)*c); }
WINAPI void opengl32_glIndexsv(const GLshort *c) { if (c) x_index((float)*c); }
WINAPI void opengl32_glIndexubv(const GLubyte *c) { if (c) x_index((float)*c); }
WINAPI void opengl32_glIndexMask(GLuint m) { if (C) C->index_mask = m; }
/* texture coordinate generation */
static void x_tex_gen(GLenum coord, GLenum pname, const float *v)
{
    if (!C) return;
    RECF(OP_TEXGEN, coord, pname, v, 4);
    if (coord < 0x2000 || coord > 0x2003) {         /* GL_S..GL_Q */
        err(GL_INVALID_ENUM);
        return;
    }
    int c = (int)(coord - 0x2000);
    switch (pname) {
    case 0x2500: {                                  /* GL_TEXTURE_GEN_MODE */
        GLenum m = (GLenum)v[0];
        /* SPHERE_MAP for s and t; NORMAL_MAP and REFLECTION_MAP (1.3) for s, t and r */
        if (m != 0x2400 && m != 0x2401 && !(m == 0x2402 && c < 2) && !((m == 0x8511 || m == 0x8512) && c < 3)) {
            err(GL_INVALID_ENUM);
            return;
        }
        C->gen.mode[c] = m;
        break;
    }
    case 0x2501: memcpy(C->gen.obj[c], v, 16); break;   /* GL_OBJECT_PLANE */
    case 0x2502: {                                  /* GL_EYE_PLANE: kept times the modelview's inverse */
        double m[16], inv[16];
        for (int i = 0; i < 16; i++) m[i] = C->mv[C->nmv - 1].m[i];
        if (!invert4(m, inv)) {
            memcpy(C->gen.eye[c], v, 16);
            break;
        }
        for (int j = 0; j < 4; j++) {
            double d = 0;
            for (int k = 0; k < 4; k++) d += v[k] * inv[j * 4 + k];
            C->gen.eye[c][j] = (float)d;
        }
        break;
    }
    default: err(GL_INVALID_ENUM);
    }
}

static void tex_gen_n(GLenum c, GLenum p, const float *v, int n)
{
    float f[4] = { 0, 0, 0, 0 };
    memcpy(f, v, (size_t)n * sizeof *f);
    x_tex_gen(c, p, f);
}

WINAPI void opengl32_glTexGeni(GLenum c, GLenum p, GLint v)
{
    float f = (float)v;
    tex_gen_n(c, p, &f, 1);
}
WINAPI void opengl32_glTexGenf(GLenum c, GLenum p, GLfloat v) { tex_gen_n(c, p, &v, 1); }
WINAPI void opengl32_glTexGend(GLenum c, GLenum p, GLdouble v)
{
    float f = (float)v;
    tex_gen_n(c, p, &f, 1);
}
WINAPI void opengl32_glTexGenfv(GLenum c, GLenum p, const GLfloat *v) { tex_gen_n(c, p, v, p == 0x2500 ? 1 : 4); }
WINAPI void opengl32_glTexGeniv(GLenum c, GLenum p, const GLint *v)
{
    float f[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < (p == 0x2500 ? 1 : 4); i++) f[i] = (float)v[i];
    x_tex_gen(c, p, f);
}
WINAPI void opengl32_glTexGendv(GLenum c, GLenum p, const GLdouble *v)
{
    float f[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < (p == 0x2500 ? 1 : 4); i++) f[i] = (float)v[i];
    x_tex_gen(c, p, f);
}

static int get_tex_gen(GLenum coord, GLenum p, double *o)
{
    if (!C) return 0;
    if (coord < 0x2000 || coord > 0x2003) {
        err(GL_INVALID_ENUM);
        return 0;
    }
    int c = (int)(coord - 0x2000);
    switch (p) {
    case 0x2500: o[0] = C->gen.mode[c]; return 1;
    case 0x2501: for (int i = 0; i < 4; i++) o[i] = C->gen.obj[c][i]; return 4;
    case 0x2502: for (int i = 0; i < 4; i++) o[i] = C->gen.eye[c][i]; return 4;
    }
    err(GL_INVALID_ENUM);
    return 0;
}

WINAPI void opengl32_glGetTexGendv(GLenum c, GLenum p, GLdouble *v)
{
    double o[4];
    int n = get_tex_gen(c, p, o);
    for (int i = 0; i < n; i++) v[i] = o[i];
}
WINAPI void opengl32_glGetTexGenfv(GLenum c, GLenum p, GLfloat *v)
{
    double o[4];
    int n = get_tex_gen(c, p, o);
    for (int i = 0; i < n; i++) v[i] = (float)o[i];
}
WINAPI void opengl32_glGetTexGeniv(GLenum c, GLenum p, GLint *v)
{
    double o[4];
    int n = get_tex_gen(c, p, o);
    for (int i = 0; i < n; i++) v[i] = (GLint)o[i];
}
/* the accumulation buffer's operations, over the scissor box: ACCUM and
 * LOAD read the colour buffer, RETURN writes it back through the colour
 * mask, MULT and ADD work on the buffer alone */
WINAPI void opengl32_glAccum(GLenum op, GLfloat v)
{
    rq_flush();
    if (!C) return;
    if (op < GL_ACCUM || op > GL_ADD) {
        err(GL_INVALID_ENUM);
        return;
    }
    RECF(OP_ACCUM, op, 0, &v, 1);
    if (C->render_mode != GL_RENDER) return;
    fit();
    if (!accum_buffer()) return;
    int x0, y0, x1, y1;
    limits(&x0, &y0, &x1, &y1);
    for (int y = y0; y < y1; y++) {
        float *a = C->accum + (size_t)y * C->w * 4;
        uint32_t *c = C->color + (size_t)y * C->w;
        for (int x = x0; x < x1; x++) {
            float *p = a + 4 * x, f[4];
            switch (op) {
            case GL_ACCUM:
                unpack4(c[x], f);
                for (int i = 0; i < 4; i++) p[i] = clamp_pm1(p[i] + f[i] * v);
                break;
            case GL_LOAD:
                unpack4(c[x], f);
                for (int i = 0; i < 4; i++) p[i] = clamp_pm1(f[i] * v);
                break;
            case GL_MULT:
                for (int i = 0; i < 4; i++) p[i] = clamp_pm1(p[i] * v);
                break;
            case GL_ADD:
                for (int i = 0; i < 4; i++) p[i] = clamp_pm1(p[i] + v);
                break;
            default: {                  /* GL_RETURN */
                float o[4];
                unpack4(c[x], o);
                for (int i = 0; i < 4; i++)
                    if (C->color_mask[i]) o[i] = p[i] * v;
                c[x] = pack4(o);
            }
            }
        }
    }
}
WINAPI void opengl32_glPixelZoom(GLfloat x, GLfloat y)
{
    if (!C) return;
    float f[2] = { x, y };
    RECF(OP_PIXELZOOM, 0, 0, f, 2);
    C->zoom[0] = x, C->zoom[1] = y;
}
static void pixel_transfer(GLenum p, float v)
{
    if (!C) return;
    RECF(OP_PIXELTRANSFER, p, 0, &v, 1);
    switch (p) {
    case 0xD10: C->map_color = v != 0; break;          /* MAP_COLOR */
    case 0xD11: C->map_stencil = v != 0; break;        /* MAP_STENCIL */
    case 0xD12: C->index_shift = (int)v; break;        /* INDEX_SHIFT */
    case 0xD13: C->index_offset = (int)v; break;       /* INDEX_OFFSET */
    case 0xD14: C->px_scale[0] = v; break;             /* RED_SCALE */
    case 0xD15: C->px_bias[0] = v; break;
    case 0xD18: C->px_scale[1] = v; break;             /* GREEN_SCALE */
    case 0xD19: C->px_bias[1] = v; break;
    case 0xD1A: C->px_scale[2] = v; break;             /* BLUE_SCALE */
    case 0xD1B: C->px_bias[2] = v; break;
    case 0xD1C: C->px_scale[3] = v; break;             /* ALPHA_SCALE */
    case 0xD1D: C->px_bias[3] = v; break;
    case 0xD1E: C->depth_scale = v; break;             /* DEPTH_SCALE */
    case 0xD1F: C->depth_bias = v; break;
    default: err(GL_INVALID_ENUM);
    }
}

WINAPI void opengl32_glPixelTransferf(GLenum p, GLfloat v) { pixel_transfer(p, v); }
WINAPI void opengl32_glPixelTransferi(GLenum p, GLint v) { pixel_transfer(p, (float)v); }

/* the pixel maps: I_TO_I .. A_TO_A, up to 256 entries; the ones indexed
 * by an index have a power of two of them */
static void pixel_map(GLenum map, int n, const float *v)
{
    if (!C) return;
    if (map < 0xC70 || map > 0xC79) {
        err(GL_INVALID_ENUM);
        return;
    }
    int m = (int)(map - 0xC70);
    if (n < 1 || n > 256 || (m <= 5 && (n & (n - 1)))) {
        err(GL_INVALID_VALUE);
        return;
    }
    float *copy = malloc((size_t)n * sizeof *copy);
    if (!copy) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    memcpy(copy, v, (size_t)n * sizeof *copy);
    if (C->compiling && !C->replaying) {
        float f = (float)n;
        if (rec(OP_PIXELMAP, map, 0, 0, &f, 1, copy)) return;
        float *mine = malloc((size_t)n * sizeof *mine);
        if (!mine) return;
        memcpy(mine, v, (size_t)n * sizeof *mine);
        copy = mine;
    }
    free(C->pmap[m]);
    C->pmap[m] = copy, C->pmap_n[m] = n;
}

/* colour maps hold [0,1]; the index maps (I_TO_I, S_TO_S) whole numbers */
static int index_map(GLenum map) { return map == 0xC70 || map == 0xC71; }

WINAPI void opengl32_glPixelMapfv(GLenum map, GLsizei n, const GLfloat *v)
{
    if (!v && n > 0) return;
    pixel_map(map, n, v);
}

WINAPI void opengl32_glPixelMapuiv(GLenum map, GLsizei n, const GLuint *v)
{
    if (!C || n < 1 || n > 256 || !v) {
        if (C) err(GL_INVALID_VALUE);
        return;
    }
    float f[256];
    for (int i = 0; i < n; i++) f[i] = index_map(map) ? (float)v[i] : (float)(v[i] / 4294967295.0);
    pixel_map(map, n, f);
}

WINAPI void opengl32_glPixelMapusv(GLenum map, GLsizei n, const GLushort *v)
{
    if (!C || n < 1 || n > 256 || !v) {
        if (C) err(GL_INVALID_VALUE);
        return;
    }
    float f[256];
    for (int i = 0; i < n; i++) f[i] = index_map(map) ? (float)v[i] : v[i] / 65535.0f;
    pixel_map(map, n, f);
}

static int get_pixel_map(GLenum map, float *o)
{
    if (!C) return 0;
    if (map < 0xC70 || map > 0xC79) {
        err(GL_INVALID_ENUM);
        return 0;
    }
    int m = (int)(map - 0xC70), n = C->pmap_n[m];
    for (int i = 0; i < n; i++) o[i] = C->pmap[m] ? C->pmap[m][i] : 0;
    return n;
}

WINAPI void opengl32_glGetPixelMapfv(GLenum map, GLfloat *v)
{
    float o[256];
    int n = get_pixel_map(map, o);
    for (int i = 0; i < n; i++) v[i] = o[i];
}

WINAPI void opengl32_glGetPixelMapuiv(GLenum map, GLuint *v)
{
    float o[256];
    int n = get_pixel_map(map, o);
    for (int i = 0; i < n; i++)
        v[i] = index_map(map) ? (GLuint)o[i] : (GLuint)(clamp01(o[i]) * 4294967295.0 + 0.5);
}

WINAPI void opengl32_glGetPixelMapusv(GLenum map, GLushort *v)
{
    float o[256];
    int n = get_pixel_map(map, o);
    for (int i = 0; i < n; i++) v[i] = index_map(map) ? (GLushort)o[i] : (GLushort)(clamp01(o[i]) * 65535 + 0.5f);
}
/* drawing into the front buffer shows when it is flushed */
static void show_front(void)
{
    rq_flush();
    if (!C || !C->color || !C->hwnd) return;
    if (C->draw_buffer == GL_FRONT_AND_BACK) {
        need_front();
        if (front_buffer()) memcpy(front_buffer(), back_buffer(), (size_t)C->w * C->h * 4);
    } else if (!is_front(C->draw_buffer))
        return;
    extern WINAPI HANDLE user32_GetDC(HANDLE);
    extern WINAPI int user32_ReleaseDC(HANDLE, HANDLE);
    HANDLE dc = user32_GetDC(C->hwnd);
    if (!dc) return;
    present(C, dc, front_buffer());
    user32_ReleaseDC(C->hwnd, dc);
}

WINAPI void opengl32_glFlush(void) { show_front(); }
WINAPI void opengl32_glFinish(void) { show_front(); }

/* the name stack: each change first writes the hit record for the names
 * it replaces; outside selection mode the calls do nothing */
WINAPI void opengl32_glInitNames(void)
{
    if (!C) return;
    REC0(OP_INITNAMES);
    if (C->render_mode != GL_SELECT) return;
    sel_flush();
    C->nnames = 0;
}

WINAPI void opengl32_glLoadName(GLuint n)
{
    if (!C) return;
    RECE(OP_LOADNAME, n, 0, 0);
    if (C->render_mode != GL_SELECT) return;
    if (!C->nnames) {
        err(GL_INVALID_OPERATION);
        return;
    }
    sel_flush();
    C->names[C->nnames - 1] = n;
}

WINAPI void opengl32_glPushName(GLuint n)
{
    if (!C) return;
    RECE(OP_PUSHNAME, n, 0, 0);
    if (C->render_mode != GL_SELECT) return;
    if (C->nnames == MAX_NAMES) {
        err(GL_STACK_OVERFLOW);
        return;
    }
    sel_flush();
    C->names[C->nnames++] = n;
}

WINAPI void opengl32_glPopName(void)
{
    if (!C) return;
    REC0(OP_POPNAME);
    if (C->render_mode != GL_SELECT) return;
    if (!C->nnames) {
        err(GL_STACK_UNDERFLOW);
        return;
    }
    sel_flush();
    C->nnames--;
}

WINAPI void opengl32_glPassThrough(GLfloat t)
{
    if (!C) return;
    RECF(OP_PASSTHROUGH, 0, 0, &t, 1);
    if (C->render_mode != GL_FEEDBACK) return;
    fb_put((float)GL_PASS_THROUGH_TOKEN);
    fb_put(t);
}

WINAPI void opengl32_glSelectBuffer(GLsizei n, GLuint *b)
{
    if (!C) return;
    if (n < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (C->render_mode == GL_SELECT) {
        err(GL_INVALID_OPERATION);
        return;
    }
    C->sel_buf = b, C->sel_size = b ? n : 0;
}

WINAPI void opengl32_glFeedbackBuffer(GLsizei n, GLenum type, GLfloat *b)
{
    if (!C) return;
    if (type < GL_2D || type > GL_4D_COLOR_TEXTURE) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (n < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (C->render_mode == GL_FEEDBACK) {
        err(GL_INVALID_OPERATION);
        return;
    }
    C->fb_buf = b, C->fb_size = b ? n : 0, C->fb_type = type;
}

/* leaving a mode returns what it gathered: hit records in selection mode,
 * values in feedback mode, -1 when the buffer was too small */
WINAPI GLint opengl32_glRenderMode(GLenum m)
{ rq_flush();
    if (!C) return 0;
    if (C->in_begin) {
        err(GL_INVALID_OPERATION);
        return 0;
    }
    if (m != GL_RENDER && m != GL_SELECT && m != GL_FEEDBACK) {
        err(GL_INVALID_ENUM);
        return 0;
    }
    if ((m == GL_SELECT && !C->sel_buf) || (m == GL_FEEDBACK && !C->fb_buf)) {
        err(GL_INVALID_OPERATION);
        return 0;
    }
    GLint r = 0;
    if (C->render_mode == GL_SELECT) {
        sel_flush();
        r = C->sel_over ? -1 : C->sel_hits;
    } else if (C->render_mode == GL_FEEDBACK)
        r = C->fb_over ? -1 : C->fb_used;
    C->render_mode = m;
    C->sel_used = C->sel_hits = C->sel_over = C->hit = 0;
    C->fb_used = C->fb_over = 0;
    if (m == GL_SELECT) C->nnames = 0;
    return r;
}

WINAPI GLenum opengl32_glGetError(void)
{
    if (!C) return 0;
    GLenum e = C->error;
    C->error = 0;
    return e;
}

/* lighting */
static void lightfv(GLenum l, GLenum p, const float *v)
{
    float f[4] = { v[0], 0, 0, 0 };
    if (p == GL_SPOT_DIRECTION) f[1] = v[1], f[2] = v[2];
    if (p == GL_AMBIENT || p == GL_DIFFUSE || p == GL_SPECULAR || p == GL_POSITION) memcpy(f, v, 16);
    x_light(l, p, f);
}

WINAPI void opengl32_glLightfv(GLenum l, GLenum p, const GLfloat *v) { lightfv(l, p, v); }
WINAPI void opengl32_glLightf(GLenum l, GLenum p, GLfloat v)
{
    float f[4] = { v, 0, 0, 0 };
    lightfv(l, p, f);
}
WINAPI void opengl32_glLighti(GLenum l, GLenum p, GLint v)
{
    float f[4] = { (float)v, 0, 0, 0 };
    lightfv(l, p, f);
}

WINAPI void opengl32_glLightiv(GLenum l, GLenum p, const GLint *v)
{
    int n = p == GL_SPOT_DIRECTION ? 3 : (p == GL_AMBIENT || p == GL_DIFFUSE || p == GL_SPECULAR || p == GL_POSITION) ? 4 : 1;
    float f[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < n; i++)
        f[i] = (p == GL_AMBIENT || p == GL_DIFFUSE || p == GL_SPECULAR) ? cv_i(v[i]) : (float)v[i];
    lightfv(l, p, f);
}

static void materialfv(GLenum face, GLenum p, const float *v)
{
    float f[4] = { v[0], 0, 0, 0 };
    if (p != GL_SHININESS) memcpy(f, v, 16);
    x_material(face, p, f);
}

WINAPI void opengl32_glMaterialfv(GLenum face, GLenum p, const GLfloat *v) { materialfv(face, p, v); }
WINAPI void opengl32_glMaterialf(GLenum face, GLenum p, GLfloat v)
{
    float f[4] = { v, 0, 0, 0 };
    materialfv(face, p, f);
}
WINAPI void opengl32_glMateriali(GLenum face, GLenum p, GLint v)
{
    float f[4] = { (float)v, 0, 0, 0 };
    materialfv(face, p, f);
}

WINAPI void opengl32_glMaterialiv(GLenum face, GLenum p, const GLint *v)
{
    float f[4] = { (float)v[0], 0, 0, 0 };
    if (p != GL_SHININESS)
        for (int i = 0; i < 4; i++) f[i] = cv_i(v[i]);
    materialfv(face, p, f);
}

static void light_modelfv(GLenum p, const float *v)
{
    float f[4] = { v[0], 0, 0, 0 };
    if (p == GL_LIGHT_MODEL_AMBIENT) memcpy(f, v, 16);
    x_light_model(p, f);
}

WINAPI void opengl32_glLightModelfv(GLenum p, const GLfloat *v) { light_modelfv(p, v); }
WINAPI void opengl32_glLightModelf(GLenum p, GLfloat v)
{
    float f[4] = { v, 0, 0, 0 };
    light_modelfv(p, f);
}
WINAPI void opengl32_glLightModeli(GLenum p, GLint v)
{
    float f[4] = { (float)v, 0, 0, 0 };
    light_modelfv(p, f);
}

WINAPI void opengl32_glLightModeliv(GLenum p, const GLint *v)
{
    float f[4] = { (float)v[0], 0, 0, 0 };
    if (p == GL_LIGHT_MODEL_AMBIENT)
        for (int i = 0; i < 4; i++) f[i] = cv_i(v[i]);
    light_modelfv(p, f);
}

WINAPI void opengl32_glColorMaterial(GLenum face, GLenum mode)
{
    if (!C) return;
    RECE(OP_COLORMAT, face, mode, 0);
    C->cm_face = face, C->cm_mode = mode;
}

WINAPI void opengl32_glGetLightfv(GLenum li, GLenum p, GLfloat *v)
{
    if (!C || li < GL_LIGHT0 || li >= GL_LIGHT0 + MAX_LIGHTS) return;
    light *l = &C->lights[li - GL_LIGHT0];
    switch (p) {
    case GL_AMBIENT: memcpy(v, l->ambient, 16); break;
    case GL_DIFFUSE: memcpy(v, l->diffuse, 16); break;
    case GL_SPECULAR: memcpy(v, l->specular, 16); break;
    case GL_POSITION: memcpy(v, l->position, 16); break;
    case GL_SPOT_DIRECTION: memcpy(v, l->spot_dir, 12); break;
    case GL_SPOT_EXPONENT: v[0] = l->spot_exp; break;
    case GL_SPOT_CUTOFF: v[0] = l->spot_cut; break;
    case GL_CONSTANT_ATTENUATION: v[0] = l->att[0]; break;
    case GL_LINEAR_ATTENUATION: v[0] = l->att[1]; break;
    case GL_QUADRATIC_ATTENUATION: v[0] = l->att[2]; break;
    }
}

WINAPI void opengl32_glGetMaterialfv(GLenum face, GLenum p, GLfloat *v)
{
    if (!C) return;
    material *m = &C->mat[face == GL_BACK];
    switch (p) {
    case GL_AMBIENT: memcpy(v, m->ambient, 16); break;
    case GL_DIFFUSE: memcpy(v, m->diffuse, 16); break;
    case GL_SPECULAR: memcpy(v, m->specular, 16); break;
    case GL_EMISSION: memcpy(v, m->emission, 16); break;
    case GL_SHININESS: v[0] = m->shininess; break;
    }
}

/* the integer forms: colours map [-1,1] onto the whole range of GLint,
 * everything else rounds to the nearest integer */
static GLint color_int(float c)
{
    double d = (double)(c < -1 ? -1 : c > 1 ? 1 : c) * 2147483647.0;
    return (GLint)(d < 0 ? d - 0.5 : d + 0.5);
}

static GLint round_int(float f) { return (GLint)(f < 0 ? f - 0.5f : f + 0.5f); }

WINAPI void opengl32_glGetLightiv(GLenum li, GLenum p, GLint *v)
{
    GLfloat f[4] = { 0, 0, 0, 0 };
    opengl32_glGetLightfv(li, p, f);
    int n = p == GL_SPOT_DIRECTION ? 3 : p == GL_AMBIENT || p == GL_DIFFUSE || p == GL_SPECULAR || p == GL_POSITION ? 4 : 1;
    int colour = p == GL_AMBIENT || p == GL_DIFFUSE || p == GL_SPECULAR;
    for (int i = 0; i < n; i++) v[i] = colour ? color_int(f[i]) : round_int(f[i]);
}

WINAPI void opengl32_glGetMaterialiv(GLenum face, GLenum p, GLint *v)
{
    GLfloat f[4] = { 0, 0, 0, 0 };
    opengl32_glGetMaterialfv(face, p, f);
    int n = p == GL_SHININESS ? 1 : 4;
    for (int i = 0; i < n; i++) v[i] = p == GL_SHININESS ? round_int(f[i]) : color_int(f[i]);
}

/* evaluators */
WINAPI void opengl32_glMap1f(GLenum t, GLfloat u1, GLfloat u2, GLint stride, GLint order, const GLfloat *p)
{
    map1_call(t, u1, u2, stride, order, p, NULL);
}
WINAPI void opengl32_glMap1d(GLenum t, GLdouble u1, GLdouble u2, GLint stride, GLint order, const GLdouble *p)
{
    map1_call(t, u1, u2, stride, order, NULL, p);
}
WINAPI void opengl32_glMap2f(GLenum t, GLfloat u1, GLfloat u2, GLint us, GLint uo, GLfloat v1, GLfloat v2, GLint vs, GLint vo,
                             const GLfloat *p)
{
    map2_call(t, u1, u2, us, uo, v1, v2, vs, vo, p, NULL);
}
WINAPI void opengl32_glMap2d(GLenum t, GLdouble u1, GLdouble u2, GLint us, GLint uo, GLdouble v1, GLdouble v2, GLint vs,
                             GLint vo, const GLdouble *p)
{
    map2_call(t, u1, u2, us, uo, v1, v2, vs, vo, NULL, p);
}
WINAPI void opengl32_glMapGrid1f(GLint n, GLfloat u1, GLfloat u2) { map_grid1(n, u1, u2); }
WINAPI void opengl32_glMapGrid1d(GLint n, GLdouble u1, GLdouble u2) { map_grid1(n, (float)u1, (float)u2); }
WINAPI void opengl32_glMapGrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2)
{
    map_grid2(un, u1, u2, vn, v1, v2);
}
WINAPI void opengl32_glMapGrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2)
{
    map_grid2(un, (float)u1, (float)u2, vn, (float)v1, (float)v2);
}
WINAPI void opengl32_glEvalCoord1f(GLfloat u) { eval_coord1(u); }
WINAPI void opengl32_glEvalCoord1d(GLdouble u) { eval_coord1((float)u); }
WINAPI void opengl32_glEvalCoord1fv(const GLfloat *u) { eval_coord1(u[0]); }
WINAPI void opengl32_glEvalCoord1dv(const GLdouble *u) { eval_coord1((float)u[0]); }
WINAPI void opengl32_glEvalCoord2f(GLfloat u, GLfloat v) { eval_coord2(u, v); }
WINAPI void opengl32_glEvalCoord2d(GLdouble u, GLdouble v) { eval_coord2((float)u, (float)v); }
WINAPI void opengl32_glEvalCoord2fv(const GLfloat *u) { eval_coord2(u[0], u[1]); }
WINAPI void opengl32_glEvalCoord2dv(const GLdouble *u) { eval_coord2((float)u[0], (float)u[1]); }
WINAPI void opengl32_glEvalPoint1(GLint i) { eval_point1(i); }
WINAPI void opengl32_glEvalPoint2(GLint i, GLint j) { eval_point2(i, j); }
WINAPI void opengl32_glEvalMesh1(GLenum mode, GLint i1, GLint i2) { eval_mesh1(mode, i1, i2); }
WINAPI void opengl32_glEvalMesh2(GLenum mode, GLint i1, GLint i2, GLint j1, GLint j2) { eval_mesh2(mode, i1, i2, j1, j2); }

WINAPI void opengl32_glGetMapdv(GLenum t, GLenum q, GLdouble *v)
{
    double o[MAX_EVAL_ORDER * MAX_EVAL_ORDER * 4];
    int n = get_map(t, q, o);
    for (int i = 0; i < n; i++) v[i] = o[i];
}
WINAPI void opengl32_glGetMapfv(GLenum t, GLenum q, GLfloat *v)
{
    double o[MAX_EVAL_ORDER * MAX_EVAL_ORDER * 4];
    int n = get_map(t, q, o);
    for (int i = 0; i < n; i++) v[i] = (float)o[i];
}
WINAPI void opengl32_glGetMapiv(GLenum t, GLenum q, GLint *v)
{
    double o[MAX_EVAL_ORDER * MAX_EVAL_ORDER * 4];
    int n = get_map(t, q, o);
    for (int i = 0; i < n; i++) v[i] = (GLint)(o[i] < 0 ? o[i] - 0.5 : o[i] + 0.5);
}

/* fog */
static void fogfv(GLenum p, const float *v)
{
    float f[4] = { v[0], 0, 0, 0 };
    if (p == GL_FOG_COLOR) memcpy(f, v, 16);
    x_fog(p, f);
}

WINAPI void opengl32_glFogfv(GLenum p, const GLfloat *v) { fogfv(p, v); }
WINAPI void opengl32_glFogf(GLenum p, GLfloat v)
{
    float f[4] = { v, 0, 0, 0 };
    fogfv(p, f);
}
WINAPI void opengl32_glFogi(GLenum p, GLint v)
{
    float f[4] = { (float)v, 0, 0, 0 };
    fogfv(p, f);
}

WINAPI void opengl32_glFogiv(GLenum p, const GLint *v)
{
    float f[4] = { (float)v[0], 0, 0, 0 };
    if (p == GL_FOG_COLOR)
        for (int i = 0; i < 4; i++) f[i] = cv_i(v[i]);
    fogfv(p, f);
}

/* textures */
WINAPI void opengl32_glGenTextures(GLsizei n, GLuint *names)
{
    if (!C || !names) return;
    glctx *g = owner();
    if (!g->next_tex) g->next_tex = 1;
    for (int i = 0; i < n; i++) {
        while (tex_find(g->next_tex, 0)) g->next_tex++;
        names[i] = g->next_tex++;
    }
}

WINAPI void opengl32_glDeleteTextures(GLsizei n, const GLuint *names)
{ rq_flush();
    if (!C || !names) return;
    for (int i = 0; i < n; i++) {
        if (!names[i]) continue;
        texture *t = tex_find(names[i], 0);
        if (!t) continue;
        tex_free(t);
        memset(t, 0, sizeof *t);
        if (C->bound == names[i]) C->bound = 0;
        if (C->other.bound == names[i]) C->other.bound = 0;
        if (C->bound1d == names[i]) C->bound1d = 0;
        if (C->other.bound1d == names[i]) C->other.bound1d = 0;
        if (C->bound3d == names[i]) C->bound3d = 0;
        if (C->other.bound3d == names[i]) C->other.bound3d = 0;
        if (C->boundcube == names[i]) C->boundcube = 0;
        if (C->other.boundcube == names[i]) C->other.boundcube = 0;
    }
}

WINAPI GLboolean opengl32_glIsTexture(GLuint name) { return C && name && tex_find(name, 0) != NULL; }

WINAPI GLboolean opengl32_glAreTexturesResident(GLsizei n, const GLuint *names, GLboolean *res)
{
    for (int i = 0; res && i < n; i++) res[i] = 1;
    return 1;
}

WINAPI void opengl32_glPrioritizeTextures(GLsizei n, const GLuint *names, const GLclampf *pri) {}
WINAPI void opengl32_glBindTexture(GLenum target, GLuint name) { x_bind_texture(target, name); }

WINAPI void opengl32_glTexImage2D(GLenum target, GLint lvl, GLint internal, GLsizei w, GLsizei h, GLint border,
                                  GLenum format, GLenum type, const void *pixels)
{ rq_flush();
    tex_image(target, lvl, internal, w, h, border, format, type, pixels);
}

WINAPI void opengl32_glTexImage1D(GLenum target, GLint lvl, GLint internal, GLsizei w, GLint border, GLenum format,
                                  GLenum type, const void *pixels)
{ rq_flush();
    if (target != 0xDE0 && target != 0x8063) {
        if (C) err(GL_INVALID_ENUM);
        return;
    }
    tex_image(target, lvl, internal, w, 1, border, format, type, pixels);
}

WINAPI void opengl32_glTexSubImage1D(GLenum target, GLint lvl, GLint x, GLsizei w, GLenum format, GLenum type,
                                     const void *pixels)
{ rq_flush();
    if (target != 0xDE0) {
        if (C) err(GL_INVALID_ENUM);
        return;
    }
    tex_sub_image(target, lvl, x, 0, w, 1, format, type, pixels);
}

WINAPI void opengl32_glTexSubImage2D(GLenum target, GLint lvl, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                                     GLenum type, const void *pixels)
{ rq_flush();
    tex_sub_image(target, lvl, x, y, w, h, format, type, pixels);
}

/* the depth buffer's values in a rectangle, through the depth scale and
 * bias; outside the window, the far plane */
static uint32_t *grab_depth(int x, int y, int w, int h)
{
    uint32_t *p = malloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1) * 4);
    if (!p) return NULL;
    int xfer = C->depth_scale != 1 || C->depth_bias != 0;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            uint32_t d = C->depth && sx >= 0 && sy >= 0 && sx < C->w && sy < C->h ? C->depth[(size_t)sy * C->w + sx] : DEPTH_MAX;
            if (xfer) d = zfix((float)d / (float)DEPTH_MAX * C->depth_scale + C->depth_bias);
            p[(size_t)j * w + i] = d;
        }
    return p;
}

/* glCopyTexImage: from the colour buffer, or the depth buffer for a depth
 * format */
static void copy_tex_image(GLenum target, int lvl, GLint internal, int x, int y, int w, int h)
{
    if (!C) return;
    if (target != GL_TEXTURE_2D && target != 0xDE0 && !is_face(target)) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (lvl < 0 || lvl >= MAX_LEVELS || w <= 0 || h <= 0 || (is_face(target) && w != h)) {
        err(GL_INVALID_VALUE);
        return;
    }
    int depth = depth_ifmt(internal);
    if (depth && is_face(target)) {
        err(GL_INVALID_OPERATION);
        return;
    }
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv) return;
    uint32_t *p = depth ? grab_depth(x, y, w, h) : grab(x, y, w, h);
    if (!p) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    lv_free(&lv[lvl]);
    lv[lvl] = (level){ .w = w, .h = h, .px = p, .depth = depth, .ifmt = depth ? (GLenum)internal : 0 };
    if (lvl == 0 && t->gen_mipmap) make_mipmaps_lv(lv);
}

static void copy_tex_sub_image(GLenum target, int lvl, int xo, int yo, int x, int y, int w, int h)
{
    if (!C) return;
    if (target != GL_TEXTURE_2D && target != 0xDE0 && !is_face(target)) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (lvl < 0 || lvl >= MAX_LEVELS) {
        err(GL_INVALID_VALUE);
        return;
    }
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv) return;
    level *l = &lv[lvl];
    if (!l->px || xo < 0 || yo < 0 || xo + w > l->w || yo + h > l->h || w <= 0 || h <= 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    uint32_t *p = l->depth ? grab_depth(x, y, w, h) : grab(x, y, w, h);
    if (!p) return;
    free(l->blob);
    l->blob = NULL, l->blob_size = 0, l->blob_fmt = 0;
    for (int j = 0; j < h; j++) memcpy(l->px + (size_t)(yo + j) * l->w + xo, p + (size_t)j * w, (size_t)w * 4);
    free(p);
    if (lvl == 0 && t->gen_mipmap) make_mipmaps_lv(lv);
}

WINAPI void opengl32_glCopyTexImage2D(GLenum target, GLint lvl, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h,
                                      GLint border)
{ rq_flush();
    if (target != GL_TEXTURE_2D && !is_face(target)) {
        if (C) err(GL_INVALID_ENUM);
        return;
    }
    copy_tex_image(target, lvl, (GLint)internal, x, y, w, h);
}

WINAPI void opengl32_glCopyTexImage1D(GLenum target, GLint lvl, GLenum internal, GLint x, GLint y, GLsizei w,
                                      GLint border)
{ rq_flush();
    if (target != 0xDE0) {
        if (C) err(GL_INVALID_ENUM);
        return;
    }
    copy_tex_image(target, lvl, (GLint)internal, x, y, w, 1);
}

WINAPI void opengl32_glCopyTexSubImage2D(GLenum target, GLint lvl, GLint xo, GLint yo, GLint x, GLint y, GLsizei w,
                                         GLsizei h)
{ rq_flush();
    if (target != GL_TEXTURE_2D && !is_face(target)) {
        if (C) err(GL_INVALID_ENUM);
        return;
    }
    copy_tex_sub_image(target, lvl, xo, yo, x, y, w, h);
}

WINAPI void opengl32_glCopyTexSubImage1D(GLenum target, GLint lvl, GLint xo, GLint x, GLint y, GLsizei w)
{ rq_flush();
    if (target != 0xDE0) {
        if (C) err(GL_INVALID_ENUM);
        return;
    }
    copy_tex_sub_image(target, lvl, xo, 0, x, y, w, 1);
}

WINAPI void opengl32_glTexParameterf(GLenum target, GLenum p, GLfloat v)
{
    if (p == 0x1004) {                  /* the border colour needs four values */
        err(GL_INVALID_ENUM);
        return;
    }
    x_tex_param(target, p, &v);
}
WINAPI void opengl32_glTexParameteri(GLenum target, GLenum p, GLint v) { opengl32_glTexParameterf(target, p, (float)v); }
WINAPI void opengl32_glTexParameterfv(GLenum target, GLenum p, const GLfloat *v) { x_tex_param(target, p, v); }
WINAPI void opengl32_glTexParameteriv(GLenum target, GLenum p, const GLint *v)
{
    float f[4] = {(float)v[0], 0, 0, 0};
    if (p == 0x1004)                    /* integer colours map to 0..1 */
        for (int i = 0; i < 4; i++) f[i] = (float)((double)v[i] / 2147483647.0);
    x_tex_param(target, p, f);
}

static int get_tex_param(GLenum target, GLenum p, float *v)
{
    if (!C) return 0;
    texture *t = target_tex(target);
    if (!t) {
        err(GL_INVALID_ENUM);
        return 0;
    }
    switch (p) {
    case GL_TEXTURE_MIN_FILTER: *v = (float)t->min; return 1;
    case GL_TEXTURE_MAG_FILTER: *v = (float)t->mag; return 1;
    case GL_TEXTURE_WRAP_S: *v = (float)t->wrap_s; return 1;
    case GL_TEXTURE_WRAP_T: *v = (float)t->wrap_t; return 1;
    case 0x8072: *v = (float)t->wrap_r; return 1;
    case 0x884C: *v = (float)t->cmp_mode; return 1;
    case 0x884D: *v = (float)t->cmp_func; return 1;
    case 0x884B: *v = (float)t->depth_mode; return 1;
    case GL_GENERATE_MIPMAP: *v = (float)t->gen_mipmap; return 1;
    case 0x8066: *v = 1; return 1;                      /* GL_TEXTURE_PRIORITY */
    case 0x8067: *v = 1; return 1;                      /* GL_TEXTURE_RESIDENT */
    case 0x1004: memcpy(v, t->border, sizeof t->border); return 4;  /* GL_TEXTURE_BORDER_COLOR */
    case 0x813C: *v = (float)t->base; return 1;         /* BASE_LEVEL */
    case 0x813D: *v = (float)t->max_level; return 1;    /* MAX_LEVEL */
    case 0x813A: *v = t->min_lod; return 1;
    case 0x813B: *v = t->max_lod; return 1;
    case 0x8501: *v = t->lod_bias; return 1;
    case 0x84FE: *v = 1; return 1;                      /* MAX_ANISOTROPY_EXT */
    }
    err(GL_INVALID_ENUM);
    return 0;
}

WINAPI void opengl32_glGetTexParameteriv(GLenum target, GLenum p, GLint *v)
{
    float f[4];
    int n = get_tex_param(target, p, f);
    for (int i = 0; i < n; i++) v[i] = p == 0x1004 ? (GLint)(f[i] * 2147483647.0) : (GLint)f[i];
}

WINAPI void opengl32_glGetTexParameterfv(GLenum target, GLenum p, GLfloat *v)
{
    float f[4];
    int n = get_tex_param(target, p, f);
    for (int i = 0; i < n; i++) v[i] = f[i];
}

WINAPI void opengl32_glGetTexLevelParameteriv(GLenum target, GLint lvl, GLenum p, GLint *v)
{
    if (!C || lvl < 0 || lvl >= MAX_LEVELS) return;
    int slot = proxy_slot(target);
    if (slot >= 0) {
        /* the answer to the last image tried on the proxy (or zeros) */
        const struct proxy_answer *a = &C->proxy[slot];
        int on = a->w > 0, depth = on && depth_ifmt((GLint)a->ifmt);
        switch (p) {
        case GL_TEXTURE_WIDTH: *v = a->w; break;
        case GL_TEXTURE_HEIGHT: *v = a->h; break;
        case 0x8071: *v = slot == 2 ? a->d : on; break;        /* TEXTURE_DEPTH */
        case 0x1005: *v = a->border; break;                    /* TEXTURE_BORDER */
        case 0x1003: *v = (GLint)a->ifmt; break;               /* TEXTURE_INTERNAL_FORMAT */
        case 0x805C: case 0x805D: case 0x805E: case 0x805F:    /* RED..ALPHA_SIZE */
            *v = on && !depth ? 8 : 0;
            break;
        case 0x884A: *v = depth ? 24 : 0; break;               /* DEPTH_SIZE */
        default: *v = 0;
        }
        return;
    }
    const level *lv = read_levels(target);
    if (!lv) {
        err(GL_INVALID_ENUM);
        return;
    }
    const level *l = &lv[lvl];
    switch (p) {
    case GL_TEXTURE_WIDTH: *v = l->w; break;
    case GL_TEXTURE_HEIGHT: *v = l->h; break;
    case 0x8071: *v = l->d > 0 ? l->d : l->px ? 1 : 0; break;  /* TEXTURE_DEPTH */
    case 0x1003:                                                /* TEXTURE_INTERNAL_FORMAT */
        *v = l->blob_fmt ? (GLint)l->blob_fmt : l->depth ? (GLint)l->ifmt : l->px ? 4 : 0;
        break;
    case 0x86A1: *v = l->blob_fmt != 0; break;                 /* TEXTURE_COMPRESSED */
    case 0x86A0: *v = l->blob_size; break;                     /* TEXTURE_COMPRESSED_IMAGE_SIZE */
    case 0x805C: case 0x805D: case 0x805E: case 0x805F: *v = l->px && !l->depth ? 8 : 0; break;  /* RED..ALPHA_SIZE */
    case 0x884A: *v = l->depth ? 24 : 0; break;                 /* TEXTURE_DEPTH_SIZE */
    default: *v = 0;
    }
}

WINAPI void opengl32_glGetTexLevelParameterfv(GLenum target, GLint lvl, GLenum p, GLfloat *v)
{
    GLint i = 0;
    opengl32_glGetTexLevelParameteriv(target, lvl, p, &i);
    *v = (float)i;
}

WINAPI void opengl32_glGetTexImage(GLenum target, GLint lvl, GLenum format, GLenum type, void *out)
{ rq_flush();
    if (!C) return;
    const level *lv = read_levels(target);
    if (!lv) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (lvl < 0 || lvl >= MAX_LEVELS) {
        err(GL_INVALID_VALUE);
        return;
    }
    const level *l = &lv[lvl];
    if (!l->px || !out) return;
    if (l->depth != (format == 0x1902)) {
        err(GL_INVALID_OPERATION);
        return;
    }
    /* through the colour (or depth) buffer's reader: swap the level in
     * for a moment, a 3D level a slice at a time */
    uint32_t *c = C->color;
    uint32_t *d = C->depth;
    int w = C->w, h = C->h, save = C->pack_skip_rows, old_target = C->target;
    GLenum rb = C->read_buffer;
    uint32_t *dz = calloc((size_t)l->w * l->h, sizeof *dz);
    if (!dz) return;
    C->target = 0, C->read_buffer = GL_BACK;    /* so the reader reads C->color */
    int n = l->d > 0 ? l->d : 1, ih = C->pack_image_height > 0 ? C->pack_image_height : l->h;
    for (int z = 0; z < n; z++) {
        uint32_t *sl = l->px + (size_t)z * l->w * l->h;
        C->color = l->depth ? dz : sl, C->depth = l->depth ? sl : dz, C->w = l->w, C->h = l->h;
        if (l->d > 0) C->pack_skip_rows = save + (C->pack_skip_images + z) * ih;
        read_pixels(0, 0, l->w, l->h, format, type, out);
    }
    C->color = c, C->depth = d, C->w = w, C->h = h, C->pack_skip_rows = save, C->target = old_target, C->read_buffer = rb;
    free(dz);
}

static void tex_envfv(GLenum p, const float *v)
{
    float f[4] = { v[0], 0, 0, 0 };
    if (p == GL_TEXTURE_ENV_COLOR) memcpy(f, v, 16);
    x_tex_env(p, f);
}

WINAPI void opengl32_glTexEnvfv(GLenum target, GLenum p, const GLfloat *v) { tex_envfv(p, v); }
WINAPI void opengl32_glTexEnvf(GLenum target, GLenum p, GLfloat v)
{
    float f[4] = { v, 0, 0, 0 };
    tex_envfv(p, f);
}
WINAPI void opengl32_glTexEnvi(GLenum target, GLenum p, GLint v)
{
    float f[4] = { (float)v, 0, 0, 0 };
    tex_envfv(p, f);
}

WINAPI void opengl32_glTexEnviv(GLenum target, GLenum p, const GLint *v)
{
    float f[4] = { (float)v[0], 0, 0, 0 };
    if (p == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++) f[i] = cv_i(v[i]);
    tex_envfv(p, f);
}

static void get_tex_env(GLenum p, float *o)
{
    if (!C) return;
    if (p == GL_TEXTURE_ENV_MODE) o[0] = (float)C->env_mode;
    else if (p == GL_TEXTURE_ENV_COLOR) memcpy(o, C->env_color, 16);
    else if (p == 0x8501) o[0] = C->env_lod_bias;
    else {
        int ok;
        o[0] = comb_get(&C->comb, p, &ok);
        if (!ok) err(GL_INVALID_ENUM);
    }
}

WINAPI void opengl32_glGetTexEnvfv(GLenum target, GLenum p, GLfloat *v) { (void)target, get_tex_env(p, v); }
WINAPI void opengl32_glGetTexEnviv(GLenum target, GLenum p, GLint *v)
{
    (void)target;
    float f[4] = { 0, 0, 0, 0 };
    get_tex_env(p, f);
    if (p == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++) v[i] = (GLint)(f[i] * 2147483647.0);
    else
        v[0] = (GLint)f[0];
}

/* pixels */
static void pixel_store(GLenum p, int v)
{
    if (!C) return;
    switch (p) {
    case GL_UNPACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) C->unpack_align = v; else err(GL_INVALID_VALUE); break;
    case GL_PACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) C->pack_align = v; else err(GL_INVALID_VALUE); break;
    case GL_UNPACK_ROW_LENGTH: C->unpack_row = v; break;
    case 0xCF0: C->unpack_swap = v != 0; break;
    case 0xCF1: C->unpack_lsb = v != 0; break;
    case 0xCF3: C->unpack_skip_rows = v; break;
    case 0xCF4: C->unpack_skip_pixels = v; break;
    case 0xD00: C->pack_swap = v != 0; break;
    case 0xD01: C->pack_lsb = v != 0; break;
    case 0xD02: C->pack_row = v; break;
    case 0xD03: C->pack_skip_rows = v; break;
    case 0xD04: C->pack_skip_pixels = v; break;
    case 0x806B: C->pack_skip_images = v; break;
    case 0x806C: C->pack_image_height = v; break;
    case 0x806D: C->unpack_skip_images = v; break;
    case 0x806E: C->unpack_image_height = v; break;
    default: err(GL_INVALID_ENUM); return;
    }
    if (v < 0 && p != 0xCF0 && p != 0xCF1 && p != 0xD00 && p != 0xD01) {
        err(GL_INVALID_VALUE);
        switch (p) {                    /* a negative length or skip is refused */
        case GL_UNPACK_ROW_LENGTH: C->unpack_row = 0; break;
        case 0xCF3: C->unpack_skip_rows = 0; break;
        case 0xCF4: C->unpack_skip_pixels = 0; break;
        case 0xD02: C->pack_row = 0; break;
        case 0xD03: C->pack_skip_rows = 0; break;
        case 0xD04: C->pack_skip_pixels = 0; break;
        case 0x806B: C->pack_skip_images = 0; break;
        case 0x806C: C->pack_image_height = 0; break;
        case 0x806D: C->unpack_skip_images = 0; break;
        case 0x806E: C->unpack_image_height = 0; break;
        }
    }
}

WINAPI void opengl32_glPixelStorei(GLenum p, GLint v) { pixel_store(p, v); }
WINAPI void opengl32_glPixelStoref(GLenum p, GLfloat v) { pixel_store(p, (int)v); }

WINAPI void opengl32_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *out)
{ rq_flush();
    read_pixels(x, y, w, h, format, type, out);
}

/* the image, unpacked when the list is made, as the pixel store says then */
static void draw_pixels_bgra(int w, int h, const uint32_t *p, int transfer)
{
    rq_flush();
    int save[6] = { C->unpack_align, C->unpack_row, C->unpack_skip_rows, C->unpack_skip_pixels, C->unpack_swap,
                    C->unpack_lsb };
    C->unpack_align = 1, C->unpack_row = C->unpack_skip_rows = C->unpack_skip_pixels = 0;
    C->unpack_swap = C->unpack_lsb = 0;
    if (!transfer) C->no_transfer++;
    draw_pixels(w, h, GL_BGRA, GL_UNSIGNED_BYTE, p);    /* 0xAARRGGBB is BGRA in memory */
    if (!transfer) C->no_transfer--;
    C->unpack_align = save[0], C->unpack_row = save[1], C->unpack_skip_rows = save[2];
    C->unpack_skip_pixels = save[3], C->unpack_swap = save[4], C->unpack_lsb = save[5];
}

/* depths or stencil indices as an image: depths make fragments of the
 * raster colour, stencil indices are written through the write mask */
static void draw_values(int w, int h, GLenum format, const float *v)
{
    if (!C || !C->raster_valid || w <= 0 || h <= 0) return;
    if (C->render_mode != GL_RENDER) {
        report_raster(GL_DRAW_PIXEL_TOKEN);
        return;
    }
    if (!C->color) fit();
    if (!C->color) return;
    int lx0, ly0, lx1, ly1;
    limits(&lx0, &ly0, &lx1, &ly1);
    for (int y = 0; y < h; y++) {
        int y0, y1;
        zoom_span(C->raster[1], C->zoom[1], y, &y0, &y1);
        for (int x = 0; x < w; x++) {
            int x0, x1;
            zoom_span(C->raster[0], C->zoom[0], x, &x0, &x1);
            float val = v[(size_t)y * w + x];
            if (format == 0x1902) val = clamp01(val * C->depth_scale + C->depth_bias);
            else if (format == GL_STENCIL_INDEX) val = (float)index_transfer((long)val, 1, C->map_stencil);
            for (int py = y0 < ly0 ? ly0 : y0; py < y1 && py < ly1; py++)
                for (int px = x0 < lx0 ? lx0 : x0; px < x1 && px < lx1; px++) {
                    if (format == 0x1902) {
                        float c[4];
                        memcpy(c, C->raster_col, sizeof c);
                        fragment(px, py, val, c, NULL, NULL, 1, NULL, NULL);
                    } else if (format == GL_STENCIL_INDEX) {
                        uint8_t *sp = C->stencil + (size_t)py * C->w + px;
                        unsigned m = C->stencil_write & 0xff;
                        *sp = (uint8_t)((*sp & ~m) | ((unsigned)(long)val & m));
                    } else {                    /* COLOR_INDEX, kept by a display list */
                        float c[4];
                        unpack4(index_to_argb(val), c);
                        fragment(px, py, C->raster[2], c, NULL, NULL, 1, NULL, NULL);
                    }
                }
        }
    }
}

WINAPI void opengl32_glDrawPixels(GLsizei w, GLsizei h, GLenum format, GLenum type, const void *pixels)
{ rq_flush();
    if (!C) return;
    if (C->compiling && !C->replaying) {
        /* the image as the pixel store says now; the transfer when it runs */
        float f[2] = { (float)w, (float)h };
        GLenum kind = format == 0x1902 || format == GL_STENCIL_INDEX || format == 0x1900 ? format : 0;
        void *copy = NULL;
        C->no_transfer++;
        if (w > 0 && h > 0) copy = kind ? (void *)unpack_values(w, h, format, type, pixels) : (void *)unpack_image(w, h, format, type, pixels);
        C->no_transfer--;
        if (rec(OP_DRAWPIXELS, kind, 0, 0, f, 2, copy)) return;
        if (copy && kind) draw_values(w, h, kind, copy);
        else if (copy) draw_pixels_bgra(w, h, copy, 1);
        return;
    }
    draw_pixels(w, h, format, type, pixels);
}

WINAPI void opengl32_glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type)
{
    rq_flush();
    if (!C || w <= 0 || h <= 0) return;
    float f[4] = { (float)x, (float)y, (float)w, (float)h };
    RECF(OP_COPYPIXELS, type, 0, f, 4);
    if (C->render_mode != GL_RENDER) {
        report_raster(GL_COPY_PIXEL_TOKEN);
        return;
    }
    if (!C->color) fit();
    if (type == GL_DEPTH || type == GL_STENCIL) {
        float *v = calloc((size_t)w * h, sizeof *v);
        if (!v) {
            err(GL_OUT_OF_MEMORY);
            return;
        }
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) {
                int sx = x + i, sy = y + j;
                if (sx < 0 || sy < 0 || sx >= C->w || sy >= C->h) continue;
                size_t at = (size_t)sy * C->w + sx;
                v[(size_t)j * w + i] = type == GL_DEPTH ? (float)C->depth[at] / (float)DEPTH_MAX : C->stencil[at];
            }
        draw_values(w, h, type == GL_DEPTH ? 0x1902 : GL_STENCIL_INDEX, v);
        free(v);
        return;
    }
    if (type != GL_COLOR) {
        err(GL_INVALID_ENUM);
        return;
    }
    uint32_t *p = grab(x, y, w, h);
    if (!p) return;
    draw_pixels_bgra(w, h, p, 0);           /* grab did the transfer */
    free(p);
}

WINAPI void opengl32_glBitmap(GLsizei w, GLsizei h, GLfloat xo, GLfloat yo, GLfloat xm, GLfloat ym, const GLubyte *bits)
{
    if (!C) return;
    uint8_t *norm = bits && w > 0 && h > 0 ? unpack_bits(w, h, bits) : NULL;
    x_bitmap(w, h, xo, yo, xm, ym, norm);
    free(norm);
}

/* queries */
WINAPI void opengl32_glGetDoublev(GLenum p, GLdouble *v)
{
    double o[16];
    int n = get_values(p, o);
    for (int i = 0; i < n; i++) v[i] = o[i];
}

WINAPI void opengl32_glGetFloatv(GLenum p, GLfloat *v)
{
    double o[16];
    int n = get_values(p, o);
    for (int i = 0; i < n; i++) v[i] = (float)o[i];
}

/* colours read as integers are scaled to the whole range */
static int colourish(GLenum p)
{
    return p == GL_CURRENT_COLOR || p == GL_COLOR_CLEAR_VALUE || p == GL_FOG_COLOR || p == GL_LIGHT_MODEL_AMBIENT ||
           p == 0x8005 /* BLEND_COLOR */ || p == 0x8459 /* CURRENT_SECONDARY_COLOR */;
}

WINAPI void opengl32_glGetIntegerv(GLenum p, GLint *v)
{
    double o[16];
    int n = get_values(p, o);
    for (int i = 0; i < n; i++)
        v[i] = colourish(p) ? (GLint)(o[i] * 2147483647.0) : (GLint)lrint(o[i]);
}

WINAPI void opengl32_glGetBooleanv(GLenum p, GLboolean *v)
{
    double o[16];
    int n = get_values(p, o);
    for (int i = 0; i < n; i++) v[i] = o[i] != 0;
}

WINAPI void opengl32_glGetPointerv(GLenum p, void **v)
{
    if (!C) return;
    switch (p) {
    case 0x808E: *v = (void *)C->va.uptr; break;
    case 0x808F: *v = (void *)C->na.uptr; break;
    case 0x8090: *v = (void *)C->ca.uptr; break;
    case 0x8092: *v = (void *)C->ta.uptr; break;
    default: *v = NULL;
    }
}

static const char vendor[] = "Ditto";
static const char renderer[] = "Ditto 소프트웨어 렌더러 (CPU, OpenGL 1.5)";
static const char version[] = "1.5.0 Ditto";
/* each name ends in a space, as programs of the time search for "name " */
static const char extensions[] =
    "GL_ARB_multitexture GL_SGIS_multitexture GL_EXT_texture_object GL_EXT_vertex_array "
    "GL_EXT_compiled_vertex_array GL_EXT_texture_env_add GL_ARB_texture_env_add "
    "GL_EXT_texture_edge_clamp GL_SGIS_texture_edge_clamp GL_EXT_bgra GL_EXT_packed_pixels "
    "GL_ARB_texture_border_clamp GL_ARB_texture_mirrored_repeat GL_IBM_texture_mirrored_repeat "
    "GL_SGIS_texture_lod GL_EXT_texture_lod_bias GL_SGIS_generate_mipmap GL_EXT_rescale_normal "
    "GL_EXT_blend_color GL_EXT_blend_minmax GL_EXT_blend_subtract GL_EXT_blend_func_separate "
    "GL_EXT_blend_equation_separate GL_EXT_draw_range_elements GL_EXT_multi_draw_arrays "
    "GL_ARB_transpose_matrix GL_EXT_secondary_color GL_EXT_separate_specular_color GL_EXT_fog_coord "
    "GL_ARB_window_pos GL_ARB_point_parameters GL_EXT_point_parameters WGL_EXT_swap_control "
    "GL_ARB_texture_env_combine GL_EXT_texture_env_combine GL_ARB_texture_env_crossbar "
    "GL_ARB_texture_env_dot3 GL_EXT_texture_env_dot3 GL_ARB_texture_compression "
    "GL_EXT_texture_compression_s3tc GL_S3_s3tc GL_ARB_vertex_buffer_object GL_ARB_occlusion_query "
    "GL_EXT_texture3D GL_ARB_texture_cube_map GL_EXT_texture_cube_map GL_ARB_depth_texture GL_ARB_shadow "
    "GL_EXT_shadow_funcs "
    "WGL_ARB_extensions_string WGL_EXT_extensions_string ";

/* The list is oldest first.  Some games of the late 1990s copy the
 * string into a fixed buffer (GLQuake's console log has 1,024 bytes) and
 * overrun it on a longer list, as they did with the drivers of the time;
 * DITTO_GL_EXTENSIONS_LIMIT=N gives them only the names that fit in N
 * bytes, the way those drivers' "extension limit" settings did.  The
 * functions stay reachable by wglGetProcAddress either way. */
static const char *extensions_for_program(void)
{
    static char cut[sizeof extensions];
    static int done;
    if (!done) {
        done = 1;
        const char *e = getenv("DITTO_GL_EXTENSIONS_LIMIT");
        long limit = e && *e ? strtol(e, NULL, 10) : 0;
        if (limit > 0 && (size_t)limit < sizeof extensions - 1) {
            size_t n = 0;
            for (size_t i = 0; extensions[i] && i < (size_t)limit; i++)
                if (extensions[i] == ' ') n = i + 1;       /* whole names, each with its space */
            memcpy(cut, extensions, n);
            cut[n] = 0;
        }
    }
    return cut[0] ? cut : extensions;
}

WINAPI const GLubyte *opengl32_glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)vendor;
    case GL_RENDERER: return (const GLubyte *)renderer;
    case GL_VERSION: return (const GLubyte *)version;
    case GL_EXTENSIONS: return (const GLubyte *)extensions_for_program();
    }
    if (C) err(GL_INVALID_ENUM);
    return NULL;
}

/* glPushAttrib */
WINAPI void opengl32_glPushAttrib(GLbitfield mask) { push_attrib(mask); }
WINAPI void opengl32_glPopAttrib(void) { pop_attrib(); }

WINAPI void opengl32_glPushClientAttrib(GLbitfield mask)
{
    if (!C) return;
    if (C->nclient >= 4) {
        err(GL_STACK_OVERFLOW);
        return;
    }
    int k = C->nclient++;
    C->client_mask[k] = mask;
    C->client_saved_unit[k] = C->client_unit;
    array *s = C->client[k];
    s[0] = C->va, s[1] = C->na, s[2] = C->ca;
    s[3] = C->client_unit ? C->ta_other : C->ta, s[4] = C->client_unit ? C->ta : C->ta_other;
    s[5] = C->ea, s[6] = C->ia, s[7] = C->sa, s[8] = C->fa;
    int *st = C->client_store[k];
    st[0] = C->unpack_align, st[1] = C->unpack_row, st[2] = C->unpack_skip_rows, st[3] = C->unpack_skip_pixels;
    st[4] = C->unpack_swap, st[5] = C->unpack_lsb, st[6] = C->pack_align, st[7] = C->pack_row;
    st[8] = C->pack_skip_rows, st[9] = C->pack_skip_pixels, st[10] = C->pack_swap, st[11] = C->pack_lsb;
    st[12] = C->unpack_image_height, st[13] = C->unpack_skip_images, st[14] = C->pack_image_height;
    st[15] = C->pack_skip_images;
}

WINAPI void opengl32_glPopClientAttrib(void)
{
    if (!C) return;
    if (C->nclient <= 0) {
        err(GL_STACK_UNDERFLOW);
        return;
    }
    int k = --C->nclient;
    array *s = C->client[k];
    if (C->client_mask[k] & 0x2) {      /* CLIENT_VERTEX_ARRAY_BIT */
        C->va = s[0], C->na = s[1], C->ca = s[2], C->ea = s[5], C->ia = s[6], C->sa = s[7], C->fa = s[8];
        C->client_unit = C->client_saved_unit[k];
        C->ta = C->client_unit ? s[4] : s[3], C->ta_other = C->client_unit ? s[3] : s[4];
        C->arrays_gen = ~0u;            /* a buffer's bytes may have moved since */
        arrays_fresh();
    }
    if (C->client_mask[k] & 0x1) {      /* CLIENT_PIXEL_STORE_BIT */
        const int *st = C->client_store[k];
        C->unpack_align = st[0], C->unpack_row = st[1], C->unpack_skip_rows = st[2], C->unpack_skip_pixels = st[3];
        C->unpack_swap = st[4], C->unpack_lsb = st[5], C->pack_align = st[6], C->pack_row = st[7];
        C->pack_skip_rows = st[8], C->pack_skip_pixels = st[9], C->pack_swap = st[10], C->pack_lsb = st[11];
        C->unpack_image_height = st[12], C->unpack_skip_images = st[13], C->pack_image_height = st[14];
        C->pack_skip_images = st[15];
    }
}

/* display lists */
WINAPI GLuint opengl32_glGenLists(GLsizei n)
{
    if (!C || n <= 0) return 0;
    glctx *g = owner();
    if (!g->next_list) g->next_list = 1;
    /* a run of n names none of which is a list */
    for (;;) {
        int clash = 0;
        for (GLsizei i = 0; i < n && !clash; i++) clash = list_find(g->next_list + (GLuint)i) != NULL;
        if (!clash) break;
        g->next_list++;
    }
    GLuint first = g->next_list;
    g->next_list += (GLuint)n;
    /* reserve them, empty, so the next glGenLists gives others */
    for (GLsizei i = 0; i < n; i++) {
        int k = -1;
        for (int j = 0; j < g->nlists; j++)
            if (!g->lists[j].used) {
                k = j;
                break;
            }
        if (k < 0) {
            dlist *l = realloc(g->lists, (size_t)(g->nlists + 16) * sizeof *l);
            if (!l) {
                err(GL_OUT_OF_MEMORY);
                return first;
            }
            memset(l + g->nlists, 0, 16 * sizeof *l);
            g->lists = l;
            k = g->nlists;
            g->nlists += 16;
        }
        g->lists[k].used = 1;
        g->lists[k].name = first + (GLuint)i;
    }
    return first;
}

WINAPI void opengl32_glNewList(GLuint name, GLenum mode)
{
    if (!C) return;
    if (!name || (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE)) {
        err(!name ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    if (C->compiling) {
        err(GL_INVALID_OPERATION);
        return;
    }
    C->compiling = name;
    C->compile_mode = mode;
    memset(&C->build, 0, sizeof C->build);
}

WINAPI void opengl32_glEndList(void)
{
    if (!C) return;
    if (!C->compiling) {
        err(GL_INVALID_OPERATION);
        return;
    }
    GLuint name = C->compiling;
    C->compiling = 0;
    glctx *g = owner();
    dlist *l = list_find(name);
    if (!l) {
        GLuint save = g->next_list;
        /* a name the program chose itself */
        int k = -1;
        for (int j = 0; j < g->nlists; j++)
            if (!g->lists[j].used) {
                k = j;
                break;
            }
        if (k < 0) {
            dlist *nl = realloc(g->lists, (size_t)(g->nlists + 16) * sizeof *nl);
            if (!nl) {
                list_free(&C->build);
                err(GL_OUT_OF_MEMORY);
                return;
            }
            memset(nl + g->nlists, 0, 16 * sizeof *nl);
            g->lists = nl;
            k = g->nlists;
            g->nlists += 16;
        }
        l = &g->lists[k];
        g->next_list = save;
    } else
        list_free(l);
    *l = C->build;
    l->used = 1;
    l->name = name;
    memset(&C->build, 0, sizeof C->build);
}

WINAPI void opengl32_glCallList(GLuint name) { run_list(name); }

WINAPI void opengl32_glListBase(GLuint base)
{
    if (!C) return;
    C->list_base = base;
}

WINAPI void opengl32_glCallLists(GLsizei n, GLenum type, const void *lists)
{
    if (!C || !lists) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint id;
        switch (type) {
        case GL_BYTE: id = (GLuint)((const int8_t *)lists)[i]; break;
        case GL_UNSIGNED_BYTE: id = ((const uint8_t *)lists)[i]; break;
        case GL_SHORT: id = (GLuint)((const int16_t *)lists)[i]; break;
        case GL_UNSIGNED_SHORT: id = ((const uint16_t *)lists)[i]; break;
        case GL_INT: id = (GLuint)((const int32_t *)lists)[i]; break;
        case GL_UNSIGNED_INT: id = ((const uint32_t *)lists)[i]; break;
        case GL_FLOAT: id = (GLuint)((const float *)lists)[i]; break;
        case GL_2_BYTES: id = (GLuint)((const uint8_t *)lists)[2 * i] << 8 | ((const uint8_t *)lists)[2 * i + 1]; break;
        default: err(GL_INVALID_ENUM); return;
        }
        run_list(id + C->list_base);
    }
}

WINAPI void opengl32_glDeleteLists(GLuint first, GLsizei n)
{
    if (!C) return;
    for (GLsizei i = 0; i < n; i++) {
        dlist *l = list_find(first + (GLuint)i);
        if (l) list_free(l);
    }
}

WINAPI GLboolean opengl32_glIsList(GLuint name) { return C && list_find(name) != NULL; }

/* vertex arrays */
WINAPI void opengl32_glVertexPointer(GLint size, GLenum type, GLsizei stride, const void *p) { if (C) set_array(&C->va, size, type, stride, p); }
WINAPI void opengl32_glColorPointer(GLint size, GLenum type, GLsizei stride, const void *p) { if (C) set_array(&C->ca, size, type, stride, p); }
WINAPI void opengl32_glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *p) { if (C) set_array(&C->ta, size, type, stride, p); }
WINAPI void opengl32_glNormalPointer(GLenum type, GLsizei stride, const void *p) { if (C) set_array(&C->na, 3, type, stride, p); }
WINAPI void opengl32_glIndexPointer(GLenum type, GLsizei stride, const void *p) { if (C) set_array(&C->ia, 1, type, stride, p); }
WINAPI void opengl32_glEdgeFlagPointer(GLsizei stride, const void *p) { if (C) set_array(&C->ea, 1, GL_UNSIGNED_BYTE, stride, p); }

WINAPI void opengl32_glEnableClientState(GLenum e)
{
    if (!C) return;
    array *a = client_array(e);
    if (a) a->on = 1;
}

WINAPI void opengl32_glDisableClientState(GLenum e)
{
    if (!C) return;
    array *a = client_array(e);
    if (a) a->on = 0;
}

WINAPI void opengl32_glArrayElement(GLint i) { if (C) array_element(i); }

/* ---- glDrawArrays and glDrawElements outside a display list ----
 *
 * Each vertex the indices name is read and transformed once, into a
 * cache, and the primitives are put together from copies: shared
 * vertices of a mesh aren't transformed, lit and fogged again for every
 * triangle that uses them, as a card with transform and lighting did. */

static __thread vtx *vcache;
static __thread int vcache_cap;

static int vb_reserve(int n)
{
    if (n <= C->capvb) return 0;
    vtx *v = realloc(C->vb, (size_t)n * sizeof *v);
    if (!v) return -1;
    C->vb = v, C->capvb = n;
    return 0;
}

/* component k.. of element i of a, as floats; the rest left as they are */
static void array_read(const array *a, int i, float *out, int norm)
{
    if (a->type == GL_FLOAT) {
        const float *p = (const float *)((const uint8_t *)a->ptr + (size_t)i * (a->stride ? (size_t)a->stride : (size_t)a->size * 4));
        for (int k = 0; k < a->size; k++) out[k] = p[k];
        return;
    }
    for (int k = 0; k < a->size; k++) out[k] = array_comp(a, i, k, norm);
}

static int index_at(GLenum type, const void *idx, int first, int i)
{
    if (!idx) return first + i;
    return type == GL_UNSIGNED_BYTE ? ((const uint8_t *)idx)[i]
           : type == GL_UNSIGNED_SHORT ? ((const uint16_t *)idx)[i]
                                       : (int)((const uint32_t *)idx)[i];
}

/* 0 when this draw has to go vertex by vertex (into a list, or inside
 * glBegin, which is an error the slow way reports) */
static int draw_cached(GLenum mode, int count, GLenum type, const void *idx, int first)
{
    if (C->compiling || C->in_begin || !C->va.on || !C->va.ptr || mode > GL_POLYGON) return 0;
    if ((C->sa.on && C->sa.ptr) || (C->fa.on && C->fa.ptr)) return 0;     /* per vertex: the plain way */
    if (idx && type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) return 0;
    int lo = 0x7fffffff, hi = -1;
    for (int i = 0; i < count; i++) {
        int k = index_at(type, idx, first, i);
        if (k < 0) return 0;
        if (k < lo) lo = k;
        if (k > hi) hi = k;
    }
    if (!C->color) fit();
    if (hi < 0) return 1;
    int n = hi - lo + 1;
    if (n > 4 * count + 256) return 0;          /* a few far-apart indices: not worth it */
    if (n > vcache_cap) {
        vtx *v = realloc(vcache, (size_t)n * sizeof *v);
        if (!v) return 0;
        vcache = v, vcache_cap = n;
    }
    if (vb_reserve(count > 1 ? count : 1) < 0) return 0;
    prepare_vertices();
    float col[4], nrm[3], tc[4], tc1[4];
    memcpy(col, C->cur_col, sizeof col);
    memcpy(nrm, C->cur_nrm, sizeof nrm);
    memcpy(tc, C->cur_tex, sizeof tc);
    memcpy(tc1, C->cur_tex1, sizeof tc1);
    int arr1 = C->t1 && C->ta_other.on && C->ta_other.ptr;
    for (int j = 0; j < n; j++) {
        int i = lo + j;
        if (C->ca.on && C->ca.ptr) {
            col[3] = 1;
            array_read(&C->ca, i, col, 1);
        }
        if (C->na.on && C->na.ptr) array_read(&C->na, i, nrm, 1);
        if (C->ta.on && C->ta.ptr) {
            tc[1] = tc[2] = 0, tc[3] = 1;
            array_read(&C->ta, i, tc, 0);
        }
        if (arr1) {
            tc1[1] = tc1[2] = 0, tc1[3] = 1;
            array_read(&C->ta_other, i, tc1, 0);
        }
        float v[4] = { 0, 0, 0, 1 };
        array_read(&C->va, i, v, 0);
        if (C->ea.on && C->ea.ptr) C->edge_flag = array_comp(&C->ea, i, 0, 0) != 0;
        C->nvb = 0;
        emit(v, col, nrm, tc, tc1);
        vcache[j] = C->vb[0];
    }
    /* what array_element would have left current: the last element's */
    int last = index_at(type, idx, first, count - 1);
    if (C->ea.on && C->ea.ptr) C->edge_flag = array_comp(&C->ea, last, 0, 0) != 0;
    if (C->ca.on && C->ca.ptr) {
        C->cur_col[3] = 1;
        array_read(&C->ca, last, C->cur_col, 1);
    }
    if (C->na.on && C->na.ptr) array_read(&C->na, last, C->cur_nrm, 1);
    if (C->ta.on && C->ta.ptr) {
        C->cur_tex[1] = C->cur_tex[2] = 0, C->cur_tex[3] = 1;
        array_read(&C->ta, last, C->cur_tex, 0);
    }
    if (C->ta_other.on && C->ta_other.ptr) {
        C->cur_tex1[1] = C->cur_tex1[2] = 0, C->cur_tex1[3] = 1;
        array_read(&C->ta_other, last, C->cur_tex1, 0);
    }
    for (int i = 0; i < count; i++) C->vb[i] = vcache[index_at(type, idx, first, i) - lo];
    C->nvb = count;
    C->prim = mode;
    flush_prim();
    C->nvb = 0;
    return 1;
}

WINAPI void opengl32_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (!C || count < 0) return;
    arrays_fresh();
    int did = units_in();
    if (!draw_cached(mode, count, 0, NULL, first)) {
        x_begin(mode);
        for (GLsizei i = 0; i < count; i++) array_element(first + i);
        x_end();
    }
    units_out(did);
    C->t1 = NULL;
}

WINAPI void opengl32_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx)
{
    if (!C || count < 0) return;
    if (C->elem_buf) {                  /* the indices are in a buffer object, at this offset */
        if (C->elem_buf->dead || !C->elem_buf->data || (uintptr_t)idx > C->elem_buf->size) {
            err(GL_INVALID_OPERATION);
            return;
        }
        idx = C->elem_buf->data + (uintptr_t)idx;
    }
    if (!idx) return;
    arrays_fresh();
    int did = units_in();
    if (!draw_cached(mode, count, type, idx, 0)) {
        x_begin(mode);
        for (GLsizei i = 0; i < count; i++) {
            int k = type == GL_UNSIGNED_BYTE ? ((const uint8_t *)idx)[i]
                    : type == GL_UNSIGNED_SHORT ? ((const uint16_t *)idx)[i]
                    : (int)((const uint32_t *)idx)[i];
            array_element(k);
        }
        x_end();
    }
    units_out(did);
    C->t1 = NULL;
}

/* the layouts of glInterleavedArrays: texture, colour, normal, vertex */
WINAPI void opengl32_glInterleavedArrays(GLenum format, GLsizei stride, const void *p)
{
    if (!C) return;
    static const struct { GLenum f; int t, c, n, v; GLenum ctype; } L[] = {
        { 0x2A20, 0, 0, 0, 2, 0 }, { 0x2A21, 0, 0, 0, 3, 0 }, { 0x2A22, 0, 4, 0, 2, GL_UNSIGNED_BYTE },
        { 0x2A23, 0, 4, 0, 3, GL_UNSIGNED_BYTE }, { 0x2A24, 0, 3, 0, 3, GL_FLOAT }, { 0x2A25, 0, 0, 3, 3, 0 },
        { 0x2A26, 0, 4, 3, 3, GL_FLOAT }, { 0x2A27, 2, 0, 0, 3, 0 }, { 0x2A28, 4, 0, 0, 4, 0 },
        { 0x2A29, 2, 4, 0, 3, GL_UNSIGNED_BYTE }, { 0x2A2A, 2, 3, 0, 3, GL_FLOAT }, { 0x2A2B, 2, 0, 3, 3, 0 },
        { 0x2A2C, 2, 4, 3, 3, GL_FLOAT }, { 0x2A2D, 4, 4, 3, 4, GL_FLOAT },
    };
    for (size_t i = 0; i < sizeof L / sizeof *L; i++) {
        if (L[i].f != format) continue;
        int csize = L[i].c ? (L[i].ctype == GL_UNSIGNED_BYTE ? 4 : L[i].c * 4) : 0;
        int size = L[i].t * 4 + csize + L[i].n * 4 + L[i].v * 4;
        if (!stride) stride = size;
        const uint8_t *b = p;
        C->ta.on = L[i].t != 0, C->ca.on = L[i].c != 0, C->na.on = L[i].n != 0, C->va.on = 1;
        if (L[i].t) set_array(&C->ta, L[i].t, GL_FLOAT, stride, b);
        b += L[i].t * 4;
        if (L[i].c) set_array(&C->ca, L[i].c, L[i].ctype, stride, b);
        b += csize;
        if (L[i].n) set_array(&C->na, 3, GL_FLOAT, stride, b);
        b += L[i].n * 4;
        set_array(&C->va, L[i].v, GL_FLOAT, stride, b);
        return;
    }
    err(GL_INVALID_ENUM);
}

/* ---- wgl: contexts on a window's DC ---- */

static pthread_mutex_t ctx_lock = PTHREAD_MUTEX_INITIALIZER;
static glctx *contexts;

WINAPI HANDLE opengl32_wglCreateContext(HANDLE dc)
{
    glctx *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    defaults(g);
    g->hwnd = gdi_dc_window(dc);
    pthread_mutex_lock(&ctx_lock);
    g->next = contexts;
    contexts = g;
    pthread_mutex_unlock(&ctx_lock);
    return g;
}

WINAPI HANDLE opengl32_wglCreateLayerContext(HANDLE dc, int layer)
{
    return layer ? NULL : opengl32_wglCreateContext(dc);
}

static int known(glctx *g)
{
    pthread_mutex_lock(&ctx_lock);
    glctx *p = contexts;
    while (p && p != g) p = p->next;
    pthread_mutex_unlock(&ctx_lock);
    return p != NULL;
}

WINAPI BOOL opengl32_wglMakeCurrent(HANDLE dc, HANDLE ctx)
{ rq_flush();
    if (!ctx) {
        C = NULL;
        cur_dc = NULL;
        return TRUE;
    }
    glctx *g = ctx;
    if (!known(g)) return FALSE;
    HANDLE w = gdi_dc_window(dc);
    if (w) g->hwnd = w;
    C = g;
    cur_dc = dc;
    fit();
    return TRUE;
}

WINAPI BOOL opengl32_wglDeleteContext(HANDLE ctx)
{ rq_flush();
    glctx *g = ctx;
    pthread_mutex_lock(&ctx_lock);
    glctx **pp = &contexts;
    while (*pp && *pp != g) pp = &(*pp)->next;
    if (!*pp) {
        pthread_mutex_unlock(&ctx_lock);
        return FALSE;
    }
    *pp = g->next;
    /* contexts that shared this one's objects keep them: hand them over */
    glctx *heir = NULL;
    for (glctx *p = contexts; p; p = p->next)
        if (p->share == g) {
            if (!heir) {
                heir = p;
                heir->share = NULL;
                heir->tex = g->tex, heir->ntex = g->ntex, heir->lists = g->lists, heir->nlists = g->nlists;
                heir->next_tex = g->next_tex, heir->next_list = g->next_list;
                g->tex = NULL, g->lists = NULL, g->ntex = g->nlists = 0;
            } else
                p->share = heir;
        }
    pthread_mutex_unlock(&ctx_lock);
    if (C == g) C = NULL, cur_dc = NULL;
    for (int i = 0; i < g->ntex; i++) tex_free(&g->tex[i]);
    tex_free(&g->tex0), tex_free(&g->tex0_1d), tex_free(&g->tex0_3d), tex_free(&g->tex0_cube);
    for (int i = 0; i < g->nlists; i++) list_free(&g->lists[i]);
    list_free(&g->build);
    free(g->tex);
    free(g->tex_slot);
    free(g->lists);
    free(g->color);
    free(g->front);
    free(g->scratch);
    free(g->depth);
    free(g->stencil);
    free(g->accum);
    for (int i = 0; i < 9; i++) free(g->m1[i].pts), free(g->m2[i].pts);
    for (int i = 0; i < 10; i++) free(g->pmap[i]);
    free(g->vb);
    free(g->attr);
    free(g);
    return TRUE;
}

WINAPI HANDLE opengl32_wglGetCurrentContext(void) { return C; }
WINAPI HANDLE opengl32_wglGetCurrentDC(void) { return C ? cur_dc : NULL; }
/* ---- extensions, through wglGetProcAddress ----
 *
 * Not exported from opengl32.dll, as on Windows: a program asks for them
 * by name, after finding the extension in glGetString(GL_EXTENSIONS). */

/* GL_ARB_multitexture */
static WINAPI void ext_glActiveTextureARB(GLenum u) { x_active_texture(u); }
static WINAPI void ext_glClientActiveTextureARB(GLenum u) { x_client_active_texture(u); }
#define MTC(sfx, T)                                                                                            \
    static WINAPI void ext_glMultiTexCoord1##sfx##ARB(GLenum u, T s) { x_multi_texcoord(u, (float)s, 0, 0, 1); } \
    static WINAPI void ext_glMultiTexCoord2##sfx##ARB(GLenum u, T s, T t)                                       \
    {                                                                                                          \
        x_multi_texcoord(u, (float)s, (float)t, 0, 1);                                                         \
    }                                                                                                          \
    static WINAPI void ext_glMultiTexCoord3##sfx##ARB(GLenum u, T s, T t, T r)                                  \
    {                                                                                                          \
        x_multi_texcoord(u, (float)s, (float)t, (float)r, 1);                                                  \
    }                                                                                                          \
    static WINAPI void ext_glMultiTexCoord4##sfx##ARB(GLenum u, T s, T t, T r, T q)                             \
    {                                                                                                          \
        x_multi_texcoord(u, (float)s, (float)t, (float)r, (float)q);                                           \
    }                                                                                                          \
    static WINAPI void ext_glMultiTexCoord1##sfx##vARB(GLenum u, const T *v) { x_multi_texcoord(u, (float)v[0], 0, 0, 1); } \
    static WINAPI void ext_glMultiTexCoord2##sfx##vARB(GLenum u, const T *v)                                    \
    {                                                                                                          \
        x_multi_texcoord(u, (float)v[0], (float)v[1], 0, 1);                                                   \
    }                                                                                                          \
    static WINAPI void ext_glMultiTexCoord3##sfx##vARB(GLenum u, const T *v)                                    \
    {                                                                                                          \
        x_multi_texcoord(u, (float)v[0], (float)v[1], (float)v[2], 1);                                         \
    }                                                                                                          \
    static WINAPI void ext_glMultiTexCoord4##sfx##vARB(GLenum u, const T *v)                                    \
    {                                                                                                          \
        x_multi_texcoord(u, (float)v[0], (float)v[1], (float)v[2], (float)v[3]);                               \
    }
MTC(f, GLfloat)
MTC(d, GLdouble)
MTC(i, GLint)
MTC(s, GLshort)
#undef MTC

/* GL_SGIS_multitexture, which GLQuake looks for: one call picks the unit
 * for both the texture state and the texture coordinate array */
static WINAPI void ext_glSelectTextureSGIS(GLenum u)
{
    x_active_texture(u);
    x_client_active_texture(u);
}
static WINAPI void ext_glMTexCoord2fSGIS(GLenum u, GLfloat s, GLfloat t) { x_multi_texcoord(u, s, t, 0, 1); }
static WINAPI void ext_glMTexCoord2fvSGIS(GLenum u, const GLfloat *v) { x_multi_texcoord(u, v[0], v[1], 0, 1); }

/* GL_EXT_compiled_vertex_array: a promise that the arrays won't change,
 * which the vertex cache doesn't need */
static WINAPI void ext_glLockArraysEXT(GLint first, GLsizei count) { (void)first, (void)count; }
static WINAPI void ext_glUnlockArraysEXT(void) {}

/* GL_EXT_vertex_array: OpenGL 1.1's arrays before 1.1, with a count */
static WINAPI void ext_glArrayElementEXT(GLint i) { opengl32_glArrayElement(i); }
static WINAPI void ext_glDrawArraysEXT(GLenum m, GLint first, GLsizei n) { opengl32_glDrawArrays(m, first, n); }
static WINAPI void ext_glVertexPointerEXT(GLint size, GLenum type, GLsizei stride, GLsizei n, const void *p)
{
    (void)n;
    opengl32_glVertexPointer(size, type, stride, p);
}
static WINAPI void ext_glColorPointerEXT(GLint size, GLenum type, GLsizei stride, GLsizei n, const void *p)
{
    (void)n;
    opengl32_glColorPointer(size, type, stride, p);
}
static WINAPI void ext_glTexCoordPointerEXT(GLint size, GLenum type, GLsizei stride, GLsizei n, const void *p)
{
    (void)n;
    opengl32_glTexCoordPointer(size, type, stride, p);
}
static WINAPI void ext_glNormalPointerEXT(GLenum type, GLsizei stride, GLsizei n, const void *p)
{
    (void)n;
    opengl32_glNormalPointer(type, stride, p);
}
static WINAPI void ext_glIndexPointerEXT(GLenum type, GLsizei stride, GLsizei n, const void *p)
{
    (void)n;
    opengl32_glIndexPointer(type, stride, p);
}
static WINAPI void ext_glEdgeFlagPointerEXT(GLsizei stride, GLsizei n, const GLboolean *p)
{
    (void)n;
    opengl32_glEdgeFlagPointer(stride, p);
}
static WINAPI void ext_glGetPointervEXT(GLenum p, void **v) { opengl32_glGetPointerv(p, v); }

/* GL_EXT_texture_object: texture objects before 1.1 */
static WINAPI void ext_glBindTextureEXT(GLenum target, GLuint name) { opengl32_glBindTexture(target, name); }
static WINAPI void ext_glGenTexturesEXT(GLsizei n, GLuint *names) { opengl32_glGenTextures(n, names); }
static WINAPI void ext_glDeleteTexturesEXT(GLsizei n, const GLuint *names) { rq_flush(); opengl32_glDeleteTextures(n, names); }
static WINAPI GLboolean ext_glIsTextureEXT(GLuint name) { return opengl32_glIsTexture(name); }
static WINAPI GLboolean ext_glAreTexturesResidentEXT(GLsizei n, const GLuint *names, GLboolean *res)
{
    return opengl32_glAreTexturesResident(n, names, res);
}
static WINAPI void ext_glPrioritizeTexturesEXT(GLsizei n, const GLuint *names, const GLclampf *pri)
{
    opengl32_glPrioritizeTextures(n, names, pri);
}

/* ---- OpenGL 1.2 to 1.4, through wglGetProcAddress as on Windows,
 * under their core names and their extensions' ---- */

/* EXT_blend_color, EXT_blend_minmax, EXT_blend_subtract, EXT_blend_func_separate,
 * EXT_blend_equation_separate */
static int blend_eq_ok(GLenum e) { return e == 0x8006 || e == 0x8007 || e == 0x8008 || e == 0x800A || e == 0x800B; }
static int blend_factor_ok(GLenum f)
{
    return f == GL_ZERO || f == GL_ONE || (f >= GL_SRC_COLOR && f <= GL_SRC_ALPHA_SATURATE) || (f >= 0x8001 && f <= 0x8004);
}
static WINAPI void ext_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (!C) return;
    float f[4] = { clamp01(r), clamp01(g), clamp01(b), clamp01(a) };
    RECF(OP_BLENDCOLOR, 0, 0, f, 4);
    memcpy(C->blend_color, f, sizeof f);
}
static WINAPI void ext_glBlendEquationSeparate(GLenum rgb, GLenum a)
{
    if (!C) return;
    if (!blend_eq_ok(rgb) || !blend_eq_ok(a)) {
        err(GL_INVALID_ENUM);
        return;
    }
    RECE(OP_BLENDEQ, rgb, a, 0);
    C->blend_eq = rgb, C->blend_eq_a = a;
}
static WINAPI void ext_glBlendEquation(GLenum e) { ext_glBlendEquationSeparate(e, e); }
static WINAPI void ext_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da)
{
    if (!C) return;
    if (!blend_factor_ok(sr) || !blend_factor_ok(dr) || !blend_factor_ok(sa) || !blend_factor_ok(da)) {
        err(GL_INVALID_ENUM);
        return;
    }
    float f[4] = { (float)sr, (float)dr, (float)sa, (float)da };
    RECF(OP_BLENDSEP, 0, 0, f, 4);
    C->blend_src = sr, C->blend_dst = dr, C->blend_src_a = sa, C->blend_dst_a = da;
}

/* EXT_draw_range_elements: the range is a promise, checked and not needed */
static WINAPI void ext_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *idx)
{
    if (!C) return;
    if (end < start || count < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    opengl32_glDrawElements(mode, count, type, idx);
}

/* EXT_multi_draw_arrays */
static WINAPI void ext_glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n)
{
    for (GLsizei i = 0; i < n; i++)
        if (count[i] > 0) opengl32_glDrawArrays(mode, first[i], count[i]);
}
static WINAPI void ext_glMultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const void *const *idx, GLsizei n)
{
    for (GLsizei i = 0; i < n; i++)
        if (count[i] > 0) opengl32_glDrawElements(mode, count[i], type, idx[i]);
}

/* ARB_transpose_matrix: rows first */
static WINAPI void ext_glLoadTransposeMatrixf(const GLfloat *m)
{
    float t[16];
    for (int i = 0; i < 16; i++) t[i] = m[(i & 3) * 4 + (i >> 2)];
    x_load_matrix(t);
}
static WINAPI void ext_glMultTransposeMatrixf(const GLfloat *m)
{
    float t[16];
    for (int i = 0; i < 16; i++) t[i] = m[(i & 3) * 4 + (i >> 2)];
    x_mult_matrix(t);
}
static WINAPI void ext_glLoadTransposeMatrixd(const GLdouble *m)
{
    float t[16];
    for (int i = 0; i < 16; i++) t[i] = (float)m[(i & 3) * 4 + (i >> 2)];
    x_load_matrix(t);
}
static WINAPI void ext_glMultTransposeMatrixd(const GLdouble *m)
{
    float t[16];
    for (int i = 0; i < 16; i++) t[i] = (float)m[(i & 3) * 4 + (i >> 2)];
    x_mult_matrix(t);
}

/* ARB_multisample: one sample a pixel, so the coverage is only kept */
/* ARB_texture_compression with EXT_texture_compression_s3tc's formats */
static WINAPI void ext_glCompressedTexImage2D(GLenum target, GLint lvl, GLenum fmt, GLsizei w, GLsizei h, GLint border,
                                              GLsizei size, const void *data)
{ rq_flush();
    compressed_image(target, lvl, fmt, w, h, border, size, data);
}
static WINAPI void ext_glCompressedTexSubImage2D(GLenum target, GLint lvl, GLint x, GLint y, GLsizei w, GLsizei h,
                                                 GLenum fmt, GLsizei size, const void *data)
{ rq_flush();
    compressed_sub_image(target, lvl, x, y, w, h, fmt, size, data);
}
/* S3TC has no 1D or 3D form */
static WINAPI void ext_glCompressedTexImage1D(GLenum target, GLint lvl, GLenum fmt, GLsizei w, GLint border,
                                              GLsizei size, const void *data)
{ rq_flush();
    (void)target, (void)lvl, (void)fmt, (void)w, (void)border, (void)size, (void)data;
    err(GL_INVALID_ENUM);
}
static WINAPI void ext_glCompressedTexSubImage1D(GLenum target, GLint lvl, GLint x, GLsizei w, GLenum fmt,
                                                 GLsizei size, const void *data)
{ rq_flush();
    (void)target, (void)lvl, (void)x, (void)w, (void)fmt, (void)size, (void)data;
    err(GL_INVALID_ENUM);
}
/* S3TC is for 2D images (and cube map faces) only */
static WINAPI void ext_glCompressedTexImage3D(GLenum target, GLint lvl, GLenum fmt, GLsizei w, GLsizei h, GLsizei d,
                                              GLint border, GLsizei size, const void *data)
{ rq_flush();
    (void)target, (void)lvl, (void)fmt, (void)w, (void)h, (void)d, (void)border, (void)size, (void)data;
    err(GL_INVALID_ENUM);
}
static WINAPI void ext_glCompressedTexSubImage3D(GLenum target, GLint lvl, GLint x, GLint y, GLint z, GLsizei w,
                                                 GLsizei h, GLsizei d, GLenum fmt, GLsizei size, const void *data)
{ rq_flush();
    (void)target, (void)lvl, (void)x, (void)y, (void)z, (void)w, (void)h, (void)d, (void)fmt, (void)size, (void)data;
    err(GL_INVALID_ENUM);
}

/* EXT_texture3D (1.2) */
static WINAPI void ext_glTexImage3D(GLenum target, GLint lvl, GLint internal, GLsizei w, GLsizei h, GLsizei d,
                                    GLint border, GLenum format, GLenum type, const void *pixels)
{ rq_flush();
    tex_image_3d(target, lvl, internal, w, h, d, border, format, type, pixels);
}
static WINAPI void ext_glTexSubImage3D(GLenum target, GLint lvl, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                                       GLsizei d, GLenum format, GLenum type, const void *pixels)
{ rq_flush();
    tex_sub_image_3d(target, lvl, x, y, z, w, h, d, format, type, pixels);
}
static WINAPI void ext_glCopyTexSubImage3D(GLenum target, GLint lvl, GLint xo, GLint yo, GLint zo, GLint x, GLint y,
                                           GLsizei w, GLsizei h)
{ rq_flush();
    copy_tex_sub_image_3d(target, lvl, xo, yo, zo, x, y, w, h);
}

static WINAPI void ext_glGetCompressedTexImage(GLenum target, GLint lvl, void *out)
{ rq_flush();
    if (!C) return;
    const level *lv = read_levels(target);
    if (!lv || lvl < 0 || lvl >= MAX_LEVELS) {
        err(lv ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    const level *l = &lv[lvl];
    if (!l->blob_fmt) {
        err(GL_INVALID_OPERATION);
        return;
    }
    if (out) memcpy(out, l->blob, (size_t)l->blob_size);
}

static WINAPI void ext_glSampleCoverage(GLclampf v, GLboolean inv)
{
    if (!C) return;
    C->sample_cov = clamp01(v), C->sample_inv = inv != 0;
}

/* EXT_secondary_color */
#define SEC3(sfx, T, K)                                                                                       \
    static WINAPI void ext_glSecondaryColor3##sfx(T r, T g, T b) { x_secondary_color(K(r), K(g), K(b)); }   \
    static WINAPI void ext_glSecondaryColor3##sfx##v(const T *v) { x_secondary_color(K(v[0]), K(v[1]), K(v[2])); }
#define K_F(x) ((float)(x))
#define K_B(x) ((x) * (1 / 127.0f))
#define K_UB(x) ((x) * (1 / 255.0f))
#define K_S(x) ((x) * (1 / 32767.0f))
#define K_US(x) ((x) * (1 / 65535.0f))
#define K_I(x) ((float)((x) / 2147483647.0))
#define K_UI(x) ((float)((x) / 4294967295.0))
SEC3(f, GLfloat, K_F)
SEC3(d, GLdouble, K_F)
SEC3(b, GLbyte, K_B)
SEC3(ub, GLubyte, K_UB)
SEC3(s, GLshort, K_S)
SEC3(us, GLushort, K_US)
SEC3(i, GLint, K_I)
SEC3(ui, GLuint, K_UI)
#undef SEC3
static WINAPI void ext_glSecondaryColorPointer(GLint size, GLenum type, GLsizei stride, const void *p)
{
    if (!C) return;
    if (size != 3) {
        err(GL_INVALID_VALUE);
        return;
    }
    set_array(&C->sa, size, type, stride, p);
}

/* EXT_fog_coord */
static WINAPI void ext_glFogCoordf(GLfloat v) { x_fog_coord(v); }
static WINAPI void ext_glFogCoordfv(const GLfloat *v) { x_fog_coord(v[0]); }
static WINAPI void ext_glFogCoordd(GLdouble v) { x_fog_coord((float)v); }
static WINAPI void ext_glFogCoorddv(const GLdouble *v) { x_fog_coord((float)v[0]); }
static WINAPI void ext_glFogCoordPointer(GLenum type, GLsizei stride, const void *p)
{
    if (C) set_array(&C->fa, 1, type, stride, p);
}

/* ARB_window_pos */
#define WPOS(sfx, T)                                                                                           \
    static WINAPI void ext_glWindowPos2##sfx(T x, T y) { x_window_pos((float)x, (float)y, 0); }               \
    static WINAPI void ext_glWindowPos2##sfx##v(const T *v) { x_window_pos((float)v[0], (float)v[1], 0); }    \
    static WINAPI void ext_glWindowPos3##sfx(T x, T y, T z) { x_window_pos((float)x, (float)y, (float)z); }   \
    static WINAPI void ext_glWindowPos3##sfx##v(const T *v) { x_window_pos((float)v[0], (float)v[1], (float)v[2]); }
WPOS(f, GLfloat)
WPOS(d, GLdouble)
WPOS(i, GLint)
WPOS(s, GLshort)
#undef WPOS

/* ARB_point_parameters, EXT_point_parameters */
static WINAPI void ext_glPointParameterf(GLenum p, GLfloat v)
{
    float f[3] = { v, 0, 0 };
    if (p == 0x8129) {                  /* the attenuation needs three values */
        err(GL_INVALID_ENUM);
        return;
    }
    x_point_param(p, f);
}
static WINAPI void ext_glPointParameterfv(GLenum p, const GLfloat *v) { x_point_param(p, v); }
static WINAPI void ext_glPointParameteri(GLenum p, GLint v) { ext_glPointParameterf(p, (float)v); }
static WINAPI void ext_glPointParameteriv(GLenum p, const GLint *v)
{
    float f[3] = { (float)v[0], 0, 0 };
    if (p == 0x8129) f[1] = (float)v[1], f[2] = (float)v[2];
    x_point_param(p, f);
}

/* WGL_EXT_swap_control: the interval is kept; a frame goes to the window
 * when it is swapped, as with an interval of 0 */
static WINAPI BOOL ext_wglSwapIntervalEXT(int n)
{
    if (!C || n < 0) return FALSE;
    C->swap_interval = n;
    return TRUE;
}
static WINAPI int ext_wglGetSwapIntervalEXT(void) { return C ? C->swap_interval : 0; }

/* WGL_ARB_extensions_string, WGL_EXT_extensions_string */
static const char wgl_extensions[] = "WGL_ARB_extensions_string WGL_EXT_extensions_string WGL_EXT_swap_control";
static WINAPI const char *ext_wglGetExtensionsStringARB(HANDLE dc) { return (void)dc, wgl_extensions; }
static WINAPI const char *ext_wglGetExtensionsStringEXT(void) { return wgl_extensions; }

/* ---- buffer objects (ARB_vertex_buffer_object, OpenGL 1.5) ---- */

static gbuf *buf_find(GLuint name)
{
    glctx *g = owner();
    for (int i = 0; i < g->nbufs; i++)
        if (g->bufs[i] && !g->bufs[i]->dead && g->bufs[i]->name == name) return g->bufs[i];
    return NULL;
}

/* the buffer bound to a target, as a pointer to the binding */
static gbuf **buf_target(GLenum target)
{
    if (target == 0x8892) return &C->array_buf;         /* ARRAY_BUFFER */
    if (target == 0x8893) return &C->elem_buf;          /* ELEMENT_ARRAY_BUFFER */
    err(GL_INVALID_ENUM);
    return NULL;
}

static WINAPI void ext_glGenBuffers(GLsizei n, GLuint *names)
{
    if (!C) return;
    if (n < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    glctx *g = owner();
    for (GLsizei i = 0; i < n; i++) {
        do
            g->next_buf++;
        while (!g->next_buf || buf_find(g->next_buf));
        names[i] = g->next_buf;
    }
}

static WINAPI void ext_glBindBuffer(GLenum target, GLuint name)
{
    if (!C) return;
    gbuf **slot = buf_target(target);
    if (!slot) return;
    if (!name) {
        *slot = NULL;
        return;
    }
    gbuf *b = buf_find(name);
    if (!b) {                           /* a name never seen: made on first bind */
        glctx *g = owner();
        gbuf **all = realloc(g->bufs, (size_t)(g->nbufs + 1) * sizeof *all);
        b = calloc(1, sizeof *b);
        if (!all || !b) {
            if (all) g->bufs = all;
            free(b);
            err(GL_OUT_OF_MEMORY);
            return;
        }
        b->name = name, b->usage = 0x88E4, b->access = 0x88BA;     /* STATIC_DRAW, READ_WRITE */
        all[g->nbufs++] = b;
        g->bufs = all;
    }
    *slot = b;
}

static WINAPI void ext_glDeleteBuffers(GLsizei n, const GLuint *names)
{
    if (!C) return;
    if (n < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    glctx *g = owner();
    for (GLsizei i = 0; i < n; i++) {
        gbuf *b = names[i] ? buf_find(names[i]) : NULL;
        if (!b) continue;
        /* bindings to it in this context go back to 0, arrays included */
        if (C->array_buf == b) C->array_buf = NULL;
        if (C->elem_buf == b) C->elem_buf = NULL;
        array *all[] = { &C->va, &C->na, &C->ca, &C->ta, &C->ta_other, &C->ea, &C->ia, &C->sa, &C->fa };
        for (size_t k = 0; k < sizeof all / sizeof *all; k++)
            if (all[k]->buf == b) all[k]->buf = NULL, all[k]->uptr = NULL, all[k]->ptr = NULL;
        gl_buf_free(b->data);
        b->data = NULL, b->size = 0, b->dead = 1, b->name = 0;
        g->buf_gen++;
    }
}

static WINAPI GLboolean ext_glIsBuffer(GLuint name) { return C && name && buf_find(name) ? 1 : 0; }

static gbuf *bound_buf(GLenum target)
{
    gbuf **slot = buf_target(target);
    if (!slot) return NULL;
    if (!*slot) err(GL_INVALID_OPERATION);
    return *slot;
}

static WINAPI void ext_glBufferData(GLenum target, ptrdiff_t size, const void *data, GLenum usage)
{
    if (!C) return;
    if (size < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    if (usage < 0x88E0 || usage > 0x88EA || (usage & 3) == 3) {     /* STREAM/STATIC/DYNAMIC x DRAW/READ/COPY */
        err(GL_INVALID_ENUM);
        return;
    }
    gbuf *b = bound_buf(target);
    if (!b) return;
    uint8_t *d = size ? gl_buf_alloc((size_t)size) : NULL;
    if (size && !d) {
        err(GL_OUT_OF_MEMORY);
        return;
    }
    if (d) {
        if (data) memcpy(d, data, (size_t)size);
        else memset(d, 0, (size_t)size);
    }
    gl_buf_free(b->data);
    b->data = d, b->size = (size_t)size, b->usage = usage, b->mapped = 0;
    owner()->buf_gen++;
}

/* 1 when offset .. offset + size lies in b */
static int buf_range(const gbuf *b, ptrdiff_t offset, ptrdiff_t size)
{
    if (offset < 0 || size < 0 || (size_t)offset + (size_t)size > b->size) {
        err(GL_INVALID_VALUE);
        return 0;
    }
    if (b->mapped) {
        err(GL_INVALID_OPERATION);
        return 0;
    }
    return 1;
}

static WINAPI void ext_glBufferSubData(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void *data)
{
    if (!C) return;
    gbuf *b = bound_buf(target);
    if (b && buf_range(b, offset, size) && size) memcpy(b->data + offset, data, (size_t)size);
}

static WINAPI void ext_glGetBufferSubData(GLenum target, ptrdiff_t offset, ptrdiff_t size, void *data)
{
    if (!C) return;
    gbuf *b = bound_buf(target);
    if (b && buf_range(b, offset, size) && size) memcpy(data, b->data + offset, (size_t)size);
}

static WINAPI void *ext_glMapBuffer(GLenum target, GLenum access)
{
    if (!C) return NULL;
    if (access < 0x88B8 || access > 0x88BA) {          /* READ_ONLY, WRITE_ONLY, READ_WRITE */
        err(GL_INVALID_ENUM);
        return NULL;
    }
    gbuf *b = bound_buf(target);
    if (!b) return NULL;
    if (b->mapped) {
        err(GL_INVALID_OPERATION);
        return NULL;
    }
    b->mapped = 1, b->access = access;
    return b->data;
}

static WINAPI GLboolean ext_glUnmapBuffer(GLenum target)
{
    if (!C) return 0;
    gbuf *b = bound_buf(target);
    if (!b) return 0;
    if (!b->mapped) {
        err(GL_INVALID_OPERATION);
        return 0;
    }
    b->mapped = 0;
    return 1;                           /* the bytes never leave memory, so they are never lost */
}

static WINAPI void ext_glGetBufferParameteriv(GLenum target, GLenum p, GLint *v)
{
    if (!C) return;
    gbuf *b = bound_buf(target);
    if (!b) return;
    switch (p) {
    case 0x8764: *v = (GLint)b->size; break;           /* BUFFER_SIZE */
    case 0x8765: *v = (GLint)b->usage; break;          /* BUFFER_USAGE */
    case 0x88BB: *v = (GLint)b->access; break;         /* BUFFER_ACCESS */
    case 0x88BC: *v = b->mapped; break;                /* BUFFER_MAPPED */
    default: err(GL_INVALID_ENUM);
    }
}

static WINAPI void ext_glGetBufferPointerv(GLenum target, GLenum p, void **v)
{
    if (!C) return;
    gbuf *b = bound_buf(target);
    if (!b) return;
    if (p != 0x88BD) {                                  /* BUFFER_MAP_POINTER */
        err(GL_INVALID_ENUM);
        return;
    }
    *v = b->mapped ? b->data : NULL;
}

/* ---- occlusion queries (ARB_occlusion_query, OpenGL 1.5) ---- */

static gquery *query_find(GLuint name)
{
    for (int i = 0; i < C->nqueries; i++)
        if (C->queries[i].used && C->queries[i].name == name) return &C->queries[i];
    return NULL;
}

static WINAPI void ext_glGenQueries(GLsizei n, GLuint *names)
{
    if (!C) return;
    if (n < 0) {
        err(GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        do
            C->next_query++;
        while (!C->next_query || query_find(C->next_query));
        names[i] = C->next_query;
    }
}

static WINAPI void ext_glDeleteQueries(GLsizei n, const GLuint *names)
{ rq_flush();
    if (!C) return;
    for (GLsizei i = 0; i < n; i++) {
        gquery *q = names[i] ? query_find(names[i]) : NULL;
        if (!q) continue;
        if (C->query == q) C->query = NULL;
        q->used = 0;
    }
}

static WINAPI GLboolean ext_glIsQuery(GLuint name)
{
    gquery *q = C && name ? query_find(name) : NULL;
    return q && q->begun;               /* a name is a query once it has been begun */
}

static WINAPI void ext_glBeginQuery(GLenum target, GLuint name)
{ rq_flush();
    if (!C) return;
    if (target != 0x8914) {                             /* SAMPLES_PASSED */
        err(GL_INVALID_ENUM);
        return;
    }
    if (!name || C->query) {
        err(GL_INVALID_OPERATION);
        return;
    }
    gquery *q = query_find(name);
    if (!q) {
        int k = 0;
        while (k < C->nqueries && C->queries[k].used) k++;
        if (k == C->nqueries) {
            gquery *all = realloc(C->queries, (size_t)(C->nqueries + 16) * sizeof *all);
            if (!all) {
                err(GL_OUT_OF_MEMORY);
                return;
            }
            memset(all + C->nqueries, 0, 16 * sizeof *all);
            C->queries = all, C->nqueries += 16;
        }
        q = &C->queries[k];
        q->used = 1, q->name = name;
    }
    q->begun = 1, q->samples = 0;
    C->query = q;
}

static WINAPI void ext_glEndQuery(GLenum target)
{ rq_flush();
    if (!C) return;
    if (target != 0x8914) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (!C->query) {
        err(GL_INVALID_OPERATION);
        return;
    }
    C->query = NULL;
}

static WINAPI void ext_glGetQueryiv(GLenum target, GLenum p, GLint *v)
{
    if (!C) return;
    if (target != 0x8914) {
        err(GL_INVALID_ENUM);
        return;
    }
    if (p == 0x8864) *v = 32;                           /* QUERY_COUNTER_BITS */
    else if (p == 0x8865) *v = C->query ? (GLint)C->query->name : 0;     /* CURRENT_QUERY */
    else err(GL_INVALID_ENUM);
}

/* every fragment is drawn when the call returns, so a result is
 * always there at once */
static int query_result(GLuint name, GLenum p, uint64_t *out)
{
    gquery *q = C ? query_find(name) : NULL;
    if (!q || !q->begun || q == C->query) {
        if (C) err(GL_INVALID_OPERATION);
        return 0;
    }
    if (p == 0x8866) *out = q->samples;                 /* QUERY_RESULT */
    else if (p == 0x8867) *out = 1;                     /* QUERY_RESULT_AVAILABLE */
    else {
        err(GL_INVALID_ENUM);
        return 0;
    }
    return 1;
}

static WINAPI void ext_glGetQueryObjectiv(GLuint name, GLenum p, GLint *v)
{
    uint64_t r;
    if (query_result(name, p, &r)) *v = r > 0x7fffffff ? 0x7fffffff : (GLint)r;
}

static WINAPI void ext_glGetQueryObjectuiv(GLuint name, GLenum p, GLuint *v)
{
    uint64_t r;
    if (query_result(name, p, &r)) *v = r > 0xffffffffu ? 0xffffffffu : (GLuint)r;
}

#define EXT(name) { #name, (void *)ext_##name, #name }
#define AS(name, fn) { name, (void *)ext_##fn, #fn }
#define CORE_EXT(name, sfx) AS(#name, name), AS(#name #sfx, name)
#define MTC_CORE(sfx)                                                                                     \
    AS("glMultiTexCoord1" #sfx, glMultiTexCoord1##sfx##ARB), AS("glMultiTexCoord2" #sfx, glMultiTexCoord2##sfx##ARB), \
    AS("glMultiTexCoord3" #sfx, glMultiTexCoord3##sfx##ARB), AS("glMultiTexCoord4" #sfx, glMultiTexCoord4##sfx##ARB), \
    AS("glMultiTexCoord1" #sfx "v", glMultiTexCoord1##sfx##vARB), AS("glMultiTexCoord2" #sfx "v", glMultiTexCoord2##sfx##vARB), \
    AS("glMultiTexCoord3" #sfx "v", glMultiTexCoord3##sfx##vARB), AS("glMultiTexCoord4" #sfx "v", glMultiTexCoord4##sfx##vARB)
#define SEC_ALL(sfx) CORE_EXT(glSecondaryColor3##sfx, EXT), CORE_EXT(glSecondaryColor3##sfx##v, EXT)
#define WPOS_ALL(sfx)                                                                                     \
    CORE_EXT(glWindowPos2##sfx, ARB), CORE_EXT(glWindowPos2##sfx##v, ARB), CORE_EXT(glWindowPos3##sfx, ARB), \
    CORE_EXT(glWindowPos3##sfx##v, ARB)
#define EXT_MTC(sfx)                                                                                      \
    EXT(glMultiTexCoord1##sfx##ARB), EXT(glMultiTexCoord2##sfx##ARB), EXT(glMultiTexCoord3##sfx##ARB),    \
    EXT(glMultiTexCoord4##sfx##ARB), EXT(glMultiTexCoord1##sfx##vARB), EXT(glMultiTexCoord2##sfx##vARB), \
    EXT(glMultiTexCoord3##sfx##vARB), EXT(glMultiTexCoord4##sfx##vARB)
static const struct {
    const char *name;
    void *fn;
    const char *fn_name;                /* ext_NAME: the function behind the name (gl32.c's signatures) */
} ext_procs[] = {
    EXT(glActiveTextureARB), EXT(glClientActiveTextureARB), EXT_MTC(f), EXT_MTC(d), EXT_MTC(i), EXT_MTC(s),
    EXT(glSelectTextureSGIS), EXT(glMTexCoord2fSGIS), EXT(glMTexCoord2fvSGIS),
    EXT(glLockArraysEXT), EXT(glUnlockArraysEXT),
    EXT(glArrayElementEXT), EXT(glDrawArraysEXT), EXT(glVertexPointerEXT), EXT(glColorPointerEXT),
    EXT(glTexCoordPointerEXT), EXT(glNormalPointerEXT), EXT(glIndexPointerEXT), EXT(glEdgeFlagPointerEXT),
    EXT(glGetPointervEXT),
    EXT(glBindTextureEXT), EXT(glGenTexturesEXT), EXT(glDeleteTexturesEXT), EXT(glIsTextureEXT),
    EXT(glAreTexturesResidentEXT), EXT(glPrioritizeTexturesEXT),
    /* 1.5: buffer objects and occlusion queries, also under their ARB names */
    CORE_EXT(glGenBuffers, ARB), CORE_EXT(glBindBuffer, ARB), CORE_EXT(glDeleteBuffers, ARB),
    CORE_EXT(glIsBuffer, ARB), CORE_EXT(glBufferData, ARB), CORE_EXT(glBufferSubData, ARB),
    CORE_EXT(glGetBufferSubData, ARB), CORE_EXT(glMapBuffer, ARB), CORE_EXT(glUnmapBuffer, ARB),
    CORE_EXT(glGetBufferParameteriv, ARB), CORE_EXT(glGetBufferPointerv, ARB),
    CORE_EXT(glGenQueries, ARB), CORE_EXT(glDeleteQueries, ARB), CORE_EXT(glIsQuery, ARB),
    CORE_EXT(glBeginQuery, ARB), CORE_EXT(glEndQuery, ARB), CORE_EXT(glGetQueryiv, ARB),
    CORE_EXT(glGetQueryObjectiv, ARB), CORE_EXT(glGetQueryObjectuiv, ARB),
    /* the multitexture calls under their 1.3 names */
    AS("glActiveTexture", glActiveTextureARB), AS("glClientActiveTexture", glClientActiveTextureARB),
    MTC_CORE(f), MTC_CORE(d), MTC_CORE(i), MTC_CORE(s),
    CORE_EXT(glBlendColor, EXT), CORE_EXT(glBlendEquation, EXT), CORE_EXT(glBlendFuncSeparate, EXT),
    AS("glBlendFuncSeparateINGR", glBlendFuncSeparate), CORE_EXT(glBlendEquationSeparate, EXT), CORE_EXT(glDrawRangeElements, EXT),
    CORE_EXT(glMultiDrawArrays, EXT), CORE_EXT(glMultiDrawElements, EXT),
    CORE_EXT(glLoadTransposeMatrixf, ARB), CORE_EXT(glLoadTransposeMatrixd, ARB),
    CORE_EXT(glCompressedTexImage2D, ARB), CORE_EXT(glCompressedTexSubImage2D, ARB),
    CORE_EXT(glCompressedTexImage1D, ARB), CORE_EXT(glCompressedTexSubImage1D, ARB), CORE_EXT(glGetCompressedTexImage, ARB),
    CORE_EXT(glCompressedTexImage3D, ARB), CORE_EXT(glCompressedTexSubImage3D, ARB),
    CORE_EXT(glTexImage3D, EXT), CORE_EXT(glTexSubImage3D, EXT), CORE_EXT(glCopyTexSubImage3D, EXT),
    CORE_EXT(glMultTransposeMatrixf, ARB), CORE_EXT(glMultTransposeMatrixd, ARB), CORE_EXT(glSampleCoverage, ARB),
    SEC_ALL(f), SEC_ALL(d), SEC_ALL(b), SEC_ALL(ub), SEC_ALL(s), SEC_ALL(us), SEC_ALL(i), SEC_ALL(ui),
    CORE_EXT(glSecondaryColorPointer, EXT),
    CORE_EXT(glFogCoordf, EXT), CORE_EXT(glFogCoordfv, EXT), CORE_EXT(glFogCoordd, EXT), CORE_EXT(glFogCoorddv, EXT),
    CORE_EXT(glFogCoordPointer, EXT),
    WPOS_ALL(f), WPOS_ALL(d), WPOS_ALL(i), WPOS_ALL(s),
    CORE_EXT(glPointParameterf, ARB), CORE_EXT(glPointParameterfv, ARB), AS("glPointParameterfEXT", glPointParameterf),
    AS("glPointParameterfvEXT", glPointParameterfv), AS("glPointParameteri", glPointParameteri),
    AS("glPointParameteriv", glPointParameteriv),
    EXT(wglSwapIntervalEXT), EXT(wglGetSwapIntervalEXT), EXT(wglGetExtensionsStringARB), EXT(wglGetExtensionsStringEXT),
};
#undef WPOS_ALL
#undef SEC_ALL
#undef MTC_CORE
#undef CORE_EXT
#undef AS
#undef EXT_MTC
#undef EXT

/* an extension's function by name; NULL for anything else, as on Windows,
 * where the functions of OpenGL 1.1 itself come from GetProcAddress */
WINAPI void *opengl32_wglGetProcAddress(const char *name)
{
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof ext_procs / sizeof *ext_procs; i++)
        if (!strcmp(ext_procs[i].name, name)) return ext_procs[i].fn;
    return NULL;
}
/* for 32-bit programs (gl32.c): the function and the name of the ext_
 * function behind it, whose signature that file has */
void *gl_ext_proc(const char *name, const char **fn_name)
{
    for (size_t i = 0; name && i < sizeof ext_procs / sizeof *ext_procs; i++)
        if (!strcmp(ext_procs[i].name, name)) {
            *fn_name = ext_procs[i].fn_name;
            return ext_procs[i].fn;
        }
    return NULL;
}
WINAPI void *opengl32_wglGetDefaultProcAddress(const char *name) { return NULL; }

WINAPI BOOL opengl32_wglShareLists(HANDLE a, HANDLE b)
{ rq_flush();
    glctx *src = a, *dst = b;
    if (!known(src) || !known(dst) || src == dst) return FALSE;
    /* only a context with no objects of its own may share */
    if (dst->ntex || dst->nlists || dst->share) return FALSE;
    dst->share = src->share ? src->share : src;
    return TRUE;
}

WINAPI BOOL opengl32_wglCopyContext(HANDLE a, HANDLE b, UINT mask) { return FALSE; }

/* gdi32's SwapBuffers comes here: the back buffer into the window */
BOOL gl_swap(HANDLE dc)
{
    rq_flush();
    if (RS.on && ++RS.frames % 30 == 0) rq_report();
    HANDLE w = gdi_dc_window(dc);
    glctx *g = NULL;
    if (C && (C->hwnd == w || cur_dc == dc)) g = C;
    else {
        pthread_mutex_lock(&ctx_lock);
        for (glctx *p = contexts; p && !g; p = p->next)
            if (w && p->hwnd == w) g = p;
        pthread_mutex_unlock(&ctx_lock);
    }
    if (!g || !g->color) return FALSE;
    glctx *save = C;
    C = g;
    double t0 = RS.on ? rq_now() : 0;
    uint32_t *back = back_buffer(), *front = front_buffer();
    present(g, dc, back);
    if (front) memcpy(front, back, (size_t)g->w * g->h * 4);   /* the window shows the back buffer now */
    if (RS.on) RS.swap += rq_now() - t0;
    C = save;
    return TRUE;
}

/* a buffer into the window */
static void present(glctx *g, HANDLE dc, const uint32_t *px)
{
    if (!px) return;
    /* 0xAARRGGBB rows from the bottom: a bottom-up 32-bit DIB */
    struct {
        DWORD size;
        LONG w, h;
        WORD planes, bits;
        DWORD compression, image;
        LONG xppm, yppm;
        DWORD used, important;
    } bi = { 40, g->w, g->h, 1, 32, 0, 0, 0, 0, 0, 0 };
    extern WINAPI int gdi32_SetDIBitsToDevice(HANDLE, int, int, DWORD, DWORD, int, int, UINT, UINT, const void *,
                                              const void *, UINT);
    gdi32_SetDIBitsToDevice(dc, 0, 0, (DWORD)g->w, (DWORD)g->h, 0, 0, 0, (UINT)g->h, px, &bi, 0);
}

WINAPI BOOL opengl32_wglSwapBuffers(HANDLE dc) { return gl_swap(dc); }
WINAPI BOOL opengl32_wglSwapLayerBuffers(HANDLE dc, UINT planes) { return gl_swap(dc); }

/* opengl32's own names for gdi32's pixel-format calls */
extern WINAPI int gdi32_ChoosePixelFormat(HANDLE dc, const void *pfd);
extern WINAPI BOOL gdi32_SetPixelFormat(HANDLE dc, int fmt, const void *pfd);
extern WINAPI int gdi32_DescribePixelFormat(HANDLE dc, int fmt, UINT n, void *pfd);
extern WINAPI int gdi32_GetPixelFormat(HANDLE dc);
WINAPI int opengl32_wglChoosePixelFormat(HANDLE dc, const void *pfd) { return gdi32_ChoosePixelFormat(dc, pfd); }
WINAPI BOOL opengl32_wglSetPixelFormat(HANDLE dc, int fmt, const void *pfd) { return gdi32_SetPixelFormat(dc, fmt, pfd); }
WINAPI int opengl32_wglDescribePixelFormat(HANDLE dc, int fmt, UINT n, void *pfd) { return gdi32_DescribePixelFormat(dc, fmt, n, pfd); }
WINAPI int opengl32_wglGetPixelFormat(HANDLE dc) { return gdi32_GetPixelFormat(dc); }

/* display lists of glBitmap calls, one a character, from Ditto's font
 * (the DC's font is not asked: one font, 16 pixels high) */
static BOOL font_bitmaps(DWORD first, DWORD count, DWORD base)
{
    if (!C) return FALSE;
    int fh = gdi_text_height(1);
    for (DWORD i = 0; i < count; i++) {
        int gw = 8;
        const uint8_t *g = gdi_glyph(first + i, &gw);
        int bpr = (gw + 7) / 8;
        uint8_t *bits = calloc((size_t)bpr * fh, 1);
        if (!bits) return FALSE;
        if (g && first + i != ' ')
            for (int y = 0; y < fh; y++)
                for (int b = 0; b < bpr; b++) bits[(size_t)(fh - 1 - y) * bpr + b] = g[y * bpr + b];   /* glBitmap: bottom row first */
        opengl32_glNewList(base + i, GL_COMPILE);
        /* the origin on the baseline, 3 pixels above the bottom of the cell */
        x_bitmap(gw, fh, 0, 3, (float)gw, 0, bits);
        opengl32_glEndList();
        free(bits);
    }
    return TRUE;
}

WINAPI BOOL opengl32_wglUseFontBitmapsA(HANDLE dc, DWORD first, DWORD count, DWORD base) { return font_bitmaps(first, count, base); }
WINAPI BOOL opengl32_wglUseFontBitmapsW(HANDLE dc, DWORD first, DWORD count, DWORD base) { return font_bitmaps(first, count, base); }
WINAPI BOOL opengl32_wglUseFontOutlinesA(HANDLE dc, DWORD f, DWORD n, DWORD b, float d, float e, int fmt, void *gm) { return FALSE; }
WINAPI BOOL opengl32_wglUseFontOutlinesW(HANDLE dc, DWORD f, DWORD n, DWORD b, float d, float e, int fmt, void *gm) { return FALSE; }

/* ---- glu32 ---- */

WINAPI void glu32_gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zn, GLdouble zf)
{
    double t = zn * tan(fovy * 3.14159265358979323846 / 360), r = t * aspect;
    frustum(-r, r, -t, t, zn, zf);
}

WINAPI void glu32_gluOrtho2D(GLdouble l, GLdouble r, GLdouble b, GLdouble t) { ortho(l, r, b, t, -1, 1); }

WINAPI void glu32_gluLookAt(GLdouble ex, GLdouble ey, GLdouble ez, GLdouble cx, GLdouble cy, GLdouble cz, GLdouble ux,
                            GLdouble uy, GLdouble uz)
{
    double f[3] = { cx - ex, cy - ey, cz - ez }, u[3] = { ux, uy, uz }, s[3], v[3];
    double fl = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (fl == 0) return;
    for (int i = 0; i < 3; i++) f[i] /= fl;
    s[0] = f[1] * u[2] - f[2] * u[1], s[1] = f[2] * u[0] - f[0] * u[2], s[2] = f[0] * u[1] - f[1] * u[0];
    double sl = sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    if (sl == 0) return;
    for (int i = 0; i < 3; i++) s[i] /= sl;
    v[0] = s[1] * f[2] - s[2] * f[1], v[1] = s[2] * f[0] - s[0] * f[2], v[2] = s[0] * f[1] - s[1] * f[0];
    float m[16] = {
        (float)s[0], (float)v[0], (float)-f[0], 0,
        (float)s[1], (float)v[1], (float)-f[1], 0,
        (float)s[2], (float)v[2], (float)-f[2], 0,
        0, 0, 0, 1,
    };
    x_mult_matrix(m);
    translate(-ex, -ey, -ez);
}

WINAPI void glu32_gluPickMatrix(GLdouble x, GLdouble y, GLdouble w, GLdouble h, const GLint *vp)
{
    if (w <= 0 || h <= 0) return;
    translate((vp[2] - 2 * (x - vp[0])) / w, (vp[3] - 2 * (y - vp[1])) / h, 0);
    scale(vp[2] / w, vp[3] / h, 1);
}

static void mul_vec(const double *m, const double *in, double *out)
{
    for (int i = 0; i < 4; i++) out[i] = m[i] * in[0] + m[4 + i] * in[1] + m[8 + i] * in[2] + m[12 + i] * in[3];
}

static int invert4(const double *m, double *inv)
{
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) a[r][c] = m[c * 4 + r], a[r][c + 4] = r == c;
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-300) return 0;
        for (int k = 0; k < 8; k++) {
            double t = a[c][k];
            a[c][k] = a[p][k], a[p][k] = t;
        }
        double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++)
            if (r != c) {
                double f = a[r][c];
                for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) inv[c * 4 + r] = a[r][c + 4];
    return 1;
}

WINAPI int glu32_gluProject(GLdouble x, GLdouble y, GLdouble z, const GLdouble *mv, const GLdouble *pr, const GLint *vp,
                            GLdouble *wx, GLdouble *wy, GLdouble *wz)
{
    double in[4] = { x, y, z, 1 }, e[4], c[4];
    mul_vec(mv, in, e);
    mul_vec(pr, e, c);
    if (c[3] == 0) return 0;
    for (int i = 0; i < 3; i++) c[i] /= c[3];
    *wx = vp[0] + (c[0] + 1) * vp[2] / 2;
    *wy = vp[1] + (c[1] + 1) * vp[3] / 2;
    *wz = (c[2] + 1) / 2;
    return 1;
}

WINAPI int glu32_gluUnProject(GLdouble wx, GLdouble wy, GLdouble wz, const GLdouble *mv, const GLdouble *pr,
                              const GLint *vp, GLdouble *x, GLdouble *y, GLdouble *z)
{
    double m[16], inv[16];
    for (int c = 0; c < 4; c++)
        for (int i = 0; i < 4; i++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += pr[k * 4 + i] * mv[c * 4 + k];
            m[c * 4 + i] = s;
        }
    if (!invert4(m, inv)) return 0;
    double in[4] = { (wx - vp[0]) * 2 / vp[2] - 1, (wy - vp[1]) * 2 / vp[3] - 1, wz * 2 - 1, 1 }, o[4];
    mul_vec(inv, in, o);
    if (o[3] == 0) return 0;
    *x = o[0] / o[3], *y = o[1] / o[3], *z = o[2] / o[3];
    return 1;
}

WINAPI int glu32_gluBuild2DMipmaps(GLenum target, GLint internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
                                   const void *data)
{
    if (!C || (target != GL_TEXTURE_2D && !is_face(target)) || w <= 0 || h <= 0) return 100900;   /* GLU_INVALID_ENUM */
    tex_image(target, 0, format == 0x1902 ? 0x1902 : internal, w, h, 0, format, type, data);
    texture *t;
    level *lv = image_levels(target, &t);
    if (!lv || !lv[0].px) return 100902;    /* GLU_OUT_OF_MEMORY */
    make_mipmaps_lv(lv);
    return 0;
}

WINAPI int glu32_gluBuild1DMipmaps(GLenum target, GLint internal, GLsizei w, GLenum format, GLenum type, const void *data)
{
    if (!C || target != 0xDE0 || w <= 0) return 100900;   /* GLU_INVALID_ENUM */
    tex_image(target, 0, format == 0x1902 ? 0x1902 : internal, w, 1, 0, format, type, data);
    texture *t = bound_tex1d(C->bound1d);
    if (!t->lv[0].px) return 100902;    /* GLU_OUT_OF_MEMORY */
    make_mipmaps(t);
    return 0;
}

/* nearest-neighbour scaling, in the program's own format */
WINAPI int glu32_gluScaleImage(GLenum format, GLsizei wi, GLsizei hi, GLenum ti, const void *in, GLsizei wo, GLsizei ho,
                               GLenum to, void *out)
{
    int nc = comps(format), si = type_size(ti), so = type_size(to);
    if (!nc || !si || !so || wi <= 0 || hi <= 0 || wo <= 0 || ho <= 0) return 100900;
    int ua = C ? C->unpack_align : 4, pa = C ? C->pack_align : 4;
    size_t ri = ((size_t)wi * nc * si + ua - 1) / ua * ua, ro = ((size_t)wo * nc * so + pa - 1) / pa * pa;
    for (int y = 0; y < ho; y++)
        for (int x = 0; x < wo; x++) {
            const uint8_t *p = (const uint8_t *)in + (size_t)(y * hi / ho) * ri + (size_t)(x * wi / wo) * nc * si;
            uint8_t *q = (uint8_t *)out + (size_t)y * ro + (size_t)x * nc * so;
            for (int k = 0; k < nc; k++) {
                float v = comp_value(p + k * si, ti);
                switch (to) {
                case GL_UNSIGNED_BYTE: q[k] = (uint8_t)(clamp01(v) * 255 + 0.5f); break;
                case GL_FLOAT: ((float *)q)[k] = v; break;
                case GL_UNSIGNED_SHORT: ((uint16_t *)q)[k] = (uint16_t)(clamp01(v) * 65535 + 0.5f); break;
                default: q[k * so] = 0;
                }
            }
        }
    return 0;
}

WINAPI const GLubyte *glu32_gluErrorString(GLenum e)
{
    switch (e) {
    case 0: return (const GLubyte *)"no error";
    case GL_INVALID_ENUM: return (const GLubyte *)"invalid enumerant";
    case GL_INVALID_VALUE: return (const GLubyte *)"invalid value";
    case GL_INVALID_OPERATION: return (const GLubyte *)"invalid operation";
    case GL_STACK_OVERFLOW: return (const GLubyte *)"stack overflow";
    case GL_STACK_UNDERFLOW: return (const GLubyte *)"stack underflow";
    case GL_OUT_OF_MEMORY: return (const GLubyte *)"out of memory";
    case 100900: return (const GLubyte *)"invalid enumerant";
    case 100901: return (const GLubyte *)"invalid value";
    case 100902: return (const GLubyte *)"out of memory";
    }
    return NULL;
}

WINAPI const GLubyte *glu32_gluGetString(GLenum name)
{
    if (name == 100800) return (const GLubyte *)"1.2.2.0 Ditto";   /* GLU_VERSION */
    if (name == 100801) return (const GLubyte *)"";                 /* GLU_EXTENSIONS */
    return NULL;
}

/* quadrics */
typedef struct {
    GLenum normals, draw, orient;
    int texture;
} quadric;

enum { GLU_SMOOTH = 100000, GLU_FLAT = 100001, GLU_NONE = 100002, GLU_POINT = 100010, GLU_LINE = 100011,
       GLU_FILL = 100012, GLU_SILHOUETTE = 100013, GLU_OUTSIDE = 100020, GLU_INSIDE = 100021 };

WINAPI void *glu32_gluNewQuadric(void)
{
    quadric *q = calloc(1, sizeof *q);
    if (q) q->normals = GLU_SMOOTH, q->draw = GLU_FILL, q->orient = GLU_OUTSIDE;
    return q;
}

WINAPI void glu32_gluDeleteQuadric(void *q) { free(q); }
WINAPI void glu32_gluQuadricNormals(void *q, GLenum n) { if (q) ((quadric *)q)->normals = n; }
WINAPI void glu32_gluQuadricTexture(void *q, GLboolean t) { if (q) ((quadric *)q)->texture = t != 0; }
WINAPI void glu32_gluQuadricOrientation(void *q, GLenum o) { if (q) ((quadric *)q)->orient = o; }
WINAPI void glu32_gluQuadricDrawStyle(void *q, GLenum d) { if (q) ((quadric *)q)->draw = d; }
WINAPI void glu32_gluQuadricCallback(void *q, GLenum which, void *fn) {}

static GLenum strip_mode(const quadric *q)
{
    return q->draw == GLU_POINT ? GL_POINTS : q->draw == GLU_FILL ? GL_QUAD_STRIP : GL_LINE_STRIP;
}

static void qnormal(const quadric *q, double x, double y, double z)
{
    if (q->normals == GLU_NONE) return;
    double s = q->orient == GLU_INSIDE ? -1 : 1;
    x_normal((float)(x * s), (float)(y * s), (float)(z * s));
}

static void qvertex(const quadric *q, double s, double t, double x, double y, double z)
{
    if (q->texture) x_texcoord((float)s, (float)t, 0, 1);
    x_vertex((float)x, (float)y, (float)z, 1);
}

WINAPI void glu32_gluCylinder(void *qv, GLdouble base, GLdouble top, GLdouble height, GLint slices, GLint stacks)
{
    quadric *q = qv;
    if (!q || slices < 2 || stacks < 1) return;
    double nz = (base - top) / height, PI2 = 6.28318530717958647692;
    double len = sqrt(1 + nz * nz);
    if (q->draw == GLU_LINE || q->draw == GLU_SILHOUETTE) {
        /* rings and lines along the side */
        for (int j = 0; j <= stacks; j++) {
            if (q->draw == GLU_SILHOUETTE && j != 0 && j != stacks) continue;
            double z = height * j / stacks, r = base + (top - base) * j / stacks;
            x_begin(GL_LINE_LOOP);
            for (int i = 0; i < slices; i++) {
                double a = PI2 * i / slices;
                qnormal(q, sin(a) / len, cos(a) / len, nz / len);
                qvertex(q, (double)i / slices, (double)j / stacks, r * sin(a), r * cos(a), z);
            }
            x_end();
        }
        x_begin(GL_LINES);
        for (int i = 0; i < slices; i++) {
            double a = PI2 * i / slices;
            qnormal(q, sin(a) / len, cos(a) / len, nz / len);
            qvertex(q, (double)i / slices, 0, base * sin(a), base * cos(a), 0);
            qvertex(q, (double)i / slices, 1, top * sin(a), top * cos(a), height);
        }
        x_end();
        return;
    }
    for (int j = 0; j < stacks; j++) {
        double z0 = height * j / stacks, z1 = height * (j + 1) / stacks;
        double r0 = base + (top - base) * j / stacks, r1 = base + (top - base) * (j + 1) / stacks;
        x_begin(strip_mode(q));
        for (int i = 0; i <= slices; i++) {
            double a = PI2 * (i == slices ? 0 : i) / slices, sa = sin(a), ca = cos(a);
            qnormal(q, sa / len, ca / len, nz / len);
            if (q->orient == GLU_INSIDE) {
                qvertex(q, 1 - (double)i / slices, (double)(j + 1) / stacks, r1 * sa, r1 * ca, z1);
                qvertex(q, 1 - (double)i / slices, (double)j / stacks, r0 * sa, r0 * ca, z0);
            } else {
                qvertex(q, 1 - (double)i / slices, (double)j / stacks, r0 * sa, r0 * ca, z0);
                qvertex(q, 1 - (double)i / slices, (double)(j + 1) / stacks, r1 * sa, r1 * ca, z1);
            }
        }
        x_end();
    }
}

WINAPI void glu32_gluSphere(void *qv, GLdouble radius, GLint slices, GLint stacks)
{
    quadric *q = qv;
    if (!q || slices < 2 || stacks < 2) return;
    double PI = 3.14159265358979323846;
    for (int j = 0; j < stacks; j++) {
        double t0 = PI * j / stacks, t1 = PI * (j + 1) / stacks;
        x_begin(q->draw == GLU_FILL ? GL_QUAD_STRIP : q->draw == GLU_POINT ? GL_POINTS : GL_LINE_STRIP);
        for (int i = 0; i <= slices; i++) {
            double a = 2 * PI * (i == slices ? 0 : i) / slices, sa = sin(a), ca = cos(a);
            /* z from +r (top) down; glu's sphere has its poles on z */
            double x0 = sa * sin(t0), y0 = ca * sin(t0), z0 = cos(t0);
            double x1 = sa * sin(t1), y1 = ca * sin(t1), z1 = cos(t1);
            double s = 1 - (double)i / slices;
            if (q->orient == GLU_INSIDE) {
                qnormal(q, x0, y0, z0);
                qvertex(q, s, 1 - (double)j / stacks, x0 * radius, y0 * radius, z0 * radius);
                qnormal(q, x1, y1, z1);
                qvertex(q, s, 1 - (double)(j + 1) / stacks, x1 * radius, y1 * radius, z1 * radius);
            } else {
                qnormal(q, x1, y1, z1);
                qvertex(q, s, 1 - (double)(j + 1) / stacks, x1 * radius, y1 * radius, z1 * radius);
                qnormal(q, x0, y0, z0);
                qvertex(q, s, 1 - (double)j / stacks, x0 * radius, y0 * radius, z0 * radius);
            }
        }
        x_end();
    }
}

WINAPI void glu32_gluPartialDisk(void *qv, GLdouble inner, GLdouble outer, GLint slices, GLint loops, GLdouble start,
                                 GLdouble sweep)
{
    quadric *q = qv;
    if (!q || slices < 2 || loops < 1) return;
    double D = 3.14159265358979323846 / 180;
    qnormal(q, 0, 0, 1);
    for (int j = 0; j < loops; j++) {
        double r0 = inner + (outer - inner) * j / loops, r1 = inner + (outer - inner) * (j + 1) / loops;
        x_begin(q->draw == GLU_FILL ? GL_QUAD_STRIP : q->draw == GLU_POINT ? GL_POINTS : GL_LINE_STRIP);
        for (int i = 0; i <= slices; i++) {
            double a = (start + sweep * i / slices) * D, sa = sin(a), ca = cos(a);
            double ra = r1, rb = r0;
            if (q->orient == GLU_INSIDE) ra = r0, rb = r1;
            qvertex(q, 0.5 + sa * ra / (2 * outer), 0.5 + ca * ra / (2 * outer), ra * sa, ra * ca, 0);
            qvertex(q, 0.5 + sa * rb / (2 * outer), 0.5 + ca * rb / (2 * outer), rb * sa, rb * ca, 0);
        }
        x_end();
    }
}

WINAPI void glu32_gluDisk(void *q, GLdouble inner, GLdouble outer, GLint slices, GLint loops)
{
    glu32_gluPartialDisk(q, inner, outer, slices, loops, 0, 360);
}

/* the tessellator and NURBS are not here: their objects are NULL, which
 * a program that checks sees as out of memory */
WINAPI void *glu32_gluNewTess(void) { return NULL; }
WINAPI void glu32_gluDeleteTess(void *t) {}
WINAPI void *glu32_gluNewNurbsRenderer(void) { return NULL; }
WINAPI void glu32_gluDeleteNurbsRenderer(void *n) {}
