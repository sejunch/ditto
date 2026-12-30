/*
 * linux/compiler.h: attributes, annotations and the memory-access macros.
 *
 * Sparse annotations (__iomem, __user, __rcu, ...) are no-ops; clang
 * builds the Linux world as GNU C.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_COMPILER_H
#define _LKPI_LINUX_COMPILER_H

#include <stddef.h>

#define likely(x)       __builtin_expect(!!(x), 1)
#define unlikely(x)     __builtin_expect(!!(x), 0)
#define likely_notrace(x)   likely(x)
#define unlikely_notrace(x) unlikely(x)

#define __iomem
#define __user
#define __kernel
#define __force
#define __rcu
#define __percpu
#define __private
#define __bitwise
#define __safe
#define __nocast
#define __acquires(x)
#define __releases(x)
#define __acquire(x)    (void)0
#define __release(x)    (void)0
#define __must_hold(x)
#define __cond_lock(x, c) (c)
#define __chk_user_ptr(x) (void)0
#define __chk_io_ptr(x)   (void)0

#define __always_inline inline __attribute__((always_inline))
#define noinline        __attribute__((noinline))
#define __noinline      noinline
#define __maybe_unused  __attribute__((unused))
#define __always_unused __attribute__((unused))
#define __used          __attribute__((used))
#define __weak          __attribute__((weak))
#define __packed        __attribute__((packed))
#ifndef __aligned
#define __aligned(n)    __attribute__((aligned(n)))
#endif
#define __section(s)    __attribute__((section(s)))
#define __printf(a, b)  __attribute__((format(printf, a, b)))
#define __scanf(a, b)   __attribute__((format(scanf, a, b)))
#define __must_check    __attribute__((warn_unused_result))
#define __cold          __attribute__((cold))
#define __hot           __attribute__((hot))
#define __pure          __attribute__((pure))
#define __attribute_const__ __attribute__((const))
#define __noreturn      __attribute__((noreturn))
#define __malloc        __attribute__((malloc))
#define __alias(s)      __attribute__((alias(#s)))
#define __visible       __attribute__((externally_visible))
#define __nonstring
#define __counted_by(m)
#define __randomize_layout
#define __no_randomize_layout
#define __cacheline_aligned          __aligned(64)
#define __cacheline_aligned_in_smp   __aligned(64)
#define ____cacheline_aligned        __aligned(64)
#define ____cacheline_aligned_in_smp __aligned(64)
#define __read_mostly
#define __ro_after_init
#define notrace
#define noinstr
#define __flatten
#define __no_sanitize_address
#define __no_kcsan
#define __init
#define __exit
#define __initdata
#define __exitdata
#define __initconst
#define __refdata
#define __ref
#define __devinit
#define __devexit
#define __devinitdata
#define __exit_p(x)     (x)
#define __deprecated
#define asmlinkage
#define fallthrough     __attribute__((__fallthrough__))
#define __inline__      inline

#define barrier()       __asm__ __volatile__("" ::: "memory")
#define barrier_data(p) __asm__ __volatile__("" : : "r"(p) : "memory")
#define unreachable()   __builtin_unreachable()

#define __stringify_1(x...) #x
#define __stringify(x...)   __stringify_1(x)
#define ___PASTE(a, b)  a##b
#define __PASTE(a, b)   ___PASTE(a, b)
#define __UNIQUE_ID(prefix) __PASTE(__PASTE(__UNIQUE_ID_, prefix), __COUNTER__)

#define __same_type(a, b) __builtin_types_compatible_p(typeof(a), typeof(b))
#define __must_be_array(a) (0 * sizeof(struct { int:(-!!__same_type((a), &(a)[0])); }))
#define __is_constexpr(x) __builtin_constant_p(x)

/*
 * READ_ONCE/WRITE_ONCE: one access the compiler may not tear, merge or
 * move across other volatile accesses.  Only sizes the CPU loads in one
 * instruction are used for them.
 */
#define __unqual_scalar_typeof(x) typeof(_Generic((x),                      \
        char: (char)0, signed char: (signed char)0, unsigned char: (unsigned char)0, \
        short: (short)0, unsigned short: (unsigned short)0,                 \
        int: (int)0, unsigned int: (unsigned int)0,                         \
        long: (long)0, unsigned long: (unsigned long)0,                     \
        long long: (long long)0, unsigned long long: (unsigned long long)0, \
        _Bool: (_Bool)0, default: (x)))
#define READ_ONCE(x)        (*(const volatile __unqual_scalar_typeof(x) *)&(x))
#define WRITE_ONCE(x, val)  do { *(volatile typeof(x) *)&(x) = (val); } while (0)
#define ACCESS_ONCE(x)      (*(volatile typeof(x) *)&(x))
#define data_race(expr)     (expr)

#ifndef offsetof
#define offsetof(t, m) __builtin_offsetof(t, m)
#endif
#define offsetofend(t, m) (offsetof(t, m) + sizeof(((t *)0)->m))
#define sizeof_field(t, m) sizeof(((t *)0)->m)
#define typeof_member(t, m) typeof(((t *)0)->m)

#define container_of(ptr, type, member) ({                              \
        void *__mptr = (void *)(ptr);                                   \
        ((type *)((char *)__mptr - offsetof(type, member))); })
#define container_of_const(ptr, type, member) container_of(ptr, type, member)

#define typecheck(type, x) ({ type __dummy; typeof(x) __dummy2; (void)(&__dummy == &__dummy2); 1; })

#endif
