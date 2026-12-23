/*
 * perms: users, groups and file permissions.
 *
 * Linux programs run as an ordinary user (uid 1000), and some refuse to
 * run as root at all (Steam).  These tests hold the kernel to Linux's
 * rules for such a user: the mode bits for owner, group and others with
 * supplementary groups, search permission on every directory of a path,
 * the sticky bit, who may chmod, chown and set times, access() with the
 * real ids, set-user-id programs (and AT_SECURE), who may signal whom,
 * connecting to a unix socket, files taking their creator's ids (and a
 * set-group-id directory's group), /proc/self/status, and root still
 * passing every check but running a file no one may execute.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <sys/auxv.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <utime.h>

#define TDIR "/tmp/perms"
#define UID 1000
#define GID 1000

static void put(const char *path, const char *text, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    if (write(fd, text, strlen(text)) < 0) {}
    close(fd);
    chmod(path, mode);
}

static void rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        chmod(path, 0755);
        DIR *d = opendir(path);
        struct dirent *de;
        while (d && (de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char sub[512];
            snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
            rm_rf(sub);
        }
        if (d) closedir(d);
        rmdir(path);
    } else {
        unlink(path);
    }
}

static void fresh(void)
{
    rm_rf(TDIR);
    mkdir(TDIR, 0755);
    errno = 0;
}

/* Run fn as uid 1000 (group 1000, also in the groups given) in a child;
 * its exit status, 0 when every step it checks went as expected. */
static int as_user(int (*fn)(void), const gid_t *groups, int ngroups)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (setgroups((size_t)ngroups, groups) || setgid(GID) || setuid(UID)) _exit(100);
        _exit(fn());
    }
    int st = -1;
    if (waitpid(pid, &st, 0) != pid) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

/* ---- mode bits ---- */

static int user_modes(void)
{
    int bad = 0;
    if (open(TDIR "/secret", O_RDONLY) >= 0 || errno != EACCES) bad |= 1;         /* 0600 root */
    if (open(TDIR "/public", O_RDONLY) < 0) bad |= 2;                              /* 0644 root */
    if (open(TDIR "/public", O_WRONLY) >= 0 || errno != EACCES) bad |= 4;
    if (open(TDIR "/public", O_RDONLY | O_TRUNC) >= 0 || errno != EACCES) bad |= 8;
    if (open(TDIR "/group", O_RDWR) < 0) bad |= 16;                                /* 0660 root:44, we are in 44 */
    if (open(TDIR "/new", O_WRONLY | O_CREAT, 0644) >= 0 || errno != EACCES) bad |= 32;   /* the directory is root's */
    if (mkdir(TDIR "/d", 0755) == 0 || errno != EACCES) bad |= 64;
    if (unlink(TDIR "/public") == 0 || errno != EACCES) bad |= 128;
    return bad;
}

T(mode_bits)
{
    fresh();
    put(TDIR "/secret", "s", 0600);
    put(TDIR "/public", "p", 0644);
    put(TDIR "/group", "g", 0660);
    CHECK(chown(TDIR "/group", 0, 44) == 0);
    gid_t groups[] = { 44 };
    CHECK_EQ(as_user(user_modes, groups, 1), 0);
    /* not in the group: no access */
    CHECK_EQ(as_user(user_modes, NULL, 0) & 16, 16);
}

static int user_search(void)
{
    int bad = 0;
    if (open(TDIR "/closed/f", O_RDONLY) >= 0 || errno != EACCES) bad |= 1;  /* 0700 directory */
    struct stat st;
    if (stat(TDIR "/closed/f", &st) == 0 || errno != EACCES) bad |= 2;
    if (chdir(TDIR "/closed") == 0 || errno != EACCES) bad |= 4;
    if (open(TDIR "/listonly", O_RDONLY | O_DIRECTORY) < 0) bad |= 8;      /* 0744: may read the names */
    if (stat(TDIR "/listonly/f", &st) == 0 || errno != EACCES) bad |= 16; /* but not go in */
    if (stat(TDIR "/goonly/f", &st) != 0) bad |= 32;                       /* 0711: may go in */
    if (open(TDIR "/goonly", O_RDONLY | O_DIRECTORY) >= 0 || errno != EACCES) bad |= 64;
    return bad;
}

T(directory_search)
{
    fresh();
    mkdir(TDIR "/closed", 0700);
    put(TDIR "/closed/f", "x", 0644);
    mkdir(TDIR "/listonly", 0744);
    put(TDIR "/listonly/f", "x", 0644);
    mkdir(TDIR "/goonly", 0711);
    put(TDIR "/goonly/f", "x", 0644);
    CHECK_EQ(as_user(user_search, NULL, 0), 0);
}

