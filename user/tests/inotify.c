/*
 * inotify: file system change notification.
 *
 * Each case makes its own directory under /tmp, watches it (or files in
 * it), does something and compares the events read back with what Linux
 * reports for the same steps.  The last cases drive an inotify descriptor
 * the way libuv (Node's fs.watch) does: nonblocking, from epoll, reading
 * until EAGAIN.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

static char dir[128];
static char pbuf[4][256];
static int pnext;

/* A path in this case's directory (a few may be live at once). */
static const char *P(const char *rel)
{
    char *b = pbuf[pnext++ % 4];
    snprintf(b, sizeof pbuf[0], "%s/%s", dir, rel);
    return b;
}

static void rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) { errno = 0; return; }
    if (S_ISDIR(st.st_mode)) {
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
    errno = 0;
}

static void fresh_dir(const char *name)
{
    snprintf(dir, sizeof dir, "/tmp/inotify-%d-%s", (int)getpid(), name);
    rm_rf(dir);
    CHECK_EQ(mkdir(dir, 0755), 0);
}

static void touch(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    close(fd);
}

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

struct ev { int wd; uint32_t mask, cookie; char name[64]; };

/* Every event queued now (the descriptor must be nonblocking). */
static int drain(int in, struct ev *evs, int max)
{
    char buf[4096] __attribute__((aligned(8)));
    int n = 0;
    for (;;) {
        ssize_t r = read(in, buf, sizeof buf);
        if (r < 0) { CHECK_EQ(errno, EAGAIN); errno = 0; break; }
        for (char *p = buf; p < buf + r; ) {
            struct inotify_event *e = (struct inotify_event *)p;
            if (n < max) {
                evs[n].wd = e->wd;
                evs[n].mask = e->mask;
                evs[n].cookie = e->cookie;
                snprintf(evs[n].name, sizeof evs[n].name, "%s", e->len ? e->name : "");
                CHECK_EQ(e->len % 16, 0);
            }
            n++;
            p += sizeof *e + e->len;
        }
    }
    return n;
}

static void show(const struct ev *evs, int n)
{
    for (int i = 0; i < n; i++)
        printf("    event %d: wd %d mask %#x cookie %u name \"%s\"\n", i, evs[i].wd, evs[i].mask,
               evs[i].cookie, evs[i].name);
}

/* The events must be exactly these (wd, mask, name), in order. */
struct want { int wd; uint32_t mask; const char *name; };
static void expect(const struct ev *evs, int n, const struct want *w, int nw)
{
    bool ok = n == nw;
    for (int i = 0; ok && i < n; i++)
        ok = evs[i].wd == w[i].wd && evs[i].mask == w[i].mask && strcmp(evs[i].name, w[i].name) == 0;
    CHECK(ok);
    if (!ok) {
        show(evs, n);
        for (int i = 0; i < nw; i++)
            printf("    wanted %d: wd %d mask %#x name \"%s\"\n", i, w[i].wd, w[i].mask, w[i].name);
    }
}
#define EXPECT(evs, n, ...) do { \
    const struct want w_[] = { __VA_ARGS__ }; \
    expect(evs, n, w_, (int)(sizeof w_ / sizeof w_[0])); \
} while (0)

/* ---- the descriptor ---- */

T(init_flags)
{
    CHECK_ERR(inotify_init1(0x1234), EINVAL);
    int a = inotify_init();
    CHECK(a >= 0);
    CHECK_EQ(fcntl(a, F_GETFD) & FD_CLOEXEC, 0);
    CHECK_EQ(fcntl(a, F_GETFL) & O_NONBLOCK, 0);
    int b = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    CHECK(b >= 0);
    CHECK(fcntl(b, F_GETFD) & FD_CLOEXEC);
    CHECK(fcntl(b, F_GETFL) & O_NONBLOCK);
    char buf[256];
    CHECK_ERR(read(b, buf, sizeof buf), EAGAIN);
    CHECK_ERR(write(b, buf, 16), EBADF);          /* opened read-only, as on Linux */
    CHECK_ERR(lseek(b, 0, SEEK_SET), ESPIPE);
    int q = -1;
    CHECK_EQ(ioctl(b, FIONREAD, &q), 0);
    CHECK_EQ(q, 0);
    char link[64], path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", b);
    ssize_t n = readlink(path, link, sizeof link - 1);
    CHECK(n > 0);
    if (n > 0) { link[n] = 0; CHECK(strstr(link, "inotify") != NULL); }
    close(a);
    close(b);
}

