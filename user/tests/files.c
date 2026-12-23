/*
 * files: the file system through Linux system calls.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/syscall.h>
#include <poll.h>
#include <sys/mount.h>

/* The directory to work in: FILES_TEST_DIR, so the disk test can run
 * these cases on DittoFS too, or /tmp/files-test. */
static const char *dir(void)
{
    const char *d = getenv("FILES_TEST_DIR");
    return d && *d ? d : "/tmp/files-test";
}
#define D dir()

static char *cat2(const char *a, const char *b)
{
    static char buf[512];
    snprintf(buf, sizeof buf, "%s%s", a, b);
    return buf;
}

static void put(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, s, strlen(s)), (long)strlen(s));
    CHECK_EQ(close(fd), 0);
}

static int get(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int r = read(fd, buf, n - 1);
    buf[r < 0 ? 0 : r] = 0;
    close(fd);
    return r;
}

T(setup)
{
    mkdir("/tmp", 01777);
    CHECK_EQ(mkdir(D, 0755), 0);
    CHECK_ERR(mkdir(D, 0755), EEXIST);
    CHECK_EQ(chdir(D), 0);
}

T(create_read_write)
{
    char buf[64];
    put("a.txt", "안녕, Ditto");
    CHECK_EQ(get("a.txt", buf, sizeof buf), (long)strlen("안녕, Ditto"));
    CHECK_EQ(strcmp(buf, "안녕, Ditto"), 0);

    int fd = open("a.txt", O_RDWR);
    CHECK(fd >= 0);
    CHECK_EQ(lseek(fd, 0, SEEK_END), (long)strlen("안녕, Ditto"));
    CHECK_EQ(write(fd, "!", 1), 1);
    CHECK_EQ(lseek(fd, 0, SEEK_SET), 0);
    CHECK_EQ(pread(fd, buf, 3, 0), 3);
    CHECK_EQ(memcmp(buf, "안", 3), 0);
    CHECK_EQ(pwrite(fd, "X", 1, 100), 1);           /* past the end: a hole */
    struct stat st;
    CHECK_EQ(fstat(fd, &st), 0);
    CHECK_EQ(st.st_size, 101);
    CHECK(S_ISREG(st.st_mode));
    CHECK_EQ(pread(fd, buf, 4, 60), 4);
    CHECK(buf[0] == 0 && buf[3] == 0);               /* the hole reads as zeros */
    CHECK_EQ(close(fd), 0);
    CHECK_ERR(close(fd), EBADF);
}

T(append_and_trunc)
{
    char buf[64];
    int fd = open("b.txt", O_WRONLY | O_CREAT | O_APPEND, 0600);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "one ", 4), 4);
    CHECK_EQ(lseek(fd, 0, SEEK_SET), 0);
    CHECK_EQ(write(fd, "two", 3), 3);                /* O_APPEND ignores the offset */
    close(fd);
    get("b.txt", buf, sizeof buf);
    CHECK_EQ(strcmp(buf, "one two"), 0);
    CHECK_EQ(truncate("b.txt", 3), 0);
    get("b.txt", buf, sizeof buf);
    CHECK_EQ(strcmp(buf, "one"), 0);
    fd = open("b.txt", O_WRONLY | O_TRUNC);
    close(fd);
    struct stat st;
    CHECK_EQ(stat("b.txt", &st), 0);
    CHECK_EQ(st.st_size, 0);
    CHECK_EQ(st.st_mode & 0777, 0600);
}

T(readv_writev)
{
    int fd = open("v.txt", O_RDWR | O_CREAT | O_TRUNC, 0644);
    struct iovec w[3] = { { "deck", 4 }, { "-", 1 }, { "scheduler", 9 } };
    CHECK_EQ(writev(fd, w, 3), 14);
    char a[5] = { 0 }, b[10] = { 0 };
    struct iovec r[2] = { { a, 4 }, { b, 9 } };
    CHECK_EQ(preadv(fd, r, 2, 0), 13);
    CHECK_EQ(strcmp(a, "deck"), 0);
    CHECK_EQ(strcmp(b, "-schedule"), 0);
    close(fd);
}

T(excl_and_errors)
{
    CHECK_ERR(open("a.txt", O_CREAT | O_EXCL | O_WRONLY, 0644), EEXIST);
    CHECK_ERR(open("missing", O_RDONLY), ENOENT);
    CHECK_ERR(open("a.txt/x", O_RDONLY), ENOTDIR);
    CHECK_ERR(open(".", O_WRONLY), EISDIR);
    CHECK_ERR(open("missing/x", O_CREAT | O_WRONLY, 0644), ENOENT);
    int fd = open("a.txt", O_RDONLY);
    CHECK_ERR(write(fd, "x", 1), EBADF);
    close(fd);
    CHECK_ERR(rmdir("a.txt"), ENOTDIR);
    CHECK_ERR(unlink("."), EISDIR);
}

