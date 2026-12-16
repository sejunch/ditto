/*
 * pk.c: public-key arithmetic for TLS: Montgomery multiplication on big
 * numbers, RSA signature checks (PKCS #1 v1.5 and PSS, RFC 8017), and the
 * NIST curves P-256 and P-384 (FIPS 186-4) for ECDH and ECDSA.
 *
 * Numbers are arrays of 64-bit limbs, least significant first.  A key
 * exchange uses a fresh secret each time; the ladder for it has no
 * branches on the secret apart from where the scalar's first set bit is.
 * Signature checks work on public data only.
 *
 * SPDX-License-Identifier: MIT
 */
#include "crypto.h"
#include <string.h>

#define MAXL 128                /* 8192 bits */
typedef unsigned __int128 u128;

typedef struct {
    int n;                      /* limbs */
    uint64_t m[MAXL];
    uint64_t minv;              /* -m^-1 mod 2^64 */
    uint64_t rr[MAXL];          /* R^2 mod m */
    uint64_t one[MAXL];         /* R mod m: 1 in Montgomery form */
} mont;

/* ---- plain big numbers ---- */

static bool bn_from_bytes(uint64_t *a, int n, const uint8_t *p, size_t len)
{
    memset(a, 0, n * 8);
    while (len && !*p) { p++; len--; }
    if (len > (size_t)n * 8) return false;
    for (size_t i = 0; i < len; i++) a[i / 8] |= (uint64_t)p[len - 1 - i] << (8 * (i % 8));
    return true;
}

static void bn_to_bytes(uint8_t *p, size_t len, const uint64_t *a, int n)
{
    for (size_t i = 0; i < len; i++) p[len - 1 - i] = i / 8 < (size_t)n ? (uint8_t)(a[i / 8] >> (8 * (i % 8))) : 0;
}

static int bn_cmp(const uint64_t *a, const uint64_t *b, int n)
{
    for (int i = n - 1; i >= 0; i--)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

static bool bn_is_zero(const uint64_t *a, int n)
{
    uint64_t x = 0;
    for (int i = 0; i < n; i++) x |= a[i];
    return x == 0;
}

static uint64_t bn_sub(uint64_t *r, const uint64_t *a, const uint64_t *b, int n)
{
    uint64_t borrow = 0;
    for (int i = 0; i < n; i++) {
        u128 d = (u128)a[i] - b[i] - borrow;
        r[i] = (uint64_t)d;
        borrow = (uint64_t)(d >> 64) & 1;
    }
    return borrow;
}

static uint64_t bn_add(uint64_t *r, const uint64_t *a, const uint64_t *b, int n)
{
    uint64_t carry = 0;
    for (int i = 0; i < n; i++) {
        u128 s = (u128)a[i] + b[i] + carry;
        r[i] = (uint64_t)s;
        carry = (uint64_t)(s >> 64);
    }
    return carry;
}

static int bn_bits(const uint64_t *a, int n)
{
    for (int i = n - 1; i >= 0; i--)
        if (a[i]) return 64 * i + 64 - __builtin_clzll(a[i]);
    return 0;
}

/* ---- modular arithmetic ---- */

/* r = (a + b) mod m, for a, b < m */
static void mod_add(const mont *c, uint64_t *r, const uint64_t *a, const uint64_t *b)
{
    uint64_t t[MAXL], u[MAXL];
    uint64_t carry = bn_add(t, a, b, c->n);
    uint64_t borrow = bn_sub(u, t, c->m, c->n);
    uint64_t keep_t = 0 - (uint64_t)(borrow & !carry);         /* t < m */
    for (int i = 0; i < c->n; i++) r[i] = (t[i] & keep_t) | (u[i] & ~keep_t);
}

static void mod_sub(const mont *c, uint64_t *r, const uint64_t *a, const uint64_t *b)
{
    uint64_t t[MAXL], u[MAXL];
    uint64_t borrow = bn_sub(t, a, b, c->n);
    bn_add(u, t, c->m, c->n);
    uint64_t use_u = 0 - borrow;
    for (int i = 0; i < c->n; i++) r[i] = (u[i] & use_u) | (t[i] & ~use_u);
}

/* r = a * b / R mod m (CIOS) */
static void mont_mul(const mont *c, uint64_t *r, const uint64_t *a, const uint64_t *b)
{
    int n = c->n;
    uint64_t t[MAXL + 2];
    memset(t, 0, (n + 2) * 8);
    for (int i = 0; i < n; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < n; j++) {
            u128 s = (u128)a[j] * b[i] + t[j] + carry;
            t[j] = (uint64_t)s;
            carry = (uint64_t)(s >> 64);
        }
        u128 s = (u128)t[n] + carry;
        t[n] = (uint64_t)s;
        t[n + 1] = (uint64_t)(s >> 64);
        uint64_t m = t[0] * c->minv;
        s = (u128)m * c->m[0] + t[0];
        carry = (uint64_t)(s >> 64);
        for (int j = 1; j < n; j++) {
            s = (u128)m * c->m[j] + t[j] + carry;
            t[j - 1] = (uint64_t)s;
            carry = (uint64_t)(s >> 64);
        }
        s = (u128)t[n] + carry;
        t[n - 1] = (uint64_t)s;
        t[n] = t[n + 1] + (uint64_t)(s >> 64);
    }
    uint64_t u[MAXL];
    uint64_t borrow = bn_sub(u, t, c->m, n);
    uint64_t keep_t = 0 - (uint64_t)(borrow & !t[n]);
    for (int i = 0; i < n; i++) r[i] = (t[i] & keep_t) | (u[i] & ~keep_t);
}

