/*
 * hangul.c: the 2-set (두벌식) Hangul input automaton.  See lib/hangul.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lib/hangul.h>

/* Compatibility jamo. */
enum {
    G = 0x3131, GG, GS, N, NJ, NH, D, DD, L, LG, LM, LB, LS, LT, LP, LH,
    M, B, BB, BS, S, SS, NG, J, JJ, CH, K, T, P, H,
    A = 0x314F, AE, YA, YAE, EO, E, YEO, YE, O, WA, WAE, OE, YO, U, WEO, WE, WI, YU, EU, YI, I,
};

/* QWERTY key -> jamo: lower case, then the shifted letters that differ. */
static const uint16_t keymap[26] = {
    ['a' - 'a'] = M,  ['b' - 'a'] = YU, ['c' - 'a'] = CH, ['d' - 'a'] = NG, ['e' - 'a'] = D,
    ['f' - 'a'] = L,  ['g' - 'a'] = H,  ['h' - 'a'] = O,  ['i' - 'a'] = YA, ['j' - 'a'] = EO,
    ['k' - 'a'] = A,  ['l' - 'a'] = I,  ['m' - 'a'] = EU, ['n' - 'a'] = U,  ['o' - 'a'] = AE,
    ['p' - 'a'] = E,  ['q' - 'a'] = B,  ['r' - 'a'] = G,  ['s' - 'a'] = N,  ['t' - 'a'] = S,
    ['u' - 'a'] = YEO, ['v' - 'a'] = P, ['w' - 'a'] = J,  ['x' - 'a'] = T,  ['y' - 'a'] = YO,
    ['z' - 'a'] = K,
};

uint32_t hangul_jamo_for_key(char key)
{
    switch (key) {
    case 'Q': return BB;
    case 'W': return JJ;
    case 'E': return DD;
    case 'R': return GG;
    case 'T': return SS;
    case 'O': return YAE;
    case 'P': return YE;
    }
    if (key >= 'A' && key <= 'Z') key = (char)(key - 'A' + 'a');
    if (key >= 'a' && key <= 'z') return keymap[key - 'a'];
    return 0;
}

static bool is_vowel(uint32_t j) { return j >= A && j <= I; }

/* Initial consonant index (0..18) of a compatibility jamo, or -1. */
static int cho_index(uint32_t j)
{
    static const uint16_t cho[19] = { G, GG, N, D, DD, L, M, B, BB, S, SS, NG, J, JJ, CH, K, T, P, H };
    for (int i = 0; i < 19; i++)
        if (cho[i] == j) return i;
    return -1;
}

/* Final consonant index (1..27) of a compatibility jamo, or 0. */
static int jong_index(uint32_t j)
{
    static const uint16_t jong[28] = { 0, G, GG, GS, N, NJ, NH, D, L, LG, LM, LB, LS, LT, LP, LH,
                                       M, B, BS, S, SS, NG, J, CH, K, T, P, H };
    for (int i = 1; i < 28; i++)
        if (jong[i] == j) return i;
    return 0;
}

struct pair { uint16_t a, b, ab; };

static const struct pair vowel_pairs[] = {
    { O, A, WA }, { O, AE, WAE }, { O, I, OE }, { U, EO, WEO }, { U, E, WE }, { U, I, WI }, { EU, I, YI },
};

static const struct pair jong_pairs[] = {
    { G, S, GS }, { N, J, NJ }, { N, H, NH }, { L, G, LG }, { L, M, LM }, { L, B, LB },
    { L, S, LS }, { L, T, LT }, { L, P, LP }, { L, H, LH }, { B, S, BS },
};

static uint32_t join(const struct pair *p, int n, uint32_t a, uint32_t b)
{
    for (int i = 0; i < n; i++)
        if (p[i].a == a && p[i].b == b) return p[i].ab;
    return 0;
}