T(add_watch_errors)
{
    fresh_dir("errors");
    touch(P("f"));
    CHECK_EQ(symlink("f", P("l")), 0);
    int in = inotify_init1(IN_NONBLOCK);
    CHECK_ERR(inotify_add_watch(-1, dir, IN_CREATE), EBADF);
    int pfd[2];
    CHECK_EQ(pipe(pfd), 0);
    CHECK_ERR(inotify_add_watch(pfd[0], dir, IN_CREATE), EINVAL);
    CHECK_ERR(inotify_rm_watch(pfd[0], 1), EINVAL);
    close(pfd[0]);
    close(pfd[1]);
    CHECK_ERR(inotify_add_watch(in, P("missing"), IN_CREATE), ENOENT);
    CHECK_ERR(inotify_add_watch(in, dir, 0), EINVAL);
    CHECK_ERR(inotify_add_watch(in, P("f"), IN_MODIFY | IN_ONLYDIR), ENOTDIR);
    CHECK_ERR(inotify_add_watch(in, P("l"), IN_MODIFY | IN_ONLYDIR), ENOTDIR);
    CHECK_ERR(inotify_add_watch(in, dir, IN_CREATE | IN_MASK_ADD | IN_MASK_CREATE), EINVAL);
    CHECK_ERR(inotify_add_watch(in, (const char *)8, IN_CREATE), EFAULT);
    CHECK_ERR(inotify_rm_watch(in, 12345), EINVAL);

    /* One wd per inode: again (or through a symlink) gives the same one. */
    int w1 = inotify_add_watch(in, dir, IN_CREATE | IN_ONLYDIR);
    CHECK_EQ(w1, 1);
    CHECK_EQ(inotify_add_watch(in, dir, IN_DELETE), w1);
    CHECK_ERR(inotify_add_watch(in, dir, IN_DELETE | IN_MASK_CREATE), EEXIST);
    int wf = inotify_add_watch(in, P("f"), IN_ATTRIB);
    CHECK_EQ(wf, 2);
    CHECK_EQ(inotify_add_watch(in, P("l"), IN_ATTRIB), wf);
    int wl = inotify_add_watch(in, P("l"), IN_ATTRIB | IN_DONT_FOLLOW);
    CHECK_EQ(wl, 3);
    /* wds are not reused at once. */
    CHECK_EQ(inotify_rm_watch(in, wl), 0);
    CHECK_EQ(inotify_add_watch(in, P("l"), IN_ATTRIB | IN_DONT_FOLLOW), 4);

    /* The mask was replaced by IN_DELETE: a new name is not reported. */
    struct ev evs[8];
    drain(in, evs, 8);
    touch(P("g"));
    CHECK_EQ(drain(in, evs, 8), 0);
    close(in);
    rm_rf(dir);
}

/* ---- events on a directory's entries ---- */