static bool mont_init(mont *c, const uint64_t *m, int n)
{
    if (n <= 0 || n > MAXL || !(m[0] & 1)) return false;
    c->n = n;
    memcpy(c->m, m, (size_t)n * 8);
    uint64_t x = m[0];                      /* m0^-1 mod 2^64, by Newton */
    for (int i = 0; i < 6; i++) x *= 2 - m[0] * x;
    c->minv = 0 - x;
    /* R mod m, then R^2 mod m by doubling */
    uint64_t r[MAXL] = { 0 };
    r[0] = 1;
    for (int i = 0; i < 64 * n; i++) mod_add(c, r, r, r);
    memcpy(c->one, r, (size_t)n * 8);
    for (int i = 0; i < 64 * n; i++) mod_add(c, r, r, r);
    memcpy(c->rr, r, (size_t)n * 8);
    return true;
}

static void to_mont(const mont *c, uint64_t *r, const uint64_t *a) { mont_mul(c, r, a, c->rr); }

static void from_mont(const mont *c, uint64_t *r, const uint64_t *a)
{
    uint64_t one[MAXL] = { 1 };
    mont_mul(c, r, a, one);
}

/* r = a^e (all in Montgomery form), e as big-endian bytes; public e only */
static void mont_pow(const mont *c, uint64_t *r, const uint64_t *a, const uint8_t *e, size_t elen)
{
    uint64_t acc[MAXL];
    memcpy(acc, c->one, c->n * 8);
    for (size_t i = 0; i < elen; i++)
        for (int b = 7; b >= 0; b--) {
            mont_mul(c, acc, acc, acc);
            if ((e[i] >> b) & 1) mont_mul(c, acc, acc, a);
        }
    memcpy(r, acc, c->n * 8);
}

/* r = a^-1 for prime m, a in Montgomery form */
static void mont_inv(const mont *c, uint64_t *r, const uint64_t *a)
{
    uint64_t e[MAXL], two[MAXL] = { 2 };
    uint8_t eb[MAXL * 8];
    bn_sub(e, c->m, two, c->n);
    bn_to_bytes(eb, c->n * 8, e, c->n);
    mont_pow(c, r, a, eb, c->n * 8);
}

/* ---- RSA ---- */

static bool rsa_public(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, const uint8_t *sig, size_t slen,
                       uint8_t *em, int *modbits)
{
    uint64_t mod[MAXL], s[MAXL];
    while (nlen && !*n) { n++; nlen--; }
    int limbs = (int)((nlen + 7) / 8);
    if (nlen < 128 || limbs > MAXL || slen != nlen) return false;          /* RSA under 1024 bits is not taken */
    static mont c;                          /* big: kept off the stack */
    if (!bn_from_bytes(mod, limbs, n, nlen) || !mont_init(&c, mod, limbs)) return false;
    if (!bn_from_bytes(s, limbs, sig, slen) || bn_cmp(s, mod, limbs) >= 0) return false;
    while (elen && !*e) { e++; elen--; }
    if (!elen || elen > 8) return false;
    uint64_t sm[MAXL], r[MAXL];
    to_mont(&c, sm, s);
    mont_pow(&c, r, sm, e, elen);
    from_mont(&c, r, r);
    bn_to_bytes(em, nlen, r, limbs);
    *modbits = bn_bits(mod, limbs);
    return true;
}

