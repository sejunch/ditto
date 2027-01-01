/*
 * ed25519.c: Ed25519 signatures (RFC 8032), for signed Ditto updates
 * (user/sbin/ditto.c checks them, tools/mkbundle.c makes them).
 *
 * The field arithmetic is the compact kind TweetNaCl made well known:
 * sixteen 16-bit limbs in int64_t, every operation the same for every
 * input (no branch or index on a secret).  The curve's constants d, 2d,
 * sqrt(-1) and the base point are worked out at first use from their
 * definitions rather than written in as tables, so there is nothing to
 * mistype; tools/tlstest.c (crypto) checks the result against RFC 8032's
 * test vectors.  Verifying also refuses an S that is not below the group
 * order (RFC 8032 5.1.7), so a signature cannot be changed into another
 * that passes.
 *
 * SPDX-License-Identifier: MIT
 */
#include "crypto.h"

#include <string.h>

typedef int64_t gf[16];

static gf gf_d, gf_d2, gf_i, base_x, base_y;
static bool ready;

static void car(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        int64_t c = o[i] >> 16;
        if (i < 15) o[i + 1] += c - 1;
        else o[0] += 38 * (c - 1);
        o[i] -= c << 16;
    }
}

static void sel(gf p, gf q, int b)
{
    int64_t c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t o[32], const gf n)
{
    gf m, t;
    memcpy(t, n, sizeof t);
    car(t);
    car(t);
    car(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static bool neq(const gf a, const gf b)
{
    uint8_t c[32], d[32];
    pack25519(c, a);
    pack25519(d, b);
    return !ct_equal(c, d, 32);
}

static int par(const gf a)
{
    uint8_t d[32];
    pack25519(d, a);
    return d[0] & 1;
}

static void unpack25519(gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}

static void fsub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}

static void fmul(gf o, const gf a, const gf b)
{
    int64_t t[31] = { 0 };
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    car(o);
    car(o);
}

static void fsq(gf o, const gf a) { fmul(o, a, a); }

static void finv(gf o, const gf in)
{
    gf c;
    memcpy(c, in, sizeof c);
    for (int a = 253; a >= 0; a--) {
        fsq(c, c);
        if (a != 2 && a != 4) fmul(c, c, in);
    }
    memcpy(o, c, sizeof c);
}

/* in^(2^252 - 3) */
static void fpow2523(gf o, const gf in)
{
    gf c;
    memcpy(c, in, sizeof c);
    for (int a = 250; a >= 0; a--) {
        fsq(c, c);
        if (a != 1) fmul(c, c, in);
    }
    memcpy(o, c, sizeof c);
}

/* points in extended coordinates (X, Y, Z, T), x = X/Z, y = Y/Z, xy = T/Z */
static void padd(gf p[4], gf q[4])
{
    gf a, b, c, d, t, e, f, g, h;
    fsub(a, p[1], p[0]);
    fsub(t, q[1], q[0]);
    fmul(a, a, t);
    fadd(b, p[0], p[1]);
    fadd(t, q[0], q[1]);
    fmul(b, b, t);
    fmul(c, p[3], q[3]);
    fmul(c, c, gf_d2);
    fmul(d, p[2], q[2]);
    fadd(d, d, d);
    fsub(e, b, a);
    fsub(f, d, c);
    fadd(g, d, c);
    fadd(h, b, a);
    fmul(p[0], e, f);
    fmul(p[1], h, g);
    fmul(p[2], g, f);
    fmul(p[3], e, h);
}

static void pswap(gf p[4], gf q[4], int b)
{
    for (int i = 0; i < 4; i++) sel(p[i], q[i], b);
}

static void ppack(uint8_t r[32], gf p[4])
{
    gf tx, ty, zi;
    finv(zi, p[2]);
    fmul(tx, p[0], zi);
    fmul(ty, p[1], zi);
    pack25519(r, ty);
    r[31] ^= (uint8_t)(par(tx) << 7);
}

static void scalarmult(gf p[4], gf q[4], const uint8_t s[32])
{
    memset(p, 0, 4 * sizeof(gf));
    p[1][0] = p[2][0] = 1;
    for (int i = 255; i >= 0; i--) {
        int b = (s[i / 8] >> (i & 7)) & 1;
        pswap(p, q, b);
        padd(q, p);
        padd(p, p);
        pswap(p, q, b);
    }
}

static void scalarbase(gf p[4], const uint8_t s[32])
{
    gf q[4] = { { 0 } };
    memcpy(q[0], base_x, sizeof(gf));
    memcpy(q[1], base_y, sizeof(gf));
    q[2][0] = 1;
    fmul(q[3], base_x, base_y);
    scalarmult(p, q, s);
}

/* The point whose encoding is e, negated (what verifying needs); false
   when e is not a point. */
static bool unpack_neg(gf r[4], const uint8_t e[32])
{
    gf one = { 1 }, zero = { 0 }, t, chk, num, den, den2, den4, den6;
    memset(r, 0, 4 * sizeof(gf));
    r[2][0] = 1;
    unpack25519(r[1], e);
    fsq(num, r[1]);
    fmul(den, num, gf_d);
    fsub(num, num, one);
    fadd(den, one, den);
    fsq(den2, den);
    fsq(den4, den2);
    fmul(den6, den4, den2);
    fmul(t, den6, num);
    fmul(t, t, den);
    fpow2523(t, t);
    fmul(t, t, num);
    fmul(t, t, den);
    fmul(t, t, den);
    fmul(r[0], t, den);
    fsq(chk, r[0]);
    fmul(chk, chk, den);
    if (neq(chk, num)) fmul(r[0], r[0], gf_i);
    fsq(chk, r[0]);
    fmul(chk, chk, den);
    if (neq(chk, num)) return false;
    if (par(r[0]) == (e[31] >> 7)) fsub(r[0], zero, r[0]);
    fmul(r[3], r[0], r[1]);
    return true;
}

static void setup(void)
{
    if (ready) return;
    /* d = -121665 / 121666 */
    gf a = { 0xDB41, 1 }, b = { 0xDB42, 1 }, zero = { 0 }, two = { 2 }, t;
    finv(t, b);
    fmul(t, t, a);
    fsub(gf_d, zero, t);
    car(gf_d);
    fadd(gf_d2, gf_d, gf_d);
    car(gf_d2);
    /* sqrt(-1) = 2^((p - 1) / 4) = (2^(2^252 - 3))^2 * 2 */
    fpow2523(t, two);
    fsq(t, t);
    fmul(gf_i, t, two);
    /* the base point: y = 4/5, x even */
    uint8_t enc[32];
    memset(enc, 0x66, sizeof enc);
    enc[0] = 0x58;
    gf p[4];
    unpack_neg(p, enc);
    fsub(base_x, zero, p[0]);
    car(base_x);
    memcpy(base_y, p[1], sizeof(gf));
    ready = true;
}

/* ---- scalars mod L = 2^252 + 27742317777372353535851937790883648493 ---- */

static const int64_t L[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0x10,
};

static void mod_l(uint8_t r[32], int64_t x[64])
{
    int64_t carry;
    for (int i = 63; i >= 32; i--) {
        carry = 0;
        int j;
        for (j = i - 32; j < i - 12; j++) {
            x[j] += carry - 16 * x[i] * L[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry * 256;
        }
        x[j] += carry;
        x[i] = 0;
    }
    carry = 0;
    for (int j = 0; j < 32; j++) {
        x[j] += carry - (x[31] >> 4) * L[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; j++) x[j] -= carry * L[j];
    for (int i = 0; i < 32; i++) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void reduce(uint8_t r[64])
{
    int64_t x[64];
    for (int i = 0; i < 64; i++) x[i] = r[i];
    memset(r, 0, 64);
    mod_l(r, x);
}

static bool below_l(const uint8_t s[32])
{
    for (int i = 31; i >= 0; i--) {
        if (s[i] < L[i]) return true;
        if (s[i] > L[i]) return false;
    }
    return false;
}

static void sha512_of3(uint8_t out[64], const void *a, size_t an, const void *b, size_t bn, const void *c, size_t cn)
{
    sha512_ctx h;
    sha512_init(&h);
    sha512_update(&h, a, an);
    if (bn) sha512_update(&h, b, bn);
    if (cn) sha512_update(&h, c, cn);
    sha512_final(&h, out);
}

static void expand(const uint8_t seed[32], uint8_t d[64])
{
    sha512_of3(d, seed, 32, NULL, 0, NULL, 0);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;
}

void ed25519_public(uint8_t pub[32], const uint8_t seed[32])
{
    setup();
    uint8_t d[64];
    gf p[4];
    expand(seed, d);
    scalarbase(p, d);
    ppack(pub, p);
    secure_zero(d, sizeof d);
}

void ed25519_sign(uint8_t sig[64], const void *msg, size_t n, const uint8_t seed[32])
{
    setup();
    uint8_t d[64], pub[32], r[64], h[64];
    gf p[4];
    expand(seed, d);
    scalarbase(p, d);
    ppack(pub, p);
    sha512_of3(r, d + 32, 32, msg, n, NULL, 0);
    reduce(r);
    scalarbase(p, r);
    ppack(sig, p);
    uint8_t rp[64];
    memcpy(rp, sig, 32);
    memcpy(rp + 32, pub, 32);
    sha512_of3(h, rp, 64, msg, n, NULL, 0);
    reduce(h);
    int64_t x[64] = { 0 };
    for (int i = 0; i < 32; i++) x[i] = r[i];
    for (int i = 0; i < 32; i++)
        for (int j = 0; j < 32; j++) x[i + j] += (int64_t)h[i] * d[j];
    mod_l(sig + 32, x);
    secure_zero(d, sizeof d);
    secure_zero(r, sizeof r);
}

bool ed25519_verify(const uint8_t sig[64], const void *msg, size_t n, const uint8_t pub[32])
{
    setup();
    gf p[4], q[4];
    uint8_t h[64], t[32];
    if (!below_l(sig + 32)) return false;
    if (!unpack_neg(q, pub)) return false;
    sha512_of3(h, sig, 32, pub, 32, msg, n);
    reduce(h);
    scalarmult(p, q, h);
    scalarbase(q, sig + 32);
    padd(p, q);
    ppack(t, p);
    return ct_equal(t, sig, 32);
}
