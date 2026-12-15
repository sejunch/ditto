/*
 * test_hangul.c: the 2-set (두벌식) Hangul input automaton.
 *
 * Each test types QWERTY keys ('<' is backspace, ' ' a key that is not a
 * jamo and so commits) and checks what was committed plus what is still
 * being typed, the latter in [brackets].
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/ktest.h>
#include <lib/hangul.h>
#include <lib/string.h>
#include <lib/utf8.h>

static char out[128];

static void emit(size_t *n, uint32_t cp)
{
    char b[4];
    int k = utf8_encode(cp, b);
    if (*n + (size_t)k < sizeof out) {
        memcpy(out + *n, b, (size_t)k);
        *n += (size_t)k;
    }
}

static const char *type(const char *keys)
{
    struct hangul_ime h;
    memset(&h, 0, sizeof h);
    size_t n = 0;
    for (const char *k = keys; *k; k++) {
        if (*k == '<') {
            if (!hangul_backspace(&h)) emit(&n, '<');   /* the program's backspace */
            continue;
        }
        uint32_t c[2];
        int nc;
        if (hangul_key(&h, *k, c, &nc)) {
            for (int i = 0; i < nc; i++) emit(&n, c[i]);
        } else {
            uint32_t f = hangul_flush(&h);
            if (f) emit(&n, f);
            emit(&n, (uint32_t)(unsigned char)*k);
        }
    }
    uint32_t p = hangul_preedit(&h);
    if (p) {
        emit(&n, '[');
        emit(&n, p);
        emit(&n, ']');
    }
    out[n] = 0;
    return out;
}

KTEST(hangul_simple_syllables)
{
    KEXPECT_STREQ(type("gksrmf"), "한[글]");
    KEXPECT_STREQ(type("dkssudgktpdy"), "안녕하세[요]");
    KEXPECT_STREQ(type("rk "), "가 ");
}

KTEST(hangul_final_consonant_moves_to_the_next_syllable)
{
    KEXPECT_STREQ(type("rkrk"), "가[가]");
    KEXPECT_STREQ(type("dkfk"), "아[라]");
    KEXPECT_STREQ(type("rkrrk"), "각[가]");
}

KTEST(hangul_compound_vowels_and_finals)
{
    KEXPECT_STREQ(type("ghk"), "[화]");
    KEXPECT_STREQ(type("dnjs"), "[원]");
    KEXPECT_STREQ(type("dml"), "[의]");
    KEXPECT_STREQ(type("ekfr"), "[닭]");
    KEXPECT_STREQ(type("djqt"), "[없]");
    /* A compound final splits when a vowel follows: 닭 + ㅏ = 달가. */
    KEXPECT_STREQ(type("ekfrk"), "달[가]");
    KEXPECT_STREQ(type("djqtdj"), "없[어]");
    KEXPECT_STREQ(type("djqtj"), "업[서]");
}

KTEST(hangul_shifted_keys_give_double_consonants)
{
    KEXPECT_STREQ(type("Rk"), "[까]");
    KEXPECT_STREQ(type("Tk"), "[싸]");
    KEXPECT_STREQ(type("dP"), "[예]");
    KEXPECT_STREQ(type("Gks"), "[한]");   /* Shift+G is plain ㅎ */
}

KTEST(hangul_lone_jamo)
{
    KEXPECT_STREQ(type("rr"), "ㄱ[ㄱ]");
    KEXPECT_STREQ(type("k"), "[ㅏ]");
    KEXPECT_STREQ(type("kr"), "ㅏ[ㄱ]");
    KEXPECT_STREQ(type("zz "), "ㅋㅋ ");
}

KTEST(hangul_backspace_takes_back_one_key)
{
    KEXPECT_STREQ(type("gks<"), "[하]");
    KEXPECT_STREQ(type("gks<<"), "[ㅎ]");
    KEXPECT_STREQ(type("gks<<<"), "");
    KEXPECT_STREQ(type("gks<<<<"), "<");
    KEXPECT_STREQ(type("ghk<"), "[호]");
    KEXPECT_STREQ(type("ekfr<"), "[달]");
    /* After a consonant moved over, backspace takes the vowel, then it. */
    KEXPECT_STREQ(type("rkrk<"), "가[ㄱ]");
    KEXPECT_STREQ(type("rkrk<<"), "가");
    KEXPECT_STREQ(type("rkrk<<<"), "가<");
}

KTEST(hangul_other_keys_commit)
{
    KEXPECT_STREQ(type("gks1"), "한1");
    KEXPECT_STREQ(type("dk."), "아.");
}