static const uint8_t *digest_info(const hash_alg *h, size_t *len)
{
    static const uint8_t d256[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                    0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
    static const uint8_t d384[] = { 0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                    0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30 };
    static const uint8_t d512[] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                    0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40 };
    *len = 19;
    return h == &hash_sha256 ? d256 : h == &hash_sha384 ? d384 : d512;
}

bool rsa_verify_pkcs1(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, const hash_alg *h,
                      const uint8_t *digest, const uint8_t *sig, size_t slen)
{
    uint8_t em[MAXL * 8], want[MAXL * 8];
    int bits;
    while (nlen && !*n) { n++; nlen--; }
    if (!rsa_public(n, nlen, e, elen, sig, slen, em, &bits)) return false;
    size_t dlen, k = nlen;
    const uint8_t *di = digest_info(h, &dlen);
    if (k < dlen + h->len + 11) return false;
    want[0] = 0;
    want[1] = 1;
    size_t ps = k - 3 - dlen - h->len;
    memset(want + 2, 0xff, ps);
    want[2 + ps] = 0;
    memcpy(want + 3 + ps, di, dlen);
    memcpy(want + 3 + ps + dlen, digest, h->len);
    return ct_equal(em, want, k);
}

static void mgf1(const hash_alg *h, const uint8_t *seed, size_t slen, uint8_t *mask, size_t len)
{
    for (uint32_t i = 0; len; i++) {
        uint8_t ctr[4] = { i >> 24, i >> 16, i >> 8, i }, out[HASH_MAX];
        hash_ctx c;
        h->init(&c);
        h->update(&c, seed, slen);
        h->update(&c, ctr, 4);
        h->final(&c, out);
        size_t k = len < h->len ? len : h->len;
        memcpy(mask, out, k);
        mask += k;
        len -= k;
    }
}

bool rsa_verify_pss(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, const hash_alg *h,
                    const uint8_t *digest, const uint8_t *sig, size_t slen)
{
    uint8_t m[MAXL * 8], db[MAXL * 8];
    int bits;
    while (nlen && !*n) { n++; nlen--; }
    if (!rsa_public(n, nlen, e, elen, sig, slen, m, &bits)) return false;
    size_t embits = bits - 1, emlen = (embits + 7) / 8, hlen = h->len;
    const uint8_t *em = m + (nlen - emlen);
    if (nlen > emlen && m[0]) return false;
    if (emlen < hlen + 2 || em[emlen - 1] != 0xbc) return false;
    size_t dblen = emlen - hlen - 1;
    const uint8_t *hh = em + dblen;
    uint8_t topmask = (uint8_t)(0xff >> (8 * emlen - embits));
    if (em[0] & ~topmask) return false;
    mgf1(h, hh, hlen, db, dblen);
    for (size_t i = 0; i < dblen; i++) db[i] ^= em[i];
    db[0] &= topmask;
    size_t i = 0;
    while (i < dblen && !db[i]) i++;
    if (i == dblen || db[i] != 1) return false;
    const uint8_t *salt = db + i + 1;
    size_t saltlen = dblen - i - 1;
    uint8_t zero[8] = { 0 }, want[HASH_MAX];
    hash_ctx c;
    h->init(&c);
    h->update(&c, zero, 8);
    h->update(&c, digest, hlen);
    h->update(&c, salt, saltlen);
    h->final(&c, want);
    return ct_equal(want, hh, hlen);
}

/* ---- prime curves ---- */

struct ec_curve {
    const char *p, *n, *b, *gx, *gy;    /* hex */
    int limbs;
};

const ec_curve ec_p256 = {
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff",
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551",
    "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b",
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296",
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5",
    4,
};

const ec_curve ec_p384 = {
    "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff",
    "ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973",
    "b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef",
    "aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7",
    "3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f",
    6,
};

#define EL 6                    /* limbs in the biggest curve */

typedef struct {
    mont p, n;
    uint64_t b[EL], gx[EL], gy[EL];     /* b and G in Montgomery form (mod p) */
    int limbs, bytes;
} curve;

