/*
 * avx: the vector registers of user code (x87, SSE and, where the CPU has
 * AVX, the upper halves of YMM) kept by the kernel's XSAVE state.
 *
 * Where the CPU has AVX the kernel turns it on in XCR0, so the upper
 * halves of ymm0-15 are a task's own: they must survive task switches and
 * signals (a handler may use them freely), and a handler sees the
 * interrupted values in its frame.  On every CPU, a handler that changes
 * an SSE register or the x87 control word in its frame (as winrun's
 * exception handling does when it copies a CONTEXT back) must find the
 * change in place after sigreturn, also when those parts were in their
 * initial state when the signal came: with XSAVE the frame marks x87 and
 * SSE in use, as Linux does, or XRSTOR would drop the change.  The CPUs
 * without AVX skip the YMM cases; make test CPU=max runs them.  (QEMU's
 * XSAVE always reports x87 and SSE in use, so only a real CPU can show
 * the last case failing.)
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    *a = leaf, *c = 0;
    __asm__ volatile("cpuid" : "+a"(*a), "=b"(*b), "+c"(*c), "=d"(*d));
}

static bool cpu_xsave(void)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    return (c & (1u << 26)) && (c & (1u << 27));    /* XSAVE, and the kernel set OSXSAVE */
}

static uint64_t xcr0(void)
{
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (uint64_t)hi << 32 | lo;
}

static bool cpu_avx(void)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    return c & (1u << 28);
}

static bool have_ymm(void) { return cpu_avx() && cpu_xsave() && (xcr0() & 6) == 6; }

#define SKIP_WITHOUT() do { \
    if (!have_ymm()) { printf("      이 CPU는 AVX가 없어 건너뜁니다\n"); return; } \
} while (0)

/* 16 registers of 32 bytes, each byte different */
static uint8_t pattern[16 * 32] __attribute__((aligned(32)));
static uint8_t back[16 * 32] __attribute__((aligned(32)));

static void fill(void)
{
    for (int i = 0; i < 16 * 32; i++) pattern[i] = (uint8_t)(i * 7 + 3);
    memset(back, 0, sizeof back);
}

#define LOAD_ALL(p) \
    "vmovdqu 0(" p "), %%ymm0\n\tvmovdqu 32(" p "), %%ymm1\n\tvmovdqu 64(" p "), %%ymm2\n\t" \
    "vmovdqu 96(" p "), %%ymm3\n\tvmovdqu 128(" p "), %%ymm4\n\tvmovdqu 160(" p "), %%ymm5\n\t" \
    "vmovdqu 192(" p "), %%ymm6\n\tvmovdqu 224(" p "), %%ymm7\n\tvmovdqu 256(" p "), %%ymm8\n\t" \
    "vmovdqu 288(" p "), %%ymm9\n\tvmovdqu 320(" p "), %%ymm10\n\tvmovdqu 352(" p "), %%ymm11\n\t" \
    "vmovdqu 384(" p "), %%ymm12\n\tvmovdqu 416(" p "), %%ymm13\n\tvmovdqu 448(" p "), %%ymm14\n\t" \
    "vmovdqu 480(" p "), %%ymm15\n\t"
#define STORE_ALL(p) \
    "vmovdqu %%ymm0, 0(" p ")\n\tvmovdqu %%ymm1, 32(" p ")\n\tvmovdqu %%ymm2, 64(" p ")\n\t" \
    "vmovdqu %%ymm3, 96(" p ")\n\tvmovdqu %%ymm4, 128(" p ")\n\tvmovdqu %%ymm5, 160(" p ")\n\t" \
    "vmovdqu %%ymm6, 192(" p ")\n\tvmovdqu %%ymm7, 224(" p ")\n\tvmovdqu %%ymm8, 256(" p ")\n\t" \
    "vmovdqu %%ymm9, 288(" p ")\n\tvmovdqu %%ymm10, 320(" p ")\n\tvmovdqu %%ymm11, 352(" p ")\n\t" \
    "vmovdqu %%ymm12, 384(" p ")\n\tvmovdqu %%ymm13, 416(" p ")\n\tvmovdqu %%ymm14, 448(" p ")\n\t" \
    "vmovdqu %%ymm15, 480(" p ")\n\tvzeroupper\n\t"
#define YMM_CLOBBERS "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", \
    "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"

/* The first register (0-15) and byte whose value came back different, or -1. */
static int first_wrong(void)
{
    for (int i = 0; i < 16 * 32; i++)
        if (back[i] != pattern[i]) {
            printf("      ymm%d 바이트 %d: %02x, %02x이어야 함\n", i / 32, i % 32, back[i], pattern[i]);
            return i;
        }
    return -1;
}

T(xcr0_keeps_ymm_where_the_cpu_has_avx)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(c & (1u << 26))) {                    /* no XSAVE: then no AVX either */
        CHECK(!cpu_avx());
        return;
    }
    CHECK(c & (1u << 27));                      /* the kernel turned XSAVE on */
    CHECK_EQ(xcr0() & 3, 3);
    CHECK_EQ((xcr0() & 4) != 0, cpu_avx());
}

