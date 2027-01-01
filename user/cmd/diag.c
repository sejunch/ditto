/*
 * diag.c: ditto-diag, one text file that says why Ditto runs the way it
 * does on this computer.
 *
 * For a real PC with no serial port: run it (from the text console or a
 * terminal, with or without the window system; as root, `sudo ditto-diag`,
 * so it can open the boot USB's FAT partition), then read the file on any
 * other computer.  It goes onto the first FAT partition it can write,
 * preferring the disk Ditto booted from (on a USB stick written with dd,
 * the EFI system partition, which Windows, macOS and Linux all read), as
 * ditto-diag-YYYYMMDD-HHMMSS.txt; without one, into /root or the current
 * folder.  docs/hardware.md explains each section.
 *
 * It only reads, apart from that one file: no network (the Firefox check
 * runs Firefox in a network namespace of its own, or not at all), every
 * step time-bounded, and the framebuffer test writes back exactly the
 * pixels it read.  It takes about 30 seconds, most of it the Firefox check
 * (-q skips it).
 *
 * SPDX-License-Identifier: MIT
 */
#include "cmd.h"

#include <cpuid.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static FILE *out;

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void section(const char *name)
{
    fprintf(out, "\n==== %s ====\n", name);
    fflush(out);
    fprintf(stderr, "ditto-diag: %s\n", name);
}

/* A whole (small) file into a malloc'd string, or NULL. */
static char *slurp(const char *path, size_t max)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = 65536, len = 0;
    char *b = malloc(cap + 1);
    ssize_t r;
    while (b && len < max && (r = read(fd, b + len, cap - len)) > 0) {
        len += (size_t)r;
        if (len == cap && cap < max) {
            char *nb = realloc(b, (cap *= 2) + 1);
            if (!nb) break;
            b = nb;
        }
    }
    close(fd);
    if (b) b[len] = 0;
    return b;
}

static void put_file(const char *path)
{
    char *s = slurp(path, 4 << 20);
    fprintf(out, "--- %s\n", path);
    if (!s) { fprintf(out, "(cannot read: %s)\n", strerror(errno)); return; }
    fputs(s, out);
    if (*s && s[strlen(s) - 1] != '\n') fputc('\n', out);
    free(s);
}

/* ---- the processor ---- */

static void cpu_section(void)
{
    section("CPU");
    unsigned a, b, c, d, max_ext = 0;
    if (__get_cpuid(0x80000000, &max_ext, &b, &c, &d)) {
        if (max_ext >= 0x80000007 && __get_cpuid(0x80000007, &a, &b, &c, &d))
            fprintf(out, "cpuid 8000_0007 edx %#x: hw_pstate %d cpb(boost) %d invariant_tsc %d\n", d, !!(d & 0x80),
                    !!(d & 0x200), !!(d & 0x100));
        if (max_ext >= 0x80000008 && __get_cpuid(0x80000008, &a, &b, &c, &d))
            fprintf(out, "cpuid 8000_0008 ebx %#x: amd_cppc %d; ecx threads-1 %u\n", b, !!(b & (1u << 27)), c & 0xff);
    }
    if (__get_cpuid(6, &a, &b, &c, &d))
        fprintf(out, "cpuid 6 eax %#x ecx %#x: aperf/mperf %d intel_hwp %d hwp_epp %d\n", a, c, !!(c & 1),
                !!(a & 0x80), !!(a & 0x400));
    fprintf(out, "(_CPC/_PSS: Ditto has no AML interpreter; CPPC above is the MSR interface amd-pstate uses)\n");
    put_file("/proc/ditto/cpu");
    put_file("/proc/ditto/smp");
    /* /proc/cpuinfo's first processor only: the rest repeat it. */
    char *ci = slurp("/proc/cpuinfo", 1 << 20);
    if (ci) {
        char *end = strstr(ci, "\n\n");
        if (end) end[1] = 0;
        fprintf(out, "--- /proc/cpuinfo (first CPU)\n%s", ci);
        free(ci);
    }
}

