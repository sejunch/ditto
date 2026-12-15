/*
 * dmon: the system at a glance, in a window.
 *
 * Once a second it reads /proc (the same files as on Linux) and shows
 * how busy the processors are, with a graph of the last two minutes,
 * memory in use, how many programs run, network traffic and how long
 * the system has been up.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HIST 120

static int cpu_hist[HIST];      /* percent busy, newest last */
static int nhist;
static unsigned long long last_busy, last_total;
static unsigned long long last_rx, last_tx;
static bool have_last;

static bool read_file(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "re");
    if (!f) return false;
    size_t n = fread(buf, 1, len - 1, f);
    buf[n] = 0;
    fclose(f);
    return true;
}

static unsigned long long meminfo(const char *buf, const char *key)
{
    const char *p = strstr(buf, key);
    return p ? strtoull(p + strlen(key) + 1, NULL, 10) : 0;
}

struct sample {
    int cpu;                    /* percent, -1 unknown */
    unsigned long long mem_total, mem_free;     /* kB */
    double uptime;
    int procs, running;
    double load1;
    unsigned long long rx_rate, tx_rate;        /* bytes per second */
    char version[128];
    char host[64];
};

static void sample(struct sample *s)
{
    char buf[8192];
    memset(s, 0, sizeof *s);
    s->cpu = -1;
    if (read_file("/proc/stat", buf, sizeof buf)) {
        unsigned long long v[10] = {0};
        sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4],
               &v[5], &v[6], &v[7]);
        unsigned long long total = 0;
        for (int i = 0; i < 8; i++) total += v[i];
        unsigned long long busy = total - v[3] - v[4];
        if (have_last && total > last_total)
            s->cpu = (int)((busy - last_busy) * 100 / (total - last_total));
        last_busy = busy;
        last_total = total;
    }
    if (read_file("/proc/meminfo", buf, sizeof buf)) {
        s->mem_total = meminfo(buf, "MemTotal:");
        s->mem_free = meminfo(buf, "MemAvailable:");
    }
    if (read_file("/proc/uptime", buf, sizeof buf)) s->uptime = strtod(buf, NULL);
    if (read_file("/proc/loadavg", buf, sizeof buf)) {
        sscanf(buf, "%lf", &s->load1);
        char *slash = strchr(buf, '/');
        if (slash) {
            char *sp = slash;
            while (sp > buf && sp[-1] != ' ') sp--;
            s->running = atoi(sp);
        }
    }
    DIR *d = opendir("/proc");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)))
            if (isdigit((unsigned char)e->d_name[0])) s->procs++;
        closedir(d);
    }
    if (read_file("/proc/net/dev", buf, sizeof buf)) {
        unsigned long long rx = 0, tx = 0;
        for (char *l = strtok(buf, "\n"); l; l = strtok(NULL, "\n")) {
            char *c = strchr(l, ':');
            if (!c) continue;
            char name[32];
            if (sscanf(l, " %31[^:]", name) == 1 && !strcmp(name, "lo")) continue;
            unsigned long long r, t, x;
            if (sscanf(c + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu", &r, &x, &x, &x, &x, &x,
                       &x, &x, &t) == 9) {
                rx += r;
                tx += t;
            }
        }
        if (have_last) {
            s->rx_rate = rx >= last_rx ? rx - last_rx : 0;
            s->tx_rate = tx >= last_tx ? tx - last_tx : 0;
        }
        last_rx = rx;
        last_tx = tx;
    }
    if (read_file("/proc/ditto/version", buf, sizeof buf)) {
        char *nl = strchr(buf, '\n');
        if (nl) *nl = 0;
        snprintf(s->version, sizeof s->version, "%.127s", buf);
    }
    if (read_file("/proc/sys/kernel/hostname", buf, sizeof buf)) {
        char *nl = strchr(buf, '\n');
        if (nl) *nl = 0;
        snprintf(s->host, sizeof s->host, "%.63s", buf);
    }
    have_last = true;
}

static void human(unsigned long long bytes, char *out, size_t len)
{
    if (bytes >= 10ull << 20) snprintf(out, len, "%llu MB", bytes >> 20);
    else if (bytes >= 10ull << 10) snprintf(out, len, "%llu KB", bytes >> 10);
    else snprintf(out, len, "%llu B", bytes);
}

static void bar(surface *s, rect r, int percent, uint32_t c)
{
    fill(s, r, 0xe3e8ee);
    frame(s, r, 0xc4ccd4);
    if (percent > 100) percent = 100;
    if (percent > 0) fill_gradient(s, mkrect(r.x + 1, r.y + 1, (r.w - 2) * percent / 100, r.h - 2), c, c - 0x101010);
}