T(ymm_survives_switches)
{
    SKIP_WITHOUT();
    fill();
    pid_t kids[2];
    for (int i = 0; i < 2; i++) {
        kids[i] = fork();
        if (kids[i] == 0) {
            /* spinning with other values in every register */
            __asm__ volatile("vpcmpeqd %%ymm0, %%ymm0, %%ymm0" ::: "xmm0");
            for (;;) __asm__ volatile("vpaddd %%ymm0, %%ymm0, %%ymm1\n\tvmovdqa %%ymm1, %%ymm4\n\t"
                                      "vmovdqa %%ymm1, %%ymm15" ::: "xmm1", "xmm4", "xmm15");
        }
    }
    long n = 200;
    __asm__ volatile(LOAD_ALL("%[p]")
                     "1:\n\t"
                     "mov $24, %%eax\n\t"           /* sched_yield */
                     "syscall\n\t"
                     "dec %[n]\n\t"
                     "jnz 1b\n\t"
                     STORE_ALL("%[b]")
                     : [n] "+r"(n)
                     : [p] "r"(pattern), [b] "r"(back)
                     : "rax", "rcx", "r11", "memory", "cc", YMM_CLOBBERS);
    for (int i = 0; i < 2; i++) {
        kill(kids[i], SIGKILL);
        waitpid(kids[i], NULL, 0);
    }
    CHECK_EQ(first_wrong(), -1);
}

static volatile int saw_ymm3_high;          /* the handler found ymm3's upper half in its frame */

static void clobber(int s, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    const uint8_t *fx = (const uint8_t *)uc->uc_mcontext.fpregs;
    /* the AVX part of the standard XSAVE layout: YMM_Hi128 at 576 */
    if (fx && (*(const uint64_t *)(fx + 512) & 4))
        saw_ymm3_high = !memcmp(fx + 576 + 3 * 16, pattern + 3 * 32 + 16, 16);
    __asm__ volatile("vpcmpeqd %%ymm0, %%ymm0, %%ymm0\n\t"
                     "vmovdqa %%ymm0, %%ymm3\n\tvmovdqa %%ymm0, %%ymm4\n\tvmovdqa %%ymm0, %%ymm8\n\t"
                     "vmovdqa %%ymm0, %%ymm15\n\tvzeroupper" ::: "xmm0", "xmm3", "xmm4", "xmm8", "xmm15");
}

T(ymm_survives_signals)
{
    SKIP_WITHOUT();
    fill();
    saw_ymm3_high = 0;
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = clobber;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, &old);
    long pid = getpid();
    __asm__ volatile(LOAD_ALL("%[p]")
                     "mov $62, %%eax\n\t"           /* kill(pid, SIGUSR1) */
                     "mov %[pid], %%rdi\n\t"
                     "mov $10, %%esi\n\t"
                     "syscall\n\t"
                     STORE_ALL("%[b]")
                     :
                     : [p] "r"(pattern), [b] "r"(back), [pid] "r"(pid)
                     : "rax", "rcx", "rdi", "rsi", "r11", "memory", "cc", YMM_CLOBBERS);
    sigaction(SIGUSR1, &old, NULL);
    CHECK_EQ(first_wrong(), -1);
    CHECK(saw_ymm3_high);
}

/* The handler's changes: xmm0 in the frame's legacy area, and the x87
   control word (24-bit precision, as Direct3D 9 sets it). */
static const uint8_t new_xmm0[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

static void change(int s, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    uint8_t *fx = (uint8_t *)uc->uc_mcontext.fpregs;
    if (!fx) return;
    memcpy(fx + 160, new_xmm0, 16);
    *(uint16_t *)fx = 0x007f;
}

static uint8_t xarea[4096] __attribute__((aligned(64)));

T(handler_changes_survive_sigreturn)
{
    /* x87 and SSE put in their initial state first (XRSTOR with their
       bits clear where there is XSAVE), so the signal's XSAVE says so */
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = change;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR2, &sa, &old);
    memset(xarea, 0, sizeof xarea);
    *(uint16_t *)xarea = 0x037f;
    *(uint32_t *)(xarea + 24) = 0x1f80;
    uint8_t got[16];
    uint16_t cw = 0;
    long pid = getpid();
    bool xs = cpu_xsave();
    __asm__ volatile("test %[xs], %[xs]\n\t"
                     "jz 1f\n\t"
                     "mov $3, %%eax\n\t"
                     "xor %%edx, %%edx\n\t"
                     "xrstor64 (%[x])\n\t"          /* XSTATE_BV 0: x87 and SSE initial */
                     "jmp 2f\n"
                     "1:\n\t"
                     "fninit\n\t"
                     "pxor %%xmm0, %%xmm0\n"
                     "2:\n\t"
                     "mov $62, %%eax\n\t"           /* kill(pid, SIGUSR2) */
                     "mov %[pid], %%rdi\n\t"
                     "mov $12, %%esi\n\t"
                     "syscall\n\t"
                     "movdqu %%xmm0, %[got]\n\t"
                     "fnstcw %[cw]\n\t"
                     "fninit\n\t"
                     : [got] "=m"(got), [cw] "=m"(cw)
                     : [x] "r"(xarea), [pid] "r"(pid), [xs] "r"((long)xs)
                     : "rax", "rcx", "rdx", "rdi", "rsi", "r11", "memory", "cc", "xmm0");
    sigaction(SIGUSR2, &old, NULL);
    CHECK(!memcmp(got, new_xmm0, 16));
    CHECK_EQ(cw, 0x007f);
}

T_MAIN("avx", TCASE(xcr0_keeps_ymm_where_the_cpu_has_avx), TCASE(ymm_survives_switches),
       TCASE(ymm_survives_signals), TCASE(handler_changes_survive_sigreturn))