T(dir_events)
{
    fresh_dir("dir");
    int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int wd = inotify_add_watch(in, dir, IN_ALL_EVENTS);
    CHECK(wd > 0);
    struct ev evs[32];
    CHECK_EQ(drain(in, evs, 32), 0);

    int fd = open(P("a"), O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "x", 1), 1);
    CHECK_EQ(write(fd, "y", 1), 1);             /* merged with the first IN_MODIFY */
    close(fd);
    int n = drain(in, evs, 32);
    EXPECT(evs, n, { wd, IN_CREATE, "a" }, { wd, IN_OPEN, "a" }, { wd, IN_MODIFY, "a" },
           { wd, IN_CLOSE_WRITE, "a" });

    fd = open(P("a"), O_RDONLY);
    char c;
    CHECK_EQ(read(fd, &c, 1), 1);
    close(fd);
    CHECK_EQ(chmod(P("a"), 0600), 0);
    CHECK_EQ(truncate(P("a"), 0), 0);
    n = drain(in, evs, 32);
    EXPECT(evs, n, { wd, IN_OPEN, "a" }, { wd, IN_ACCESS, "a" }, { wd, IN_CLOSE_NOWRITE, "a" },
           { wd, IN_ATTRIB, "a" }, { wd, IN_MODIFY, "a" });

    CHECK_EQ(mkdir(P("sub"), 0755), 0);
    CHECK_EQ(symlink("a", P("ln")), 0);
    CHECK_EQ(link(P("a"), P("hard")), 0);
    CHECK_EQ(mknod(P("fifo"), S_IFIFO | 0600, 0), 0);
    n = drain(in, evs, 32);
    /* A new link changes the inode (IN_ATTRIB), which only its own
     * watches hear about. */
    EXPECT(evs, n, { wd, IN_CREATE | IN_ISDIR, "sub" }, { wd, IN_CREATE, "ln" },
           { wd, IN_CREATE, "hard" }, { wd, IN_CREATE, "fifo" });

    struct timespec ts[2] = { { 1, 0 }, { 2, 0 } };
    CHECK_EQ(utimensat(AT_FDCWD, P("sub"), ts, 0), 0);
    CHECK_EQ(unlink(P("hard")), 0);
    CHECK_EQ(unlink(P("ln")), 0);
    CHECK_EQ(unlink(P("fifo")), 0);
    CHECK_EQ(rmdir(P("sub")), 0);
    n = drain(in, evs, 32);
    EXPECT(evs, n, { wd, IN_ATTRIB | IN_ISDIR, "sub" }, { wd, IN_DELETE, "hard" },
           { wd, IN_DELETE, "ln" }, { wd, IN_DELETE, "fifo" }, { wd, IN_DELETE | IN_ISDIR, "sub" });

    /* Reading the directory is an access too. */
    fd = open(dir, O_RDONLY | O_DIRECTORY);
    char dbuf[512];
    CHECK(syscall(217 /* getdents64 */, fd, dbuf, sizeof dbuf) > 0);
    close(fd);
    n = drain(in, evs, 32);
    EXPECT(evs, n, { wd, IN_OPEN | IN_ISDIR, "" }, { wd, IN_ACCESS | IN_ISDIR, "" },
           { wd, IN_CLOSE_NOWRITE | IN_ISDIR, "" });
    close(in);
    rm_rf(dir);
}

/* Changes made through a descriptor name the file to its directory too. */
T(fd_changes)
{
    fresh_dir("fd");
    int fd = open(P("f"), O_RDWR | O_CREAT, 0644);
    CHECK(fd >= 0);
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_ATTRIB | IN_MODIFY);
    int wf = inotify_add_watch(in, P("f"), IN_ATTRIB | IN_MODIFY);
    CHECK_EQ(fchmod(fd, 0600), 0);
    CHECK_EQ(futimens(fd, NULL), 0);
    CHECK_EQ(ftruncate(fd, 100), 0);
    CHECK_EQ(pwrite(fd, "z", 1, 5), 1);
    CHECK_EQ(fchown(fd, 0, 0), 0);
    CHECK_EQ(fallocate(fd, 0, 0, 4096), 0);
    struct ev evs[16];
    int n = drain(in, evs, 16);
    /* Each change: the file's own watch first, then its directory's. */
    EXPECT(evs, n, { wf, IN_ATTRIB, "" }, { wd, IN_ATTRIB, "f" }, { wf, IN_ATTRIB, "" },
           { wd, IN_ATTRIB, "f" }, { wf, IN_MODIFY, "" }, { wd, IN_MODIFY, "f" },
           { wf, IN_MODIFY, "" }, { wd, IN_MODIFY, "f" }, { wf, IN_ATTRIB, "" },
           { wd, IN_ATTRIB, "f" }, { wf, IN_MODIFY, "" }, { wd, IN_MODIFY, "f" });
    close(fd);
    close(in);
    rm_rf(dir);
}

