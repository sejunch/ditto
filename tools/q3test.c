/*
 * q3test: Quake III Arena's engine (ioquake3) with the OpenArena game, a
 * Windows OpenGL game of 1999's design, on winrun and on Ditto.  See
 * ports/ioq3/README.md.
 *
 *   q3test build/ditto.bin build/ditto-initramfs.cpio \
 *       build/user/w64/winrun Q3_OUT Q3_GAME [--host] [--no-serial]
 *
 * Q3_OUT is what ports/ioq3/build.sh makes: ioquake3.exe and baseoa/ with
 * the three game DLLs.  Q3_GAME holds baseoa/ with OpenArena's data
 * (ports/ioq3/data.sh makes it).
 *
 * 1. This machine, through winrun:
 *    - a free-for-all on oasago2 with three bots: they enter the game, and
 *      a demo of it is recorded;
 *    - the demo plays to the end as a timedemo; the speed is printed;
 *    - a screenshot of the game (the engine's own, read back with
 *      glReadPixels) shows the level: many colours, not a blank screen.
 * 2. Ditto, from its serial shell, with the files the timedemo opened on
 *    an ext4 disk: the same demo plays to the end with the same frame
 *    count.  With DITTO_CPUS=N (make check-q3 CPUS=N) above one, it plays
 *    again on one CPU, and N CPUs must be clearly faster.
 * 3. Ditto's screen: ioquake3 started from a terminal of the window system
 *    opens its own window and draws the level in it; keys and the mouse
 *    sent through QEMU turn the view and walk.
 *
 * --host stops after the first part, --no-serial leaves out the second
 * (for working on the screen part).  With Q3_KEEP=dir, the host's
 * screenshot and the last screen dump are kept there.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAP "oasago2"
static const char *const BOTS[] = {"sarge", "angelyss", "grism"};
#define NBOTS 3

/* the command line every run starts with: OpenArena as a standalone game,
   its code from the native DLLs, the log written as it goes */
static const char *const BASE[] = {
    "+set", "fs_basepath", ".", "+set", "fs_homepath", ".", "+set", "com_basegame", "baseoa",
    "+set", "com_standalone", "1", "+set", "vm_game", "0", "+set", "vm_cgame", "0", "+set", "vm_ui", "0",
    "+set", "s_useOpenAL", "0", "+set", "logfile", "2", "+set", "sv_pure", "0", "+set", "r_fullscreen", "0",
    "+set", "r_mode", "-1", NULL};

static void add_size(struct argv *a, int w, int h)
{
    argv_add(a, "+set");
    argv_add(a, "r_customwidth");
    argv_addf(a, "%d", w);
    argv_add(a, "+set");
    argv_add(a, "r_customheight");
    argv_addf(a, "%d", h);
}

/* BASE and the size as one line of words */
static char *base_line(int w, int h)
{
    struct buf b = {0};
    for (const char *const *p = BASE; *p; p++) buf_printf(&b, "%s%s", b.len ? " " : "", *p);
    buf_printf(&b, " +set r_customwidth %d +set r_customheight %d", w, h);
    return (char *)b.data;
}

static char *abs_path(const char *p)
{
    char *r = realpath(p, NULL);
    if (!r) die_errno("%s", p);
    return r;
}

static bool ends_with_s(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return n >= m && !strcmp(s + n - m, end);
}

/* "N frames S seconds F fps" of a timedemo */
struct frames {
    bool ok;
    int n;
    double secs, fps;
    char *repr;
};

static struct frames timedemo(const char *text)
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

/* the lines of an engine's log that tell of an error, \n before each */
static char *errors(const char *text)
{
    struct buf b = {0};
    buf_reserve(&b, 1);
    const char *p = text;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char *l = xstrndup(p, n);
        if (l[0] && l[strlen(l) - 1] == '\r') l[strlen(l) - 1] = 0;
        if (!strncmp(l, "ERROR", 5) || strstr(l, "Sys_Error") || strstr(l, "Hunk_Alloc failed"))
            buf_printf(&b, "\n%s", l);
        free(l);
        p = nl ? nl + 1 : NULL;
    }
    return (char *)b.data;
}

