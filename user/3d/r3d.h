/*
 * r3d.h: Ditto's 3D renderer, in software.
 *
 * Ditto has no graphics card driver, so 3D pictures are drawn by the CPU
 * into a plain 32-bit picture (a dwin window, or any memory):
 *
 *     r3d r;
 *     r3d_init(&r, pixels, 320, 240, 320);
 *     r3d_clear(&r, 0x101820);
 *     m4 vp = m4_mul(m4_perspective(1.2f, 4.0f / 3), m4_camera(pos, yaw, pitch));
 *     r3d_draw(&r, &vp, verts, nverts, idx, nidx, &tex, 0);
 *
 * What it does, as a graphics card of the late 1990s would:
 *   - transforms vertices by a 4x4 matrix and clips triangles against the
 *     near plane and a guard band around the screen;
 *   - fills them with exact fixed-point edge functions and the top-left
 *     rule, so triangles that share an edge never leave a gap or draw a
 *     pixel twice;
 *   - interpolates texture coordinates and light with perspective
 *     correction (exact every 16 pixels, linear between);
 *   - picks a mipmap level per span from the texture's screen footprint;
 *   - keeps a depth buffer of 1/w, and blends to a fog colour by depth;
 *   - can add instead of cover (glows), skip a colour key (cut-outs) and
 *     cull back faces.
 *
 * Pixels are 0x00RRGGBB, as in gfx.h.  Light is per vertex, 1.0 being
 * the texture's own colour and up to 4.0 brighter.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_R3D_H
#define DITTO_R3D_H

#include <stdint.h>

/* ---- vectors and matrices (column vectors, m[row * 4 + col]) ---- */

typedef struct { float x, y, z; } v3;
typedef struct { float m[16]; } m4;

static inline v3 v3_make(float x, float y, float z) { return (v3){ x, y, z }; }
static inline v3 v3_add(v3 a, v3 b) { return (v3){ a.x + b.x, a.y + b.y, a.z + b.z }; }
static inline v3 v3_sub(v3 a, v3 b) { return (v3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static inline v3 v3_scale(v3 a, float s) { return (v3){ a.x * s, a.y * s, a.z * s }; }
static inline float v3_dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline v3 v3_cross(v3 a, v3 b)
{
    return (v3){ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
float v3_len(v3 a);
v3 v3_norm(v3 a);

m4 m4_identity(void);
m4 m4_mul(m4 a, m4 b);                          /* a * b: b first, then a */
m4 m4_translate(float x, float y, float z);
m4 m4_scale(float x, float y, float z);
m4 m4_rotate_x(float a);
m4 m4_rotate_y(float a);
m4 m4_rotate_z(float a);
/* Perspective with vertical field of view fovy (radians) and aspect w/h;
 * the camera looks down -z.  Depth is kept as 1/w, so there is no far
 * plane, and the near plane is r3d's `near`. */
m4 m4_perspective(float fovy, float aspect);
/* The view from pos, turned yaw radians (0 looks down -z, positive turns
 * right) and pitched (positive looks up). */
m4 m4_camera(v3 pos, float yaw, float pitch);
v3 m4_apply(const m4 *m, v3 p);                 /* p as a point, w dropped */

/* ---- textures ---- */

#define R3D_MAX_MIPS 12

typedef struct {
    int logw, logh;                 /* 2^logw x 2^logh texels */
    int levels;                     /* mipmap levels, the first being the texture itself */
    uint32_t *mip[R3D_MAX_MIPS];    /* level i is (w >> i) x (h >> i), at least 1 x 1 */
} r3d_tex;

/* A texture of 2^logw x 2^logh texels (filled with black); NULL when out
 * of memory.  Draw into mip[0], then call r3d_tex_mipmap. */
r3d_tex *r3d_tex_new(int logw, int logh);
void r3d_tex_mipmap(r3d_tex *t);                /* make the smaller levels from mip[0] */
void r3d_tex_free(r3d_tex *t);

/* ---- drawing ---- */

typedef struct {
    float x, y, z;                  /* position */
    float u, v;                     /* texture coordinates, in repeats (1.0 = once across) */
    float r, g, b;                  /* light: 1.0 = the texel as it is */
} r3d_vert;

enum {
    R3D_CULL_NONE = 0x1,            /* draw back faces too (default: only counter-clockwise) */
    R3D_ADD = 0x2,                  /* add to the picture (glow); doesn't write depth */
    R3D_KEY = 0x4,                  /* texels that are exactly 0 are holes */
    R3D_NO_FOG = 0x8,
    R3D_NO_DEPTH_WRITE = 0x10,
    R3D_NO_MIPMAP = 0x20,
};

typedef struct {
    uint32_t *px;
    int w, h, stride;
    float *depth;                   /* 1/w per pixel; 0 is infinitely far */
    uint32_t fog_color;
    float fog_near, fog_far;        /* distance (w) where fog starts and is complete; 0, 0 = none */
    float near;                     /* nothing nearer than this is drawn (0.05 by default) */
    /* counted by r3d_draw, cleared by r3d_clear */
    uint32_t tris_in, tris_drawn;
    uint64_t pixels;
    /* scratch for transformed vertices */
    void *xf;
    int xf_cap;
} r3d;

/* Draw into px (w x h, rows stride pixels apart).  Allocates the depth
 * buffer; returns -1 when out of memory. */
int r3d_init(r3d *r, uint32_t *px, int w, int h, int stride);
void r3d_free(r3d *r);
/* Fill the picture with colour and the depth buffer with "far". */
void r3d_clear(r3d *r, uint32_t color);
void r3d_clear_depth(r3d *r);
/* Triangles idx[0..2], idx[3..5]... of verts, transformed by mvp.  tex
 * may be NULL for plain white. */
void r3d_draw(r3d *r, const m4 *mvp, const r3d_vert *verts, int nverts, const uint16_t *idx, int nidx,
              const r3d_tex *tex, unsigned flags);

#endif
