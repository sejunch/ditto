/*
 * mntns: mount namespaces, as bubblewrap, Flatpak and pressure-vessel use
 * them from an ordinary user's user namespace.
 *
 * A new mount namespace has copies of the caller's mounts; what is mounted
 * there is not seen outside.  From a less privileged user namespace the
 * copies are locked: not unmounted one by one, their flags not cleared, a
 * directory with them below it bound only recursively.  Only tmpfs, proc
 * (for its own pid namespace, where a whole /proc is visible) and devpts
 * (an instance of its own) are mounted anew, never with device nodes
 * working.  Bind mounts, MS_REC, MS_REMOUNT|MS_BIND|MS_RDONLY, the
 * propagation flags, mountinfo as bubblewrap parses it, pivot_root(".",
 * ".") and umount2(MNT_DETACH) as bubblewrap's second pivot does them.
 * nodev, noexec and nosuid mounts are obeyed.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <dirent.h>
#include <grp.h>

#define UID 1000
#define GID 1000
#define TDIR "/tmp/mntns"

#ifndef MS_REC
#define MS_REC 0x4000
#endif
#ifndef MNT_DETACH
#define MNT_DETACH 2
#endif

static int status_of(pid_t p)
{
    int st = -1;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

static int in_child(int (*fn)(void))
{
    pid_t p = fork();
    if (p == 0) _exit(fn());
    return status_of(p);
}

static int as_user_child(int (*fn)(void))
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(100);
        _exit(fn());
    }
    return status_of(p);
}

/* user and mount namespaces, root in them ("0 1000 1") */
static int sandbox(int extra)
{
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS | extra)) return 1;
    if (sbx_write_file("/proc/self/setgroups", "deny\n") < 0) return 2;
    if (sbx_write_file("/proc/self/uid_map", "0 1000 1\n") < 0) return 3;
    if (sbx_write_file("/proc/self/gid_map", "0 1000 1\n") < 0) return 4;
    return 0;
}

static void prepare(void)
{
    mkdir(TDIR, 0777);
    chmod(TDIR, 0777);
    mkdir(TDIR "/a", 0777);
    chmod(TDIR "/a", 0777);
}

static bool exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* The line of /proc/self/mountinfo for mount point `at`, in buf. */
static bool mountinfo_line(const char *at, char *line, size_t len)
{
    static char buf[16384];
    if (sbx_read_file("/proc/self/mountinfo", buf, sizeof buf) <= 0) return false;
    bool found = false;
    for (char *l = buf; *l;) {
        char *e = strchr(l, '\n');
        if (e) *e = 0;
        char mp[256];
        int id, parent;
        if (sscanf(l, "%d %d %*s %*s %255s", &id, &parent, mp) == 3 && !strcmp(mp, at)) {
            size_t k = strlen(l) < len - 1 ? strlen(l) : len - 1;
            memcpy(line, l, k);
            line[k] = 0;
            found = true;           /* the last one: the top of a stack */
        }
        if (!e) break;
        l = e + 1;
    }
    return found;
}

/* ---- seen only inside ---- */

static int private_inside(int wfd, int rfd)
{
    if (sandbox(0)) return 1;
    if (mount("tmpfs", TDIR "/a", "tmpfs", 0, "mode=0755")) return 2;
    int fd = open(TDIR "/a/inside", O_CREAT | O_WRONLY, 0644);
    if (fd < 0) return 3;
    close(fd);
    struct stat st;
    /* the root of the new tmpfs is ours, with the mode asked for */
    if (stat(TDIR "/a", &st) || st.st_uid != 0 || (st.st_mode & 07777) != 0755) return 4;
    char c = 1;
    if (write(wfd, &c, 1) != 1) return 5;
    if (read(rfd, &c, 1) != 1) return 6;
    return 0;
}

T(mounts_stay_inside)
{
    prepare();
    int up[2], down[2];
    CHECK_EQ(pipe(up), 0);
    CHECK_EQ(pipe(down), 0);
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(100);
        _exit(private_inside(up[1], down[0]));
    }
    char c = 0;
    CHECK_EQ(read(up[0], &c, 1), 1);
    /* outside: no tmpfs, no file */
    CHECK(!exists(TDIR "/a/inside"));
    char line[512];
    CHECK(!mountinfo_line(TDIR "/a", line, sizeof line));
    CHECK_EQ(write(down[1], &c, 1), 1);
    CHECK_EQ(status_of(p), 0);
    close(up[0]); close(up[1]); close(down[0]); close(down[1]);
}

