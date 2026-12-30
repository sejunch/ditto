/* linux/random.h: random numbers from Ditto's ChaCha20 generator.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_RANDOM_H
#define _LKPI_LINUX_RANDOM_H
#include <linux/types.h>
#include <lkpi/os.h>
static inline void get_random_bytes(void *buf, size_t len) { lkpi_os_get_random_bytes(buf, len); }
#define __LKPI_RANDOM(name, type) \
static inline type name(void) { type v; lkpi_os_get_random_bytes(&v, sizeof v); return v; }
__LKPI_RANDOM(get_random_u8, u8)
__LKPI_RANDOM(get_random_u16, u16)
__LKPI_RANDOM(get_random_u32, u32)
__LKPI_RANDOM(get_random_u64, u64)
__LKPI_RANDOM(get_random_long, unsigned long)
static inline unsigned int get_random_int(void) { return get_random_u32(); }
/* Uniform in [0, ceil): rejection, so no value is favoured. */
static inline u32 get_random_u32_below(u32 ceil)
{
    if (ceil <= 1) return 0;
    u32 limit = (u32)(-ceil) % ceil;    /* 2^32 mod ceil */
    for (;;) {
        u32 v = get_random_u32();
        if (v >= limit) return v % ceil;
    }
}
static inline u32 get_random_u32_inclusive(u32 floor, u32 ceil) { return floor + get_random_u32_below(ceil - floor + 1); }
static inline u32 prandom_u32_max(u32 ceil) { return get_random_u32_below(ceil); }
static inline int wait_for_random_bytes(void) { return 0; }
static inline bool rng_is_initialized(void) { return true; }
#endif
