/* asm/processor.h: cpu_relax and CPUID.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_PROCESSOR_H
#define _LKPI_ASM_PROCESSOR_H
static inline void cpu_relax(void) { __asm__ __volatile__("pause" ::: "memory"); }
#define cpu_relax_lowlatency() cpu_relax()
static inline void rep_nop(void) { cpu_relax(); }
/* CPUID with leaf *eax and subleaf *ecx, as Linux's native_cpuid. */
static inline void native_cpuid(unsigned int *eax, unsigned int *ebx, unsigned int *ecx, unsigned int *edx)
{
    __asm__ __volatile__("cpuid" : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx) : "0"(*eax), "2"(*ecx) : "memory");
}
static inline void cpuid(unsigned int op, unsigned int *eax, unsigned int *ebx, unsigned int *ecx, unsigned int *edx)
{ *eax = op; *ecx = 0; native_cpuid(eax, ebx, ecx, edx); }
static inline void cpuid_count(unsigned int op, unsigned int count, unsigned int *eax, unsigned int *ebx,
                               unsigned int *ecx, unsigned int *edx)
{ *eax = op; *ecx = count; native_cpuid(eax, ebx, ecx, edx); }
static inline unsigned int cpuid_eax(unsigned int op) { unsigned int a, b, c, d; cpuid(op, &a, &b, &c, &d); return a; }
static inline unsigned int cpuid_ebx(unsigned int op) { unsigned int a, b, c, d; cpuid(op, &a, &b, &c, &d); return b; }
static inline unsigned int cpuid_ecx(unsigned int op) { unsigned int a, b, c, d; cpuid(op, &a, &b, &c, &d); return c; }
static inline unsigned int cpuid_edx(unsigned int op) { unsigned int a, b, c, d; cpuid(op, &a, &b, &c, &d); return d; }
#endif