static int user_tmp(void)
{
    int bad = 0;
    int fd = open(TDIR "/tmp/mine", O_WRONLY | O_CREAT, 0644);
    if (fd < 0) return 1;
    close(fd);
    struct stat st;
    if (stat(TDIR "/tmp/mine", &st) || st.st_uid != UID || st.st_gid != GID) bad |= 2;
    if (unlink(TDIR "/tmp/roots") == 0 || errno != EPERM) bad |= 4;           /* sticky */
    if (rename(TDIR "/tmp/roots", TDIR "/tmp/x") == 0 || errno != EPERM) bad |= 8;
    if (unlink(TDIR "/tmp/mine") != 0) bad |= 16;
    if (mkdir(TDIR "/tmp/mydir", 0755) != 0) bad |= 32;
    /* /tmp itself: tmpfs is open to everyone */
    char p[64];
    snprintf(p, sizeof p, "/tmp/perms-user-%d", (int)getpid());
    fd = open(p, O_WRONLY | O_CREAT, 0600);
    if (fd < 0) bad |= 64;
    else { close(fd); unlink(p); }
    return bad;
}

T(sticky_directory)
{
    fresh();
    mkdir(TDIR "/tmp", 01777);
    chmod(TDIR "/tmp", 01777);
    put(TDIR "/tmp/roots", "r", 0666);
    CHECK_EQ(as_user(user_tmp, NULL, 0), 0);
    struct stat st;
    CHECK(stat(TDIR "/tmp/mydir", &st) == 0 && st.st_uid == UID);
    CHECK(stat("/tmp", &st) == 0 && (st.st_mode & 07777) == 01777);
}

/* ---- owners ---- */

static int user_owner(void)
{
    int bad = 0;
    if (chmod(TDIR "/public", 0666) == 0 || errno != EPERM) bad |= 1;      /* root's */
    if (chmod(TDIR "/mine", 0600) != 0) bad |= 2;                          /* ours */
    if (chown(TDIR "/mine", 0, -1) == 0 || errno != EPERM) bad |= 4;       /* no giving away */
    if (chown(TDIR "/mine", -1, 44) != 0) bad |= 8;                        /* to a group we are in */
    if (chown(TDIR "/mine", -1, 45) == 0 || errno != EPERM) bad |= 16;     /* but not another */
    struct utimbuf ut = { 1000, 1000 };
    if (utime(TDIR "/public", &ut) == 0 || errno != EPERM) bad |= 32;
    if (utime(TDIR "/mine", &ut) != 0) bad |= 64;
    if (utime(TDIR "/shared", NULL) != 0) bad |= 128;                      /* "now": writable is enough */
    return bad;
}

T(owners)
{
    fresh();
    put(TDIR "/public", "p", 0644);
    put(TDIR "/mine", "m", 0644);
    put(TDIR "/shared", "s", 0666);
    CHECK(chown(TDIR "/mine", UID, GID) == 0);
    gid_t groups[] = { 44 };
    CHECK_EQ(as_user(user_owner, groups, 1), 0);
    struct stat st;
    CHECK(stat(TDIR "/mine", &st) == 0 && st.st_gid == 44 && (st.st_mode & 0777) == 0600);
    /* root's chown takes set-user-id off */
    put(TDIR "/suid", "x", 04755);
    CHECK(chown(TDIR "/suid", UID, -1) == 0);
    CHECK(stat(TDIR "/suid", &st) == 0 && !(st.st_mode & S_ISUID));
}

T(setgid_directory)
{
    fresh();
    mkdir(TDIR "/team", 0777);
    CHECK(chown(TDIR "/team", 0, 44) == 0);
    CHECK(chmod(TDIR "/team", 02777) == 0);
    put(TDIR "/team/f", "x", 0644);
    mkdir(TDIR "/team/sub", 0755);
    struct stat st;
    CHECK(stat(TDIR "/team/f", &st) == 0 && st.st_gid == 44);
    CHECK(stat(TDIR "/team/sub", &st) == 0 && st.st_gid == 44 && (st.st_mode & S_ISGID));
}

/* ---- access() and set-user-id programs ---- */

static int user_access(void)
{
    int bad = 0;
    if (access(TDIR "/public", R_OK) != 0) bad |= 1;
    if (access(TDIR "/public", W_OK) == 0 || errno != EACCES) bad |= 2;
    if (access(TDIR "/secret", R_OK) == 0 || errno != EACCES) bad |= 4;
    if (access(TDIR "/public", F_OK) != 0) bad |= 8;
    return bad;
}

