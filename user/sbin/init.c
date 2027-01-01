/*
 * init.c: Ditto's PID 1.
 *
 *   0. finds Ditto's root on the disk and makes it "/" (pivot_root), the
 *      boot image it was started from staying at /run/ditto/system; or
 *      keeps the image as the root (see "the root on the disk" below)
 *   1. names the machine from /etc/hostname
 *   2. shows the banner and /etc/motd, and what became of the root
 *   3. runs /etc/rc, if there is one, and waits for it
 *   4. starts /bin/login on the console in a session of its own (the
 *      auto-login user's login shell, fish, or a name and password), and
 *      starts a new one whenever it ends
 *   5. collects every orphan that ends (they all become init's children)
 *   6. on SIGTERM or SIGINT reboots, on SIGUSR2 powers off, on SIGUSR1
 *      halts: it asks every process to end (SIGTERM), waits a little,
 *      ends the rest (SIGKILL), writes the disks out and calls reboot()
 *
 * The reboot, poweroff and halt commands send those signals; so does a
 * plain "kill -TERM 1".  Signals are blocked except inside sigsuspend(),
 * so none can slip in between checking the flags and going to sleep.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../lib/ko.h"
#include "rootsetup.h"

#define TR(ko, en) (lang_is_korean() ? (ko) : (en))

/* Ditto's own commands that must win first, then the Linux programs'
 * (GNU's ls, grep...), then the rest of Ditto's (docs/filesystems.md). */
#define DITTO_PATH "/usr/local/sbin:/usr/local/bin:/usr/lib/ditto/first:/usr/sbin:/usr/bin:/sbin:/bin:/usr/lib/ditto/bin"

static const char *console = "/dev/console";
/* Ditto's shell (dsh), for the boot scripts */
#define DSH "/usr/lib/ditto/bin/dsh"

static volatile sig_atomic_t want;     /* 0, or RB_AUTOBOOT / RB_POWER_OFF / RB_HALT_SYSTEM */
static volatile sig_atomic_t got_child;

static void on_signal(int sig)
{
    if (sig == SIGCHLD) {
        got_child = 1;
        return;
    }
    if (want) return;           /* the first request wins */
    if (sig == SIGUSR2) want = (int)RB_POWER_OFF;
    else if (sig == SIGUSR1) want = (int)RB_HALT_SYSTEM;
    else want = (int)RB_AUTOBOOT;
}

/* Messages go straight to the console: init has no terminal of its own. */
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof buf) n = sizeof buf - 1;
    int fd = open(console, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) fd = 2;
    write(fd, buf, (size_t)n);
    if (fd != 2) close(fd);
}