T(proc_limits)
{
    char buf[32] = "";
    int fd = open("/proc/sys/fs/inotify/max_user_watches", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(read(fd, buf, sizeof buf - 1) > 0);
    CHECK(atol(buf) >= 8192);
    close(fd);
    fd = open("/proc/sys/fs/inotify/max_queued_events", O_RDONLY);
    memset(buf, 0, sizeof buf);
    CHECK(read(fd, buf, sizeof buf - 1) > 0);
    CHECK_EQ(atol(buf), 16384);
    close(fd);
    CHECK_EQ(access("/proc/sys/fs/inotify/max_user_instances", R_OK), 0);
}

/* ---- moves ---- */

T(rename_cookie)
{
    fresh_dir("mv");
    CHECK_EQ(mkdir(P("d1"), 0755), 0);
    CHECK_EQ(mkdir(P("d2"), 0755), 0);
    touch(P("d1/f"));
    touch(P("d2/victim"));
    int in = inotify_init1(IN_NONBLOCK);
    uint32_t m = IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF | IN_DELETE_SELF | IN_ATTRIB;
    int w1 = inotify_add_watch(in, P("d1"), m);
    int w2 = inotify_add_watch(in, P("d2"), m);
    int wf = inotify_add_watch(in, P("d1/f"), m);
    int wv = inotify_add_watch(in, P("d2/victim"), m);
    CHECK(w1 > 0 && w2 > 0 && wf > 0 && wv > 0);

    /* Within one directory. */
    CHECK_EQ(rename(P("d1/f"), P("d1/g")), 0);
    struct ev evs[16];
    int n = drain(in, evs, 16);
    EXPECT(evs, n, { w1, IN_MOVED_FROM, "f" }, { w1, IN_MOVED_TO, "g" }, { wf, IN_MOVE_SELF, "" });
    if (n == 3) {
        CHECK(evs[0].cookie != 0);
        CHECK_EQ(evs[0].cookie, evs[1].cookie);
        CHECK_EQ(evs[2].cookie, 0);
    }
    uint32_t first = n ? evs[0].cookie : 0;

    /* Across directories, over another file: that one goes. */
    CHECK_EQ(rename(P("d1/g"), P("d2/victim")), 0);
    n = drain(in, evs, 16);
    EXPECT(evs, n, { w1, IN_MOVED_FROM, "g" }, { w2, IN_MOVED_TO, "victim" },
           { wv, IN_ATTRIB, "" }, { wf, IN_MOVE_SELF, "" }, { wv, IN_DELETE_SELF, "" },
           { wv, IN_IGNORED, "" });
    if (n >= 2) {
        CHECK_EQ(evs[0].cookie, evs[1].cookie);
        CHECK(evs[0].cookie != first);
    }

    /* A directory moving says so. */
    CHECK_EQ(rename(P("d2"), P("d1/d2")), 0);
    n = drain(in, evs, 16);
    EXPECT(evs, n, { w1, IN_MOVED_TO | IN_ISDIR, "d2" }, { w2, IN_MOVE_SELF, "" });
    close(in);
    rm_rf(dir);
}

/* ---- watches ending ---- */

T(delete_self)
{
    fresh_dir("del");
    touch(P("f"));
    CHECK_EQ(mkdir(P("sub"), 0755), 0);
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_DELETE | IN_DELETE_SELF);
    int wf = inotify_add_watch(in, P("f"), IN_ALL_EVENTS);
    int ws = inotify_add_watch(in, P("sub"), IN_DELETE_SELF);
    CHECK_EQ(unlink(P("f")), 0);
    CHECK_EQ(rmdir(P("sub")), 0);
    struct ev evs[16];
    int n = drain(in, evs, 16);
    EXPECT(evs, n, { wf, IN_ATTRIB, "" }, { wf, IN_DELETE_SELF, "" }, { wf, IN_IGNORED, "" },
           { wd, IN_DELETE, "f" }, { ws, IN_DELETE_SELF, "" }, { ws, IN_IGNORED, "" },
           { wd, IN_DELETE | IN_ISDIR, "sub" });
    /* Those watches are gone. */
    CHECK_ERR(inotify_rm_watch(in, wf), EINVAL);
    CHECK_ERR(inotify_rm_watch(in, ws), EINVAL);
    CHECK_EQ(rmdir(dir), 0);
    n = drain(in, evs, 16);
    EXPECT(evs, n, { wd, IN_DELETE_SELF, "" }, { wd, IN_IGNORED, "" });
    close(in);
}

