/* fpu.h: x87/SSE/AVX state of user tasks.  SPDX-License-Identifier: MIT */
#ifndef ARCH_FPU_H
#define ARCH_FPU_H

#include <kernel/types.h>

void fpu_init_cpu(void);        /* enable XSAVE where present; per CPU */
size_t fpu_state_size(void);    /* bytes, multiple of 64 */
void fpu_state_init(void *area);/* a clean state (like after FNINIT) */
void fpu_save(void *area);
void fpu_restore(const void *area);
uint64_t fpu_xcr0(void);

#endif
