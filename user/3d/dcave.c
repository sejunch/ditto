/*
 * dcave: "빛 동굴", a 3D game drawn entirely by the CPU.
 *
 * You carry a lantern through a cave made from a seed.  Collect every
 * glowing crystal and the purple gate opens to the next, deeper level;
 * shades drift out of the dark toward your light, and a bolt of light
 * (Space) sends them back.
 *
 *     dcave                       play, in a window of Ditto's window system
 *     dcave --seed 7              another cave
 *     dcave --bench 300           no window: walk the cave 300 frames, print speed
 *     dcave --bench 60 --shot f.ppm --size 640x480 [--pose]
 *     dcave --demo 20             walk the cave by itself in a window for 20 s
 *
 * Every picture comes from r3d (r3d.c): there is no graphics card driver
 * in Ditto, so this is a game of the late-1990s kind, drawn by hand.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "art.h"
#include "cave.h"
#include "dwin.h"
#include "r3d.h"

#define TICK (1.0f / 60)
#define MAX_BOLTS 32
#define MAX_PARTS 512

enum { KEY_Q = 16, KEY_W = 17, KEY_E = 18, KEY_P = 25, KEY_A = 30, KEY_S = 31, KEY_D = 32, KEY_F = 33, KEY_M = 50 };

typedef struct {
    float x, y, z, hp, phase, hurt, wander_a, wander_t, speed;
    int alive, chasing;
} shade;

typedef struct {
    float x, y, z, dx, dy, dz, life;
    int alive;
} bolt;

typedef struct {
    float x, y, z, vx, vy, vz, life, max, size, r, g, b;
} part;

enum { PLAYING, DEAD, PASSING };

typedef struct {
    cave cv;
    uint32_t seed;
    int level;
    /* the player */
    float x, z, y, vy, yaw, pitch, hp, cool, hurt, calm, bob, walked;
    int state;
    float state_t;
    int taken, score, banished;
    int portal_open;
    shade shades[MAX_SHADES];
    bolt bolts[MAX_BOLTS];
    part parts[MAX_PARTS];
    int nparts;
    float t;
    uint32_t rng;
    char msg[160];
    float msg_t;
    /* input */
    unsigned char held[256];
    int show_map, show_help, paused, bench;
} game;

static r3d_tex *tex[NART];

/* ---- small things ---- */

static float frnd(game *g) { return cave_randf(&g->rng); }

static void say(game *g, float secs, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void say(game *g, float secs, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->msg, sizeof g->msg, fmt, ap);
    va_end(ap);
    g->msg_t = secs;
}

static void burst(game *g, float x, float y, float z, int n, float r, float gr, float b, float speed, float size)
{
    for (int i = 0; i < n; i++) {
        part *p = g->nparts < MAX_PARTS ? &g->parts[g->nparts++] : &g->parts[(int)(frnd(g) * MAX_PARTS)];
        float a = frnd(g) * 6.2831853f, e = (frnd(g) - 0.3f) * 3.0f, s = speed * (0.3f + frnd(g));
        *p = (part){ x, y, z, cosf(a) * s, e * s * 0.6f, sinf(a) * s, 0, 0.6f + frnd(g) * 0.7f, size, r, gr, b };
    }
}

static void start_level(game *g, int level, int keep_hp)
{
    if (cave_build(&g->cv, g->seed, level) < 0) {
        fprintf(stderr, "dcave: 메모리가 모자랍니다\n");
        exit(1);
    }
    g->level = level;
    g->x = (g->cv.start_x + 0.5f) * CELL;
    g->z = (g->cv.start_z + 0.5f) * CELL;
    g->y = cave_floor_at(&g->cv, g->x, g->z);
    g->vy = 0;
    /* face the longest open direction */
    g->yaw = 0;
    float best = -1;
    for (int d = 0; d < 16; d++) {
        float a = d * 6.2831853f / 16, len = 0;
        while (len < 20 && cave_sees(&g->cv, g->x, g->z, g->x + sinf(a) * len, g->z - cosf(a) * len)) len += 0.5f;
        if (len > best) {
            best = len;
            g->yaw = a;
        }
    }
    g->pitch = 0;
    if (!keep_hp) g->hp = 100;
    else if ((g->hp += 30) > 100) g->hp = 100;
    g->taken = 0;
    g->portal_open = 0;
    g->state = PLAYING;
    g->state_t = 0;
    g->nparts = 0;
    g->cool = g->hurt = 0;
    memset(g->bolts, 0, sizeof g->bolts);
    memset(g->shades, 0, sizeof g->shades);
    for (int i = 0; i < g->cv.nshades; i++) {
        shade *s = &g->shades[i];
        s->x = (g->cv.shade_cells[i][0] + 0.5f) * CELL;
        s->z = (g->cv.shade_cells[i][1] + 0.5f) * CELL;
        s->y = cave_floor_at(&g->cv, s->x, s->z) + 1.1f;
        s->hp = 2;
        s->alive = 1;
        s->phase = frnd(g) * 6.28f;
        s->wander_a = frnd(g) * 6.28f;
        s->speed = 2.0f + level * 0.15f;
        if (s->speed > 3.6f) s->speed = 3.6f;
    }
    say(g, 5, "%d층: 수정 %d개를 모으면 보라빛 문이 열립니다", level, g->cv.ncrystals);
}

/* ---- the world moving on, TICK seconds at a time ---- */

typedef struct {
    float fwd, side, turn;
    int run, shoot;
} input;

static void shoot(game *g)
{
    for (int i = 0; i < MAX_BOLTS; i++) {
        bolt *b = &g->bolts[i];
        if (b->alive) continue;
        float cp = cosf(g->pitch);
        b->dx = sinf(g->yaw) * cp;
        b->dz = -cosf(g->yaw) * cp;
        b->dy = sinf(g->pitch);
        b->x = g->x + b->dx * 0.6f;
        b->z = g->z + b->dz * 0.6f;
        b->y = g->y + EYE - 0.25f + b->dy * 0.6f;
        b->life = 1.6f;
        b->alive = 1;
        g->cool = 0.35f;
        return;
    }
}