static void label(surface *s, int x, int y, const char *k, const char *v)
{
    rect all = surface_rect(s);
    draw_text(s, x, y, k, 0x5c6670, all);
    draw_text(s, x + 110, y, v, 0x1b2430, all);
}

static void draw(dw_window *w, const struct sample *m)
{
    surface *s = &w->pic;
    rect all = surface_rect(s);
    fill(s, all, 0xf7f9fb);
    int x = 14, y = 12, gw = s->w - 28;
    char v[96];

    draw_text(s, x, y, m->version[0] ? m->version : "Ditto", 0x2c5a8c, all);
    y += FONT_H + 10;

    snprintf(v, sizeof v, "%d%%", m->cpu < 0 ? 0 : m->cpu);
    label(s, x, y, "프로세서", v);
    y += FONT_H + 6;
    /* The graph: one column per second, newest on the right. */
    rect g = mkrect(x, y, gw, 70);
    fill(s, g, 0x16202b);
    for (int i = 1; i < 4; i++) hline(s, g.x, g.y + g.h * i / 4, g.w, 0x26323f);
    int cols = nhist < HIST ? nhist : HIST;
    for (int i = 0; i < cols; i++) {
        int pct = cpu_hist[(nhist - cols + i) % HIST];
        int bx = g.x + g.w - (cols - i) * g.w / HIST, bw = g.w / HIST + 1;
        int bh = (g.h - 2) * pct / 100;
        if (bh > 0) fill(s, mkrect(bx, g.y + g.h - 1 - bh, bw, bh), pct > 80 ? 0xd2504b : 0x5fae5f);
    }
    frame(s, g, 0x3d4d61);
    y += g.h + 12;

    unsigned long long used = m->mem_total > m->mem_free ? m->mem_total - m->mem_free : 0;
    char u[32], t[32];
    human(used << 10, u, sizeof u);
    human(m->mem_total << 10, t, sizeof t);
    snprintf(v, sizeof v, "%s / %s", u, t);
    label(s, x, y, "메모리", v);
    y += FONT_H + 6;
    bar(s, mkrect(x, y, gw, 14), m->mem_total ? (int)(used * 100 / m->mem_total) : 0, 0x4a86c8);
    y += 14 + 12;

    snprintf(v, sizeof v, "%d개 (실행 중 %d)", m->procs, m->running);
    label(s, x, y, "프로그램", v);
    y += FONT_H + 6;
    snprintf(v, sizeof v, "%.2f", m->load1);
    label(s, x, y, "부하(1분)", v);
    y += FONT_H + 6;
    char rx[32], tx[32];
    human(m->rx_rate, rx, sizeof rx);
    human(m->tx_rate, tx, sizeof tx);
    snprintf(v, sizeof v, "받음 %s/초, 보냄 %s/초", rx, tx);
    label(s, x, y, "네트워크", v);
    y += FONT_H + 6;
    long up = (long)m->uptime;
    if (up >= 86400) snprintf(v, sizeof v, "%ld일 %ld시간 %ld분", up / 86400, up / 3600 % 24, up / 60 % 60);
    else if (up >= 3600) snprintf(v, sizeof v, "%ld시간 %ld분", up / 3600, up / 60 % 60);
    else snprintf(v, sizeof v, "%ld분 %ld초", up / 60, up % 60);
    label(s, x, y, "켜진 지", v);
    y += FONT_H + 6;
    if (m->host[0]) label(s, x, y, "이름", m->host);
    dw_damage(w, all);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        printf("사용법: dmon\n프로세서·메모리·프로그램·네트워크 상태를 창에 보여 줍니다.\n");
        return strcmp(argv[1], "--help") && strcmp(argv[1], "-h") ? 2 : 0;
    }
    if (dw_connect() < 0) {
        fprintf(stderr, "dmon: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    dw_window *w = dw_create(380, 330, "시스템 정보", 0);
    if (!w) { perror("dmon"); return 1; }
    struct sample m;
    sample(&m);
    for (;;) {
        sample(&m);
        if (m.cpu >= 0) cpu_hist[nhist++ % HIST] = m.cpu;
        if (nhist >= 2 * HIST) nhist -= HIST;
        draw(w, &m);
        dw_event ev;
        int r;
        while ((r = dw_next(&ev, 1000)) > 0) {
            if (ev.type == DW_EV_CLOSE) { dw_destroy(w); return 0; }
            if (ev.type == DW_EV_RESIZE) draw(w, &m);
        }
        if (r < 0) return 0;
    }
}
