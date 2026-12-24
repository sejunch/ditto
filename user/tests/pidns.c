/*
 * pidns: pid namespaces (and the IPC namespace), as bubblewrap's
 * --unshare-pid and Chromium's zygote use them.
 *
 * The first child after unshare(CLONE_NEWPID) is pid 1 of the new
 * namespace and sees no parent; its children number from 2; wait and
 * SIGCHLD give the numbers of the waiter's namespace; /proc mounted from
 * inside shows only the namespace; its init ignores signals it does not
 * handle from inside but not SIGKILL from outside; when init ends, the
 * rest of the namespace is killed and no process can be made there any
 * more; PR_SET_CHILD_SUBREAPER adopts orphans.  System V IPC objects of
 * another IPC namespace cannot be seen.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"
#include <dirent.h>
#include <sched.h>
#include <signal.h>
#include <sys/ipc.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int status_of(pid_t p)
{
    int st = -1;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

static int ns_init(void)
{
    if (getpid() != 1 || getppid() != 0) return 1;
    pid_t c = fork();
    if (c == 0) _exit(getpid() == 2 && getppid() == 1 ? 7 : 8);
    if (c != 2) return 2;
    int st;
    if (waitpid(-1, &st, 0) != 2 || !WIFEXITED(st) || WEXITSTATUS(st) != 7) return 3;
    /* kill(2): numbers of this namespace */
    if (kill(1, 0)) return 4;
    return 0;
}

T(first_child_is_init)
{
    pid_t p = fork();
    if (p == 0) {
        if (unshare(CLONE_NEWPID)) _exit(50);
        /* the caller stays where it is; its next child is the init */
        pid_t me = getpid();
        if (me == 1) _exit(51);
        pid_t c = fork();
        if (c < 0) _exit(52);
        if (c == 0) _exit(ns_init());
        int r = status_of(c);
        _exit(r);
    }
    CHECK_EQ(status_of(p), 0);
}

static int proc_inside(void)
{
    mkdir("/tmp/pidns-proc", 0755);
    if (mount("proc", "/tmp/pidns-proc", "proc", 0, NULL)) return 1;
    pid_t c = fork();
    if (c == 0) { pause(); _exit(0); }
    char buf[64];
    ssize_t n = readlink("/tmp/pidns-proc/self", buf, sizeof buf - 1);
    if (n != 1 || buf[0] != '1') return 2;
    DIR *d = opendir("/tmp/pidns-proc");
    if (!d) return 3;
    int procs = 0, others = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        if (!strcmp(e->d_name, "1") || !strcmp(e->d_name, "2")) procs++;
        else others++;
    }
    closedir(d);
    if (procs != 2 || others) return 4;
    char st[1024];
    if (sbx_read_file("/tmp/pidns-proc/2/status", st, sizeof st) <= 0) return 5;
    if (!strstr(st, "\nPid:\t2\n") || !strstr(st, "\nPPid:\t1\n")) return 6;
    struct stat sb;
    if (stat("/tmp/pidns-proc/3", &sb) == 0) return 7;
    kill(c, SIGKILL);
    waitpid(c, NULL, 0);
    umount2("/tmp/pidns-proc", 0);
    return 0;
}

T(proc_shows_only_the_namespace)
{
    pid_t p = fork();
    if (p == 0) {
        if (unshare(CLONE_NEWPID)) _exit(50);
        pid_t c = fork();
        if (c == 0) _exit(proc_inside());
        _exit(status_of(c));
    }
    CHECK_EQ(status_of(p), 0);
}

static int pipefd[2];

static int dying_init(void)
{
    /* a grandchild that would live on, holding the pipe */
    pid_t g = fork();
    if (g == 0) {
        close(pipefd[0]);
        for (;;) pause();
    }
    close(pipefd[1]);
    /* signals with no handler from inside do nothing to init */
    if (kill(1, SIGTERM) || kill(1, SIGKILL)) return 1;
    usleep(20 * 1000);
    return 0;                       /* init ends: the namespace goes */
}

