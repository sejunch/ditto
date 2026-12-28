/*
 * vktest: Vulkan on Ditto, drawn by the CPU (Mesa's lavapipe).
 *
 *   VULKAN_DEBS="mesa-vulkan-drivers_*.deb vulkan-tools_*.deb xwayland_*.deb libxcvt0_*.deb" \
 *   vktest KERNEL INITRD [VKCHECK.EXE] [vkcheck32=EXE] [vkload=EXE] [d3dcheck=EXE dxvk=DIR] [d3d9check=EXE] [d3dcheck32=EXE d3d9check32=EXE dxvk32=DIR] [--windows-only]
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
 *   - how many frames a second each draws, a run of 300 frames timed by
 *     Mesa's overlay layer (VK_LAYER_MESA_overlay with no_display: the
 *     frames of each 2-second stretch; start-up and shader compiling are
 *     left out), printed with the other numbers;
 *   - with VKCHECK.EXE (user/w64/test/vkcheck.c): a Windows program that
 *     draws with Vulkan through winrun's vulkan-1.dll, which winrun hands
 *     to winrun-linux (the Linux loader is a glibc library): its own
 *     checks pass and the dump shows its triangle in its dwin window.
 *   - with vkcheck32= (the same program built for 32-bit Windows): the
 *     same through the 32-bit vulkan-1.dll (user/w64/vulkan32.c);
 *   - with vkload= (user/w64/test/vkload.c): a Windows program that loads
 *     vulkan-1.dll itself (LoadLibrary) finds the device too;
 *   - with d3dcheck= and dxvk= (user/w64/test/d3dcheck.c and the folder
 *     of DXVK's x64 DLLs): a Windows program that draws with Direct3D 11,
 *     DXVK's d3d11.dll and dxgi.dll beside it, on that vulkan-1.dll, the
 *     same way;
 *   - with d3d9check= (user/w64/test/d3d9check.c): Direct3D 9 the same way,
 *     DXVK's d3d9.dll beside it;
 *   - with d3dcheck32=, d3d9check32= and dxvk32= (the folder of DXVK's x32
 *     DLLs): the two built for 32-bit Windows, through pe32.c's call layer
 *     and the 32-bit vulkan-1.dll.
 *
 * --windows-only leaves the vkcubes out (check-dxvk).  VKTEST_ENV="NAME=VALUE
 * ..." adds variables to the session, to narrow a failure down.  VKTEST_LOG=FILE
 * keeps all the serial output in FILE.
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

/* Mesa's overlay layer, drawing nothing, writing the frames a second of
   each 2-second stretch to the file named after it */
#define OVERLAY "VK_INSTANCE_LAYERS=VK_LAYER_MESA_overlay " \
    "VK_LAYER_MESA_OVERLAY_CONFIG=no_display,fps,fps_sampling_period=2000,output_file="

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
    /* its frames, or its end without them (it failed early or crashed) */
    char *re = xasprintf("%s: 240장, ([0-9.]+)초, 초당 ([0-9.]+)장|vk: %s [0-9]+", prog, tag);
    char *name = xasprintf("%s_draws_its_frames", tag);
    bool drawn = vm_wait_re(&vm, re, 900, &m);
    if (drawn && !strncmp((const char *)vm.seen.data + m.g[0].rm_so, "vk: ", 4)) {
        drawn = false;
        vm.pos = (size_t)m.g[0].rm_so;          /* the end, for the wait below */
    }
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
    bool pass = done && !strcmp(st, "0") && res && has(line, " 0개 실패");
    vm_check(name, pass, line);
    if (!pass) {
        /* what it printed, from its first line on (40 lines at most):
           which checks failed, and the values it read back */
        char *head = xasprintf("%s: ", prog);
        const char *p = strstr((const char *)vm.seen.data, head);
        for (int i = 0; p && *p && i < 40; i++) {
            size_t len = strcspn(p, "\r\n");
            printf("      | %.*s\n", (int)len, p);
            if (!strncmp(p, "vk: ", 4)) break;
            p += len;
            p += strspn(p, "\r\n");
        }
        free(head);
    }
    free(st), free(line), free(key), free(name);
    return fps;
}

/* The frames a second of a timed vkcube run, from Mesa's overlay layer (it
   draws nothing, no_display, and writes the frames a second of each
   2-second stretch to a file, a line each with comma-separated columns,
   named by its first line ("fps" among them), which the session prints
   between "vk: TAG STATUS" and "vk: TAG fps END"): the median of the
   samples after the first two (start-up and the shaders), and how many
   there were. */