/* a cfg that starts a free-for-all with the bots and then runs game_end */
static void write_game_cfg(const char *path, const char *game_end)
{
    FILE *f = fopen(path, "w");
    if (!f) die_errno("%s", path);
    fprintf(f, "set g_gametype 0\nset fraglimit 0\nset timelimit 0\nset sv_maxclients 6\nset q3t_go \"");
    for (int i = 0; i < NBOTS; i++) fprintf(f, "%saddbot %s 3", i ? "; " : "", BOTS[i]);
    fprintf(f, "; wait 60; %s\"\nmap %s\nwait 30\nvstr q3t_go\n", game_end, MAP);
    if (fclose(f)) die_errno("%s", path);
}

struct ran {
    int rc;
    char *text, *err;           /* the engine's log, and what winrun wrote */
};

static struct ran host_q3(const char *winrun, const char *run_dir, struct argv *args, int timeout)
{
    char *log = xasprintf("%s/baseoa/qconsole.log", run_dir), *pid = xasprintf("%s/baseoa/ioq3.pid", run_dir);
    unlink(log);
    unlink(pid);
    struct argv a = {0};
    argv_add(&a, "timeout");
    argv_addf(&a, "%d", timeout);
    argv_add(&a, "env");
    argv_add(&a, "WINRUN_HEADLESS=1");
    argv_add(&a, winrun);
    argv_add(&a, "ioquake3.exe");
    for (const char *const *p = BASE; *p; p++) argv_add(&a, *p);
    for (size_t i = 0; i < args->n; i++) argv_add(&a, args->v[i]);
    struct buf out = {0}, err = {0};
    struct ran r;
    r.rc = run_in_dir(run_dir, argv_get(&a), &out, &err);
    r.text = latin1_file(log);
    r.err = xasprintf("%s%s", err.data ? (char *)err.data : "", out.data ? (char *)out.data : "");
    buf_free(&out), buf_free(&err);
    free(log), free(pid);
    return r;
}

static void free_ran(struct ran *r) { free(r->text), free(r->err); }

/* ---- the files the runs read ---- */

struct names {
    char **v;
    size_t n;
};

static bool names_has(const struct names *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) return true;
    return false;
}

static void names_add(struct names *l, const char *s)
{
    if (names_has(l, s)) return;
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = xstrdup(s);
}

static void names_drop(struct names *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) {
            free(l->v[i]);
            l->v[i] = l->v[--l->n];
            return;
        }
}

/* the game files a run read, from fs_debug's lines */
static void opened(const char *text, struct names *files)
{
    regmatch_t m[2];
    const char *p = text;
    while (re_find("FS_FOpenFileRead: ([^[:space:]]+) \\(found in", p, m, 2)) {
        char *s = xstrndup(p + m[1].rm_so, m[1].rm_eo - m[1].rm_so);
        names_add(files, s);
        free(s);
        p += m[0].rm_eo;
    }
}

/* the size of a TGA picture and how many colours every 7th pixel has */
static void tga_colours(const char *path, int *w, int *h, int *cols)
{
    size_t n;
    uint8_t *d = try_read_file(path, &n);
    *w = *h = *cols = 0;
    if (!d || n < 18) {
        free(d);
        return;
    }
    int idlen = d[0], kind = d[2], bpp = d[16];
    *w = d[12] | d[13] << 8, *h = d[14] | d[15] << 8;
    if (kind == 2 && (bpp == 24 || bpp == 32)) {
        size_t k = bpp / 8, start = 18 + idlen, end = start + (size_t)*w * *h * k;
        if (end > n) end = n;
        struct colours cs = {0};
        /* the first three bytes of every 7th pixel, as they are stored */
        for (size_t i = start; i + 3 <= end; i += k * 7) colours_add(&cs, (struct rgb){d[i], d[i + 1], d[i + 2]});
        *cols = cs.n;
        colours_free(&cs);
    }
    free(d);
}

