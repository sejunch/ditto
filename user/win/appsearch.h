/*
 * appsearch.h: does a search typed into the app launcher match an app?
 *
 * A query matches a name when it is a piece of the name, ignoring case,
 * and a Hangul consonant in the query stands for any syllable that starts
 * with it: "ㄱㄹ" and "그ㄹ" both find 그림판, as Korean phones do.  The
 * syllable still being typed (the input method's preedit) is matched the
 * same way, so the list narrows with every key.  Spaces in the query are
 * ignored, and so are spaces in the name.
 *
 * Header-only, so the launcher (user/win/server.c) and its test
 * (user/tests/appsearch.c) share it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_APPSEARCH_H
#define DITTO_WIN_APPSEARCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define APPSEARCH_MAX 64        /* characters of a name or query looked at */

static inline int appsearch_decode(const char *s, uint32_t *out, int max)
{
    int n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && n < max) {
        uint32_t c = *p;
        int len = 1;
        if (c >= 0xF0 && p[1] && p[2] && p[3]) c = (c & 7) << 18 | (p[1] & 63u) << 12 | (p[2] & 63u) << 6 | (p[3] & 63u), len = 4;
        else if (c >= 0xE0 && p[1] && p[2]) c = (c & 15) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u), len = 3;
        else if (c >= 0xC0 && p[1]) c = (c & 31) << 6 | (p[1] & 63u), len = 2;
        p += len;
        if (c == ' ') continue;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        out[n++] = c;
    }
    return n;
}

/* The compatibility jamo (ㄱ U+3131 ...) of each of the 19 initial
 * consonants of a syllable, in the order Unicode numbers them. */
static const uint16_t appsearch_initials[19] = {
    0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141, 0x3142, 0x3143, 0x3145,
    0x3146, 0x3147, 0x3148, 0x3149, 0x314A, 0x314B, 0x314C, 0x314D, 0x314E,
};

static inline bool appsearch_char(uint32_t q, uint32_t c)
{
    if (q == c) return true;
    if (c >= 0xAC00 && c <= 0xD7A3) {
        uint32_t s = c - 0xAC00;
        if (q == appsearch_initials[s / (21 * 28)]) return true;          /* ㄱ for 그 */
        /* A syllable being typed, without its last consonant yet: 그 for 글. */
        if (q >= 0xAC00 && q <= 0xD7A3 && (q - 0xAC00) % 28 == 0 &&
            (q - 0xAC00) / 28 == s / 28) return true;
    }
    return false;
}

/* Does `query` (UTF-8, may be empty) match `name`? */
static inline bool appsearch_match(const char *query, const char *name)
{
    uint32_t q[APPSEARCH_MAX], n[APPSEARCH_MAX];
    int nq = appsearch_decode(query, q, APPSEARCH_MAX);
    int nn = appsearch_decode(name, n, APPSEARCH_MAX);
    if (nq == 0) return true;
    for (int start = 0; start + nq <= nn; start++) {
        int i = 0;
        while (i < nq && appsearch_char(q[i], n[start + i])) i++;
        if (i == nq) return true;
        /* The last character may be one still being typed whose
         * consonant will move on to the next syllable: 금 on the way
         * to 그림 still finds 그림판. */
        if (i == nq - 1 && start + i + 1 < nn) {
            uint32_t c = q[i];
            if (c >= 0xAC00 && c <= 0xD7A3 && (c - 0xAC00) % 28 && appsearch_char(c - (c - 0xAC00) % 28, n[start + i]))
                return true;
        }
    }
    return false;
}

#endif
