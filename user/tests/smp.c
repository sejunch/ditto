/*
 * smp: threads on several CPUs at once.
 *
 * Booted with one CPU (the default) the tests that need more say so and
 * pass; `make test CPUS=4` runs them for real.  The memory tests are the
 * ones a kernel without TLB flush requests fails: another CPU keeps using
 * a mapping that the kernel already changed.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

static int ncpus(void)
{
    cpu_set_t s;
    if (sched_getaffinity(0, sizeof s, &s) < 0) return 1;
    return CPU_COUNT(&s);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static bool one_cpu(void)
{
    if (ncpus() > 1) return false;
    printf("    (one CPU: nothing to run in parallel)\n");
    return true;
}

/* ---- every CPU runs a thread ---- */

static atomic_ulong seen;           /* one bit per CPU a thread ran on */
static atomic_int stop;

static void *spin_and_look(void *a)
{
    (void)a;
    while (!atomic_load(&stop)) {
        unsigned cpu = 0;
        if (syscall(SYS_getcpu, &cpu, NULL, NULL) == 0 && cpu < 64) atomic_fetch_or(&seen, 1UL << cpu);
    }
    return NULL;
}

T(threads_run_on_every_cpu)
{
    int n = ncpus();
    printf("    %d CPUs\n", n);
    if (one_cpu()) return;
    enum { MAX = 16 };
    if (n > MAX) n = MAX;
    pthread_t t[MAX];
    atomic_store(&seen, 0);
    atomic_store(&stop, 0);
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, spin_and_look, NULL);
    unsigned long all = n >= 64 ? ~0UL : (1UL << n) - 1;
    double end = now() + 10;
    while ((atomic_load(&seen) & all) != all && now() < end) sched_yield();
    atomic_store(&stop, 1);
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    CHECK_EQ(atomic_load(&seen) & all, all);
}

/* ---- the work really overlaps ---- */

static volatile uint64_t sink;

static void *work(void *a)
{
    uint64_t x = (uint64_t)(uintptr_t)a | 1;
    for (int i = 0; i < 6000000; i++) x = x * 6364136223846793005ULL + 1442695040888963407ULL;
    sink = x;
    return NULL;
}

T(threads_finish_sooner_together)
{
    if (one_cpu()) return;
    int n = ncpus() < 4 ? ncpus() : 4;
    double t0 = now();
    work((void *)1);
    double one = now() - t0;
    pthread_t t[4];
    t0 = now();
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, work, (void *)(uintptr_t)(i + 2));
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    double all = now() - t0;
    printf("    one thread %.0f ms, %d threads %.0f ms (%.1fx the work in %.1fx the time)\n",
           one * 1000, n, all * 1000, (double)n, all / one);
    CHECK(all < 0.9 * n * one);     /* at least some of it ran side by side */
}

/* ---- another CPU sees a mapping change ---- */

static volatile int *shared_page;
static atomic_int reader_saw, reader_ready, reader_stop;

static void *read_page(void *a)
{
    (void)a;
    while (!atomic_load(&reader_stop)) {
        int v = *(volatile int *)shared_page;
        atomic_store(&reader_saw, v);
        atomic_store(&reader_ready, 1);
    }
    return NULL;
}

/* MAP_FIXED over a page that another thread keeps reading: the thread
 * must see the new page, not the old one through its CPU's TLB. */
