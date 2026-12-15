/*
 * utf8.h: decoding UTF-8 and measuring how many terminal columns a
 * character takes.
 *
 * Ditto is Korean first, so column widths matter everywhere text is
 * edited on a terminal: a Hangul syllable takes two columns, a conjoining
 * vowel or final consonant takes none, and erasing one in the line editor
 * has to back up two columns, not one.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIB_UTF8_H
#define LIB_UTF8_H

#include <kernel/types.h>

/* Columns `cp` takes on a terminal: 0 (combining, conjoining jamo,
 * zero-width), 1 or 2 (East Asian wide and fullwidth, most emoji).
 * Control characters return -1. */
int wcwidth_cp(uint32_t cp);

/* True for UTF-8 continuation bytes (10xxxxxx). */
static inline bool utf8_is_cont(uint8_t c) { return (c & 0xC0) == 0x80; }

/* Length of the sequence a lead byte starts: 1..4, or 1 for a stray
 * continuation byte or an invalid lead (treated as one Latin-1 byte). */
static inline int utf8_seq_len(uint8_t c)
{
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return 2;
    if (c >= 0xE0 && c <= 0xEF) return 3;
    if (c >= 0xF0 && c <= 0xF4) return 4;
    return 1;
}

/* Decode one character from s[0..n); returns bytes used (>= 1).  Invalid
 * or truncated input decodes as U+FFFD one byte at a time. */
int utf8_decode(const uint8_t *s, size_t n, uint32_t *cp);

/* Encode `cp` into out[0..4); returns bytes written (1..4).  Surrogates
 * and values past U+10FFFF encode as U+FFFD. */
int utf8_encode(uint32_t cp, char out[4]);

#endif
