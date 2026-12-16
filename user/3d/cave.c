/*
 * cave.c: making the cave of "빛 동굴" from a seed (see cave.h).
 *
 * Making a level:
 *   1. Worms dig tunnels through solid rock from the middle, now and
 *      then opening a round hall; only what is reachable from the start
 *      is kept.
 *   2. Floors and ceilings get heights from smooth noise, evened out so
 *      that every step between neighbours can be walked.
 *   3. The exit goes where the walk from the start is longest; crystals
 *      are spread out over the cave; shades wait far from the start.
 *   4. Triangles: each open cell gets a floor and a ceiling of 2x2
 *      quads, and a wall wherever it meets rock or a step.  Every vertex
 *      sits on a corner of a half-cell grid, pushed sideways by noise
 *      that depends only on the corner and the height, so neighbouring
 *      pieces always meet and the rock looks hewn rather than built.
 *
 * SPDX-License-Identifier: MIT
 */
#include "cave.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

uint32_t cave_rand(uint32_t *s)
{
    /* xorshift32; never zero */
    uint32_t x = *s ? *s : 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

float cave_randf(uint32_t *s) { return (float)(cave_rand(s) >> 8) / 16777216.0f; }

static uint32_t hash3(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t h = a * 0x8da6b343u ^ b * 0xd8163841u ^ c * 0xcb1ab31fu;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return h;
}

static float hashf(uint32_t a, uint32_t b, uint32_t c) { return (float)(hash3(a, b, c) >> 8) / 16777216.0f; }

/* smooth value noise over the plane, 0..1 */
static float noise2(uint32_t seed, float x, float z)
{
    int ix = (int)floorf(x), iz = (int)floorf(z);
    float fx = x - ix, fz = z - iz;
    fx = fx * fx * (3 - 2 * fx);
    fz = fz * fz * (3 - 2 * fz);
    float a = hashf(seed, (uint32_t)ix, (uint32_t)iz), b = hashf(seed, (uint32_t)ix + 1, (uint32_t)iz);
    float c = hashf(seed, (uint32_t)ix, (uint32_t)iz + 1), d = hashf(seed, (uint32_t)ix + 1, (uint32_t)iz + 1);
    return (a + (b - a) * fx) * (1 - fz) + (c + (d - c) * fx) * fz;
}

/* ---- the grid ---- */

static void dig(cave *c, int x, int z)
{
    if (x >= 1 && z >= 1 && x < CAVE_N - 1 && z < CAVE_N - 1) c->open[z][x] = 1;
}

static void dig_round(cave *c, int cx, int cz, float r)
{
    int ir = (int)r + 1;
    for (int z = cz - ir; z <= cz + ir; z++)
        for (int x = cx - ir; x <= cx + ir; x++)
            if ((x - cx) * (x - cx) + (z - cz) * (z - cz) <= r * r) dig(c, x, z);
}

static int count_open(const cave *c)
{
    int n = 0;
    for (int z = 0; z < CAVE_N; z++)
        for (int x = 0; x < CAVE_N; x++) n += c->open[z][x];
    return n;
}

static const int dirs[4][2] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };

/* distances along open cells from (sx, sz); -1 where unreachable */
static void walk_dist(const cave *c, int sx, int sz, int dist[CAVE_N][CAVE_N], int parent[CAVE_N][CAVE_N])
{
    static int queue[CAVE_N * CAVE_N];
    for (int z = 0; z < CAVE_N; z++)
        for (int x = 0; x < CAVE_N; x++) dist[z][x] = -1;
    int head = 0, tail = 0;
    dist[sz][sx] = 0;
    if (parent) parent[sz][sx] = -1;
    queue[tail++] = sz * CAVE_N + sx;
    while (head < tail) {
        int q = queue[head++], x = q % CAVE_N, z = q / CAVE_N;
        for (int d = 0; d < 4; d++) {
            int nx = x + dirs[d][0], nz = z + dirs[d][1];
            if (nx < 0 || nz < 0 || nx >= CAVE_N || nz >= CAVE_N) continue;
            if (!c->open[nz][nx] || dist[nz][nx] >= 0) continue;
            /* only where a body can walk: a step up or down of STEP_UP at most */
            if (fabsf(c->floor[nz][nx] - c->floor[z][x]) > STEP_UP) continue;
            dist[nz][nx] = dist[z][x] + 1;
            if (parent) parent[nz][nx] = q;
            queue[tail++] = nz * CAVE_N + nx;
        }
    }
}

