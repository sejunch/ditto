/*
 * g3dtest: Ditto's software 3D renderer and the game "빛 동굴" (dcave).
 *
 *   g3dtest build/ditto.bin build/ditto-initramfs.cpio \
 *       build/user/3d/r3dtest build/user/3d/dcave \
 *       [build/pe/dcave.exe build/user/w64/winrun [build/pe/dcave_gl.exe [build/pe/pe32/dcave_gl32.exe]]]
 *
 * 1. The same static programs run on this machine first: r3dtest's checks
 *    and the hash of its scene, and the hash of the last picture of a
 *    scripted walk through a cave (dcave --bench).
 * 2. Ditto, from its serial shell: r3dtest passes with the same hash, the
 *    walk ends on the very same picture, bit for bit, and ditto-rr records
 *    the walk and replays it with the same output (the times included, as
 *    the clock is part of the recording).  The speeds are printed.
 * 3. Ditto's screen: the game is started from the start menu of the
 *    window system, walks forward when W is held, shows its map on M, and
 *    leaves on Esc, telling the serial line how many pictures it drew.
 *
 * With dcave.exe and winrun, the same game built as a Windows program
 * (user/3d/dcave_win.c, Win32 user32 and gdi32) is checked as well: on
 * this machine through winrun, on Ditto from the shell, both ending on the
 * very same picture as the Ditto build, and from the start menu's ninth
 * row in a window of its own.
 *
 * With dcave_gl.exe, the game drawn through OpenGL 1.1 (opengl32 and
 * glu32, Ditto's own CPU renderer) is checked too: its picture of a posed
 * scene is held against the Ditto renderer's (two renderers, so close
 * rather than equal), it runs on Ditto from the shell, and it is played
 * from the start menu's tenth row.
 *
 * With dcave_gl32.exe, the same OpenGL game built for 32-bit Windows (old
 * games' x87 arithmetic) goes through the 32-bit opengl32 and glu32
 * (user/w64/gl32.c): its posed picture is held against the Ditto
 * renderer's as well, and it runs on Ditto from the shell, with its speed.
 *
 * With G3D_KEEP=dir, the screen dumps of each game are kept there.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const BENCH[] = {"--bench", "120", "--seed", "3", NULL};
static const char *const GL_BENCH[] = {"--bench", "30", "--seed", "3", "--size", "320x240", NULL};
#define BENCH_STR "--bench 120 --seed 3"

/* the first group of a regex in text, a new string or NULL */
static char *field(const char *text, const char *ere)
{
    regmatch_t m[2];
    if (!text || !re_find(ere, text, m, 2) || m[1].rm_so < 0) return NULL;
    return xstrndup(text + m[1].rm_so, m[1].rm_eo - m[1].rm_so);
}

#define HASH_RE "그림 해시: ([0-9a-f]{8})"

static bool same(const char *a, const char *b) { return a && b && !strcmp(a, b); }
/* equal, or both missing (as None == None) */
static bool eqh(const char *a, const char *b) { return (!a && !b) || same(a, b); }

/* the first n lines of text, each after "      " */
static void print_head(const char *text, size_t n)
{
    const char *p = text;
    for (size_t i = 0; i < n && p && *p; i++) {
        const char *nl = strchr(p, '\n');
        printf("      %.*s\n", nl ? (int)(nl - p) : (int)strlen(p), p);
        p = nl ? nl + 1 : NULL;
    }
}

/* run a program here (stopped after timeout seconds); stdout, stderr, status */
struct ran {
    struct buf out, err;
    int st;
};

static struct ran run_here(const char *const *env, const char *const *argv, const char *const *more, const char *const *more2,
                           int timeout)
{
    struct argv a = {0};
    argv_add(&a, "timeout");
    argv_addf(&a, "%d", timeout);
    if (env && *env) {
        argv_add(&a, "env");
        for (const char *const *e = env; *e; e++) argv_add(&a, *e);
    }
    for (const char *const *p = argv; *p; p++) argv_add(&a, *p);
    for (const char *const *p = more; p && *p; p++) argv_add(&a, *p);
    for (const char *const *p = more2; p && *p; p++) argv_add(&a, *p);
    struct ran r = {{0}, {0}, 0};
    r.st = run_prog2(argv_get(&a), &r.out, &r.err);
    return r;
}

static char *join2(const char *a, const char *b) { return xasprintf("%s\n%s", rstrip(xstrdup(a)), b); }

