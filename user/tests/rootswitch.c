/*
 * rootswitch: mount --move and pivot_root, which the boot uses to make the
 * root on the disk "/" (user/sbin/init.c): a mounted file system moved
 * with what is inside it, not into itself, only a mount's root; "/"
 * changed to another file system and back, with the old root hung inside
 * the new one, the working directory and root of processes following.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#define D "/tmp/rootswitch"

static bool exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

static void put(const char *p, const char *s)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    if (write(fd, s, strlen(s)) < 0) {}
    close(fd);
}

static bool in_mounts(const char *dir)
{
    char buf[8192];
    int fd = open("/proc/mounts", O_RDONLY);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = 0;
    char want[256];
    snprintf(want, sizeof want, " %s ", dir);
    return strstr(buf, want) != NULL;
}

static int pivot(const char *nr, const char *old) { return (int)syscall(SYS_pivot_root, nr, old); }

T(move)
{
    mkdir(D, 0755);
    mkdir(D "/a", 0755);
    mkdir(D "/b", 0755);
    CHECK_EQ(mount("tmpfs", D "/a", "tmpfs", 0, NULL), 0);
    mkdir(D "/a/in", 0755);
    put(D "/a/in/x", "x");
    CHECK_EQ(mount(D "/a", D "/b", NULL, MS_MOVE, NULL), 0);
    CHECK(exists(D "/b/in/x"));
    CHECK(!exists(D "/a/in"));
    CHECK(in_mounts(D "/b"));
    CHECK(!in_mounts(D "/a"));
    /* not into itself, and only the root of a mount */
    CHECK_ERR(mount(D "/b", D "/b/in", NULL, MS_MOVE, NULL), ELOOP);
    CHECK_ERR(mount(D "/b/in", D "/a", NULL, MS_MOVE, NULL), EINVAL);
    CHECK_ERR(mount("/", D "/a", NULL, MS_MOVE, NULL), EINVAL);
    CHECK_EQ(umount(D "/b"), 0);
    rmdir(D "/a");
    rmdir(D "/b");
}

T(pivot_and_back)
{
    mkdir(D, 0755);
    mkdir(D "/new", 0755);
    CHECK_EQ(mount("tmpfs", D "/new", "tmpfs", 0, NULL), 0);
    mkdir(D "/new/old", 0755);
    put(D "/new/marker", "new root");
    put(D "/here", "old root");
    CHECK_ERR(pivot(D, D "/new/old"), EINVAL);              /* not a mount's root */
    CHECK_ERR(pivot(D "/new", "/tmp"), EINVAL);             /* put_old outside the new root */
    /* (put_old may be new_root itself, as on Linux: mntns tests that) */
    /* a child waits in its working directory, the old root */
    int p[2];
    CHECK_EQ(pipe(p), 0);
    pid_t kid = fork();
    if (kid == 0) {
        if (chdir("/")) {}
        char c;
        if (read(p[0], &c, 1)) {}
        _exit(exists("/marker") && exists("/old" D "/here") ? 0 : 1);
    }
    CHECK_EQ(chdir(D "/new"), 0);
    CHECK_EQ(pivot(".", "old"), 0);
    CHECK_EQ(chdir("/"), 0);
    CHECK(exists("/marker"));
    CHECK(exists("/old" D "/here"));
    CHECK(!exists(D "/here"));
    char cwd[256];
    CHECK(getcwd(cwd, sizeof cwd) && !strcmp(cwd, "/"));
    if (write(p[1], "g", 1)) {}
    int st = -1;
    CHECK_EQ(waitpid(kid, &st, 0), kid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);          /* its root followed too */
    /* and back: the old root again, the tmpfs where it was */
    CHECK_EQ(pivot("/old", "/old" D "/new"), 0);
    CHECK_EQ(chdir("/"), 0);
    CHECK(exists(D "/here"));
    CHECK(exists(D "/new/marker"));
    CHECK(exists("/proc/self/status"));
    CHECK(in_mounts(D "/new"));
    CHECK_EQ(umount(D "/new"), 0);
    close(p[0]);
    close(p[1]);
    unlink(D "/here");
    rmdir(D "/new");
}

T(only_root)
{
    pid_t kid = fork();
    if (kid == 0) {
        if (setuid(1000)) _exit(2);
        errno = 0;
        int r = pivot("/tmp", "/tmp");
        _exit(r == -1 && errno == EPERM ? 0 : 1);
    }
    int st = -1;
    CHECK_EQ(waitpid(kid, &st, 0), kid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

T_MAIN("rootswitch", TCASE(move), TCASE(pivot_and_back), TCASE(only_root))
