/*
 * sha2.c: SHA-256, SHA-384 and SHA-512 (FIPS 180-4), HMAC (RFC 2104),
 * HKDF (RFC 5869) and the TLS 1.2 PRF (RFC 5246, section 5).
 *
 * SPDX-License-Identifier: MIT
 */
#include "crypto.h"
#include <string.h>
#include <sys/random.h>
#include <errno.h>
#include <stdlib.h>

static inline uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static inline uint64_t ror64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put64(uint8_t *p, uint64_t v) { put32(p, v >> 32); put32(p + 4, (uint32_t)v); }

/* ---- SHA-256 ---- */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = k + (ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

void sha256_init(sha256_ctx *c)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

void sha256_update(sha256_ctx *c, const void *data, size_t n)
{
    const uint8_t *p = data;
    c->len += n;
    if (c->n) {
        size_t k = 64 - c->n < n ? 64 - c->n : n;
        memcpy(c->buf + c->n, p, k);
        c->n += k; p += k; n -= k;
        if (c->n < 64) return;
        sha256_block(c->h, c->buf);
        c->n = 0;
    }
    for (; n >= 64; p += 64, n -= 64) sha256_block(c->h, p);
    memcpy(c->buf, p, n);
    c->n = n;
}

void sha256_final(sha256_ctx *c, uint8_t out[32])
{
    uint64_t bits = c->len * 8;
    uint8_t pad[72] = { 0x80 };
    size_t k = (c->n < 56 ? 56 : 120) - c->n;
    put64(pad + k, bits);
    sha256_update(c, pad, k + 8);
    for (int i = 0; i < 8; i++) put32(out + 4 * i, c->h[i]);
}

/* ---- SHA-512 and SHA-384 ---- */

static const uint64_t K512[80] = {
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc, 0x3956c25bf348b538,
    0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118, 0xd807aa98a3030242, 0x12835b0145706fbe,
    0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2, 0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235,
    0xc19bf174cf692694, 0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
    0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5, 0x983e5152ee66dfab,
    0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4, 0xc6e00bf33da88fc2, 0xd5a79147930aa725,
    0x06ca6351e003826f, 0x142929670a0e6e70, 0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed,
    0x53380d139d95b3df, 0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30, 0xd192e819d6ef5218,
    0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8, 0x19a4c116b8d2d0c8, 0x1e376c085141ab53,
    0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8, 0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373,
    0x682e6ff3d6b2b8a3, 0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b, 0xca273eceea26619c,
    0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178, 0x06f067aa72176fba, 0x0a637dc5a2c898a6,
    0x113f9804bef90dae, 0x1b710b35131c471b, 0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc,
    0x431d67c49c100d4c, 0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817,
};

static void sha512_block(uint64_t h[8], const uint8_t *p)
{
    uint64_t w[80];
    for (int i = 0; i < 16; i++) w[i] = be64(p + 8 * i);
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = ror64(w[i - 15], 1) ^ ror64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = ror64(w[i - 2], 19) ^ ror64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 80; i++) {
        uint64_t t1 = k + (ror64(e, 14) ^ ror64(e, 18) ^ ror64(e, 41)) + ((e & f) ^ (~e & g)) + K512[i] + w[i];
        uint64_t t2 = (ror64(a, 28) ^ ror64(a, 34) ^ ror64(a, 39)) + ((a & b) ^ (a & c) ^ (b & c));
        k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

void sha512_init(sha512_ctx *c)
{
    static const uint64_t iv[8] = { 0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
                                    0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

void sha384_init(sha512_ctx *c)
{
    static const uint64_t iv[8] = { 0xcbbb9d5dc1059ed8, 0x629a292a367cd507, 0x9159015a3070dd17, 0x152fecd8f70e5939,
                                    0x67332667ffc00b31, 0x8eb44a8768581511, 0xdb0c2e0d64f98fa7, 0x47b5481dbefa4fa4 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

void sha512_update(sha512_ctx *c, const void *data, size_t n)
{
    const uint8_t *p = data;
    c->len += n;
    if (c->n) {
        size_t k = 128 - c->n < n ? 128 - c->n : n;
        memcpy(c->buf + c->n, p, k);
        c->n += k; p += k; n -= k;
        if (c->n < 128) return;
        sha512_block(c->h, c->buf);
        c->n = 0;
    }
    for (; n >= 128; p += 128, n -= 128) sha512_block(c->h, p);
    memcpy(c->buf, p, n);
    c->n = n;
}

static void sha512_pad(sha512_ctx *c)
{
    uint64_t bits = c->len * 8;
    uint8_t pad[144] = { 0x80 };
    size_t k = (c->n < 112 ? 112 : 240) - c->n;
    /* a 128-bit length; the high half is zero */
    put64(pad + k + 8, bits);
    sha512_update(c, pad, k + 16);
}

void sha512_final(sha512_ctx *c, uint8_t out[64])
{
    sha512_pad(c);
    for (int i = 0; i < 8; i++) put64(out + 8 * i, c->h[i]);
}

void sha384_final(sha512_ctx *c, uint8_t out[48])
{
    sha512_pad(c);
    for (int i = 0; i < 6; i++) put64(out + 8 * i, c->h[i]);
}

static void h256_init(hash_ctx *c) { sha256_init(&c->s256); }
static void h256_update(hash_ctx *c, const void *p, size_t n) { sha256_update(&c->s256, p, n); }
static void h256_final(hash_ctx *c, uint8_t *o) { sha256_final(&c->s256, o); }
static void h384_init(hash_ctx *c) { sha384_init(&c->s512); }
static void h512_init(hash_ctx *c) { sha512_init(&c->s512); }
static void h512_update(hash_ctx *c, const void *p, size_t n) { sha512_update(&c->s512, p, n); }
static void h384_final(hash_ctx *c, uint8_t *o) { sha384_final(&c->s512, o); }
static void h512_final(hash_ctx *c, uint8_t *o) { sha512_final(&c->s512, o); }

const hash_alg hash_sha256 = { "SHA-256", 32, 64, h256_init, h256_update, h256_final };
const hash_alg hash_sha384 = { "SHA-384", 48, 128, h384_init, h512_update, h384_final };
const hash_alg hash_sha512 = { "SHA-512", 64, 128, h512_init, h512_update, h512_final };

void hash(const hash_alg *h, const void *p, size_t n, uint8_t *out)
{
    hash_ctx c;
    h->init(&c);
    h->update(&c, p, n);
    h->final(&c, out);
}

/* ---- HMAC ---- */

void hmac_init(hmac_ctx *c, const hash_alg *h, const void *key, size_t klen)
{
    uint8_t k[128] = { 0 }, pad[128];
    c->h = h;
    if (klen > h->block) hash(h, key, klen, k);
    else memcpy(k, key, klen);
    for (size_t i = 0; i < h->block; i++) pad[i] = k[i] ^ 0x36;
    h->init(&c->inner);
    h->update(&c->inner, pad, h->block);
    for (size_t i = 0; i < h->block; i++) pad[i] = k[i] ^ 0x5c;
    h->init(&c->outer);
    h->update(&c->outer, pad, h->block);
    secure_zero(k, sizeof k);
    secure_zero(pad, sizeof pad);
}

void hmac_update(hmac_ctx *c, const void *p, size_t n) { c->h->update(&c->inner, p, n); }

void hmac_final(hmac_ctx *c, uint8_t *out)
{
    uint8_t in[HASH_MAX];
    c->h->final(&c->inner, in);
    c->h->update(&c->outer, in, c->h->len);
    c->h->final(&c->outer, out);
}

void hmac(const hash_alg *h, const void *key, size_t klen, const void *p, size_t n, uint8_t *out)
{
    hmac_ctx c;
    hmac_init(&c, h, key, klen);
    hmac_update(&c, p, n);
    hmac_final(&c, out);
}

/* ---- HKDF ---- */

void hkdf_extract(const hash_alg *h, const void *salt, size_t slen, const void *ikm, size_t ilen, uint8_t *prk)
{
    static const uint8_t zero[HASH_MAX];
    if (!slen) { salt = zero; slen = h->len; }
    hmac(h, salt, slen, ikm, ilen, prk);
}

void hkdf_expand(const hash_alg *h, const uint8_t *prk, const void *info, size_t ilen, uint8_t *out, size_t olen)
{
    uint8_t t[HASH_MAX];
    size_t tlen = 0;
    for (uint8_t i = 1; olen; i++) {
        hmac_ctx c;
        hmac_init(&c, h, prk, h->len);
        hmac_update(&c, t, tlen);
        hmac_update(&c, info, ilen);
        hmac_update(&c, &i, 1);
        hmac_final(&c, t);
        tlen = h->len;
        size_t k = olen < tlen ? olen : tlen;
        memcpy(out, t, k);
        out += k;
        olen -= k;
    }
}

/* P_hash(secret, label + seed) */
void tls12_prf(const hash_alg *h, const void *secret, size_t slen, const char *label, const void *seed, size_t sdlen,
               uint8_t *out, size_t olen)
{
    uint8_t a[HASH_MAX], t[HASH_MAX];
    size_t llen = strlen(label);
    hmac_ctx c;
    hmac_init(&c, h, secret, slen);                 /* A(1) */
    hmac_update(&c, label, llen);
    hmac_update(&c, seed, sdlen);
    hmac_final(&c, a);
    while (olen) {
        hmac_init(&c, h, secret, slen);
        hmac_update(&c, a, h->len);
        hmac_update(&c, label, llen);
        hmac_update(&c, seed, sdlen);
        hmac_final(&c, t);
        size_t k = olen < h->len ? olen : h->len;
        memcpy(out, t, k);
        out += k;
        olen -= k;
        hmac(h, secret, slen, a, h->len, a);        /* A(i+1) */
    }
}

/* ---- odds and ends ---- */

void random_bytes(void *p, size_t n)
{
    uint8_t *b = p;
    while (n) {
        ssize_t k = getrandom(b, n, 0);
        if (k < 0) {
            if (errno == EINTR) continue;
            abort();                                /* no randomness, no keys */
        }
        b += k;
        n -= (size_t)k;
    }
}

bool ct_equal(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= x[i] ^ y[i];
    return d == 0;
}

void secure_zero(void *p, size_t n)
{
    volatile uint8_t *b = p;
    while (n--) *b++ = 0;
}