static void host_gl(const char *dcave, const char *winrun, const char *gl, const char *const *env, const char *what)
{
    char *n_runs = xasprintf("host_%s_bench_runs", what), *n_pic = xasprintf("host_%s_picture_matches_r3d", what);
    char *tmp = make_temp_dir("g3dgl."), *ref = xasprintf("%s/r3d.ppm", tmp), *pic = xasprintf("%s/gl.ppm", tmp);
    const char *pose_ref[] = {"--pose", "--shot", ref, NULL}, *pose_pic[] = {"--pose", "--shot", pic, NULL};
    const char *a1[] = {dcave, NULL};
    struct ran r = run_here(NULL, a1, GL_BENCH, pose_ref, 120);
    const char *a2[] = {winrun, gl, NULL};
    struct ran g = run_here(env, a2, GL_BENCH, pose_pic, 300);
    bool ok = r.st == 0 && g.st == 0 && !access(ref, F_OK) && !access(pic, F_OK);
    char *d = join2((char *)g.out.data, (char *)g.err.data);
    check(n_runs, ok && has((char *)g.out.data, "OpenGL"), d);
    free(d);
    if (ok) {
        print_head((char *)g.out.data, 1);
        struct image a, b;
        bool ra = read_ppm(ref, &a), rb = read_ppm(pic, &b);
        if (!ra || !rb || a.w != b.w || a.h != b.h) {
            checkf(n_pic, false, "(%d, %d)\n(%d, %d)", a.w, a.h, b.w, b.h);
        } else {
            size_t n = (size_t)a.w * a.h * 3, far = 0;
            double sum = 0;
            for (size_t i = 0; i < n; i += 3) {
                int m = 0;
                for (int k = 0; k < 3; k++) {
                    int dd = abs(a.rgb[i + k] - b.rgb[i + k]);
                    sum += dd;
                    if (dd > m) m = dd;
                }
                far += m > 48;
            }
            double mean = sum / n, share = (double)far / ((size_t)a.w * a.h);
            checkf(n_pic, mean < 4 && share < 0.01,
                   "mean difference %.2f, %.3f%% of pixels off by more than 48", mean, share * 100);
            printf("      OpenGL과 Ditto 렌더러의 그림 차이: 평균 %.2f, 크게 다른 화소 %.3f%%\n", mean, share * 100);
        }
        free_image(&a), free_image(&b);
    }
    buf_free(&r.out), buf_free(&r.err), buf_free(&g.out), buf_free(&g.err);
    remove_tree(tmp);
    free(tmp), free(ref), free(pic);
    free(n_runs), free(n_pic);
}

static void host_runs(const char *r3dtest, const char *dcave, const char *exe, const char *winrun, const char *gl,
                      const char *gl32, char **r3d_hash, char **cave_hash)
{
    printf("이 컴퓨터에서:\n");
    const char *a1[] = {r3dtest, NULL};
    struct ran t = run_here(NULL, a1, NULL, NULL, 120);
    struct lines tl = {0};
    char *d = xstrdup((char *)t.out.data);
    {
        struct buf b = {0};
        buf_adds(&b, d);
        char *s = (char *)b.data;
        for (char *line = s, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            lines_add(&tl, line);
        }
        buf_free(&b);
    }
    char *tail4 = lines_tail(&tl, 4);
    check("host_r3dtest_passes", t.st == 0 && has((char *)t.out.data, "실패 0개"), tail4);
    free(tail4), free(d);
    lines_free(&tl);
    const char *a2[] = {dcave, NULL};
    struct ran dr = run_here(NULL, a2, BENCH, NULL, 120);
    d = join2((char *)dr.out.data, (char *)dr.err.data);
    check("host_dcave_bench_runs", dr.st == 0 && has((char *)dr.out.data, "그림 해시"), d);
    free(d);
    print_head((char *)dr.out.data, 2);
    *cave_hash = field((char *)dr.out.data, HASH_RE);
    if (exe) {
        char *wa = realpath(winrun, NULL), *wd = dir_of(wa ? wa : winrun), *f0 = xasprintf("%s/../../ditto-16.font", wd);
        char *font = realpath(f0, NULL);
        char *fe = xasprintf("WINRUN_FONT=%s", font ? font : f0), *we = xasprintf("WINRUN=%s", winrun);
        const char *env[] = {"WINRUN_HEADLESS=1", fe, NULL}, *env_gl[] = {"WINRUN_HEADLESS=1", fe, we, NULL};
        const char *a3[] = {winrun, exe, NULL};
        struct ran w = run_here(env, a3, BENCH, NULL, 120);
        char *h = field((char *)w.out.data, HASH_RE);
        d = xasprintf("%s\n%s\n%s", rstrip(xstrdup((char *)w.out.data)), (char *)w.err.data, *cave_hash ? *cave_hash : "None");
        check("host_dcave_exe_same_picture_as_dcave", w.st == 0 && eqh(h, *cave_hash), d);
        free(d), free(h);
        print_head((char *)w.out.data, 2);
        buf_free(&w.out), buf_free(&w.err);
        if (gl) host_gl(dcave, winrun, gl, env_gl, "dcave_gl");
        if (gl32) host_gl(dcave, winrun, gl32, env_gl, "dcave_gl32");
        free(wa), free(wd), free(f0), free(font), free(fe), free(we);
    }
    *r3d_hash = field((char *)t.out.data, HASH_RE);
    buf_free(&t.out), buf_free(&t.err), buf_free(&dr.out), buf_free(&dr.err);
}

