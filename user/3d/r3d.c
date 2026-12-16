/*
 * r3d.c: Ditto's software 3D renderer.  See r3d.h for what it does.
 *
 * The rasterizer works in fixed point, 4 bits below the pixel, with
 * 64-bit edge functions.  For each row it finds the exact first and last
 * pixel inside all three edges by integer division, so no pixel is
 * tested twice and none is guessed; pixel centres are at +0.5 and the
 * top-left rule decides pixels exactly on an edge.
 *
 * Along a row, 1/w is stepped exactly (it is linear on the screen) and
 * the rest (u, v, light, fog) is computed exactly at both ends of each
 * 16-pixel run and stepped linearly in between, which is what keeps a
 * software renderer to one division per 16 pixels.
 *
 * SPDX-License-Identifier: MIT
 */
#include "r3d.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- vectors and matrices ---- */

float v3_len(v3 a)
{
    return sqrtf(v3_dot(a, a));
}

v3 v3_norm(v3 a)
{
    float l = v3_len(a);
    return l > 0 ? v3_scale(a, 1 / l) : a;
}

m4 m4_identity(void)
{
    m4 r = { { 0 } };
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
    return r;
}

m4 m4_mul(m4 a, m4 b)
{
    m4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a.m[i * 4 + k] * b.m[k * 4 + j];
            r.m[i * 4 + j] = s;
        }
    return r;
}

m4 m4_translate(float x, float y, float z)
{
    m4 r = m4_identity();
    r.m[3] = x;
    r.m[7] = y;
    r.m[11] = z;
    return r;
}

m4 m4_scale(float x, float y, float z)
{
    m4 r = m4_identity();
    r.m[0] = x;
    r.m[5] = y;
    r.m[10] = z;
    return r;
}

m4 m4_rotate_x(float a)
{
    m4 r = m4_identity();
    float c = cosf(a), s = sinf(a);
    r.m[5] = c;
    r.m[6] = -s;
    r.m[9] = s;
    r.m[10] = c;
    return r;
}

m4 m4_rotate_y(float a)
{
    m4 r = m4_identity();
    float c = cosf(a), s = sinf(a);
    r.m[0] = c;
    r.m[2] = s;
    r.m[8] = -s;
    r.m[10] = c;
    return r;
}

m4 m4_rotate_z(float a)
{
    m4 r = m4_identity();
    float c = cosf(a), s = sinf(a);
    r.m[0] = c;
    r.m[1] = -s;
    r.m[4] = s;
    r.m[5] = c;
    return r;
}

m4 m4_perspective(float fovy, float aspect)
{
    m4 r = { { 0 } };
    float f = 1 / tanf(fovy / 2);
    r.m[0] = f / aspect;
    r.m[5] = f;
    r.m[10] = -1;               /* z isn't used: depth is 1/w */
    r.m[14] = -1;               /* w = -z: the distance in front of the camera */
    return r;
}

m4 m4_camera(v3 pos, float yaw, float pitch)
{
    /* the inverse of: translate to pos, turn by yaw, tilt by pitch */
    m4 r = m4_mul(m4_rotate_x(-pitch), m4_rotate_y(yaw));
    return m4_mul(r, m4_translate(-pos.x, -pos.y, -pos.z));
}

v3 m4_apply(const m4 *m, v3 p)
{
    const float *a = m->m;
    return (v3){ a[0] * p.x + a[1] * p.y + a[2] * p.z + a[3], a[4] * p.x + a[5] * p.y + a[6] * p.z + a[7],
                 a[8] * p.x + a[9] * p.y + a[10] * p.z + a[11] };
}

/* ---- textures ---- */

r3d_tex *r3d_tex_new(int logw, int logh)
{
    if (logw < 0 || logh < 0 || logw > 12 || logh > 12) return NULL;
    r3d_tex *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->logw = logw;
    t->logh = logh;
    int lw = logw, lh = logh;
    for (int i = 0; i < R3D_MAX_MIPS; i++) {
        t->mip[i] = calloc((size_t)1 << (lw + lh), sizeof(uint32_t));
        if (!t->mip[i]) {
            r3d_tex_free(t);
            return NULL;
        }
        t->levels = i + 1;
        if (!lw && !lh) break;
        if (lw) lw--;
        if (lh) lh--;
    }
    return t;
}

