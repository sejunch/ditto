/*
 * quaketest: GLQuake (id Software, 1997), a Windows OpenGL game, on
 * winrun and on Ditto.  See ports/quake/README.md.
 *
 *   quaketest build/ditto.bin build/ditto-initramfs.cpio \
 *       build/user/w64/winrun QUAKE_EXE GAME_DIR [--all-maps]
 *
 * QUAKE_EXE is the glquake.exe that ports/quake/build.sh makes and GAME_DIR
 * holds id1/ with the game data (ports/quake/data.sh makes LibreQuake's; a
 * copy of Quake's own works too, with its own demos).
 *
 * 1. This machine, through winrun: the three demos in the paks play to the
 *    end as timedemos (-benchmark quits after one), with the frame count
 *    each demo has and no error; the speeds are printed.  With --all-maps,
 *    every map in the paks and in id1/maps is loaded as well.
 * 2. Ditto, from its serial shell, with the game on an ext4 disk (made by
 *    the host's mke2fs): the third demo plays to the end with the same
 *    frame count; the speed is printed.
 * 3. Ditto's screen: GLQuake started from a terminal of the window system
 *    opens its own window and draws a level in it, with the status bar.
 *
 * With QUAKE_KEEP=dir, the last screen dump is kept there.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static char *abs_path(const char *p)
{
    char *r = realpath(p, NULL);
    if (!r) die_errno("%s", p);
    return r;
}

static bool ends_with_ci(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return n >= m && !strcasecmp(s + n - m, end);
}

/* ---- the game's files ---- */

struct names {
    char **v;
    size_t n;
};

static void names_add(struct names *l, char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = s;
}

/* the names of the files in a pak */
static void pak_names(const char *path, struct names *out)
{
    FILE *f = fopen(path, "rb");
    uint8_t head[12];
    if (!f) return;
    if (fread(head, 1, 12, f) != 12 || memcmp(head, "PACK", 4)) {
        fclose(f);
        return;
    }
    int32_t off = (int32_t)get32(head + 4), size = (int32_t)get32(head + 8);
    if (off < 0 || size <= 0 || fseek(f, off, SEEK_SET)) {
        fclose(f);
        return;
    }
    uint8_t *d = xcalloc(size, 1);
    size_t got = fread(d, 1, size, f);
    fclose(f);
    for (int32_t i = 0; i < size; i += 64) {
        char name[57] = {0};
        if ((size_t)i < got) memcpy(name, d + i, (size_t)i + 56 <= got ? 56 : got - i);
        names_add(out, latin1_to_utf8((uint8_t *)name, strlen(name)));
    }
    free(d);
}

static struct names game_files(const char *game)
{
    struct names l = {0};
    char *id1 = xasprintf("%s/id1", game), **ns;
    int n = dir_list(id1, &ns);
    for (int i = 0; i < n; i++) {
        if (!ends_with_ci(ns[i], ".pak")) continue;
        char *p = xasprintf("%s/%s", id1, ns[i]);
        pak_names(p, &l);
        free(p);
    }
    dir_list_free(ns, n);
    char *loose = xasprintf("%s/maps", id1);
    n = dir_list(loose, &ns);
    for (int i = 0; i < n; i++) names_add(&l, xasprintf("maps/%s", ns[i]));
    dir_list_free(ns, n);
    free(loose), free(id1);
    return l;
}

/* "N frames S seconds F fps" of a timedemo */
struct frames {
    bool ok;
    int n;
    double secs, fps;
    char *repr;
};

static struct frames demo_frames(const char *text)
{
    struct frames r = {0};
    regmatch_t m[4];
    if (!re_find("([0-9]+) frames +([0-9.]+) seconds +([0-9.]+) fps", text, m, 4)) return r;
    r.ok = true;
    r.n = atoi(text + m[1].rm_so);
    r.secs = atof(text + m[2].rm_so);
    r.fps = atof(text + m[3].rm_so);
    r.repr = xasprintf("(%d, %.*s, %.*s)", r.n, (int)(m[2].rm_eo - m[2].rm_so), text + m[2].rm_so,
                       (int)(m[3].rm_eo - m[3].rm_so), text + m[3].rm_so);
    return r;
}

/* ---- this machine ---- */

struct ran {
    int rc;
    char *text, *err;           /* the console's log, and what winrun wrote */
};