/* ---- one file system, two namespaces: names change for both ---- */

static int names_inside(int wfd, int rfd)
{
    if (sandbox(0)) return 1;
    char c = 0;
    /* looked at here first, so that both sides have it cached */
    if (!exists(TDIR "/n/one") || !exists(TDIR "/n/two")) return 2;
    if (write(wfd, &c, 1) != 1 || read(rfd, &c, 1) != 1) return 3;
    /* outside removed one and renamed two to three */
    if (exists(TDIR "/n/one") || exists(TDIR "/n/two") || !exists(TDIR "/n/three")) return 4;
    if (unlink(TDIR "/n/three")) return 5;
    int fd = open(TDIR "/n/four", O_CREAT | O_WRONLY, 0644);
    if (fd < 0) return 6;
    close(fd);
    if (write(wfd, &c, 1) != 1 || read(rfd, &c, 1) != 1) return 7;
    return 0;
}

T(names_change_in_every_namespace)
{
    prepare();
    mkdir(TDIR "/n", 0777);
    chmod(TDIR "/n", 0777);
    close(open(TDIR "/n/one", O_CREAT | O_WRONLY, 0666));
    close(open(TDIR "/n/two", O_CREAT | O_WRONLY, 0666));
    chmod(TDIR "/n/one", 0666);
    chmod(TDIR "/n/two", 0666);
    int up[2], down[2];
    CHECK_EQ(pipe(up), 0);
    CHECK_EQ(pipe(down), 0);
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(100);
        _exit(names_inside(up[1], down[0]));
    }
    char c = 0;
    CHECK_EQ(read(up[0], &c, 1), 1);
    CHECK(exists(TDIR "/n/one"));
    CHECK_EQ(unlink(TDIR "/n/one"), 0);
    CHECK_EQ(rename(TDIR "/n/two", TDIR "/n/three"), 0);
    CHECK_EQ(write(down[1], &c, 1), 1);
    CHECK_EQ(read(up[0], &c, 1), 1);
    CHECK(!exists(TDIR "/n/three"));
    CHECK(exists(TDIR "/n/four"));
    CHECK_EQ(write(down[1], &c, 1), 1);
    CHECK_EQ(status_of(p), 0);
    unlink(TDIR "/n/four");
    rmdir(TDIR "/n");
    close(up[0]); close(up[1]); close(down[0]); close(down[1]);
}

/* ---- mountinfo ---- */

static int mountinfo_inside(void)
{
    if (sandbox(0)) return 1;
    if (mount("tmpfs", TDIR "/a", "tmpfs", MS_NOSUID, NULL)) return 2;
    char line[512];
    if (!mountinfo_line(TDIR "/a", line, sizeof line)) return 3;
    int id, parent;
    char root[64], opts[128], rest[256];
    if (sscanf(line, "%d %d %*s %63s %*s %127s %255[^\n]", &id, &parent, root, opts, rest) != 5) return 4;
    if (strcmp(root, "/") || !strstr(opts, "rw") || !strstr(opts, "nosuid")) return 5;
    /* nodev only when asked for (a user namespace's mounts get no
     * devices all the same) */
    if (strstr(opts, "nodev")) return 6;
    if (!strstr(rest, "- tmpfs tmpfs")) return 7;
    /* its parent is the mount of /tmp (or of /) */
    char pl[512];
    if (!mountinfo_line("/tmp", pl, sizeof pl) && !mountinfo_line("/", pl, sizeof pl)) return 8;
    int pid_ = -1;
    if (sscanf(pl, "%d", &pid_) != 1 || pid_ != parent) return 9;
    /* /proc/self/mounts too, in its own words */
    char buf[8192];
    if (sbx_read_file("/proc/self/mounts", buf, sizeof buf) <= 0 || !strstr(buf, "tmpfs " TDIR "/a tmpfs rw,nosuid,relatime 0 0"))
        return 10;
    /* statvfs's flags are the mount's */
    struct statvfs sv;
    if (statvfs(TDIR "/a", &sv) || !(sv.f_flag & ST_NOSUID) || (sv.f_flag & ST_RDONLY))
        return 11;
    return 0;
}

