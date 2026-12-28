/*
 * fsgsbase: user code setting its own FS and GS bases (wrfsbase,
 * wrgsbase), as winrun does at every call between a 32-bit Windows
 * program and its own 64-bit code.
 *
 * Where the CPU has FSGSBASE the kernel turns it on (CR4.FSGSBASE) and
 * says so in AT_HWCAP2 (HWCAP2_FSGSBASE, bit 1), as Linux does.  The
 * kernel then cannot keep the bases it last set: it reads them back from
 * the CPU when a task leaves it.  These tests hold it to that: bases set
 * by user code survive task switches (also between threads of one
 * process, each with its own), signals (a handler sees the interrupted
 * code's bases, and what it sets stays after sigreturn, as on Linux),
 * fork (the child starts with its parent's), arch_prctl(ARCH_GET_*) and
 * ptrace (PTRACE_GETREGS reads them, PTRACE_SETREGS sets them).  Where
 * the CPU lacks FSGSBASE the instructions must fault (SIGILL) and
 * AT_HWCAP2 must not claim them.
 *
 * FS is this program's own thread pointer (musl's TLS), so the FS tests
 * change it only inside asm that calls the kernel directly and puts it
 * back before any C runs; GS is unused by the C library.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <sys/auxv.h>
#include <sys/ptrace.h>
#include <sys/time.h>
#include <sys/syscall.h>
#include <sys/user.h>
#include <sys/wait.h>

#define ARCH_SET_GS 0x1001
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004

static int have(void) { return (getauxval(AT_HWCAP2) & 2) != 0; }

static int cpu_has(void)
{
    uint32_t a = 7, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return b & 1;
}

#define SKIP_WITHOUT() do { \
    if (!have()) { printf("      이 CPU는 FSGSBASE가 없어 건너뜁니다\n"); return; } \
} while (0)

static uint64_t rdgs(void) { uint64_t v; __asm__ volatile("rdgsbase %0" : "=r"(v)); return v; }
static void wrgs(uint64_t v) { __asm__ volatile("wrgsbase %0" :: "r"(v) : "memory"); }

/* A few spinning children, so that a yield or a sleep really switches. */
static void busy(pid_t *kids, int n)
{
    for (int i = 0; i < n; i++) {
        kids[i] = fork();
        if (kids[i] == 0) for (;;) __asm__ volatile("" ::: "memory");
    }
}

static void unbusy(pid_t *kids, int n)
{
    for (int i = 0; i < n; i++) {
        kill(kids[i], SIGKILL);
        waitpid(kids[i], NULL, 0);
    }
}

/* FS := v, n raw sched_yield calls, then the FS base read back by
 * rdfsbase (*got) and by arch_prctl(ARCH_GET_FS) (*asked); FS restored. */
static void fs_over_yields(uint64_t v, int n, uint64_t *got, uint64_t *asked)
{
    uint64_t old, g, slot = 0;
    uint64_t *sp = &slot;
    __asm__ volatile(
        "rdfsbase %[old]\n\t"
        "wrfsbase %[v]\n"
        "1:\n\t"
        "mov $24, %%eax\n\t"                /* sched_yield */
        "syscall\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        "mov $158, %%eax\n\t"               /* arch_prctl(ARCH_GET_FS, sp) */
        "mov $0x1003, %%edi\n\t"
        "mov %[sp], %%rsi\n\t"
        "syscall\n\t"
        "rdfsbase %[g]\n\t"
        "wrfsbase %[old]\n\t"
        : [old] "=&r"(old), [g] "=&r"(g), [n] "+r"(n)
        : [v] "r"(v), [sp] "r"(sp)
        : "rax", "rcx", "rdx", "rdi", "rsi", "r11", "memory", "cc");
    *got = g;
    *asked = slot;
}

T(hwcap2_says_what_the_cpu_has)
{
    /* The kernel turns FSGSBASE on wherever the CPU has it. */
    CHECK_EQ(have(), cpu_has());
}

static sigjmp_buf ill_jmp;
static void on_ill(int s) { siglongjmp(ill_jmp, 1); }