static void make_grid(cave *c, uint32_t *rs)
{
    memset(c->open, 0, sizeof c->open);
    int target = CAVE_N * CAVE_N * 38 / 100;
    int cx = CAVE_N / 2, cz = CAVE_N / 2;
    dig_round(c, cx, cz, 2.2f);
    for (int worm = 0; worm < 64 && count_open(c) < target; worm++) {
        /* each worm starts somewhere already dug */
        int x, z;
        do {
            x = 1 + (int)(cave_rand(rs) % (CAVE_N - 2));
            z = 1 + (int)(cave_rand(rs) % (CAVE_N - 2));
        } while (!c->open[z][x]);
        float a = cave_randf(rs) * 6.2831853f;
        float fx = x + 0.5f, fz = z + 0.5f;
        int len = 25 + (int)(cave_rand(rs) % 40);
        for (int i = 0; i < len; i++) {
            a += (cave_randf(rs) - 0.5f) * 1.1f;
            fx += cosf(a) * 0.8f;
            fz += sinf(a) * 0.8f;
            /* turn back at the border */
            if (fx < 3 || fx > CAVE_N - 3 || fz < 3 || fz > CAVE_N - 3) {
                a += 3.14159f;
                fx = fx < 3 ? 3 : fx > CAVE_N - 3 ? CAVE_N - 3 : fx;
                fz = fz < 3 ? 3 : fz > CAVE_N - 3 ? CAVE_N - 3 : fz;
            }
            dig(c, (int)fx, (int)fz);
            if (cave_randf(rs) < 0.35f) dig(c, (int)(fx + 0.5f), (int)fz);
            if (cave_randf(rs) < 0.35f) dig(c, (int)fx, (int)(fz + 0.5f));
            if (cave_randf(rs) < 0.025f) dig_round(c, (int)fx, (int)fz, 1.6f + cave_randf(rs) * 1.6f);
        }
    }
    /* a single rock cell surrounded by open ones looks like a pillar:
     * keep some, open the rest so tunnels aren't too ragged */
    for (int z = 1; z < CAVE_N - 1; z++)
        for (int x = 1; x < CAVE_N - 1; x++)
            if (!c->open[z][x] && c->open[z][x - 1] + c->open[z][x + 1] + c->open[z - 1][x] + c->open[z + 1][x] >= 4 &&
                cave_randf(rs) < 0.6f)
                c->open[z][x] = 1;
}

static void make_heights(cave *c, uint32_t seed)
{
    for (int z = 0; z < CAVE_N; z++)
        for (int x = 0; x < CAVE_N; x++) {
            float n = noise2(seed, x * 0.18f, z * 0.18f) * 0.7f + noise2(seed + 1, x * 0.45f, z * 0.45f) * 0.3f;
            c->floor[z][x] = floorf(n * 2.4f * 4) / 4;         /* steps of a quarter unit */
            float hn = noise2(seed + 2, x * 0.22f, z * 0.22f);
            c->ceil[z][x] = c->floor[z][x] + 2.6f + hn * 2.6f;
        }
    /* even out the steps: neighbours differ by at most half a unit */
    for (int pass = 0; pass < 8; pass++)
        for (int z = 1; z < CAVE_N - 1; z++)
            for (int x = 1; x < CAVE_N - 1; x++) {
                if (!c->open[z][x]) continue;
                for (int d = 0; d < 4; d++) {
                    int nx = x + dirs[d][0], nz = z + dirs[d][1];
                    if (!c->open[nz][nx]) continue;
                    if (c->floor[z][x] > c->floor[nz][nx] + 0.5f) c->floor[z][x] = c->floor[nz][nx] + 0.5f;
                }
            }
    /* room to stand under the ceiling, also at a neighbour's floor */
    for (int z = 1; z < CAVE_N - 1; z++)
        for (int x = 1; x < CAVE_N - 1; x++) {
            if (!c->open[z][x]) continue;
            float need = c->floor[z][x];
            for (int d = 0; d < 4; d++) {
                int nx = x + dirs[d][0], nz = z + dirs[d][1];
                if (c->open[nz][nx] && c->floor[nz][nx] > need) need = c->floor[nz][nx];
            }
            if (c->ceil[z][x] < need + 2.4f) c->ceil[z][x] = need + 2.4f;
        }
}