typedef struct {
    uint64_t x[EL], y[EL], z[EL];       /* Jacobian, Montgomery form; z = 0 is infinity */
} point;

static void hex_bn(uint64_t *a, int n, const char *hex)
{
    uint8_t b[EL * 8];
    size_t len = strlen(hex) / 2;
    for (size_t i = 0; i < len; i++) {
        int hi = hex[2 * i], lo = hex[2 * i + 1];
        hi = hi <= '9' ? hi - '0' : hi - 'a' + 10;
        lo = lo <= '9' ? lo - '0' : lo - 'a' + 10;
        b[i] = (uint8_t)(hi << 4 | lo);
    }
    bn_from_bytes(a, n, b, len);
}

static const curve *curve_get(const ec_curve *ec)
{
    static curve c256, c384;
    static int made256, made384;
    curve *c = ec == &ec_p256 ? &c256 : &c384;
    int *made = ec == &ec_p256 ? &made256 : &made384;
    if (__atomic_load_n(made, __ATOMIC_ACQUIRE)) return c;
    static curve tmp;                   /* built aside, then copied: two threads build the same thing */
    curve *t = &tmp;
    uint64_t v[EL];
    int n = ec->limbs;
    t->limbs = n;
    t->bytes = n * 8;
    hex_bn(v, n, ec->p);
    mont_init(&t->p, v, n);
    hex_bn(v, n, ec->n);
    mont_init(&t->n, v, n);
    hex_bn(v, n, ec->b);
    to_mont(&t->p, t->b, v);
    hex_bn(v, n, ec->gx);
    to_mont(&t->p, t->gx, v);
    hex_bn(v, n, ec->gy);
    to_mont(&t->p, t->gy, v);
    *c = *t;
    __atomic_store_n(made, 1, __ATOMIC_RELEASE);
    return c;
}

size_t ec_bytes(const ec_curve *ec) { return (size_t)ec->limbs * 8; }

#define FM(r, a, b) mont_mul(&c->p, r, a, b)
#define FA(r, a, b) mod_add(&c->p, r, a, b)
#define FS(r, a, b) mod_sub(&c->p, r, a, b)

static void pt_double(const curve *c, point *r, const point *p)
{
    if (bn_is_zero(p->z, c->limbs)) { *r = *p; return; }
    uint64_t delta[EL], gamma[EL], beta[EL], alpha[EL], t[EL], u[EL];
    FM(delta, p->z, p->z);
    FM(gamma, p->y, p->y);
    FM(beta, p->x, gamma);
    FS(t, p->x, delta);
    FA(u, p->x, delta);
    FM(alpha, t, u);
    FA(t, alpha, alpha);
    FA(alpha, t, alpha);                        /* 3(x - d)(x + d) */
    point o;
    FA(t, beta, beta); FA(t, t, t); FA(u, t, t);    /* t = 4 beta, u = 8 beta */
    FM(o.x, alpha, alpha);
    FS(o.x, o.x, u);
    FA(u, p->y, p->z);
    FM(u, u, u);
    FS(u, u, gamma);
    FS(o.z, u, delta);
    FS(u, t, o.x);
    FM(u, alpha, u);
    FM(gamma, gamma, gamma);
    FA(gamma, gamma, gamma); FA(gamma, gamma, gamma); FA(gamma, gamma, gamma);   /* 8 gamma^2 */
    FS(o.y, u, gamma);
    *r = o;
}

static void pt_add(const curve *c, point *r, const point *p, const point *q)
{
    int n = c->limbs;
    if (bn_is_zero(p->z, n)) { *r = *q; return; }
    if (bn_is_zero(q->z, n)) { *r = *p; return; }
    uint64_t z1z1[EL], z2z2[EL], u1[EL], u2[EL], s1[EL], s2[EL], h[EL], i[EL], j[EL], rr[EL], v[EL], t[EL];
    FM(z1z1, p->z, p->z);
    FM(z2z2, q->z, q->z);
    FM(u1, p->x, z2z2);
    FM(u2, q->x, z1z1);
    FM(s1, p->y, q->z); FM(s1, s1, z2z2);
    FM(s2, q->y, p->z); FM(s2, s2, z1z1);
    FS(h, u2, u1);
    FS(rr, s2, s1);
    if (bn_is_zero(h, n)) {
        if (bn_is_zero(rr, n)) { pt_double(c, r, p); return; }
        memset(r, 0, sizeof *r);                /* p = -q */
        return;
    }
    FA(rr, rr, rr);
    FA(i, h, h); FM(i, i, i);
    FM(j, h, i);
    FM(v, u1, i);
    point o;
    FM(o.x, rr, rr); FS(o.x, o.x, j); FS(o.x, o.x, v); FS(o.x, o.x, v);
    FS(t, v, o.x); FM(t, rr, t);
    FM(s1, s1, j); FA(s1, s1, s1);
    FS(o.y, t, s1);
    FA(t, p->z, q->z); FM(t, t, t); FS(t, t, z1z1); FS(t, t, z2z2);
    FM(o.z, t, h);
    *r = o;
}