/* ---- this machine ---- */

struct host {
    char *run_dir, *demo;
    int frames;                 /* -1: none */
    struct names files;
};

static struct host host_runs(const char *winrun, const char *out, const char *game, const char *tmp)
{
    printf("이 컴퓨터 (winrun):\n");
    struct host h = {0};
    h.run_dir = xasprintf("%s/host", tmp);
    char *base = xasprintf("%s/baseoa", h.run_dir);
    dirs_make(base);
    char *s = xasprintf("%s/ioquake3.exe", out), *d = xasprintf("%s/ioquake3.exe", h.run_dir);
    copy_file(s, d);
    free(s), free(d);
    char *obase = xasprintf("%s/baseoa", out), **ns;
    int nn = dir_list(obase, &ns);
    for (int i = 0; i < nn; i++)
        if (ends_with_s(ns[i], ".dll")) {
            s = xasprintf("%s/%s", obase, ns[i]), d = xasprintf("%s/%s", base, ns[i]);
            copy_file(s, d);
            free(s), free(d);
        }
    dir_list_free(ns, nn);
    char *gbase = xasprintf("%s/baseoa", game);
    nn = dir_list(gbase, &ns);
    for (int i = 0; i < nn; i++) {
        s = xasprintf("%s/%s", gbase, ns[i]), d = xasprintf("%s/%s", base, ns[i]);
        struct stat st;
        if (lstat(d, &st) && symlink(s, d)) die_errno("%s", d);
        free(s), free(d);
    }
    dir_list_free(ns, nn);

    char *cfg = xasprintf("%s/q3t_rec.cfg", base);
    write_game_cfg(cfg, "record q3test; wait 600; stoprecord; quit");
    free(cfg);
    struct argv a = {0};
    add_size(&a, 320, 240);
    const char *rec[] = {"+set", "fs_debug", "1", "+exec", "q3t_rec.cfg", NULL};
    for (const char *const *p = rec; *p; p++) argv_add(&a, *p);
    struct ran r = host_q3(winrun, h.run_dir, &a, 900);
    opened(r.text, &h.files);
    struct buf entered = {0};
    int nent = 0;
    for (int i = 0; i < NBOTS; i++) {
        /* re.I: the names come with colour codes and capitals */
        char *pat = xasprintf("%s\\^7 entered the game", BOTS[i]);
        regex_t re;
        if (regcomp(&re, pat, REG_EXTENDED | REG_ICASE | REG_NOSUB)) die("bad regex %s", pat);
        if (!regexec(&re, r.text, 0, NULL, 0)) {
            char *q = py_repr(BOTS[i]);
            buf_printf(&entered, "%s%s", nent++ ? ", " : "", q);
            free(q);
        }
        regfree(&re);
        free(pat);
    }
    h.demo = xasprintf("%s/demos/q3test.dm_71", base);
    struct stat st;
    bool have_demo = !stat(h.demo, &st) && st.st_size > 4000;
    char *t4 = last_lines(r.text, 4), *errs = errors(r.text), *e4 = last_lines(r.err, 4);
    checkf("host_bots_enter_the_game", r.rc == 0 && nent == NBOTS, "%d\n[%s]\n%s", r.rc,
           entered.data ? (char *)entered.data : "", t4);
    checkf("host_demo_recorded", r.rc == 0 && have_demo && !*errs, "%d%s\n%s", r.rc, errs, e4);
    free(t4), free(errs), free(e4);
    buf_free(&entered);
    free_ran(&r);