T(directories)
{
    CHECK_EQ(mkdir("sub", 0700), 0);
    put("sub/one", "1");
    put("sub/two", "2");
    CHECK_EQ(mkdir("sub/three", 0700), 0);

    DIR *d = opendir("sub");
    CHECK(d != NULL);
    if (!d) return;
    int seen = 0, dots = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) { dots++; continue; }
        if (!strcmp(e->d_name, "one")) { seen |= 1; CHECK_EQ(e->d_type, DT_REG); }
        if (!strcmp(e->d_name, "two")) seen |= 2;
        if (!strcmp(e->d_name, "three")) { seen |= 4; CHECK_EQ(e->d_type, DT_DIR); }
    }
    closedir(d);
    CHECK_EQ(seen, 7);
    CHECK_EQ(dots, 2);

    CHECK_ERR(rmdir("sub"), ENOTEMPTY);
    CHECK_EQ(rmdir("sub/three"), 0);
    CHECK_EQ(unlink("sub/one"), 0);
    CHECK_EQ(unlink("sub/two"), 0);
    CHECK_EQ(rmdir("sub"), 0);
    CHECK_ERR(chdir("sub"), ENOENT);
}

T(rename_and_link)
{
    char buf[16];
    put("r1", "first");
    put("r2", "second");
    CHECK_EQ(rename("r1", "r3"), 0);
    CHECK_ERR(access("r1", F_OK), ENOENT);
    CHECK_EQ(rename("r3", "r2"), 0);                 /* replaces r2 */
    get("r2", buf, sizeof buf);
    CHECK_EQ(strcmp(buf, "first"), 0);

    CHECK_EQ(link("r2", "hard"), 0);
    struct stat st;
    CHECK_EQ(stat("r2", &st), 0);
    CHECK_EQ(st.st_nlink, 2);
    CHECK_EQ(unlink("r2"), 0);
    get("hard", buf, sizeof buf);
    CHECK_EQ(strcmp(buf, "first"), 0);
    CHECK_EQ(unlink("hard"), 0);

    /* An open file outlives its last name. */
    put("ghost", "boo");
    int fd = open("ghost", O_RDONLY);
    CHECK_EQ(unlink("ghost"), 0);
    CHECK_EQ(read(fd, buf, 3), 3);
    CHECK_EQ(memcmp(buf, "boo", 3), 0);
    close(fd);
}

T(symlinks)
{
    char buf[64];
    put("target", "via link");
    CHECK_EQ(symlink("target", "ln"), 0);
    CHECK_EQ(readlink("ln", buf, sizeof buf), 6);
    CHECK_EQ(memcmp(buf, "target", 6), 0);
    get("ln", buf, sizeof buf);
    CHECK_EQ(strcmp(buf, "via link"), 0);
    struct stat st;
    CHECK_EQ(lstat("ln", &st), 0);
    CHECK(S_ISLNK(st.st_mode));
    CHECK_EQ(stat("ln", &st), 0);
    CHECK(S_ISREG(st.st_mode));
    CHECK_EQ(symlink("loop2", "loop1"), 0);
    CHECK_EQ(symlink("loop1", "loop2"), 0);
    CHECK_ERR(open("loop1", O_RDONLY), ELOOP);
    CHECK_ERR(open("ln", O_RDONLY | O_NOFOLLOW), ELOOP);
}

T(dup_and_fcntl)
{
    int fd = open("a.txt", O_RDONLY);
    int d = dup(fd);
    CHECK(d > fd);
    CHECK_EQ(lseek(fd, 3, SEEK_SET), 3);
    CHECK_EQ(lseek(d, 0, SEEK_CUR), 3);              /* dups share the offset */
    CHECK_EQ(dup2(fd, 50), 50);
    CHECK_EQ(fcntl(50, F_GETFD), 0);
    CHECK_EQ(fcntl(50, F_SETFD, FD_CLOEXEC), 0);
    CHECK_EQ(fcntl(50, F_GETFD), FD_CLOEXEC);
    CHECK_EQ(fcntl(fd, F_DUPFD, 40), 40);
    CHECK_EQ(fcntl(fd, F_GETFL) & O_ACCMODE, O_RDONLY);
    CHECK_EQ(dup3(fd, 41, O_CLOEXEC), 41);
    CHECK_EQ(fcntl(41, F_GETFD), FD_CLOEXEC);
    CHECK_ERR(dup3(fd, fd, 0), EINVAL);
    CHECK_ERR(dup(1000), EBADF);
    close(fd); close(d); close(50); close(40); close(41);
}

