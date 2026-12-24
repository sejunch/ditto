/*
 * vktest: Vulkan on Ditto, drawn by the CPU (Mesa's lavapipe).
 *
 *   VULKAN_DEBS="mesa-vulkan-drivers_*.deb vulkan-tools_*.deb xwayland_*.deb libxcvt0_*.deb" \
 *   vktest KERNEL INITRD [VKCHECK.EXE] [d3dcheck=EXE dxvk=DIR] [--windows-only]
 *
 * The root disk is made with tools/mkrootfs.c --with-x and Ubuntu's
 * Vulkan packages unpacked over it (Mesa's Vulkan drivers, lavapipe among
 * them, and vulkan-tools: vulkaninfo, vkcube; this machine has the
 * loader, libvulkan1, and Xwayland's packages when it lacks them), then
 * Ditto boots from it with its window system:
 *
 *   - vulkaninfo finds lavapipe (a CPU device) and the Wayland and XCB
 *     surface extensions;
 *   - vkcube-wayland, through dwl (VK_KHR_wayland_surface over wl_shm),
 *     opens its window and the screen dumps show the textured cube on
 *     vkcube's grey, turning from one dump to the next;
 *   - vkcube (XCB) as the desktop's user, through Xwayland, the same;
 *   - how many frames a second each draws: the time of 40 frames taken
 *     from the time of 240 (start-up, shader compiling and the window
 *     left out; a short run before them writes Mesa's shader cache, so
 *     that both start alike), printed with the other numbers.
 *   - with VKCHECK.EXE (user/w64/test/vkcheck.c): a Windows program that
 *     draws with Vulkan through winrun's vulkan-1.dll, which winrun hands
 *     to winrun-linux (the Linux loader is a glibc library): its own
 *     checks pass and the dump shows its triangle in its dwin window.
 *   - with d3dcheck= and dxvk= (user/w64/test/d3dcheck.c and the folder
 *     of DXVK's x64 DLLs): a Windows program that draws with Direct3D 11,
 *     DXVK's d3d11.dll and dxgi.dll beside it, on that vulkan-1.dll, the
 *     same way.
 *
 * --windows-only leaves the vkcubes out (check-dxvk).
 *
 * Without VULKAN_DEBS, or on a host without dpkg-deb, it is skipped.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static struct vm vm;
static char *qmp, *tmp;

/* A QMP command (after the greeting and qmp_capabilities); false when it
   could not be sent or got no answer. */
static bool qmp_do(const char *json)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", qmp);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        if (fd >= 0) close(fd);
        return false;
    }
    char *cmd = xasprintf("{\"execute\":\"qmp_capabilities\"}\n%s\n", json);
    bool ok = write(fd, cmd, strlen(cmd)) == (ssize_t)strlen(cmd), answered = false;
    free(cmd);
    char buf[8192];
    size_t got = 0;
    for (int i = 0; i < 80 && ok && !answered; i++) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 250) <= 0) continue;
        ssize_t n = read(fd, buf + got, sizeof buf - 1 - got);
        if (n <= 0) break;
        got += (size_t)n;
        buf[got] = 0;
        char *r = strstr(buf, "\"return\"");
        answered = r && strstr(r + 1, "\"return\"");
    }
    close(fd);
    return ok && answered;
}

/* The screen now, as pixels. */
static bool shot(struct image *im, const char *name)
{
    char *path = xasprintf("%s/%s.ppm", tmp, name);
    char *j = xasprintf("{\"execute\":\"screendump\",\"arguments\":{\"filename\":\"%s\"}}", path);
    unlink(path);
    bool ok = qmp_do(j) && read_ppm(path, im);
    free(j), free(path);
    return ok;
}

/* vkcube clears to 0.2 grey: where that grey is (its window's picture),
   and how much in it is the cube (not the grey). */
struct cube {
    int x0, y0, x1, y1;         /* the grey's bounding box */
    long grey, cube, teal;      /* pixels of grey, of anything else in the box, of the logo's teal */
};

static bool is_grey(struct rgb c) { return c.r == 51 && c.g == 51 && c.b == 51; }

static struct cube find_cube(const struct image *im)
{
    struct cube c = {im->w, im->h, -1, -1, 0, 0, 0};
    for (int y = 0; y < im->h; y++)
        for (int x = 0; x < im->w; x++)
            if (is_grey(pixel(im, x, y))) {
                c.grey++;
                if (x < c.x0) c.x0 = x;
                if (y < c.y0) c.y0 = y;
                if (x > c.x1) c.x1 = x;
                if (y > c.y1) c.y1 = y;
            }
    for (int y = c.y0; y <= c.y1; y++)
        for (int x = c.x0; x <= c.x1; x++) {
            struct rgb p = pixel(im, x, y);
            if (is_grey(p)) continue;
            c.cube++;
            if (p.g > p.r + 30 && p.b > p.r + 30) c.teal++;
        }
    return c;
}

