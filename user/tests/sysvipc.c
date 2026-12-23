/*
 * sysvipc: System V message queues and semaphores.
 *
 * fakeroot (under every makepkg and Debian package build) sends its
 * daemon requests through a message queue, each answer addressed by the
 * asker's pid as the message type, and holds a semaphore with SEM_UNDO
 * while it talks.  These tests do the same between processes, plus the
 * edge cases: type selection, E2BIG and MSG_NOERROR, IPC_NOWAIT, a full
 * queue blocking a sender, EIDRM for a waiter, all-or-nothing semop,
 * semtimedop's timeout, and SEM_UNDO given back when a process dies.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <signal.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/wait.h>
#include <time.h>

struct m {
    long type;
    char text[64];
};

union semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

static int waited(pid_t p)
{
    int st;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

T(msg_basic)
{
    int q = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    CHECK(q >= 0);
    struct m a = {5, "five"}, b = {3, "three"}, c = {5, "five again"}, r;
    CHECK_EQ(msgsnd(q, &a, strlen(a.text) + 1, 0), 0);
    CHECK_EQ(msgsnd(q, &b, strlen(b.text) + 1, 0), 0);
    CHECK_EQ(msgsnd(q, &c, strlen(c.text) + 1, 0), 0);
    struct msqid_ds ds;
    CHECK_EQ(msgctl(q, IPC_STAT, &ds), 0);
    CHECK_EQ(ds.msg_qnum, 3);
    CHECK_EQ(ds.msg_lspid, getpid());
    /* type 3: the first of type 3 */
    CHECK_EQ(msgrcv(q, &r, sizeof r.text, 3, 0), 6);
    CHECK(!strcmp(r.text, "three"));
    /* negative: the lowest type up to 5, first of equals */
    CHECK_EQ(msgrcv(q, &r, sizeof r.text, -5, 0), 5);
    CHECK(!strcmp(r.text, "five"));
    /* too long for the buffer: E2BIG, and the message stays */
    CHECK_ERR(msgrcv(q, &r, 3, 0, 0), E2BIG);
    CHECK_EQ(msgrcv(q, &r, 4, 0, MSG_NOERROR), 4);
    CHECK(!memcmp(r.text, "five", 4));
    CHECK_ERR(msgrcv(q, &r, sizeof r.text, 0, IPC_NOWAIT), ENOMSG);
    CHECK_ERR(msgsnd(q, &(struct m){0, "x"}, 2, 0), EINVAL);
    /* MSG_EXCEPT */
    CHECK_EQ(msgsnd(q, &a, 5, 0), 0);
    CHECK_EQ(msgsnd(q, &b, 6, 0), 0);
    CHECK_EQ(msgrcv(q, &r, sizeof r.text, 5, MSG_EXCEPT), 6);
    CHECK_EQ(r.type, 3);
    CHECK_EQ(msgctl(q, IPC_RMID, NULL), 0);
    CHECK_ERR(msgsnd(q, &a, 5, 0), EINVAL);
}

T(msg_keys)
{
    key_t k = 0x5d17700 + getpid();
    int q = msgget(k, IPC_CREAT | IPC_EXCL | 0600);
    CHECK(q >= 0);
    CHECK_EQ(msgget(k, 0), q);
    CHECK_ERR(msgget(k, IPC_CREAT | IPC_EXCL | 0600), EEXIST);
    CHECK_ERR(msgget(k + 1, 0), ENOENT);
    CHECK_EQ(msgctl(q, IPC_RMID, NULL), 0);
    int q2 = msgget(k, IPC_CREAT | 0600);
    CHECK(q2 >= 0 && q2 != q);          /* a new id for the same slot */
    msgctl(q2, IPC_RMID, NULL);
}

/* fakeroot's pattern: a daemon answers each request with the asker's
 * pid as the type; several clients at once. */