T(init_takes_the_namespace_along)
{
    CHECK_EQ(pipe(pipefd), 0);
    pid_t p = fork();
    if (p == 0) {
        if (unshare(CLONE_NEWPID)) _exit(50);
        pid_t c = fork();
        if (c == 0) _exit(dying_init());
        close(pipefd[1]);
        int r = status_of(c);
        if (r) _exit(r);
        /* no more processes in a namespace whose init is gone */
        errno = 0;
        pid_t again = fork();
        if (again == 0) _exit(0);
        if (again != -1 || errno != ENOMEM) _exit(60);
        _exit(0);
    }
    close(pipefd[1]);
    char c;
    CHECK_EQ(read(pipefd[0], &c, 1), 0);        /* the grandchild was killed */
    close(pipefd[0]);
    CHECK_EQ(status_of(p), 0);
}

T(sigkill_from_outside_reaches_init)
{
    pid_t p = fork();
    if (p == 0) {
        if (unshare(CLONE_NEWPID)) _exit(50);
        pid_t c = fork();
        if (c == 0) { for (;;) pause(); }
        usleep(20 * 1000);
        kill(c, SIGTERM);                       /* no handler: ignored, even from outside */
        usleep(20 * 1000);
        if (waitpid(c, NULL, WNOHANG) != 0) _exit(1);
        kill(c, SIGKILL);                       /* SIGKILL from outside: delivered */
        int st;
        waitpid(c, &st, 0);
        _exit(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL ? 0 : 2);

    }
    CHECK_EQ(status_of(p), 0);
}

static int sub(void)
{
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0)) return 1;
    pid_t mid = fork();
    if (mid == 0) {
        pid_t g = fork();
        if (g == 0) { usleep(50 * 1000); _exit(9); }
        _exit(0);                               /* orphans g */
    }
    if (status_of(mid) != 0) return 2;
    int st;
    pid_t got = waitpid(-1, &st, 0);            /* we adopted the grandchild */
    if (got <= 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 9) return 3;
    return 0;
}

T(subreaper_adopts_orphans)
{
    pid_t p = fork();
    if (p == 0) _exit(sub());
    CHECK_EQ(status_of(p), 0);
}

static int other_ipc(void)
{
    if (unshare(CLONE_NEWIPC)) return 1;
    errno = 0;
    if (shmget(0x5eed, 0, 0) != -1 || errno != ENOENT) return 2;
    int id = shmget(0x5eed, 4096, IPC_CREAT | 0600);
    if (id < 0) return 3;
    shmctl(id, IPC_RMID, NULL);
    return 0;
}

T(ipc_namespace_hides_objects)
{
    int id = shmget(0x5eed, 4096, IPC_CREAT | 0600);
    CHECK(id >= 0);
    pid_t p = fork();
    if (p == 0) _exit(other_ipc());
    CHECK_EQ(status_of(p), 0);
    CHECK_EQ(shmget(0x5eed, 0, 0), id);         /* ours is still there */
    shmctl(id, IPC_RMID, NULL);
}

static int nested(void)
{
    /* a user namespace, then a pid namespace it owns, as bwrap does */
    if (setgid(1000) || setuid(1000)) return 1;
    if (unshare(CLONE_NEWUSER | CLONE_NEWPID)) return 2;
    pid_t c = fork();
    if (c == 0) _exit(getpid() == 1 ? 0 : 3);
    return status_of(c);
}

T(user_namespace_owns_pid_namespace)
{
    pid_t p = fork();
    if (p == 0) _exit(nested());
    CHECK_EQ(status_of(p), 0);
}

T_MAIN("pidns",
       TCASE(first_child_is_init),
       TCASE(proc_shows_only_the_namespace),
       TCASE(init_takes_the_namespace_along),
       TCASE(sigkill_from_outside_reaches_init),
       TCASE(subreaper_adopts_orphans),
       TCASE(ipc_namespace_hides_objects),
       TCASE(user_namespace_owns_pid_namespace))
