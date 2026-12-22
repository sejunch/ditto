/*
 * compat32: running 32-bit x86 code in a 64-bit process.
 *
 * Windows installers (NSIS, Inno Setup) and Steam are 32-bit programs;
 * running them on a 64-bit kernel means switching the CPU to 32-bit
 * compatibility mode and back, the way Windows' WoW64 and Linux's ia32
 * support do.  These tests hold the kernel to what that needs: a 32-bit
 * user code segment (the 64-bit one less 0x10, as on Linux), timer
 * interrupts and preemption while in 32-bit mode coming back to it
 * intact, and signals arriving in 32-bit code going to a 64-bit handler
 * and returning to the 32-bit code.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>

#define LOW ((uint8_t *)0x20000000)
#define CODE32   0x000
#define TRAMP64  0x200
#define SAVED    0x300      /* +0 the 64-bit rsp, +8 where to go back to */
#define RESULT   0x310      /* +0 the sum, +4 popped back from the stack */
#define STACK32  0x1000     /* top; the 32-bit stack grows down from here */

static uint8_t *low;

static void put32(uint8_t **p, uint32_t v) { memcpy(*p, &v, 4); *p += 4; }

/* 32-bit: sum n..1 in eax, push and pop it through the stack, store both,
 * then far-jump to the 64-bit trampoline. */
static void build(uint32_t n, uint16_t cs64)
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
    *p++ = 0xea; put32(&p, base + TRAMP64);             /* jmp far cs64:TRAMP64 */
    *p++ = (uint8_t)cs64; *p++ = (uint8_t)(cs64 >> 8);
    /* 64-bit: rsp and rip back from SAVED */
    p = low + TRAMP64;
    int32_t d = (int32_t)((low + SAVED) - (p + 7));
    *p++ = 0x48; *p++ = 0x8b; *p++ = 0x25; put32(&p, (uint32_t)d);        /* mov rsp, [rip+d] */
    d = (int32_t)((low + SAVED + 8) - (p + 6));
    *p++ = 0xff; *p++ = 0x25; put32(&p, (uint32_t)d);                     /* jmp [rip+d] */
}

static void run32(uint16_t cs32)
{
    /* where to go, in the page: +16 the 32-bit selector, +24 the entry, +32 the stack */
    uint64_t *sv = (uint64_t *)(low + SAVED);
    sv[2] = cs32;
    sv[3] = (uint64_t)(uintptr_t)(low + CODE32);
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
        "pushq 16(%%rdi)\n\t"
        "pushq 24(%%rdi)\n\t"
        "lretq\n"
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

T_MAIN("compat32", TCASE(switches_to_32_bit_and_back), TCASE(timer_interrupts_in_32_bit_mode),
       TCASE(signals_in_32_bit_mode))
