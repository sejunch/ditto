/*
 * ffbench: how fast the window system shows Wayland programs, Firefox
 * among them, and whether the pointer ever drops out of the picture.
 *
 *   ffbench KERNEL INITRD DISK.img [--secs N] [--shots N] [--no-firefox] [--no-synthetic] [--verify]
 *
 * DISK.img is an Ubuntu disk from tools/mkrootfs.c with --with-x and
 * --firefox (it is used with snapshot=on, so it stays as it is).  Ditto
 * boots in QEMU (std VGA, a PS/2 mouse driven through the QEMU monitor),
 * starts dwin and dwl with their statistics on (DWIN_STATS, DWL_STATS:
 * user/win/stats.h) and measures, each for --secs seconds:
 *
 *   idle       nothing happens: CPU use
 *   pointer    the mouse moves a few pixels every 16 ms: move to screen
 *   wheel      wlbench --wheel scrolls one step per wheel click, every
 *              100 ms: wheel to the program's new picture on the screen
 *   anim       wlbench --anim scrolls on every frame callback, like a
 *              smooth scroll: frames a second, each commit's cost in dwl,
 *              each update's cost in dwin, CPU use
 *   shots      while wlbench animates under the parked pointer, --shots
 *              screen dumps: in how many is the pointer whole
 *
 * wlbench (user/win/wlbench.c) lays its window out as Firefox does: a
 * toplevel and a content subsurface over all of it.  Then the same with
 * Firefox itself on its first-run page (nothing on it is pressed):
 * idle, pointer moves over its window, and screen dumps.
 *
 * Every figure is from inside the guest (CLOCK_MONOTONIC), so the time
 * from QEMU's mouse to dwin is not in it.  Numbers are medians unless
 * they say otherwise.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static struct vm vm;
static int mon = -1;
static char *tmp;
static double secs = 10;
static int nshots = 60;
static bool verify_dwl;              /* --verify: dwl checks each update against the whole window */
static const char *probe_file;      /* --probe FILE: commands to run once Firefox is up */

/* ---- the QEMU monitor ---- */

static void mon_read_prompt(double timeout)
{
    char b[4096];
    size_t have = 0;
    double end = now() + timeout;
    for (;;) {
        struct pollfd p = {mon, POLLIN, 0};
        double left = end - now();
        if (left <= 0) die("the QEMU monitor does not answer");
        if (poll(&p, 1, (int)(left * 1000) + 1) <= 0) continue;
        ssize_t n = read(mon, b + have, sizeof b - 1 - have);
        if (n <= 0) die("the QEMU monitor went away");
        have += (size_t)n;
        b[have] = 0;
        if (strstr(b, "(qemu) ")) return;
        if (have > sizeof b / 2) {          /* keep the end, where the prompt comes */
            memmove(b, b + have - 16, 16);
            have = 16;
        }
    }
}

static void mon_open(const char *path)
{
    for (int i = 0; i < 100 && mon < 0; i++) {
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un a = {.sun_family = AF_UNIX};
        snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
        if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) mon = s;
        else {
            close(s);
            sleep_s(0.1);
        }
    }
    if (mon < 0) die("no QEMU monitor at %s", path);
    mon_read_prompt(10);
}

__attribute__((format(printf, 1, 2))) static void mon_cmd(const char *fmt, ...)
{
    va_list ap;
    char line[512];
    va_start(ap, fmt);
    vsnprintf(line, sizeof line - 2, fmt, ap);
    va_end(ap);
    strcat(line, "\n");
    if (write(mon, line, strlen(line)) < 0) die_errno("monitor");
    mon_read_prompt(30);
}

/* Keep reading the serial line while time passes, so QEMU never waits on us. */
static void pump_for(double s)
{
    double end = now() + s;
    while (now() < end) vm_pump(&vm, end - now() < 0.05 ? end - now() : 0.05);
}

static char *run(const char *cmd, double t)
{
    int st;
    return ditto_run(&vm, cmd, t, &st);
}