/* ---- triangles ---- */

static int mesh_reserve(cave_mesh *m, int nv, int ni)
{
    if (m->nv + nv > m->cap_v) {
        int cap = (m->cap_v + nv) * 2;
        void *p = realloc(m->v, (size_t)cap * sizeof *m->v);
        if (!p) return -1;
        m->v = p;
        m->cap_v = cap;
    }
    if (m->ni + ni > m->cap_i) {
        int cap = (m->cap_i + ni) * 2;
        void *p = realloc(m->idx, (size_t)cap * sizeof *m->idx);
        if (!p) return -1;
        m->idx = p;
        m->cap_i = cap;
    }
    return 0;
}

/* a point of the half-cell grid (hx, hz in half cells) at height y,
 * pushed by noise; heights between whole units are on the straight line
 * between the whole units' points, so pieces of wall that start at
 * different heights still meet */
static v3 corner(uint32_t seed, int hx, int hz, float y)
{
    int k = (int)floorf(y);
    float t = y - k;
    float dx0 = hashf(seed, (uint32_t)hx * 3 + 0, (uint32_t)(hz * 64 + k)) - 0.5f;
    float dz0 = hashf(seed, (uint32_t)hx * 3 + 1, (uint32_t)(hz * 64 + k)) - 0.5f;
    float dx1 = hashf(seed, (uint32_t)hx * 3 + 0, (uint32_t)(hz * 64 + k + 1)) - 0.5f;
    float dz1 = hashf(seed, (uint32_t)hx * 3 + 1, (uint32_t)(hz * 64 + k + 1)) - 0.5f;
    float amp = 0.44f;                                /* at most 0.22 either way */
    /* the outer border stays put */
    if (hx <= 2 || hz <= 2 || hx >= 2 * CAVE_N - 2 || hz >= 2 * CAVE_N - 2) amp = 0;
    return v3_make(hx * (CELL / 2) + (dx0 + (dx1 - dx0) * t) * amp, y,
                   hz * (CELL / 2) + (dz0 + (dz1 - dz0) * t) * amp);
}

/* one quad a b c d (in order around it), facing toward `toward` */
static int add_quad(cave_mesh *m, v3 a, v3 b, v3 cc, v3 d, v3 toward, int floorlike)
{
    if (mesh_reserve(m, 4, 6) < 0) return -1;
    v3 n = v3_cross(v3_sub(cc, a), v3_sub(d, b));
    if (v3_dot(n, toward) < 0) {
        v3 t = b;
        b = d;
        d = t;
        n = v3_scale(n, -1);
    }
    n = v3_norm(n);
    v3 p[4] = { a, b, cc, d };
    int base = m->nv;
    for (int i = 0; i < 4; i++) {
        cave_vert *v = &m->v[m->nv++];
        v->x = p[i].x;
        v->y = p[i].y;
        v->z = p[i].z;
        v->nx = n.x;
        v->ny = n.y;
        v->nz = n.z;
        /* texture: a repeat every three units */
        if (floorlike) {
            v->u = p[i].x / 3;
            v->v = p[i].z / 3;
        } else {
            v->u = (p[i].x + p[i].z) / 3;
            v->v = -p[i].y / 3;
        }
        v->sr = v->sg = v->sb = 0;
    }
    /* split along the shorter diagonal */
    float d02 = v3_len(v3_sub(p[2], p[0])), d13 = v3_len(v3_sub(p[3], p[1]));
    static const uint16_t q02[6] = { 0, 1, 2, 0, 2, 3 }, q13[6] = { 0, 1, 3, 1, 2, 3 };
    const uint16_t *q = d02 <= d13 ? q02 : q13;
    for (int i = 0; i < 6; i++) m->idx[m->ni++] = (uint16_t)(base + q[i]);
    return 0;
}

/* one triangle, facing toward `toward` (each gets its own vertices, so
 * the rock is lit facet by facet) */
