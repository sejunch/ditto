/* asm/barrier.h: x86-64 memory barriers.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_BARRIER_H
#define _LKPI_ASM_BARRIER_H
#include <linux/compiler.h>
#define mb()    __asm__ __volatile__("mfence" ::: "memory")
#define rmb()   __asm__ __volatile__("lfence" ::: "memory")
#define wmb()   __asm__ __volatile__("sfence" ::: "memory")
#define dma_rmb() barrier()
#define dma_wmb() barrier()
#define smp_mb()  __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define smp_rmb() barrier()
#define smp_wmb() barrier()
#define __smp_mb() smp_mb()
#define smp_store_mb(var, value) do { WRITE_ONCE(var, value); smp_mb(); } while (0)
#define smp_mb__before_atomic() barrier()
#define smp_mb__after_atomic()  barrier()
#define smp_mb__after_spinlock() smp_mb()
#define smp_store_release(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define smp_load_acquire(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define smp_read_barrier_depends() do { } while (0)
#define read_barrier_depends() do { } while (0)
#define smp_cond_load_relaxed(ptr, cond_expr) ({ typeof(ptr) __PTR = (ptr); typeof(*ptr) VAL; \
        for (;;) { VAL = READ_ONCE(*__PTR); if (cond_expr) break; __asm__ __volatile__("pause" ::: "memory"); } VAL; })
#define smp_cond_load_acquire(ptr, cond_expr) ({ typeof(*ptr) __v = smp_cond_load_relaxed(ptr, cond_expr); smp_mb(); __v; })
#define nospec_barrier() __asm__ __volatile__("lfence" ::: "memory")
#define array_index_nospec(index, size) (index)
#endif