static double cube_fps(const char *tag, int *nsamples)
{
    char *re = xasprintf("vk: %s fps END", tag);
    bool timed = vm_wait_re(&vm, re, 900, NULL);
    free(re);
    char *key = xasprintf("vk: %s ", tag), *end = xasprintf("vk: %s fps END", tag);
    const char *line = NULL, *stop = NULL;
    for (const char *p = (const char *)vm.seen.data; (p = strstr(p, key)); p++) {
        if (!strncmp(p, end, strlen(end))) stop = p;
        else line = p;
    }
    int st = -1, n = 0;
    double v[256];
    if (timed && line && stop && stop > line) {
        sscanf(line + strlen(key), "%d", &st);
        int col = -1;               /* the fps column, from the header */
        for (const char *p = line + strcspn(line, "\n"); p < stop && n < 256; p += strcspn(p, "\n")) {
            p++;
            size_t len = strcspn(p, "\r\n");
            char *l = xstrndup(p, len);
            int k = 0;
            for (char *save = NULL, *t = strtok_r(l, ",", &save); t; t = strtok_r(NULL, ",", &save), k++) {
                while (*t == ' ') t++;
                char *e;
                if (col < 0 && !strcmp(t, "fps")) col = k;
                else if (k == col && (v[n] = strtod(t, &e), e > t)) n++;
            }
            free(l);
        }
    }
    char *name = xasprintf("vkcube_%s_frames_end_well", tag);
    char *d = !line ? xstrdup("no line") : n || !stop || stop < line ? xstrndup(line, strcspn(line, "\r\n"))
                                          : xstrndup(line, (size_t)(stop - line) < 600 ? (size_t)(stop - line) : 600);
    vm_check(name, st == 0 && n > 0, d);
    free(key), free(end), free(name), free(d);
    *nsamples = n;
    if (!n) return 0;
    int from = n > 3 ? 2 : 0;
    for (int i = from + 1; i < n; i++)
        for (int j = i; j > from && v[j - 1] > v[j]; j--) {
            double t = v[j];
            v[j] = v[j - 1], v[j - 1] = t;
        }
    return v[from + (n - from) / 2];
}

/* A folder of Windows programs and DXVK's DLLs beside them (none without a program) */
static void dxvk_folder(const char *img, const char *dir, const char *dlls, const char *a, const char *aname, const char *b,
                        const char *bname)
{
    if (!a && !b) return;
    char *w = xasprintf("mkdir %s", dir);
    debugfs_w(img, w);
    free(w);
    const char *files[][2] = {{a, aname}, {b, bname}, {"d3d11.dll", "d3d11.dll"}, {"dxgi.dll", "dxgi.dll"},
                              {"d3d9.dll", "d3d9.dll"}};
    for (int i = 0; i < 5; i++) {
        if (i < 2 && !files[i][0]) continue;
        char *src = i >= 2 ? xasprintf("%s/%s", dlls, files[i][0]) : xstrdup(files[i][0]);
        if (access(src, R_OK)) die("no %s", src);
        w = xasprintf("write %s %s/%s", src, dir, files[i][1]);
        debugfs_w(img, w);
        free(w), free(src);
    }
}