static void step(game *g, const input *in)
{
    float dt = TICK;
    g->t += dt;
    if (g->msg_t > 0) g->msg_t -= dt;
    g->state_t += dt;
    cave *cv = &g->cv;

    if (g->state == PLAYING) {
        /* walking */
        g->yaw += in->turn * 2.4f * dt;
        float speed = in->run ? 6.0f : 3.6f;
        float fx = sinf(g->yaw), fz = -cosf(g->yaw);
        float mx = (fx * in->fwd - fz * in->side), mz = (fz * in->fwd + fx * in->side);
        float len = sqrtf(mx * mx + mz * mz);
        if (len > 1) {
            mx /= len;
            mz /= len;
        }
        float ox = g->x, oz = g->z;
        if (!g->bench) cave_move(cv, &g->x, &g->z, g->y, mx * speed * dt, mz * speed * dt, PLAYER_R);
        float moved = sqrtf((g->x - ox) * (g->x - ox) + (g->z - oz) * (g->z - oz));
        g->walked += moved;
        g->bob = moved > 0.001f ? g->bob + moved * 2.2f : g->bob * 0.9f;
        /* the floor: step up at once, fall down */
        float fl = cave_floor_at(cv, g->x, g->z);
        if (fl > g->y) {
            g->y += (fl - g->y) * 0.5f;
            if (fl - g->y < 0.01f) g->y = fl;
            g->vy = 0;
        } else if (fl < g->y) {
            g->vy -= 18 * dt;
            g->y += g->vy * dt;
            if (g->y <= fl) {
                g->y = fl;
                g->vy = 0;
            }
        }
        if (g->cool > 0) g->cool -= dt;
        if (in->shoot && g->cool <= 0) shoot(g);
        if (g->hurt > 0) g->hurt -= dt;
        g->calm += dt;
        if (g->calm > 3 && g->hp < 100) g->hp += 3 * dt;

        /* crystals */
        for (int i = 0; i < cv->ncrystals; i++) {
            crystal *c = &cv->crystals[i];
            if (c->taken) continue;
            float dx = c->x - g->x, dz = c->z - g->z, dy = c->y - (g->y + 1);
            if (dx * dx + dz * dz + dy * dy < 1.3f * 1.3f) {
                c->taken = 1;
                g->taken++;
                g->score += 100;
                burst(g, c->x, c->y, c->z, 40, 0.4f, 0.9f, 1.4f, 3, 0.18f);
                if (g->taken == cv->ncrystals) {
                    g->portal_open = 1;
                    say(g, 6, "수정을 모두 모았습니다! 보라빛 문이 열렸습니다");
                } else {
                    say(g, 2.5f, "수정 %d / %d", g->taken, cv->ncrystals);
                }
                cave_relight(cv, g->portal_open);
            }
        }
        /* the gate */
        float ex = (cv->exit_x + 0.5f) * CELL, ez = (cv->exit_z + 0.5f) * CELL;
        if (g->portal_open && (g->x - ex) * (g->x - ex) + (g->z - ez) * (g->z - ez) < 1.2f * 1.2f) {
            g->state = PASSING;
            g->state_t = 0;
            g->score += 500;
            say(g, 3, "%d층을 지났습니다. 더 깊이 내려갑니다…", g->level);
        }
    } else if (g->state == PASSING && g->state_t > 1.5f) {
        start_level(g, g->level + 1, 1);
        return;
    }

    /* bolts */
    for (int i = 0; i < MAX_BOLTS; i++) {
        bolt *b = &g->bolts[i];
        if (!b->alive) continue;
        float sp = 16 * dt;
        b->x += b->dx * sp;
        b->y += b->dy * sp;
        b->z += b->dz * sp;
        b->life -= dt;
        int cx, cz;
        int hit = b->life <= 0 || !cave_cell_of(b->x, b->z, &cx, &cz) || !cv->open[cz][cx] ||
                  b->y < cv->floor[cz][cx] || b->y > cv->ceil[cz][cx];
        for (int k = 0; k < cv->nshades && !hit; k++) {
            shade *s = &g->shades[k];
            if (!s->alive) continue;
            float dx = s->x - b->x, dy = s->y - b->y, dz = s->z - b->z;
            if (dx * dx + dy * dy + dz * dz < 0.7f * 0.7f) {
                hit = 1;
                s->hurt = 0.25f;
                s->x += b->dx * 0.6f;
                s->z += b->dz * 0.6f;
                if (--s->hp <= 0) {
                    s->alive = 0;
                    g->banished++;
                    g->score += 50;
                    burst(g, s->x, s->y, s->z, 50, 0.7f, 0.25f, 1.0f, 4, 0.22f);
                }
            }
        }
        if (hit) {
            b->alive = 0;
            burst(g, b->x - b->dx * 0.2f, b->y, b->z - b->dz * 0.2f, 10, 1.2f, 1.0f, 0.6f, 2, 0.12f);
        }
    }

    /* shades */
    for (int i = 0; i < cv->nshades; i++) {
        shade *s = &g->shades[i];
        if (!s->alive) continue;
        s->phase += dt * 2;
        if (s->hurt > 0) s->hurt -= dt;
        float dx = g->x - s->x, dz = g->z - s->z, d = sqrtf(dx * dx + dz * dz);
        s->chasing = g->state == PLAYING && d < 14 && cave_sees(cv, s->x, s->z, g->x, g->z);
        float mx, mz, sp;
        if (s->chasing) {
            mx = dx / (d + 1e-6f);
            mz = dz / (d + 1e-6f);
            sp = s->speed;
        } else {
            s->wander_t -= dt;
            if (s->wander_t <= 0) {
                s->wander_a = frnd(g) * 6.2831853f;
                s->wander_t = 1 + frnd(g) * 2;
            }
            mx = cosf(s->wander_a);
            mz = sinf(s->wander_a);
            sp = 0.9f;
        }
        /* keep apart from each other */
        for (int k = 0; k < cv->nshades; k++) {
            shade *o = &g->shades[k];
            if (k == i || !o->alive) continue;
            float ax = s->x - o->x, az = s->z - o->z, a2 = ax * ax + az * az;
            if (a2 < 1 && a2 > 1e-6f) {
                mx += ax / a2 * 0.3f;
                mz += az / a2 * 0.3f;
            }
        }
        float ox = s->x, oz = s->z;
        float fl = cave_floor_at(cv, s->x, s->z);
        if (d > 0.8f || !s->chasing) cave_move(cv, &s->x, &s->z, fl, mx * sp * dt, mz * sp * dt, 0.4f);
        if (!s->chasing && fabsf(s->x - ox) + fabsf(s->z - oz) < sp * dt * 0.3f) s->wander_t = 0;
        float want = cave_floor_at(cv, s->x, s->z) + 1.1f + sinf(s->phase) * 0.15f;
        s->y += (want - s->y) * 0.1f;
        /* touching the player drains them */
        if (g->state == PLAYING && d < 1.0f && !g->bench) {
            g->hp -= 30 * dt;
            g->hurt = 0.3f;
            g->calm = 0;
            if (g->hp <= 0) {
                g->hp = 0;
                g->state = DEAD;
                g->state_t = 0;
                say(g, 1e9f, "쓰러졌습니다. Enter를 누르면 %d층을 처음부터 다시 합니다", g->level);
            }
        }
    }

    /* sparks */
    for (int i = 0; i < g->nparts;) {
        part *p = &g->parts[i];
        p->life += dt;
        if (p->life >= p->max) {
            *p = g->parts[--g->nparts];
            continue;
        }
        p->vy -= 3 * dt;
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->z += p->vz * dt;
        p->vx *= 0.97f;
        p->vz *= 0.97f;
        i++;
    }

    /* the map: what the lantern has shown */
    int pcx, pcz;
    if (cave_cell_of(g->x, g->z, &pcx, &pcz))
        for (int z = pcz - 4; z <= pcz + 4; z++)
            for (int x = pcx - 4; x <= pcx + 4; x++)
                if (x >= 0 && z >= 0 && x < CAVE_N && z < CAVE_N && !cv->seen[z][x] &&
                    cave_sees(cv, g->x, g->z, (x + 0.5f) * CELL, (z + 0.5f) * CELL))
                    cv->seen[z][x] = 1;
}