static struct ran host_quake(const char *winrun, const char *run_dir, const char *const *args, int timeout)
{
    char *log = xasprintf("%s/id1/qconsole.log", run_dir);
    unlink(log);
    struct argv a = {0};
    argv_add(&a, "timeout");
    argv_addf(&a, "%d", timeout);
    argv_add(&a, "env");
    argv_add(&a, "WINRUN_HEADLESS=1");
    const char *base[] = {winrun, "glquake.exe", "-window", "-width", "320", "-height", "240", "-condebug", NULL};
    for (const char *const *p = base; *p; p++) argv_add(&a, *p);
    for (const char *const *p = args; *p; p++) argv_add(&a, *p);
    struct buf out = {0}, err = {0};
    struct ran r;
    r.rc = run_in_dir(run_dir, argv_get(&a), &out, &err);
    r.text = latin1_file(log);
    r.err = xstrdup(err.data ? (char *)err.data : "");
    buf_free(&out), buf_free(&err);
    free(log);
    return r;
}

static void free_ran(struct ran *r) { free(r->text), free(r->err); }

/* lines of text holding any of the words, each after \n */
static void lines_with(struct buf *b, const char *text, const char *w1, const char *w2)
{
    const char *p = text;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char *l = xstrndup(p, n);
        if (strstr(l, w1) || (w2 && strstr(l, w2))) {
            buf_add(b, "\n", 1);
            buf_add(b, l, strlen(l));
        }
        free(l);
        p = nl ? nl + 1 : NULL;
    }
}

static bool is_demo(const char *n) { return re_full("demo[0-9]\\.dem", n); }

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

struct host {
    struct names demos;
    int *frames;                /* -1: none */
};

