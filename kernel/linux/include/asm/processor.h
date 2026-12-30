/* asm/processor.h.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_PROCESSOR_H
#define _LKPI_ASM_PROCESSOR_H
static inline void cpu_relax(void) { __asm__ __volatile__("pause" ::: "memory"); }
#define cpu_relax_lowlatency() cpu_relax()
static inline void rep_nop(void) { cpu_relax(); }
#endif