/* the lines of a game's report: those that start with these words */
static char *game_lines(const char *text, int *count)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    *count = 0;
    char *copy = xstrdup(text);
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (starts_with(line, "dcave") || starts_with(line, "한 장") || starts_with(line, "동굴") || starts_with(line, "그림")) {
            buf_printf(&b, "%s%s", b.len ? "\n" : "", line);
            (*count)++;
        }
    }
    free(copy);
    return (char *)b.data;
}

static void serial_runs(const char *kernel, const char *initrd, const char *r3d_hash, const char *cave_hash, const char *exe,
                        const char *gl, const char *gl32)
{
    printf("Ditto (직렬 콘솔):\n");
    struct vm vm;
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    int st;
    char *out = ditto_run(&vm, "r3dtest", 300, &st), *d;
    {
        char *c = xstrdup(out);
        struct lines l = {0};
        for (char *line = c, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            lines_add(&l, line);
        }
        d = lines_tail(&l, 5);
        lines_free(&l);
        free(c);
    }
    check("ditto_r3dtest_passes", st == 0 && has(out, "통과 12개, 실패 0개"), d);
    free(d);
    char *h = field(out, HASH_RE);
    d = xasprintf("%s\n%s", h ? h : "None", r3d_hash ? r3d_hash : "None");
    check("ditto_r3dtest_same_picture_as_host", same(h, r3d_hash), d);
    free(d), free(h), free(out);

    out = ditto_run(&vm, "dcave " BENCH_STR, 600, &st);
    h = field(out, HASH_RE);
    check("ditto_dcave_bench_runs", st == 0 && h, out);
    d = xasprintf("%s\n%s", h ? h : "None", cave_hash ? cave_hash : "None");
    check("ditto_dcave_same_picture_as_host", eqh(h, cave_hash), d);
    free(d), free(h);
    print_head(out, 2);
    free(out);

    out = ditto_run(&vm, "dcave --bench 30 --size 640x480", 600, &st);
    check("ditto_dcave_bench_640x480", st == 0 && has(out, "그림 해시"), out);
    if (*out) print_head(out, 1);
    else printf("\n");
    free(out);

    int s1, s2;
    char *rec = ditto_run(&vm, "ditto-rr record -o /tmp/cave.drr dcave --bench 20 --seed 5", 600, &s1);
    char *rep = ditto_run(&vm, "ditto-rr replay /tmp/cave.drr", 600, &s2);

    if (exe) {
        out = ditto_run(&vm, "/bin/dcave.exe " BENCH_STR, 600, &st);
        h = field(out, HASH_RE);
        d = xasprintf("%s\n%s", out, cave_hash ? cave_hash : "None");
        check("ditto_dcave_exe_same_picture_as_host", st == 0 && eqh(h, cave_hash), d);
        free(d), free(h);
        print_head(out, 2);
        free(out);
    }
    if (gl) {
        out = ditto_run(&vm, "/bin/dcave_gl.exe --bench 30 --seed 3", 900, &st);
        check("ditto_dcave_gl_bench_runs", st == 0 && has(out, "OpenGL") && has(out, "그림 해시"), out);
        print_head(out, 1);
        free(out);
    }
    if (gl32) {
        out = ditto_run(&vm, "/bin/dcave_gl32.exe --bench 30 --seed 3", 900, &st);
        check("ditto_dcave_gl32_bench_runs", st == 0 && has(out, "OpenGL") && has(out, "그림 해시"), out);
        print_head(out, 1);
        free(out);
    }
    int nrec, nrep;
    char *gr = game_lines(rec, &nrec), *gp = game_lines(rep, &nrep);
    size_t rl = strlen(rep);
    d = xasprintf("%s\n--\n%s\n%s", gr, gp, rl > 300 ? rep + rl - 300 : rep);
    check("ditto_rr_replays_the_walk_exactly", s1 == 0 && s2 == 0 && nrec == 4 && !strcmp(gr, gp), d);
    free(d), free(gr), free(gp), free(rec), free(rep);
    vm_close(&vm);
}

