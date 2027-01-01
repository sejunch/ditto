/*
 * procfs: the /proc file system: process files, links to open files and
 * directories, thread directories, system files and /proc/sys/kernel.
 *
 * utest runs this program as /test/procfs with a known environment, which
 * the cmdline, environ and exe checks rely on.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>

#define MIN_READ(n) ((n) < 100 ? (n) : 100)

/* Read a whole file into buf (NUL-terminated); bytes read or -1. */
static ssize_t slurp(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t got = 0;
    ssize_t n;
    /* Small reads on purpose: the text must stay consistent across them. */
    while (got < size - 1 && (n = read(fd, buf + got, MIN_READ(size - 1 - got))) > 0) got += n;
    close(fd);
    buf[got] = 0;
    return (ssize_t)got;
}

static bool dir_has(const char *dir, const char *name)
{
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while ((e = readdir(d)))
        if (!strcmp(e->d_name, name)) found = true;
    closedir(d);
    return found;
}

static int dir_count_numeric(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d)))
        if (e->d_name[0] >= '0' && e->d_name[0] <= '9') n++;
    closedir(d);
    return n;
}

static long field(const char *text, const char *label)
{
    const char *p = strstr(text, label);
    if (!p) return -1;
    return strtol(p + strlen(label), NULL, 10);
}

T(self_links)
{
    char buf[64], want[64];
    ssize_t n = readlink("/proc/self", buf, sizeof buf - 1);
    CHECK(n > 0);
    buf[n > 0 ? n : 0] = 0;
    snprintf(want, sizeof want, "%d", getpid());
    CHECK_EQ(strcmp(buf, want), 0);
    n = readlink("/proc/thread-self", buf, sizeof buf - 1);
    CHECK(n > 0);
    buf[n > 0 ? n : 0] = 0;
    snprintf(want, sizeof want, "%d/task/%ld", getpid(), syscall(SYS_gettid));
    CHECK_EQ(strcmp(buf, want), 0);
    struct stat a, b;
    CHECK_EQ(stat("/proc/self", &a), 0);
    snprintf(want, sizeof want, "/proc/%d", getpid());
    CHECK_EQ(stat(want, &b), 0);
    CHECK(S_ISDIR(a.st_mode));
    CHECK_EQ(a.st_ino, b.st_ino);
    CHECK_EQ(a.st_uid, getuid());
}

T(stat_file)
{
    char buf[1024];
    CHECK(slurp("/proc/self/stat", buf, sizeof buf) > 0);
    int pid, ppid, pgrp, sid, threads;
    char comm[32], state;
    unsigned long long start;
    /* pid (comm) state ppid pgrp session tty tpgid flags 4x faults utime stime
     * cutime cstime priority nice num_threads itrealvalue starttime */
    int got = sscanf(buf, "%d (%31[^)]) %c %d %d %d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d "
                     "%*d %*d %d %*d %llu", &pid, comm, &state, &ppid, &pgrp, &sid, &threads, &start);
    CHECK_EQ(got, 8);
    CHECK_EQ(pid, getpid());
    CHECK_EQ(strcmp(comm, "procfs"), 0);
    CHECK_EQ(state, 'R');
    CHECK_EQ(ppid, getppid());
    CHECK_EQ(pgrp, getpgrp());
    CHECK_EQ(sid, getsid(0));
    CHECK_EQ(threads, 1);
    /* 52 fields, one line. */
    int spaces = 0;
    for (char *p = strchr(buf, ')'); *p; p++) spaces += *p == ' ';
    CHECK_EQ(spaces, 50);
    CHECK_EQ(buf[strlen(buf) - 1], '\n');
}