T(mountinfo_shows_the_namespace)
{
    prepare();
    CHECK_EQ(as_user_child(mountinfo_inside), 0);
}

/* ---- locked copies ---- */

static int locked_inside(void)
{
    if (sandbox(0)) return 1;
    /* /dev and /proc came from outside: not to be taken away alone */
    errno = 0;
    if (umount2("/dev", 0) != -1 || errno != EINVAL) return 2;
    errno = 0;
    if (umount2("/proc", MNT_DETACH) != -1 || errno != EINVAL) return 3;
    /* nor bound without what is mounted below them */
    errno = 0;
    if (mount("/", TDIR "/a", NULL, MS_BIND, NULL) != -1 || errno != EINVAL) return 4;
    if (mount("/", TDIR "/a", NULL, MS_BIND | MS_REC, NULL)) return 5;
    if (!exists(TDIR "/a/dev/null")) return 6;
    /* our own mounts are ours to take away */
    if (umount2(TDIR "/a", MNT_DETACH)) return 7;
    if (exists(TDIR "/a/dev")) return 8;
    /* nothing but tmpfs, proc and devpts is mounted anew */
    errno = 0;
    if (mount("/dev/sda", TDIR "/a", "ext4", 0, NULL) != -1 || errno != EPERM) return 10;
    return 0;
}

T(copies_from_outside_are_locked)
{
    prepare();
    CHECK_EQ(as_user_child(locked_inside), 0);
}

static int locked_flags(void)
{
    if (mount("tmpfs", TDIR "/a", "tmpfs", MS_NOSUID | MS_NODEV, NULL)) return 1;
    if (mount("none", TDIR "/a", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NOSUID | MS_NODEV, NULL)) return 2;
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(100);
        if (sandbox(0)) _exit(1);
        /* read-only, nosuid and nodev came from a more privileged namespace */
        errno = 0;
        if (mount("none", TDIR "/a", NULL, MS_REMOUNT | MS_BIND | MS_NOSUID | MS_NODEV, NULL) != -1 ||
            errno != EPERM)
            _exit(2);
        errno = 0;
        if (mount("none", TDIR "/a", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NODEV, NULL) != -1 ||
            errno != EPERM)
            _exit(3);
        /* keeping them is fine, adding to them too */
        if (mount("none", TDIR "/a", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL))
            _exit(4);
        _exit(0);
    }
    int r = status_of(p);
    umount2(TDIR "/a", MNT_DETACH);
    return r ? 10 + r : 0;
}

T(locked_flags_stay)
{
    prepare();
    CHECK_EQ(in_child(locked_flags), 0);
}

/* ---- binds, read-only views ---- */