T(rm_watch_ignored)
{
    fresh_dir("rm");
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_CREATE);
    CHECK_EQ(inotify_rm_watch(in, wd), 0);
    CHECK_ERR(inotify_rm_watch(in, wd), EINVAL);
    touch(P("f"));
    struct ev evs[8];
    int n = drain(in, evs, 8);
    EXPECT(evs, n, { wd, IN_IGNORED, "" });
    close(in);
    rm_rf(dir);
}

T(oneshot_and_mask_add)
{
    fresh_dir("oneshot");
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_CREATE | IN_ONESHOT);
    touch(P("a"));
    touch(P("b"));
    struct ev evs[8];
    int n = drain(in, evs, 8);
    EXPECT(evs, n, { wd, IN_CREATE, "a" }, { wd, IN_IGNORED, "" });
    CHECK_ERR(inotify_rm_watch(in, wd), EINVAL);

    wd = inotify_add_watch(in, dir, IN_CREATE);
    CHECK_EQ(inotify_add_watch(in, dir, IN_DELETE | IN_MASK_ADD), wd);
    touch(P("c"));
    CHECK_EQ(unlink(P("c")), 0);
    n = drain(in, evs, 8);
    EXPECT(evs, n, { wd, IN_CREATE, "c" }, { wd, IN_DELETE, "c" });
    close(in);
    rm_rf(dir);
}

T(excl_unlink)
{
    fresh_dir("excl");
    int fd = open(P("f"), O_RDWR | O_CREAT, 0644);
    CHECK(fd >= 0);
    int plain = inotify_init1(IN_NONBLOCK), excl = inotify_init1(IN_NONBLOCK);
    int wp = inotify_add_watch(plain, dir, IN_MODIFY);
    int we = inotify_add_watch(excl, dir, IN_MODIFY | IN_EXCL_UNLINK);
    CHECK_EQ(unlink(P("f")), 0);
    CHECK_EQ(write(fd, "x", 1), 1);
    struct ev evs[8];
    int n = drain(plain, evs, 8);
    EXPECT(evs, n, { wp, IN_MODIFY, "f" });
    n = drain(excl, evs, 8);
    CHECK_EQ(n, 0);
    (void)we;
    close(fd);
    close(plain);
    close(excl);
    rm_rf(dir);
}

/* ---- reading and readiness ---- */

T(read_rules)
{
    fresh_dir("read");
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_CREATE);
    touch(P("name-that-is-long"));
    int q = 0;
    CHECK_EQ(ioctl(in, FIONREAD, &q), 0);
    CHECK_EQ(q, (int)sizeof(struct inotify_event) + 32);
    char buf[256] __attribute__((aligned(8)));
    /* Too small for the one event there is. */
    CHECK_ERR(read(in, buf, sizeof(struct inotify_event)), EINVAL);
    CHECK_ERR(read(in, buf, 20), EINVAL);
    CHECK_ERR(read(in, buf, 4), EINVAL);
    CHECK_EQ(read(in, buf, sizeof buf), (ssize_t)sizeof(struct inotify_event) + 32);
    struct inotify_event *e = (struct inotify_event *)buf;
    CHECK_EQ(e->wd, wd);
    CHECK_EQ(e->mask, IN_CREATE);
    CHECK_EQ(e->len, 32);
    CHECK(strcmp(e->name, "name-that-is-long") == 0);
    CHECK_ERR(read(in, buf, sizeof buf), EAGAIN);

    /* Two events, room for one: read returns just the first. */
    touch(P("x"));
    touch(P("y"));
    CHECK_EQ(ioctl(in, FIONREAD, &q), 0);
    CHECK_EQ(q, 64);
    CHECK_EQ(read(in, buf, 40), 32);
    CHECK(strcmp(e->name, "x") == 0);
    CHECK_EQ(read(in, buf, sizeof buf), 32);
    CHECK(strcmp(e->name, "y") == 0);
    close(in);
    rm_rf(dir);
}