void r3d_tex_mipmap(r3d_tex *t)
{
    int lw = t->logw, lh = t->logh;
    for (int i = 1; i < t->levels; i++) {
        int sw = 1 << lw, nw = lw ? lw - 1 : 0, nh = lh ? lh - 1 : 0;
        const uint32_t *s = t->mip[i - 1];
        uint32_t *d = t->mip[i];
        for (int y = 0; y < 1 << nh; y++)
            for (int x = 0; x < 1 << nw; x++) {
                /* the 2x2 (or 2x1) texels above, averaged per channel */
                int x0 = lw ? 2 * x : x, y0 = lh ? 2 * y : y;
                int x1 = lw ? x0 + 1 : x0, y1 = lh ? y0 + 1 : y0;
                uint32_t a = s[y0 * sw + x0], b = s[y0 * sw + x1], c = s[y1 * sw + x0], e = s[y1 * sw + x1];
                uint32_t out = 0;
                for (int sh = 0; sh < 24; sh += 8) {
                    uint32_t v = ((a >> sh & 255) + (b >> sh & 255) + (c >> sh & 255) + (e >> sh & 255) + 2) / 4;
                    out |= v << sh;
                }
                d[y * (1 << nw) + x] = out;
            }
        lw = nw;
        lh = nh;
    }
}

void r3d_tex_free(r3d_tex *t)
{
    if (!t) return;
    for (int i = 0; i < R3D_MAX_MIPS; i++) free(t->mip[i]);
    free(t);
}

/* ---- the target ---- */

int r3d_init(r3d *r, uint32_t *px, int w, int h, int stride)
{
    memset(r, 0, sizeof *r);
    r->px = px;
    r->w = w;
    r->h = h;
    r->stride = stride;
    r->near = 0.05f;
    r->depth = calloc((size_t)w * h, sizeof(float));
    return r->depth ? 0 : -1;
}

void r3d_free(r3d *r)
{
    free(r->depth);
    free(r->xf);
    r->depth = NULL;
    r->xf = NULL;
}

void r3d_clear_depth(r3d *r)
{
    memset(r->depth, 0, (size_t)r->w * r->h * sizeof(float));
}

void r3d_clear(r3d *r, uint32_t color)
{
    for (int y = 0; y < r->h; y++) {
        uint32_t *p = r->px + (size_t)y * r->stride;
        for (int x = 0; x < r->w; x++) p[x] = color;
    }
    r3d_clear_depth(r);
    r->tris_in = r->tris_drawn = 0;
    r->pixels = 0;
}

/* ---- clipping ---- */

/* a vertex in clip space with what is interpolated */
typedef struct {
    float x, y, w;
    float u, v, r, g, b;
} cvert;

#define GUARD 4.0f              /* clip to 4 screens around the screen, not the screen itself */

enum { OUT_NEAR = 1, OUT_L = 2, OUT_R = 4, OUT_B = 8, OUT_T = 16,
       VIS_L = 32, VIS_R = 64, VIS_B = 128, VIS_T = 256 };

static unsigned outcode(const cvert *v, float near)
{
    unsigned c = 0;
    if (v->w < near) c |= OUT_NEAR;
    if (v->x < -GUARD * v->w) c |= OUT_L;
    if (v->x > GUARD * v->w) c |= OUT_R;
    if (v->y < -GUARD * v->w) c |= OUT_B;
    if (v->y > GUARD * v->w) c |= OUT_T;
    /* outside the screen itself (for rejecting whole triangles) */
    if (v->x < -v->w) c |= VIS_L;
    if (v->x > v->w) c |= VIS_R;
    if (v->y < -v->w) c |= VIS_B;
    if (v->y > v->w) c |= VIS_T;
    return c;
}

static float plane_dist(const cvert *v, int plane, float near)
{
    switch (plane) {
    case 0: return v->w - near;
    case 1: return GUARD * v->w + v->x;
    case 2: return GUARD * v->w - v->x;
    case 3: return GUARD * v->w + v->y;
    default: return GUARD * v->w - v->y;
    }
}

