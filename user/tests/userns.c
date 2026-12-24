/*
 * userns: user namespaces and capabilities, as an unprivileged sandbox
 * (bubblewrap, Chromium's zygote, Firefox's content process) uses them.
 *
 * An ordinary user makes a user namespace and is root there with every
 * capability, but only after mapping its ids, and then only over what the
 * namespace owns: files from outside keep their owners' rules.  The
 * uid_map/gid_map/setgroups writing rules; ids seen through the maps
 * (getuid, stat, /proc/self/status); the parent writing a child's maps;
 * capabilities that do not reach the parent namespace; capset, the
 * bounding set, ambient capabilities, KEEPCAPS and what setuid does to
 * the sets; no_new_privs against a set-user-id program; /proc/self/ns.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"
#include <sched.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <grp.h>

#define UID 1000
#define GID 1000
#define TDIR "/tmp/userns"

static int as_user_child(int (*fn)(void))
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(GID) || setuid(UID)) _exit(100);
        _exit(fn());
    }
    int st = -1;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

static int in_child(int (*fn)(void))
{
    pid_t p = fork();
    if (p == 0) _exit(fn());
    int st = -1;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

/* unshare a user namespace and become its root ("0 1000 1"). */
static int become_ns_root(void)
{
    if (unshare(CLONE_NEWUSER)) return 1;
    if (sbx_write_file("/proc/self/setgroups", "deny\n") < 0) return 2;
    if (sbx_write_file("/proc/self/uid_map", "0 1000 1\n") < 0) return 3;
    if (sbx_write_file("/proc/self/gid_map", "0 1000 1\n") < 0) return 4;
    return 0;
}

static int unmapped(void)
{
    if (unshare(CLONE_NEWUSER)) return 1;
    /* before the maps: the overflow ids, but every capability */
    if (getuid() != 65534 || getgid() != 65534) return 2;
    if ((sbx_caps(0) & CAP_ALL) != CAP_ALL) return 3;
    char buf[256];
    if (sbx_read_file("/proc/self/uid_map", buf, sizeof buf) != 0) return 4;
    /* gid_map before setgroups is denied: refused */
    errno = 0;
    if (sbx_write_file("/proc/self/gid_map", "0 1000 1\n") != -1 || errno != EPERM) return 5;
    /* another uid than our own: refused */
    errno = 0;
    if (sbx_write_file("/proc/self/uid_map", "0 0 1\n") != -1 || errno != EPERM) return 6;
    errno = 0;
    if (sbx_write_file("/proc/self/uid_map", "0 1000 2\n") != -1 || errno != EPERM) return 7;
    if (sbx_write_file("/proc/self/uid_map", "0 1000 1\n") < 0) return 8;
    /* once only */
    errno = 0;
    if (sbx_write_file("/proc/self/uid_map", "0 1000 1\n") != -1 || errno != EPERM) return 9;
    if (getuid() != 0 || geteuid() != 0) return 10;
    if (sbx_read_file("/proc/self/uid_map", buf, sizeof buf) <= 0) return 11;
    if (!strstr(buf, "         0       1000          1")) return 12;
    if (sbx_write_file("/proc/self/setgroups", "deny") < 0) return 13;
    if (sbx_write_file("/proc/self/setgroups", "allow") != -1) return 14;
    if (sbx_write_file("/proc/self/gid_map", "0 1000 1\n") < 0) return 15;
    if (getgid() != 0) return 16;
    errno = 0;
    if (setgroups(0, NULL) != -1 || errno != EPERM) return 17;   /* denied for good */
    /* bad lines */
    return 0;
}

T(unprivileged_namespace_and_maps)
{
    CHECK_EQ(as_user_child(unmapped), 0);
}

static int bad_maps(void)
{
    if (unshare(CLONE_NEWUSER)) return 1;
    const char *bad[] = { "", "0 1000\n", "x 1000 1\n", "0 1000 0\n", "4294967295 1000 2\n", "0 1000 1 2\n" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        errno = 0;
        if (sbx_write_file("/proc/self/uid_map", bad[i]) != -1 || errno != EINVAL) return 10 + (int)i;
    }
    return 0;
}

T(malformed_maps)
{
    CHECK_EQ(as_user_child(bad_maps), 0);
}

static int ns_root_limits(void)
{
    if (become_ns_root()) return 1;
    /* our own file: we are its owner; root's file: still not ours */
    struct stat st;
    if (stat(TDIR "/root-only", &st)) return 2;
    if (st.st_uid != 65534 || st.st_gid != 65534) return 3;     /* not mapped here */
    if (stat(TDIR "/mine", &st) || st.st_uid != 0) return 4;    /* uid 1000 is our 0 */
    errno = 0;
    if (open(TDIR "/root-only", O_RDONLY) != -1 || errno != EACCES) return 5;
    int fd = open(TDIR "/mine", O_RDWR);
    if (fd < 0) return 6;
    close(fd);
    /* chown to an unmapped id: EINVAL; to a mapped one: allowed */
    errno = 0;
    if (chown(TDIR "/mine", 5, -1) != -1 || errno != EINVAL) return 7;
    if (chown(TDIR "/mine", 0, 0)) return 8;
    /* capabilities do not reach the first namespace */
    errno = 0;
    if (sethostname("x", 1) != -1 || errno != EPERM) return 9;   /* the uts ns is not ours */
    if (mknod(TDIR "/dev", S_IFCHR | 0600, makedev(1, 3)) != -1) return 10;
    if (kill(1, 0) != -1 || errno != EPERM) return 11;          /* init is root's */
    /* ...but setuid within the namespace works: only id 0 is mapped */
    errno = 0;
    if (setuid(5) != -1 || errno != EINVAL) return 12;
    if (setuid(0)) return 13;
    return 0;
}