T(poll_and_block)
{
    fresh_dir("poll");
    int in = inotify_init1(0);
    int wd = inotify_add_watch(in, dir, IN_CREATE);
    struct pollfd p = { in, POLLIN, 0 };
    CHECK_EQ(poll(&p, 1, 0), 0);
    touch(P("a"));
    CHECK_EQ(poll(&p, 1, 0), 1);
    CHECK_EQ(p.revents, POLLIN);
    char buf[256] __attribute__((aligned(8)));
    CHECK_EQ(read(in, buf, sizeof buf), 32);
    p.revents = 0;
    CHECK_EQ(poll(&p, 1, 0), 0);

    /* A blocking read waits for another process to make something. */
    pid_t pid = fork();
    if (pid == 0) {
        msleep(100);
        touch(P("from-child"));
        _exit(0);
    }
    ssize_t r = read(in, buf, sizeof buf);
    CHECK_EQ(r, 32);
    struct inotify_event *e = (struct inotify_event *)buf;
    CHECK_EQ(e->wd, wd);
    CHECK(strcmp(e->name, "from-child") == 0);
    int st;
    CHECK_EQ(waitpid(pid, &st, 0), pid);

    /* poll waiting for the event, too. */
    pid = fork();
    if (pid == 0) {
        msleep(100);
        touch(P("second"));
        _exit(0);
    }
    p.revents = 0;
    CHECK_EQ(poll(&p, 1, 5000), 1);
    CHECK_EQ(read(in, buf, sizeof buf), 32);
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    close(in);
    rm_rf(dir);
}

T(overflow)
{
    fresh_dir("overflow");
    touch(P("f"));
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, P("f"), IN_OPEN | IN_CLOSE_NOWRITE);
    /* Open and close alternate, so nothing merges: 2 events a round. */
    for (int i = 0; i < 8200; i++) {
        int fd = open(P("f"), O_RDONLY);
        close(fd);
    }
    static struct ev evs[16400];
    int n = drain(in, evs, 16400);
    CHECK_EQ(n, 16385);
    if (n == 16385) {
        CHECK_EQ(evs[0].wd, wd);
        CHECK_EQ(evs[16383].mask, IN_CLOSE_NOWRITE);
        CHECK_EQ(evs[16384].wd, -1);
        CHECK_EQ(evs[16384].mask, IN_Q_OVERFLOW);
    }
    /* Read out, it starts queueing again. */
    int fd = open(P("f"), O_RDONLY);
    close(fd);
    n = drain(in, evs, 16);
    EXPECT(evs, n, { wd, IN_OPEN, "" }, { wd, IN_CLOSE_NOWRITE, "" });
    close(in);
    rm_rf(dir);
}

T(unmount)
{
    fresh_dir("mnt");
    if (mount("tmpfs", dir, "tmpfs", 0, NULL) != 0) { errno = 0; rm_rf(dir); return; }
    touch(P("f"));
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_CREATE);
    int wf = inotify_add_watch(in, P("f"), IN_MODIFY);
    CHECK_EQ(umount(dir), 0);
    struct ev evs[8];
    int n = drain(in, evs, 8);
    /* Both watches end; which goes first follows the order they were made. */
    EXPECT(evs, n, { wd, IN_UNMOUNT, "" }, { wd, IN_IGNORED, "" },
           { wf, IN_UNMOUNT, "" }, { wf, IN_IGNORED, "" });
    close(in);
    rm_rf(dir);
}

/* Closing the descriptor lets go of everything it watched. */
T(close_releases)
{
    fresh_dir("close");
    for (int round = 0; round < 50; round++) {
        int in = inotify_init1(IN_NONBLOCK);
        CHECK(inotify_add_watch(in, dir, IN_ALL_EVENTS) > 0);
        touch(P("f"));
        close(in);
    }
    int in = inotify_init1(IN_NONBLOCK);
    int wd = inotify_add_watch(in, dir, IN_DELETE);
    CHECK_EQ(unlink(P("f")), 0);
    struct ev evs[4];
    int n = drain(in, evs, 4);
    EXPECT(evs, n, { wd, IN_DELETE, "f" });
    close(in);
    rm_rf(dir);
}

