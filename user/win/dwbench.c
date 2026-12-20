/*
 * dwbench: a window that changes completely every frame, like a game.
 *
 * Draws a moving pattern over the whole picture at 60 frames a second (or
 * as fast as it can with -f 0) for some seconds, then prints how many
 * frames it drew and how evenly they came.  With dwin's DWIN_STATS it
 * measures what the window system costs per frame (tools/dwinbench.py).
 *
 *   dwbench [-s 초] [-f 초당장면] [-w 너비] [-h 높이]
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int main(int argc, char **argv)
{
    int secs = 5, fps = 60, w = 640, h = 480;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-s")) secs = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-f")) fps = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-w")) w = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-h")) h = atoi(argv[i + 1]);
    }
    if (dw_connect() < 0) { perror("dwbench"); return 1; }
    dw_window *win = dw_create(w, h, "dwbench", 0);
    if (!win) { perror("dwbench"); return 1; }
    long long frame = fps > 0 ? 1000000000LL / fps : 0;
    long long start = now_ns(), next = start + frame, last = start, worst = 0;
    int frames = 0;
    while (now_ns() - start < (long long)secs * 1000000000LL) {
        dw_event ev;
        while (dw_poll(&ev) > 0) {
            if (ev.type == DW_EV_CLOSE) return 0;
        }
        uint32_t *px = win->pic.px;
        int stride = win->pic.stride;
        for (int y = 0; y < win->pic.h; y++)
            for (int x = 0; x < win->pic.w; x++)
                px[(long)y * stride + x] = 0xFF000000u | (uint32_t)((x + frames * 4) & 255) << 16 |
                                           (uint32_t)((y + frames * 2) & 255) << 8 | (uint32_t)(frames & 255);
        dw_damage(win, surface_rect(&win->pic));
        frames++;
        long long t = now_ns();
        if (t - last > worst) worst = t - last;
        last = t;
        if (frame) {
            struct timespec ts = { (time_t)(next / 1000000000LL), (long)(next % 1000000000LL) };
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
            next += frame;
        }
    }
    double s = (double)(now_ns() - start) / 1e9;
    char line[160];
    snprintf(line, sizeof line, "dwbench: %d frames in %.1f s, %.1f fps, worst gap %lld ms\n", frames, s,
             frames / s, worst / 1000000);
    fputs(line, stdout);
    const char *st = getenv("DWIN_STATS");      /* beside dwin's own numbers */
    FILE *f = st ? fopen(st, "w") : NULL;
    if (f) { fputs(line, f); fclose(f); }
    dw_destroy(win);
    return 0;
}