static int add_tri(cave_mesh *m, v3 a, v3 b, v3 cc, v3 toward)
{
    v3 n = v3_cross(v3_sub(b, a), v3_sub(cc, a));
    float len = v3_len(n);
    if (len < 1e-12f) return 0;
    if (mesh_reserve(m, 3, 3) < 0) return -1;
    if (v3_dot(n, toward) < 0) {
        v3 t = b;
        b = cc;
        cc = t;
        n = v3_scale(n, -1);
    }
    n = v3_scale(n, 1 / len);
    v3 p[3] = { a, b, cc };
    for (int i = 0; i < 3; i++) {
        cave_vert *v = &m->v[m->nv];
        v->x = p[i].x;
        v->y = p[i].y;
        v->z = p[i].z;
        v->nx = n.x;
        v->ny = n.y;
        v->nz = n.z;
        v->u = (p[i].x + p[i].z) / 2.5f;      /* a repeat every 2.5 units */
        v->v = -p[i].y / 2.5f;
        v->sr = v->sg = v->sb = 0;
        m->idx[m->ni++] = (uint16_t)m->nv++;
    }
    return 0;
}

/* The heights where something meets the vertical line through a corner
 * of the half-cell grid: the floors and ceilings of the cells around it.
 * A wall along that line has a vertex at each of them, so where two
 * pieces of wall or floor meet there is never a vertex on one side that
 * the other lacks (that would leave a hairline crack). */
static int column_heights(const cave *c, int hx, int hz, float *out)
{
    int n = 0;
    int xs[2], zs[2], nx = 0, nz = 0;
    if (hx & 1) xs[nx++] = hx / 2;
    else {
        xs[nx++] = hx / 2 - 1;
        xs[nx++] = hx / 2;
    }
    if (hz & 1) zs[nz++] = hz / 2;
    else {
        zs[nz++] = hz / 2 - 1;
        zs[nz++] = hz / 2;
    }
    for (int i = 0; i < nx; i++)
        for (int j = 0; j < nz; j++) {
            int x = xs[i], z = zs[j];
            if (x < 0 || z < 0 || x >= CAVE_N || z >= CAVE_N || !c->open[z][x]) continue;
            out[n++] = c->floor[z][x];
            out[n++] = c->ceil[z][x];
        }
    return n;
}

/* the heights on one column of a wall from lo to hi, sorted */
static int wall_rows(const cave *c, int hx, int hz, float lo, float hi, float *ys)
{
    float extra[8];
    int ne = column_heights(c, hx, hz, extra), n = 0;
    ys[n++] = lo;
    for (float y = floorf(lo) + 1; y < hi; y += 1)
        if (y > lo) ys[n++] = y;
    for (int i = 0; i < ne; i++)
        if (extra[i] > lo && extra[i] < hi) ys[n++] = extra[i];
    ys[n++] = hi;
    /* sort and drop repeats */
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && ys[j] < ys[j - 1]; j--) {
            float t = ys[j];
            ys[j] = ys[j - 1];
            ys[j - 1] = t;
        }
    int m = 0;
    for (int i = 0; i < n; i++)
        if (!m || ys[i] != ys[m - 1]) ys[m++] = ys[i];
    return m;
}

/* the wall of cell (x, z) on side d, from height lo to hi */
static int add_wall(cave *c, cave_mesh *m, int x, int z, int d, float lo, float hi)
{
    if (hi <= lo) return 0;
    /* the edge's three half-grid corners, from one end to the other */
    int hx[3], hz[3];
    for (int i = 0; i < 3; i++) {
        switch (d) {
        case 0: hx[i] = 2 * x + 2; hz[i] = 2 * z + i; break;          /* +x */
        case 1: hx[i] = 2 * x + i; hz[i] = 2 * z + 2; break;          /* +z */
        case 2: hx[i] = 2 * x; hz[i] = 2 * z + i; break;              /* -x */
        default: hx[i] = 2 * x + i; hz[i] = 2 * z; break;             /* -z */
        }
    }
    v3 toward = v3_make((float)-dirs[d][0], 0, (float)-dirs[d][1]);
    for (int i = 0; i < 2; i++) {
        /* zip the two columns' rows together with triangles */
        float ya[24], yb[24];
        int na = wall_rows(c, hx[i], hz[i], lo, hi, ya), nb = wall_rows(c, hx[i + 1], hz[i + 1], lo, hi, yb);
        int ia = 0, ib = 0;
        while (ia < na - 1 || ib < nb - 1) {
            v3 a = corner(c->seed, hx[i], hz[i], ya[ia]), b = corner(c->seed, hx[i + 1], hz[i + 1], yb[ib]);
            int up_a = ib == nb - 1 || (ia < na - 1 && ya[ia + 1] <= yb[ib + 1]);
            v3 next = up_a ? corner(c->seed, hx[i], hz[i], ya[++ia]) : corner(c->seed, hx[i + 1], hz[i + 1], yb[++ib]);
            if (add_tri(m, a, b, next, toward) < 0) return -1;
        }
    }
    return 0;
}