static cvert lerp_cv(const cvert *a, const cvert *b, float t)
{
    cvert o;
    const float *pa = &a->x, *pb = &b->x;
    float *po = &o.x;
    for (int i = 0; i < 8; i++) po[i] = pa[i] + (pb[i] - pa[i]) * t;
    return o;
}

/* clip the polygon in[0..n) against one plane; returns the new count */
static int clip_plane(const cvert *in, int n, cvert *out, int plane, float near)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const cvert *a = &in[i], *b = &in[(i + 1) % n];
        float da = plane_dist(a, plane, near), db = plane_dist(b, plane, near);
        if (da >= 0) out[m++] = *a;
        /* always from the inside end, so that two triangles sharing
         * this edge (each going round it its own way) get the very same
         * new vertex, and no crack opens between them */
        if ((da >= 0) != (db >= 0)) out[m++] = da >= 0 ? lerp_cv(a, b, da / (da - db)) : lerp_cv(b, a, db / (db - da));
    }
    return m;
}

/* ---- filling ---- */

#define SUB 16                  /* subpixel steps per pixel */
#define RUN 16                  /* pixels between exact perspective divisions */

typedef struct {
    float sx, sy;               /* screen position, pixels */
    int32_t fx, fy;             /* the same in fixed point */
    float a[6];                 /* 1/w, u/w, v/w, r/w, g/w, b/w */
} svert;

static inline uint32_t sample(const r3d_tex *t, int lod, uint32_t u, uint32_t v)
{
    /* u, v are 16.16 in level-0 texels */
    int lw = t->logw - lod, lh = t->logh - lod;
    if (lw < 0) lw = 0;
    if (lh < 0) lh = 0;
    uint32_t x = (u >> (16 + lod)) & ((1u << lw) - 1);
    uint32_t y = (v >> (16 + lod)) & ((1u << lh) - 1);
    return t->mip[lod][(y << lw) + x];
}

