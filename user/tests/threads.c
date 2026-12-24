/*
 * threads: POSIX threads on clone, futexes and thread-local storage.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

static void *ret_arg(void *a) { return a; }

T(create_and_join)
{
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, ret_arg, (void *)0x5eed), 0);
    void *r = NULL;
    CHECK_EQ(pthread_join(t, &r), 0);
    CHECK(r == (void *)0x5eed);
}

static void *tid_of(void *a)
{
    *(pid_t *)a = (pid_t)syscall(SYS_gettid);
    return NULL;
}

T(threads_share_pid)
{
    pthread_t t;
    pid_t tid = 0;
    pthread_create(&t, NULL, tid_of, &tid);
    pthread_join(t, NULL);
    CHECK(tid > 0);
    CHECK(tid != getpid());
    CHECK_EQ(syscall(SYS_gettid), getpid());      /* the main thread's tid is the pid */
}

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static void *add_many(void *a)
{
    for (int i = 0; i < 20000; i++) {
        pthread_mutex_lock(&m);
        counter++;
        pthread_mutex_unlock(&m);
    }
    return NULL;
}

T(mutex_contention)
{
    enum { N = 8 };
    pthread_t t[N];
    counter = 0;
    for (int i = 0; i < N; i++) CHECK_EQ(pthread_create(&t[i], NULL, add_many, NULL), 0);
    for (int i = 0; i < N; i++) pthread_join(t[i], NULL);
    CHECK_EQ(counter, N * 20000);
}

static atomic_long acount;
static void *add_atomic(void *a)
{
    for (int i = 0; i < 100000; i++) atomic_fetch_add(&acount, 1);
    return NULL;
}

T(atomics_across_threads)
{
    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, add_atomic, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK_EQ(atomic_load(&acount), 400000);
}

static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int ready, consumed;

static void *consumer(void *a)
{
    pthread_mutex_lock(&m);
    while (!ready) pthread_cond_wait(&cv, &m);
    consumed++;
    pthread_mutex_unlock(&m);
    return NULL;
}

T(condition_variable)
{
    enum { N = 5 };
    pthread_t t[N];
    ready = consumed = 0;
    for (int i = 0; i < N; i++) pthread_create(&t[i], NULL, consumer, NULL);
    struct timespec d = { 0, 20000000 };
    nanosleep(&d, NULL);
    pthread_mutex_lock(&m);
    ready = 1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&m);
    for (int i = 0; i < N; i++) pthread_join(t[i], NULL);
    CHECK_EQ(consumed, N);
}

T(timed_wait_times_out)
{
    pthread_mutex_lock(&m);
    struct timespec abs;
    clock_gettime(CLOCK_REALTIME, &abs);
    abs.tv_nsec += 50000000;
    if (abs.tv_nsec >= 1000000000) { abs.tv_sec++; abs.tv_nsec -= 1000000000; }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK_EQ(pthread_cond_timedwait(&cv, &m, &abs), ETIMEDOUT);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    pthread_mutex_unlock(&m);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK(ms >= 40 && ms < 1000);
}

static sem_t sem;
static void *post_later(void *a)
{
    struct timespec d = { 0, 10000000 };
    for (int i = 0; i < 3; i++) { nanosleep(&d, NULL); sem_post(&sem); }
    return NULL;
}

T(semaphores)
{
    CHECK_EQ(sem_init(&sem, 0, 0), 0);
    pthread_t t;
    pthread_create(&t, NULL, post_later, NULL);
    for (int i = 0; i < 3; i++) CHECK_EQ(sem_wait(&sem), 0);
    CHECK_EQ(sem_trywait(&sem), -1);
    CHECK_EQ(errno, EAGAIN);
    pthread_join(t, NULL);
    sem_destroy(&sem);
}

static __thread int tls_value = 42;
static void *tls_check(void *a)
{
    int ok = tls_value == 42;      /* a fresh copy of the initial value */
    tls_value = (int)(long)a;
    for (volatile int i = 0; i < 100000; i++) { }
    ok = ok && tls_value == (int)(long)a;
    return (void *)(long)ok;
}

T(thread_local_storage)
{
    pthread_t t[4];
    tls_value = 7;
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, tls_check, (void *)(100 + i));
    for (int i = 0; i < 4; i++) {
        void *ok;
        pthread_join(t[i], &ok);
        CHECK(ok == (void *)1);
    }
    CHECK_EQ(tls_value, 7);
}

static void *spin_forever(void *a)
{
    for (;;) pause();
    return NULL;
}

T(exit_ends_all_threads)
{
    pid_t c = fork();
    if (c == 0) {
        pthread_t t;
        for (int i = 0; i < 3; i++) pthread_create(&t, NULL, spin_forever, NULL);
        exit(9);                    /* exit_group: the other threads go too */
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 9);
}

