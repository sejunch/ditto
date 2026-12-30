/* linux/cache.h.  SPDX-License-Identifier: MIT */
#include <linux/compiler.h>
#define L1_CACHE_BYTES 64
#define SMP_CACHE_BYTES 64
#define L1_CACHE_ALIGN(x) ALIGN(x, L1_CACHE_BYTES)