static void fill_triangle(r3d *r, const svert *v0, const svert *v1, const svert *v2, const r3d_tex *tex,
                          unsigned flags)
{
    int64_t x0 = v0->fx, y0 = v0->fy, x1 = v1->fx, y1 = v1->fy, x2 = v2->fx, y2 = v2->fy;
    int64_t area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area <= 0) return;

    /* bounding box in pixels, on the screen */
    int64_t minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int64_t maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int64_t miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int64_t maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    int px0 = (int)((minx - SUB / 2 + SUB - 1) / SUB), px1 = (int)((maxx - SUB / 2) / SUB);
    int py0 = (int)((miny - SUB / 2 + SUB - 1) / SUB), py1 = (int)((maxy - SUB / 2) / SUB);
    if (minx < SUB / 2) px0 = 0;
    if (miny < SUB / 2) py0 = 0;
    if (px0 < 0) px0 = 0;
    if (py0 < 0) py0 = 0;
    if (px1 > r->w - 1) px1 = r->w - 1;
    if (py1 > r->h - 1) py1 = r->h - 1;
    if (px0 > px1 || py0 > py1) return;

    /* edges: E(p) = dx * (py - ya) - dy * (px - xa), >= 0 inside;
     * an edge that isn't top or left loses its pixels exactly on it */
    int64_t ex[3] = { x0, x1, x2 }, ey[3] = { y0, y1, y2 };
    int64_t edx[3], edy[3], e_row[3];
    int64_t cx = (int64_t)px0 * SUB + SUB / 2, cy = (int64_t)py0 * SUB + SUB / 2;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        edx[i] = ex[j] - ex[i];
        edy[i] = ey[j] - ey[i];
        int topleft = edy[i] < 0 || (edy[i] == 0 && edx[i] > 0);
        e_row[i] = edx[i] * (cy - ey[i]) - edy[i] * (cx - ex[i]) - (topleft ? 0 : 1);
    }

    /* the attributes' planes over the screen */
    float fx0 = v0->sx, fy0 = v0->sy;
    float ax1 = v1->sx - fx0, ay1 = v1->sy - fy0, ax2 = v2->sx - fx0, ay2 = v2->sy - fy0;
    float farea = ax1 * ay2 - ay1 * ax2;
    if (farea == 0) return;
    float inv = 1 / farea;
    float dx[6], dy[6], base[6];
    for (int k = 0; k < 6; k++) {
        float d1 = v1->a[k] - v0->a[k], d2 = v2->a[k] - v0->a[k];
        dx[k] = (d1 * ay2 - d2 * ay1) * inv;
        dy[k] = (d2 * ax1 - d1 * ax2) * inv;
        base[k] = v0->a[k] - dx[k] * fx0 - dy[k] * fy0;     /* the value at screen (0, 0) */
    }

    int tw = tex ? 1 << tex->logw : 1, th = tex ? 1 << tex->logh : 1;
    int maxlod = tex && !(flags & R3D_NO_MIPMAP) ? tex->levels - 1 : 0;
    int fog = !(flags & R3D_NO_FOG) && r->fog_far > r->fog_near;
    float fog_scale = fog ? 256.0f / (r->fog_far - r->fog_near) : 0;
    uint32_t fr = r->fog_color >> 16 & 255, fg = r->fog_color >> 8 & 255, fb = r->fog_color & 255;
    int add = flags & R3D_ADD, key = flags & R3D_KEY;
    int zwrite = !(flags & (R3D_ADD | R3D_NO_DEPTH_WRITE));
    uint64_t drawn = 0;

    for (int y = py0; y <= py1; y++, e_row[0] += edx[0] * SUB, e_row[1] += edx[1] * SUB, e_row[2] += edx[2] * SUB) {
        /* the span where all three edges are >= 0: E(x) = e_row - edy * SUB * (x - px0) */
        int xs = px0, xe = px1;
        for (int i = 0; i < 3 && xs <= xe; i++) {
            int64_t step = -edy[i] * SUB;          /* change per pixel to the right */
            int64_t e = e_row[i];
            if (step == 0) {
                if (e < 0) xs = xe + 1;
            } else if (step > 0) {
                /* inside from the first x with e + step * k >= 0 */
                if (e < 0) {
                    int64_t k = (-e + step - 1) / step;
                    if (px0 + k > xs) xs = (int)(px0 + k > INT32_MAX ? INT32_MAX : px0 + k);
                }
            } else {
                /* inside until the last x with e + step * k >= 0 */
                if (e < 0) xs = xe + 1;
                else {
                    int64_t k = e / -step;
                    if (px0 + k < xe) xe = (int)(px0 + k);
                }
            }
        }
        if (xs > xe) continue;

        float fyc = y + 0.5f;
        uint32_t *prow = r->px + (size_t)y * r->stride;
        float *zrow = r->depth + (size_t)y * r->w;
        for (int x = xs; x <= xe;) {
            int n = xe - x + 1;
            if (n > RUN) n = RUN;
            /* exact values at the run's two ends */
            float xa = x + 0.5f, xb = x + n + 0.5f;
            float iwa = base[0] + dx[0] * xa + dy[0] * fyc, iwb = base[0] + dx[0] * xb + dy[0] * fyc;
            if (iwa <= 0) iwa = 1e-9f;
            if (iwb <= 0) iwb = 1e-9f;
            float wa = 1 / iwa, wb = 1 / iwb;
            float ua = (base[1] + dx[1] * xa + dy[1] * fyc) * wa, ub = (base[1] + dx[1] * xb + dy[1] * fyc) * wb;
            float va = (base[2] + dx[2] * xa + dy[2] * fyc) * wa, vb = (base[2] + dx[2] * xb + dy[2] * fyc) * wb;
            float la[3], lb[3];
            for (int k = 0; k < 3; k++) {
                la[k] = (base[3 + k] + dx[3 + k] * xa + dy[3 + k] * fyc) * wa;
                lb[k] = (base[3 + k] + dx[3 + k] * xb + dy[3 + k] * fyc) * wb;
                if (la[k] > 8) la[k] = 8;          /* keep the products in 32 bits */
                if (lb[k] > 8) lb[k] = 8;
            }
            /* mipmap level from the texture's footprint at the run's start */
            int lod = 0;
            if (maxlod) {
                float dudx = (dx[1] - ua * dx[0]) * wa * tw, dvdx = (dx[2] - va * dx[0]) * wa * th;
                float dudy = (dy[1] - ua * dy[0]) * wa * tw, dvdy = (dy[2] - va * dy[0]) * wa * th;
                float rx = dudx * dudx + dvdx * dvdx, ry = dudy * dudy + dvdy * dvdy;
                float rho2 = rx > ry ? rx : ry;
                if (rho2 > 1) {
                    lod = ilogbf(rho2) / 2;
                    if (lod > maxlod) lod = maxlod;
                }
            }
            /* stepped values: texel coordinates and light 16.16, fog 0..256 */
            float ufa = ua * tw * 65536.0f, ufb = ub * tw * 65536.0f;
            float vfa = va * th * 65536.0f, vfb = vb * th * 65536.0f;
            /* bring the run's start into the first repeat; the texture
             * wraps, and 16.16 values must stay in range */
            float pu = (float)tw * 65536.0f, pv = (float)th * 65536.0f;
            float off = floorf(ufa / pu) * pu;
            ufa -= off;
            ufb -= off;
            off = floorf(vfa / pv) * pv;
            vfa -= off;
            vfb -= off;
            float invn = 1.0f / n;
            float su = (ufb - ufa) * invn, sv = (vfb - vfa) * invn;
            if (su > 1e9f) su = 1e9f;
            if (su < -1e9f) su = -1e9f;
            if (sv > 1e9f) sv = 1e9f;
            if (sv < -1e9f) sv = -1e9f;
            uint32_t u = (uint32_t)(int32_t)ufa, du = (uint32_t)(int32_t)su;
            uint32_t v = (uint32_t)(int32_t)vfa, dv = (uint32_t)(int32_t)sv;
            int32_t lr = (int32_t)(la[0] * 65536 + 0.5f), dlr = (int32_t)((lb[0] - la[0]) * 65536 * invn);
            int32_t lg = (int32_t)(la[1] * 65536 + 0.5f), dlg = (int32_t)((lb[1] - la[1]) * 65536 * invn);
            int32_t lbl = (int32_t)(la[2] * 65536 + 0.5f), dlb = (int32_t)((lb[2] - la[2]) * 65536 * invn);
            int32_t f = 0, df = 0;
            if (fog) {
                float fa = (wa - r->fog_near) * fog_scale, fbv = (wb - r->fog_near) * fog_scale;
                if (fa > 512) fa = 512;
                if (fbv > 512) fbv = 512;
                if (fa < -512) fa = -512;
                if (fbv < -512) fbv = -512;
                f = (int32_t)(fa * 256);
                df = (int32_t)((fbv - fa) * 256 * invn);
            }
            float iw = iwa, diw = dx[0];
            for (int i = 0; i < n; i++, x++, u += du, v += dv, lr += dlr, lg += dlg, lbl += dlb, f += df, iw += diw) {
                if (iw <= zrow[x]) continue;
                uint32_t t = tex ? sample(tex, lod, u, v) : 0xffffff;
                if (key && !t) continue;
                int R = lr < 0 ? 0 : (int)((t >> 16 & 255) * (uint32_t)lr >> 16);
                int G = lg < 0 ? 0 : (int)((t >> 8 & 255) * (uint32_t)lg >> 16);
                int B = lbl < 0 ? 0 : (int)((t & 255) * (uint32_t)lbl >> 16);
                if (R > 255) R = 255;
                if (G > 255) G = 255;
                if (B > 255) B = 255;
                if (fog) {
                    int ff = f >> 8;
                    if (ff > 256) ff = 256;
                    if (ff > 0) {
                        if (add) {
                            R = R * (256 - ff) >> 8;
                            G = G * (256 - ff) >> 8;
                            B = B * (256 - ff) >> 8;
                        } else {
                            R += ((int)fr - R) * ff >> 8;
                            G += ((int)fg - G) * ff >> 8;
                            B += ((int)fb - B) * ff >> 8;
                        }
                    }
                }
                if (add) {
                    uint32_t d = prow[x];
                    R += d >> 16 & 255;
                    G += d >> 8 & 255;
                    B += d & 255;
                    if (R > 255) R = 255;
                    if (G > 255) G = 255;
                    if (B > 255) B = 255;
                }
                prow[x] = (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
                if (zwrite) zrow[x] = iw;
                drawn++;
            }
        }
    }
    r->pixels += drawn;
}