static int build_meshes(cave *c)
{
    for (int cz = 0; cz < NCHUNK; cz++)
        for (int cx = 0; cx < NCHUNK; cx++) {
            cave_chunk *ch = &c->chunks[cz][cx];
            ch->min[0] = ch->min[1] = ch->min[2] = 1e30f;
            ch->max[0] = ch->max[1] = ch->max[2] = -1e30f;
            for (int z = cz * CHUNK; z < (cz + 1) * CHUNK; z++)
                for (int x = cx * CHUNK; x < (cx + 1) * CHUNK; x++) {
                    if (!c->open[z][x]) continue;
                    float f = c->floor[z][x], ce = c->ceil[z][x];
                    for (int j = 0; j < 2; j++)
                        for (int i = 0; i < 2; i++) {
                            int hx = 2 * x + i, hz = 2 * z + j;
                            if (add_quad(&ch->mesh[TEX_FLOOR], corner(c->seed, hx, hz, f), corner(c->seed, hx + 1, hz, f),
                                         corner(c->seed, hx + 1, hz + 1, f), corner(c->seed, hx, hz + 1, f),
                                         v3_make(0, 1, 0), 1) < 0 ||
                                add_quad(&ch->mesh[TEX_CEIL], corner(c->seed, hx, hz, ce), corner(c->seed, hx + 1, hz, ce),
                                         corner(c->seed, hx + 1, hz + 1, ce), corner(c->seed, hx, hz + 1, ce),
                                         v3_make(0, -1, 0), 1) < 0)
                                return -1;
                        }
                    for (int d = 0; d < 4; d++) {
                        int nx = x + dirs[d][0], nz = z + dirs[d][1];
                        int err;
                        if (!c->open[nz][nx]) {
                            err = add_wall(c, &ch->mesh[TEX_WALL], x, z, d, f, ce);
                        } else {
                            err = 0;
                            /* the neighbour's floor is higher: the step's face, seen from here */
                            if (c->floor[nz][nx] > f) err |= add_wall(c, &ch->mesh[TEX_WALL], x, z, d, f, c->floor[nz][nx]);
                            /* its ceiling is lower: the rock that hangs down */
                            if (c->ceil[nz][nx] < ce) err |= add_wall(c, &ch->mesh[TEX_WALL], x, z, d, c->ceil[nz][nx], ce);
                        }
                        if (err) return -1;
                    }
                    float x0 = x * CELL - 0.3f, x1 = (x + 1) * CELL + 0.3f, z0 = z * CELL - 0.3f, z1 = (z + 1) * CELL + 0.3f;
                    if (x0 < ch->min[0]) ch->min[0] = x0;
                    if (z0 < ch->min[2]) ch->min[2] = z0;
                    if (f < ch->min[1]) ch->min[1] = f;
                    if (x1 > ch->max[0]) ch->max[0] = x1;
                    if (z1 > ch->max[2]) ch->max[2] = z1;
                    if (ce > ch->max[1]) ch->max[1] = ce;
                }
        }
    return 0;
}

/* ---- things in the cave ---- */