/* ---- the games on Ditto's screen ---- */

static struct machine m;

struct box {
    int x0, y0, x1, y1;
};

/* Pixels of the map's explored cells: grey with a little more blue. */
static int map_pixels(const struct image *px, struct box b)
{
    int n = 0;
    for (int y = b.y0; y < b.y1; y += 2)
        for (int x = b.x0; x < b.x1; x += 2) {
            struct rgb c = pixel(px, x, y);
            n += c.r == c.g && c.b == c.r + 20 && c.r >= 70;
        }
    return n;
}

static double changed_share(const struct image *a, const struct image *b, struct box bx, int step, int thr)
{
    int n = 0, tot = 0;
    for (int y = bx.y0; y < bx.y1; y += step)
        for (int x = bx.x0; x < bx.x1; x += step) {
            tot++;
            struct rgb p = pixel(a, x, y), q = pixel(b, x, y);
            int d = abs(p.r - q.r);
            if (abs(p.g - q.g) > d) d = abs(p.g - q.g);
            if (abs(p.b - q.b) > d) d = abs(p.b - q.b);
            n += d > thr;
        }
    return (double)n / (tot ? tot : 1);
}

static void keep(const char *name)
{
    const char *d = getenv("G3D_KEEP");
    if (!d || !*d) return;
    mkdir(d, 0755);
    char *p = xasprintf("%s/%s.ppm", d, name);
    copy_file(m.dump, p);
    free(p);
}

static char *cat(const char *a, const char *b) { return xasprintf("%s%s", a, b); }

/* Start a game from the given start-menu row, walk, open the map and
   leave; the serial line then tells how far the player walked. */