int main(int argc, char **argv)
{
    tool_name = "vktest";
    check_prefix = "vk";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: vktest KERNEL INITRD [VKCHECK.EXE] [vkcheck32=EXE] [vkload=EXE] [d3dcheck=EXE dxvk=DIR] [d3d9check=EXE] [d3dcheck32=EXE d3d9check32=EXE dxvk32=DIR] [--windows-only]");
    const char *kernel = argv[1], *initrd = argv[2], *vkcheck = NULL, *vkcheck32 = NULL, *vkload = NULL, *d3dcheck = NULL, *dxvk = NULL;
    const char *d3d9check = NULL, *d3dcheck32 = NULL, *d3d9check32 = NULL, *dxvk32 = NULL;
    bool cubes = true;
    for (int i = 3; i < argc; i++) {
        if (starts_with(argv[i], "vkcheck32=")) vkcheck32 = argv[i] + 10;
        else if (starts_with(argv[i], "vkload=")) vkload = argv[i] + 7;
        else if (starts_with(argv[i], "d3dcheck=")) d3dcheck = argv[i] + 9;
        else if (starts_with(argv[i], "dxvk=")) dxvk = argv[i] + 5;
        else if (starts_with(argv[i], "d3d9check=")) d3d9check = argv[i] + 10;
        else if (starts_with(argv[i], "d3dcheck32=")) d3dcheck32 = argv[i] + 11;
        else if (starts_with(argv[i], "d3d9check32=")) d3d9check32 = argv[i] + 12;
        else if (starts_with(argv[i], "dxvk32=")) dxvk32 = argv[i] + 7;
        else if (!strcmp(argv[i], "--windows-only")) cubes = false;
        else vkcheck = argv[i];
    }
    if (!dxvk) d3dcheck = d3d9check = NULL;
    if (!dxvk32) d3dcheck32 = d3d9check32 = NULL;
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
    if (vkcheck32) {
        char *w = xasprintf("write %s /vkcheck32.exe", vkcheck32);
        debugfs_w(img, w);
        free(w);
    }
    if (vkload) {
        char *w = xasprintf("write %s /vkload.exe", vkload);
        debugfs_w(img, w);
        free(w);
    }
    /* the programs' folders: them and DXVK's DLLs, x64 in /dxvk, x32 in /dxvk32 */
    dxvk_folder(img, "/dxvk", dxvk, d3dcheck, "d3dcheck.exe", d3d9check, "d3d9check.exe");
    dxvk_folder(img, "/dxvk32", dxvk32, d3dcheck32, "d3dcheck32.exe", d3d9check32, "d3d9check32.exe");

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
    };
    static const char *const cube_lines[] = {
        "vkcube-wayland > /dev/ttyS0 2>&1 & p=$!",
        "while [ ! -e /tmp/go1 ]; do sleep 0.5; done; kill $p; wait $p",
        /* timed by Mesa's overlay layer: see cube_fps() */
        "rm -f /tmp/wl.fps; env " OVERLAY "/tmp/wl.fps vkcube-wayland --c 300 > /dev/null 2>&1; echo \"vk: wl $?\" > /dev/ttyS0",
        "cat /tmp/wl.fps > /dev/ttyS0; echo vk: wl fps E\"\"ND > /dev/ttyS0",
        "sh /lib/ditto/linux-run /usr/bin/vkcube > /dev/ttyS0 2>&1 & p=$!",
        "while [ ! -e /tmp/go2 ]; do sleep 0.5; done; kill $p; pkill -x vkcube; wait $p",
        "rm -f /tmp/xcb.fps; sh /lib/ditto/linux-run /usr/bin/env " OVERLAY "/tmp/xcb.fps /usr/bin/vkcube --c 300 > /dev/null 2>&1; echo \"vk: xcb $?\" > /dev/ttyS0",
        "cat /tmp/xcb.fps > /dev/ttyS0; echo vk: xcb fps E\"\"ND > /dev/ttyS0",
    };
    static const char *const win_lines[] = {
        "[ ! -e /vkload.exe ] || { winrun /vkload.exe > /dev/ttyS0 2>&1; echo \"vk: load $?\" > /dev/ttyS0; }",
        "[ ! -e /vkcheck.exe ] || { winrun /vkcheck.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: win $?\" > /dev/ttyS0; }",
        "[ ! -e /vkcheck32.exe ] || { winrun /vkcheck32.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: win32 $?\" > /dev/ttyS0; }",
        "[ ! -e /dxvk/d3dcheck.exe ] || { cd /dxvk && winrun d3dcheck.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: d3d $?\" > /dev/ttyS0; cd /; }",
        "[ ! -e /dxvk/d3d9check.exe ] || { cd /dxvk && winrun d3d9check.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: d3d9 $?\" > /dev/ttyS0; cd /; }",
        "[ ! -e /dxvk32/d3dcheck32.exe ] || { cd /dxvk32 && winrun d3dcheck32.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: d3d32 $?\" > /dev/ttyS0; cd /; }",
        "[ ! -e /dxvk32/d3d9check32.exe ] || { cd /dxvk32 && winrun d3d9check32.exe 240 --hold 30 > /dev/ttyS0 2>&1; echo \"vk: d3d9x32 $?\" > /dev/ttyS0; cd /; }",
        "echo vk: session E\"\"ND > /dev/ttyS0",
    };
    const char *session[32];
    size_t n = 0;
    for (size_t i = 0; i < sizeof start / sizeof *start; i++) session[n++] = start[i];
    /* VKTEST_ENV="NAME=VALUE ...": more variables for the session (to narrow
       a failure down, e.g. LP_NATIVE_VECTOR_WIDTH=128) */
    char *more = getenv("VKTEST_ENV") ? xasprintf("export %s", getenv("VKTEST_ENV")) : NULL;
    if (more) session[n++] = more;
    if (cubes)
        for (size_t i = 0; i < sizeof cube_lines / sizeof *cube_lines; i++) session[n++] = cube_lines[i];
    for (size_t i = 0; i < sizeof win_lines / sizeof *win_lines; i++) session[n++] = win_lines[i];
    script("/tmp/a.sh", session, n);
    /* in the background: the serial shell stays free for the steps */
    free(ditto_run(&vm, "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin -e /tmp/a.sh > /dev/ttyS0 2>&1 & true", 30, NULL));
    bool dwl = vm_wait_str(&vm, "dwl: Wayland", 120);
    vm_check("dwl_starts", dwl, NULL);

    double wlfps = 0, xfps = 0;
    int wln = 0, xn = 0;
    if (cubes) {
        cube_window("wayland", "dwl: 창 \"[^\"]*\" [0-9]+x[0-9]+");
        free(ditto_run(&vm, "touch /tmp/go1", 300, NULL));
        wlfps = cube_fps("wl", &wln);
        cube_window("xcb", "dwl: X 창 \"[^\"]*\" [0-9]+x[0-9]+");
        free(ditto_run(&vm, "touch /tmp/go2", 300, NULL));
        xfps = cube_fps("xcb", &xn);
    }
    /* Windows programs: vulkan-1.dll on the same loader; Direct3D 11 by
       DXVK on top of it */
    if (vkload) {
        /* loaded by the program itself: winrun found its name in the file */
        struct vm_match m;
        bool done = vm_wait_re(&vm, "vk: load ([0-9]+)", 600, &m);
        char *st = done ? vm_group(&vm, &m, 1) : xstrdup("none");
        const char *dev = strstr((const char *)vm.seen.data, "vkload: ");
        char *line = dev ? xstrndup(dev, strcspn(dev, "\r\n")) : xstrdup("no line");
        vm_check("win_loads_vulkan_itself", done && !strcmp(st, "0") && has(line, "vkload: 장치 "), line);
        free(st), free(line);
    }
    double winfps = vkcheck ? windows_program("vkcheck", "win") : 0;
    double win32fps = vkcheck32 ? windows_program("vkcheck32", "win32") : 0;
    double d3dfps = d3dcheck ? windows_program("d3dcheck", "d3d") : 0;
    double d3d9fps = d3d9check ? windows_program("d3d9check", "d3d9") : 0;
    double d3d32fps = d3dcheck32 ? windows_program("d3dcheck32", "d3d32") : 0;
    double d3d9x32fps = d3d9check32 ? windows_program("d3d9check32", "d3d9x32") : 0;

    bool ended = vm_wait_str(&vm, "vk: session END", 300);
    vm_check("the_session_runs_to_its_end", ended, NULL);
    if (cubes)
        printf("    vkcube 500x500, 초당: Wayland %.1f장, XCB %.1f장 (2초마다 잰 %d번, %d번의 가운데값)\n", wlfps, xfps, wln, xn);
    if (vkcheck) printf("    Windows vkcheck.exe 320x240 (vulkan-1.dll), 초당 %.1f장\n", winfps);
    if (vkcheck32) printf("    Windows vkcheck32.exe 320x240 (32비트 vulkan-1.dll), 초당 %.1f장\n", win32fps);
    if (d3dcheck) printf("    Windows d3dcheck.exe 320x240 (DXVK의 d3d11.dll), 초당 %.1f장\n", d3dfps);
    if (d3d9check) printf("    Windows d3d9check.exe 320x240 (DXVK의 d3d9.dll), 초당 %.1f장\n", d3d9fps);
    if (d3dcheck32) printf("    Windows d3dcheck32.exe 320x240 (DXVK의 32비트 d3d11.dll), 초당 %.1f장\n", d3d32fps);
    if (d3d9check32) printf("    Windows d3d9check32.exe 320x240 (DXVK의 32비트 d3d9.dll), 초당 %.1f장\n", d3d9x32fps);

    if (checks_failed) {
        const char *s = (const char *)vm.seen.data;
        const char *from = strstr(s, "dwl: Wayland");
        print_last_lines("    | ", from ? from : s, 60);
    }
    /* VKTEST_LOG=FILE: all the serial output, to read a failure in full */
    if (getenv("VKTEST_LOG")) {
        FILE *f = fopen(getenv("VKTEST_LOG"), "w");
        if (f) fwrite(vm.seen.data, 1, vm.seen.len, f), fclose(f);
    }
    vm_close(&vm);
    remove_tree(tmp);
    printf("vktest: %d개 중 %d개 통과, %d개 실패\n", checks_passed + checks_failed, checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}
