/*
 * game.h: the game "빛 동굴" without its window: the world, its rules,
 * its pictures and its HUD.  Two front ends drive it: dcave.c in a window
 * of Ditto's window system, and dcave_win.c, the same game as a Windows
 * program (user32 and gdi32), which Ditto runs with winrun.
 *
 * The front end turns keys into a game_input, calls game_step() every
 * TICK seconds, game_render() into an r3d picture, scales it up and has
 * game_hud() write the HUD over it.  Text goes through the front end's
 * own functions, so each draws letters its own way.
 *
 * Everything that changes the world is decided by the seed and the
 * inputs alone: the same seed and the same inputs give the same pictures
 * on every machine (see --bench and its picture hash).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_GAME_H
#define DITTO_GAME_H

#include <stdint.h>

#include "cave.h"
#include "r3d.h"

#define TICK (1.0f / 60)
#define MAX_BOLTS 32
#define MAX_PARTS 512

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
    char msg[160];                      /* UTF-8 */
    float msg_t;
    int show_map, show_help, paused, bench;
} game;

/* what the player does during one tick */
typedef struct {
    float fwd, side, turn;              /* -1 .. 1 */
    int run, shoot;
} game_input;

/* where the HUD is drawn: 0xRRGGBB pixels, and the front end's letters */
typedef struct {
    uint32_t *px;
    int w, h, stride;
    void *ctx;
    void (*text)(void *ctx, int x, int y, const char *utf8, uint32_t rgb, int scale);
    int (*text_width)(void *ctx, const char *utf8);     /* at scale 1 */
} game_hud;

/* the scripted walk of --bench and --demo */
typedef struct {
    float along;
} game_script;

/* The front end's clock, in milliseconds (for the speed shown and --bench). */
double game_now_ms(void);

/* Paint the textures, once.  -1 when out of memory. */
int game_make_art(void);
/* Start a game of `seed` at level 1. */
void game_start(game *g, uint32_t seed);
/* After the player fell: the same level again, with half the score. */
void game_restart(game *g);
void game_step(game *g, const game_input *in);
/* Turn the view (mouse look). */
void game_look(game *g, float dyaw, float dpitch);
void game_render(game *g, r3d *r);

/* One frame as game_render_gfx sees it: the camera and the fog. */
typedef struct {
    v3 eye;
    float yaw, pitch;           /* as m4_camera's */
    float fovy, aspect, near;   /* as m4_perspective's; nothing nearer than near */
    m4 camera;                  /* m4_camera(eye, yaw, pitch): world to eye */
    uint32_t clear;             /* the colour to clear the picture to */
    uint32_t fog_color;
    float fog_near, fog_far;    /* by distance in front of the eye */
} game_frame;

/* Where the world is drawn: r3d (game_render), or any other 3D library.
 * draw gets what r3d_draw does: world-space triangles, vp being the
 * frame's whole transform, light 1.0 = the texel as it is (up to 4.0),
 * and r3d's flags.  The textures are game_make_art's, the same pointers
 * from frame to frame, so a back end may keep its own copies. */
typedef struct {
    void *ctx;
    int w, h;
    float near;
    void (*begin)(void *ctx, const game_frame *f);
    void (*draw)(void *ctx, const m4 *vp, const r3d_vert *verts, int nverts, const uint16_t *idx, int nidx,
                 const r3d_tex *t, unsigned flags);
} game_gfx;
void game_render_gfx(game *g, const game_gfx *gx);
/* r's picture made s times bigger into dst (w x h pixels). */
void game_scale_up(uint32_t *dst, int w, int h, int stride, const r3d *r, int s);
void game_hud_draw(game *g, game_hud *h, float fps, float ms);
void game_script_input(game *g, game_script *sc, game_input *in);
/* --bench: draw `frames` pictures of the scripted walk, print the speed and
 * the picture's hash; save the last one to `shot` (PPM) if given. */
int game_bench(uint32_t seed, int frames, int w, int h, const char *shot, int posed);
/* The same, drawn through another back end: gx (w x h), whose picture
 * read copies out top-down as 0x00RRGGBB for the hash and the shot. */
typedef struct {
    const game_gfx *gx;
    void (*read)(void *ctx, uint32_t *px);
    const char *name;           /* in the report, for "dcave" */
} game_bench_to;
int game_bench_out(uint32_t seed, int frames, int w, int h, const char *shot, int posed, const game_bench_to *to);

#endif