T(msg_daemon)
{
    int req = msgget(IPC_PRIVATE, IPC_CREAT | 0600), ans = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    CHECK(req >= 0 && ans >= 0);
    pid_t d = fork();
    if (d == 0) {
        for (int n = 0; n < 4 * 50; n++) {
            struct m in, out;
            if (msgrcv(req, &in, sizeof in.text, 0, 0) < 0) _exit(1);
            out.type = atol(in.text);
            snprintf(out.text, sizeof out.text, "ok %ld", out.type);
            if (msgsnd(ans, &out, strlen(out.text) + 1, 0)) _exit(2);
        }
        _exit(0);
    }
    pid_t c[4];
    for (int i = 0; i < 4; i++) {
        c[i] = fork();
        if (c[i] == 0) {
            for (int n = 0; n < 50; n++) {
                struct m out = {1, ""}, in;
                snprintf(out.text, sizeof out.text, "%d", getpid());
                if (msgsnd(req, &out, strlen(out.text) + 1, 0)) _exit(1);
                if (msgrcv(ans, &in, sizeof in.text, getpid(), 0) < 0) _exit(2);
                char want[32];
                snprintf(want, sizeof want, "ok %d", getpid());
                if (strcmp(in.text, want)) _exit(3);
            }
            _exit(0);
        }
    }
    for (int i = 0; i < 4; i++) CHECK_EQ(waited(c[i]), 0);
    CHECK_EQ(waited(d), 0);
    msgctl(req, IPC_RMID, NULL);
    msgctl(ans, IPC_RMID, NULL);
}

/* A full queue blocks the sender until someone reads. */
T(msg_full)
{
    int q = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    struct msqid_ds ds;
    CHECK_EQ(msgctl(q, IPC_STAT, &ds), 0);
    ds.msg_qbytes = 100;
    CHECK_EQ(msgctl(q, IPC_SET, &ds), 0);
    struct m a = {1, ""};
    CHECK_EQ(msgsnd(q, &a, 60, 0), 0);
    CHECK_ERR(msgsnd(q, &a, 60, IPC_NOWAIT), EAGAIN);
    pid_t p = fork();
    if (p == 0) _exit(msgsnd(q, &a, 60, 0) ? 1 : 0);
    usleep(100000);
    CHECK_EQ(waitpid(p, NULL, WNOHANG), 0);         /* still waiting */
    struct m r;
    CHECK_EQ(msgrcv(q, &r, sizeof r.text, 0, 0), 60);
    CHECK_EQ(waited(p), 0);
    CHECK_EQ(msgrcv(q, &r, sizeof r.text, 0, IPC_NOWAIT), 60);
    msgctl(q, IPC_RMID, NULL);
}

/* A reader waiting on a queue that goes away gets EIDRM. */
T(msg_removed)
{
    int q = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    pid_t p = fork();
    if (p == 0) {
        struct m r;
        errno = 0;
        ssize_t n = msgrcv(q, &r, sizeof r.text, 0, 0);
        _exit(n < 0 && errno == EIDRM ? 0 : 1);
    }
    usleep(100000);
    CHECK_EQ(msgctl(q, IPC_RMID, NULL), 0);
    CHECK_EQ(waited(p), 0);
}

static void on_alarm(int s) { (void)s; }

T(msg_signal)
{
    int q = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    struct sigaction sa = {0};
    sa.sa_handler = on_alarm;
    sa.sa_flags = SA_RESTART;           /* msgrcv is never restarted anyway */
    sigaction(SIGALRM, &sa, NULL);
    ualarm(100000, 0);
    struct m r;
    CHECK_ERR(msgrcv(q, &r, sizeof r.text, 0, 0), EINTR);
    signal(SIGALRM, SIG_DFL);
    msgctl(q, IPC_RMID, NULL);
}