static struct host host_runs(const char *winrun, const char *exe, const char *game, bool all_maps, const char *tmp)
{
    printf("이 컴퓨터 (winrun):\n");
    char *run_dir = xasprintf("%s/host", tmp), *id1 = xasprintf("%s/id1", run_dir);
    dirs_make(id1);
    char *dst = xasprintf("%s/glquake.exe", run_dir);
    copy_file(exe, dst);
    free(dst);
    char *gid1 = xasprintf("%s/id1", game), **ns;
    int nn = dir_list(gid1, &ns);
    for (int i = 0; i < nn; i++) {
        char *s = xasprintf("%s/%s", gid1, ns[i]), *d = xasprintf("%s/%s", id1, ns[i]);
        if (symlink(s, d)) die_errno("%s", d);
        free(s), free(d);
    }
    dir_list_free(ns, nn);
    struct names names = game_files(game);
    struct host h = {{0}, NULL};
    for (size_t i = 0; i < names.n; i++)
        if (is_demo(names.v[i])) names_add(&h.demos, xstrndup(names.v[i], strlen(names.v[i]) - 4));
    if (h.demos.n) qsort(h.demos.v, h.demos.n, sizeof *h.demos.v, cmp_str);
    struct buf l = {0};
    buf_add(&l, "[", 1);
    for (size_t i = 0; i < h.demos.n; i++) {
        char *r = py_repr(h.demos.v[i]);
        if (i) buf_add(&l, ", ", 2);
        buf_add(&l, r, strlen(r));
        free(r);
    }
    buf_add(&l, "]", 1);
    check("game_data_has_demos", h.demos.n >= 1, (char *)l.data);
    buf_free(&l);
    h.frames = xcalloc(h.demos.n + 1, sizeof *h.frames);
    for (size_t i = 0; i < h.demos.n; i++) {
        const char *d = h.demos.v[i];
        const char *args[] = {"-benchmark", "+timedemo", d, NULL};
        struct ran r = host_quake(winrun, run_dir, args, 900);
        struct frames f = demo_frames(r.text);
        struct buf bad = {0};
        lines_with(&bad, r.text, "Host_Error", "Sys_Error");
        lines_with(&bad, r.err, "message box", NULL);
        char *name = xasprintf("host_%s_plays_to_the_end", d);
        char *tail = last_lines(r.text, 4);
        checkf(name, r.rc == 0 && f.ok && !bad.len, "%d%s\n%s", r.rc, bad.data ? (char *)bad.data : "", tail);
        free(tail);
        free(name);
        h.frames[i] = f.ok ? f.n : -1;
        if (f.ok) printf("      %s: %d장, %.1f초, %.1f fps (320x240)\n", d, f.n, f.secs, f.fps);
        free(f.repr);
        buf_free(&bad);
        free_ran(&r);
    }
    if (all_maps) {
        struct names maps = {0};
        for (size_t i = 0; i < names.n; i++) {
            const char *n = names.v[i], *base = strrchr(n, '/');
            size_t len = strlen(n);
            base = base ? base + 1 : n;
            if (strncmp(n, "maps/", 5) || len < 9 || strcmp(n + len - 4, ".bsp") || !strncmp(base, "b_", 2))
                continue;
            char *m = xstrndup(n + 5, len - 9);
            bool dup = false;
            for (size_t k = 0; k < maps.n && !dup; k++) dup = !strcmp(maps.v[k], m);
            if (dup) free(m);
            else names_add(&maps, m);
        }
        if (maps.n) qsort(maps.v, maps.n, sizeof *maps.v, cmp_str);
        struct buf failed = {0};
        size_t nfailed = 0;
        char *cfg = xasprintf("%s/allmaps.cfg", id1);
        for (size_t i = 0; i < maps.n; i++) {
            /* id1/allmaps.cfg is new: the other names in id1 are links */
            FILE *f = fopen(cfg, "w");
            if (!f) die_errno("%s", cfg);
            fprintf(f, "map %s\n", maps.v[i]);
            for (int k = 0; k < 15; k++) fputs("wait\n", f);
            fputs("toggleconsole\nquit\n", f);
            fclose(f);
            const char *args[] = {"+exec", "allmaps.cfg", NULL};
            struct ran r = host_quake(winrun, run_dir, args, 120);
            if (r.rc != 0 || re_find("overflow|ERROR|Error|no free edicts", r.text, NULL, 0) ||
                strstr(r.err, "message box")) {
                char *last = last_line(r.text);
                char *s = xasprintf("%s%s rc=%d %s", nfailed ? "\n" : "", maps.v[i], r.rc, last ? last : "");
                buf_add(&failed, s, strlen(s));
                free(s), free(last);
                nfailed++;
            }
            free_ran(&r);
        }
        free(cfg);
        char *name = xasprintf("host_every_map_loads (%zu)", maps.n);
        check(name, !nfailed, failed.data ? (char *)failed.data : "");
        free(name);
        buf_free(&failed);
        for (size_t i = 0; i < maps.n; i++) free(maps.v[i]);
        free(maps.v);
    }
    for (size_t i = 0; i < names.n; i++) free(names.v[i]);
    free(names.v);
    free(gid1), free(id1), free(run_dir);
    return h;
}

static char *ext4_image(const char *exe, const char *game, const char *tmp)
{
    char *disk = xasprintf("%s/disk", tmp), *root = xasprintf("%s/quake", disk), *id1 = xasprintf("%s/id1", root);
    dirs_make(id1);
    char *dst = xasprintf("%s/glquake.exe", root);
    copy_file(exe, dst);
    free(dst);
    char *gid1 = xasprintf("%s/id1", game), **ns;
    int nn = dir_list(gid1, &ns);
    for (int i = 0; i < nn; i++) {
        char *src = xasprintf("%s/%s", gid1, ns[i]);
        struct stat st;
        if (ends_with_ci(ns[i], ".pak")) {
            char *d = xasprintf("%s/%s", id1, ns[i]);
            copy_file(src, d);
            free(d);
        } else if (!strcmp(ns[i], "maps") && !stat(src, &st) && S_ISDIR(st.st_mode)) {
            tree_copy(src, id1);
        }
        free(src);
    }
    dir_list_free(ns, nn);
    char *img = xasprintf("%s/quake.img", tmp);
    ext4_from_dir(img, "quake", disk, tree_bytes(root) / (1 << 20) + 64);
    free(gid1), free(id1), free(root), free(disk);
    return img;
}

/* ---- Ditto from its serial shell ---- */

/* The game's sound reached the AC'97 card through winmm's waveOut and
   Ditto's driver, all through the demo.  The demos in LibreQuake's paks
   are nearly silent under timedemo (on this machine too: about 0.1 s of
   the third is above -40 dB), so this asks for a recording as long as
   the run with something in it, not for loud sound; q3test checks
   loudness. */