static int binds_inside(void)
{
    if (sandbox(0)) return 1;
    if (mount("tmpfs", TDIR "/a", "tmpfs", 0, NULL)) return 2;
    mkdir(TDIR "/a/src", 0755);
    mkdir(TDIR "/a/src/sub", 0755);
    mkdir(TDIR "/a/ro", 0755);
    mkdir(TDIR "/a/flat", 0755);
    int fd = open(TDIR "/a/src/f", O_CREAT | O_WRONLY, 0644);
    if (fd < 0 || write(fd, "hello", 5) != 5) return 3;
    close(fd);
    if (mount("tmpfs", TDIR "/a/src/sub", "tmpfs", 0, NULL)) return 4;
    if (mkdir(TDIR "/a/src/sub/deep", 0755)) return 5;
    /* recursive: the tmpfs below comes along */
    if (mount(TDIR "/a/src", TDIR "/a/ro", NULL, MS_BIND | MS_REC, NULL)) return 6;
    if (!exists(TDIR "/a/ro/sub/deep")) return 7;
    /* not recursive: only the directory itself */
    if (mount(TDIR "/a/src", TDIR "/a/flat", NULL, MS_BIND, NULL)) return 8;
    if (exists(TDIR "/a/flat/sub/deep") || !exists(TDIR "/a/flat/f")) return 9;
    /* read-only through one view, writable through the other */
    if (mount("none", TDIR "/a/ro", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL)) return 10;
    errno = 0;
    if (open(TDIR "/a/ro/f", O_WRONLY) != -1 || errno != EROFS) return 11;
    errno = 0;
    if (chmod(TDIR "/a/ro/f", 0600) != -1 || errno != EROFS) return 12;
    errno = 0;
    if (truncate(TDIR "/a/ro/f", 0) != -1 || errno != EROFS) return 13;
    errno = 0;
    if (utimes(TDIR "/a/ro/f", NULL) != -1 || errno != EROFS) return 14;
    errno = 0;
    if (mkdir(TDIR "/a/ro/new", 0755) != -1 || errno != EROFS) return 15;
    errno = 0;
    if (unlink(TDIR "/a/ro/f") != -1 || errno != EROFS) return 16;
    errno = 0;
    if (rename(TDIR "/a/ro/f", TDIR "/a/ro/g") != -1 || errno != EROFS) return 17;
    fd = open(TDIR "/a/ro/f", O_RDONLY);
    if (fd < 0) return 18;
    errno = 0;
    if (fchmod(fd, 0600) != -1 || errno != EROFS) return 19;
    close(fd);
    /* the mount below a read-only bind keeps its own flags (bubblewrap
     * remounts each one it finds in mountinfo) */
    if (mkdir(TDIR "/a/ro/sub/x", 0755)) return 20;
    if (mount("none", TDIR "/a/ro/sub", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL)) return 21;
    errno = 0;
    if (mkdir(TDIR "/a/ro/sub/y", 0755) != -1 || errno != EROFS) return 22;
    if (chmod(TDIR "/a/src/f", 0600)) return 23;
    fd = open(TDIR "/a/src/f", O_WRONLY | O_APPEND);
    if (fd < 0 || write(fd, "!", 1) != 1) return 24;
    close(fd);
    /* a hard link or a rename may not cross from one view to another */
    errno = 0;
    if (link(TDIR "/a/src/f", TDIR "/a/flat/l") != -1 || errno != EXDEV) return 25;
    /* the read-only view shows "ro" in mountinfo */
    char line[512];
    if (!mountinfo_line(TDIR "/a/ro", line, sizeof line)) return 26;
    char opts[128];
    if (sscanf(line, "%*d %*d %*s %*s %*s %127s", opts) != 1 || strncmp(opts, "ro", 2)) return 27;
    /* a file bound on a file */
    fd = open(TDIR "/a/file", O_CREAT | O_WRONLY, 0644);
    close(fd);
    if (mount(TDIR "/a/src/f", TDIR "/a/file", NULL, MS_BIND, NULL)) return 28;
    struct stat st;
    if (stat(TDIR "/a/file", &st) || st.st_size != 6) return 29;
    errno = 0;
    if (mount(TDIR "/a/src", TDIR "/a/file", NULL, MS_BIND, NULL) != -1 || errno != ENOTDIR) return 30;
    return 0;
}

T(bind_mounts_and_read_only_views)
{
    prepare();
    CHECK_EQ(as_user_child(binds_inside), 0);
}

/* ---- propagation flags ---- */

static int propagation_inside(void)
{
    if (sandbox(0)) return 1;
    if (mount(NULL, "/", NULL, MS_SLAVE | MS_REC, NULL)) return 2;
    if (mount("tmpfs", TDIR "/a", "tmpfs", 0, NULL)) return 3;
    if (mount(NULL, TDIR "/a", NULL, MS_SHARED, NULL)) return 4;
    char line[512];
    if (!mountinfo_line(TDIR "/a", line, sizeof line) || !strstr(line, " shared:")) return 5;
    if (mount(NULL, TDIR "/a", NULL, MS_PRIVATE, NULL)) return 6;
    if (!mountinfo_line(TDIR "/a", line, sizeof line) || strstr(line, " shared:")) return 7;
    /* unbindable: no bind of it */
    if (mount(NULL, TDIR "/a", NULL, MS_UNBINDABLE, NULL)) return 8;
    mkdir(TDIR "/a/d", 0755);
    errno = 0;
    if (mount(TDIR "/a", TDIR "/a/d", NULL, MS_BIND, NULL) != -1 || errno != EINVAL) return 9;
    /* one type at a time */
    errno = 0;
    if (mount(NULL, TDIR "/a", NULL, MS_SHARED | MS_PRIVATE, NULL) != -1 || errno != EINVAL) return 10;
    /* not a mount point */
    errno = 0;
    if (mount(NULL, TDIR "/a/d", NULL, MS_PRIVATE, NULL) != -1 || errno != EINVAL) return 11;
    return 0;
}