static void play(const struct image *desk, int row, const char *name, const char *tag)
{
    pointer_click(&m, START_X, START_Y, 1);
    pointer_click(&m, tile_x(row), tile_y(row), 1);
    /* the game paints its textures, then its first pictures */
    bool found = false;
    struct box box = {0};
    struct image px = {0};
    for (int i = 0; i < 90 && !found; i++) {
        sleep_s(1);
        free_image(&px);
        desk_pixels(&m, &px);
        int n = 0, x0 = WIN_W, y0 = WIN_H, x1 = -1, y1 = -1;
        for (int y = 0; y < WIN_H - BAR_H - 4; y += 8)
            for (int x = 0; x < WIN_W; x += 8)
                if (!rgb_eq(pixel(&px, x, y), pixel(desk, x, y))) {
                    n++;
                    if (x < x0) x0 = x;
                    if (y < y0) y0 = y;
                    if (x > x1) x1 = x;
                    if (y > y1) y1 = y;
                }
        if (n > 2000) {
            box = (struct box){x0 + 8, y0 + 32, x1 - 8, y1 - 8};
            found = true;
        }
    }
    free_image(&px);
    char *c = cat(tag, "window_opens_from_the_start_menu");
    if (found) checkf(c, box.x1 - box.x0 > 500, "(%d, %d, %d, %d)", box.x0, box.y0, box.x1, box.y1);
    else check(c, false, "None");
    free(c);
    if (!found) return;
    sleep_s(3);
    struct image before, after, mp;
    desk_pixels(&m, &before);
    c = cat(tag, "before");
    keep(c);
    free(c);
    c = cat(tag, "no_map_at_first");
    checkf(c, map_pixels(&before, box) < 40, "%d", map_pixels(&before, box));
    free(c);
    machine_cmdf(&m, "sendkey w 1500");
    sleep_s(2.5);
    desk_pixels(&m, &after);
    c = cat(tag, "after");
    keep(c);
    free(c);
    double share = changed_share(&before, &after, box, 4, 16);
    c = cat(tag, "holding_w_walks_forward");
    checkf(c, share > 0.25, "%.2f of the picture changed", share);
    free(c);
    machine_press(&m, "m");
    sleep_s(1.5);
    desk_pixels(&m, &mp);
    c = cat(tag, "map");
    keep(c);
    free(c);
    int n = map_pixels(&mp, box);
    c = cat(tag, "m_shows_the_map");
    checkf(c, n > 150, "%d", n);
    free(c);
    machine_press(&m, "esc");
    bool gone = false;
    for (int i = 0; i < 20 && !gone; i++) {
        sleep_s(0.5);
        struct image q;
        desk_pixels(&m, &q);
        gone = changed_share(&q, desk, box, 8, 40) < 0.05;
        free_image(&q);
    }
    c = cat(tag, "esc_leaves_the_game");
    check(c, gone, NULL);
    free(c);
    sleep_s(1);
    char *text = machine_serial(&m), *en = ere_escape(name);
    char *re1 = xasprintf("(%s: [0-9]+장[^\n]*)", en), *re2 = xasprintf("%s: ([0-9]+)장", en);
    char *line = field(text, re1), *fr = field(text, re2);
    int frames = fr ? atoi(fr) : 0;
    c = cat(tag, "reports_its_pictures");
    check(c, frames > 20, line ? line : "None");
    free(c);
    char *wk = field(line ? line : "", "걸은 거리 ([0-9.]+)");
    double walked = wk ? atof(wk) : 0;
    c = cat(tag, "w_moved_the_player");
    check(c, walked > 2.0, line ? line : "None");
    free(c);
    if (line) printf("      %s\n", line);
    free(text), free(en), free(re1), free(re2), free(line), free(fr), free(wk);
    free_image(&before), free_image(&after), free_image(&mp);
}

static void screen_runs(const char *kernel, const char *initrd, const char *exe, const char *gl)
{
    printf("Ditto (화면):\n");
    char *tmp = make_temp_dir("g3dtest.");
    machine_start(&m, kernel, initrd, tmp, NULL);
    double end = now() + 60;
    while (now() < end && access(m.serial, F_OK)) sleep_s(0.2);
    sleep_s(8);
    /* root, so that the games may write their log to the serial port */
    machine_type(&m, "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 DCAVE_LOG=/dev/ttyS0 dwin\n");
    sleep_s(6);
    struct image desk;
    desk_pixels(&m, &desk);
    /* the start menu's eighth tile: the game built for Ditto */
    play(&desk, 7, "dcave", "game_");
    if (exe) {
        /* the ninth tile: the same game built as a Windows program, in a
           window of its own through winrun's user32 and gdi32 */
        sleep_s(2);
        play(&desk, 8, "dcave.exe", "windows_game_");
    }
    if (gl) {
        /* the tenth tile: drawn through opengl32 and glu32 */
        sleep_s(2);
        play(&desk, 9, "dcave_gl.exe", "opengl_game_");
    }
    free_image(&desk);
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp);
}

int main(int argc, char **argv)
{
    tool_name = "g3dtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 5 && argc != 7 && argc != 8 && argc != 9) {
        fprintf(stderr, "usage: g3dtest KERNEL INITRD r3dtest dcave [dcave.exe winrun [dcave_gl.exe [dcave_gl32.exe]]]\n");
        return 2;
    }
    const char *kernel = argv[1], *initrd = argv[2], *r3dtest = argv[3], *dcave = argv[4];
    const char *exe = argc >= 7 ? argv[5] : NULL, *winrun = argc >= 7 ? argv[6] : NULL, *gl = argc >= 8 ? argv[7] : NULL;
    const char *gl32 = argc == 9 ? argv[8] : NULL;
    char *r3d_hash, *cave_hash;
    host_runs(r3dtest, dcave, exe, winrun, gl, gl32, &r3d_hash, &cave_hash);
    serial_runs(kernel, initrd, r3d_hash, cave_hash, exe, gl, gl32);
    screen_runs(kernel, initrd, exe, gl);
    printf("g3dtest: %d개 중 %d개 통과\n", checks_total, checks_total - checks_bad);
    return checks_bad ? 1 : 0;
}