/* ---- drawing ---- */

typedef struct {
    v3 eye, right, up, fwd;
    m4 vp;
    float lantern;              /* how far the lantern reaches */
} view;

static r3d_vert *scratch;
static int scratch_cap;

static r3d_vert *scratch_get(int n)
{
    if (n > scratch_cap) {
        scratch_cap = n + 1024;
        scratch = realloc(scratch, (size_t)scratch_cap * sizeof *scratch);
        if (!scratch) exit(1);
    }
    return scratch;
}

/* the lantern's light on a point with normal n, and the bolts' */
static void lit(const game *g, const view *v, float x, float y, float z, float nx, float ny, float nz, float *r,
                float *gr, float *b)
{
    float dx = v->eye.x - x, dy = v->eye.y - 0.2f - y, dz = v->eye.z - z;
    float d2 = dx * dx + dy * dy + dz * dz, reach = v->lantern;
    if (d2 < reach * reach) {
        float d = sqrtf(d2) + 1e-6f;
        float lam = (dx * nx + dy * ny + dz * nz) / d;
        if (lam > 0) {
            float f = 1 - d / reach;
            float k = (0.25f + 0.75f * lam) * f * f * 1.9f;
            *r += 1.0f * k;
            *gr += 0.78f * k;
            *b += 0.5f * k;
        }
    }
    for (int i = 0; i < MAX_BOLTS; i++) {
        const bolt *bo = &g->bolts[i];
        if (!bo->alive) continue;
        float ex = bo->x - x, ey = bo->y - y, ez = bo->z - z, e2 = ex * ex + ey * ey + ez * ez;
        if (e2 > 16) continue;
        float d = sqrtf(e2) + 1e-6f, lam = (ex * nx + ey * ny + ez * nz) / d;
        if (lam <= 0) continue;
        float f = 1 - d / 4;
        *r += 1.4f * lam * f * f;
        *gr += 1.2f * lam * f * f;
        *b += 0.7f * lam * f * f;
    }
}

/* is the box outside the view? */
static int box_hidden(const view *v, const float mn[3], const float mx[3], float near)
{
    unsigned all = 0x1f;
    for (int i = 0; i < 8; i++) {
        float x = i & 1 ? mx[0] : mn[0], y = i & 2 ? mx[1] : mn[1], z = i & 4 ? mx[2] : mn[2];
        const float *m = v->vp.m;
        float cx = m[0] * x + m[1] * y + m[2] * z + m[3];
        float cy = m[4] * x + m[5] * y + m[6] * z + m[7];
        float cw = m[12] * x + m[13] * y + m[14] * z + m[15];
        unsigned o = 0;
        if (cw < near) o |= 1;
        if (cx < -cw) o |= 2;
        if (cx > cw) o |= 4;
        if (cy < -cw) o |= 8;
        if (cy > cw) o |= 16;
        all &= o;
    }
    return all != 0;
}

static void billboard(r3d *r, const view *v, float x, float y, float z, float size, float spin, float cr, float cg,
                      float cb, const r3d_tex *t)
{
    float c = cosf(spin) * size, s = sinf(spin) * size;
    v3 a = v3_add(v3_scale(v->right, c), v3_scale(v->up, s));    /* the quad's turned axes */
    v3 bb = v3_add(v3_scale(v->right, -s), v3_scale(v->up, c));
    v3 p = v3_make(x, y, z);
    v3 q[4] = { v3_sub(v3_sub(p, a), bb), v3_sub(v3_add(p, a), bb), v3_add(v3_add(p, a), bb), v3_add(v3_sub(p, a), bb) };
    static const float uv[4][2] = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };
    r3d_vert vs[4];
    for (int i = 0; i < 4; i++) vs[i] = (r3d_vert){ q[i].x, q[i].y, q[i].z, uv[i][0], uv[i][1], cr, cg, cb };
    static const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    /* glows aren't dimmed by fog: they show the way from afar */
    r3d_draw(r, &v->vp, vs, 4, idx, 6, t, R3D_ADD | R3D_CULL_NONE | R3D_NO_MIPMAP | R3D_NO_FOG);
}

