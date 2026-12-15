/*
 * hangul.h: typing Hangul on a QWERTY keyboard, the standard 2-set
 * (두벌식, KS X 5002) layout.
 *
 * Keys give jamo; the jamo being typed build one syllable (the preedit,
 * shown at the cursor but not yet sent anywhere).  When the next jamo
 * cannot join it, the syllable is committed and a new one starts.  A
 * final consonant followed by a vowel moves over to start the next
 * syllable (각 + ㅏ = 가가), compound vowels and final consonants are
 * built from two keys (ㅗ + ㅏ = ㅘ, ㄹ + ㄱ = ㄺ), and backspace takes
 * back the last key, not the whole syllable.
 *
 * Jamo are kept as Hangul Compatibility Jamo (U+3131..U+3163); a lone
 * consonant or vowel is committed as one of those.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIB_HANGUL_H
#define LIB_HANGUL_H

#if !__STDC_HOSTED__
#include <kernel/types.h>
#else
#include <stdbool.h>
#include <stdint.h>
#endif

#define HANGUL_HISTORY 8

struct hangul_state {
    uint32_t cho, jung, jong;   /* compatibility jamo, 0 if none */
};

struct hangul_ime {
    struct hangul_state s;
    struct hangul_state hist[HANGUL_HISTORY];   /* before each key, for backspace */
    int nhist;
};

/* The jamo a key gives, or 0 if it is not a jamo key. */
uint32_t hangul_jamo_for_key(char key);

/* Type a key.  Returns false (and changes nothing) for a key that is not
 * a jamo key: the caller commits with hangul_flush and handles the key
 * itself.  Code points that are now final go to commit[] (at most 2),
 * their number to *ncommit. */
bool hangul_key(struct hangul_ime *h, char key, uint32_t commit[2], int *ncommit);

/* Backspace: take back the last jamo.  False if nothing is being typed
 * (the backspace is then the program's). */
bool hangul_backspace(struct hangul_ime *h);

/* What is being typed: a syllable or a lone jamo, 0 if nothing. */
uint32_t hangul_preedit(const struct hangul_ime *h);

/* Finish what is being typed: returns it (0 if nothing) and starts over. */
uint32_t hangul_flush(struct hangul_ime *h);

#endif