/* ---- the way libuv uses it ---- */

#define UV_MASK (IN_ATTRIB | IN_CREATE | IN_MODIFY | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | \
                 IN_MOVED_FROM | IN_MOVED_TO)

T(libuv_style)
{
    fresh_dir("uv");
    CHECK_EQ(mkdir(P("src"), 0755), 0);
    touch(P("src/main.c"));
    int ep = epoll_create1(EPOLL_CLOEXEC);
    int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    struct epoll_event ee = { .events = EPOLLIN, .data.fd = in };
    CHECK_EQ(epoll_ctl(ep, EPOLL_CTL_ADD, in, &ee), 0);
    int wd = inotify_add_watch(in, P("src"), UV_MASK);
    int wf = inotify_add_watch(in, P("src/main.c"), UV_MASK);
    CHECK(wd > 0 && wf > 0);
    CHECK_EQ(epoll_wait(ep, &ee, 1, 0), 0);

    pid_t pid = fork();
    if (pid == 0) {
        /* An editor saving: write a temporary file, rename it over. */
        msleep(50);
        int fd = open(P("src/.main.c.swp"), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (write(fd, "int main;\n", 10) != 10) _exit(1);
        close(fd);
        if (rename(P("src/.main.c.swp"), P("src/main.c"))) _exit(2);
        _exit(0);
    }
    struct ev evs[32];
    int n = 0;
    for (int tries = 0; tries < 50 && n < 7; tries++) {
        int r = epoll_wait(ep, &ee, 1, 1000);
        if (r == 1) {
            CHECK_EQ(ee.data.fd, in);
            n += drain(in, evs + n, 32 - n);
        }
    }
    int st;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    msleep(20);
    n += drain(in, evs + n, 32 - n);
    EXPECT(evs, n, { wd, IN_CREATE, ".main.c.swp" }, { wd, IN_MODIFY, ".main.c.swp" },
           { wd, IN_MOVED_FROM, ".main.c.swp" }, { wd, IN_MOVED_TO, "main.c" },
           { wf, IN_ATTRIB, "" }, { wf, IN_DELETE_SELF, "" }, { wf, IN_IGNORED, "" });
    CHECK_EQ(epoll_wait(ep, &ee, 1, 0), 0);
    close(in);
    close(ep);
    rm_rf(dir);
}

/* A whole tree watched, as file watchers do: every directory gets a wd. */
T(many_watches)
{
    fresh_dir("tree");
    int in = inotify_init1(IN_NONBLOCK);
    char rel[64];
    int last = 0;
    for (int i = 0; i < 300; i++) {
        snprintf(rel, sizeof rel, "d%d", i);
        CHECK_EQ(mkdir(P(rel), 0755), 0);
        int wd = inotify_add_watch(in, P(rel), UV_MASK);
        CHECK_EQ(wd, last + 1);
        last = wd;
    }
    touch(P("d299/x"));
    touch(P("d7/y"));
    struct ev evs[8];
    int n = drain(in, evs, 8);
    EXPECT(evs, n, { 300, IN_CREATE, "x" }, { 8, IN_CREATE, "y" });
    for (int i = 1; i <= 300; i += 2) CHECK_EQ(inotify_rm_watch(in, i), 0);
    n = drain(in, evs, 8);
    CHECK_EQ(n, 150);
    close(in);
    rm_rf(dir);
}

T_MAIN("inotify",
       TCASE(init_flags), TCASE(add_watch_errors), TCASE(dir_events), TCASE(fd_changes),
       TCASE(proc_limits), TCASE(rename_cookie),
       TCASE(delete_self), TCASE(rm_watch_ignored), TCASE(oneshot_and_mask_add),
       TCASE(excl_unlink), TCASE(read_rules), TCASE(poll_and_block), TCASE(overflow),
       TCASE(unmount), TCASE(close_releases), TCASE(libuv_style), TCASE(many_watches))