static void cat_to_console(const char *path)
{
    int in = open(path, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    int out = open(console, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    char buf[1024];
    ssize_t n;
    while (out >= 0 && (n = read(in, buf, sizeof buf)) > 0) write(out, buf, (size_t)n);
    close(in);
    if (out >= 0) close(out);
}

static void set_hostname(void)
{
    char name[65] = "ditto";
    int fd = open("/etc/hostname", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, name, sizeof name - 1);
        close(fd);
        if (n > 0) {
            name[n] = 0;
            name[strcspn(name, " \t\r\n")] = 0;
        }
        if (!name[0]) strcpy(name, "ditto");
    }
    if (sethostname(name, strlen(name)) < 0) say("init: sethostname: %s\n", ko_strerror(errno));
}

static void banner(void)
{
    say("\n\033[1mDitto OS\033[0m — %s\n\n", TR("모든 실행을 다시 돌릴 수 있는 운영체제", "an OS where every run can be replayed"));
    cat_to_console("/etc/motd");
}

/* Children get the default signal handling and an empty mask back. */
static void child_reset(void)
{
    struct sigaction sa = { .sa_handler = SIG_DFL };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

/* Become a session leader with the console as controlling terminal. */
static void take_console(void)
{
    setsid();
    int fd = open(console, O_RDWR);
    if (fd < 0) _exit(1);
    ioctl(fd, TIOCSCTTY, 0);
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2) close(fd);
}


/* ---- the root on the disk ---- */

/*
 * Stage one: the kernel starts this program from the initramfs, which is
 * only the boot image.  Before anything else it looks for Ditto's root on
 * a disk (partition 2 of a disk whose partition 1 is Ditto's boot
 * partition, type 0xDA, holding a Ditto root or the old Linux programs'
 * partition), checks it, mounts it, gets it ready (rootsetup.h) and makes
 * it "/" with pivot_root; the image stays at /run/ditto/system.  Then the
 * same process goes on as init in the new root: there is no second
 * program to exec, so nothing on the disk can keep the machine from
 * coming up.
 *
 * The kernel command line chooses: ditto.root=ram keeps the image as the
 * root (as a live USB does, nothing kept), ditto.root=/dev/X takes that
 * device (made ready even when it holds no Ditto root yet), and without
 * it the first Ditto disk is used.  When the root is there but cannot be
 * used (the file system is damaged, mounts read-only, or setting it up
 * fails), Ditto comes up from the image and says how to recover.
 */

static char cmdline[2048];

static void read_cmdline(void)
{
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, cmdline, sizeof cmdline - 1);
    close(fd);
    if (n > 0) cmdline[n] = 0;
    cmdline[strcspn(cmdline, "\n")] = 0;
}

/* The value of key=value on the command line, into buf; NULL if absent. */
static const char *cmd_opt(const char *key, char *buf, size_t len)
{
    size_t kl = strlen(key);
    for (const char *p = cmdline; *p;) {
        while (*p == ' ') p++;
        size_t wl = strcspn(p, " ");
        if (wl > kl && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            snprintf(buf, len, "%.*s", (int)(wl - kl - 1), p + kl + 1);
            return buf;
        }
        p += wl;
    }
    return NULL;
}

static char fallback[1024];     /* why the disk root was not used, for the console */
static char root_dev[64];       /* the disk root's device, once it is "/" */

static void set_fallback(const char *dev, const char *why)
{
    snprintf(fallback, sizeof fallback, "%s (%s)", why, dev);
}

/* Was the kernel started by Ditto's own loader (BIOS or UEFI)?  Then a
 * Ditto disk is there, perhaps on USB still being found. */
static bool from_ditto_disk(void)
{
    static char log[16384];
    int n = klogctl(3, log, sizeof log - 1);
    if (n <= 0) return false;
    log[n] = 0;
    return strstr(log, "boot: loader \"Ditto") != NULL;
}

/* A disk with Ditto's partition table: partition 1 of type 0xDA. */
static bool ditto_disk(const char *dev)
{
    unsigned char b[512];
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = pread(fd, b, sizeof b, 0) == (ssize_t)sizeof b && b[510] == 0x55 && b[511] == 0xAA &&
              b[446 + 4] == 0xDA && b[462 + 4] != 0;
    close(fd);
    return ok;
}

/* What file system a device holds, from its first bytes. */
static const char *probe_fs(const char *dev)
{
    static unsigned char b[2048];
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    const char *t = NULL;
    ssize_t n = pread(fd, b, sizeof b, 0);
    if (n >= 2048 && b[1080] == 0x53 && b[1081] == 0xEF) {
        unsigned incompat = b[1120] | b[1121] << 8 | b[1122] << 16 | (unsigned)b[1123] << 24;
        unsigned compat = b[1116] | b[1117] << 8;
        t = (incompat & 0x40) ? "ext4" : (compat & 4) ? "ext3" : "ext2";
    } else if (n >= 512 && memcmp(b, "DITTOFS1", 8) == 0) {
        t = "dittofs";
    }
    close(fd);
    return t;
}

