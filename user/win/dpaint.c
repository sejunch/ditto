/*
 * dpaint: draw with the mouse.
 *
 * A row of colours and brush sizes at the top; drag on the canvas to
 * draw, right button to erase, the wheel changes the brush.  Ctrl+S saves
 * the picture as a PPM file (~/그림.ppm, or the name given), which other
 * programs and the host can open; Ctrl+N starts over.
 *
 * usage: dpaint [FILE.ppm]
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BAR 34

static const uint32_t colours[] = {
    0x101418, 0xffffff, 0xd2504b, 0xe8893c, 0xd7a84a, 0x5fae5f, 0x44a8b0, 0x4a86c8, 0xa86cc4, 0x8a5a3c,
};
#define NCOLOURS ((int)(sizeof colours / sizeof colours[0]))
static const int sizes[] = { 2, 4, 8, 16 };
#define NSIZES 4

static dw_window *win;
static surface canvas;          /* the drawing, independent of the window */
static uint32_t colour = 0x101418;
static int brush = 1;           /* index into sizes */
static int last_x = -1, last_y;
static char path[256];
static char status[320] = "왼쪽 단추: 그리기 · 오른쪽: 지우기 · 휠: 붓 크기 · Ctrl+S 저장";

static rect swatch(int i) { return mkrect(8 + i * 26, 6, 22, 22); }
static rect size_box(int i) { return mkrect(8 + NCOLOURS * 26 + 12 + i * 26, 6, 22, 22); }

static void draw_bar(void)
{
    surface *s = &win->pic;
    rect all = surface_rect(s);
    fill_gradient(s, mkrect(0, 0, s->w, BAR), 0xf4f6f8, 0xdfe4ea);
    hline(s, 0, BAR - 1, s->w, 0xb8c1cb);
    for (int i = 0; i < NCOLOURS; i++) {
        rect r = swatch(i);
        fill(s, r, colours[i]);
        frame(s, r, colours[i] == colour ? 0x2c5a8c : 0x9aa5b1);
        if (colours[i] == colour) frame(s, mkrect(r.x - 2, r.y - 2, r.w + 4, r.h + 4), 0x2c5a8c);
    }
    for (int i = 0; i < NSIZES; i++) {
        rect r = size_box(i);
        fill(s, r, i == brush ? 0xcfe0f4 : 0xffffff);
        frame(s, r, i == brush ? 0x2c5a8c : 0x9aa5b1);
        int d = sizes[i] < 16 ? sizes[i] : 14;
        fill_circle(s, r.x + r.w / 2, r.y + r.h / 2, d / 2 > 0 ? d / 2 : 1, 0x1b2430);
    }
    int sx = size_box(NSIZES - 1).x + 34;
    char cut[320];
    text_fit(status, s->w - sx - 8, cut, sizeof cut);
    draw_text(s, sx, 9, cut, 0x3d4d61, all);
}

static void show_canvas(rect r)
{
    surface *s = &win->pic;
    rect area = mkrect(0, BAR, s->w, s->h - BAR);
    r = rect_and(r, area);
    if (rect_empty(r)) return;
    fill(s, r, 0x8a96a3);                       /* outside the canvas */
    blit(s, r.x, r.y, &canvas, mkrect(r.x, r.y - BAR, r.w, r.h), r);
}

static void redraw_all(void)
{
    draw_bar();
    show_canvas(surface_rect(&win->pic));
    dw_damage(win, surface_rect(&win->pic));
}

static void stroke(int x0, int y0, int x1, int y1, uint32_t c)
{
    int t = sizes[brush];
    line(&canvas, x0, y0, x1, y1, c, t);
    fill_circle(&canvas, x1, y1, t / 2, c);
    int m = t / 2 + 2;
    rect r = mkrect((x0 < x1 ? x0 : x1) - m, (y0 < y1 ? y0 : y1) - m + BAR, abs(x1 - x0) + 2 * m,
                    abs(y1 - y0) + 2 * m);
    show_canvas(r);
    dw_damage(win, r);
}

static void new_canvas(int w, int h)
{
    free(canvas.px);
    canvas = (surface){ calloc((size_t)w * h, 4), w, h, w };
    if (!canvas.px) { perror("dpaint"); exit(1); }
    fill(&canvas, surface_rect(&canvas), 0xffffff);
}

