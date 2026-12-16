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
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dwin.h"
#include "game.h"

enum { KEY_Q = 16, KEY_W = 17, KEY_E = 18, KEY_P = 25, KEY_A = 30, KEY_S = 31, KEY_D = 32, KEY_F = 33, KEY_M = 50 };

static unsigned char held[256];         /* keys down now, by Linux key code */

double game_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* the HUD's letters: Ditto's own font (gfx.c) */
static void text(void *ctx, int x, int y, const char *t, uint32_t c, int scale)
{
    surface *s = ctx;
    if (scale > 1) draw_text_scaled(s, x, y, t, c, scale, surface_rect(s));
    else draw_text(s, x, y, t, c, surface_rect(s));
}

static int width(void *ctx, const char *t) { return text_width(t); }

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
        held[code] = (unsigned char)ev->u.key.down;
        if (!ev->u.key.down) break;
        if (code == KEY_ESC) return 1;
        if (code == KEY_M) g->show_map = !g->show_map;
        if (code == KEY_F1) g->show_help = g->show_help ? 0 : 2;
        if (code == KEY_P) g->paused = !g->paused;
        if ((code == KEY_ENTER || code == KEY_KPENTER) && g->state == DEAD) game_restart(g);
        break;
    }
    case DW_EV_FOCUS:
        if (!ev->u.focus.focused) {
            memset(held, 0, sizeof held);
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
            game_look(g, (m->x - ms->lastx) * 0.006f, -(m->y - ms->lasty) * 0.006f);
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
    if (bench_frames > 0) return game_bench(seed, bench_frames, size_given ? W : 320, size_given ? H : 240, shot, posed);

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
    static game g;
    if (game_make_art() < 0) {
        fprintf(stderr, "dcave: 메모리가 모자랍니다\n");
        return 1;
    }
    g.show_help = 1;
    game_start(&g, seed);

    r3d r;
    uint32_t *px = NULL;
    int rw = 0, rh = 0;
    mouse_state mouse = { 0 };
    double last = game_now_ms(), acc = 0, fps_t = last, start = last;
    int fps_frames = 0;
    float fps = 0, ms3d = 0;
    double ms_sum = 0, ms_all = 0;
    game_script sc = { 0 };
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

        double t = game_now_ms();
        double el = t - last;
        last = t;
        if (el > 250) el = 250;                /* after a long stall, don't run ahead */
        if (!g.paused) acc += el / 1000;
        while (acc >= TICK) {
            game_input in = { 0 };
            if (demo > 0) {
                game_script_input(&g, &sc, &in);
            } else {
                unsigned char *k = held;
                in.fwd = (float)((k[KEY_W] || k[KEY_UP]) - (k[KEY_S] || k[KEY_DOWN]));
                in.side = (float)(k[KEY_D] - k[KEY_A]);
                in.turn = (float)((k[KEY_RIGHT] || k[KEY_E]) - (k[KEY_LEFT] || k[KEY_Q]));
                in.run = k[KEY_LEFTSHIFT] || k[KEY_RIGHTSHIFT];
                in.shoot = k[KEY_SPACE] || k[KEY_F] || mouse.shoot;
            }
            game_step(&g, &in);
            acc -= TICK;
            if (g.t > 10 && g.show_help == 1 && demo <= 0) g.show_help = 0;
        }

        double r0 = game_now_ms();
        game_render(&g, &r);
        double r1 = game_now_ms();
        ms_sum += r1 - r0;
        ms_all += r1 - r0;
        game_scale_up(win->pic.px, win->pic.w, win->pic.h, win->pic.stride, &r, scale);
        game_hud hud = { win->pic.px, win->pic.w, win->pic.h, win->pic.stride, &win->pic, text, width };
        game_hud_draw(&g, &hud, fps, ms3d);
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
        double spent = game_now_ms() - t;
        if (spent < 16 && dw_next(&ev, (int)(16 - spent)) > 0 && handle(&g, &mouse, &ev)) break;
    }
    dw_destroy(win);
    /* how it went, for tests (DCAVE_LOG=/dev/ttyS0) */
    const char *log = getenv("DCAVE_LOG");
    FILE *lf = log ? fopen(log, "a") : NULL;
    if (lf) {
        double secs = (game_now_ms() - start) / 1000;
        fprintf(lf, "dcave: %ld장, %.1f초, 초당 %.1f장, 3D %.1f ms, %d층, 점수 %d, 걸은 거리 %.1f\n", frames_total,
                secs, frames_total / secs, frames_total ? ms_all / frames_total : 0, g.level, g.score, g.walked);
        fclose(lf);
    }
    return 0;
}