/* ---- what dwin and dwl report ---- */

struct row {
    char who[16], name[48];
    unsigned long n, mean, med, p90, max;
};

static struct row rows[64];
static int nrows;

static double collected_at, phase_wall;

/* Ask dwin and dwl for their reports (SIGUSR1), and collect them; the
 * time since the last collect is phase_wall. */
static void collect(void)
{
    nrows = 0;
    double t = now();
    phase_wall = collected_at ? t - collected_at : 0;
    collected_at = t;
    free(run("kill -USR1 $DWIN_PID $DWL_PID", 10));
    pump_for(1.5);
    char *out = run("cat /tmp/dwin.stats /tmp/dwl.stats; : > /tmp/dwin.stats; : > /tmp/dwl.stats", 20);
    for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n")) {
        struct row r;
        char who[16];
        if (sscanf(l, "%15[a-z]-report %47s n=%lu mean=%lu med=%lu p90=%lu max=%lu", who, r.name, &r.n, &r.mean, &r.med,
                   &r.p90, &r.max) == 7 &&
            nrows < 64) {
            snprintf(r.who, sizeof r.who, "%s", who);
            rows[nrows++] = r;
        } else if (strstr(l, "-report events") || strstr(l, "dwl-surface") || strstr(l, "dwl-opaque"))
            printf("      %s\n", l);
    }
    free(out);
}

static const struct row *find_row(const char *who, const char *name)
{
    for (int i = 0; i < nrows; i++)
        if (!strcmp(rows[i].who, who) && !strcmp(rows[i].name, name)) return &rows[i];
    return NULL;
}

static void show(const char *who, const char *name, const char *label)
{
    const struct row *r = find_row(who, name);
    if (!r || !r->n) {
        printf("      %-34s (none)\n", label);
        return;
    }
    printf("      %-34s n=%-6lu med %-8lu mean %-8lu p90 %-8lu max %lu\n", label, r->n, r->med, r->mean, r->p90, r->max);
}

/* ---- CPU use, from /proc ---- */

struct cpu {
    unsigned long busy, idle;
    unsigned long proc[8];          /* by group, in clock ticks */
};

static const char *const groups[] = {"dwin", "dwl", "wlbench", "firefox", "other"};
#define NGROUPS 5

static int group_of(const char *comm)
{
    if (!strcmp(comm, "dwin")) return 0;
    if (!strcmp(comm, "dwl")) return 1;
    if (!strcmp(comm, "wlbench")) return 2;
    /* Firefox's processes: firefox, firefox-bin, "Web Content", "Isolated Web Co", ... */
    if (strstr(comm, "firefox") || strstr(comm, "Web ") || strstr(comm, "Socket") || strstr(comm, "Privileged") ||
        strstr(comm, "RDD") || strstr(comm, "Utility") || strstr(comm, "WebExtensions") || strstr(comm, "GPU"))
        return 3;
    return 4;
}

static struct cpu cpu_now(void)
{
    struct cpu c = {0};
    char *out = run("head -n 1 /proc/stat; cat /proc/*/stat 2>/dev/null", 20);
    for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n")) {
        unsigned long u, n, s, i;
        if (sscanf(l, "cpu %lu %lu %lu %lu", &u, &n, &s, &i) == 4) {
            c.busy = u + n + s;
            c.idle = i;
            continue;
        }
        char *open = strchr(l, '('), *close = strrchr(l, ')');
        if (!open || !close || close < open) continue;
        char comm[64];
        snprintf(comm, sizeof comm, "%.*s", (int)(close - open - 1), open + 1);
        /* after ") ": state ppid pgrp sid tty tpgid flags minflt cminflt majflt cmajflt utime stime */
        unsigned long f[13];
        if (sscanf(close + 2, "%*c %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu", &f[0], &f[1], &f[2], &f[3], &f[4],
                   &f[5], &f[6], &f[7], &f[8], &f[9], &f[10], &f[11]) == 12)
            c.proc[group_of(comm)] += f[10] + f[11];
    }
    free(out);
    return c;
}

