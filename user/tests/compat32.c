/*
 * compat32: running 32-bit x86 code in a 64-bit process.
 *
 * Windows installers (NSIS, Inno Setup) and Steam are 32-bit programs;
 * running them on a 64-bit kernel means switching the CPU to 32-bit
 * compatibility mode and back, the way Windows' WoW64 and Linux's ia32
 * support do.  These tests hold the kernel to what that needs: a 32-bit
 * user code segment (the 64-bit one less 0x10, as on Linux), timer
 * interrupts and preemption while in 32-bit mode coming back to it
 * intact, also when the task moves between CPUs (the data selectors
 * 32-bit code needs go with the task), signals arriving in 32-bit code
 * going to a 64-bit handler and returning to the 32-bit code, and FS
 * reaching a 32-bit thread block (where the CPU lets user code set the
 * FS base itself, the kernel keeps it across switches).
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <signal.h>
#include <sys/auxv.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>

#define LOW ((uint8_t *)0x20000000)
#define CODE32   0x000
#define TRAMP64  0x200
#define SAVED    0x300      /* +0 the 64-bit rsp, +8 where to go back to */
#define RESULT   0x310      /* +0 the sum, +4 popped back from the stack, +8 read through FS */
#define BLOCK    0x800      /* what FS points at in the FS test */
#define STACK32  0x1000     /* top; the 32-bit stack grows down from here */

static uint8_t *low;

static void put32(uint8_t **p, uint32_t v) { memcpy(*p, &v, 4); *p += 4; }

/* 32-bit: sum n..1 in eax, push and pop it through the stack, store both,
 * then far-jump to the 64-bit trampoline. */
static void build_fs(uint32_t n, uint16_t cs64, int fs)
{
    uint8_t *p = low + CODE32;
    uint32_t base = (uint32_t)(uintptr_t)low;
    *p++ = 0x31; *p++ = 0xc0;                           /* xor eax, eax */
    *p++ = 0xb9; put32(&p, n);                          /* mov ecx, n */
    *p++ = 0x01; *p++ = 0xc8;                           /* add eax, ecx */
    *p++ = 0x49;                                        /* dec ecx (a REX prefix in 64-bit mode) */
    *p++ = 0x75; *p++ = 0xfb;                           /* jnz add */
    *p++ = 0xa3; put32(&p, base + RESULT);              /* mov [RESULT], eax */
    *p++ = 0x50;                                        /* push eax */
    *p++ = 0x5a;                                        /* pop edx */
    *p++ = 0x89; *p++ = 0x15; put32(&p, base + RESULT + 4);   /* mov [RESULT+4], edx */
    if (fs) {
        *p++ = 0x64; *p++ = 0xa1; put32(&p, 0);                 /* mov eax, fs:[0] */
        *p++ = 0xa3; put32(&p, base + RESULT + 8);              /* mov [RESULT+8], eax */
    }
    *p++ = 0xea; put32(&p, base + TRAMP64);             /* jmp far cs64:TRAMP64 */
    *p++ = (uint8_t)cs64; *p++ = (uint8_t)(cs64 >> 8);
    /* 64-bit: rsp and rip back from SAVED */
    p = low + TRAMP64;
    int32_t d = (int32_t)((low + SAVED) - (p + 7));
    *p++ = 0x48; *p++ = 0x8b; *p++ = 0x25; put32(&p, (uint32_t)d);        /* mov rsp, [rip+d] */
    d = (int32_t)((low + SAVED + 8) - (p + 6));
    *p++ = 0xff; *p++ = 0x25; put32(&p, (uint32_t)d);                     /* jmp [rip+d] */
}

static void build(uint32_t n, uint16_t cs64) { build_fs(n, cs64, 0); }