T(instructions_fault_when_off)
{
    if (have()) return;
    struct sigaction sa = { .sa_handler = on_ill }, old;
    sigaction(SIGILL, &sa, &old);
    volatile int faulted = 0;
    if (!sigsetjmp(ill_jmp, 1)) {
        uint64_t v;
        __asm__ volatile("rdgsbase %0" : "=r"(v));
        (void)v;
    } else {
        faulted = 1;
    }
    sigaction(SIGILL, &old, NULL);
    CHECK(faulted);
}

T(bases_survive_switches)
{
    SKIP_WITHOUT();
    pid_t kids[3];
    busy(kids, 3);
    uint64_t want = 0x7f1234560000, got = 0, asked = 0;
    fs_over_yields(want, 300, &got, &asked);
    CHECK_EQ(got, want);
    CHECK_EQ(asked, want);

    wrgs(0x5a5a5000);
    for (int i = 0; i < 200; i++) sched_yield();
    struct timespec ts = { 0, 2000000 };
    nanosleep(&ts, NULL);
    uint64_t g = rdgs(), a = 0;
    syscall(SYS_arch_prctl, ARCH_GET_GS, &a);
    wrgs(0);
    unbusy(kids, 3);
    CHECK_EQ(g, 0x5a5a5000ull);
    CHECK_EQ(a, 0x5a5a5000ull);
}

T(arch_prctl_and_wrgsbase_agree)
{
    SKIP_WITHOUT();
    /* Set by the kernel, read by the instruction; and the other way. */
    CHECK_EQ(syscall(SYS_arch_prctl, ARCH_SET_GS, 0x1000ul), 0);
    CHECK_EQ(rdgs(), 0x1000ull);
    wrgs(0x2000);
    uint64_t a = 0;
    syscall(SYS_arch_prctl, ARCH_GET_GS, &a);
    CHECK_EQ(a, 0x2000ull);
    sched_yield();
    CHECK_EQ(rdgs(), 0x2000ull);
    wrgs(0);
}

struct thr { uint64_t base; uint64_t fs_got, fs_asked, gs_got; pthread_barrier_t *bar; };

static void *thread_bases(void *p)
{
    struct thr *t = p;
    pthread_barrier_wait(t->bar);
    fs_over_yields(t->base, 400, &t->fs_got, &t->fs_asked);
    wrgs(t->base + 0x1000);
    for (int i = 0; i < 200; i++) sched_yield();
    t->gs_got = rdgs();
    wrgs(0);
    return NULL;
}

T(threads_keep_their_own)
{
    SKIP_WITHOUT();
    enum { N = 4 };
    pthread_barrier_t bar;
    pthread_barrier_init(&bar, NULL, N);
    struct thr t[N];
    pthread_t id[N];
    for (int i = 0; i < N; i++) {
        t[i] = (struct thr){ .base = 0x10000000ull * (i + 1), .bar = &bar };
        CHECK_EQ(pthread_create(&id[i], NULL, thread_bases, &t[i]), 0);
    }
    for (int i = 0; i < N; i++) pthread_join(id[i], NULL);
    for (int i = 0; i < N; i++) {
        CHECK_EQ(t[i].fs_got, t[i].base);
        CHECK_EQ(t[i].fs_asked, t[i].base);
        CHECK_EQ(t[i].gs_got, t[i].base + 0x1000);
    }
    CHECK_EQ(rdgs(), 0ull);
    pthread_barrier_destroy(&bar);
}

static volatile uint64_t seen_fs, seen_gs;
static volatile int alarms;

static void on_usr1(int s)
{
    uint64_t f, g;
    __asm__ volatile("rdfsbase %0\n\trdgsbase %1" : "=r"(f), "=r"(g));
    seen_fs = f;
    seen_gs = g;
    wrgs(0x7000);           /* kept after sigreturn, as on Linux */
}

static void on_alrm(int s) { alarms++; }