    struct argv b = {0};
    add_size(&b, 320, 240);
    const char *play[] = {"+set", "fs_debug", "1", "+set", "timedemo", "1", "+set", "nextdemo", "quit",
                          "+demo", "q3test", NULL};
    for (const char *const *p = play; *p; p++) argv_add(&b, *p);
    r = host_q3(winrun, h.run_dir, &b, 900);
    opened(r.text, &h.files);
    struct frames f = timedemo(r.text);
    errs = errors(r.text), t4 = last_lines(r.text, 4);
    checkf("host_demo_plays_to_the_end", r.rc == 0 && f.ok && !*errs, "%d%s\n%s", r.rc, errs, t4);
    free(errs), free(t4);
    if (f.ok) printf("      q3test: %d장, %.1f초, %.1f fps (320x240)\n", f.n, f.secs, f.fps);
    h.frames = f.ok ? f.n : -1;
    free(f.repr);
    free_ran(&r);

    cfg = xasprintf("%s/q3t_shot.cfg", base);
    write_game_cfg(cfg, "wait 90; screenshot q3test; wait 5; quit");
    free(cfg);
    struct argv c = {0};
    add_size(&c, 640, 480);
    const char *shotargs[] = {"+set", "fs_debug", "1", "+exec", "q3t_shot.cfg", NULL};
    for (const char *const *p = shotargs; *p; p++) argv_add(&c, *p);
    r = host_q3(winrun, h.run_dir, &c, 900);
    opened(r.text, &h.files);
    char *shot = xasprintf("%s/screenshots/q3test.tga", base);
    int w, hh, cols;
    tga_colours(shot, &w, &hh, &cols);
    errs = errors(r.text);
    checkf("host_screenshot_shows_the_level", r.rc == 0 && w == 640 && hh == 480 && cols > 400, "%d\n(%d, %d)\n%d%s",
           r.rc, w, hh, cols, errs);
    printf("      그림 %dx%d, 색 %d가지 (7화소마다)\n", w, hh, cols);
    free(errs), free(shot);
    free_ran(&r);
    names_drop(&h.files, "q3t_rec.cfg");
    names_drop(&h.files, "q3t_shot.cfg");
    free(base), free(obase), free(gbase);
    return h;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* ioquake3.exe, the DLLs, the demo and the data files the host runs read */
static char *ext4_image(const struct host *h, const char *tmp)
{
    char *disk = xasprintf("%s/disk", tmp), *root = xasprintf("%s/q3", disk), *base = xasprintf("%s/baseoa", root);
    char *demos = xasprintf("%s/demos", base);
    dirs_make(demos);
    char *s = xasprintf("%s/ioquake3.exe", h->run_dir), *d = xasprintf("%s/ioquake3.exe", root);
    copy_file(s, d);
    free(s), free(d);
    char *hbase = xasprintf("%s/baseoa", h->run_dir), **ns;
    int nn = dir_list(hbase, &ns);
    for (int i = 0; i < nn; i++)
        if (ends_with_s(ns[i], ".dll")) {
            s = xasprintf("%s/%s", hbase, ns[i]), d = xasprintf("%s/%s", base, ns[i]);
            copy_file(s, d);
            free(s), free(d);
        }
    dir_list_free(ns, nn);
    d = xasprintf("%s/q3test.dm_71", demos);
    copy_file(h->demo, d);
    free(d);
    char **sorted = xcalloc(h->files.n + 1, sizeof *sorted);
    memcpy(sorted, h->files.v, h->files.n * sizeof *sorted);
    if (h->files.n) qsort(sorted, h->files.n, sizeof *sorted, cmp_str);
    for (size_t i = 0; i < h->files.n; i++) {
        const char *name = sorted[i];
        s = xasprintf("%s/%s", hbase, name);
        struct stat st;
        if (!stat(s, &st) && S_ISREG(st.st_mode) && strncmp(name, "demos/", 6)) {
            d = xasprintf("%s/%s", base, name);
            char *dir = dir_of(d);
            dirs_make(dir);
            copy_file(s, d);
            free(dir), free(d);
        }
        free(s);
    }
    free(sorted);
    char *cfg = xasprintf("%s/q3t_map.cfg", base);
    FILE *f = fopen(cfg, "w");
    if (!f) die_errno("%s", cfg);
    fprintf(f, "set sv_maxclients 6\nset g_gametype 0\nmap %s\n", MAP);
    fclose(f);
    free(cfg);
    long long size = tree_bytes(root);
    char *img = xasprintf("%s/q3.img", tmp);
    ext4_from_dir(img, "q3", disk, size / (1 << 20) * 5 / 4 + 96);
    printf("    디스크: 파일 %zu개, %lld MB\n", h->files.n, size >> 20);
    free(disk), free(root), free(base), free(demos), free(hbase);
    return img;
}

/* ---- Ditto from its serial shell ---- */

/* the AC'97 card recorded the game: Ditto's driver and winmm's waveOut
   carried its sound out of the machine */
static void heard(const char *wav, const char *name)
{
    struct loudness l = wav_loudness(wav);
    char *c = xasprintf("ditto_%s_is_heard", name);
    checkf(c, l.loud >= 2.0 && l.peak < 0.99, "%g\n%g\n%g", l.secs, l.loud, l.peak);
    free(c);
    printf("      소리: %.1f초 녹음, 그중 %.1f초가 소리, 가장 큰 곳 %.0f%%\n", l.secs, l.loud, l.peak * 100);
}

/* the timedemo in Ditto; its fps (0: none) */
static double serial_runs(const char *kernel, const char *initrd, const char *img, int want, int cpus, const char *tag)
{
    printf("Ditto (직렬 콘솔%s):\n", tag);
    char *dir = dir_of(img), *wav = cpus ? xasprintf("%s/q3%d.wav", dir, cpus) : xasprintf("%s/q3.wav", dir);
    struct argv extra = {0};
    wav_card(&extra, wav);
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .mem = "2048M", .disks = disks, .cpus = cpus,
                           .extra = (const char *const *)argv_get(&extra)};
    struct vm vm;
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    double fps = 0;
    int status, st2;
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 120, &status);
    check("ditto_mounts_the_game_disk", status == 0, out);
    free(out);
    double t = now();
    char *line = base_line(320, 240);
    char *cmd = xasprintf("cd /mnt/q3 && WINRUN_HEADLESS=1 winrun ioquake3.exe %s +set timedemo 1 +set nextdemo quit"
                          " +demo q3test", line);
    out = ditto_run(&vm, cmd, 5400, &status);
    double took = now() - t;
    char *log = ditto_run(&vm, "cat /mnt/q3/baseoa/qconsole.log", 120, &st2);
    struct frames r = timedemo(log);
    char *errs = errors(log), *t1 = last_lines(out, 4), *t2 = last_lines(log, 4);
    checkf("ditto_demo_plays_to_the_end", status == 0 && r.ok && !*errs, "%d\n%s%s\n%s", status, t1, errs, t2);
    char *w = want >= 0 ? xasprintf("%d", want) : xstrdup("None");
    checkf("ditto_demo_same_frame_count_as_host", r.ok && r.n == want, "%s\n%s", r.ok ? r.repr : "None", w);
    if (r.ok) {
        printf("      q3test: %d장, %.1f초, %.1f fps (320x240, 전체 %.0f초)\n", r.n, r.secs, r.fps, took);
        fps = r.fps;
    }
    free(w), free(errs), free(t1), free(t2), free(r.repr), free(out), free(log), free(cmd), free(line);
    vm_close(&vm);
    heard(wav, "ioquake3");
    free(wav), free(dir);
    return fps;
}