static void show_cpu(struct cpu a, struct cpu b, double wall)
{
    unsigned long busy = b.busy - a.busy, idle = b.idle - a.idle, all = busy + idle;
    printf("      CPU busy %.0f%% of all CPUs", all ? 100.0 * busy / all : 0.0);
    for (int g = 0; g < NGROUPS; g++) {
        long d = (long)(b.proc[g] - a.proc[g]);
        if (d > 0) printf(", %s %.0f%%", groups[g], 100.0 * d / 100.0 / wall);   /* of one CPU */
    }
    printf(" (per process: of one CPU)\n");
}

/* ---- the pointer in screen dumps ---- */

static const char *const arrow[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ",
    "X....X      ", "X.....X     ", "X......X    ", "X.......X   ", "X........X  ",
    "X.........X ", "X......XXXXX", "X...X..X    ", "X..XX..X    ", "X.X  X..X   ",
    "XX   X..X   ", "X     X..X  ", "      X..X  ", "       XX   ",
};
static const char *const ibeam[] = {
    "XXX XXX", "X..X..X", "XXX.XXX", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ",
    "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "  X.X  ", "XXX.XXX", "X..X..X", "XXX XXX",
};
static const char *const hand[] = {
    "    XX      ", "   X..X     ", "   X..X     ", "   X..X     ", "   X..XXX   ", "   X..X..XX ",
    "XX X..X..X.X", "X..X.......X", " X.........X", "  X........X", "  X.......X ", "   X......X ",
    "   X......X ", "    X....X  ", "    XXXXXX  ",
};
static const struct {
    const char *const *rows;
    int h, hx, hy;
} shapes[] = {{arrow, 19, 0, 0}, {ibeam, 17, 3, 8}, {hand, 15, 4, 0}};

/* Whether one of dwin's pointers is whole at (x, y) of a P6 screen dump. */
static bool pointer_in(const char *ppm, int x, int y)
{
    size_t len;
    uint8_t *d = try_read_file(ppm, &len);
    if (!d) return false;
    int w, h, maxv, off = 0;
    if (sscanf((char *)d, "P6 %d %d %d%n", &w, &h, &maxv, &off) != 3) { free(d); return false; }
    off++;
    bool found = false;
    for (int s = 0; s < 3 && !found; s++) {
        int ok = 0, all = 0;
        for (int r = 0; r < shapes[s].h; r++)
            for (int i = 0; shapes[s].rows[r][i]; i++) {
                char c = shapes[s].rows[r][i];
                if (c == ' ') continue;
                int px = x - shapes[s].hx + i, py = y - shapes[s].hy + r;
                if (px < 0 || py < 0 || px >= w || py >= h) continue;
                const uint8_t *p = d + off + ((size_t)py * w + px) * 3;
                uint8_t want = c == 'X' ? 0 : 255;
                all++;
                if (p[0] == want && p[1] == want && p[2] == want) ok++;
            }
        found = all && ok == all;
    }
    free(d);
    return found;
}

/* How many of dwin's pointers a screen dump shows anywhere: more than one
 * would be a program's own cursor drawn next to dwin's. */
static int pointers_on_screen(const char *ppm)
{
    size_t len;
    uint8_t *d = try_read_file(ppm, &len);
    if (!d) return -1;
    int w, h, maxv, off = 0;
    if (sscanf((char *)d, "P6 %d %d %d%n", &w, &h, &maxv, &off) != 3) { free(d); return -1; }
    off++;
    int found = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int s = 0; s < 3; s++) {
                bool all = true;
                int px_n = 0;
                for (int r = 0; r < shapes[s].h && all; r++)
                    for (int i = 0; shapes[s].rows[r][i] && all; i++) {
                        char c = shapes[s].rows[r][i];
                        if (c == ' ') continue;
                        int px = x + i, py = y + r;
                        if (px >= w || py >= h) { all = false; break; }
                        const uint8_t *p = d + off + ((size_t)py * w + px) * 3;
                        uint8_t want = c == 'X' ? 0 : 255;
                        all = p[0] == want && p[1] == want && p[2] == want;
                        px_n++;
                    }
                if (all && px_n) found++;
            }
    free(d);
    return found;
}