/* Pixels that differ between two dumps inside a box. */
static long changed(const struct image *a, const struct image *b, const struct cube *c)
{
    long n = 0;
    for (int y = c->y0; y <= c->y1; y++)
        for (int x = c->x0; x <= c->x1; x++) n += !rgb_eq(pixel(a, x, y), pixel(b, x, y));
    return n;
}

/* The Windows program's window: vkcheck clears to 0x101830 around its
   triangle, whose corners are red, green and blue. */
struct tri {
    int x0, y0, x1, y1;
    long bg, red, green, blue;
};

static bool is_bg(struct rgb c) { return abs(c.r - 0x10) <= 2 && abs(c.g - 0x18) <= 2 && abs(c.b - 0x30) <= 2; }

static struct tri find_tri(const struct image *im)
{
    struct tri t = {im->w, im->h, -1, -1, 0, 0, 0, 0};
    for (int y = 0; y < im->h; y++)
        for (int x = 0; x < im->w; x++)
            if (is_bg(pixel(im, x, y))) {
                t.bg++;
                if (x < t.x0) t.x0 = x;
                if (y < t.y0) t.y0 = y;
                if (x > t.x1) t.x1 = x;
                if (y > t.y1) t.y1 = y;
            }
    for (int y = t.y0; y <= t.y1; y++)
        for (int x = t.x0; x <= t.x1; x++) {
            struct rgb p = pixel(im, x, y);
            if (p.r > 150 && p.g < 90 && p.b < 90) t.red++;
            if (p.g > 150 && p.r < 90 && p.b < 90) t.green++;
            if (p.b > 150 && p.r < 90 && p.g < 90) t.blue++;
        }
    return t;
}

static void debugfs_w(const char *img, const char *cmd)
{
    char *argv[] = {"debugfs", "-w", "-R", (char *)cmd, (char *)img, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, ERR_MERGE)) die("debugfs %s failed: %s", cmd, (char *)out.data);
    buf_free(&out);
}

/* A shell script in the disk, line by line through echo (no ' in them). */
static void script(const char *path, const char *const *lines, size_t n)
{
    char *c = xasprintf("echo '#!/bin/sh' > %s", path);
    free(ditto_run(&vm, c, 30, NULL));
    free(c);
    for (size_t i = 0; i < n; i++) {
        c = xasprintf("echo '%s' >> %s", lines[i], path);
        free(ditto_run(&vm, c, 30, NULL));
        free(c);
    }
    c = xasprintf("chmod +x %s", path);
    free(ditto_run(&vm, c, 30, NULL));
    free(c);
}

/* One vkcube: its window comes (dwl's line for it), two dumps a second
   apart show the cube on the grey and that it turns. */
static void cube_window(const char *what, const char *window_line)
{
    char *name = xasprintf("%s_opens_a_window", what);
    /* the first start compiles vkcube's shaders with LLVM, which takes
       minutes under TCG (Mesa keeps them on disk for the later starts) */
    struct vm_match m;
    double t0 = now();
    bool up = vm_wait_re(&vm, window_line, 900, &m);
    char *line = up ? vm_group(&vm, &m, 0) : NULL;
    vm_check(name, up, line);
    if (line) printf("    %s (%.0f초 뒤)\n", line, now() - t0);
    free(line);
    free(name);
    if (!up) return;
    sleep_s(8);         /* the first frames: shaders are compiled by LLVM */
    struct image a = {0}, b = {0};
    bool ok = shot(&a, what);
    /* The first start is slow under TCG: while LLVM compiles the shaders
       (and QEMU translates LLVM) a frame can take half a minute, so the
       dumps go on for up to two minutes; the timed runs below show the
       real speed. */
    long n = 0;
    double waited = 0;
    for (int i = 0; ok && i < 60 && n <= 2000; i++) {
        sleep_s(2);
        waited += 2;
        free_image(&b);
        ok = shot(&b, what);
        struct cube cb = ok ? find_cube(&b) : (struct cube){0};
        n = ok ? changed(&a, &b, &cb) : 0;
    }
    struct cube c = ok ? find_cube(&b) : (struct cube){0};
    char *d = xasprintf("grey %ld pixels in (%d, %d)-(%d, %d), cube %ld, teal %ld", c.grey, c.x0, c.y0, c.x1, c.y1,
                        c.cube, c.teal);
    name = xasprintf("%s_draws_the_cube", what);
    vm_check(name, ok && c.grey > 60000 && c.cube > 15000 && c.teal > 3000, d);
    free(name), free(d);
    d = xasprintf("%ld pixels changed in %.1f s", n, waited);
    name = xasprintf("%s_cube_turns", what);
    vm_check(name, n > 2000, d);
    free(name), free(d);
    printf("    %s: (%d, %d)-(%d, %d)에 회색 %ld, 큐브 %ld화소, %.1f초 사이 바뀐 화소 %ld\n", what, c.x0, c.y0, c.x1,
           c.y1, c.grey, c.cube, waited, n);
    free_image(&a), free_image(&b);
}