T(status_file)
{
    char buf[4096], want[64];
    CHECK(slurp("/proc/self/status", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "Name:\tprocfs\n") != NULL);
    CHECK(strstr(buf, "State:\tR (running)\n") != NULL);
    snprintf(want, sizeof want, "\nPid:\t%d\n", getpid());
    CHECK(strstr(buf, want) != NULL);
    snprintf(want, sizeof want, "\nPPid:\t%d\n", getppid());
    CHECK(strstr(buf, want) != NULL);
    CHECK(strstr(buf, "\nUid:\t0\t0\t0\t0\n") != NULL);
    CHECK(strstr(buf, "\nThreads:\t1\n") != NULL);
    long rss = field(buf, "VmRSS:");
    long size = field(buf, "VmSize:");
    long peak = field(buf, "VmPeak:");
    CHECK(rss > 0);
    CHECK(size >= rss);
    CHECK(peak >= size);
    /* statm counts pages of the same figures. */
    char sm[128];
    CHECK(slurp("/proc/self/statm", sm, sizeof sm) > 0);
    long pages = strtol(sm, NULL, 10);
    CHECK_EQ(pages * 4, size);
    /* A blocked signal shows in SigBlk. */
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, NULL);
    raise(SIGUSR1);
    CHECK(slurp("/proc/self/status", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "SigBlk:\t0000000000000200\n") != NULL);
    CHECK(strstr(buf, "SigPnd:\t0000000000000200\n") != NULL);   /* raise() aims at this thread */
    signal(SIGUSR1, SIG_IGN);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    CHECK(slurp("/proc/self/status", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "SigIgn:\t0000000000000200\n") != NULL);
    signal(SIGUSR1, SIG_DFL);
}

T(cmdline_environ_exe)
{
    char buf[256];
    ssize_t n = slurp("/proc/self/cmdline", buf, sizeof buf);
    CHECK_EQ(n, (ssize_t)sizeof "/test/procfs");
    CHECK_EQ(memcmp(buf, "/test/procfs", sizeof "/test/procfs"), 0);
    static const char env[] = "PATH=/bin:/sbin:/test\0HOME=/\0TERM=linux";
    n = slurp("/proc/self/environ", buf, sizeof buf);
    CHECK_EQ(n, (ssize_t)sizeof env);
    CHECK_EQ(memcmp(buf, env, sizeof env), 0);
    n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    CHECK_EQ(n, (ssize_t)strlen("/test/procfs"));
    buf[n > 0 ? n : 0] = 0;
    CHECK_EQ(strcmp(buf, "/test/procfs"), 0);
    /* The exe link opens the program itself. */
    int fd = open("/proc/self/exe", O_RDONLY);
    CHECK(fd >= 0);
    char magic[4] = { 0 };
    CHECK_EQ(read(fd, magic, 4), 4);
    CHECK_EQ(memcmp(magic, "\177ELF", 4), 0);
    close(fd);
    /* Another process's command line: utest runs as PID 1. */
    CHECK(slurp("/proc/1/cmdline", buf, sizeof buf) > 0);
    CHECK_EQ(strcmp(buf, "/sbin/init"), 0);
}

T(comm_file)
{
    char buf[64];
    CHECK(slurp("/proc/self/comm", buf, sizeof buf) > 0);
    CHECK_EQ(strcmp(buf, "procfs\n"), 0);
    int fd = open("/proc/self/comm", O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "renamed-by-proc-fs\n", 19), 19);
    close(fd);
    CHECK(slurp("/proc/self/comm", buf, sizeof buf) > 0);
    CHECK_EQ(strcmp(buf, "renamed-by-proc\n"), 0);     /* 15 characters at most */
    fd = open("/proc/1/comm", O_WRONLY);
    CHECK(fd >= 0);
    CHECK_ERR(write(fd, "x", 1), EINVAL);              /* not our process */
    close(fd);
    fd = open("/proc/self/comm", O_WRONLY);
    write(fd, "procfs", 6);
    close(fd);
}

T(maps_file)
{
    /* musl's sbrk() only reports the break; move it with the system call. */
    char *heap = (char *)syscall(SYS_brk, 0);
    CHECK_EQ(syscall(SYS_brk, heap + 8192), (long)(heap + 8192));
    heap[100] = 1;
    static char buf[16384];
    CHECK(slurp("/proc/self/maps", buf, sizeof buf) > 0);
    bool text = false, stack = false, heapline = false, aligned = true;
    for (char *line = buf, *nl; *line; line = nl + 1) {
        nl = strchr(line, '\n');
        if (!nl) break;
        *nl = 0;
        unsigned long lo, hi;
        char perms[8];
        CHECK_EQ(sscanf(line, "%lx-%lx %7s", &lo, &hi, perms), 3);
        CHECK(lo < hi);
        char *name = strchr(line, '/');
        if (!name) name = strchr(line, '[');
        if (name) {
            if (name - line != 73) aligned = false;
            if (!strcmp(name, "/test/procfs") && !strcmp(perms, "r-xp")) text = true;
            if (!strcmp(name, "[stack]") && !strcmp(perms, "rw-p")) {
                stack = true;
                int local;
                CHECK((unsigned long)&local >= lo && (unsigned long)&local < hi);
            }
            if (!strcmp(name, "[heap]")) {
                heapline = true;
                CHECK((unsigned long)heap >= lo && (unsigned long)heap < hi);
            }
        }
    }
    CHECK(text);
    CHECK(stack);
    CHECK(heapline);
    CHECK(aligned);
    syscall(SYS_brk, heap);
}

