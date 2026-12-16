/*
 * x25519.c: Diffie-Hellman on Curve25519 (RFC 7748), with field elements
 * as five 51-bit limbs and the Montgomery ladder, in constant time.
 *
 * SPDX-License-Identifier: MIT
 */
#include "crypto.h"
#include <string.h>

typedef unsigned __int128 u128;
typedef uint64_t fe[5];
#define M51 0x7ffffffffffffULL

static uint64_t ld64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

static void fe_load(fe h, const uint8_t s[32])
{
    h[0] = ld64(s) & M51;
    h[1] = (ld64(s + 6) >> 3) & M51;
    h[2] = (ld64(s + 12) >> 6) & M51;
    h[3] = (ld64(s + 19) >> 1) & M51;
    h[4] = (ld64(s + 24) >> 12) & M51;      /* the top bit is ignored */
}

static void fe_carry(fe h)
{
    for (int k = 0; k < 2; k++) {
        uint64_t c;
        c = h[0] >> 51; h[0] &= M51; h[1] += c;
        c = h[1] >> 51; h[1] &= M51; h[2] += c;
        c = h[2] >> 51; h[2] &= M51; h[3] += c;
        c = h[3] >> 51; h[3] &= M51; h[4] += c;
        c = h[4] >> 51; h[4] &= M51; h[0] += c * 19;
    }
}

static void fe_store(uint8_t s[32], const fe in)
{
    fe h;
    memcpy(h, in, sizeof h);
    fe_carry(h);
    /* subtract p if h >= p: add 19 and see whether bit 255 carries */
    uint64_t q = (h[0] + 19) >> 51;
    q = (h[1] + q) >> 51;
    q = (h[2] + q) >> 51;
    q = (h[3] + q) >> 51;
    q = (h[4] + q) >> 51;
    h[0] += 19 * q;
    uint64_t c;
    c = h[0] >> 51; h[0] &= M51; h[1] += c;
    c = h[1] >> 51; h[1] &= M51; h[2] += c;
    c = h[2] >> 51; h[2] &= M51; h[3] += c;
    c = h[3] >> 51; h[3] &= M51; h[4] += c;
    h[4] &= M51;
    uint64_t w[4] = { h[0] | h[1] << 51, h[1] >> 13 | h[2] << 38, h[2] >> 26 | h[3] << 25, h[3] >> 39 | h[4] << 12 };
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++) s[8 * i + j] = (uint8_t)(w[i] >> (8 * j));
}

static void fe_add(fe h, const fe f, const fe g) { for (int i = 0; i < 5; i++) h[i] = f[i] + g[i]; }

/* f - g, with 2p added so nothing goes negative (inputs carried) */
static void fe_sub(fe h, const fe f, const fe g)
{
    h[0] = f[0] + 0xfffffffffffdaULL - g[0];
    for (int i = 1; i < 5; i++) h[i] = f[i] + 0xffffffffffffeULL - g[i];
    fe_carry(h);
}

static void fe_mul(fe h, const fe f, const fe g)
{
    uint64_t g1 = g[1] * 19, g2 = g[2] * 19, g3 = g[3] * 19, g4 = g[4] * 19;
    u128 t0 = (u128)f[0] * g[0] + (u128)f[1] * g4 + (u128)f[2] * g3 + (u128)f[3] * g2 + (u128)f[4] * g1;
    u128 t1 = (u128)f[0] * g[1] + (u128)f[1] * g[0] + (u128)f[2] * g4 + (u128)f[3] * g3 + (u128)f[4] * g2;
    u128 t2 = (u128)f[0] * g[2] + (u128)f[1] * g[1] + (u128)f[2] * g[0] + (u128)f[3] * g4 + (u128)f[4] * g3;
    u128 t3 = (u128)f[0] * g[3] + (u128)f[1] * g[2] + (u128)f[2] * g[1] + (u128)f[3] * g[0] + (u128)f[4] * g4;
    u128 t4 = (u128)f[0] * g[4] + (u128)f[1] * g[3] + (u128)f[2] * g[2] + (u128)f[3] * g[1] + (u128)f[4] * g[0];
    t1 += (uint64_t)(t0 >> 51); h[0] = (uint64_t)t0 & M51;
    t2 += (uint64_t)(t1 >> 51); h[1] = (uint64_t)t1 & M51;
    t3 += (uint64_t)(t2 >> 51); h[2] = (uint64_t)t2 & M51;
    t4 += (uint64_t)(t3 >> 51); h[3] = (uint64_t)t3 & M51;
    uint64_t c = (uint64_t)(t4 >> 51); h[4] = (uint64_t)t4 & M51;
    h[0] += c * 19;
    c = h[0] >> 51; h[0] &= M51; h[1] += c;
}