T(sem_basic)
{
    int s = semget(IPC_PRIVATE, 3, IPC_CREAT | 0600);
    CHECK(s >= 0);
    CHECK_EQ(semctl(s, 0, GETVAL), 0);
    CHECK_EQ(semctl(s, 1, SETVAL, (union semun){.val = 2}), 0);
    CHECK_EQ(semctl(s, 1, GETVAL), 2);
    unsigned short all[3] = {1, 2, 3}, got[3];
    CHECK_EQ(semctl(s, 0, SETALL, (union semun){.array = all}), 0);
    CHECK_EQ(semctl(s, 0, GETALL, (union semun){.array = got}), 0);
    CHECK(got[0] == 1 && got[1] == 2 && got[2] == 3);
    /* all or nothing: the second operation cannot go, so neither does */
    struct sembuf two[2] = {{0, -1, IPC_NOWAIT}, {1, -5, IPC_NOWAIT}};
    CHECK_ERR(semop(s, two, 2), EAGAIN);
    CHECK_EQ(semctl(s, 0, GETVAL), 1);
    two[1].sem_op = -2;
    CHECK_EQ(semop(s, two, 2), 0);
    CHECK_EQ(semctl(s, 0, GETVAL), 0);
    CHECK_EQ(semctl(s, 1, GETVAL), 0);
    CHECK_EQ(semctl(s, 1, GETPID), getpid());
    /* wait for zero */
    struct sembuf z = {2, 0, IPC_NOWAIT};
    CHECK_ERR(semop(s, &z, 1), EAGAIN);
    struct sembuf bad = {7, 1, 0};
    CHECK_ERR(semop(s, &bad, 1), EFBIG);
    struct semid_ds ds;
    CHECK_EQ(semctl(s, 0, IPC_STAT, (union semun){.buf = &ds}), 0);
    CHECK_EQ(ds.sem_nsems, 3);
    CHECK_EQ(semctl(s, 0, IPC_RMID), 0);
    CHECK_ERR(semctl(s, 0, GETVAL), EINVAL);
}

T(sem_wait_and_timeout)
{
    int s = semget(IPC_PRIVATE, 1, IPC_CREAT | 0600);
    struct timespec ts = {0, 100 * 1000 * 1000};
    struct sembuf down = {0, -1, 0}, up = {0, 1, 0};
    CHECK_ERR(semtimedop(s, &down, 1, &ts), EAGAIN);
    pid_t p = fork();
    if (p == 0) _exit(semop(s, &down, 1) ? 1 : 0);
    usleep(100000);
    CHECK_EQ(semctl(s, 0, GETNCNT), 1);
    CHECK_EQ(semop(s, &up, 1), 0);
    CHECK_EQ(waited(p), 0);
    CHECK_EQ(semctl(s, 0, GETVAL), 0);
    /* a waiter on a removed set: EIDRM */
    p = fork();
    if (p == 0) {
        errno = 0;
        int r = semop(s, &down, 1);
        _exit(r < 0 && errno == EIDRM ? 0 : 1);
    }
    usleep(100000);
    CHECK_EQ(semctl(s, 0, IPC_RMID), 0);
    CHECK_EQ(waited(p), 0);
}

/* fakeroot's lock: a process that dies holding it gives it back. */
T(sem_undo)
{
    int s = semget(IPC_PRIVATE, 1, IPC_CREAT | 0600);
    CHECK_EQ(semctl(s, 0, SETVAL, (union semun){.val = 1}), 0);
    pid_t p = fork();
    if (p == 0) {
        struct sembuf take = {0, -1, SEM_UNDO};
        if (semop(s, &take, 1)) _exit(1);
        for (;;) pause();
    }
    for (int i = 0; i < 100 && semctl(s, 0, GETVAL) != 0; i++) usleep(10000);
    CHECK_EQ(semctl(s, 0, GETVAL), 0);
    kill(p, SIGKILL);
    CHECK_EQ(waited(p), 128 + SIGKILL);
    CHECK_EQ(semctl(s, 0, GETVAL), 1);
    /* taken and given back by the process itself: nothing to undo */
    p = fork();
    if (p == 0) {
        struct sembuf take = {0, -1, SEM_UNDO}, give = {0, 1, SEM_UNDO};
        _exit(semop(s, &take, 1) || semop(s, &give, 1) ? 1 : 0);
    }
    CHECK_EQ(waited(p), 0);
    CHECK_EQ(semctl(s, 0, GETVAL), 1);
    semctl(s, 0, IPC_RMID);
}

T_MAIN("sysvipc", TCASE(msg_basic), TCASE(msg_keys), TCASE(msg_daemon), TCASE(msg_full), TCASE(msg_removed),
       TCASE(msg_signal), TCASE(sem_basic), TCASE(sem_wait_and_timeout), TCASE(sem_undo))