T(propagation_flags)
{
    prepare();
    CHECK_EQ(as_user_child(propagation_inside), 0);
}

/* ---- bubblewrap's way into a new root ---- */

static int bwrap_inside(void)
{
    if (sandbox(CLONE_NEWPID)) return 1;
    pid_t c = fork();               /* pid 1 of the new pid namespace */
    if (c != 0) return c < 0 ? 2 : status_of(c);
    if (mount(NULL, "/", NULL, MS_SILENT | MS_SLAVE | MS_REC, NULL)) return 3;
    if (mount("tmpfs", TDIR "/a", "tmpfs", MS_NODEV | MS_NOSUID, NULL)) return 4;
    if (chdir(TDIR "/a")) return 5;
    if (mkdir("newroot", 0755)) return 6;
    if (mount("newroot", "newroot", NULL, MS_SILENT | MS_MGC_VAL | MS_BIND | MS_REC, NULL)) return 7;
    if (mkdir("oldroot", 0755)) return 8;
    if (syscall(SYS_pivot_root, TDIR "/a", "oldroot")) return 9;
    if (chdir("/")) return 10;
    /* --ro-bind /usr /usr, --proc /proc, --dev /dev, --tmpfs /tmp */
    if (mkdir("/newroot/usr", 0755) || mkdir("/newroot/proc", 0755) || mkdir("/newroot/dev", 0755) ||
        mkdir("/newroot/tmp", 0755))
        return 11;
    if (mount("/oldroot/usr", "/newroot/usr", NULL, MS_SILENT | MS_BIND | MS_REC, NULL)) return 12;
    if (mount("none", "/newroot/usr", NULL, MS_SILENT | MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV,
              NULL))
        return 13;
    if (mount("proc", "/newroot/proc", "proc", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL)) return 14;
    if (mount("tmpfs", "/newroot/dev", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755")) return 15;
    int fd = open("/newroot/dev/null", O_CREAT | O_WRONLY, 0666);
    if (fd < 0) return 16;
    close(fd);
    if (mount("/oldroot/dev/null", "/newroot/dev/null", NULL, MS_SILENT | MS_BIND, NULL)) return 17;
    if (mkdir("/newroot/dev/pts", 0755)) return 18;
    if (mount("devpts", "/newroot/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=620"))
        return 19;
    if (symlink("pts/ptmx", "/newroot/dev/ptmx")) return 20;
    if (mount("tmpfs", "/newroot/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777")) return 21;
    /* the old root goes, and the second pivot */
    if (mount("oldroot", "oldroot", NULL, MS_SILENT | MS_REC | MS_PRIVATE, NULL)) return 22;
    if (umount2("oldroot", MNT_DETACH)) return 23;
    int oldroot = open("/", O_DIRECTORY | O_RDONLY);
    if (oldroot < 0) return 24;
    if (chdir("/newroot")) return 25;
    if (syscall(SYS_pivot_root, ".", ".")) return 26;
    if (fchdir(oldroot)) return 27;
    if (umount2(".", MNT_DETACH)) return 28;
    if (chdir("/")) return 29;
    close(oldroot);
    /* inside: exactly what was put there */
    if (exists("/oldroot") || exists("/newroot") || exists("/home")) return 30;
    if (!exists("/usr/bin") && !exists("/usr/lib")) return 31;
    errno = 0;
    if (mkdir("/usr/nope", 0755) != -1 || errno != EROFS) return 32;
    /* /proc shows this pid namespace */
    char buf[32];
    ssize_t n = readlink("/proc/self", buf, sizeof buf - 1);
    if (n != 1 || buf[0] != '1') return 33;
    /* /dev/null works (bound from outside), devices made here do not */
    fd = open("/dev/null", O_WRONLY);
    if (fd < 0 || write(fd, "x", 1) != 1) return 34;
    close(fd);
    errno = 0;
    if (mknod("/dev/zero", S_IFCHR | 0666, makedev(1, 5)) != -1 || errno != EPERM) return 47;
    /* a terminal of its own */
    int m = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (m < 0) return 35;
    unsigned int pn = 0, unlock = 0;
    if (ioctl(m, TIOCGPTN, &pn) || ioctl(m, TIOCSPTLCK, &unlock)) return 36;
    char sname[64];
    snprintf(sname, sizeof sname, "/dev/pts/%u", pn);
    struct stat st;
    if (stat(sname, &st) || (st.st_mode & 0777) != 0620) return 37;
    int s = open(sname, O_RDWR | O_NOCTTY);
    if (s < 0) return 38;
    if (write(m, "hi\n", 3) != 3) return 39;
    char got[8] = { 0 };
    if (read(s, got, sizeof got) < 2 || strncmp(got, "hi", 2)) return 40;
    /* only its own terminals in its /dev/pts */
    DIR *d = opendir("/dev/pts");
    if (!d) return 41;
    int names = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (strcmp(e->d_name, "ptmx") && strcmp(e->d_name, sname + 9)) return 42;
        names++;
    }
    closedir(d);
    if (names != 2) return 43;
    close(s);
    close(m);
    if (exists(sname)) return 44;
    /* mountinfo: the namespace's root is the tmpfs, nothing from before */
    char line[512];
    if (!mountinfo_line("/", line, sizeof line) || !strstr(line, "- tmpfs ")) return 45;
    if (sbx_read_file("/proc/self/mountinfo", (char[4096]){ 0 }, 4096) <= 0) return 46;
    return 0;
}

T(bubblewrap_pivots_into_a_new_root)
{
    prepare();
    CHECK_EQ(as_user_child(bwrap_inside), 0);
}

static int proc_needs_a_visible_proc(void)
{
    if (sandbox(CLONE_NEWPID)) return 1;
    pid_t c = fork();
    if (c != 0) return c < 0 ? 2 : status_of(c);
    if (mount("proc", TDIR "/a", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL)) return 3;
    if (umount2(TDIR "/a", 0)) return 4;
    return 0;
}

static int proc_hidden(void)
{
    /* outside, as root: a part of /proc covered */
    if (unshare(CLONE_NEWNS)) return 1;
    if (mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL)) return 2;
    if (mount("tmpfs", "/proc/sys", "tmpfs", 0, NULL)) return 3;
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(100);
        if (sandbox(CLONE_NEWPID)) _exit(4);
        pid_t c = fork();
        if (c != 0) _exit(c < 0 ? 5 : status_of(c));
        errno = 0;
        if (mount("proc", TDIR "/a", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) != -1 || errno != EPERM) _exit(6);
        _exit(0);
    }
    return status_of(p);
}