static volatile uintptr_t bad_addr = 8;
static void *crash(void *a)
{
    *(volatile int *)bad_addr = 0;
    return NULL;
}

T(fault_in_thread_kills_process)
{
    pid_t c = fork();
    if (c == 0) {
        pthread_t t;
        pthread_create(&t, NULL, crash, NULL);
        for (;;) pause();
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGSEGV);
}

static void *detached(void *a)
{
    atomic_fetch_add((atomic_int *)a, 1);
    return NULL;
}

T(many_short_threads)
{
    static atomic_int done;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    for (int i = 0; i < 200; i++) {
        pthread_t t;
        int r = pthread_create(&t, i % 2 ? &at : NULL, detached, &done);
        CHECK_EQ(r, 0);
        if (r) break;
        if (!(i % 2)) pthread_join(t, NULL);
    }
    for (int i = 0; i < 200 && atomic_load(&done) < 200; i++) {
        struct timespec d = { 0, 5000000 };
        nanosleep(&d, NULL);
    }
    CHECK_EQ(atomic_load(&done), 200);
}

static pthread_mutex_t robust;
static void *die_holding(void *a)
{
    pthread_mutex_lock(&robust);
    pthread_exit(NULL);             /* ends without unlocking */
}

T(robust_mutex_owner_died)
{
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&robust, &ma);
    pthread_t t;
    pthread_create(&t, NULL, die_holding, NULL);
    pthread_join(t, NULL);
    CHECK_EQ(pthread_mutex_lock(&robust), EOWNERDEAD);
    CHECK_EQ(pthread_mutex_consistent(&robust), 0);
    CHECK_EQ(pthread_mutex_unlock(&robust), 0);
}

static volatile int sig_thread_hit;
static void on_usr2(int s) { sig_thread_hit = (int)syscall(SYS_gettid); }
static void *wait_for_signal(void *a)
{
    *(pid_t *)a = (pid_t)syscall(SYS_gettid);
    while (!sig_thread_hit) pause();
    return NULL;
}

T(signal_to_one_thread)
{
    signal(SIGUSR2, on_usr2);
    pid_t tid = 0;
    pthread_t t;
    pthread_create(&t, NULL, wait_for_signal, &tid);
    while (!__atomic_load_n(&tid, __ATOMIC_ACQUIRE)) sched_yield();
    CHECK_EQ(pthread_kill(t, SIGUSR2), 0);
    pthread_join(t, NULL);
    CHECK_EQ(sig_thread_hit, tid);
    signal(SIGUSR2, SIG_DFL);
}

/* kill(getpid()) from a second thread while the first sleeps in read():
 * the first takes it (the read ends with EINTR), as on Linux, where the
 * thread the kernel wakes for a process signal is the one that gets it.
 * A FUSE daemon's keep-alive thread stops the daemon this way. */
static volatile pid_t term_tid;
static void on_term(int s) { term_tid = (pid_t)syscall(SYS_gettid); }
static void *send_term(void *a)
{
    struct timespec ts = { 0, 100 * 1000000 };
    nanosleep(&ts, NULL);       /* the main thread is in read() by now */
    kill(getpid(), SIGTERM);
    for (int i = 0; i < 200000000 && !term_tid; i++) __asm__ volatile("" ::: "memory");
    return a;
}

T(process_signal_goes_to_the_woken_thread)
{
    struct sigaction sa = { 0 };
    sa.sa_handler = on_term;      /* no SA_RESTART: read ends */
    sigaction(SIGTERM, &sa, NULL);
    int p[2];
    CHECK_EQ(pipe(p), 0);
    term_tid = 0;
    pthread_t t;
    pthread_create(&t, NULL, send_term, NULL);
    char c;
    errno = 0;
    ssize_t n = read(p[0], &c, 1);
    int e = errno;
    pthread_join(t, NULL);
    CHECK_EQ(n, -1);
    CHECK_EQ(e, EINTR);
    CHECK_EQ(term_tid, (pid_t)syscall(SYS_gettid));
    close(p[0]), close(p[1]);
    signal(SIGTERM, SIG_DFL);
}

T_MAIN("threads",
       TCASE(create_and_join), TCASE(threads_share_pid), TCASE(mutex_contention),
       TCASE(atomics_across_threads), TCASE(condition_variable), TCASE(timed_wait_times_out),
       TCASE(semaphores), TCASE(thread_local_storage), TCASE(exit_ends_all_threads),
       TCASE(fault_in_thread_kills_process), TCASE(many_short_threads),
       TCASE(robust_mutex_owner_died), TCASE(signal_to_one_thread),
       TCASE(process_signal_goes_to_the_woken_thread))