/* A Windows program in its dwin window (winrun hands it to winrun-linux):
   its frames are drawn (its line "PROG: 240장, T초, 초당 F장"), the dump
   then shows its triangle, and its own checks pass.  Its frames a second. */
static double windows_program(const char *prog, const char *tag)
{
    struct vm_match m;
    double fps = 0;
    char *re = xasprintf("%s: 240장, ([0-9.]+)초, 초당 ([0-9.]+)장", prog);
    char *name = xasprintf("%s_draws_its_frames", tag);
    bool drawn = vm_wait_re(&vm, re, 900, &m);
    vm_check(name, drawn, NULL);
    free(re), free(name);
    if (drawn) {
        char *f = vm_group(&vm, &m, 2);
        fps = atof(f);
        free(f);
        sleep_s(2);
        struct image im = {0};
        bool ok = shot(&im, tag);
        struct tri t = ok ? find_tri(&im) : (struct tri){0};
        char *d = xasprintf("background %ld pixels in (%d, %d)-(%d, %d), red %ld, green %ld, blue %ld", t.bg, t.x0, t.y0,
                            t.x1, t.y1, t.red, t.green, t.blue);
        name = xasprintf("%s_triangle_in_its_window", tag);
        vm_check(name, ok && t.bg > 20000 && t.red > 200 && t.green > 200 && t.blue > 200, d);
        printf("    %s: (%d, %d)-(%d, %d)에 배경 %ld, 빨강 %ld, 초록 %ld, 파랑 %ld화소\n", prog, t.x0, t.y0, t.x1, t.y1, t.bg,
               t.red, t.green, t.blue);
        free(d), free(name);
        free_image(&im);
    }
    re = xasprintf("vk: %s ([0-9]+)", tag);
    bool done = vm_wait_re(&vm, re, 300, &m);
    free(re);
    char *st = done ? vm_group(&vm, &m, 1) : xstrdup("none");
    char *key = xasprintf("%s: ", prog);
    const char *res = NULL;
    for (const char *p = (const char *)vm.seen.data; (p = strstr(p, key)); p++)
        if (strstr(p, "개 통과") && strstr(p, "개 통과") < p + 40) res = p;
    char *line = res ? xstrndup(res, strcspn(res, "\r\n")) : xstrdup("no result line");
    name = xasprintf("%s_checks_pass", tag);
    vm_check(name, done && !strcmp(st, "0") && res && has(line, " 0개 실패"), line);
    free(st), free(line), free(key), free(name);
    return fps;
}

/* the frames a second of the timed vkcube runs, from the session's line
   "vk: TAG STATUS40 STATUS240 SECONDS40 SECONDS240" */
static double cube_timing(const char *tag, double *t40, double *t240)
{
    char *re = xasprintf("vk: %s [0-9]+ [0-9]+ [0-9.]+ [0-9.]+", tag);
    bool timed = vm_wait_re(&vm, re, 900, NULL);
    free(re);
    char *key = xasprintf("vk: %s ", tag), *fmt = xasprintf("vk: %s %%d %%d %%lf %%lf", tag);
    char *line = NULL;
    for (char *p = (char *)vm.seen.data; (p = strstr(p, key)); p++) line = p;
    int s40 = -1, s240 = -1;
    *t40 = *t240 = 0;
    if (timed && line) sscanf(line, fmt, &s40, &s240, t40, t240);
    char *name = xasprintf("vkcube_%s_frames_end_well", tag);
    char *d = line ? xstrndup(line, strcspn(line, "\r\n")) : xstrdup("no line");
    vm_check(name, s40 == 0 && s240 == 0, d);
    free(key), free(fmt), free(name), free(d);
    return *t240 > *t40 ? 200 / (*t240 - *t40) : 0;
}