static void heard(const char *wav, const char *name, double took)
{
    struct loudness l = wav_loudness(wav);
    char *c = xasprintf("ditto_%s_sound_reaches_the_card", name);
    checkf(c, l.secs >= 0.8 * took && 0.001 < l.peak && l.peak < 0.99, "%g\n%g\n%g\n%g", l.secs, took, l.loud,
           l.peak);
    free(c);
    printf("      소리: %.1f초 녹음, 그중 %.1f초가 -40dB보다 큼, 가장 큰 곳 %.1f%%\n", l.secs, l.loud, l.peak * 100);
}

static void serial_runs(const char *kernel, const char *initrd, const char *img, const char *demo, int want)
{
    printf("Ditto (직렬 콘솔):\n");
    char *dir = dir_of(img), *wav = xasprintf("%s/quake.wav", dir);
    struct argv extra = {0};
    wav_card(&extra, wav);
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .mem = "1536M", .disks = disks,
                           .extra = (const char *const *)argv_get(&extra)};
    struct vm vm;
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    int status;
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 120, &status);
    check("ditto_mounts_the_game_disk", status == 0, out);
    free(out);
    double t = now();
    char *cmd = xasprintf("cd /mnt/quake && WINRUN_HEADLESS=1 winrun glquake.exe -window -width 320 -height 240"
                          " -condebug -benchmark +timedemo %s", demo);
    out = ditto_run(&vm, cmd, 3600, &status);
    double took = now() - t;
    int st2;
    char *log = ditto_run(&vm, "cat /mnt/quake/id1/qconsole.log", 120, &st2);
    struct frames r = demo_frames(log);
    char *name = xasprintf("ditto_%s_plays_to_the_end", demo);
    char *t1 = last_lines(out, 4), *t2 = last_lines(log, 4);
    checkf(name, status == 0 && r.ok && !strstr(log, "Host_Error"), "%d\n%s\n%s", status, t1, t2);
    free(name), free(t1), free(t2);
    name = xasprintf("ditto_%s_same_frame_count_as_host", demo);
    char *w = want >= 0 ? xasprintf("%d", want) : xstrdup("None");
    checkf(name, r.ok && r.n == want, "%s\n%s", r.ok ? r.repr : "None", w);
    free(name), free(w);
    if (r.ok) printf("      %s: %d장, %.1f초, %.1f fps (320x240, 전체 %.0f초)\n", demo, r.n, r.secs, r.fps, took);
    free(r.repr), free(out), free(log), free(cmd);
    vm_close(&vm);
    heard(wav, "glquake", took);
    free(wav), free(dir);
}

/* ---- Ditto's screen ---- */

struct look {
    int n;
    int *x, *y;
    struct rgb *c;
};