/* project one clipped vertex to the screen */
static void to_screen(const r3d *r, const cvert *c, svert *s)
{
    float iw = 1 / c->w;
    s->sx = (c->x * iw * 0.5f + 0.5f) * r->w;
    s->sy = (0.5f - c->y * iw * 0.5f) * r->h;
    s->fx = (int32_t)lrintf(s->sx * SUB);
    s->fy = (int32_t)lrintf(s->sy * SUB);
    /* the attribute planes use the same (snapped) positions */
    s->sx = s->fx / (float)SUB;
    s->sy = s->fy / (float)SUB;
    s->a[0] = iw;
    s->a[1] = c->u * iw;
    s->a[2] = c->v * iw;
    s->a[3] = c->r * iw;
    s->a[4] = c->g * iw;
    s->a[5] = c->b * iw;
}

static void draw_polygon(r3d *r, const cvert *p, int n, const r3d_tex *tex, unsigned flags)
{
    svert s[9];
    for (int i = 0; i < n; i++) to_screen(r, &p[i], &s[i]);
    /* the polygon's winding on the screen (y down: front faces have negative area) */
    int64_t area = 0;
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        area += (int64_t)s[i].fx * s[j].fy - (int64_t)s[j].fx * s[i].fy;
    }
    if (area == 0) return;
    int front = area < 0;
    if (!front && !(flags & R3D_CULL_NONE)) return;
    r->tris_drawn++;
    for (int i = 1; i + 1 < n; i++) {
        if (front) fill_triangle(r, &s[0], &s[i + 1], &s[i], tex, flags);
        else fill_triangle(r, &s[0], &s[i], &s[i + 1], tex, flags);
    }
}