T(namespace_root_is_not_root)
{
    mkdir(TDIR, 0755);
    chmod(TDIR, 0755);
    int fd = open(TDIR "/root-only", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    close(fd);
    fd = open(TDIR "/mine", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    close(fd);
    CHECK_EQ(chown(TDIR "/mine", UID, GID), 0);
    CHECK_EQ(as_user_child(ns_root_limits), 0);
    unlink(TDIR "/root-only");
    unlink(TDIR "/mine");
    unlink(TDIR "/dev");
}

static int new_uts(void)
{
    errno = 0;
    if (unshare(CLONE_NEWUTS) != -1 || errno != EPERM) return 1;     /* needs CAP_SYS_ADMIN */
    if (unshare(CLONE_NEWUSER | CLONE_NEWUTS)) return 2;
    if (sethostname("sandbox", 7)) return 3;
    struct utsname u;
    uname(&u);
    if (strcmp(u.nodename, "sandbox")) return 4;
    return 0;
}

T(user_namespace_owns_new_uts)
{
    struct utsname before, after;
    uname(&before);
    CHECK_EQ(as_user_child(new_uts), 0);
    uname(&after);
    CHECK(!strcmp(before.nodename, after.nodename));
}

static int child_waits(void *arg)
{
    int *p = arg;
    char c;
    close(p[1]);
    if (read(p[0], &c, 1) != 1) return 1;
    /* the parent has written our maps */
    if (getuid() != 0 || getgid() != 0) return 2;
    return 0;
}

static int parent_maps(void)
{
    int p[2];
    if (pipe(p)) return 1;
    static char stack[64 * 1024];
    pid_t c = clone(child_waits, stack + sizeof stack, CLONE_NEWUSER | SIGCHLD, p);
    if (c < 0) return 2;
    close(p[0]);
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/uid_map", c);
    if (sbx_write_file(path, "0 1000 1\n") < 0) return 3;
    snprintf(path, sizeof path, "/proc/%d/setgroups", c);
    if (sbx_write_file(path, "deny\n") < 0) return 4;
    snprintf(path, sizeof path, "/proc/%d/gid_map", c);
    if (sbx_write_file(path, "0 1000 1\n") < 0) return 5;
    if (write(p[1], "x", 1) != 1) return 6;
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st)) return 10 + (WIFEXITED(st) ? WEXITSTATUS(st) : 50);
    return 0;
}

T(parent_writes_child_maps)
{
    CHECK_EQ(as_user_child(parent_maps), 0);
}

static int ns_links(void)
{
    char a[64], b[64];
    ssize_t n = readlink("/proc/self/ns/user", a, sizeof a - 1);
    if (n <= 0) return 1;
    a[n] = 0;
    if (strncmp(a, "user:[", 6)) return 2;
    if (unshare(CLONE_NEWUSER)) return 3;
    n = readlink("/proc/self/ns/user", b, sizeof b - 1);
    if (n <= 0) return 4;
    b[n] = 0;
    if (!strcmp(a, b)) return 5;
    /* the old namespace cannot be entered again: no capability there */
    int fd = open("/proc/1/ns/user", O_RDONLY);
    if (fd >= 0 && syscall(SYS_setns, fd, CLONE_NEWUSER) != -1) return 6;
    if (readlink("/proc/self/ns/pid", a, sizeof a) <= 0) return 7;
    struct stat s1, s2;
    if (stat("/proc/self/ns/uts", &s1) || stat("/proc/self/ns/uts", &s2) || s1.st_ino != s2.st_ino) return 8;
    return 0;
}

T(namespace_files)
{
    CHECK_EQ(as_user_child(ns_links), 0);
}

static int drop_override(void)
{
    /* root without CAP_DAC_OVERRIDE and CAP_DAC_READ_SEARCH is held to the bits */
    uint64_t keep = CAP_ALL & ~((1ULL << CAP_DAC_OVERRIDE) | (1ULL << CAP_DAC_READ_SEARCH));
    if (sbx_capset(keep, keep, 0)) return 1;
    errno = 0;
    if (open(TDIR "/theirs", O_RDONLY) != -1 || errno != EACCES) return 2;
    /* nor may it raise them again */
    if (sbx_capset(CAP_ALL, CAP_ALL, 0) != -1) return 3;
    if (sbx_capset(keep, keep & ~(1ULL << CAP_KILL), 0) != -1) return 4;    /* effective within permitted */
    return 0;
}