T(proc_only_where_it_reveals_nothing)
{
    prepare();
    CHECK_EQ(as_user_child(proc_needs_a_visible_proc), 0);
    CHECK_EQ(in_child(proc_hidden), 0);
    /* and none of that outside */
    struct stat a, b;
    CHECK_EQ(stat("/proc/sys", &a), 0);
    CHECK_EQ(stat("/proc", &b), 0);
    CHECK(a.st_dev == b.st_dev);
}

/* ---- nodev, noexec, nosuid ---- */

__attribute__((constructor)) static void euid_probe(void)
{
    if (!getenv("MNTNS_PROBE")) return;
    _exit(geteuid() == 0 ? 10 : 20);
}

static int copy_self(const char *to, mode_t mode)
{
    int in = open("/proc/self/exe", O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (in < 0 || out < 0) return -1;
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)n) != n) return -1;
    close(in);
    close(out);
    return chmod(to, mode);
}

static int run_probe(const char *path)
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(1);
        char *argv[] = { (char *)path, NULL };
        char *envp[] = { "MNTNS_PROBE=1", NULL };
        execve(path, argv, envp);
        _exit(errno == EACCES ? 30 : 3);
    }
    return status_of(p);
}

static int mount_flags_obeyed(void)
{
    if (unshare(CLONE_NEWNS)) return 1;
    if (mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL)) return 2;
    if (mount("tmpfs", TDIR "/a", "tmpfs", 0, NULL)) return 3;
    if (mkdir(TDIR "/a/plain", 0755) || mkdir(TDIR "/a/flags", 0755)) return 4;
    if (copy_self(TDIR "/a/plain/suid", 04755)) return 5;
    if (mknod(TDIR "/a/plain/null", S_IFCHR | 0666, makedev(1, 3))) return 6;
    if (run_probe(TDIR "/a/plain/suid") != 10) return 7;
    /* the same files through a nosuid, nodev, noexec view */
    if (mount(TDIR "/a/plain", TDIR "/a/flags", NULL, MS_BIND, NULL)) return 8;
    if (mount("none", TDIR "/a/flags", NULL, MS_REMOUNT | MS_BIND | MS_NOSUID, NULL)) return 9;
    if (run_probe(TDIR "/a/flags/suid") != 20) return 10;
    if (mount("none", TDIR "/a/flags", NULL, MS_REMOUNT | MS_BIND | MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL))
        return 11;
    errno = 0;
    if (open(TDIR "/a/flags/null", O_WRONLY) != -1 || errno != EACCES) return 12;
    int fd = open(TDIR "/a/plain/null", O_WRONLY);
    if (fd < 0) return 13;
    close(fd);
    if (run_probe(TDIR "/a/flags/suid") != 30) return 14;
    /* mapped executable: refused now and later */
    fd = open(TDIR "/a/flags/suid", O_RDONLY);
    if (fd < 0) return 15;
    errno = 0;
    if (mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0) != MAP_FAILED || errno != EPERM) return 16;
    void *p = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) return 17;
    errno = 0;
    if (mprotect(p, 4096, PROT_READ | PROT_EXEC) != -1 || errno != EACCES) return 18;
    munmap(p, 4096);
    close(fd);
    fd = open(TDIR "/a/plain/suid", O_RDONLY);
    p = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) return 19;
    munmap(p, 4096);
    close(fd);
    struct statvfs sv;
    if (statvfs(TDIR "/a/flags", &sv) || !(sv.f_flag & ST_NOEXEC)) return 20;
    return 0;
}

