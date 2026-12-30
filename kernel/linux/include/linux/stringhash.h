/*
 * linux/stringhash.h: hashing names.  full_name_hash() is the simple
 * multiplicative one (Linux's exact word-at-a-time hash is not needed:
 * nobody compares these values across kernels).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_STRINGHASH_H
#define _LKPI_LINUX_STRINGHASH_H
#include <linux/types.h>
#include <linux/hash.h>
#define init_name_hash(salt) (unsigned long)(salt)
static inline unsigned long partial_name_hash(unsigned long c, unsigned long prevhash)
{ return (prevhash + (c << 4) + (c >> 4)) * 11; }
static inline unsigned int end_name_hash(unsigned long hash) { return hash_long(hash, 32); }
static inline unsigned int full_name_hash(const void *salt, const char *name, unsigned int len)
{
    unsigned long hash = init_name_hash(salt);
    while (len--) hash = partial_name_hash((unsigned char)*name++, hash);
    return end_name_hash(hash);
}
#endif