static void save(void)
{
    FILE *f = fopen(path, "we");
    if (!f) {
        snprintf(status, sizeof status, "저장 못 함: %s", path);
    } else {
        fprintf(f, "P6\n%d %d\n255\n", canvas.w, canvas.h);
        for (int y = 0; y < canvas.h; y++)
            for (int x = 0; x < canvas.w; x++) {
                uint32_t p = canvas.px[(long)y * canvas.stride + x];
                unsigned char rgb[3] = { (unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p };
                fwrite(rgb, 1, 3, f);
            }
        bool ok = fclose(f) == 0;
        snprintf(status, sizeof status, ok ? "저장했습니다: %s" : "저장 못 함: %s", path);
    }
    draw_bar();
    dw_damage(win, mkrect(0, 0, win->pic.w, BAR));
}

static bool load(const char *p)
{
    FILE *f = fopen(p, "re");
    if (!f) return false;
    int w, h, max;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &max) != 3 || w <= 0 || h <= 0 || w > 4096 || h > 4096 ||
        max != 255 || fgetc(f) == EOF) {
        fclose(f);
        return false;
    }
    new_canvas(w, h);
    for (int i = 0; i < w * h; i++) {
        unsigned char rgb[3];
        if (fread(rgb, 1, 3, f) != 3) break;
        canvas.px[i] = (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
    }
    fclose(f);
    return true;
}

static void click_bar(int x, int y)
{
    for (int i = 0; i < NCOLOURS; i++)
        if (rect_has(swatch(i), x, y)) colour = colours[i];
    for (int i = 0; i < NSIZES; i++)
        if (rect_has(size_box(i), x, y)) brush = i;
    draw_bar();
    dw_damage(win, mkrect(0, 0, win->pic.w, BAR));
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")))) {
        printf("사용법: dpaint [파일.ppm]\n마우스로 그림을 그립니다. Ctrl+S로 PPM 파일에 저장합니다.\n");
        return argc > 2 ? 2 : 0;
    }
    if (argc == 2) snprintf(path, sizeof path, "%s", argv[1]);
    else snprintf(path, sizeof path, "%s/그림.ppm", getenv("HOME") ? getenv("HOME") : "/tmp");
    if (dw_connect() < 0) {
        fprintf(stderr, "dpaint: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    int cw = 560, ch = 380;
    if (!load(path)) new_canvas(cw, ch);
    else { cw = canvas.w < 300 ? 300 : canvas.w; ch = canvas.h; }
    win = dw_create(cw, ch + BAR, "그림판", 0);
    if (!win) { perror("dpaint"); return 1; }
    char title[DW_TITLE_MAX];
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    snprintf(title, sizeof title, "그림판 — %.70s", base);
    dw_set_title(win, title);
    redraw_all();

    dw_event ev;
    int r;
    while ((r = dw_next(&ev, -1)) > 0) {
        switch (ev.type) {
        case DW_EV_MOUSE: {
            const struct dw_ev_mouse *m = &ev.u.mouse;
            int cx = m->x, cy = m->y - BAR;
            if (m->kind == DW_MOUSE_DOWN && m->y < BAR) { click_bar(m->x, m->y); break; }
            if (m->kind == DW_MOUSE_DOWN && cy >= 0) {
                last_x = cx;
                last_y = cy;
                stroke(cx, cy, cx, cy, m->button == DW_BUTTON_RIGHT ? 0xffffff : colour);
            } else if (m->kind == DW_MOUSE_MOVE && last_x >= 0 && (m->buttons & (DW_BUTTON_LEFT | DW_BUTTON_RIGHT))) {
                stroke(last_x, last_y, cx, cy, (m->buttons & DW_BUTTON_RIGHT) ? 0xffffff : colour);
                last_x = cx;
                last_y = cy;
            } else if (m->kind == DW_MOUSE_UP || m->kind == DW_MOUSE_LEAVE) {
                if (!m->buttons) last_x = -1;
            } else if (m->kind == DW_MOUSE_WHEEL) {
                brush += m->wheel > 0 ? 1 : -1;
                if (brush < 0) brush = 0;
                if (brush >= NSIZES) brush = NSIZES - 1;
                draw_bar();
                dw_damage(win, mkrect(0, 0, win->pic.w, BAR));
            }
            break;
        }
        case DW_EV_KEY:
            if (!ev.u.key.down || !(ev.u.key.mods & DW_MOD_CTRL)) break;
            if (ev.u.key.text[0] == 's' || ev.u.key.text[0] == 'S') save();
            if (ev.u.key.text[0] == 'n' || ev.u.key.text[0] == 'N') {
                fill(&canvas, surface_rect(&canvas), 0xffffff);
                redraw_all();
            }
            break;
        case DW_EV_RESIZE: {
            /* Grow the canvas with the window; never shrink the drawing. */
            int nw = win->pic.w, nh = win->pic.h - BAR;
            if (nw > canvas.w || nh > canvas.h) {
                surface old = canvas;
                canvas.px = NULL;
                new_canvas(nw > old.w ? nw : old.w, nh > old.h ? nh : old.h);
                blit(&canvas, 0, 0, &old, surface_rect(&old), surface_rect(&canvas));
                free(old.px);
            }
            redraw_all();
            break;
        }
        case DW_EV_CLOSE:
            dw_destroy(win);
            return 0;
        }
    }
    return 0;
}
