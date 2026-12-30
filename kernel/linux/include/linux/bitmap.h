/*
 * linux/bitmap.h: whole-bitmap operations.  Bits past nbits in the last
 * word are don't-care: the results ignore them, as Linux's do.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_BITMAP_H
#define _LKPI_LINUX_BITMAP_H
#include <linux/types.h>
#include <linux/bitops.h>
#include <linux/string.h>

#define BITMAP_FIRST_WORD_MASK(start) (~0UL << ((start) & (BITS_PER_LONG - 1)))
#define BITMAP_LAST_WORD_MASK(nbits)  (~0UL >> (-(nbits) & (BITS_PER_LONG - 1)))

void lkpi_bitmap_set(unsigned long *map, unsigned int start, unsigned int len);
void lkpi_bitmap_clear(unsigned long *map, unsigned int start, unsigned int len);
unsigned int lkpi_bitmap_weight(const unsigned long *src, unsigned int nbits);
bool lkpi_bitmap_equal(const unsigned long *a, const unsigned long *b, unsigned int nbits);
bool lkpi_bitmap_intersects(const unsigned long *a, const unsigned long *b, unsigned int nbits);
bool lkpi_bitmap_subset(const unsigned long *a, const unsigned long *b, unsigned int nbits);
bool lkpi_bitmap_and(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits);
bool lkpi_bitmap_andnot(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits);
void lkpi_bitmap_or(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits);
void lkpi_bitmap_xor(unsigned long *dst, const unsigned long *a, const unsigned long *b, unsigned int nbits);
void lkpi_bitmap_complement(unsigned long *dst, const unsigned long *src, unsigned int nbits);
unsigned long lkpi_bitmap_find_next_zero_area(unsigned long *map, unsigned long size, unsigned long start,
                                              unsigned int nr, unsigned long align_mask);
void lkpi_bitmap_shift_right(unsigned long *dst, const unsigned long *src, unsigned int shift, unsigned int nbits);
void lkpi_bitmap_shift_left(unsigned long *dst, const unsigned long *src, unsigned int shift, unsigned int nbits);
unsigned long *lkpi_bitmap_alloc(unsigned int nbits, gfp_t flags, bool zero);
void lkpi_bitmap_free(const unsigned long *bitmap);

static inline void bitmap_zero(unsigned long *dst, unsigned int nbits) { memset(dst, 0, BITS_TO_LONGS(nbits) * sizeof(long)); }
static inline void bitmap_fill(unsigned long *dst, unsigned int nbits)
{
    memset(dst, 0xff, BITS_TO_LONGS(nbits) * sizeof(long));
    if (nbits % BITS_PER_LONG) dst[nbits / BITS_PER_LONG] &= BITMAP_LAST_WORD_MASK(nbits);
}
static inline void bitmap_copy(unsigned long *dst, const unsigned long *src, unsigned int nbits)
{ memcpy(dst, src, BITS_TO_LONGS(nbits) * sizeof(long)); }
static inline void bitmap_set(unsigned long *map, unsigned int start, unsigned int len) { lkpi_bitmap_set(map, start, len); }
static inline void bitmap_clear(unsigned long *map, unsigned int start, unsigned int len) { lkpi_bitmap_clear(map, start, len); }
static inline unsigned int bitmap_weight(const unsigned long *src, unsigned int nbits) { return lkpi_bitmap_weight(src, nbits); }
static inline bool bitmap_equal(const unsigned long *a, const unsigned long *b, unsigned int nbits) { return lkpi_bitmap_equal(a, b, nbits); }
static inline bool bitmap_intersects(const unsigned long *a, const unsigned long *b, unsigned int nbits) { return lkpi_bitmap_intersects(a, b, nbits); }
static inline bool bitmap_subset(const unsigned long *a, const unsigned long *b, unsigned int nbits) { return lkpi_bitmap_subset(a, b, nbits); }
static inline bool bitmap_and(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int nbits) { return lkpi_bitmap_and(d, a, b, nbits); }
static inline bool bitmap_andnot(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int nbits) { return lkpi_bitmap_andnot(d, a, b, nbits); }
static inline void bitmap_or(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int nbits) { lkpi_bitmap_or(d, a, b, nbits); }
static inline void bitmap_xor(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int nbits) { lkpi_bitmap_xor(d, a, b, nbits); }
static inline void bitmap_complement(unsigned long *d, const unsigned long *s, unsigned int nbits) { lkpi_bitmap_complement(d, s, nbits); }
static inline bool bitmap_empty(const unsigned long *src, unsigned int nbits) { return find_first_bit(src, nbits) >= nbits; }
static inline bool bitmap_full(const unsigned long *src, unsigned int nbits) { return find_first_zero_bit(src, nbits) >= nbits; }
static inline void bitmap_shift_right(unsigned long *d, const unsigned long *s, unsigned int n, unsigned int nbits) { lkpi_bitmap_shift_right(d, s, n, nbits); }
static inline void bitmap_shift_left(unsigned long *d, const unsigned long *s, unsigned int n, unsigned int nbits) { lkpi_bitmap_shift_left(d, s, n, nbits); }
static inline unsigned long bitmap_find_next_zero_area(unsigned long *map, unsigned long size, unsigned long start,
                                                       unsigned int nr, unsigned long align_mask)
{ return lkpi_bitmap_find_next_zero_area(map, size, start, nr, align_mask); }
static inline unsigned long *bitmap_alloc(unsigned int nbits, gfp_t flags) { return lkpi_bitmap_alloc(nbits, flags, false); }
static inline unsigned long *bitmap_zalloc(unsigned int nbits, gfp_t flags) { return lkpi_bitmap_alloc(nbits, flags, true); }
static inline void bitmap_free(const unsigned long *b) { lkpi_bitmap_free(b); }
static inline void bitmap_from_u64(unsigned long *dst, u64 mask) { dst[0] = mask; }
#endif