/* The pointer, where dwin says it is (DWIN_DEBUG). */
static void pointer_at(int *x, int *y)
{
    char *out = run("tail -n 1 /tmp/dwin.debug", 10);
    *x = *y = -1;
    char *p = strstr(out, "dwin: pointer ");
    if (p) sscanf(p, "dwin: pointer %d %d", x, y);
    free(out);
}

/* Screen dumps with the pointer parked at its place: how many show it whole. */
static void shots(const char *what)
{
    mon_cmd("mouse_move 1 0");
    mon_cmd("mouse_move -1 0");
    pump_for(0.5);
    int x, y;
    pointer_at(&x, &y);
    int whole = 0;
    char *ppm = xasprintf("%s/shot.ppm", tmp);
    for (int i = 0; i < nshots; i++) {
        unlink(ppm);
        mon_cmd("screendump %s", ppm);
        struct stat st;
        for (int k = 0; k < 100 && (stat(ppm, &st) || st.st_size < 1024 * 768 * 3); k++) sleep_s(0.01);
        if (pointer_in(ppm, x, y)) whole++;
        else {                              /* kept, to look at */
            char *keep = xasprintf("%s/missing-%s-%d.ppm", tmp, what, i);
            rename(ppm, keep);
            free(keep);
        }
        pump_for(0.07);
    }
    printf("      pointer whole in %d of %d screen dumps (at %d,%d)\n", whole, nshots, x, y);
    mon_cmd("screendump %s", ppm);
    sleep_s(0.5);
    printf("      pointers on the last screen dump: %d (one is right; two would be a doubled cursor)\n", pointers_on_screen(ppm));
    free(ppm);
}

/* QEMU goes with us, also when a step dies. */
static void stop_vm(void) { if (vm.pid && !vm.ended) vm_close(&vm); }

/* ---- the phases ---- */

static void phase_idle(const char *title)
{
    printf("    %s: idle %.0f s\n", title, secs);
    collect();
    struct cpu a = cpu_now();
    double t0 = now();
    pump_for(secs);
    struct cpu b = cpu_now();
    double wall = now() - t0;
    collect();
    show_cpu(a, b, wall);
    show("dwl", "commit_us", "dwl commit (toplevel) us");
    show("dwl", "commit_kid_us", "dwl commit (subsurface) us");
    show("dwin", "update_us", "dwin update us");
}

static void phase_pointer(const char *title)
{
    printf("    %s: pointer moves every 16 ms, %.0f s\n", title, secs);
    collect();
    struct cpu a = cpu_now();
    double t0 = now();
    int k = 0;
    while (now() - t0 < secs) {
        /* small steps so the PS/2 scaling leaves them alone; round and round */
        static const int dx[] = {3, 3, 0, -3, -3, -3, 0, 3}, dy[] = {0, 3, 3, 3, 0, -3, -3, -3};
        mon_cmd("mouse_move %d %d", dx[k % 8], dy[k % 8]);
        k++;
        pump_for(0.016);
    }
    double wall = now() - t0;
    struct cpu b = cpu_now();
    collect();
    printf("      %d moves sent\n", k);
    show_cpu(a, b, wall);
    show("dwin", "pointer_to_screen_us", "move to screen us");
    show("dwin", "update_us", "dwin update us");
    show("dwin", "update_px", "dwin update px");
    show("dwl", "commit_us", "dwl commit (toplevel) us");
    show("dwl", "commit_kid_us", "dwl commit (subsurface) us");
}