static int run_wait(char *const argv[])
{
    pid_t pid = fork();
    if (pid == 0) {
        child_reset();
        execv(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) return -1;
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

#define SYSROOT "/sysroot"

/* Mount dev at /sysroot and get it ready.  false: not used (fallback
 * says why, or it is empty when the device is simply not a Ditto root). */
static bool try_root(const char *dev, bool chosen)
{
    const char *type = probe_fs(dev);
    if (!type) {
        if (chosen) set_fallback(dev, TR("디스크의 파일 시스템을 알아볼 수 없습니다", "unknown file system"));
        return false;
    }
    if (strcmp(type, "dittofs") == 0) {
        char *fsck[] = { "/sbin/fsck.dittofs", (char *)dev, NULL };
        int st = run_wait(fsck);
        if (st >= 4) {
            set_fallback(dev, TR("파일 시스템 검사(fsck.dittofs)가 고치지 못한 문제가 있습니다",
                                 "fsck.dittofs left errors"));
            return false;
        }
    }
    mkdir(SYSROOT, 0755);
    if (mount(dev, SYSROOT, type, 0, NULL) < 0) {
        char why[256];
        snprintf(why, sizeof why, TR("디스크를 붙이지 못했습니다: %s", "cannot mount: %s"), ko_strerror(errno));
        set_fallback(dev, why);
        return false;
    }
    if (!chosen && !rs_is_root(SYSROOT)) {
        umount(SYSROOT);
        return false;               /* a disk of someone else's */
    }
    struct statvfs sv;
    if (statvfs(SYSROOT, &sv) == 0 && (sv.f_flag & ST_RDONLY)) {
        umount(SYSROOT);
        set_fallback(dev, TR("파일 시스템에 손상이나 고칠 것이 있어 읽기 전용으로만 붙습니다",
                             "the file system only mounts read-only (it needs checking)"));
        return false;
    }
    if (rs_setup(SYSROOT, "") < 0) {
        sync();
        umount(SYSROOT);
        set_fallback(dev, TR("디스크를 루트로 준비하지 못했습니다", "could not set the disk up as the root"));
        return false;
    }
    return true;
}

/* /sysroot becomes "/", the image /run/ditto/system. */
static bool switch_root(void)
{
    mkdir(SYSROOT "/run", 0755);
    mkdir(SYSROOT "/tmp", 01777);
    mkdir(SYSROOT "/dev", 0755);
    mkdir(SYSROOT "/proc", 0555);
    if (mount("tmpfs", SYSROOT "/run", "tmpfs", 0, NULL) < 0) return false;
    chmod(SYSROOT "/run", 0755);
    mkdir(SYSROOT "/run/ditto", 0755);
    mkdir(SYSROOT "/run/ditto/system", 0755);
    /* /tmp in memory, as on Linux: sockets and leftovers start afresh */
    if (mount("tmpfs", SYSROOT "/tmp", "tmpfs", 0, NULL) == 0) chmod(SYSROOT "/tmp", 01777);
    if (mount("/dev", SYSROOT "/dev", NULL, MS_MOVE, NULL) < 0) goto undo;
    if (mount("/proc", SYSROOT "/proc", NULL, MS_MOVE, NULL) < 0) {
        mount(SYSROOT "/dev", "/dev", NULL, MS_MOVE, NULL);
        goto undo;
    }
    if (chdir(SYSROOT) < 0 || syscall(SYS_pivot_root, ".", "run/ditto/system") < 0) {
        int e = errno;
        if (chdir("/")) {}
        mount(SYSROOT "/proc", "/proc", NULL, MS_MOVE, NULL);
        mount(SYSROOT "/dev", "/dev", NULL, MS_MOVE, NULL);
        errno = e;
        goto undo;
    }
    if (chdir("/")) {}
    return true;
undo:
    say("init: %s: %s\n", TR("루트를 바꾸지 못했습니다", "cannot switch the root"), ko_strerror(errno));
    umount(SYSROOT "/tmp");
    umount(SYSROOT "/run");
    return false;
}

/* The partition whose GPT entry has this unique GUID (PARTUUID=, as Linux
 * names it; any case), into dev: ditto install's command line names the
 * root so, since a disk's name can change when a USB stick is plugged in. */
static bool find_partuuid(const char *guid, char *dev, size_t len)
{
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    unsigned char want[16];
    int n = 0;
    for (const char *p = guid; *p && n < 16; p++) {
        if (*p == '-') continue;
        unsigned v;
        if (sscanf(p, "%2x", &v) != 1 || !p[1]) return false;
        want[order[n++]] = (unsigned char)v;
        p++;
    }
    if (n != 16) return false;
    FILE *f = fopen("/proc/partitions", "r");
    if (!f) return false;
    char line[128];
    bool found = false;
    while (!found && fgets(line, sizeof line, f)) {
        unsigned maj, min;
        unsigned long long blocks;
        char name[32];
        if (sscanf(line, "%u %u %llu %31s", &maj, &min, &blocks, name) != 4 || min % 16) continue;   /* disks only */
        char d[48];
        snprintf(d, sizeof d, "/dev/%s", name);
        int fd = open(d, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned char h[512], e[512];
        if (pread(fd, h, 512, 512) == 512 && memcmp(h, "EFI PART", 8) == 0) {
            unsigned long long table = 0;
            unsigned count = 0, esize = 0;
            for (int i = 7; i >= 0; i--) table = table << 8 | h[72 + i];
            for (int i = 3; i >= 0; i--) count = count << 8 | h[80 + i], esize = esize << 8 | h[84 + i];
            if (esize >= 128 && esize <= 512 && 512 % esize == 0 && count <= 128) {
                unsigned per = 512 / esize;
                for (unsigned i = 0; i < count && !found; i++) {
                    if (i % per == 0 && pread(fd, e, 512, (off_t)((table + i / per) * 512)) != 512) break;
                    if (memcmp(e + (i % per) * esize + 16, want, 16) == 0 && i < 15) {
                        snprintf(dev, len, "%s%s%u", d, name[strlen(name) - 1] >= '0' && name[strlen(name) - 1] <= '9' ? "p" : "",
                                 i + 1);
                        found = true;
                    }
                }
            }
        }
        close(fd);
    }
    fclose(f);
    return found;
}

static void find_root(void)
{
    char want[64];
    if (!cmd_opt("ditto.root", want, sizeof want)) strcpy(want, "auto");
    if (strcmp(want, "ram") == 0) return;
    bool ok = false;
    char dev[64] = "";
    if (strncmp(want, "PARTUUID=", 9) == 0) {
        /* the disk may still be on its way (USB, a slow NVMe): up to 10 s */
        for (int i = 0; i < 100 && !find_partuuid(want + 9, dev, sizeof dev); i++) usleep(100000);
        if (dev[0]) ok = try_root(dev, true);
        else set_fallback(want, TR("이 PARTUUID의 파티션이 없습니다", "no partition has this PARTUUID"));
    } else if (strncmp(want, "/dev/", 5) == 0) {
        snprintf(dev, sizeof dev, "%s", want);
        for (int i = 0; i < 50 && access(dev, F_OK) < 0; i++) usleep(100000);
        ok = try_root(dev, true);
    } else {
        static const char *const disks[] = { "vda", "sda", "nvme0n1", "sdb", "sdc", "sdd", "nvme1n1",
                                             "vdb", "vdc", "vdd", NULL };
        bool wait = from_ditto_disk();
        for (int round = 0; round < (wait ? 30 : 1) && !ok && !fallback[0]; round++) {
            bool any = false;
            for (int i = 0; disks[i] && !ok && !fallback[0]; i++) {
                char d[32];
                snprintf(d, sizeof d, "/dev/%s", disks[i]);
                if (!ditto_disk(d)) continue;
                any = true;
                snprintf(dev, sizeof dev, "%s%s2", d, strncmp(disks[i], "nvme", 4) ? "" : "p");
                if (access(dev, F_OK) == 0) ok = try_root(dev, false);
            }
            if (any || ok) break;
            usleep(100000);         /* a USB stick may still be on its way */
        }
    }
    if (ok && switch_root()) {
        snprintf(root_dev, sizeof root_dev, "%s", dev);
        return;
    }
    if (ok) {
        sync();
        umount(SYSROOT);
        set_fallback(dev, TR("루트를 바꾸지 못했습니다", "pivot_root failed"));
    }
}

/* Does the disk (sda, nvme0n1) carry the USB stick's boot record: an MBR
 * with Ditto's mark ("DTMB" at byte 432, boot/bootfmt.h) and partition 1
 * of Ditto's type 0xDA?  A disk ditto install wrote has a protective MBR. */
static bool stick_disk(const char *disk)
{
    char dev[64];
    snprintf(dev, sizeof dev, "/dev/%s", disk);
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    unsigned char m[512];
    bool ok = pread(fd, m, sizeof m, 0) == (ssize_t)sizeof m && m[510] == 0x55 && m[511] == 0xAA &&
              !memcmp(m + 432, "DTMB", 4) && m[446 + 4] == 0xDA;
    close(fd);
    return ok;
}

/* The disk a partition is on: /dev/sda2 sda, /dev/nvme0n1p2 nvme0n1. */
static void disk_of_part(const char *part, char *out, size_t len)
{
    snprintf(out, len, "%s", strncmp(part, "/dev/", 5) ? part : part + 5);
    size_t n = strlen(out);
    while (n && out[n - 1] >= '0' && out[n - 1] <= '9') n--;
    if (!strncmp(out, "nvme", 4) || !strncmp(out, "mmcblk", 6)) {
        if (n && out[n - 1] == 'p') n--;
        else n = strlen(out);
    }
    out[n] = 0;
}

/* /run/ditto/live-usb: Ditto runs from its USB stick (the launcher then
 * shows the installer, user/win/dinstall.c).  The root's disk carries the
 * stick's boot record; with the root in memory, any disk that does. */
static void mark_live_usb(void)
{
    bool live = false;
    if (root_dev[0]) {
        char disk[64];
        disk_of_part(root_dev, disk, sizeof disk);
        live = stick_disk(disk);
    } else {
        FILE *f = fopen("/proc/ditto/disks", "r");
        char line[256], name[32];
        while (f && !live && fgets(line, sizeof line, f))
            if (sscanf(line, "%31s", name) == 1) live = stick_disk(name);
        if (f) fclose(f);
    }
    if (live) {
        FILE *f = fopen("/run/ditto/live-usb", "w");
        if (f) {
            fprintf(f, "%s\n", root_dev[0] ? root_dev : "ram");
            fclose(f);
        }
    } else {
        unlink("/run/ditto/live-usb");
    }
}

/* What every boot needs, on either root: /run's folders, the user's home. */
static void prepare_run(void)
{
    mkdir("/run", 0755);
    mkdir("/run/ditto", 0755);
    mkdir("/run/lock", 01777);
    chmod("/run/lock", 01777);
    mkdir("/run/user", 0755);
    struct passwd *pw = getpwuid(RS_UID);
    if (mkdir("/run/user/1000", 0700) == 0 && pw) { if (chown("/run/user/1000", RS_UID, pw->pw_gid)) {} }
    if (pw && !root_dev[0] && pw->pw_dir[0] == '/') {
        /* on the image root too, so the desktop works the same */
        rs_root = "";
        rs_home(pw->pw_dir);
    }
    if (root_dev[0]) {
        FILE *f = fopen("/run/ditto/root", "w");
        if (f) {
            fprintf(f, "%s\n", root_dev);
            fclose(f);
        }
    }
    mark_live_usb();
    /* FUSE (AppImages): its control files where Linux has them,
     * /sys/fs/fuse/connections (a small tmpfs holds /sys's folders), and
     * /etc/mtab, which fusermount reads, as the kernel's list of mounts. */
    struct stat rs, ss;
    mkdir("/sys", 0555);
    if (stat("/", &rs) == 0 && stat("/sys", &ss) == 0 && rs.st_dev == ss.st_dev)
        if (mount("sys", "/sys", "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) == 0) chmod("/sys", 0555);
    /* UEFI's variables where Linux has them (efibootmgr, ditto install);
     * without runtime services (a BIOS, -kernel) there is no
     * /sys/firmware/efi, which is how programs tell */
    mkdir("/sys/firmware", 0755);
    mkdir("/sys/firmware/efi", 0755);
    mkdir("/sys/firmware/efi/efivars", 0755);
    if (mount("efivarfs", "/sys/firmware/efi/efivars", "efivarfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) < 0) {
        rmdir("/sys/firmware/efi/efivars");
        rmdir("/sys/firmware/efi");
        rmdir("/sys/firmware");
    }
    mkdir("/sys/fs", 0755);
    mkdir("/sys/fs/fuse", 0755);
    mkdir("/sys/fs/fuse/connections", 0755);
    if (mount("fusectl", "/sys/fs/fuse/connections", "fusectl", 0, NULL) < 0) {}
    if (access("/etc", W_OK) == 0) {
        struct stat ms;
        if (lstat("/etc/mtab", &ms) < 0 && symlink("../proc/self/mounts", "/etc/mtab") < 0) {}
    }
}

static void tell_root(void)
{
    if (rs_notes[0]) say("%s", rs_notes);
    if (root_dev[0]) {
        say(TR("루트: %s (바꾼 것은 다시 켜도 남습니다)\n", "root: %s (changes are kept)\n"), root_dev);
        return;
    }
    if (!fallback[0]) return;
    say("\n\033[1;33m%s\033[0m\n  %s\n", TR("디스크의 루트를 쓰지 못해 메모리에서 켰습니다. 지금 바꾸는 것은 끄면 사라집니다.",
                                             "The root on the disk could not be used; Ditto runs from memory, and changes are lost at power-off."),
        fallback);
    say("%s", TR("고치는 법:\n"
                 "  1. 그냥 다시 켜 보세요 (reboot). 한 번 멈췄던 것이면 대개 됩니다.\n"
                 "  2. 디스크는 그대로입니다. 지금 읽어 보려면: mkdir /mnt/disk && mount -r 장치 /mnt/disk\n"
                 "  3. ext4라면 리눅스(다른 컴퓨터나 라이브 USB)에서 e2fsck -f 장치 로 고친 뒤 다시 켭니다.\n"
                 "  4. 부트로더에서 E를 눌러 ditto.root=ram 을 넣으면 일부러 메모리로만 켭니다.\n",
                 "To recover:\n"
                 "  1. Reboot; a one-off failure usually goes away.\n"
                 "  2. The disk is untouched; to read it: mkdir /mnt/disk && mount -r DEVICE /mnt/disk\n"
                 "  3. For ext4, run e2fsck -f DEVICE from Linux (another computer or a live USB).\n"
                 "  4. Press E in the boot loader and add ditto.root=ram to boot from memory on purpose.\n"));
    FILE *f = fopen("/run/ditto/fallback", "w");
    if (f) {
        fprintf(f, "%s\n", fallback);
        fclose(f);
    }
}

/* ditto.update=auto (or =DEVICE or =PATH) on the command line: put the
 * update that is there on the disk Ditto booted from, before anything
 * else runs (tools/dist/run.sh update boots the new kernel this way).
 * ditto.update.then=poweroff switches off afterwards. */
static void run_update(void)
{
    char src[256], then[32];
    if (!cmd_opt("ditto.update", src, sizeof src)) return;
    say("\n\033[1;36m%s\033[0m\n", TR("Ditto 업데이트", "Ditto update"));
    pid_t pid = fork();
    if (pid == 0) {
        child_reset();
        take_console();
        /* --later: nobody is asked whether to restart; ditto.update.then decides */
        const char *argv[] = { "ditto", "update", "--later", strcmp(src, "auto") ? src : NULL, NULL };
        execv("/usr/lib/ditto/bin/ditto", (char **)argv);
        _exit(127);
    }
    int status = 1;
    if (pid > 0)
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    bool ok = pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    say("ditto-update: %s\n", ok ? "done" : "failed");
    if (!ok)
        say("%s", TR("업데이트하지 못했습니다. 디스크는 전처럼 켜집니다.\n",
                     "the update did not happen; the disk boots as before.\n"));
    if (cmd_opt("ditto.update.then", then, sizeof then) && !strcmp(then, "poweroff")) want = (int)RB_POWER_OFF;
}

/* Run /etc/rc and wait for it (orphans it leaves are reaped later). */
static void run_rc(void)
{
    struct stat st;
    if (stat("/etc/rc", &st) < 0) return;
    pid_t pid = fork();
    if (pid == 0) {
        child_reset();
        take_console();
        /* Ditto's own shell, also where /bin/sh is a Linux one (dash) */
        if (access(DSH, X_OK) == 0) execl(DSH, "sh", "/etc/rc", (char *)NULL);
        execl("/bin/sh", "sh", "/etc/rc", (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return;
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status))
        say(TR("init: /etc/rc가 실패했습니다 (%d)\n", "init: /etc/rc failed (%d)\n"),
            WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
}

static pid_t start_shell(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        say("init: fork: %s\n", ko_strerror(errno));
        return -1;
    }
    if (pid > 0) return pid;
    child_reset();
    take_console();
    /* the user's terminal job control: the shell is in the foreground */
    tcsetpgrp(0, getpid());
    /* root's login shell from /etc/passwd (fish), unless the command line
       names one (ditto.shell=, for the tests); /bin/sh when it is missing */
    char want[256];
    const char *shell = cmd_opt("ditto.shell", want, sizeof want);
    struct passwd *pw = getpwuid(0);
    if (!shell && pw && pw->pw_shell && pw->pw_shell[0] == '/') shell = pw->pw_shell;
    if (!shell || access(shell, X_OK) < 0) shell = "/bin/sh";
    const char *home = pw && pw->pw_dir && pw->pw_dir[0] == '/' ? pw->pw_dir : "/root";
    setenv("HOME", home, 1);
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    setenv("SHELL", shell, 1);
    if (chdir(home) < 0 && chdir("/") < 0) _exit(1);
    char cwd[256];
    setenv("PWD", getcwd(cwd, sizeof cwd) ? cwd : "/", 1);
    /* login starts the session Settings asks for: the auto-login user
     * (root at first) or a name and password, in their login shell (fish).
     * ditto.shell= (the tests) skips it and starts that shell for root. */
    if (!cmd_opt("ditto.shell", want, sizeof want)) {
        const char *login = access("/usr/lib/ditto/bin/login", X_OK) == 0 ? "/usr/lib/ditto/bin/login" : "/bin/login";
        if (access(login, X_OK) == 0) execl(login, "login", (char *)NULL);
    }
    /* a leading '-' makes it a login shell: /etc/profile, ~/.profile */
    char argv0[64];
    const char *base = strrchr(shell, '/');
    snprintf(argv0, sizeof argv0, "-%s", base ? base + 1 : shell);
    execl(shell, argv0, (char *)NULL);
    say("init: %s: %s\n", shell, ko_strerror(errno));
    execl("/bin/sh", "-sh", (char *)NULL);
    _exit(127);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Reap everything that has ended; returns true if the shell was among them. */
static bool reap(pid_t shell)
{
    bool shell_gone = false;
    int status;
    pid_t p;
    while ((p = waitpid(-1, &status, WNOHANG)) > 0)
        if (p == shell) shell_gone = true;
    return shell_gone;
}

static __attribute__((noreturn)) void shut_down(int how, sigset_t *wait_mask)
{
    const char *what = how == (int)RB_POWER_OFF ? TR("전원을 끕니다", "Powering off")
                       : how == (int)RB_HALT_SYSTEM ? TR("시스템을 멈춥니다", "Halting")
                                                    : TR("다시 시작합니다", "Rebooting");
    say("\ninit: %s...\n", what);
    /* everyone but us: SIGTERM, up to three seconds, then SIGKILL */
    kill(-1, SIGCONT);
    kill(-1, SIGTERM);
    double deadline = now() + 3;
    for (;;) {
        reap(0);
        if (kill(-1, 0) < 0 && errno == ESRCH) break;
        if (now() > deadline) {
            say(TR("init: 끝나지 않은 프로그램을 강제로 끝냅니다\n", "init: killing what is left\n"));
            kill(-1, SIGKILL);
            /* SIGKILL can't be refused; give the kernel a moment */
            double hard = now() + 2;
            while (now() < hard) {
                reap(0);
                if (kill(-1, 0) < 0 && errno == ESRCH) break;
                struct timespec ts = { 0, 20 * 1000 * 1000 };
                nanosleep(&ts, NULL);
            }
            break;
        }
        struct timespec ts = { 0, 20 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    (void)wait_mask;
    sync();
    /* the disk root: written out and marked cleanly unmounted */
    if (root_dev[0] && mount("none", "/", NULL, MS_REMOUNT | MS_RDONLY, NULL) < 0)
        say("init: / %s: %s\n", TR("읽기 전용으로 바꾸지 못했습니다", "cannot remount read-only"), ko_strerror(errno));
    reboot(how);
    say("init: reboot: %s\n", ko_strerror(errno));
    for (;;) pause();
}

int main(int argc, char **argv)
{
    (void)argc;
    if (getpid() != 1) {
        /* "init 0" and "init 6" as on other systems */
        int sig = 0;
        if (argv[1] && (strcmp(argv[1], "0") == 0)) sig = SIGUSR2;
        else if (argv[1] && strcmp(argv[1], "6") == 0) sig = SIGTERM;
        if (!sig) {
            fprintf(stderr, TR("init: PID 1로만 실행됩니다 (끄기: init 0, 다시 시작: init 6)\n",
                               "init: must be PID 1 (power off: init 0, reboot: init 6)\n"));
            return 1;
        }
        if (kill(1, sig) < 0) {
            fprintf(stderr, "init: %s\n", ko_strerror(errno));
            return 1;
        }
        return 0;
    }

    /* Signals arrive only inside sigsuspend. */
    sigset_t block, wait_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGUSR1);
    sigaddset(&block, SIGUSR2);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &wait_mask);
    struct sigaction sa = { .sa_handler = on_signal };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGHUP, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);

    umask(022);
    setenv("PATH", DITTO_PATH, 1);
    if (!getenv("TERM")) setenv("TERM", "linux", 1);
    read_cmdline();
    find_root();
    mkdir("/root", 0700);
    prepare_run();
    set_hostname();
    banner();
    tell_root();
    run_update();
    if (!want) run_rc();

    pid_t shell = -1;
    double started = 0;
    int quick_exits = 0;
    for (;;) {
        if (want) shut_down(want, &wait_mask);
        if (shell < 0) {
            /* a shell that dies at once, again and again, is paused on */
            if (started && now() - started < 2) {
                if (++quick_exits >= 5) {
                    say(TR("init: 셸이 계속 바로 끝납니다. 10초 뒤에 다시 시작합니다\n",
                           "init: the shell keeps exiting at once; retrying in 10 seconds\n"));
                    sigprocmask(SIG_SETMASK, &wait_mask, NULL);
                    sleep(10);
                    sigprocmask(SIG_BLOCK, &block, NULL);
                    quick_exits = 0;
                    if (want) continue;
                }
            } else {
                quick_exits = 0;
            }
            started = now();
            shell = start_shell();
        }
        got_child = 0;
        if (reap(shell)) {
            shell = -1;
            continue;
        }
        sigsuspend(&wait_mask);
    }
}
