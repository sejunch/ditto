/* intrin.h: the few MSVC intrinsics that programs here use, as clang
 * builtins (clang's own intrin.h declares _setjmp unlike msvcrt).
 * SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_INTRIN_H
#define DITTO_SDK_INTRIN_H
#define _byteswap_ushort(x) __builtin_bswap16(x)
#define _byteswap_ulong(x) __builtin_bswap32(x)
#define _byteswap_uint64(x) __builtin_bswap64(x)
#define _ReadWriteBarrier() __asm__ __volatile__("" ::: "memory")
#define __debugbreak() __builtin_debugtrap()
static __inline void __cpuid(int r[4], int leaf)
{
    __asm__ __volatile__("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}
static __inline unsigned long long __rdtsc(void) { return __builtin_readcyclecounter(); }
#endif