static void pt_cswap(point *a, point *b, uint64_t swap, int n)
{
    uint64_t m = 0 - swap;
    for (int i = 0; i < n; i++) {
        uint64_t x;
        x = m & (a->x[i] ^ b->x[i]); a->x[i] ^= x; b->x[i] ^= x;
        x = m & (a->y[i] ^ b->y[i]); a->y[i] ^= x; b->y[i] ^= x;
        x = m & (a->z[i] ^ b->z[i]); a->z[i] ^= x; b->z[i] ^= x;
    }
}

/* k * p, k as big-endian bytes (curve size), by the Montgomery ladder */
static void pt_mul(const curve *c, point *r, const uint8_t *k, const point *p)
{
    point r0, r1 = *p;
    memset(&r0, 0, sizeof r0);
    uint64_t swap = 0;
    for (int i = 0; i < c->bytes; i++)
        for (int b = 7; b >= 0; b--) {
            uint64_t bit = (k[i] >> b) & 1;
            pt_cswap(&r0, &r1, swap ^ bit, c->limbs);
            swap = bit;
            pt_add(c, &r1, &r0, &r1);
            pt_double(c, &r0, &r0);
        }
    pt_cswap(&r0, &r1, swap, c->limbs);
    *r = r0;
}

/* affine x and y, plain (not Montgomery); false for infinity */
static bool pt_affine(const curve *c, const point *p, uint64_t *x, uint64_t *y)
{
    if (bn_is_zero(p->z, c->limbs)) return false;
    uint64_t zi[EL], zi2[EL], t[EL];
    mont_inv(&c->p, zi, p->z);
    FM(zi2, zi, zi);
    FM(t, p->x, zi2);
    from_mont(&c->p, x, t);
    if (y) {
        FM(zi2, zi2, zi);
        FM(t, p->y, zi2);
        from_mont(&c->p, y, t);
    }
    return true;
}

static void base_point(const curve *c, point *g)
{
    memcpy(g->x, c->gx, sizeof g->x);
    memcpy(g->y, c->gy, sizeof g->y);
    memcpy(g->z, c->p.one, sizeof g->z);
}

/* 0x04 || x || y, on the curve: y^2 = x^3 - 3x + b */
static bool load_point(const curve *c, point *p, const uint8_t *pub, size_t len)
{
    int nb = c->bytes, n = c->limbs;
    if (len != (size_t)(2 * nb + 1) || pub[0] != 4) return false;
    uint64_t x[EL], y[EL], l[EL], r[EL], t[EL];
    bn_from_bytes(x, n, pub + 1, nb);
    bn_from_bytes(y, n, pub + 1 + nb, nb);
    if (bn_cmp(x, c->p.m, n) >= 0 || bn_cmp(y, c->p.m, n) >= 0) return false;
    to_mont(&c->p, p->x, x);
    to_mont(&c->p, p->y, y);
    memcpy(p->z, c->p.one, sizeof p->z);
    FM(l, p->y, p->y);
    FM(r, p->x, p->x);
    FM(r, r, p->x);
    FA(t, p->x, p->x);
    FA(t, t, p->x);
    FS(r, r, t);
    FA(r, r, c->b);
    return bn_cmp(l, r, n) == 0;
}

bool ec_keygen(const ec_curve *ec, uint8_t *priv, uint8_t *pub)
{
    const curve *c = curve_get(ec);
    int n = c->limbs, nb = c->bytes;
    uint64_t k[EL];
    for (;;) {
        random_bytes(priv, nb);
        bn_from_bytes(k, n, priv, nb);
        if (!bn_is_zero(k, n) && bn_cmp(k, c->n.m, n) < 0) break;
    }
    secure_zero(k, sizeof k);
    return ec_public(ec, priv, pub);
}