/* ---- PCI: which network chips this is ---- */

static const struct { unsigned vendor, device; const char *name; } net_chips[] = {
    { 0x10ec, 0x8168, "Realtek RTL8111/8168 Gigabit Ethernet (r8169)" },
    { 0x10ec, 0x8125, "Realtek RTL8125 2.5GbE (r8169)" },
    { 0x10ec, 0x8136, "Realtek RTL810x Fast Ethernet (r8169)" },
    { 0x10ec, 0x8161, "Realtek RTL8111 Gigabit Ethernet (r8169)" },
    { 0x10ec, 0xc852, "Realtek RTL8852CE Wi-Fi 6E (rtw89)" },
    { 0x10ec, 0xb852, "Realtek RTL8852BE Wi-Fi 6 (rtw89)" },
    { 0x10ec, 0x8852, "Realtek RTL8852AE Wi-Fi 6 (rtw89)" },
    { 0x10ec, 0xc822, "Realtek RTL8822CE Wi-Fi 5 (rtw88)" },
    { 0x10ec, 0xb821, "Realtek RTL8821CE Wi-Fi 5 (rtw88)" },
    { 0x8086, 0x2723, "Intel Wi-Fi 6 AX200 (iwlwifi)" },
    { 0x8086, 0x2725, "Intel Wi-Fi 6E AX210/AX211 (iwlwifi)" },
    { 0x8086, 0x272b, "Intel Wi-Fi 7 BE200 (iwlwifi)" },
    { 0x8086, 0x51f0, "Intel Wi-Fi 6E AX211 CNVi (iwlwifi)" },
    { 0x8086, 0x7af0, "Intel Wi-Fi 6E AX211 CNVi (iwlwifi)" },
    { 0x8086, 0x15f3, "Intel I225-V 2.5GbE (igc)" },
    { 0x8086, 0x125c, "Intel I226-V 2.5GbE (igc)" },
    { 0x8086, 0x15bc, "Intel I219-V Ethernet (e1000e)" },
    { 0x14c3, 0x7961, "MediaTek MT7921 Wi-Fi 6 (mt7921e)" },
    { 0x14c3, 0x0608, "MediaTek MT7921K (RZ608) Wi-Fi 6E (mt7921e)" },
    { 0x14c3, 0x0616, "MediaTek MT7922 (RZ616) Wi-Fi 6E (mt7921e)" },
    { 0x14c3, 0x7922, "MediaTek MT7922 Wi-Fi 6E (mt7921e)" },
    { 0x14c3, 0x7925, "MediaTek MT7925 Wi-Fi 7 (mt7925e)" },
    { 0x17cb, 0x1103, "Qualcomm QCA6390/WCN6855 Wi-Fi 6/6E (ath11k)" },
    { 0x17cb, 0x1107, "Qualcomm WCN7850 Wi-Fi 7 (ath12k)" },
    { 0x168c, 0x003e, "Qualcomm Atheros QCA6174 Wi-Fi 5 (ath10k)" },
    { 0x14e4, 0x43a0, "Broadcom BCM4360 Wi-Fi (wl)" },
};

static void pci_section(void)
{
    section("PCI");
    put_file("/proc/ditto/pci");
    char *s = slurp("/proc/ditto/pci", 1 << 20);
    if (!s) return;
    fprintf(out, "--- network chips recognised\n");
    int found = 0;
    for (char *p = s; *p; p++) {
        unsigned v, dv;
        if (sscanf(p, "%4x:%4x", &v, &dv) != 2 || (p > s && p[-1] != ' ' && p[-1] != '\n' && p[-1] != '['))
            continue;
        for (size_t i = 0; i < sizeof net_chips / sizeof net_chips[0]; i++)
            if (net_chips[i].vendor == v && net_chips[i].device == dv) {
                fprintf(out, "%04x:%04x %s\n", v, dv, net_chips[i].name);
                found++;
            }
    }
    if (!found) fprintf(out, "(none from the table; see the PCI list above, class 02xx is network)\n");
    free(s);
}

