/*
 * dclock: a clock in a window, with hands and the date in Korean.
 *
 * It wakes once a second, redraws, and sleeps; resizing the window makes
 * the face bigger or smaller.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *const days[] = { "일", "월", "화", "수", "목", "금", "토" };

static void hand(surface *s, int cx, int cy, double frac, int len, int thick, uint32_t c)
{
    double a = frac * 2 * M_PI - M_PI / 2;
    line(s, cx, cy, cx + (int)lround(cos(a) * len), cy + (int)lround(sin(a) * len), c, thick);
}

static void draw(dw_window *w, const struct tm *tm)
{
    surface *s = &w->pic;
    rect all = surface_rect(s);
    fill_gradient(s, all, 0xf7f9fb, 0xe3e8ee);
    int text_h = 2 * FONT_H + 16;
    int size = s->w < s->h - text_h ? s->w : s->h - text_h;
    int r = size / 2 - 12;
    if (r < 20) r = 20;
    int cx = s->w / 2, cy = 8 + r + 4;

    fill_circle(s, cx + 2, cy + 3, r + 4, 0xc9d1da);     /* shadow */
    fill_circle(s, cx, cy, r + 4, 0x2c3e50);
    fill_circle(s, cx, cy, r, 0xffffff);
    for (int i = 0; i < 60; i++) {
        double a = i * M_PI / 30;
        int outer = r - 4, inner = i % 5 ? r - 9 : r - 16;
        line(s, cx + (int)lround(cos(a) * inner), cy + (int)lround(sin(a) * inner),
             cx + (int)lround(cos(a) * outer), cy + (int)lround(sin(a) * outer),
             i % 5 ? 0x9aa5b1 : 0x2c3e50, i % 5 ? 1 : 3);
    }
    if (r >= 70)
        for (int h = 1; h <= 12; h++) {
            char n[4];
            snprintf(n, sizeof n, "%d", h);
            double a = h * M_PI / 6 - M_PI / 2;
            int tx = cx + (int)lround(cos(a) * (r - 30)), ty = cy + (int)lround(sin(a) * (r - 30));
            draw_text(s, tx - text_width(n) / 2, ty - FONT_H / 2, n, 0x2c3e50, all);
        }
    double sec = tm->tm_sec, min = tm->tm_min + sec / 60, hour = tm->tm_hour % 12 + min / 60;
    hand(s, cx, cy, hour / 12, r * 5 / 10, 5, 0x2c3e50);
    hand(s, cx, cy, min / 60, r * 8 / 10, 3, 0x34495e);
    hand(s, cx, cy, sec / 60, r * 9 / 10, 1, 0xd2504b);
    fill_circle(s, cx, cy, 5, 0xd2504b);

    char t[64], d[64];
    int h12 = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12;
    snprintf(t, sizeof t, "%s %d:%02d:%02d", tm->tm_hour < 12 ? "오전" : "오후", h12, tm->tm_min, tm->tm_sec);
    snprintf(d, sizeof d, "%d년 %d월 %d일 %s요일", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             days[tm->tm_wday]);
    int ty = cy + r + 14;
    draw_text(s, (s->w - text_width(t)) / 2, ty, t, 0x1b2430, all);
    draw_text(s, (s->w - text_width(d)) / 2, ty + FONT_H + 4, d, 0x5c6670, all);
    dw_damage(w, all);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        printf("사용법: dclock\n창에 시계를 띄웁니다 (창 시스템 dwin 안에서).\n");
        return strcmp(argv[1], "--help") && strcmp(argv[1], "-h") ? 2 : 0;
    }
    if (dw_connect() < 0) {
        fprintf(stderr, "dclock: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    dw_window *w = dw_create(240, 300, "시계", 0);
    if (!w) { perror("dclock"); return 1; }
    for (;;) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        draw(w, &tm);
        /* Sleep until the next second starts. */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        int wait = 1000 - (int)(ts.tv_nsec / 1000000);
        dw_event ev;
        int r;
        while ((r = dw_next(&ev, wait)) > 0) {
            if (ev.type == DW_EV_CLOSE) { dw_destroy(w); return 0; }
            if (ev.type == DW_EV_RESIZE) break;
            clock_gettime(CLOCK_REALTIME, &ts);
            wait = 1000 - (int)(ts.tv_nsec / 1000000);
        }
        if (r < 0) return 0;
    }
}