typedef struct {
    cvert c;
    unsigned out;
} xvert;

void r3d_draw(r3d *r, const m4 *mvp, const r3d_vert *verts, int nverts, const uint16_t *idx, int nidx,
              const r3d_tex *tex, unsigned flags)
{
    if (nverts > r->xf_cap) {
        int cap = nverts + 256;
        void *p = realloc(r->xf, (size_t)cap * sizeof(xvert));
        if (!p) return;
        r->xf = p;
        r->xf_cap = cap;
    }
    xvert *xf = r->xf;
    const float *m = mvp->m;
    for (int i = 0; i < nverts; i++) {
        const r3d_vert *v = &verts[i];
        cvert *c = &xf[i].c;
        c->x = m[0] * v->x + m[1] * v->y + m[2] * v->z + m[3];
        c->y = m[4] * v->x + m[5] * v->y + m[6] * v->z + m[7];
        c->w = m[12] * v->x + m[13] * v->y + m[14] * v->z + m[15];
        c->u = v->u;
        c->v = v->v;
        c->r = v->r;
        c->g = v->g;
        c->b = v->b;
        xf[i].out = outcode(c, r->near);
    }
    for (int t = 0; t + 2 < nidx; t += 3) {
        int i0 = idx[t], i1 = idx[t + 1], i2 = idx[t + 2];
        if (i0 >= nverts || i1 >= nverts || i2 >= nverts) continue;
        r->tris_in++;
        unsigned o0 = xf[i0].out, o1 = xf[i1].out, o2 = xf[i2].out;
        /* entirely off one side of the screen, or behind the near plane */
        if (o0 & o1 & o2 & (OUT_NEAR | VIS_L | VIS_R | VIS_B | VIS_T)) continue;
        cvert a[9], b[9];
        a[0] = xf[i0].c;
        a[1] = xf[i1].c;
        a[2] = xf[i2].c;
        int n = 3;
        unsigned any = (o0 | o1 | o2) & (OUT_NEAR | OUT_L | OUT_R | OUT_B | OUT_T);
        if (any) {
            cvert *in = a, *out = b;
            for (int plane = 0; plane < 5 && n >= 3; plane++) {
                if (plane == 1 && (any & OUT_NEAR)) {
                    /* the new vertices on the near plane may be far
                     * outside the guard band: look again */
                    any = 0;
                    for (int i = 0; i < n; i++) any |= outcode(&in[i], r->near);
                }
                if (!(any & (1u << plane))) continue;
                n = clip_plane(in, n, out, plane, r->near);
                cvert *tmp = in;
                in = out;
                out = tmp;
            }
            if (n < 3) continue;
            if (in != a) memcpy(a, in, (size_t)n * sizeof *a);
        }
        draw_polygon(r, a, n, tex, flags);
    }
}