static void fe_sq(fe h, const fe f) { fe_mul(h, f, f); }

static void fe_mul121665(fe h, const fe f)
{
    u128 c = 0;
    for (int i = 0; i < 5; i++) {
        c += (u128)f[i] * 121665;
        h[i] = (uint64_t)c & M51;
        c >>= 51;
    }
    h[0] += (uint64_t)c * 19;
    fe_carry(h);
}

/* z^(p-2) */
static void fe_invert(fe out, const fe z)
{
    fe z2, z9, z11, z2_5_0, z2_10_0, z2_20_0, z2_50_0, z2_100_0, t;
    fe_sq(z2, z);
    fe_sq(t, z2); fe_sq(t, t);
    fe_mul(z9, t, z);
    fe_mul(z11, z9, z2);
    fe_sq(t, z11);
    fe_mul(z2_5_0, t, z9);
    fe_sq(t, z2_5_0); for (int i = 1; i < 5; i++) fe_sq(t, t);
    fe_mul(z2_10_0, t, z2_5_0);
    fe_sq(t, z2_10_0); for (int i = 1; i < 10; i++) fe_sq(t, t);
    fe_mul(z2_20_0, t, z2_10_0);
    fe_sq(t, z2_20_0); for (int i = 1; i < 20; i++) fe_sq(t, t);
    fe_mul(t, t, z2_20_0);
    fe_sq(t, t); for (int i = 1; i < 10; i++) fe_sq(t, t);
    fe_mul(z2_50_0, t, z2_10_0);
    fe_sq(t, z2_50_0); for (int i = 1; i < 50; i++) fe_sq(t, t);
    fe_mul(z2_100_0, t, z2_50_0);
    fe_sq(t, z2_100_0); for (int i = 1; i < 100; i++) fe_sq(t, t);
    fe_mul(t, t, z2_100_0);
    fe_sq(t, t); for (int i = 1; i < 50; i++) fe_sq(t, t);
    fe_mul(t, t, z2_50_0);
    fe_sq(t, t); for (int i = 1; i < 5; i++) fe_sq(t, t);
    fe_mul(out, t, z11);
}

static void fe_cswap(fe a, fe b, uint64_t swap)
{
    uint64_t m = 0 - swap;
    for (int i = 0; i < 5; i++) {
        uint64_t x = m & (a[i] ^ b[i]);
        a[i] ^= x;
        b[i] ^= x;
    }
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t e[32];
    memcpy(e, scalar, 32);
    e[0] &= 248;
    e[31] &= 127;
    e[31] |= 64;
    fe x1, x2 = { 1 }, z2 = { 0 }, x3, z3 = { 1 }, a, aa, b, bb, ee, c, d, da, cb;
    fe_load(x1, point);
    memcpy(x3, x1, sizeof x3);
    uint64_t swap = 0;
    for (int t = 254; t >= 0; t--) {
        uint64_t bit = (e[t >> 3] >> (t & 7)) & 1;
        swap ^= bit;
        fe_cswap(x2, x3, swap);
        fe_cswap(z2, z3, swap);
        swap = bit;
        fe_add(a, x2, z2); fe_carry(a);
        fe_sq(aa, a);
        fe_sub(b, x2, z2);
        fe_sq(bb, b);
        fe_sub(ee, aa, bb);
        fe_add(c, x3, z3); fe_carry(c);
        fe_sub(d, x3, z3);
        fe_mul(da, d, a);
        fe_mul(cb, c, b);
        fe_add(x3, da, cb); fe_carry(x3);
        fe_sq(x3, x3);
        fe_sub(z3, da, cb);
        fe_sq(z3, z3);
        fe_mul(z3, z3, x1);
        fe_mul(x2, aa, bb);
        fe_mul121665(z2, ee);
        fe_add(z2, z2, aa); fe_carry(z2);
        fe_mul(z2, z2, ee);
    }
    fe_cswap(x2, x3, swap);
    fe_cswap(z2, z3, swap);
    fe_invert(z2, z2);
    fe_mul(x2, x2, z2);
    fe_store(out, x2);
    secure_zero(e, sizeof e);
}

void x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t nine[32] = { 9 };
    x25519(out, scalar, nine);
}