T(signals_see_and_keep_them)
{
    SKIP_WITHOUT();
    struct sigaction sa = { .sa_handler = on_usr1 };
    sigaction(SIGUSR1, &sa, NULL);

    /* FS and GS changed, then a signal to ourselves, all in asm. */
    uint64_t fs = 0x3000000, gs = 0x4000000, old, fs_after, gs_after;
    pid_t pid = getpid();
    __asm__ volatile(
        "rdfsbase %[old]\n\t"
        "wrfsbase %[fs]\n\t"
        "wrgsbase %[gs]\n\t"
        "mov $62, %%eax\n\t"                /* kill(pid, SIGUSR1) */
        "mov %[pid], %%edi\n\t"
        "mov $10, %%esi\n\t"
        "syscall\n\t"
        "rdfsbase %[fa]\n\t"
        "rdgsbase %[ga]\n\t"
        "wrfsbase %[old]\n\t"
        : [old] "=&r"(old), [fa] "=&r"(fs_after), [ga] "=&r"(gs_after)
        : [fs] "r"(fs), [gs] "r"(gs), [pid] "r"(pid)
        : "rax", "rcx", "rdx", "rdi", "rsi", "r11", "memory", "cc");
    CHECK_EQ(seen_fs, fs);
    CHECK_EQ(seen_gs, gs);
    CHECK_EQ(fs_after, fs);
    CHECK_EQ(gs_after, 0x7000ull);
    signal(SIGUSR1, SIG_DFL);

    /* Timer signals arriving anywhere in a spin with GS set. */
    struct sigaction sb = { .sa_handler = on_alrm };
    sigaction(SIGALRM, &sb, NULL);
    struct itimerval it = { { 0, 1000 }, { 0, 1000 } }, off = { 0 };
    alarms = 0;
    wrgs(0x6660000);
    setitimer(ITIMER_REAL, &it, NULL);
    uint64_t bad = 0;
    while (alarms < 20) if (rdgs() != 0x6660000) bad++;
    setitimer(ITIMER_REAL, &off, NULL);
    uint64_t g = rdgs();
    wrgs(0);
    signal(SIGALRM, SIG_DFL);
    CHECK_EQ(bad, 0ull);
    CHECK_EQ(g, 0x6660000ull);
}

T(fork_child_starts_with_them)
{
    SKIP_WITHOUT();
    /* FS: fork and the child's check in asm (the child exits from there). */
    uint64_t fs = 0x5550000, old;
    long pid;
    __asm__ volatile(
        "rdfsbase %[old]\n\t"
        "wrfsbase %[fs]\n\t"
        "mov $57, %%eax\n\t"                /* fork */
        "syscall\n\t"
        "test %%rax, %%rax\n\t"
        "jnz 1f\n\t"
        "rdfsbase %%rdx\n\t"                /* child: exit(fs base != fs) */
        "xor %%edi, %%edi\n\t"
        "cmp %[fs], %%rdx\n\t"
        "setne %%dil\n\t"
        "mov $231, %%eax\n\t"
        "syscall\n"
        "1:\n\t"
        "wrfsbase %[old]\n\t"
        : [old] "=&r"(old), "=a"(pid)
        : [fs] "r"(fs)
        : "rcx", "rdx", "rdi", "r11", "memory", "cc");
    CHECK(pid > 0);
    int st = -1;
    waitpid((pid_t)pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);

    wrgs(0x8880000);
    pid_t k = fork();
    if (k == 0) {
        uint64_t a = 0;
        syscall(SYS_arch_prctl, ARCH_GET_GS, &a);
        _exit(rdgs() == 0x8880000 && a == 0x8880000 ? 0 : 1);
    }
    wrgs(0);
    st = -1;
    waitpid(k, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

T(ptrace_reads_and_sets_them)
{
    SKIP_WITHOUT();
    pid_t k = fork();
    if (k == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        wrgs(0x9990000);
        raise(SIGSTOP);
        _exit(rdgs() == 0xaaa0000 ? 0 : 1);
    }
    int st;
    waitpid(k, &st, 0);
    CHECK(WIFSTOPPED(st));
    struct user_regs_struct r;
    CHECK_EQ(ptrace(PTRACE_GETREGS, k, 0, &r), 0);
    CHECK_EQ((uint64_t)r.gs_base, 0x9990000ull);
    r.gs_base = 0xaaa0000;
    CHECK_EQ(ptrace(PTRACE_SETREGS, k, 0, &r), 0);
    ptrace(PTRACE_CONT, k, 0, 0);
    waitpid(k, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

T_MAIN("fsgsbase", TCASE(hwcap2_says_what_the_cpu_has), TCASE(instructions_fault_when_off),
       TCASE(bases_survive_switches), TCASE(arch_prctl_and_wrgsbase_agree), TCASE(threads_keep_their_own),
       TCASE(signals_see_and_keep_them), TCASE(fork_child_starts_with_them), TCASE(ptrace_reads_and_sets_them))