static void phase_wheel(const char *title)
{
    printf("    %s: a wheel click every 100 ms, %.0f s\n", title, secs);
    collect();
    struct cpu a = cpu_now();
    double t0 = now();
    int k = 0;
    while (now() - t0 < secs) {
        mon_cmd("mouse_move 0 0 %d", k & 8 ? 1 : -1);
        k++;
        pump_for(0.1);
    }
    double wall = now() - t0;
    struct cpu b = cpu_now();
    collect();
    printf("      %d wheel clicks sent\n", k);
    show_cpu(a, b, wall);
    show("dwin", "wheel_to_screen_us", "wheel to screen us");
    show("dwl", "commit_us", "dwl commit (toplevel) us");
    show("dwl", "commit_kid_us", "dwl commit (subsurface) us");
    show("dwl", "commit_px", "damage px a commit");
    show("dwin", "update_us", "dwin update us");
    show("dwin", "update_px", "dwin update px");
}

static void phase_anim(const char *title)
{
    printf("    %s: animating, %.0f s\n", title, secs);
    collect();
    struct cpu a = cpu_now();
    double t0 = now();
    pump_for(secs);
    double wall = now() - t0;
    struct cpu b = cpu_now();
    collect();
    show_cpu(a, b, wall);
    const struct row *c = find_row("dwl", "commit_kid_us");
    if (c) printf("      %.1f frames a second (content commits)\n", c->n / phase_wall);
    show("dwl", "commit_kid_us", "dwl commit (subsurface) us");
    show("dwl", "commit_us", "dwl commit (toplevel) us");
    show("dwl", "commit_px", "damage px a commit");
    show("dwl", "frame_wait_us", "frame callback wait us");
    show("dwin", "damage_to_screen_us", "damage to screen us");
    show("dwin", "update_us", "dwin update us");
    show("dwin", "update_px", "dwin update px");
}