T(nosuid_nodev_noexec)
{
    prepare();
    CHECK_EQ(in_child(mount_flags_obeyed), 0);
}

/* ---- setns into a mount namespace ---- */

static int setns_back(void)
{
    int outside = open("/proc/self/ns/mnt", O_RDONLY);
    if (outside < 0) return 1;
    if (unshare(CLONE_NEWNS)) return 2;
    if (mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL)) return 3;
    if (mount("tmpfs", TDIR "/a", "tmpfs", 0, NULL)) return 4;
    int fd = open(TDIR "/a/mark", O_CREAT | O_WRONLY, 0644);
    if (fd < 0) return 5;
    close(fd);
    char a[64], b[64];
    if (readlink("/proc/self/ns/mnt", a, sizeof a) <= 0) return 6;
    if (syscall(SYS_setns, outside, CLONE_NEWNS)) return 7;
    ssize_t n = readlink("/proc/self/ns/mnt", b, sizeof b - 1);
    if (n <= 0) return 8;
    b[n] = 0;
    if (!strncmp(a, b, (size_t)n)) return 9;
    if (exists(TDIR "/a/mark")) return 10;
    /* the wrong kind */
    errno = 0;
    if (syscall(SYS_setns, outside, CLONE_NEWUTS) != -1 || errno != EINVAL) return 11;
    return 0;
}

T(setns_returns_to_a_namespace)
{
    prepare();
    CHECK_EQ(in_child(setns_back), 0);
    CHECK(!exists(TDIR "/a/mark"));
}

T_MAIN("mntns",
       TCASE(mounts_stay_inside),
       TCASE(names_change_in_every_namespace),
       TCASE(mountinfo_shows_the_namespace),
       TCASE(copies_from_outside_are_locked),
       TCASE(locked_flags_stay),
       TCASE(bind_mounts_and_read_only_views),
       TCASE(propagation_flags),
       TCASE(bubblewrap_pivots_into_a_new_root),
       TCASE(proc_only_where_it_reveals_nothing),
       TCASE(nosuid_nodev_noexec),
       TCASE(setns_returns_to_a_namespace))
