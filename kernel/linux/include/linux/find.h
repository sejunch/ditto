/*
 * linux/find.h: searching bitmaps.  Each returns the bit number, or size
 * when there is none.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_FIND_H
#define _LKPI_LINUX_FIND_H
#include <linux/types.h>

unsigned long lkpi_find_next_bit(const unsigned long *addr, unsigned long size, unsigned long offset, bool invert);
unsigned long lkpi_find_last_bit(const unsigned long *addr, unsigned long size);
unsigned long lkpi_find_next_and_bit(const unsigned long *a, const unsigned long *b, unsigned long size, unsigned long offset);

static inline unsigned long find_next_bit(const unsigned long *addr, unsigned long size, unsigned long offset)
{ return lkpi_find_next_bit(addr, size, offset, false); }
static inline unsigned long find_next_zero_bit(const unsigned long *addr, unsigned long size, unsigned long offset)
{ return lkpi_find_next_bit(addr, size, offset, true); }
static inline unsigned long find_first_bit(const unsigned long *addr, unsigned long size)
{ return lkpi_find_next_bit(addr, size, 0, false); }
static inline unsigned long find_first_zero_bit(const unsigned long *addr, unsigned long size)
{ return lkpi_find_next_bit(addr, size, 0, true); }
static inline unsigned long find_last_bit(const unsigned long *addr, unsigned long size)
{ return lkpi_find_last_bit(addr, size); }
static inline unsigned long find_next_and_bit(const unsigned long *a, const unsigned long *b, unsigned long size, unsigned long offset)
{ return lkpi_find_next_and_bit(a, b, size, offset); }
static inline unsigned long find_first_and_bit(const unsigned long *a, const unsigned long *b, unsigned long size)
{ return lkpi_find_next_and_bit(a, b, size, 0); }

#define for_each_set_bit(bit, addr, size) \
        for ((bit) = find_first_bit((addr), (size)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))
#define for_each_set_bit_from(bit, addr, size) \
        for ((bit) = find_next_bit((addr), (size), (bit)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))
#define for_each_clear_bit(bit, addr, size) \
        for ((bit) = find_first_zero_bit((addr), (size)); (bit) < (size); (bit) = find_next_zero_bit((addr), (size), (bit) + 1))
#define for_each_clear_bit_from(bit, addr, size) \
        for ((bit) = find_next_zero_bit((addr), (size), (bit)); (bit) < (size); (bit) = find_next_zero_bit((addr), (size), (bit) + 1))
#endif