int main(int argc, char **argv)
{
    tool_name = "ffbench";
    if (argc < 4) {
        fprintf(stderr, "usage: ffbench KERNEL INITRD DISK.img [--secs N] [--shots N] [--no-firefox] [--no-synthetic] [--verify]\n");
        return 2;
    }
    bool firefox = true, synthetic = true;
    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "--secs") && i + 1 < argc) secs = atof(argv[++i]);
        else if (!strcmp(argv[i], "--shots") && i + 1 < argc) nshots = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-firefox")) firefox = false;
        else if (!strcmp(argv[i], "--verify")) verify_dwl = true;
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc) probe_file = argv[++i];
        else if (!strcmp(argv[i], "--no-synthetic")) synthetic = false;
        else die("unknown option %s", argv[i]);
    }
    tmp = make_temp_dir("ffbench");
    if (getenv("FFBENCH_KEEP")) printf("ffbench: files in %s\n", tmp);
    char *sock = xasprintf("%s/mon.sock", tmp);
    char *drive = xasprintf("file=%s,if=virtio,format=raw,snapshot=on", argv[3]);
    char *monarg = xasprintf("unix:%s,server,nowait", sock);
    const char *drives[] = {drive, NULL};
    const char *extra[] = {"-monitor", monarg, "-vga", "std", NULL};
    struct ditto_opts o = {.kernel = argv[1], .initrd = argv[2], .mem = "3072M", .drives = drives, .extra = extra,
                           .cpus = atoi(env_or("DITTO_CPUS", "4"))};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot");
    atexit(stop_vm);
    if (getenv("FFBENCH_LOG") && (vm.log = fopen(getenv("FFBENCH_LOG"), "w"))) fwrite(vm.seen.data, 1, vm.seen.len, vm.log);
    mon_open(sock);
    printf("ffbench: QEMU TCG, %d CPUs, std VGA\n", o.cpus);

    const char *setup[] = {
        "mount /dev/vda /mnt",
        "mount --bind /dev /mnt/dev",
        "mount -t proc proc /mnt/proc",
        "mount -t tmpfs tmpfs /mnt/tmp",
        ": > /mnt/tmp/.ditto-tmpfs",
        ": > /tmp/dwin.stats; : > /tmp/dwl.stats; : > /tmp/dwin.debug",
        "DWIN_STATS=/tmp/dwin.stats DWIN_DEBUG=/tmp/dwin.debug dwin > /tmp/dwin.log 2>&1 & true",
        "DWIN_PID=$!",
        "sleep 3",
        "DWL_STATS=/tmp/dwl.stats dwl /mnt/tmp/wayland-0 > /tmp/dwl.log 2>&1 & true",
        "DWL_PID=$!",
        "sleep 1",
    };
    for (size_t i = 0; i < sizeof setup / sizeof setup[0]; i++) {
        const char *cmd = setup[i];
        char *v = verify_dwl && starts_with(cmd, "DWL_STATS=") ? xasprintf("DWL_VERIFY=1 %s", cmd) : NULL;
        free(run(v ? v : cmd, 60));
        free(v);
    }

    if (synthetic) {
        printf("  wlbench (a window laid out as Firefox's)\n");
        free(run("WAYLAND_DISPLAY=/mnt/tmp/wayland-0 wlbench --wheel > /tmp/wlbench.log 2>&1 & true", 10));
        free(run("WLB_PID=$!", 10));
        pump_for(8);
        phase_idle("wlbench");
        phase_pointer("wlbench");
        phase_wheel("wlbench --wheel");
        free(run("kill $WLB_PID", 10));
        pump_for(2);
        free(run("WAYLAND_DISPLAY=/mnt/tmp/wayland-0 wlbench --anim > /tmp/wlbench.log 2>&1 & true", 10));
        free(run("WLB_PID=$!", 10));
        pump_for(8);
        phase_anim("wlbench --anim");
        printf("    wlbench --anim: screen dumps under the parked pointer\n");
        shots("anim");
        char *out = run("cat /tmp/wlbench.log | tail -n 3", 10);
        printf("      wlbench says: %s\n", out);
        free(out);
        free(run("kill $WLB_PID", 10));
        pump_for(2);
    }
    if (firefox) {
        printf("  Firefox (first-run page, left alone)\n");
        /* a long page; then Firefox as tools/dist/wl.sh starts it */
        free(run("seq 1 4000 | sed 's/.*/<p>line & of a long page, with some words to wrap<\\/p>/' > /mnt/root/long.html", 60));
        free(run("chroot /mnt /usr/bin/env -i PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin "
                 "HOME=/root LANG=C.UTF-8 TERM=xterm WAYLAND_DISPLAY=/tmp/wayland-0 XDG_RUNTIME_DIR=/tmp "
                 "GDK_BACKEND=wayland MOZ_ENABLE_WAYLAND=1 MOZ_DISABLE_CONTENT_SANDBOX=1 MOZ_DISABLE_GMP_SANDBOX=1 "
                 "MOZ_DISABLE_RDD_SANDBOX=1 MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 "
                 "firefox file:///root/long.html > /mnt/tmp/firefox.log 2>&1 & true", 30));
        double t0 = now();
        bool up = false;
        while (now() - t0 < 600 && !up) {
            pump_for(5);
            char *out = run("cat /tmp/dwl.log", 10);
            up = strstr(out, "Mozilla Firefox") != NULL;
            free(out);
        }
        if (!up) die("Firefox opened no window in 600 s");
        printf("    window after %.0f s; letting it settle 60 s\n", now() - t0);
        pump_for(60);
        if (probe_file) {
            size_t len;
            char *text = (char *)read_file(probe_file, &len);
            for (char *l = strtok(text, "\n"); l; l = strtok(NULL, "\n")) {
                if (!*l || *l == '#') continue;
                if (!strncmp(l, "@sleep ", 7)) { pump_for(atof(l + 7)); continue; }
                char *out = run(l, 120);
                printf("    $ %s\n%s\n", l, out);
                free(out);
            }
            free(text);
        }
        phase_idle("Firefox");
        phase_pointer("Firefox");
        phase_wheel("Firefox");
        printf("    Firefox: screen dumps under the parked pointer\n");
        shots("firefox");
    }
    ditto_poweroff(&vm, 30);
    if (!getenv("FFBENCH_KEEP")) remove_tree(tmp);
    return 0;
}