static void screen_runs(const char *kernel, const char *initrd, const char *img, const char *keep)
{
    printf("Ditto (화면):\n");
    char *tmp = make_temp_dir("quaketest.");
    struct machine m;
    const char *disks[] = {img, NULL};
    struct machine_opts o = {.mem = "1536M", .disks = disks};
    machine_start(&m, kernel, initrd, tmp, &o);
    double end = now() + 60;
    while (now() < end && access(m.serial, F_OK)) sleep_s(0.2);
    sleep_s(10);
    machine_type(&m, "mount /dev/vda /mnt\n");
    sleep_s(3);
    machine_type(&m, "DWIN_DEBUG=/dev/ttyS0 dwin\n");
    sleep_s(8);
    pointer_click(&m, START_X, START_Y, 1);
    pointer_click(&m, tile_x(0), tile_y(0), 1);         /* 터미널 */
    sleep_s(5);
    machine_type(&m, "cd /mnt/quake\n");
    sleep_s(3);
    struct image before;
    desk_pixels(&m, &before);
    machine_type(&m, "winrun glquake.exe -window -width 640 -height 480 +map lq_e1m1\n");
    /* GLQuake's window (640x480 and a frame) comes up over the terminal,
       first with its console while the level loads; then the level takes
       the place of the console, so most of the window changes once more
       and shows many colours */
    bool have_box = false;
    int box[4] = {0};
    struct look con = {0};
    struct rgb *prev = NULL;
    double frac = 0, still = 0;
    int ncols = 0;
    for (int round = 0; round < 90; round++) {
        sleep_s(10);
        struct image px;
        desk_pixels(&m, &px);
        if (!have_box) {
            struct colours cs = {0};
            int npts = 0, x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
            for (int y = 0; y < WIN_H - BAR_H - 4; y += 4)
                for (int x = 0; x < WIN_W; x += 4) {
                    struct rgb v = pixel(&px, x, y);
                    if (rgb_eq(v, pixel(&before, x, y))) continue;
                    npts++;
                    colours_add(&cs, v);
                    if (x < x0) x0 = x;
                    if (x > x1) x1 = x;
                    if (y < y0) y0 = y;
                    if (y > y1) y1 = y;
                }
            if (npts > 12000 && cs.n > 150) {         /* the console is up */
                /* inside the frame: the picture without the title bar */
                have_box = true;
                box[0] = x0 + 8, box[1] = y0 + 30, box[2] = x1 - 8, box[3] = y1 - 8;
                int cap = ((box[2] - box[0]) / 4 + 1) * ((box[3] - box[1]) / 4 + 1);
                con.x = xcalloc(cap, sizeof *con.x), con.y = xcalloc(cap, sizeof *con.y);
                con.c = xcalloc(cap, sizeof *con.c);
                for (int x = box[0]; x < box[2]; x += 4)
                    for (int y = box[1]; y < box[3]; y += 4) {
                        con.x[con.n] = x, con.y[con.n] = y, con.c[con.n] = pixel(&px, x, y);
                        con.n++;
                    }
                prev = NULL;
            }
            colours_free(&cs);
            free_image(&px);
            continue;
        }
        struct colours cs = {0};
        struct rgb *cur = xcalloc(con.n, sizeof *cur);
        int changed = 0, same = 0;
        for (int i = 0; i < con.n; i++) {
            struct rgb v = cur[i] = pixel(&px, con.x[i], con.y[i]);
            colours_add(&cs, v);
            changed += !rgb_eq(v, con.c[i]);
            same += prev && rgb_eq(v, prev[i]);
        }
        frac = (double)changed / con.n, ncols = cs.n, still = (double)same / con.n;
        free(prev);
        prev = cur;
        colours_free(&cs);
        free_image(&px);
        /* and it holds still: the console has slid away (the player
           stands at the start, the view does not move) */
        if (frac > 0.6 && ncols > 150 && still > 0.97) break;
    }
    bool ok = have_box && frac > 0.6 && ncols > 150 && still > 0.97;
    if (keep) copy_file(m.dump, keep);
    check("glquake_window_opens", have_box, NULL);
    checkf("glquake_window_draws_a_level", ok,
           "%.0f%% of the window changed from the console, %d colours, %.0f%% unchanged since the last look",
           frac * 100, ncols, still * 100);
    if (have_box)
        printf("      창 %dx%d, 콘솔에서 %.0f%% 바뀜, 색 %d가지\n", box[2] - box[0], box[3] - box[1], frac * 100, ncols);
    machine_stop(&m);
    free(prev), free(con.x), free(con.y), free(con.c);
    free_image(&before);
    remove_tree(tmp);
    free(tmp);
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: quaketest KERNEL INITRD WINRUN QUAKE_EXE GAME_DIR [--all-maps]\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    char *kernel = abs_path(argv[1]), *initrd = abs_path(argv[2]), *winrun = abs_path(argv[3]);
    char *exe = abs_path(argv[4]), *game = abs_path(argv[5]);
    bool all_maps = false;
    for (int i = 6; i < argc; i++) all_maps |= !strcmp(argv[i], "--all-maps");
    const char *keep = getenv("QUAKE_KEEP");
    char *tmp = make_temp_dir("quaketest.");
    struct host h = host_runs(winrun, exe, game, all_maps, tmp);
    char *img = ext4_image(exe, game, tmp);
    const char *demo = h.demos.n ? h.demos.v[h.demos.n - 1] : "demo1";
    serial_runs(kernel, initrd, img, demo, h.demos.n ? h.frames[h.demos.n - 1] : -1);
    char *kp = NULL;
    if (keep && *keep) {
        char *k = abs_path(keep);
        kp = xasprintf("%s/glquake-ditto.ppm", k);
        free(k);
    }
    screen_runs(kernel, initrd, img, kp);
    remove_tree(tmp);
    printf("quaketest: 통과 %d개, 실패 %d개\n", checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}