static void place_things(cave *c, uint32_t *rs)
{
    static int dist[CAVE_N][CAVE_N], parent[CAVE_N][CAVE_N];
    walk_dist(c, c->start_x, c->start_z, dist, parent);
    /* forget what can't be reached on foot */
    for (int z = 0; z < CAVE_N; z++)
        for (int x = 0; x < CAVE_N; x++)
            if (dist[z][x] < 0) c->open[z][x] = 0;
    /* the exit: the longest walk */
    int best = -1;
    for (int z = 0; z < CAVE_N; z++)
        for (int x = 0; x < CAVE_N; x++)
            if (dist[z][x] > best) {
                best = dist[z][x];
                c->exit_x = x;
                c->exit_z = z;
            }
    /* the path there, for the benchmark's camera */
    int q = c->exit_z * CAVE_N + c->exit_x, n = 0;
    while (q >= 0 && n < CAVE_N * CAVE_N) {
        c->path[n][0] = q % CAVE_N;
        c->path[n][1] = q / CAVE_N;
        n++;
        q = parent[q / CAVE_N][q % CAVE_N];
    }
    for (int i = 0; i < n / 2; i++) {
        int t0 = c->path[i][0], t1 = c->path[i][1];
        c->path[i][0] = c->path[n - 1 - i][0];
        c->path[i][1] = c->path[n - 1 - i][1];
        c->path[n - 1 - i][0] = t0;
        c->path[n - 1 - i][1] = t1;
    }
    c->npath = n;

    /* crystals: each as far as can be from the start, the exit and the others */
    int want = 5 + c->level;
    if (want > MAX_CRYSTALS) want = MAX_CRYSTALS;
    c->ncrystals = 0;
    for (int k = 0; k < want; k++) {
        float bestd = -1;
        int bx = -1, bz = -1;
        for (int tries = 0; tries < 300; tries++) {
            int x = (int)(cave_rand(rs) % CAVE_N), z = (int)(cave_rand(rs) % CAVE_N);
            if (!c->open[z][x] || dist[z][x] < 4) continue;
            float d = (float)((x - c->exit_x) * (x - c->exit_x) + (z - c->exit_z) * (z - c->exit_z));
            float ds = (float)((x - c->start_x) * (x - c->start_x) + (z - c->start_z) * (z - c->start_z));
            if (ds < d) d = ds;
            for (int i = 0; i < c->ncrystals; i++) {
                float dx = c->crystals[i].x / CELL - x - 0.5f, dz = c->crystals[i].z / CELL - z - 0.5f;
                if (dx * dx + dz * dz < d) d = dx * dx + dz * dz;
            }
            if (d > bestd) {
                bestd = d;
                bx = x;
                bz = z;
            }
        }
        if (bx < 0) break;
        crystal *cr = &c->crystals[c->ncrystals++];
        cr->x = (bx + 0.5f) * CELL;
        cr->z = (bz + 0.5f) * CELL;
        cr->y = c->floor[bz][bx] + 1.1f;
        cr->taken = 0;
    }

    /* shades: far enough from the start to give the player a moment */
    int shades = 2 + c->level * 2;
    if (shades > MAX_SHADES) shades = MAX_SHADES;
    c->nshades = 0;
    for (int tries = 0; tries < 2000 && c->nshades < shades; tries++) {
        int x = (int)(cave_rand(rs) % CAVE_N), z = (int)(cave_rand(rs) % CAVE_N);
        if (!c->open[z][x] || dist[z][x] < 10) continue;
        c->shade_cells[c->nshades][0] = x;
        c->shade_cells[c->nshades][1] = z;
        c->nshades++;
    }
}

int cave_build(cave *c, uint32_t seed, int level)
{
    cave_free(c);
    memset(c, 0, sizeof *c);
    c->seed = seed * 0x9e3779b9u + (uint32_t)level * 0x85ebca6bu + 1;
    c->level = level;
    uint32_t rs = c->seed;
    make_grid(c, &rs);
    make_heights(c, c->seed);
    c->start_x = CAVE_N / 2;
    c->start_z = CAVE_N / 2;
    place_things(c, &rs);
    if (build_meshes(c) < 0) {
        cave_free(c);
        return -1;
    }
    cave_relight(c, 0);
    return 0;
}

void cave_free(cave *c)
{
    for (int cz = 0; cz < NCHUNK; cz++)
        for (int cx = 0; cx < NCHUNK; cx++)
            for (int t = 0; t < NTEX_CAVE; t++) {
                cave_mesh *m = &c->chunks[cz][cx].mesh[t];
                free(m->v);
                free(m->idx);
                memset(m, 0, sizeof *m);
            }
}

/* ---- light ---- */

typedef struct {
    float x, y, z, r, g, b, reach;
} light;