/* ---- the screen ---- */

static void fb_section(void)
{
    section("Framebuffer");
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { fprintf(out, "/dev/fb0: %s\n", strerror(errno)); return; }
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &x) < 0) {
        fprintf(out, "fb ioctl: %s\n", strerror(errno));
        close(fd);
        return;
    }
    size_t len = (size_t)x.line_length * v.yres;
    fprintf(out, "%ux%u %u bpp, stride %u, phys %#lx, %zu bytes\n", v.xres, v.yres, v.bits_per_pixel, x.line_length,
            (unsigned long)x.smem_start, len);
    uint8_t *fb = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    uint8_t *ram = malloc(len);
    if (fb == MAP_FAILED || !ram) {
        fprintf(out, "mmap: %s\n", strerror(errno));
        close(fd);
        free(ram);
        return;
    }
    /* Reading the screen back is what a compositor must never do (it is
     * uncached even when writes combine); writing it is a present.  The
     * pixels written are the ones just read, so the screen does not change. */
    double best_r = 1e9, best_w = 1e9;
    for (int i = 0; i < 3; i++) {
        double t0 = now_s();
        memcpy(ram, fb, len);
        double t1 = now_s();
        memcpy(fb, ram, len);
        double t2 = now_s();
        if (t1 - t0 < best_r) best_r = t1 - t0;
        if (t2 - t1 < best_w) best_w = t2 - t1;
    }
    double mb = (double)len / 1e6;
    fprintf(out, "full-frame write (a dwin present): %.2f ms = %.0f MB/s  (write-combining: well over 1000 MB/s)\n",
            best_w * 1e3, mb / best_w);
    fprintf(out, "full-frame read-back: %.2f ms = %.0f MB/s  (slow is normal; only matters if something reads it)\n",
            best_r * 1e3, mb / best_r);
    fprintf(out, "frames per second the copy alone allows: %.0f\n", 1.0 / best_w);
    munmap(fb, len);
    free(ram);
    close(fd);
}

/* ---- disks ---- */

/* "/dev/sdb2" -> "/dev/sdb", "/dev/nvme0n1p2" -> "/dev/nvme0n1". */
static void whole_disk(const char *part, char *dst, size_t n)
{
    snprintf(dst, n, "%s", part);
    size_t l = strlen(dst);
    while (l && dst[l - 1] >= '0' && dst[l - 1] <= '9') dst[--l] = 0;
    if (l > 1 && dst[l - 1] == 'p' && dst[l - 2] >= '0' && dst[l - 2] <= '9') dst[--l] = 0;
    if (!l) snprintf(dst, n, "%s", part);
}

static char root_dev[128];

static void find_root_dev(void)
{
    char *m = slurp("/proc/self/mounts", 1 << 20);
    if (!m) return;
    for (char *line = strtok(m, "\n"); line; line = strtok(NULL, "\n")) {
        char dev[128], mnt[256];
        if (sscanf(line, "%127s %255s", dev, mnt) == 2 && !strcmp(mnt, "/") && !strncmp(dev, "/dev/", 5))
            snprintf(root_dev, sizeof root_dev, "%s", dev);
    }
    free(m);
}