T(capset_drops_for_good)
{
    mkdir(TDIR, 0755);
    int fd = open(TDIR "/theirs", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    close(fd);
    CHECK_EQ(chown(TDIR "/theirs", UID, GID), 0);
    CHECK_EQ(in_child(drop_override), 0);
    unlink(TDIR "/theirs");
}

static int setuid_caps(void)
{
    if (sbx_caps(1) != CAP_ALL) return 1;
    if (prctl(PR_CAPBSET_READ, CAP_SYS_ADMIN, 0, 0, 0) != 1) return 2;
    if (prctl(PR_CAPBSET_DROP, CAP_SYS_ADMIN, 0, 0, 0)) return 3;
    if (prctl(PR_CAPBSET_READ, CAP_SYS_ADMIN, 0, 0, 0) != 0) return 4;
    /* KEEPCAPS: permitted stays across setuid, effective goes */
    if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0)) return 5;
    if (setresuid(UID, UID, UID)) return 6;
    if (sbx_caps(0) != 0) return 7;
    if (sbx_caps(1) != CAP_ALL) return 8;
    /* ambient: needs permitted and inheritable */
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_KILL, 0, 0) != -1) return 9;
    if (sbx_capset(0, CAP_ALL, 1ULL << CAP_KILL)) return 10;
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_KILL, 0, 0)) return 11;
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, CAP_KILL, 0, 0) != 1) return 12;
    /* dropping inheritable takes it out of ambient */
    if (sbx_capset(0, CAP_ALL, 0)) return 13;
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, CAP_KILL, 0, 0) != 0) return 14;
    return 0;
}

T(setuid_and_capability_sets)
{
    CHECK_EQ(in_child(setuid_caps), 0);
}

static int plain_setuid(void)
{
    if (setuid(UID)) return 1;
    if (sbx_caps(0) || sbx_caps(1)) return 2;           /* all gone without KEEPCAPS */
    if (setuid(0) != -1) return 3;
    return 0;
}

T(setuid_clears_capabilities)
{
    CHECK_EQ(in_child(plain_setuid), 0);
}

/* exec of a set-user-id copy of ourselves: euid 0 unless no_new_privs */
__attribute__((constructor)) static void euid_probe(void)
{
    if (!getenv("USERNS_PROBE")) return;
    _exit(geteuid() == 0 ? 10 : 20);
}

static int run_setuid(int nnp)
{
    pid_t p = fork();
    if (p == 0) {
        if (setgid(GID) || setuid(UID)) _exit(1);
        if (nnp && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) _exit(2);
        char *argv[] = { TDIR "/suid", NULL };
        char *envp[] = { "USERNS_PROBE=1", NULL };
        execve(argv[0], argv, envp);
        _exit(3);
    }
    int st;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}

T(no_new_privs_against_setuid)
{
    mkdir(TDIR, 0755);
    /* a set-user-id root copy of this program */
    int in = open("/proc/self/exe", O_RDONLY), out = open(TDIR "/suid", O_WRONLY | O_CREAT | O_TRUNC, 0755);
    CHECK(in >= 0 && out >= 0);
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0) CHECK_EQ(write(out, buf, n), n);
    close(in);
    close(out);
    CHECK_EQ(chmod(TDIR "/suid", 04755), 0);
    CHECK_EQ(run_setuid(0), 10);
    CHECK_EQ(run_setuid(1), 20);
    unlink(TDIR "/suid");
}

static int chroot_no_userns(void)
{
    if (chroot(TDIR)) return 1;
    errno = 0;
    if (unshare(CLONE_NEWUSER) != -1 || errno != EPERM) return 2;
    return 0;
}

T(chrooted_may_not_make_one)
{
    mkdir(TDIR, 0755);
    CHECK_EQ(in_child(chroot_no_userns), 0);
}

static int bad_combinations(void)
{
    errno = 0;
    if (syscall(SYS_clone, CLONE_NEWUSER | CLONE_FS | SIGCHLD, 0, 0, 0, 0) != -1 || errno != EINVAL) return 1;
    errno = 0;
    if (syscall(SYS_clone, CLONE_NEWNS | CLONE_FS | SIGCHLD, 0, 0, 0, 0) != -1 || errno != EINVAL) return 3;

    errno = 0;
    if (unshare(0x80 /* CLONE_NEWTIME */) != -1 || errno != EINVAL) return 2;
    return 0;
}

T(flag_combinations)
{
    CHECK_EQ(as_user_child(bad_combinations), 0);
}

T_MAIN("userns",
       TCASE(unprivileged_namespace_and_maps),
       TCASE(malformed_maps),
       TCASE(namespace_root_is_not_root),
       TCASE(user_namespace_owns_new_uts),
       TCASE(parent_writes_child_maps),
       TCASE(namespace_files),
       TCASE(capset_drops_for_good),
       TCASE(setuid_and_capability_sets),
       TCASE(setuid_clears_capabilities),
       TCASE(no_new_privs_against_setuid),
       TCASE(chrooted_may_not_make_one),
       TCASE(flag_combinations))