bool ec_public(const ec_curve *ec, const uint8_t *priv, uint8_t *pub)
{
    const curve *c = curve_get(ec);
    uint64_t x[EL], y[EL];
    point g, p;
    base_point(c, &g);
    pt_mul(c, &p, priv, &g);
    if (!pt_affine(c, &p, x, y)) return false;
    pub[0] = 4;
    bn_to_bytes(pub + 1, c->bytes, x, c->limbs);
    bn_to_bytes(pub + 1 + c->bytes, c->bytes, y, c->limbs);
    return true;
}

bool ec_ecdh(const ec_curve *ec, const uint8_t *priv, const uint8_t *peer, size_t plen, uint8_t *out)
{
    const curve *c = curve_get(ec);
    point q, r;
    uint64_t x[EL];
    if (!load_point(c, &q, peer, plen)) return false;
    pt_mul(c, &r, priv, &q);
    if (!pt_affine(c, &r, x, NULL)) return false;
    bn_to_bytes(out, c->bytes, x, c->limbs);
    return true;
}

/* DER INTEGER at *p, as a number below 2^(64 n) */
static bool der_int(const uint8_t **p, const uint8_t *end, uint64_t *a, int n)
{
    if (end - *p < 2 || (*p)[0] != 0x02) return false;
    size_t len = (*p)[1];
    const uint8_t *v = *p + 2;
    if (len & 0x80 || (size_t)(end - v) < len || !len || v[0] & 0x80) return false;
    *p = v + len;
    return bn_from_bytes(a, n, v, len);
}

bool ec_verify(const ec_curve *ec, const uint8_t *pub, size_t plen, const uint8_t *digest, size_t dlen,
               const uint8_t *sig, size_t slen)
{
    const curve *c = curve_get(ec);
    int n = c->limbs, nb = c->bytes;
    const mont *on = &c->n;
    point q;
    if (!load_point(c, &q, pub, plen)) return false;
    /* SEQUENCE { INTEGER r, INTEGER s } (lengths under 128 bytes here) */
    if (slen < 2 || sig[0] != 0x30) return false;
    const uint8_t *p = sig + 2, *end = sig + slen;
    if (sig[1] & 0x80) {
        if (sig[1] != 0x81 || slen < 3) return false;
        p = sig + 3;
        if (sig[2] != slen - 3) return false;
    } else if (sig[1] != slen - 2) return false;
    uint64_t r[EL], s[EL], e[EL], w[EL], u1[EL], u2[EL], t[EL], x[EL];
    if (!der_int(&p, end, r, n) || !der_int(&p, end, s, n) || p != end) return false;
    if (bn_is_zero(r, n) || bn_is_zero(s, n) || bn_cmp(r, on->m, n) >= 0 || bn_cmp(s, on->m, n) >= 0) return false;
    /* e: the leftmost bits of the digest */
    uint8_t eb[EL * 8] = { 0 };
    if (dlen >= (size_t)nb) memcpy(eb, digest, nb);
    else memcpy(eb + nb - dlen, digest, dlen);
    bn_from_bytes(e, n, eb, nb);
    if (bn_cmp(e, on->m, n) >= 0) bn_sub(e, e, on->m, n);
    /* w = s^-1, u1 = e w, u2 = r w (mod n) */
    to_mont(on, t, s);
    mont_inv(on, w, t);                         /* Montgomery form */
    to_mont(on, t, e);
    mont_mul(on, u1, t, w);
    from_mont(on, u1, u1);
    to_mont(on, t, r);
    mont_mul(on, u2, t, w);
    from_mont(on, u2, u2);
    uint8_t k1[EL * 8], k2[EL * 8];
    bn_to_bytes(k1, nb, u1, n);
    bn_to_bytes(k2, nb, u2, n);
    point g, a, b;
    base_point(c, &g);
    pt_mul(c, &a, k1, &g);
    pt_mul(c, &b, k2, &q);
    pt_add(c, &a, &a, &b);
    if (!pt_affine(c, &a, x, NULL)) return false;
    if (bn_cmp(x, on->m, n) >= 0) bn_sub(x, x, on->m, n);
    return bn_cmp(x, r, n) == 0;
}