static void run32(uint16_t cs32)
{
    /* where to go, in the page: +16 the entry and 32-bit selector, +32 the stack */
    uint64_t *sv = (uint64_t *)(low + SAVED);
    sv[2] = (uint64_t)cs32 << 32 | (uint32_t)(uintptr_t)(low + CODE32);   /* far pointer: offset, selector */
    sv[4] = (uint64_t)(uintptr_t)(low + STACK32);
    void *p = sv;
    __asm__ volatile(
        "mov %%rsp, (%%rdi)\n\t"
        /* 32-bit code reaches memory through ds and es, which 64-bit code
         * leaves null: give them the user data selector (ss's) */
        "mov %%ss, %%eax\n\t"
        "mov %%eax, %%ds\n\t"
        "mov %%eax, %%es\n\t"
        "lea 1f(%%rip), %%rax\n\t"
        "mov %%rax, 8(%%rdi)\n\t"
        "mov 32(%%rdi), %%rsp\n\t"
        /* a far jump rather than a far return: QEMU with SMAP reads the
         * far return's stack as the kernel would, and faults */
        ".byte 0xff, 0x6f, 0x10\n"         /* jmp far [rdi+16] */
        "1:\n\t"
        : "+D"(p)
        :
        : "rax", "rbx", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
          "memory", "cc");
}

static uint16_t cs64(void)
{
    uint16_t cs;
    __asm__("mov %%cs, %0" : "=r"(cs));
    return cs;
}