T(replaced_mapping_seen_by_other_cpu)
{
    int *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    *p = 1;
    shared_page = p;
    atomic_store(&reader_ready, 0);
    atomic_store(&reader_stop, 0);
    pthread_t t;
    pthread_create(&t, NULL, read_page, NULL);
    while (!atomic_load(&reader_ready)) sched_yield();
    for (int round = 2; round < 50; round++) {
        int *q = mmap(p, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        CHECK(q == p);
        *q = round;
        double end = now() + 5;
        while (atomic_load(&reader_saw) != round && now() < end) {}
        if (atomic_load(&reader_saw) != round) {
            CHECK_EQ(atomic_load(&reader_saw), round);
            break;
        }
    }
    atomic_store(&reader_stop, 1);
    pthread_join(t, NULL);
    munmap(p, 4096);
}

static sigjmp_buf writer_jmp;
static atomic_int writer_faulted, writer_ready;

static void on_segv(int sig)
{
    (void)sig;
    atomic_store(&writer_faulted, 1);
    siglongjmp(writer_jmp, 1);
}

static void *write_page(void *a)
{
    (void)a;
    if (sigsetjmp(writer_jmp, 1)) return NULL;
    for (int i = 0;; i++) {
        *(volatile int *)shared_page = i;
        atomic_store(&writer_ready, 1);
    }
}

/* mprotect(PROT_READ) while another thread keeps writing: its next writes
 * must fault, not keep going through a writable TLB entry. */
T(mprotect_stops_writer_on_other_cpu)
{
    int *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    shared_page = p;
    struct sigaction sa = { .sa_handler = on_segv };
    sigaction(SIGSEGV, &sa, NULL);
    atomic_store(&writer_faulted, 0);
    atomic_store(&writer_ready, 0);
    pthread_t t;
    pthread_create(&t, NULL, write_page, NULL);
    while (!atomic_load(&writer_ready)) sched_yield();
    CHECK_EQ(mprotect(p, 4096, PROT_READ), 0);
    int a = *(volatile int *)p;
    double end = now() + 5;
    while (!atomic_load(&writer_faulted) && now() < end) {}
    CHECK(atomic_load(&writer_faulted));
    if (atomic_load(&writer_faulted)) {
        pthread_join(t, NULL);
        /* After mprotect returned, the page did not change any more. */
        CHECK_EQ(*(volatile int *)p, a);
    }
    signal(SIGSEGV, SIG_DFL);
    munmap(p, 4096);
}

static atomic_int counter_stop;

static void *count_up(void *a)
{
    (void)a;
    for (int i = 1; !atomic_load(&counter_stop); i++) *(volatile int *)shared_page = i;
    return NULL;
}

/* fork while another thread writes a private page: the child's copy is
 * frozen at the fork, even though that thread runs on during it. */
T(fork_freezes_child_copy_while_threads_write)
{
    int *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    shared_page = p;
    *p = 0;
    atomic_store(&counter_stop, 0);
    pthread_t t;
    pthread_create(&t, NULL, count_up, NULL);
    while (*(volatile int *)p < 1000) sched_yield();
    for (int k = 0; k < 5; k++) {
        pid_t pid = fork();
        if (pid == 0) {
            int first = *(volatile int *)p;
            struct timespec ts = { 0, 50 * 1000 * 1000 };
            nanosleep(&ts, NULL);
            _exit(*(volatile int *)p == first ? 0 : 1);
        }
        int st = -1;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    atomic_store(&counter_stop, 1);
    pthread_join(t, NULL);
    munmap(p, 4096);
}

/* ---- sched_setaffinity ---- */

struct pinned {
    int cpu;                        /* where it was put */
    atomic_int wrong;               /* times it was seen elsewhere */
    int looks;
};

static void *stay_put(void *a)
{
    struct pinned *p = a;
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(p->cpu, &s);
    if (sched_setaffinity(0, sizeof s, &s) < 0) {
        atomic_fetch_add(&p->wrong, 1);
        return NULL;
    }
    double end = now() + 0.5;
    while (now() < end) {
        unsigned cpu = 0;
        syscall(SYS_getcpu, &cpu, NULL, NULL);
        if ((int)cpu != p->cpu) atomic_fetch_add(&p->wrong, 1);
        p->looks++;
        if (p->looks % 64 == 0) sched_yield();         /* chances to be moved */
    }
    return NULL;
}

/* Each thread asks for one CPU of its own (the busiest arrangement for the
 * balancer, which would like to move them) and must never be seen on any
 * other; the mask reads back; a mask of no CPU that is there is refused. */
T(affinity_keeps_each_thread_on_its_cpu)
{
    int n = ncpus();
    if (one_cpu()) return;
    enum { MAX = 16 };
    if (n > MAX) n = MAX;
    struct pinned p[MAX];
    pthread_t t[MAX * 2];
    for (int i = 0; i < n; i++) {
        p[i].cpu = n - 1 - i;
        atomic_store(&p[i].wrong, 0);
        p[i].looks = 0;
    }
    /* two threads per CPU: the balancer sees uneven queues if it ignores masks */
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, stay_put, &p[i]);
    struct pinned q[MAX];
    for (int i = 0; i < n; i++) {
        q[i].cpu = p[i].cpu;
        atomic_store(&q[i].wrong, 0);
        q[i].looks = 0;
        pthread_create(&t[n + i], NULL, stay_put, &q[i]);
    }
    for (int i = 0; i < 2 * n; i++) pthread_join(t[i], NULL);
    for (int i = 0; i < n; i++) {
        CHECK_EQ(atomic_load(&p[i].wrong), 0);
        CHECK_EQ(atomic_load(&q[i].wrong), 0);
        CHECK(p[i].looks > 0);
    }

    cpu_set_t s, back;
    CPU_ZERO(&s);
    CPU_SET(n - 1, &s);
    CHECK_EQ(sched_setaffinity(0, sizeof s, &s), 0);
    CHECK_EQ(sched_getaffinity(0, sizeof back, &back), 0);
    CHECK_EQ(CPU_COUNT(&back), 1);
    CHECK(CPU_ISSET(n - 1, &back));
    unsigned cpu = 99;
    syscall(SYS_getcpu, &cpu, NULL, NULL);
    CHECK_EQ((int)cpu, n - 1);                          /* moved at once */
    CPU_ZERO(&s);
    CPU_SET(63, &s);                                    /* no such CPU */
    CHECK_EQ(sched_setaffinity(0, sizeof s, &s), -1);
    CPU_ZERO(&s);
    for (int i = 0; i < n; i++) CPU_SET(i, &s);
    CHECK_EQ(sched_setaffinity(0, sizeof s, &s), 0);
    CHECK_EQ(ncpus(), n);
}

/* ---- /proc/ditto/smp ---- */

/* Runs last: by now every CPU ran threads of this test and the memory
 * tests sent TLB flush requests, so the counters must show it. */
T(proc_shows_the_work_of_each_cpu)
{
    FILE *f = fopen("/proc/ditto/smp", "r");
    if (!f) { printf("    (no /proc/ditto/smp: not Ditto)\n"); return; }
    int n = ncpus(), cpus = -1, lines = 0;
    unsigned long shootdowns = 0, busy_cpus = 0;
    char key[32];
    unsigned long v;
    char line[160];
    while (fgets(line, sizeof line, f)) {
        int id;
        unsigned long user, sys, idle;
        if (sscanf(line, "cpu%d user %lu system %lu idle %lu", &id, &user, &sys, &idle) == 4) {
            lines++;
            if (user + sys > 0) busy_cpus++;
        } else if (sscanf(line, "%31s %lu", key, &v) == 2) {
            if (!strcmp(key, "cpus")) cpus = (int)v;
            if (!strcmp(key, "tlb_shootdowns")) shootdowns = v;
        }
    }
    fclose(f);
    CHECK_EQ(cpus, n);
    CHECK_EQ(lines, n);
    if (n > 1) {
        CHECK(shootdowns > 0);
        CHECK_EQ(busy_cpus, (unsigned long)n);
    }
}

T_MAIN("smp",
       TCASE(threads_run_on_every_cpu),
       TCASE(threads_finish_sooner_together),
       TCASE(replaced_mapping_seen_by_other_cpu),
       TCASE(mprotect_stops_writer_on_other_cpu),
       TCASE(fork_freezes_child_copy_while_threads_write),
       TCASE(affinity_keeps_each_thread_on_its_cpu),
       TCASE(proc_shows_the_work_of_each_cpu))
