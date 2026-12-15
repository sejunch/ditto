/*
 * fpu.c: saving and restoring user floating-point/vector state.
 *
 * The kernel itself never touches SSE (it is built with -mno-sse), so
 * the state only has to change hands when switching tasks.  It is saved
 * eagerly on every switch: simpler than lazy switching, and immune to
 * the speculative leaks lazy switching had.
 *
 * XSAVE is used when the CPU has it, enabling x87+SSE+AVX so programs
 * built for newer CPUs run; otherwise FXSAVE (x87+SSE, 512 bytes).
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/fpu.h>
#include <arch/cpu.h>
#include <kernel/printk.h>
#include <lib/string.h>

#define XCR0_X87 1ULL
#define XCR0_SSE 2ULL
#define XCR0_AVX 4ULL

static bool use_xsave;
static uint64_t xcr0;
static size_t state_size = 512;
static uint8_t clean[4096] __aligned(64);

static inline void xsetbv(uint32_t reg, uint64_t v)
{
    __asm__ volatile("xsetbv" :: "c"(reg), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

void fpu_init_cpu(void)
{
    static bool first = true;
    if (cpu_features.xsave) {
        write_cr4(read_cr4() | CR4_OSXSAVE);
        uint32_t a, b, c, d;
        cpuid(0xD, 0, &a, &b, &c, &d);
        uint64_t supported = ((uint64_t)d << 32) | a;
        uint64_t want = XCR0_X87 | XCR0_SSE | (cpu_features.avx ? XCR0_AVX : 0);
        xcr0 = want & supported;
        xsetbv(0, xcr0);
        cpuid(0xD, 0, &a, &b, &c, &d);  /* b = size for the enabled set */
        state_size = ALIGN_UP((size_t)b, 64);
        use_xsave = state_size <= sizeof clean;
    }
    if (first) {
        first = false;
        __asm__ volatile("fninit");
        uint32_t mxcsr = 0x1F80;
        __asm__ volatile("ldmxcsr %0" :: "m"(mxcsr));
        memset(clean, 0, sizeof clean);
        fpu_save(clean);
        printk("fpu: %s, %zu-byte state%s\n", use_xsave ? "XSAVE" : "FXSAVE",
               use_xsave ? state_size : (size_t)512,
               (xcr0 & XCR0_AVX) ? ", AVX enabled" : "");
        if (!use_xsave) state_size = 512;
    }
}

size_t fpu_state_size(void) { return state_size; }
uint64_t fpu_xcr0(void) { return xcr0; }

void fpu_state_init(void *area) { memcpy(area, clean, state_size); }

void fpu_save(void *area)
{
    if (use_xsave)
        __asm__ volatile("xsave64 (%0)" :: "r"(area), "a"((uint32_t)xcr0),
                         "d"((uint32_t)(xcr0 >> 32)) : "memory");
    else
        __asm__ volatile("fxsave64 (%0)" :: "r"(area) : "memory");
}

void fpu_restore(const void *area)
{
    if (use_xsave)
        __asm__ volatile("xrstor64 (%0)" :: "r"(area), "a"((uint32_t)xcr0),
                         "d"((uint32_t)(xcr0 >> 32)) : "memory");
    else
        __asm__ volatile("fxrstor64 (%0)" :: "r"(area) : "memory");
}
