/*
 * cave.h: the world of "빛 동굴" (dcave): a cave made from a seed, its
 * rock as triangles for r3d, its light, and walking around in it.
 *
 * The cave is a grid of CAVE_N x CAVE_N cells, CELL units on a side.  A
 * cell is rock or open; an open cell has a floor and a ceiling height.
 * The triangles are built from the grid, with the corners pushed about
 * by noise so that the walls look like rock instead of boxes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_CAVE_H
#define DITTO_CAVE_H

#include <stdint.h>

#include "r3d.h"

#define CAVE_N 40
#define CELL 2.0f
#define CHUNK 8                         /* cells per chunk side */
#define NCHUNK (CAVE_N / CHUNK)
#define MAX_CRYSTALS 16
#define MAX_SHADES 24
#define EYE 1.55f                       /* eye height above the floor */
#define PLAYER_R 0.45f
#define STEP_UP 0.75f                   /* the highest step the player walks up */

/* a vertex of the cave: what r3d draws, and what light is made from */
typedef struct {
    float x, y, z;
    float nx, ny, nz;
    float u, v;
    float sr, sg, sb;                   /* light that doesn't move (crystals, the portal) */
} cave_vert;

/* the triangles of one texture in one chunk */
typedef struct {
    cave_vert *v;
    int nv, cap_v;
    uint16_t *idx;
    int ni, cap_i;
} cave_mesh;

enum { TEX_WALL, TEX_FLOOR, TEX_CEIL, NTEX_CAVE };

typedef struct {
    cave_mesh mesh[NTEX_CAVE];
    float min[3], max[3];               /* bounding box */
} cave_chunk;

typedef struct {
    float x, y, z;
    int taken;
} crystal;

typedef struct {
    uint32_t seed;
    int level;
    uint8_t open[CAVE_N][CAVE_N];       /* [z][x]: 1 = open */
    float floor[CAVE_N][CAVE_N], ceil[CAVE_N][CAVE_N];
    uint8_t seen[CAVE_N][CAVE_N];       /* for the map */
    int start_x, start_z;               /* cells */
    int exit_x, exit_z;
    crystal crystals[MAX_CRYSTALS];
    int ncrystals;
    int shade_cells[MAX_SHADES][2];     /* where the shades begin */
    int nshades;
    cave_chunk chunks[NCHUNK][NCHUNK];
    int path[CAVE_N * CAVE_N][2];       /* a walk from the start to the exit (for --bench) */
    int npath;
} cave;

/* Make level `level` of the cave of `seed`: the grid, things to find, and
 * the triangles.  Returns -1 when out of memory. */
int cave_build(cave *c, uint32_t seed, int level);
void cave_free(cave *c);

/* Bake the light that doesn't move into every vertex (again after a
 * crystal is taken, or the portal opens). */
void cave_relight(cave *c, int portal_open);

/* Height of the floor and ceiling under world point (x, z). */
int cave_cell_of(float x, float z, int *cx, int *cz);
float cave_floor_at(const cave *c, float x, float z);
/* May a body of radius r with its feet at height y stand at (x, z)? */
int cave_free_at(const cave *c, float x, float z, float y, float r);
/* Move from (x, z) by (dx, dz), sliding along walls; updates x, z. */
void cave_move(const cave *c, float *x, float *z, float y, float dx, float dz, float r);
/* Can one see from a to b (both at eye height) without rock between? */
int cave_sees(const cave *c, float ax, float az, float bx, float bz);

/* A small seeded random number generator, the same everywhere. */
uint32_t cave_rand(uint32_t *state);
float cave_randf(uint32_t *state);      /* [0, 1) */

#endif