static int setup(void)
{
    if (low) return 0;
    void *m = mmap(LOW, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (m != LOW) return -1;
    low = m;
    return 0;
}

static uint32_t expected(uint32_t n)
{
    uint32_t s = 0;
    for (uint32_t i = n; i; i--) s += i;
    return s;
}

T(switches_to_32_bit_and_back)
{
    CHECK_EQ(setup(), 0);
    uint16_t cs = cs64();
    printf("      64비트 코드 선택자 %#x, 32비트 %#x\n", cs, cs - 0x10);
    build(1000, cs);
    run32((uint16_t)(cs - 0x10));
    uint32_t *r = (uint32_t *)(low + RESULT);
    CHECK_EQ(r[0], expected(1000));
    CHECK_EQ(r[1], expected(1000));
    CHECK_EQ(cs64(), cs);
}

T(timer_interrupts_in_32_bit_mode)
{
    CHECK_EQ(setup(), 0);
    uint16_t cs = cs64();
    uint32_t n = 60000000;           /* long enough for many timer ticks and preemptions */
    build(n, cs);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    run32((uint16_t)(cs - 0x10));
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6;
    printf("      32비트 고리 %u번: %.0f ms\n", n, ms);
    CHECK_EQ(((uint32_t *)(low + RESULT))[0], expected(n));
}

static volatile int alarms;
static volatile uint16_t handler_cs;
static void on_alarm(int sig)
{
    (void)sig;
    alarms++;
    handler_cs = cs64();
}

T(signals_in_32_bit_mode)
{
    CHECK_EQ(setup(), 0);
    uint16_t cs = cs64();
    static uint8_t alt[65536];
    stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt };
    CHECK_EQ(sigaltstack(&ss, NULL), 0);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sa.sa_flags = SA_ONSTACK | SA_RESTART;
    CHECK_EQ(sigaction(SIGALRM, &sa, NULL), 0);
    struct itimerval it = { { 0, 2000 }, { 0, 2000 } };
    CHECK_EQ(setitimer(ITIMER_REAL, &it, NULL), 0);
    uint32_t n = 60000000;
    build(n, cs);
    run32((uint16_t)(cs - 0x10));
    struct itimerval off = { { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_REAL, &off, NULL);
    signal(SIGALRM, SIG_DFL);
    printf("      32비트 코드 도중 받은 신호 %d번\n", alarms);
    CHECK(alarms > 0);
    CHECK_EQ(handler_cs, cs);                           /* the handler ran as 64-bit code */
    CHECK_EQ(((uint32_t *)(low + RESULT))[0], expected(n));   /* and the 32-bit loop went on intact */
    CHECK_EQ(((uint32_t *)(low + RESULT))[1], expected(n));
}

/* Busy processes on every CPU, so the 32-bit loop is preempted often and
 * moves between CPUs: DS and ES must come back valid each time (a null
 * one faults in 32-bit mode). */
T(preempted_and_moved_in_32_bit_mode)
{
    CHECK_EQ(setup(), 0);
    uint16_t cs = cs64();
    pid_t kids[4];
    for (int i = 0; i < 4; i++) {
        kids[i] = fork();
        if (kids[i] == 0) for (;;) __asm__ volatile("" ::: "memory");
    }
    uint32_t n = 60000000;
    build(n, cs);
    run32((uint16_t)(cs - 0x10));
    for (int i = 0; i < 4; i++) {
        kill(kids[i], SIGKILL);
        waitpid(kids[i], NULL, 0);
    }
    CHECK_EQ(((uint32_t *)(low + RESULT))[0], expected(n));
    CHECK_EQ(((uint32_t *)(low + RESULT))[1], expected(n));
}

/* FS: the user data selector, its base set with wrfsbase to a block the
 * 32-bit code reads (fs:[0], as Windows code reads its thread block);
 * then FS back to this program's own base.  And a GS base set with
 * wrgsbase survives sleeps on a busy machine. */
T(fs_reaches_32_bit_code)
{
    if (!(getauxval(AT_HWCAP2) & 2)) {
        printf("      이 CPU는 FSGSBASE가 없어 건너뜁니다\n");
        return;
    }
    CHECK_EQ(setup(), 0);
    uint16_t cs = cs64();
    ((uint32_t *)(low + BLOCK))[0] = 0xc0ffee;
    build_fs(1000, cs, 1);
    uint64_t *sv = (uint64_t *)(low + SAVED);
    sv[2] = (uint64_t)(uint16_t)(cs - 0x10) << 32 | (uint32_t)(uintptr_t)(low + CODE32);
    sv[4] = (uint64_t)(uintptr_t)(low + STACK32);
    sv[6] = (uint64_t)(uintptr_t)(low + BLOCK);
    void *p = sv;
    __asm__ volatile(
        "mov %%rsp, (%%rdi)\n\t"
        "rdfsbase %%rax\n\t"
        "mov %%rax, 40(%%rdi)\n\t"
        "mov %%ss, %%eax\n\t"
        "mov %%eax, %%ds\n\t"
        "mov %%eax, %%es\n\t"
        "mov %%eax, %%fs\n\t"
        "mov 48(%%rdi), %%rax\n\t"
        "wrfsbase %%rax\n\t"
        "lea 1f(%%rip), %%rax\n\t"
        "mov %%rax, 8(%%rdi)\n\t"
        "mov 32(%%rdi), %%rsp\n\t"
        ".byte 0xff, 0x6f, 0x10\n"         /* jmp far [rdi+16] */
        "1:\n\t"
        "mov %[sv], %%edi\n\t"
        "xor %%eax, %%eax\n\t"
        "mov %%eax, %%fs\n\t"
        "mov 40(%%rdi), %%rax\n\t"
        "wrfsbase %%rax\n\t"
        : "+D"(p)
        : [sv] "i"((uint32_t)(uintptr_t)(LOW + SAVED))
        : "rax", "rbx", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
          "memory", "cc");
    CHECK_EQ(((uint32_t *)(low + RESULT))[2], 0xc0ffeeu);

    pid_t kids[4];
    for (int i = 0; i < 4; i++) {
        kids[i] = fork();
        if (kids[i] == 0) for (;;) __asm__ volatile("" ::: "memory");
    }
    uint64_t want = 0x12345000, got = 0;
    __asm__ volatile("wrgsbase %0" :: "r"(want));
    for (int i = 0; i < 50; i++) {
        struct timespec ts = { 0, 200000 };
        nanosleep(&ts, NULL);
    }
    __asm__ volatile("rdgsbase %0" : "=r"(got));
    __asm__ volatile("wrgsbase %0" :: "r"(0ul));
    for (int i = 0; i < 4; i++) {
        kill(kids[i], SIGKILL);
        waitpid(kids[i], NULL, 0);
    }
    CHECK_EQ(got, want);
}

T_MAIN("compat32", TCASE(switches_to_32_bit_and_back), TCASE(timer_interrupts_in_32_bit_mode),
       TCASE(signals_in_32_bit_mode), TCASE(preempted_and_moved_in_32_bit_mode), TCASE(fs_reaches_32_bit_code))