int main(int argc, char **argv)
{
    tool_name = "vktest";
    check_prefix = "vk";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: vktest KERNEL INITRD [VKCHECK.EXE] [d3dcheck=EXE dxvk=DIR] [--windows-only]");
    const char *kernel = argv[1], *initrd = argv[2], *vkcheck = NULL, *d3dcheck = NULL, *dxvk = NULL;
    bool cubes = true;
    for (int i = 3; i < argc; i++) {
        if (starts_with(argv[i], "d3dcheck=")) d3dcheck = argv[i] + 9;
        else if (starts_with(argv[i], "dxvk=")) dxvk = argv[i] + 5;
        else if (!strcmp(argv[i], "--windows-only")) cubes = false;
        else vkcheck = argv[i];
    }
    if (!dxvk) d3dcheck = NULL;
    const char *debs = getenv("VULKAN_DEBS");
    if (!debs || !*debs || !have_prog("dpkg-deb") || !have_prog("mkfs.ext4") || !have_prog("debugfs")) {
        printf("vktest: skipped (VULKAN_DEBS names Ubuntu's mesa-vulkan-drivers, vulkan-tools, xwayland, libxcvt0)\n");
        return 0;
    }
    tmp = make_temp_dir("vktest-");
    char *img = xasprintf("%s/root.img", tmp);
    struct argv mk = {0};
    argv_add(&mk, xasprintf("%s/mkrootfs", env_or("DITTO_TOOLS", "build/host")));
    argv_add(&mk, img);
    argv_add(&mk, "1536");
    argv_add(&mk, "--with-x");
    struct argv dl = {0};
    argv_split(&dl, debs);
    for (char **d = argv_get(&dl); *d; d++) argv_add(&mk, xasprintf("--deb=%s", *d));
    struct buf out = {0};
    if (run_prog(argv_get(&mk), &out, ERR_MERGE)) die("mkrootfs failed:\n%s", (char *)out.data);
    print_last_lines("    ", (char *)out.data, 2);
    buf_free(&out);
    debugfs_w(img, "mkdir /ditto");
    if (vkcheck) {
        char *w = xasprintf("write %s /vkcheck.exe", vkcheck);
        debugfs_w(img, w);
        free(w);
    }
    if (d3dcheck) {
        /* the program's folder: it and DXVK's two DLLs */
        debugfs_w(img, "mkdir /dxvk");
        const char *files[][2] = {{d3dcheck, "d3dcheck.exe"}, {"d3d11.dll", "d3d11.dll"}, {"dxgi.dll", "dxgi.dll"}};
        for (int i = 0; i < 3; i++) {
            char *src = i ? xasprintf("%s/%s", dxvk, files[i][0]) : xstrdup(files[i][0]);
            if (access(src, R_OK)) die("no %s", src);
            char *w = xasprintf("write %s /dxvk/%s", src, files[i][1]);
            debugfs_w(img, w);
            free(w), free(src);
        }
    }

    qmp = xasprintf("%s/qmp.sock", tmp);
    char *qmparg = xasprintf("unix:%s,server=on,wait=off", qmp);
    const char *extra[] = {"-qmp", qmparg, NULL};
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks, .extra = extra, .mem = "2048M",
                           .append = "console=ttyS0 ditto.root=/dev/vda ditto.shell=/usr/lib/ditto/bin/dsh"};
    if (!ditto_boot(&vm, &o)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }

    /* the loader and the driver */
    int st;
    char *r = ditto_run(&vm, "XDG_RUNTIME_DIR=/tmp vulkaninfo --summary 2>&1", 300, &st);
    vm_check("vulkaninfo_runs", st == 0, r);
    vm_check("lavapipe_is_a_cpu_device", has(r, "PHYSICAL_DEVICE_TYPE_CPU") && has(r, "driverName         = llvmpipe"), r);
    vm_check("wayland_and_xcb_surfaces", has(r, "VK_KHR_wayland_surface") && has(r, "VK_KHR_xcb_surface"), r);
    char *dev = strstr(r ? r : "", "deviceName");
    if (dev) printf("    %.*s\n", (int)strcspn(dev, "\r\n"), dev);
    free(r);

    /* The session: dwl, then each cube in turn (a cube to look at, killed
       after the dumps, then 40 and 240 frames timed), then the Windows
       programs. */
    static const char *const start[] = {
        "export XDG_RUNTIME_DIR=/tmp",
        "dwl /tmp/wayland-0 > /dev/ttyS0 2>&1 &",
        "sleep 1",
        "export WAYLAND_DISPLAY=/tmp/wayland-0",
        "t() { a=$(date +%s.%N); \"$@\" > /dev/null 2>&1; echo \"$? $a $(date +%s.%N)\"; }",
    };
    static const char *const cube_lines[] = {
        "vkcube-wayland > /dev/ttyS0 2>&1 & p=$!",
        "while [ ! -e /tmp/go1 ]; do sleep 0.5; done; kill $p; wait $p",
        /* a short run first: the shader cache a killed vkcube may not have
           written is written, so that both timed runs start alike */
        "vkcube-wayland --c 5 > /dev/null 2>&1",
        "set -- $(t vkcube-wayland --c 40); s=$1; a=$(echo \"$3 - $2\" | bc)",
        "set -- $(t vkcube-wayland --c 240); echo \"vk: wl $s $1 $a $(echo \"$3 - $2\" | bc)\" > /dev/ttyS0",
        "sh /lib/ditto/linux-run /usr/bin/vkcube > /dev/ttyS0 2>&1 & p=$!",
        "while [ ! -e /tmp/go2 ]; do sleep 0.5; done; kill $p; pkill -x vkcube; wait $p",
        "sh /lib/ditto/linux-run /usr/bin/vkcube --c 5 > /dev/null 2>&1",
        "set -- $(t sh /lib/ditto/linux-run /usr/bin/vkcube --c 40); s=$1; a=$(echo \"$3 - $2\" | bc)",
        "set -- $(t sh /lib/ditto/linux-run /usr/bin/vkcube --c 240); echo \"vk: xcb $s $1 $a $(echo \"$3 - $2\" | bc)\" > /dev/ttyS0",
    };
    static const char *const win_lines[] = {
        "[ ! -e /vkcheck.exe ] || { winrun /vkcheck.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: win $?\" > /dev/ttyS0; }",
        "[ ! -e /dxvk/d3dcheck.exe ] || { cd /dxvk && winrun d3dcheck.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: d3d $?\" > /dev/ttyS0; cd /; }",
        "echo vk: session E\"\"ND > /dev/ttyS0",
    };
    const char *session[32];
    size_t n = 0;
    for (size_t i = 0; i < sizeof start / sizeof *start; i++) session[n++] = start[i];
    if (cubes)
        for (size_t i = 0; i < sizeof cube_lines / sizeof *cube_lines; i++) session[n++] = cube_lines[i];
    for (size_t i = 0; i < sizeof win_lines / sizeof *win_lines; i++) session[n++] = win_lines[i];
    script("/tmp/a.sh", session, n);
    /* in the background: the serial shell stays free for the steps */
    free(ditto_run(&vm, "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin -e /tmp/a.sh > /dev/ttyS0 2>&1 & true", 30, NULL));
    bool dwl = vm_wait_str(&vm, "dwl: Wayland", 120);
    vm_check("dwl_starts", dwl, NULL);

    double wlfps = 0, xfps = 0, t40 = 0, t240 = 0, x40 = 0, x240 = 0;
    if (cubes) {
        cube_window("wayland", "dwl: 창 \"[^\"]*\" [0-9]+x[0-9]+");
        free(ditto_run(&vm, "touch /tmp/go1", 300, NULL));
        wlfps = cube_timing("wl", &t40, &t240);
        cube_window("xcb", "dwl: X 창 \"[^\"]*\" [0-9]+x[0-9]+");
        free(ditto_run(&vm, "touch /tmp/go2", 300, NULL));
        xfps = cube_timing("xcb", &x40, &x240);
    }
    /* Windows programs: vulkan-1.dll on the same loader; Direct3D 11 by
       DXVK on top of it */
    double winfps = vkcheck ? windows_program("vkcheck", "win") : 0;
    double d3dfps = d3dcheck ? windows_program("d3dcheck", "d3d") : 0;

    bool ended = vm_wait_str(&vm, "vk: session END", 300);
    vm_check("the_session_runs_to_its_end", ended, NULL);
    if (cubes)
        printf("    vkcube 500x500, 초당: Wayland %.1f장 (40장 %.1f초, 240장 %.1f초), XCB %.1f장 (40장 %.1f초, 240장 %.1f초)\n",
               wlfps, t40, t240, xfps, x40, x240);
    if (vkcheck) printf("    Windows vkcheck.exe 320x240 (vulkan-1.dll), 초당 %.1f장\n", winfps);
    if (d3dcheck) printf("    Windows d3dcheck.exe 320x240 (DXVK의 d3d11.dll), 초당 %.1f장\n", d3dfps);

    if (checks_failed) {
        const char *s = (const char *)vm.seen.data;
        const char *from = strstr(s, "dwl: Wayland");
        print_last_lines("    | ", from ? from : s, 60);
    }
    vm_close(&vm);
    remove_tree(tmp);
    printf("vktest: %d개 중 %d개 통과, %d개 실패\n", checks_passed + checks_failed, checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}