T(cwd_and_dotdot)
{
    char buf[256];
    CHECK_EQ(mkdir("deep", 0755), 0);
    CHECK_EQ(mkdir("deep/er", 0755), 0);
    CHECK_EQ(chdir("deep/er"), 0);
    CHECK(getcwd(buf, sizeof buf) != NULL);
    CHECK_EQ(strcmp(buf, cat2(D, "/deep/er")), 0);
    CHECK_EQ(chdir("../.."), 0);
    CHECK(getcwd(buf, sizeof buf) != NULL);
    CHECK_EQ(strcmp(buf, D), 0);
    int dfd = open("deep", O_RDONLY | O_DIRECTORY);
    CHECK(dfd >= 0);
    CHECK_EQ(mkdirat(dfd, "at", 0755), 0);
    struct stat st;
    CHECK_EQ(fstatat(dfd, "at", &st, 0), 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK_EQ(fchdir(dfd), 0);
    CHECK(getcwd(buf, sizeof buf) != NULL);
    CHECK_EQ(strcmp(buf, cat2(D, "/deep")), 0);
    close(dfd);
    CHECK_EQ(chdir(D), 0);
}

T(chmod_and_umask)
{
    mode_t old = umask(077);
    put("masked", "x");
    struct stat st;
    CHECK_EQ(stat("masked", &st), 0);
    CHECK_EQ(st.st_mode & 0777, 0600);
    umask(old);
    CHECK_EQ(chmod("masked", 0751), 0);
    CHECK_EQ(stat("masked", &st), 0);
    CHECK_EQ(st.st_mode & 07777, 0751);
}

T(dev_null_and_zero)
{
    int fd = open("/dev/null", O_RDWR);
    CHECK(fd >= 0);
    char buf[8] = "xxxxxxx";
    CHECK_EQ(write(fd, "gone", 4), 4);
    CHECK_EQ(read(fd, buf, sizeof buf), 0);
    close(fd);
    fd = open("/dev/zero", O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(read(fd, buf, sizeof buf), (long)sizeof buf);
    CHECK(buf[0] == 0 && buf[7] == 0);
    close(fd);
}

T(sendfile_copies)
{
    /* 300 KB, so the copy takes several kernel chunks. */
    int f = open("big.bin", O_CREAT | O_RDWR | O_TRUNC, 0644);
    static char data[300 * 1024];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (char)(i * 7 + i / 1000);
    CHECK_EQ(write(f, data, sizeof data), (ssize_t)sizeof data);
    int g = open("copy.bin", O_CREAT | O_RDWR | O_TRUNC, 0644);
    lseek(f, 1000, SEEK_SET);
    CHECK_EQ(syscall(SYS_sendfile, g, f, NULL, 5000), 5000);
    CHECK_EQ(lseek(f, 0, SEEK_CUR), 6000);              /* the input position moved */
    long off = 6000;
    CHECK_EQ(syscall(SYS_sendfile, g, f, &off, sizeof data), (long)sizeof data - 6000);
    CHECK_EQ(off, (long)sizeof data);
    CHECK_EQ(lseek(f, 0, SEEK_CUR), 6000);              /* with an offset it did not */
    static char back[300 * 1024];
    CHECK_EQ(pread(g, back, sizeof back, 0), (ssize_t)sizeof data - 1000);
    CHECK_EQ(memcmp(back, data + 1000, sizeof data - 1000), 0);
    off = sizeof data;
    CHECK_EQ(syscall(SYS_sendfile, g, f, &off, 10), 0);  /* at the end */
    /* Into a pipe, as a web server sends a file to a socket. */
    int p[2];
    pipe(p);
    off = 0;
    CHECK_EQ(syscall(SYS_sendfile, p[1], f, &off, 4096), 4096);
    char b[4096];
    CHECK_EQ(read(p[0], b, sizeof b), 4096);
    CHECK_EQ(memcmp(b, data, 4096), 0);
    /* Errors */
    int ro = open("copy.bin", O_RDONLY);
    CHECK_ERR(syscall(SYS_sendfile, ro, f, NULL, 1), EBADF);
    int ap = open("copy.bin", O_WRONLY | O_APPEND);
    CHECK_ERR(syscall(SYS_sendfile, ap, f, NULL, 1), EINVAL);
    off = -1;
    CHECK_ERR(syscall(SYS_sendfile, g, f, &off, 1), EINVAL);
    close(ro); close(ap); close(p[0]); close(p[1]); close(f); close(g);
}

T(copy_file_range_copies)
{
    put("src.txt", "0123456789abcdef");
    int a = open("src.txt", O_RDONLY), b = open("dst.txt", O_CREAT | O_RDWR | O_TRUNC, 0644);
    long oi = 4, oo = 2;
    CHECK_EQ(syscall(SYS_copy_file_range, a, &oi, b, &oo, 6, 0), 6);
    CHECK_EQ(oi, 10);
    CHECK_EQ(oo, 8);
    CHECK_EQ(lseek(a, 0, SEEK_CUR), 0);
    char buf[32] = { 0 };
    CHECK_EQ(pread(b, buf, sizeof buf, 0), 8);
    CHECK_EQ(memcmp(buf, "\0\0" "456789", 8), 0);
    CHECK_EQ(syscall(SYS_copy_file_range, a, NULL, b, NULL, 100, 0), 16);   /* to the end */
    CHECK_EQ(lseek(b, 0, SEEK_CUR), 16);
    CHECK_ERR(syscall(SYS_copy_file_range, a, NULL, b, NULL, 1, 1), EINVAL);
    int p[2];
    pipe(p);
    CHECK_ERR(syscall(SYS_copy_file_range, a, NULL, p[1], NULL, 1, 0), EINVAL);
    int c = open("dst.txt", O_RDWR);
    oi = 0, oo = 4;
    CHECK_ERR(syscall(SYS_copy_file_range, c, &oi, c, &oo, 8, 0), EINVAL);   /* overlap */
    oo = 8;
    CHECK_EQ(syscall(SYS_copy_file_range, c, &oi, c, &oo, 8, 0), 8);
    close(a); close(b); close(c); close(p[0]); close(p[1]);
}

/* A bind mount is another view of the same files: a name removed or
 * renamed through one view is gone from the other too (and can be made
 * again there). */
T(bind_views)
{
    struct stat st;
    mkdir("/tmp/bv", 0755);
    mkdir("/tmp/bv/a", 0755);
    mkdir("/tmp/bv/b", 0755);
    CHECK_EQ(mount("/tmp/bv/a", "/tmp/bv/b", "none", MS_BIND, NULL), 0);
    CHECK_EQ(mkdir("/tmp/bv/a/d", 0755), 0);
    CHECK_EQ(mkdir("/tmp/bv/a/d/e", 0755), 0);
    CHECK_EQ(stat("/tmp/bv/b/d/e", &st), 0);
    CHECK_EQ(rmdir("/tmp/bv/b/d/e"), 0);
    CHECK_EQ(rmdir("/tmp/bv/b/d"), 0);
    CHECK_ERR(stat("/tmp/bv/a/d", &st), ENOENT);
    CHECK_EQ(mkdir("/tmp/bv/a/d", 0755), 0);
    /* the other way, and a rename */
    int fd = open("/tmp/bv/b/d/f", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0);
    close(fd);
    CHECK_EQ(stat("/tmp/bv/a/d/f", &st), 0);
    CHECK_EQ(rename("/tmp/bv/a/d/f", "/tmp/bv/a/d/g"), 0);
    CHECK_ERR(stat("/tmp/bv/b/d/f", &st), ENOENT);
    CHECK_EQ(stat("/tmp/bv/b/d/g", &st), 0);
    CHECK_EQ(unlink("/tmp/bv/a/d/g"), 0);
    CHECK_ERR(stat("/tmp/bv/b/d/g", &st), ENOENT);
    CHECK_EQ(rmdir("/tmp/bv/a/d"), 0);
    CHECK_EQ(umount("/tmp/bv/b"), 0);
    /* the bind let go of its source: it can be removed */
    CHECK_EQ(rmdir("/tmp/bv/a"), 0);
    CHECK_EQ(rmdir("/tmp/bv/b"), 0);
    CHECK_EQ(rmdir("/tmp/bv"), 0);
}

T_MAIN("files",
       TCASE(setup), TCASE(create_read_write), TCASE(append_and_trunc),
       TCASE(readv_writev), TCASE(excl_and_errors), TCASE(directories),
       TCASE(rename_and_link), TCASE(symlinks), TCASE(dup_and_fcntl),
       TCASE(cwd_and_dotdot), TCASE(chmod_and_umask), TCASE(dev_null_and_zero),
       TCASE(sendfile_copies), TCASE(copy_file_range_copies), TCASE(bind_views))