static void read_speed(const char *dev)
{
    int fd = open(dev, O_RDONLY | O_CLOEXEC | O_DIRECT);
    bool direct = fd >= 0;
    if (fd < 0) fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { fprintf(out, "%s: %s\n", dev, strerror(errno)); return; }
    off_t size = lseek(fd, 0, SEEK_END);
    /* From the middle of the disk, which nothing has read yet. */
    off_t at = size > (256 << 20) ? (size / 2) & ~((off_t)(1 << 20) - 1) : 0;
    size_t blk = 1 << 20, want = 64u << 20;
    void *buf = NULL;
    if (posix_memalign(&buf, 4096, blk)) { close(fd); return; }
    double t0 = now_s();
    size_t got = 0;
    while (got < want && now_s() - t0 < 20) {
        ssize_t r = pread(fd, buf, blk, at + (off_t)got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    double t1 = now_s();
    fprintf(out, "%s: %zu MiB in 1 MiB reads at %ld MiB: %.1f MB/s%s\n", dev, got >> 20, (long)(at >> 20),
            got / 1e6 / (t1 - t0), direct ? " (O_DIRECT)" : "");
    /* Small reads: what a program loading page by page sees. */
    off_t at2 = at + (off_t)want + (16 << 20);
    got = 0;
    int n = 0;
    t0 = now_s();
    while (n < 1024 && now_s() - t0 < 10) {
        ssize_t r = pread(fd, buf, 4096, at2 + (off_t)n * 65536);
        if (r <= 0) break;
        got += (size_t)r;
        n++;
    }
    t1 = now_s();
    if (n) fprintf(out, "%s: %d scattered 4 KiB reads: %.2f ms each\n", dev, n, (t1 - t0) * 1e3 / n);
    free(buf);
    close(fd);
}

static void disk_section(void)
{
    section("Storage");
    put_file("/proc/ditto/disks");
    put_file("/proc/partitions");
    put_file("/proc/self/mounts");
    find_root_dev();
    fprintf(out, "root device: %s\n", root_dev[0] ? root_dev : "(not a disk: the root is in memory)");
    char disk[128];
    if (root_dev[0]) {
        whole_disk(root_dev, disk, sizeof disk);
        read_speed(disk);
    }
    fprintf(out, "USB transport: bulk-only (BOT), one command at a time (queue depth 1); UAS is not used.\n"
                 "The kernel log's usb_storage lines give the transfer size per command.\n");
}

/* ---- interrupts and CPU users over a few seconds ---- */

struct irqrow { int vec; unsigned long long per_cpu[64]; int ncpu; char rest[96]; };

static int read_irqs(struct irqrow *rows, int max)
{
    char *s = slurp("/proc/interrupts", 1 << 20);
    if (!s) return 0;
    int n = 0;
    char *save;
    for (char *line = strtok_r(s, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        char *p = line, *e;
        long v = strtol(p, &e, 10);
        if (e == p || *e != ':') continue;
        struct irqrow *r = &rows[n++];
        r->vec = (int)v;
        r->ncpu = 0;
        p = e + 1;
        for (;;) {
            while (*p == ' ') p++;
            if (*p < '0' || *p > '9' || r->ncpu >= 64) break;
            r->per_cpu[r->ncpu++] = strtoull(p, &e, 10);
            p = e;
        }
        snprintf(r->rest, sizeof r->rest, "%s", p);
    }
    free(s);
    return n;
}

struct pstat { int pid; char comm[32]; unsigned long long t; };

static int read_procs(struct pstat *ps, int max)
{
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/%.40s/stat", e->d_name);
        char *s = slurp(path, 4096);
        if (!s) continue;
        char *l = strchr(s, '('), *r = strrchr(s, ')');
        unsigned long long ut = 0, st = 0;
        if (l && r && r > l) {
            struct pstat *p = &ps[n];
            p->pid = atoi(s);
            snprintf(p->comm, sizeof p->comm, "%.*s", (int)(r - l - 1), l + 1);
            /* after ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime */
            if (sscanf(r + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) == 2) {
                p->t = ut + st;
                n++;
            }
        }
        free(s);
    }
    closedir(d);
    return n;
}

static void load_section(void)
{
    section("Interrupts, timer and load (3 seconds)");
    static struct irqrow a[256], b[256];
    static struct pstat pa[1024], pb[1024];
    int na = read_irqs(a, 256), npa = read_procs(pa, 1024);
    double t0 = now_s();
    sleep(3);
    int nb = read_irqs(b, 256), npb = read_procs(pb, 1024);
    double dt = now_s() - t0;
    put_file("/proc/interrupts");
    fprintf(out, "--- per second over %.1f s (a storm is thousands per second on a device vector)\n", dt);
    for (int i = 0; i < nb; i++) {
        const struct irqrow *y = &b[i], *x = NULL;
        for (int j = 0; j < na; j++)
            if (a[j].vec == y->vec) x = &a[j];
        unsigned long long tot = 0;
        char per[512];
        size_t pl = 0;
        per[0] = 0;
        for (int c = 0; c < y->ncpu; c++) {
            unsigned long long dv = y->per_cpu[c] - (x && c < x->ncpu ? x->per_cpu[c] : 0);
            tot += dv;
            if (pl < sizeof per - 16) pl += (size_t)snprintf(per + pl, sizeof per - pl, " %llu", dv);
        }
        if (!tot) continue;
        double rate = tot / dt;
        fprintf(out, "%3d: %8.0f/s %s  [per CPU:%s]%s\n", y->vec, rate, y->rest, per,
                rate > 5000 && !strstr(y->rest, "timer") ? "  <-- STORM?" : "");
    }
    put_file("/proc/loadavg");
    long hz = sysconf(_SC_CLK_TCK);
    fprintf(out, "--- busiest processes over the same %.1f s (%% of one CPU)\n", dt);
    for (int round = 0; round < 10; round++) {
        int best = -1;
        unsigned long long bd = 0;
        for (int i = 0; i < npb; i++) {
            if (pb[i].pid < 0) continue;
            unsigned long long before = 0;
            for (int j = 0; j < npa; j++)
                if (pa[j].pid == pb[i].pid) before = pa[j].t;
            unsigned long long d = pb[i].t - before;
            if (d > bd) { bd = d; best = i; }
        }
        if (best < 0) break;
        fprintf(out, "%6d %-24s %5.1f%%\n", pb[best].pid, pb[best].comm, 100.0 * bd / hz / dt);
        pb[best].pid = -1;
    }
}

/* ---- Firefox ---- */

static void firefox_section(bool run)
{
    section("Firefox");
    const char *ff = NULL;
    const char *cands[] = { "/opt/firefox/firefox", "/usr/bin/firefox", "/usr/lib/firefox/firefox" };
    for (size_t i = 0; i < 3 && !ff; i++) {
        struct stat st;
        if (stat(cands[i], &st) == 0) {
            fprintf(out, "%s: %lld bytes, mode %o\n", cands[i], (long long)st.st_size, st.st_mode & 07777);
            ff = cands[i];
        } else {
            fprintf(out, "%s: %s\n", cands[i], strerror(errno));
        }
    }
    const char *libs[] = { "/opt/firefox/libxul.so", "/usr/lib/firefox/libxul.so" };
    for (size_t i = 0; i < 2; i++) {
        struct stat st;
        if (stat(libs[i], &st) == 0) fprintf(out, "%s: %lld bytes\n", libs[i], (long long)st.st_size);
    }
    /* The logs the launcher leaves (linux-run: /tmp/NAME-UID.log). */
    DIR *d = opendir("/tmp");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (strncmp(e->d_name, "firefox", 7) || !strstr(e->d_name, ".log")) continue;
        char path[300];
        snprintf(path, sizeof path, "/tmp/%s", e->d_name);
        char *s = slurp(path, 8 << 20);
        if (!s) continue;
        size_t l = strlen(s);
        fprintf(out, "--- last 4 KiB of %s\n%s\n", path, l > 4096 ? s + l - 4096 : s);
        free(s);
    }
    if (d) closedir(d);
    if (!ff) { fprintf(out, "Firefox is not on this root.\n"); return; }
    if (!run) { fprintf(out, "(start check skipped: -q)\n"); return; }
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return;
    double t0 = now_s();
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        /* No network for the check: a namespace of its own, or no check. */
        if (unshare(CLONE_NEWNET) < 0) {
            dprintf(pfd[1], "ditto-diag: no network namespace (%s); Firefox not started\n", strerror(errno));
            _exit(125);
        }
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        setenv("MOZ_HEADLESS", "1", 1);
        char prof[] = "/tmp/ditto-diag-ff-XXXXXX";
        if (!mkdtemp(prof)) _exit(126);
        execl("/bin/sh", "sh", "/lib/ditto/linux-run", ff, "--headless", "--no-remote", "--profile", prof,
              "--screenshot", "/tmp/ditto-diag-ff.png", "about:blank", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    char tail[8192];
    size_t tl = 0;
    int status = -1;
    bool done = false;
    while (now_s() - t0 < 25) {
        struct pollfd p = { pfd[0], POLLIN, 0 };
        if (poll(&p, 1, 200) > 0) {
            char buf[2048];
            ssize_t r = read(pfd[0], buf, sizeof buf);
            if (r > 0) {
                if (tl + (size_t)r > sizeof tail) {
                    size_t drop = tl + (size_t)r - sizeof tail;
                    memmove(tail, tail + drop, tl - drop);
                    tl -= drop;
                }
                memcpy(tail + tl, buf, (size_t)r);
                tl += (size_t)r;
            }
        }
        if (waitpid(pid, &status, WNOHANG) == pid) { done = true; break; }
    }
    if (!done) {
        kill(-pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    close(pfd[0]);
    double t = now_s() - t0;
    if (!done) fprintf(out, "headless start: still running after %.0f s, stopped\n", t);
    else if (WIFEXITED(status)) fprintf(out, "headless start: exit %d after %.1f s\n", WEXITSTATUS(status), t);
    else if (WIFSIGNALED(status)) fprintf(out, "headless start: killed by signal %d after %.1f s\n", WTERMSIG(status), t);
    struct stat st;
    fprintf(out, "screenshot written: %s\n", stat("/tmp/ditto-diag-ff.png", &st) == 0 ? "yes" : "no");
    fprintf(out, "--- its output (last %zu bytes)\n%.*s\n", tl, (int)tl, tail);
}

/* ---- where the file goes ---- */

static char mnt_dir[] = "/tmp/ditto-diag-mnt";
static bool mounted;

/* The first writable FAT (vfat or exFAT) partition, the boot disk's
 * first: an already mounted one, else one mounted here for the moment. */
static bool pick_dir(char *dir, size_t n)
{
    char *m = slurp("/proc/self/mounts", 1 << 20);
    if (m) {
        char *save;
        for (char *line = strtok_r(m, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char dev[128], mnt[256], type[32], opts[256];
            if (sscanf(line, "%127s %255s %31s %255s", dev, mnt, type, opts) == 4 &&
                (!strcmp(type, "vfat") || !strcmp(type, "exfat")) && strncmp(opts, "ro", 2) &&
                access(mnt, W_OK) == 0) {
                snprintf(dir, n, "%s", mnt);
                free(m);
                return true;
            }
        }
        free(m);
    }
    if (geteuid() != 0) return false;
    char disk[128] = "";
    if (root_dev[0]) whole_disk(root_dev, disk, sizeof disk);
    char *p = slurp("/proc/partitions", 1 << 20);
    if (!p) return false;
    mkdir(mnt_dir, 0700);
    for (int pass = 0; pass < 2 && !mounted; pass++) {
        char *copy = strdup(p), *save;
        for (char *line = strtok_r(copy, "\n", &save); line && !mounted; line = strtok_r(NULL, "\n", &save)) {
            unsigned maj, min;
            unsigned long long blocks;
            char name[64], dev[80];
            if (sscanf(line, "%u %u %llu %63s", &maj, &min, &blocks, name) != 4) continue;
            snprintf(dev, sizeof dev, "/dev/%s", name);
            /* pass 0: partitions of the boot disk; pass 1: any */
            bool boot = disk[0] && !strncmp(dev, disk, strlen(disk)) && strcmp(dev, disk);
            if ((pass == 0) != boot) continue;
            if (mount(dev, mnt_dir, "vfat", 0, NULL) == 0 || mount(dev, mnt_dir, "exfat", 0, NULL) == 0) {
                mounted = true;
                fprintf(stderr, "ditto-diag: %s mounted for the report\n", dev);
            }
        }
        free(copy);
    }
    free(p);
    if (mounted) snprintf(dir, n, "%s", mnt_dir);
    return mounted;
}

static int diag_main(int argc, char **argv)
{
    bool run_ff = true;
    const char *force = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-q")) run_ff = false;
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) force = argv[++i];
        else diex(2, "%s", TR("쓰는 법: ditto-diag [-q] [-o 폴더]", "usage: ditto-diag [-q] [-o dir]"));
    }
    find_root_dev();
    char dir[300] = "";
    if (force) snprintf(dir, sizeof dir, "%s", force);
    else if (!pick_dir(dir, sizeof dir)) {
        const char *home = getenv("HOME");
        if (access("/root", W_OK) == 0) snprintf(dir, sizeof dir, "/root");
        else if (home && access(home, W_OK) == 0) snprintf(dir, sizeof dir, "%s", home);
        else snprintf(dir, sizeof dir, ".");
    }
    time_t tt = time(NULL);
    struct tm tm;
    localtime_r(&tt, &tm);
    char name[64], path[400];
    strftime(name, sizeof name, "ditto-diag-%Y%m%d-%H%M%S.txt", &tm);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    out = fopen(path, "w");
    if (!out) diee(1, "%s", path);
    fprintf(out, "ditto-diag report, %s", asctime(&tm));
    section("Version and command line");
    put_file("/proc/ditto/version");
    put_file("/etc/ditto-release");
    put_file("/proc/version");
    put_file("/proc/cmdline");
    put_file("/proc/uptime");
    section("Memory");
    put_file("/proc/meminfo");
    cpu_section();
    pci_section();
    fb_section();
    disk_section();
    load_section();
    firefox_section(run_ff);
    section("Kernel log");
    int size = klogctl(10, NULL, 0);
    if (size < (1 << 20)) size = 1 << 20;
    char *log = malloc((size_t)size);
    int n = log ? klogctl(3, log, size) : -1;
    if (n > 0) fwrite(log, 1, (size_t)n, out);
    else fprintf(out, "(klogctl: %s)\n", strerror(errno));
    free(log);
    fprintf(out, "\n==== end ====\n");
    bool ok = fflush(out) == 0 && fsync(fileno(out)) == 0;
    ok = fclose(out) == 0 && ok;
    sync();
    if (mounted) umount(mnt_dir);
    const char *shown = mounted ? TR("부팅 USB(FAT 파티션) 맨 위", "the boot USB's FAT partition, top folder") : dir;
    printf(TR("보고서: %s (%s)%s\n", "report: %s (%s)%s\n"), name, shown,
           ok ? "" : TR(" — 쓰기 실패", " — write failed"));
    return ok ? 0 : 1;
}

const struct command diag_commands[] = {
    { "ditto-diag", diag_main, "[-q] [-o 폴더]",
      "이 컴퓨터에서 Ditto가 왜 느린지, 왜 안 되는지 볼 수 있게 보고서 파일 하나를 씁니다:\n"
      "버전, 커널 로그, CPU와 실제 속도, PCI(유선·무선 랜 칩), 화면 복사 속도, USB 읽기 속도,\n"
      "인터럽트, 바쁜 프로세스, Firefox 시험. 부팅 USB의 FAT 파티션에 쓰므로(sudo로 실행)\n"
      "다른 컴퓨터에서 바로 읽을 수 있습니다. 30초쯤 걸립니다.\n"
      "  -q  Firefox 시험을 건너뜁니다\n"
      "  -o  이 폴더에 씁니다",
      "Write one report file about this computer and how Ditto runs on it (version, kernel log,\n"
      "CPU and its real speed, PCI, screen copy speed, USB read speed, interrupts, Firefox check)\n"
      "onto the boot USB's FAT partition (run with sudo). About 30 seconds.\n"
      "  -q  skip the Firefox check\n"
      "  -o  write into this folder" },
    { NULL, NULL, NULL, NULL, NULL },
};