/* an octahedron, turned and stretched: a crystal */
static void draw_crystal(r3d *r, const view *v, const crystal *c, float t)
{
    static const float pts[6][3] = { { 0, 1.6f, 0 }, { 0, -1.6f, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, { -1, 0, 0 }, { 0, 0, -1 } };
    static const uint16_t faces[8][3] = { { 0, 3, 2 }, { 0, 4, 3 }, { 0, 5, 4 }, { 0, 2, 5 },
                                          { 1, 2, 3 }, { 1, 3, 4 }, { 1, 4, 5 }, { 1, 5, 2 } };
    float a = t * 1.5f + c->x, ca = cosf(a), sa = sinf(a), s = 0.32f;
    float y = c->y + sinf(t * 2 + c->z) * 0.12f;
    r3d_vert vs[24];
    uint16_t idx[24];
    for (int f = 0; f < 8; f++) {
        /* flat light per face: brighter facing up and toward the eye */
        float br = 0.9f + 0.5f * (f & 1) + (f < 4 ? 0.3f : 0);
        for (int k = 0; k < 3; k++) {
            const float *p = pts[faces[f][k]];
            float px = p[0] * ca - p[2] * sa, pz = p[0] * sa + p[2] * ca;
            vs[f * 3 + k] = (r3d_vert){ c->x + px * s, y + p[1] * s, c->z + pz * s, p[0] * 0.5f + 0.5f, p[1] * 0.3f + 0.5f,
                                        br, br, br };
            idx[f * 3 + k] = (uint16_t)(f * 3 + k);
        }
    }
    r3d_draw(r, &v->vp, vs, 24, idx, 24, tex[ART_CRYSTAL], R3D_NO_FOG);
    billboard(r, v, c->x, y, c->z, 0.9f + 0.1f * sinf(t * 3), 0, 0.25f, 0.6f, 0.9f, tex[ART_GLOW]);
}

static void draw_shade(r3d *r, const game *g, const view *v, const shade *s)
{
    enum { SEG = 10, RING = 6 };
    r3d_vert vs[(SEG + 1) * (RING + 1)];
    uint16_t idx[SEG * RING * 6];
    int n = 0, k = 0;
    float rad = 0.48f;
    for (int j = 0; j <= RING; j++) {
        float pa = (float)j / RING * 3.14159265f;
        for (int i = 0; i <= SEG; i++) {
            float ta = (float)i / SEG * 6.2831853f;
            /* a smoky, wobbling ball */
            float w = 1 + 0.12f * sinf(ta * 3 + s->phase * 2 + j) + 0.08f * sinf(pa * 4 - s->phase * 3);
            float nx = sinf(pa) * cosf(ta), ny = cosf(pa), nz = sinf(pa) * sinf(ta);
            float x = s->x + nx * rad * w, y = s->y + ny * rad * w * 1.25f, z = s->z + nz * rad * w;
            float lr = 0.15f, lg = 0.1f, lb = 0.2f;
            lit(g, v, x, y, z, nx, ny, nz, &lr, &lg, &lb);
            if (s->hurt > 0) lr = lg = lb = 3;
            vs[n++] = (r3d_vert){ x, y, z, (float)i / SEG * 2, (float)j / RING + s->phase * 0.1f, lr, lg, lb };
        }
    }
    for (int j = 0; j < RING; j++)
        for (int i = 0; i < SEG; i++) {
            uint16_t a = (uint16_t)(j * (SEG + 1) + i), b = (uint16_t)(a + 1), c = (uint16_t)(a + SEG + 1),
                     d = (uint16_t)(c + 1);
            idx[k++] = a; idx[k++] = c; idx[k++] = b;
            idx[k++] = b; idx[k++] = c; idx[k++] = d;
        }
    r3d_draw(r, &v->vp, vs, n, idx, k, tex[ART_SHADE], 0);
    /* two eyes, toward the player */
    float dx = v->eye.x - s->x, dz = v->eye.z - s->z, d = sqrtf(dx * dx + dz * dz) + 1e-6f;
    dx /= d;
    dz /= d;
    float ex = s->x + dx * rad * 0.95f, ez = s->z + dz * rad * 0.95f, ey = s->y + 0.12f;
    float hot = s->chasing ? 1.6f : 0.8f;
    billboard(r, v, ex - dz * 0.16f, ey, ez + dx * 0.16f, 0.12f, 0, hot, 0.15f, 0.1f, tex[ART_GLOW]);
    billboard(r, v, ex + dz * 0.16f, ey, ez - dx * 0.16f, 0.12f, 0, hot, 0.15f, 0.1f, tex[ART_GLOW]);
}

static const unsigned cave_tex[NTEX_CAVE] = { ART_WALL, ART_FLOOR, ART_CEIL };

/* draw the world as the player sees it */
static void render(game *g, r3d *r)
{
    cave *cv = &g->cv;
    view v;
    float bob = sinf(g->bob) * 0.05f;
    v.eye = v3_make(g->x, g->y + EYE + bob, g->z);
    float aspect = (float)r->w / r->h, fovy = aspect > 1.5f ? 1.0f : 1.15f;
    v.vp = m4_mul(m4_perspective(fovy, aspect), m4_camera(v.eye, g->yaw, g->pitch));
    float cy = cosf(g->yaw), sy = sinf(g->yaw), cp = cosf(g->pitch), sp = sinf(g->pitch);
    v.fwd = v3_make(sy * cp, sp, -cy * cp);
    v.right = v3_make(cy, 0, sy);
    v.up = v3_cross(v.right, v.fwd);
    v.lantern = 7 + g->hp / 100 * 4 + 0.3f * sinf(g->t * 9) * sinf(g->t * 5.3f);

    uint32_t dark = 0x06070b;
    r->fog_color = dark;
    r->fog_near = 5;
    r->fog_far = 26;
    r3d_clear(r, getenv("DCAVE_HOLES") ? 0xff00ff : dark);

    /* rock, chunk by chunk */
    for (int cz = 0; cz < NCHUNK; cz++)
        for (int cx = 0; cx < NCHUNK; cx++) {
            cave_chunk *ch = &cv->chunks[cz][cx];
            if (ch->min[0] > ch->max[0]) continue;
            /* past the fog, or out of the view */
            float nx = v.eye.x < ch->min[0] ? ch->min[0] : v.eye.x > ch->max[0] ? ch->max[0] : v.eye.x;
            float nz = v.eye.z < ch->min[2] ? ch->min[2] : v.eye.z > ch->max[2] ? ch->max[2] : v.eye.z;
            if ((nx - v.eye.x) * (nx - v.eye.x) + (nz - v.eye.z) * (nz - v.eye.z) > r->fog_far * r->fog_far) continue;
            if (box_hidden(&v, ch->min, ch->max, r->near)) continue;
            for (int t = 0; t < NTEX_CAVE; t++) {
                cave_mesh *m = &ch->mesh[t];
                if (!m->ni) continue;
                r3d_vert *vs = scratch_get(m->nv);
                for (int i = 0; i < m->nv; i++) {
                    const cave_vert *cvv = &m->v[i];
                    float lr = cvv->sr, lg = cvv->sg, lb = cvv->sb;
                    lit(g, &v, cvv->x, cvv->y, cvv->z, cvv->nx, cvv->ny, cvv->nz, &lr, &lg, &lb);
                    vs[i] = (r3d_vert){ cvv->x, cvv->y, cvv->z, cvv->u, cvv->v, lr, lg, lb };
                }
                r3d_draw(r, &v.vp, vs, m->nv, m->idx, m->ni, tex[cave_tex[t]], 0);
            }
        }

    /* the shades (solid) */
    for (int i = 0; i < cv->nshades; i++)
        if (g->shades[i].alive) draw_shade(r, g, &v, &g->shades[i]);

    /* glowing things, added on top */
    for (int i = 0; i < cv->ncrystals; i++)
        if (!cv->crystals[i].taken) draw_crystal(r, &v, &cv->crystals[i], g->t);
    float ex = (cv->exit_x + 0.5f) * CELL, ez = (cv->exit_z + 0.5f) * CELL;
    float ey = cv->floor[cv->exit_z][cv->exit_x] + 1.3f;
    if (g->portal_open) {
        billboard(r, &v, ex, ey, ez, 1.1f, g->t * 1.7f, 1.2f, 0.5f, 1.4f, tex[ART_RING]);
        billboard(r, &v, ex, ey, ez, 0.8f, -g->t * 2.3f, 0.8f, 0.6f, 1.2f, tex[ART_RING]);
        billboard(r, &v, ex, ey, ez, 1.8f, 0, 0.5f, 0.2f, 0.6f, tex[ART_GLOW]);
    } else {
        billboard(r, &v, ex, ey, ez, 0.9f, g->t * 0.4f, 0.25f, 0.12f, 0.3f, tex[ART_RING]);
    }
    for (int i = 0; i < MAX_BOLTS; i++) {
        const bolt *b = &g->bolts[i];
        if (!b->alive) continue;
        billboard(r, &v, b->x, b->y, b->z, 0.35f, 0, 1.3f, 1.2f, 0.8f, tex[ART_GLOW]);
        billboard(r, &v, b->x - b->dx * 0.3f, b->y - b->dy * 0.3f, b->z - b->dz * 0.3f, 0.22f, 0, 0.7f, 0.6f, 0.3f,
                  tex[ART_GLOW]);
    }
    for (int i = 0; i < g->nparts; i++) {
        const part *p = &g->parts[i];
        float k = 1 - p->life / p->max;
        billboard(r, &v, p->x, p->y, p->z, p->size * (0.5f + k), 0, p->r * k, p->g * k, p->b * k, tex[ART_GLOW]);
    }
}

/* ---- the window ---- */

static void scale_up(surface *dst, const r3d *r, int s)
{
    for (int y = 0; y < dst->h; y++) {
        const uint32_t *src = r->px + (size_t)(y / s < r->h ? y / s : r->h - 1) * r->stride;
        uint32_t *d = dst->px + (size_t)y * dst->stride;
        if (s == 1) {
            memcpy(d, src, (size_t)(dst->w < r->w ? dst->w : r->w) * 4);
            continue;
        }
        if (y % s && y > 0) {
            memcpy(d, d - dst->stride, (size_t)dst->w * 4);
            continue;
        }
        for (int x = 0; x < dst->w; x++) {
            int sx = x / s;
            d[x] = src[sx < r->w ? sx : r->w - 1];
        }
    }
}

static void shadow_text(surface *s, int x, int y, const char *t, uint32_t c)
{
    rect all = surface_rect(s);
    draw_text(s, x + 1, y + 1, t, 0x000000, all);
    draw_text(s, x, y, t, c, all);
}

static void hud(game *g, surface *s, float fps, float ms)
{
    rect all = surface_rect(s);
    char t[160];
    /* health */
    fill_blend(s, mkrect(12, 12, 204, 18), 0x90000000);
    int hw = (int)(g->hp * 2);
    fill(s, mkrect(14, 14, hw, 14), g->hp > 35 ? 0xe0a040 : 0xd04030);
    snprintf(t, sizeof t, "등불 %d", (int)(g->hp + 0.5f));
    shadow_text(s, 20, 13, t, 0xffffff);
    snprintf(t, sizeof t, "%d층   수정 %d / %d   점수 %d", g->level, g->taken, g->cv.ncrystals, g->score);
    shadow_text(s, 12, 36, t, 0xcfe8ff);
    snprintf(t, sizeof t, "초당 %.0f장 (%.1f ms)", fps, ms);
    shadow_text(s, s->w - text_width(t) - 12, 12, t, 0x9aa5b1);
    /* aim */
    fill(s, mkrect(s->w / 2 - 1, s->h / 2 - 1, 3, 3), 0xffffff);
    /* hurt: a red edge */
    if (g->hurt > 0) {
        int a = (int)(g->hurt / 0.3f * 120);
        uint32_t c = (uint32_t)a << 24 | 0xa00000;
        fill_blend(s, mkrect(0, 0, s->w, 10), c);
        fill_blend(s, mkrect(0, s->h - 10, s->w, 10), c);
        fill_blend(s, mkrect(0, 10, 10, s->h - 20), c);
        fill_blend(s, mkrect(s->w - 10, 10, 10, s->h - 20), c);
    }
    /* messages */
    if (g->msg_t > 0 && g->msg[0]) {
        int w = text_width(g->msg);
        fill_blend(s, mkrect((s->w - w) / 2 - 12, s->h - 92, w + 24, 26), 0x90000000);
        shadow_text(s, (s->w - w) / 2, s->h - 87, g->msg, 0xfff0c0);
    }
    if (g->show_help) {
        static const char *const lines[] = {
            "W A S D / 화살표 걷기    ← → Q E 돌기    마우스로 끌어 둘러보기",
            "Space, F, 오른쪽 단추: 빛 쏘기    Shift 달리기",
            "M 지도    P 멈춤    F1 도움말    Esc 끝내기",
        };
        int y = s->h - 60;
        for (int i = 0; i < 3; i++) {
            int w = text_width(lines[i]);
            fill_blend(s, mkrect((s->w - w) / 2 - 8, y + i * 18 - 1, w + 16, 18), 0x70000000);
            shadow_text(s, (s->w - w) / 2, y + i * 18, lines[i], 0xd0d8e0);
        }
    }
    if (g->paused) {
        const char *p = "멈춤 (P를 누르면 이어집니다)";
        draw_text_scaled(s, (s->w - text_width(p) * 2) / 2, s->h / 2 - 40, p, 0xffffff, 2, all);
    }
    /* the map: cells the lantern has shown */
    if (g->show_map) {
        int cs = 4, mw = CAVE_N * cs, x0 = s->w - mw - 12, y0 = 34;
        fill_blend(s, mkrect(x0 - 4, y0 - 4, mw + 8, mw + 8), 0xa0000000);
        const cave *cv = &g->cv;
        for (int z = 0; z < CAVE_N; z++)
            for (int x = 0; x < CAVE_N; x++)
                if (cv->seen[z][x] && cv->open[z][x]) {
                    int k = 70 + (int)(cv->floor[z][x] * 40);
                    fill(s, mkrect(x0 + x * cs, y0 + z * cs, cs, cs), (uint32_t)(k << 16 | k << 8 | (k + 20)));
                }
        for (int i = 0; i < cv->ncrystals; i++)
            if (!cv->crystals[i].taken && cv->seen[(int)(cv->crystals[i].z / CELL)][(int)(cv->crystals[i].x / CELL)])
                fill(s, mkrect(x0 + (int)(cv->crystals[i].x / CELL * cs) - 1, y0 + (int)(cv->crystals[i].z / CELL * cs) - 1, 3, 3),
                     0x60d0ff);
        if (cv->seen[cv->exit_z][cv->exit_x])
            fill(s, mkrect(x0 + cv->exit_x * cs, y0 + cv->exit_z * cs, cs, cs), g->portal_open ? 0xe070ff : 0x704080);
        int px = x0 + (int)(g->x / CELL * cs), pz = y0 + (int)(g->z / CELL * cs);
        line(s, px, pz, px + (int)(sinf(g->yaw) * 8), pz - (int)(cosf(g->yaw) * 8), 0xffd080, 1);
        fill(s, mkrect(px - 1, pz - 1, 3, 3), 0xffffff);
    }
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* the scripted walk of --bench and --demo: follow the path to the exit */
typedef struct {
    float along;                /* distance walked along the path, in cells */
} script;

static void script_input(game *g, script *sc, input *in)
{
    memset(in, 0, sizeof *in);
    const cave *cv = &g->cv;
    if (cv->npath < 2) return;
    sc->along += 3.2f * TICK / CELL;
    float pos = sc->along;
    /* back and forth along the path */
    float span = (float)(cv->npath - 1);
    float k = fmodf(pos, 2 * span);
    if (k > span) k = 2 * span - k;
    int i = (int)k;
    if (i >= cv->npath - 1) i = cv->npath - 2;
    float f = k - i;
    /* a smooth point: average neighbouring cells */
    float px = 0, pz = 0, ahead_x = 0, ahead_z = 0;
    for (int d = -1; d <= 1; d++) {
        int a = i + d < 0 ? 0 : i + d > cv->npath - 1 ? cv->npath - 1 : i + d;
        int b = a + 1 > cv->npath - 1 ? cv->npath - 1 : a + 1;
        px += cv->path[a][0] + (cv->path[b][0] - cv->path[a][0]) * f;
        pz += cv->path[a][1] + (cv->path[b][1] - cv->path[a][1]) * f;
        int a2 = i + d + 3 < 0 ? 0 : i + d + 3 > cv->npath - 1 ? cv->npath - 1 : i + d + 3;
        ahead_x += cv->path[a2][0];
        ahead_z += cv->path[a2][1];
    }
    px = (px / 3 + 0.5f) * CELL;
    pz = (pz / 3 + 0.5f) * CELL;
    ahead_x = (ahead_x / 3 + 0.5f) * CELL;
    ahead_z = (ahead_z / 3 + 0.5f) * CELL;
    if (fmodf(pos, 2 * span) > span) {
        /* walking back: look the other way */
        int j = i - 2 < 0 ? 0 : i - 2;
        ahead_x = (cv->path[j][0] + 0.5f) * CELL;
        ahead_z = (cv->path[j][1] + 0.5f) * CELL;
    }
    if (cave_free_at(cv, px, pz, g->y, PLAYER_R * 0.5f)) {
        g->x = px;
        g->z = pz;
    }
    float want = atan2f(ahead_x - g->x, -(ahead_z - g->z));
    float dyaw = want - g->yaw;
    while (dyaw > 3.14159265f) dyaw -= 6.2831853f;
    while (dyaw < -3.14159265f) dyaw += 6.2831853f;
    g->yaw += dyaw * 0.08f;
    g->pitch = 0.08f * sinf(g->t * 0.7f);
    /* shoot now and then, to light things up */
    in->shoot = fmodf(g->t, 2.0f) < TICK;
}

static int save_ppm(const char *path, const r3d *r)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", r->w, r->h);
    for (int y = 0; y < r->h; y++)
        for (int x = 0; x < r->w; x++) {
            uint32_t p = r->px[(size_t)y * r->stride + x];
            unsigned char c[3] = { (unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p };
            fwrite(c, 1, 3, f);
        }
    return fclose(f);
}

/* --pose: stand a few steps from a crystal, looking at it, with one shade
 * just beyond it: a picture for the docs.  Returns 0 when no crystal has
 * a good spot. */
static int pose(game *g)
{
    const cave *cv = &g->cv;
    float best = 1e9f, bx = 0, bz = 0, cx = 0, cz = 0;
    for (int i = 0; i < cv->ncrystals; i++) {
        const crystal *c = &cv->crystals[i];
        for (int z = 0; z < CAVE_N; z++)
            for (int x = 0; x < CAVE_N; x++) {
                if (!cv->open[z][x]) continue;
                float px = (x + 0.5f) * CELL, pz = (z + 0.5f) * CELL;
                float d = hypotf(px - c->x, pz - c->z);
                if (d < 3.5f || d > 7.0f) continue;
                if (!cave_sees(cv, px, pz, c->x, c->z)) continue;
                /* room beyond the crystal for the shade */
                float ux = (c->x - px) / d, uz = (c->z - pz) / d;
                float sx = c->x + ux * 2.5f, sz = c->z + uz * 2.5f;
                if (!cave_free_at(cv, sx, sz, cave_floor_at(cv, sx, sz), 0.5f)) continue;
                if (!cave_sees(cv, px, pz, sx, sz)) continue;
                float score = fabsf(d - 5.0f) + fabsf(cave_floor_at(cv, px, pz) - c->y) * 0.5f;
                if (score < best) {
                    best = score;
                    bx = px;
                    bz = pz;
                    cx = c->x;
                    cz = c->z;
                }
            }
    }
    if (best > 1e8f) return 0;
    g->x = bx;
    g->z = bz;
    g->y = cave_floor_at(cv, bx, bz);
    g->yaw = atan2f(cx - bx, -(cz - bz)) + 0.18f;
    g->pitch = -0.12f;
    float d = hypotf(cx - bx, cz - bz);
    for (int i = 0; i < MAX_SHADES; i++)
        if (g->shades[i].alive) {
            shade *sh = &g->shades[i];
            float ux = (cx - bx) / d, uz = (cz - bz) / d;
            sh->x = cx + ux * 2.5f;
            sh->z = cz + uz * 2.5f;
            /* a step to the right, where the crystal doesn't hide it */
            float rx = sh->x - uz * 1.4f, rz = sh->z + ux * 1.4f;
            if (cave_free_at(cv, rx, rz, cave_floor_at(cv, rx, rz), 0.5f) && cave_sees(cv, bx, bz, rx, rz)) {
                sh->x = rx;
                sh->z = rz;
            }
            sh->y = cave_floor_at(cv, sh->x, sh->z);
            for (int j = i + 1; j < MAX_SHADES; j++) g->shades[j].alive = 0;
            break;
        }
    g->bolts[0] = (bolt){ bx + 0.6f, g->y + EYE - 0.3f, bz, 0, 0, 0, 1.0f, 1 };
    float a = g->yaw - 0.35f;
    g->bolts[0].x = bx + sinf(a) * 2.0f;
    g->bolts[0].z = bz - cosf(a) * 2.0f;
    return 1;
}

static void make_art(void)
{
    for (int i = 0; i < NART; i++)
        if (!(tex[i] = art_make(i))) {
            fprintf(stderr, "dcave: 메모리가 모자랍니다\n");
            exit(1);
        }
}

static int bench(uint32_t seed, int frames, int w, int h, const char *shot, int posed)
{
    static game g;
    memset(&g, 0, sizeof g);
    g.seed = seed;
    g.rng = seed * 2654435761u + 1;
    g.bench = 1;
    make_art();
    start_level(&g, 1, 0);
    uint32_t *px = malloc((size_t)w * h * 4);
    r3d r;
    if (!px || r3d_init(&r, px, w, h, w) < 0) return 1;
    script sc = { 0 };
    double total = 0, worst = 0;
    uint64_t tris = 0, drawn = 0, pixels = 0;
    for (int f = 0; f < frames; f++) {
        input in;
        script_input(&g, &sc, &in);
        if (posed && f == frames - 1) {
            memset(&in, 0, sizeof in);
            if (!pose(&g)) fprintf(stderr, "dcave: 이 동굴에는 --pose로 찍을 자리가 없습니다\n");
        }
        step(&g, &in);
        double t0 = now_ms();
        render(&g, &r);
        double ms = now_ms() - t0;
        total += ms;
        if (ms > worst) worst = ms;
        tris += r.tris_in;
        drawn += r.tris_drawn;
        pixels += r.pixels;
    }
    uint32_t hsh = 2166136261u;
    for (int i = 0; i < w * h; i++) hsh = (hsh ^ px[i]) * 16777619u;
    printf("dcave 시험: %dx%d, %d장, 한 장에 평균 %.2f ms (가장 오래 %.2f ms), 초당 %.1f장\n", w, h, frames,
           total / frames, worst, 1000 * frames / total);
    printf("한 장에 삼각형 평균 %llu개 중 %llu개를 그림, 점 %llu개\n", (unsigned long long)(tris / frames),
           (unsigned long long)(drawn / frames), (unsigned long long)(pixels / frames));
    int open = 0;
    for (int z = 0; z < CAVE_N; z++)
        for (int x = 0; x < CAVE_N; x++) open += g.cv.open[z][x];
    printf("동굴 %u: 열린 칸 %d개, 수정 %d개, 그림자 %d마리, 출구까지 %d칸\n", seed, open, g.cv.ncrystals,
           g.cv.nshades, g.cv.npath);
    printf("그림 해시: %08x\n", hsh);
    if (shot) {
        if (save_ppm(shot, &r) < 0) {
            fprintf(stderr, "dcave: %s: %s\n", shot, strerror(errno));
            return 1;
        }
        printf("마지막 그림: %s\n", shot);
    }
    r3d_free(&r);
    free(px);
    return 0;
}

typedef struct {
    int dragging, lastx, lasty, shoot;
} mouse_state;

/* one event from the window system; nonzero means quit */
static int handle(game *g, mouse_state *ms, const dw_event *ev)
{
    switch (ev->type) {
    case DW_EV_CLOSE:
        return 1;
    case DW_EV_KEY: {
        unsigned code = ev->u.key.code & 255;
        g->held[code] = (unsigned char)ev->u.key.down;
        if (!ev->u.key.down) break;
        if (code == KEY_ESC) return 1;
        if (code == KEY_M) g->show_map = !g->show_map;
        if (code == KEY_F1) g->show_help = g->show_help ? 0 : 2;
        if (code == KEY_P) g->paused = !g->paused;
        if ((code == KEY_ENTER || code == KEY_KPENTER) && g->state == DEAD) {
            g->score /= 2;
            start_level(g, g->level, 0);
        }
        break;
    }
    case DW_EV_FOCUS:
        if (!ev->u.focus.focused) {
            memset(g->held, 0, sizeof g->held);
            ms->dragging = ms->shoot = 0;
        }
        break;
    case DW_EV_MOUSE: {
        const struct dw_ev_mouse *m = &ev->u.mouse;
        if (m->kind == DW_MOUSE_DOWN && m->button == DW_BUTTON_LEFT) {
            ms->dragging = 1;
            ms->lastx = m->x;
            ms->lasty = m->y;
        } else if (m->kind == DW_MOUSE_DOWN && m->button == DW_BUTTON_RIGHT) {
            ms->shoot = 1;
        } else if (m->kind == DW_MOUSE_UP && m->button == DW_BUTTON_RIGHT) {
            ms->shoot = 0;
        } else if (m->kind == DW_MOUSE_UP || m->kind == DW_MOUSE_LEAVE) {
            ms->dragging = 0;
            if (m->kind == DW_MOUSE_LEAVE) ms->shoot = 0;
        } else if (m->kind == DW_MOUSE_MOVE && ms->dragging && !g->paused) {
            g->yaw += (m->x - ms->lastx) * 0.006f;
            g->pitch -= (m->y - ms->lasty) * 0.006f;
            if (g->pitch > 1.2f) g->pitch = 1.2f;
            if (g->pitch < -1.2f) g->pitch = -1.2f;
            ms->lastx = m->x;
            ms->lasty = m->y;
        }
        break;
    }
    }
    return 0;
}

static void usage(FILE *f)
{
    fprintf(f, "사용법: dcave [--seed 수] [--scale 1|2|3] [--size 가로x세로]\n"
               "       dcave --bench 장수 [--seed 수] [--size 가로x세로] [--shot 파일.ppm [--pose]]\n"
               "       dcave --demo 초 [--seed 수]\n"
               "\n"
               "빛 동굴: 등불을 들고 동굴을 걸으며 빛나는 수정을 모두 모으면 보라빛 문이 열려\n"
               "더 깊은 층으로 내려갑니다. 어둠 속 그림자는 빛을 쏘아(Space) 쫓아냅니다.\n"
               "모든 그림은 CPU가 그립니다 (Ditto의 소프트웨어 3D 엔진 r3d).\n"
               "\n"
               "  --seed 수     동굴을 만드는 씨앗 (같은 씨앗이면 같은 동굴)\n"
               "  --scale N     3D 그림을 창의 1/N 크기로 그려 늘림 (기본 2; 1은 선명하지만 느림)\n"
               "  --size WxH    창 크기 (기본 640x480)\n"
               "  --bench N     창 없이 출구까지 걷는 장면 N장을 그리고 속도를 알림\n"
               "  --shot 파일   --bench의 마지막 그림을 PPM 파일로 저장\n"
               "  --pose        마지막 그림을 수정과 그림자가 보이는 자리에서 찍음\n"
               "  --demo 초     창에서 저절로 걸으며 보여 주고, 끝나면 속도를 알림\n"
               "\n"
               "조작: W A S D/화살표 걷기, ← → Q E 돌기, 마우스 끌기 둘러보기, Space/F 빛 쏘기,\n"
               "      Shift 달리기, M 지도, P 멈춤, F1 도움말, Esc 끝내기\n");
}

int main(int argc, char **argv)
{
    uint32_t seed = 1;
    int bench_frames = 0, scale = 2, W = 640, H = 480, size_given = 0, posed = 0;
    float demo = 0;
    const char *shot = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "--seed") && val) {
            seed = (uint32_t)strtoul(val, NULL, 0);
            i++;
        } else if (!strcmp(a, "--bench") && val) {
            bench_frames = atoi(val);
            i++;
        } else if (!strcmp(a, "--demo") && val) {
            demo = (float)atof(val);
            i++;
        } else if (!strcmp(a, "--shot") && val) {
            shot = val;
            i++;
        } else if (!strcmp(a, "--pose")) {
            posed = 1;
        } else if (!strcmp(a, "--scale") && val) {
            scale = atoi(val);
            i++;
        } else if (!strcmp(a, "--size") && val && sscanf(val, "%dx%d", &W, &H) == 2) {
            size_given = 1;
            i++;
        } else {
            fprintf(stderr, "dcave: 알 수 없는 인자: %s\n\n", a);
            usage(stderr);
            return 2;
        }
    }
    if (scale < 1 || scale > 4 || W < 160 || H < 120 || W > 4096 || H > 4096) {
        fprintf(stderr, "dcave: 크기나 배율이 맞지 않습니다\n");
        return 2;
    }
    if (bench_frames > 0) return bench(seed, bench_frames, size_given ? W : 320, size_given ? H : 240, shot, posed);

    if (dw_connect() < 0) {
        fprintf(stderr, "dcave: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    font_load(FONT_PATH);
    dw_window *win = dw_create(W, H, "빛 동굴", DW_CENTER);
    if (!win) {
        perror("dcave");
        return 1;
    }
    make_art();
    static game g;
    g.seed = seed;
    g.rng = seed * 2654435761u + 1;
    g.show_help = 1;
    start_level(&g, 1, 0);

    r3d r;
    uint32_t *px = NULL;
    int rw = 0, rh = 0;
    mouse_state mouse = { 0 };
    double last = now_ms(), acc = 0, fps_t = last, start = last;
    int fps_frames = 0;
    float fps = 0, ms3d = 0;
    double ms_sum = 0, ms_all = 0;
    script sc = { 0 };
    long frames_total = 0;

    for (;;) {
        /* the picture size follows the window */
        if (win->pic.w / scale != rw || win->pic.h / scale != rh) {
            if (px) r3d_free(&r);
            free(px);
            rw = win->pic.w / scale;
            rh = win->pic.h / scale;
            if (rw < 16) rw = 16;
            if (rh < 16) rh = 16;
            px = malloc((size_t)rw * rh * 4);
            if (!px || r3d_init(&r, px, rw, rh, rw) < 0) {
                fprintf(stderr, "dcave: 메모리가 모자랍니다\n");
                return 1;
            }
        }

        dw_event ev;
        int got, quit = 0;
        while (!quit && (got = dw_poll(&ev)) > 0) quit = handle(&g, &mouse, &ev);
        if (quit) break;
        if (got < 0) break;

        double t = now_ms();
        double el = t - last;
        last = t;
        if (el > 250) el = 250;                /* after a long stall, don't run ahead */
        if (!g.paused) acc += el / 1000;
        while (acc >= TICK) {
            input in = { 0 };
            if (demo > 0) {
                script_input(&g, &sc, &in);
            } else {
                unsigned char *k = g.held;
                in.fwd = (float)((k[KEY_W] || k[KEY_UP]) - (k[KEY_S] || k[KEY_DOWN]));
                in.side = (float)(k[KEY_D] - k[KEY_A]);
                in.turn = (float)((k[KEY_RIGHT] || k[KEY_E]) - (k[KEY_LEFT] || k[KEY_Q]));
                in.run = k[KEY_LEFTSHIFT] || k[KEY_RIGHTSHIFT];
                in.shoot = k[KEY_SPACE] || k[KEY_F] || mouse.shoot;
            }
            step(&g, &in);
            acc -= TICK;
            if (g.t > 10 && g.show_help == 1 && demo <= 0) g.show_help = 0;
        }

        double r0 = now_ms();
        render(&g, &r);
        double r1 = now_ms();
        ms_sum += r1 - r0;
        ms_all += r1 - r0;
        scale_up(&win->pic, &r, scale);
        hud(&g, &win->pic, fps, ms3d);
        dw_damage(win, surface_rect(&win->pic));
        fps_frames++;
        frames_total++;
        if (r1 - fps_t >= 1000) {
            fps = (float)(fps_frames * 1000 / (r1 - fps_t));
            ms3d = (float)(ms_sum / fps_frames);
            fps_frames = 0;
            ms_sum = 0;
            fps_t = r1;
        }
        if (demo > 0 && r1 - start >= demo * 1000) {
            printf("dcave 데모: %.0f초 동안 %ld장, 초당 %.1f장 (3D %.1f ms)\n", (r1 - start) / 1000, frames_total,
                   frames_total * 1000 / (r1 - start), ms3d);
            break;
        }
        /* at most 60 pictures a second: wait, but wake for input */
        double spent = now_ms() - t;
        if (spent < 16 && dw_next(&ev, (int)(16 - spent)) > 0 && handle(&g, &mouse, &ev)) break;
    }
    dw_destroy(win);
    /* how it went, for tests (DCAVE_LOG=/dev/ttyS0) */
    const char *log = getenv("DCAVE_LOG");
    FILE *lf = log ? fopen(log, "a") : NULL;
    if (lf) {
        double secs = (now_ms() - start) / 1000;
        fprintf(lf, "dcave: %ld장, %.1f초, 초당 %.1f장, 3D %.1f ms, %d층, 점수 %d, 걸은 거리 %.1f\n", frames_total,
                secs, frames_total / secs, frames_total ? ms_all / frames_total : 0, g.level, g.score, g.walked);
        fclose(lf);
    }
    return 0;
}