/* ---- Ditto's screen ---- */

static int box[4];

/* the window's picture every 4th pixel, the bottom 90 rows (the status
   bar) left out */
static struct rgb *view(struct machine *m, int *n)
{
    struct image px;
    desk_pixels(m, &px);
    int cap = ((box[2] - box[0]) / 4 + 1) * ((box[3] - box[1]) / 4 + 1), k = 0;
    struct rgb *v = xcalloc(cap > 0 ? cap : 1, sizeof *v);
    for (int x = box[0]; x < box[2]; x += 4)
        for (int y = box[1]; y < box[3] - 90; y += 4) v[k++] = pixel(&px, x, y);
    free_image(&px);
    *n = k;
    return v;
}

static double changed(const struct rgb *a, const struct rgb *b, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) c += !rgb_eq(a[i], b[i]);
    return n ? (double)c / n : 0;
}

static double maxd(double a, double b) { return a > b ? a : b; }

/* The window takes the keyboard and the mouse: the left arrow (+left) and
   the mouse turn the view, the up arrow (+forward) walks.  The sky and the
   lights move by themselves, so each change is weighed against how much
   the view changes in the same time with no input; the status bar at the
   bottom (health, armour, the weapon) is left out. */
static void play(struct machine *m)
{
    int n;
    sleep_s(10);
    struct rgb *a = view(m, &n);
    sleep_s(10);
    struct rgb *b = view(m, &n);
    double idle = changed(a, b, n);
    machine_cmd(m, "sendkey left 1500");
    sleep_s(12);
    struct rgb *c = view(m, &n);
    double turn = changed(b, c, n);
    checkf("ioquake3_left_arrow_turns_the_view", turn > maxd(0.6, idle + 0.25),
           "%.0f%% changed after the left arrow, %.0f%% with no input", turn * 100, idle * 100);
    for (int i = 0; i < 12; i++) {
        machine_cmd(m, "mouse_move 40 0");
        sleep_s(0.4);
    }
    sleep_s(12);
    struct rgb *d = view(m, &n);
    double look = changed(c, d, n);
    checkf("ioquake3_mouse_turns_the_view", look > maxd(0.6, idle + 0.25),
           "%.0f%% changed after moving the mouse, %.0f%% with no input", look * 100, idle * 100);
    machine_cmd(m, "sendkey up 2500");
    sleep_s(12);
    struct rgb *e = view(m, &n);
    double walk = changed(d, e, n);
    checkf("ioquake3_up_arrow_walks", walk > maxd(0.4, idle + 0.15),
           "%.0f%% changed after the up arrow, %.0f%% with no input", walk * 100, idle * 100);
    printf("      입력 없이 %.0f%%, 왼쪽 화살표 %.0f%%, 마우스 %.0f%%, 위 화살표 %.0f%% 바뀜\n", idle * 100, turn * 100,
           look * 100, walk * 100);
    free(a), free(b), free(c), free(d), free(e);
}