void cave_relight(cave *c, int portal_open)
{
    light ls[MAX_CRYSTALS + 1];
    int n = 0;
    for (int i = 0; i < c->ncrystals; i++)
        if (!c->crystals[i].taken)
            ls[n++] = (light){ c->crystals[i].x, c->crystals[i].y, c->crystals[i].z, 0.35f, 0.9f, 1.3f, 9 };
    float ex = (c->exit_x + 0.5f) * CELL, ez = (c->exit_z + 0.5f) * CELL, ey = c->floor[c->exit_z][c->exit_x] + 1.2f;
    if (portal_open) ls[n++] = (light){ ex, ey, ez, 1.4f, 0.7f, 1.6f, 12 };
    else ls[n++] = (light){ ex, ey, ez, 0.35f, 0.2f, 0.45f, 6 };
    for (int cz = 0; cz < NCHUNK; cz++)
        for (int cx = 0; cx < NCHUNK; cx++)
            for (int t = 0; t < NTEX_CAVE; t++) {
                cave_mesh *m = &c->chunks[cz][cx].mesh[t];
                for (int i = 0; i < m->nv; i++) {
                    cave_vert *v = &m->v[i];
                    /* a little cold light everywhere, a little more from above */
                    float amb = 0.10f + 0.04f * v->ny;
                    float r = amb * 0.8f, g = amb * 0.9f, b = amb * 1.2f;
                    for (int k = 0; k < n; k++) {
                        float dx = ls[k].x - v->x, dy = ls[k].y - v->y, dz = ls[k].z - v->z;
                        float d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 > ls[k].reach * ls[k].reach) continue;
                        float d = sqrtf(d2) + 1e-6f;
                        float lam = (dx * v->nx + dy * v->ny + dz * v->nz) / d;
                        if (lam <= 0) continue;
                        float fall = 1 - d / ls[k].reach;
                        float k2 = lam * fall * fall * 1.6f;
                        r += ls[k].r * k2;
                        g += ls[k].g * k2;
                        b += ls[k].b * k2;
                    }
                    v->sr = r;
                    v->sg = g;
                    v->sb = b;
                }
            }
}

/* ---- walking ---- */

int cave_cell_of(float x, float z, int *cx, int *cz)
{
    int ix = (int)floorf(x / CELL), iz = (int)floorf(z / CELL);
    *cx = ix;
    *cz = iz;
    return ix >= 0 && iz >= 0 && ix < CAVE_N && iz < CAVE_N;
}

float cave_floor_at(const cave *c, float x, float z)
{
    int cx, cz;
    if (!cave_cell_of(x, z, &cx, &cz) || !c->open[cz][cx]) return 0;
    return c->floor[cz][cx];
}

int cave_free_at(const cave *c, float x, float z, float y, float r)
{
    int x0 = (int)floorf((x - r) / CELL), x1 = (int)floorf((x + r) / CELL);
    int z0 = (int)floorf((z - r) / CELL), z1 = (int)floorf((z + r) / CELL);
    for (int iz = z0; iz <= z1; iz++)
        for (int ix = x0; ix <= x1; ix++) {
            int blocked;
            if (ix < 0 || iz < 0 || ix >= CAVE_N || iz >= CAVE_N || !c->open[iz][ix]) blocked = 1;
            else blocked = c->floor[iz][ix] > y + STEP_UP || c->ceil[iz][ix] < y + EYE + 0.2f;
            if (!blocked) continue;
            /* does the circle reach into this cell? */
            float nx = x < ix * CELL ? ix * CELL : x > (ix + 1) * CELL ? (ix + 1) * CELL : x;
            float nz = z < iz * CELL ? iz * CELL : z > (iz + 1) * CELL ? (iz + 1) * CELL : z;
            if ((nx - x) * (nx - x) + (nz - z) * (nz - z) < r * r) return 0;
        }
    return 1;
}

void cave_move(const cave *c, float *x, float *z, float y, float dx, float dz, float r)
{
    /* in steps no longer than a third of the radius, so nothing is skipped */
    float len = sqrtf(dx * dx + dz * dz);
    int steps = (int)(len / (r / 3)) + 1;
    float sx = dx / steps, sz = dz / steps;
    for (int i = 0; i < steps; i++) {
        if (cave_free_at(c, *x + sx, *z + sz, y, r)) {
            *x += sx;
            *z += sz;
        } else if (cave_free_at(c, *x + sx, *z, y, r)) {
            *x += sx;
        } else if (cave_free_at(c, *x, *z + sz, y, r)) {
            *z += sz;
        }
    }
}

int cave_sees(const cave *c, float ax, float az, float bx, float bz)
{
    float dx = bx - ax, dz = bz - az, len = sqrtf(dx * dx + dz * dz);
    int n = (int)(len / 0.25f) + 1;
    for (int i = 1; i < n; i++) {
        float t = (float)i / n;
        int cx, cz;
        if (!cave_cell_of(ax + dx * t, az + dz * t, &cx, &cz) || !c->open[cz][cx]) return 0;
    }
    return 1;
}