/* A compound final split in two; for a simple one, *first = 0. */
static void split_jong(uint32_t j, uint32_t *first, uint32_t *last)
{
    for (unsigned i = 0; i < sizeof jong_pairs / sizeof jong_pairs[0]; i++)
        if (jong_pairs[i].ab == j) { *first = jong_pairs[i].a; *last = jong_pairs[i].b; return; }
    *first = 0;
    *last = j;
}

static uint32_t compose(const struct hangul_state *s)
{
    if (s->cho && s->jung) {
        int c = cho_index(s->cho), v = (int)(s->jung - A), f = jong_index(s->jong);
        return 0xAC00 + (uint32_t)((c * 21 + v) * 28 + f);
    }
    if (s->cho) return s->cho;
    if (s->jung) return s->jung;
    return 0;
}

uint32_t hangul_preedit(const struct hangul_ime *h)
{
    return compose(&h->s);
}

uint32_t hangul_flush(struct hangul_ime *h)
{
    uint32_t c = compose(&h->s);
    h->s = (struct hangul_state){ 0, 0, 0 };
    h->nhist = 0;
    return c;
}

static void push(struct hangul_ime *h)
{
    if (h->nhist == HANGUL_HISTORY) {
        for (int i = 1; i < HANGUL_HISTORY; i++) h->hist[i - 1] = h->hist[i];
        h->nhist--;
    }
    h->hist[h->nhist++] = h->s;
}

/* Commit what is there and start a new syllable as `next`.  Its history
 * is rebuilt key by key, so backspace takes it apart in the same order
 * it was typed: 가 (a moved ㄱ, then ㅏ) goes back to ㄱ, then to nothing. */
static void restart(struct hangul_ime *h, struct hangul_state next, uint32_t commit[2], int *nc)
{
    uint32_t c = hangul_flush(h);
    if (c) commit[(*nc)++] = c;
    push(h);                                    /* empty */
    if (next.cho && next.jung) {
        h->s = (struct hangul_state){ next.cho, 0, 0 };
        push(h);
    }
    h->s = next;
}

bool hangul_key(struct hangul_ime *h, char key, uint32_t commit[2], int *ncommit)
{
    uint32_t j = hangul_jamo_for_key(key);
    *ncommit = 0;
    if (!j) return false;
    struct hangul_state *s = &h->s;

    if (is_vowel(j)) {
        if (s->jong) {
            /* The final consonant (or the last half of a compound one)
             * moves on: 닭 + ㅏ = 달가. */
            uint32_t first, last;
            split_jong(s->jong, &first, &last);
            if (cho_index(last) < 0) goto fresh;
            s->jong = first;
            restart(h, (struct hangul_state){ last, j, 0 }, commit, ncommit);
            return true;
        }
        if (s->jung) {
            uint32_t v = join(vowel_pairs, 7, s->jung, j);
            if (v) { push(h); s->jung = v; return true; }
            goto fresh;
        }
        push(h);
        s->jung = j;            /* after a consonant, or alone */
        return true;
    }

    /* A consonant. */
    if (s->cho && s->jung && !s->jong) {
        if (jong_index(j)) { push(h); s->jong = j; return true; }
    } else if (s->cho && s->jung && s->jong) {
        uint32_t f = join(jong_pairs, 11, s->jong, j);
        if (f) { push(h); s->jong = f; return true; }
    } else if (!s->cho && !s->jung) {
        push(h);
        s->cho = j;
        return true;
    }
    /* Cannot join: commit and start over with this one. */
fresh:
    restart(h, is_vowel(j) ? (struct hangul_state){ 0, j, 0 } : (struct hangul_state){ j, 0, 0 },
            commit, ncommit);
    return true;
}

bool hangul_backspace(struct hangul_ime *h)
{
    if (!h->s.cho && !h->s.jung) return false;
    if (h->nhist == 0) {
        h->s = (struct hangul_state){ 0, 0, 0 };
        return true;
    }
    h->s = h->hist[--h->nhist];
    return true;
}