static void screen_runs(const char *kernel, const char *initrd, const char *img, const char *keep)
{
    printf("Ditto (화면):\n");
    char *tmp = make_temp_dir("q3test.");
    struct machine m;
    const char *disks[] = {img, NULL};
    struct machine_opts o = {.mem = "2048M", .disks = disks};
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
    machine_type(&m, "cd /mnt/q3\n");
    sleep_s(3);
    struct image before;
    desk_pixels(&m, &before);
    char *line = base_line(640, 480), *cmd = xasprintf("winrun ioquake3.exe %s +exec q3t_map.cfg\n", line);
    machine_type(&m, cmd);
    free(line), free(cmd);
    /* the window (640x480 and a frame) comes up over the terminal with
       the loading screen (the level's picture and the names of what
       loads); then the level takes its place, so most of the window
       changes once more and shows many colours, at two looks in a row
       (the sky and the lights move, so the view does not hold still) */
    bool have_box = false;
    int nfirst = 0, *fx = NULL, *fy = NULL;
    struct rgb *first = NULL;
    double frac = 0;
    int ncols = 0, seen = 0;
    for (int round = 0; round < 180; round++) {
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
            if (npts > 12000 && cs.n > 100) {
                have_box = true;
                box[0] = x0 + 8, box[1] = y0 + 30, box[2] = x1 - 8, box[3] = y1 - 8;
                int cap = ((box[2] - box[0]) / 4 + 1) * ((box[3] - box[1]) / 4 + 1);
                fx = xcalloc(cap, sizeof *fx), fy = xcalloc(cap, sizeof *fy), first = xcalloc(cap, sizeof *first);
                for (int x = box[0]; x < box[2]; x += 4)
                    for (int y = box[1]; y < box[3]; y += 4) {
                        fx[nfirst] = x, fy[nfirst] = y, first[nfirst] = pixel(&px, x, y);
                        nfirst++;
                    }
            }
            colours_free(&cs);
            free_image(&px);
            continue;
        }
        struct colours cs = {0};
        int ch = 0;
        for (int i = 0; i < nfirst; i++) {
            struct rgb v = pixel(&px, fx[i], fy[i]);
            colours_add(&cs, v);
            ch += !rgb_eq(v, first[i]);
        }
        frac = (double)ch / nfirst, ncols = cs.n;
        colours_free(&cs);
        free_image(&px);
        seen = frac > 0.5 && ncols > 300 ? seen + 1 : 0;
        if (seen >= 2) break;
    }
    bool ok = seen >= 2;
    if (keep) copy_file(m.dump, keep);
    check("ioquake3_window_opens", have_box, NULL);
    checkf("ioquake3_window_draws_the_level", ok, "%.0f%% of the window changed from the first look, %d colours",
           frac * 100, ncols);
    if (have_box)
        printf("      창 %dx%d, 처음에서 %.0f%% 바뀜, 색 %d가지\n", box[2] - box[0], box[3] - box[1], frac * 100, ncols);
    if (ok) play(&m);
    machine_stop(&m);
    free(fx), free(fy), free(first);
    free_image(&before);
    remove_tree(tmp);
    free(tmp);
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: q3test KERNEL INITRD WINRUN Q3_OUT Q3_GAME [--host] [--no-serial]\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    char *kernel = abs_path(argv[1]), *initrd = abs_path(argv[2]), *winrun = abs_path(argv[3]);
    char *out = abs_path(argv[4]), *game = abs_path(argv[5]);
    bool host_only = false, no_serial = false;
    for (int i = 6; i < argc; i++) {
        host_only |= !strcmp(argv[i], "--host");
        no_serial |= !strcmp(argv[i], "--no-serial");
    }
    const char *keep_env = getenv("Q3_KEEP");
    char *keep = keep_env && *keep_env ? abs_path(keep_env) : NULL;
    char *tmp = make_temp_dir("q3test.");
    struct host h = host_runs(winrun, out, game, tmp);
    if (keep) {
        char *shot = xasprintf("%s/baseoa/screenshots/q3test.tga", h.run_dir), *dst = xasprintf("%s/q3test-host.tga", keep);
        if (!access(shot, F_OK)) copy_file(shot, dst);
        free(shot), free(dst);
    }
    if (!host_only) {
        char *img = ext4_image(&h, tmp);
        if (!no_serial) {
            int cpus = atoi(env_or("DITTO_CPUS", "1"));
            char *tag = xasprintf(", CPU %d개", cpus);
            double many = serial_runs(kernel, initrd, img, h.frames, 0, tag);
            free(tag);
            if (cpus > 1) {
                /* The same demo on one CPU: winrun's OpenGL draws on as
                   many threads as there are CPUs, so more must be faster. */
                double one = serial_runs(kernel, initrd, img, h.frames, 1, ", CPU 1개");
                checkf("ditto_more_cpus_draw_faster", many && one && many > one * 1.5, "%g\n%g", many, one);
                if (many && one) printf("      CPU %d개가 1개보다 %.1f배 빠름\n", cpus, many / one);
            }
        }
        char *kp = keep ? xasprintf("%s/ioquake3-ditto.ppm", keep) : NULL;
        screen_runs(kernel, initrd, img, kp);
        free(kp), free(img);
    }
    remove_tree(tmp);
    printf("q3test: 통과 %d개, 실패 %d개\n", checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}