T(access_real_ids)
{
    fresh();
    put(TDIR "/public", "p", 0644);
    put(TDIR "/secret", "s", 0600);
    CHECK_EQ(as_user(user_access, NULL, 0), 0);
    /* effective root, real user: access() answers for the user */
    pid_t pid = fork();
    if (pid == 0) {
        if (setresuid(UID, 0, 0)) _exit(100);
        int bad = 0;
        if (access(TDIR "/secret", R_OK) == 0) bad |= 1;
        if (faccessat(AT_FDCWD, TDIR "/secret", R_OK, AT_EACCESS) != 0) bad |= 2;
        int fd = open(TDIR "/secret", O_RDONLY);                       /* open uses the effective id */
        if (fd < 0) bad |= 4;
        _exit(bad);
    }
    int st;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static const char *self_copy = TDIR "/suid-self";

static int user_suid(void)
{
    int p[2];
    if (pipe(p)) return 1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        execl(self_copy, "suid-self", "--report", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    char buf[128] = { 0 };
    ssize_t n = read(p[0], buf, sizeof buf - 1);
    close(p[0]);
    int st;
    waitpid(pid, &st, 0);
    if (n <= 0) return 2;
    unsigned ruid = 99, euid = 99, suid = 99, sec = 99;
    if (sscanf(buf, "%u %u %u %u", &ruid, &euid, &suid, &sec) != 4) return 3;
    int bad = 0;
    if (ruid != UID) bad |= 4;
    if (euid != 0) bad |= 8;
    if (suid != 0) bad |= 16;
    if (sec != 1) bad |= 32;
    return bad;
}

/* What a set-user-id copy of this program prints. */
static int report(void)
{
    uid_t r, e, s;
    getresuid(&r, &e, &s);
    printf("%u %u %u %lu\n", (unsigned)r, (unsigned)e, (unsigned)s, getauxval(AT_SECURE));
    return 0;
}

T(setuid_program)
{
    fresh();
    {
        int in = open("/proc/self/exe", O_RDONLY), out = open(self_copy, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        char b[8192];
        ssize_t n;
        while (in >= 0 && out >= 0 && (n = read(in, b, sizeof b)) > 0)
            if (write(out, b, (size_t)n) != n) break;
        close(in), close(out);
    }
    CHECK(chmod(self_copy, 04755) == 0);
    CHECK_EQ(as_user(user_suid, NULL, 0), 0);
    /* without the bit, the program runs as its caller */
    CHECK(chmod(self_copy, 0755) == 0);
    CHECK_EQ(as_user(user_suid, NULL, 0), 8 | 16 | 32);
    /* a file no one may execute stays unrun, even by root */
    CHECK(chmod(self_copy, 0644) == 0);
    CHECK_ERR(execl(self_copy, "x", (char *)NULL), EACCES);
}

/* ---- processes ---- */

static int user_signals(void)
{
    int bad = 0;
    if (kill(1, SIGTERM) == 0 || errno != EPERM) bad |= 1;
    if (kill(1, 0) == 0 || errno != EPERM) bad |= 2;
    if (kill(getpid(), 0) != 0) bad |= 4;
    if (sethostname("x", 1) == 0 || errno != EPERM) bad |= 8;
    if (chroot("/") == 0 || errno != EPERM) bad |= 16;
    if (mknod(TDIR "/tmp/dev", S_IFCHR | 0666, 0x0103) == 0 || errno != EPERM) bad |= 32;
    char buf[2048] = { 0 };
    int fd = open("/proc/self/status", O_RDONLY);
    if (fd < 0 || read(fd, buf, sizeof buf - 1) <= 0) bad |= 64;
    if (fd >= 0) close(fd);
    if (!strstr(buf, "Uid:\t1000\t1000\t1000\t1000")) bad |= 128;
    if (!strstr(buf, "CapEff:\t0000000000000000")) bad |= 128;
    return bad;
}

T(processes)
{
    fresh();
    mkdir(TDIR "/tmp", 01777);
    chmod(TDIR "/tmp", 01777);
    CHECK_EQ(as_user(user_signals, NULL, 0), 0);
}

static int user_connect(void)
{
    int bad = 0;
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strcpy(a.sun_path, TDIR "/closed.sock");
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0 || errno != EACCES) bad |= 1;
    close(s);
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    strcpy(a.sun_path, TDIR "/open.sock");
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) bad |= 2;
    close(s);
    return bad;
}

T(unix_socket)
{
    fresh();
    int ls[2];
    const char *names[2] = { TDIR "/closed.sock", TDIR "/open.sock" };
    for (int i = 0; i < 2; i++) {
        ls[i] = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        strcpy(a.sun_path, names[i]);
        CHECK(bind(ls[i], (struct sockaddr *)&a, sizeof a) == 0);
        CHECK(listen(ls[i], 4) == 0);
    }
    CHECK(chmod(names[0], 0755) == 0);
    CHECK(chmod(names[1], 0777) == 0);
    CHECK_EQ(as_user(user_connect, NULL, 0), 0);
    close(ls[0]);
    close(ls[1]);
}

T(root_passes)
{
    fresh();
    put(TDIR "/none", "n", 0000);
    int fd = open(TDIR "/none", O_RDWR);
    CHECK(fd >= 0);
    if (fd >= 0) close(fd);
    mkdir(TDIR "/shut", 0000);
    put(TDIR "/shut/f", "x", 0000);
    struct stat st;
    CHECK(stat(TDIR "/shut/f", &st) == 0);
    CHECK(access(TDIR "/none", R_OK | W_OK) == 0);
    CHECK_ERR(access(TDIR "/none", X_OK), EACCES);
    rm_rf(TDIR);
    errno = 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--report")) return report();
    static const struct t_case cases[] = {
        TCASE(mode_bits), TCASE(directory_search), TCASE(sticky_directory), TCASE(owners),
        TCASE(setgid_directory), TCASE(access_real_ids), TCASE(setuid_program), TCASE(processes),
        TCASE(unix_socket), TCASE(root_passes),
    };
    return t_run("perms", cases, (int)(sizeof cases / sizeof cases[0]));
}