T(fd_links)
{
    char buf[256], path[64];
    int fd = open("/tmp/proc-fd-test", O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    write(fd, "hello", 5);
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    CHECK_EQ(strcmp(buf, "/tmp/proc-fd-test"), 0);
    struct stat st;
    CHECK_EQ(lstat(path, &st), 0);
    CHECK(S_ISLNK(st.st_mode));
    CHECK_EQ(st.st_mode & 0777, 0700);                  /* open for reading and writing */
    CHECK(dir_has("/proc/self/fd", path + strlen("/proc/self/fd/")));
    CHECK(dir_has("/dev/fd", "0"));
    /* A deleted file is still reachable through the link. */
    CHECK_EQ(unlink("/tmp/proc-fd-test"), 0);
    n = readlink(path, buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    CHECK_EQ(strcmp(buf, "/tmp/proc-fd-test (deleted)"), 0);
    int again = open(path, O_RDONLY);
    CHECK(again >= 0);
    char data[8] = { 0 };
    CHECK_EQ(read(again, data, sizeof data), 5);
    CHECK_EQ(strcmp(data, "hello"), 0);
    close(again);
    close(fd);
    CHECK_ERR(readlink(path, buf, sizeof buf), ENOENT);

    /* Pipes: named by inode, and reopenable. */
    int p[2];
    CHECK_EQ(pipe(p), 0);
    CHECK_EQ(fstat(p[0], &st), 0);
    snprintf(path, sizeof path, "/proc/self/fd/%d", p[0]);
    n = readlink(path, buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    char want[64];
    snprintf(want, sizeof want, "pipe:[%lu]", (unsigned long)st.st_ino);
    CHECK_EQ(strcmp(buf, want), 0);
    snprintf(path, sizeof path, "/proc/self/fd/%d", p[0]);
    int w = open(path, O_WRONLY);                       /* the same pipe, by its read end */
    CHECK(w >= 0);
    CHECK_EQ(write(w, "via proc", 8), 8);
    close(w);
    memset(buf, 0, sizeof buf);
    CHECK_EQ(read(p[0], buf, sizeof buf), 8);
    CHECK_EQ(strcmp(buf, "via proc"), 0);
    close(p[0]);
    close(p[1]);

    /* /dev/stdout and friends. */
    n = readlink("/dev/stdout", buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    CHECK_EQ(strcmp(buf, "/proc/self/fd/1"), 0);
}

T(fdinfo_file)
{
    int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    char dummy[10];
    read(fd, dummy, 7);
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/self/fdinfo/%d", fd);
    CHECK(slurp(path, buf, sizeof buf) > 0);
    CHECK_EQ(field(buf, "pos:\t"), 7);
    long flags = strtol(strstr(buf, "flags:\t") + 7, NULL, 8);
    CHECK(flags & O_CLOEXEC);
    CHECK_EQ(flags & O_ACCMODE, O_RDONLY);
    close(fd);
}

T(cwd_and_root)
{
    char buf[256];
    CHECK_EQ(chdir("/tmp"), 0);
    ssize_t n = readlink("/proc/self/cwd", buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    CHECK_EQ(strcmp(buf, "/tmp"), 0);
    int fd = open("/tmp/proc-cwd-file", O_CREAT | O_WRONLY, 0644);
    close(fd);
    struct stat st;
    CHECK_EQ(stat("/proc/self/cwd/proc-cwd-file", &st), 0);  /* walks through the link */
    unlink("/tmp/proc-cwd-file");
    n = readlink("/proc/self/root", buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    CHECK_EQ(strcmp(buf, "/"), 0);
    chdir("/");
}

static atomic_int thread_stage;
static long thread_tid;

static void *idle_thread(void *arg)
{
    (void)arg;
    thread_tid = syscall(SYS_gettid);
    atomic_store(&thread_stage, 1);
    while (atomic_load(&thread_stage) != 2) sched_yield();
    return NULL;
}

T(task_directories)
{
    pthread_t t;
    atomic_store(&thread_stage, 0);
    CHECK_EQ(pthread_create(&t, NULL, idle_thread, NULL), 0);
    while (atomic_load(&thread_stage) != 1) sched_yield();
    CHECK_EQ(dir_count_numeric("/proc/self/task"), 2);
    char path[96], buf[2048], want[32];
    snprintf(want, sizeof want, "%ld", thread_tid);
    CHECK(dir_has("/proc/self/task", want));
    /* Thread ids are not listed in /proc, but they can be looked up. */
    CHECK(!dir_has("/proc", want));
    snprintf(path, sizeof path, "/proc/%ld/status", thread_tid);
    CHECK(slurp(path, buf, sizeof buf) > 0);
    snprintf(want, sizeof want, "\nTgid:\t%d\n", getpid());
    CHECK(strstr(buf, want) != NULL);
    snprintf(want, sizeof want, "\nThreads:\t2\n");
    CHECK(strstr(buf, want) != NULL);
    /* Name the thread through its own comm file. */
    snprintf(path, sizeof path, "/proc/self/task/%ld/comm", thread_tid);
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "worker", 6), 6);
    close(fd);
    CHECK(slurp(path, buf, sizeof buf) > 0);
    CHECK_EQ(strcmp(buf, "worker\n"), 0);
    char name[16] = { 0 };
    CHECK_EQ(pthread_getname_np(t, name, sizeof name), 0);
    CHECK_EQ(strcmp(name, "worker"), 0);
    /* A thread directory has no task/ of its own. */
    snprintf(path, sizeof path, "/proc/self/task/%ld/task", thread_tid);
    struct stat st;
    CHECK_ERR(stat(path, &st), ENOENT);
    atomic_store(&thread_stage, 2);
    pthread_join(t, NULL);
    CHECK_EQ(dir_count_numeric("/proc/self/task"), 1);
}

T(process_list_and_exit)
{
    int p[2];
    pipe(p);
    pid_t c = fork();
    if (c == 0) {
        close(p[1]);
        char x;
        read(p[0], &x, 1);
        _exit(3);
    }
    close(p[0]);
    char name[32], path[64], buf[512];
    snprintf(name, sizeof name, "%d", c);
    CHECK(dir_has("/proc", name));
    CHECK(dir_has("/proc", "1"));
    CHECK(dir_has("/proc", "self"));
    snprintf(path, sizeof path, "/proc/%d", c);
    int dfd = open(path, O_RDONLY | O_DIRECTORY);
    CHECK(dfd >= 0);
    int sfd = openat(dfd, "stat", O_RDONLY);
    CHECK(sfd >= 0);
    close(sfd);
    close(p[1]);                                       /* the child exits */
    /* A zombie is still listed, with state Z. */
    for (int i = 0; i < 200; i++) {
        snprintf(path, sizeof path, "/proc/%d/stat", c);
        if (slurp(path, buf, sizeof buf) > 0 && strstr(buf, ") Z ")) break;
        usleep(5000);
    }
    CHECK(strstr(buf, ") Z ") != NULL);
    int status;
    CHECK_EQ(waitpid(c, &status, 0), c);
    CHECK_ERR(openat(dfd, "stat", O_RDONLY), ENOENT);
    snprintf(path, sizeof path, "/proc/%d", c);
    struct stat st;
    CHECK_ERR(stat(path, &st), ENOENT);
    CHECK(!dir_has("/proc", name));
    close(dfd);
}

T(privacy)
{
    pid_t c = fork();
    if (c == 0) {
        int bad = 0;
        if (setgid(1000) || setuid(1000)) _exit(100);
        char buf[512];
        if (slurp("/proc/self/environ", buf, sizeof buf) < 0) bad |= 1;
        if (slurp("/proc/self/maps", buf, sizeof buf) < 0) bad |= 2;
        if (slurp("/proc/1/stat", buf, sizeof buf) < 0) bad |= 4;      /* public */
        if (slurp("/proc/1/environ", buf, sizeof buf) >= 0 || errno != EACCES) bad |= 8;
        if (slurp("/proc/1/maps", buf, sizeof buf) >= 0 || errno != EACCES) bad |= 16;
        if (readlink("/proc/1/exe", buf, sizeof buf) >= 0 || errno != EACCES) bad |= 32;
        if (opendir("/proc/1/fd") != NULL || errno != EACCES) bad |= 64;
        if (open("/proc/sys/kernel/hostname", O_WRONLY) >= 0) {
            int fd = open("/proc/sys/kernel/hostname", O_WRONLY);
            if (write(fd, "x", 1) >= 0 || errno != EPERM) bad |= 128;
            close(fd);
        }
        _exit(bad);
    }
    int status;
    waitpid(c, &status, 0);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
}

T(system_files)
{
    static char buf[16384];
    CHECK(slurp("/proc/meminfo", buf, sizeof buf) > 0);
    long total = field(buf, "MemTotal:"), freemem = field(buf, "MemFree:");
    CHECK(total > 1024);
    CHECK(freemem > 0 && freemem <= total);
    CHECK(strncmp(buf, "MemTotal:       ", 16) == 0);
    CHECK(slurp("/proc/uptime", buf, sizeof buf) > 0);
    double up = 0, idle = -1;
    CHECK_EQ(sscanf(buf, "%lf %lf", &up, &idle), 2);
    CHECK(up > 0 && idle >= 0);
    CHECK(slurp("/proc/loadavg", buf, sizeof buf) > 0);
    double l1, l5, l15;
    int run, all, last;
    CHECK_EQ(sscanf(buf, "%lf %lf %lf %d/%d %d", &l1, &l5, &l15, &run, &all, &last), 6);
    CHECK(run >= 1 && all >= run && last > 1);
    CHECK(slurp("/proc/cpuinfo", buf, sizeof buf) > 0);
    CHECK(strncmp(buf, "processor\t: 0\n", 14) == 0);
    CHECK(strstr(buf, "\nflags\t\t: fpu ") != NULL);
    CHECK(slurp("/proc/stat", buf, sizeof buf) > 0);
    CHECK(strncmp(buf, "cpu  ", 5) == 0);
    CHECK(strstr(buf, "\ncpu0 ") != NULL);
    CHECK(field(buf, "\nbtime ") > 1600000000);
    CHECK(field(buf, "\nprocesses ") > 1);
    CHECK(slurp("/proc/version", buf, sizeof buf) > 0);
    CHECK(strncmp(buf, "Linux version ", 14) == 0);
    CHECK(strstr(buf, "Ditto") != NULL);
    struct utsname u;
    uname(&u);
    CHECK(strstr(buf, u.release) != NULL);
    CHECK(slurp("/proc/filesystems", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "nodev\tproc\n") != NULL);
    CHECK(strstr(buf, "nodev\ttmpfs\n") != NULL);
    CHECK(slurp("/proc/mounts", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "proc /proc proc rw,relatime 0 0\n") != NULL);
    CHECK(slurp("/proc/devices", buf, sizeof buf) > 0);
    CHECK(strncmp(buf, "Character devices:\n", 19) == 0);
    CHECK(strstr(buf, "  1 mem\n") != NULL || strstr(buf, "  5 ") != NULL);
    CHECK(slurp("/proc/cmdline", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "console=ttyS0") != NULL);
    CHECK(slurp("/proc/ditto/version", buf, sizeof buf) > 0);
    CHECK(strstr(buf, "Ditto") != NULL);
}

T(sys_kernel)
{
    char buf[128], old[128];
    CHECK(slurp("/proc/sys/kernel/hostname", old, sizeof old) > 0);
    int fd = open("/proc/sys/kernel/hostname", O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "proc-test\n", 10), 10);
    close(fd);
    struct utsname u;
    uname(&u);
    CHECK_EQ(strcmp(u.nodename, "proc-test"), 0);
    CHECK(slurp("/proc/sys/kernel/hostname", buf, sizeof buf) > 0);
    CHECK_EQ(strcmp(buf, "proc-test\n"), 0);
    old[strcspn(old, "\n")] = 0;
    sethostname(old, strlen(old));
    CHECK(slurp("/proc/sys/kernel/ostype", buf, sizeof buf) > 0);
    CHECK_EQ(strcmp(buf, "Linux\n"), 0);
    CHECK(slurp("/proc/sys/kernel/pid_max", buf, sizeof buf) > 0);
    CHECK_EQ(atoi(buf), 32768);
    char id1[64], id2[64], u1[64], u2[64];
    CHECK_EQ(slurp("/proc/sys/kernel/random/boot_id", id1, sizeof id1), 37);
    CHECK_EQ(slurp("/proc/sys/kernel/random/boot_id", id2, sizeof id2), 37);
    CHECK_EQ(strcmp(id1, id2), 0);                      /* fixed for the boot */
    CHECK_EQ(slurp("/proc/sys/kernel/random/uuid", u1, sizeof u1), 37);
    CHECK_EQ(slurp("/proc/sys/kernel/random/uuid", u2, sizeof u2), 37);
    CHECK(strcmp(u1, u2) != 0);                         /* new every time */
    CHECK_EQ(u1[14], '4');
    CHECK_ERR(open("/proc/sys/kernel/ostype", O_WRONLY), EACCES);
}

T(limits_file)
{
    struct rlimit rl = { 77, 99 };
    CHECK_EQ(setrlimit(RLIMIT_CORE, &rl), 0);
    static char buf[4096];
    CHECK(slurp("/proc/self/limits", buf, sizeof buf) > 0);
    static const char head[] = "Limit                     Soft Limit           Hard Limit           Units     \n";
    CHECK(strncmp(buf, head, sizeof head - 1) == 0);
    CHECK(strstr(buf, "\nMax core file size        77                   99                   bytes     \n") != NULL);
    /* none by default, as Linux: CAP_SYS_NICE or a login's limits.conf */
    CHECK(strstr(buf, "\nMax nice priority         0                    0                    \n") != NULL);
    CHECK(strstr(buf, "\nMax realtime priority     0                    0                    \n") != NULL);
    rl.rlim_cur = rl.rlim_max = RLIM_INFINITY;
    setrlimit(RLIMIT_CORE, &rl);
}

T(directory_listing)
{
    /* Small getdents buffers must resume exactly where they stopped. */
    int fd = open("/proc/self", O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0);
    char buf[64];
    int names = 0;
    long n;
    bool saw_status = false, saw_fd = false;
    while ((n = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0) {
        for (long off = 0; off < n;) {
            struct { unsigned long long ino; long long off; unsigned short reclen; unsigned char type; char name[]; } *d = (void *)(buf + off);
            if (!strcmp(d->name, "status")) { saw_status = true; CHECK_EQ(d->type, DT_REG); }
            if (!strcmp(d->name, "fd")) { saw_fd = true; CHECK_EQ(d->type, DT_DIR); }
            names++;
            off += d->reclen;
        }
    }
    CHECK_EQ(n, 0);
    CHECK(saw_status);
    CHECK(saw_fd);
    CHECK_EQ(names, 26);                                /* . .. and 24 entries */
    close(fd);
    CHECK(dir_has("/proc/sys/kernel", "hostname"));
    CHECK(dir_has("/proc/sys/kernel/random", "boot_id"));
    CHECK(!dir_has("/proc/sys", "hostname"));
}

/* /proc/<pid>/syscall: the call a thread waits in (as Linux), which is
 * how a hung program is looked into from outside. */
T(syscall_file)
{
    int p[2];
    CHECK_EQ(pipe(p), 0);
    pid_t c = fork();
    if (c == 0) {
        char b;
        close(p[1]);
        _exit(read(p[0], &b, 1) == 1 ? 0 : 1);          /* waits here */
    }
    close(p[0]);
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/%d/syscall", c);
    bool waiting = false;
    for (int i = 0; i < 200 && !waiting; i++) {
        ssize_t n = slurp(path, buf, sizeof buf);
        waiting = n > 2 && buf[0] == '0' && buf[1] == ' ';   /* read is call 0 */
        if (!waiting) usleep(10000);
    }
    CHECK(waiting);
    unsigned long nr, a0;
    CHECK_EQ(sscanf(buf, "%lu %lx", &nr, &a0), 2);
    CHECK_EQ(nr, (unsigned long)SYS_read);
    CHECK_EQ(write(p[1], "x", 1), 1);
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(slurp("/proc/self/syscall", buf, sizeof buf) > 0);
    CHECK(!strncmp(buf, "running", 7));
    close(p[1]);
}

T_MAIN("procfs",
       TCASE(self_links), TCASE(stat_file), TCASE(status_file), TCASE(cmdline_environ_exe),
       TCASE(comm_file), TCASE(maps_file), TCASE(fd_links), TCASE(fdinfo_file),
       TCASE(cwd_and_root), TCASE(task_directories), TCASE(process_list_and_exit),
       TCASE(privacy), TCASE(system_files), TCASE(sys_kernel), TCASE(limits_file),
       TCASE(directory_listing), TCASE(syscall_file))
