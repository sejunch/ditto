/*
 * aead.c: AES (FIPS 197) in GCM (NIST SP 800-38D), and ChaCha20-Poly1305
 * (RFC 8439): the record ciphers of TLS 1.2 and 1.3.
 *
 * AES uses the usual round tables, built from the S-box the first time;
 * they are indexed by secret bytes, so a program on the same CPU could in
 * principle learn something from cache timing.  GHASH is Shoup's 4-bit
 * table method.  ChaCha20 and Poly1305 (the 64-bit "donna" form) are
 * constant time.
 *
 * SPDX-License-Identifier: MIT
 */
#include "crypto.h"
#include <string.h>

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static void putle32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void putle64(uint8_t *p, uint64_t v) { putle32(p, (uint32_t)v); putle32(p + 4, v >> 32); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static void putbe32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void putbe64(uint8_t *p, uint64_t v) { putbe32(p, v >> 32); putbe32(p + 4, (uint32_t)v); }

/* ---- AES ---- */

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint32_t T0[256];        /* T1..T3 are rotations of T0 */
static int tables_made;

static uint8_t xtime(uint8_t x) { return (uint8_t)(x << 1) ^ (x & 0x80 ? 0x1b : 0); }
static uint32_t rol8(uint32_t x) { return (x << 8) | (x >> 24); }

static void make_tables(void)
{
    for (int i = 0; i < 256; i++) {
        uint8_t s = sbox[i], s2 = xtime(s), s3 = s2 ^ s;
        /* column (2s, s, s, 3s) as a big-endian word */
        T0[i] = (uint32_t)s2 << 24 | (uint32_t)s << 16 | (uint32_t)s << 8 | s3;
    }
    __atomic_store_n(&tables_made, 1, __ATOMIC_RELEASE);
}

static uint32_t subword(uint32_t w)
{
    return (uint32_t)sbox[w >> 24] << 24 | (uint32_t)sbox[(w >> 16) & 255] << 16 | (uint32_t)sbox[(w >> 8) & 255] << 8 |
           sbox[w & 255];
}

void aes_setkey(aes_ctx *c, const uint8_t *key, size_t klen)
{
    if (!__atomic_load_n(&tables_made, __ATOMIC_ACQUIRE)) make_tables();
    int nk = (int)klen / 4;
    c->rounds = nk + 6;
    int total = 4 * (c->rounds + 1);
    for (int i = 0; i < nk; i++) c->rk[i] = be32(key + 4 * i);
    uint32_t rcon = 1;
    for (int i = nk; i < total; i++) {
        uint32_t t = c->rk[i - 1];
        if (i % nk == 0) {
            t = subword(rol8(t)) ^ (rcon << 24);
            rcon = xtime((uint8_t)rcon);
        } else if (nk > 6 && i % nk == 4) {
            t = subword(t);
        }
        c->rk[i] = c->rk[i - nk] ^ t;
    }
}

static inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void aes_encrypt(const aes_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    const uint32_t *rk = c->rk;
    uint32_t s0 = be32(in) ^ rk[0], s1 = be32(in + 4) ^ rk[1], s2 = be32(in + 8) ^ rk[2], s3 = be32(in + 12) ^ rk[3];
    for (int r = 1; r < c->rounds; r++) {
        rk += 4;
#define COL(a, b, c_, d) (T0[(a) >> 24] ^ ror(T0[((b) >> 16) & 255], 8) ^ ror(T0[((c_) >> 8) & 255], 16) ^ ror(T0[(d) & 255], 24))
        uint32_t t0 = COL(s0, s1, s2, s3) ^ rk[0];
        uint32_t t1 = COL(s1, s2, s3, s0) ^ rk[1];
        uint32_t t2 = COL(s2, s3, s0, s1) ^ rk[2];
        uint32_t t3 = COL(s3, s0, s1, s2) ^ rk[3];
#undef COL
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    rk += 4;
#define LAST(a, b, c_, d) ((uint32_t)sbox[(a) >> 24] << 24 | (uint32_t)sbox[((b) >> 16) & 255] << 16 | \
                           (uint32_t)sbox[((c_) >> 8) & 255] << 8 | sbox[(d) & 255])
    putbe32(out, LAST(s0, s1, s2, s3) ^ rk[0]);
    putbe32(out + 4, LAST(s1, s2, s3, s0) ^ rk[1]);
    putbe32(out + 8, LAST(s2, s3, s0, s1) ^ rk[2]);
    putbe32(out + 12, LAST(s3, s0, s1, s2) ^ rk[3]);
#undef LAST
}

/* ---- GCM ---- */

static void ghash_table(aead_ctx *c, const uint8_t h[16])
{
    uint64_t vh = be64(h), vl = be64(h + 8);
    c->hl[8] = vl;
    c->hh[8] = vh;
    c->hl[0] = c->hh[0] = 0;
    for (int i = 4; i > 0; i >>= 1) {
        uint32_t t = (vl & 1) * 0xe1000000u;
        vl = (vh << 63) | (vl >> 1);
        vh = (vh >> 1) ^ ((uint64_t)t << 32);
        c->hl[i] = vl;
        c->hh[i] = vh;
    }
    for (int i = 2; i <= 8; i *= 2)
        for (int j = 1; j < i; j++) {
            c->hh[i + j] = c->hh[i] ^ c->hh[j];
            c->hl[i + j] = c->hl[i] ^ c->hl[j];
        }
}

static const uint64_t last4[16] = { 0x0000, 0x1c20, 0x3840, 0x2460, 0x7080, 0x6ca0, 0x48c0, 0x54e0,
                                    0xe100, 0xfd20, 0xd940, 0xc560, 0x9180, 0x8da0, 0xa9c0, 0xb5e0 };

/* x = x * H */
static void ghash_mul(const aead_ctx *c, uint8_t x[16])
{
    int lo = x[15] & 15;
    uint64_t zh = c->hh[lo], zl = c->hl[lo];
    for (int i = 15; i >= 0; i--) {
        lo = x[i] & 15;
        int hi = x[i] >> 4;
        if (i != 15) {
            int rem = zl & 15;
            zl = (zh << 60) | (zl >> 4);
            zh = (zh >> 4) ^ (last4[rem] << 48) ^ c->hh[lo];
            zl ^= c->hl[lo];
        }
        int rem = zl & 15;
        zl = (zh << 60) | (zl >> 4);
        zh = (zh >> 4) ^ (last4[rem] << 48) ^ c->hh[hi];
        zl ^= c->hl[hi];
    }
    putbe64(x, zh);
    putbe64(x + 8, zl);
}

static void ghash_data(const aead_ctx *c, uint8_t y[16], const uint8_t *p, size_t n)
{
    while (n) {
        size_t k = n < 16 ? n : 16;
        for (size_t i = 0; i < k; i++) y[i] ^= p[i];
        ghash_mul(c, y);
        p += k;
        n -= k;
    }
}

static void gcm_ctr(const aead_ctx *c, uint8_t ctr[16], const uint8_t *in, size_t n, uint8_t *out)
{
    uint8_t ks[16];
    while (n) {
        putbe32(ctr + 12, be32(ctr + 12) + 1);
        aes_encrypt(&c->aes, ctr, ks);
        size_t k = n < 16 ? n : 16;
        for (size_t i = 0; i < k; i++) out[i] = in[i] ^ ks[i];
        in += k;
        out += k;
        n -= k;
    }
}

static void gcm_tag(const aead_ctx *c, const uint8_t j0[16], const uint8_t *aad, size_t alen, const uint8_t *ct,
                    size_t n, uint8_t tag[16])
{
    uint8_t y[16] = { 0 }, lens[16], ek[16];
    ghash_data(c, y, aad, alen);
    ghash_data(c, y, ct, n);
    putbe64(lens, (uint64_t)alen * 8);
    putbe64(lens + 8, (uint64_t)n * 8);
    ghash_data(c, y, lens, 16);
    aes_encrypt(&c->aes, j0, ek);
    for (int i = 0; i < 16; i++) tag[i] = y[i] ^ ek[i];
}

/* ---- ChaCha20 and Poly1305 ---- */

#define QR(a, b, c, d) \
    a += b; d ^= a; d = (d << 16) | (d >> 16); \
    c += d; b ^= c; b = (b << 12) | (b >> 20); \
    a += b; d ^= a; d = (d << 8) | (d >> 24);  \
    c += d; b ^= c; b = (b << 7) | (b >> 25);

void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t s[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 }, x[16];
    for (int i = 0; i < 8; i++) s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = le32(nonce + 4 * i);
    memcpy(x, s, sizeof x);
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]) QR(x[1], x[5], x[9], x[13]) QR(x[2], x[6], x[10], x[14]) QR(x[3], x[7], x[11], x[15])
        QR(x[0], x[5], x[10], x[15]) QR(x[1], x[6], x[11], x[12]) QR(x[2], x[7], x[8], x[13]) QR(x[3], x[4], x[9], x[14])
    }
    for (int i = 0; i < 16; i++) putle32(out + 4 * i, x[i] + s[i]);
}

static void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], const uint8_t *in, size_t n,
                         uint8_t *out)
{
    uint8_t ks[64];
    while (n) {
        chacha20_block(key, counter++, nonce, ks);
        size_t k = n < 64 ? n : 64;
        for (size_t i = 0; i < k; i++) out[i] = in[i] ^ ks[i];
        in += k;
        out += k;
        n -= k;
    }
    secure_zero(ks, sizeof ks);
}

typedef unsigned __int128 u128;
#define M44 0xfffffffffffULL
#define M42 0x3ffffffffffULL

typedef struct {
    uint64_t r0, r1, r2, s1, s2, h0, h1, h2;
    uint8_t buf[16];
    size_t n;
    uint8_t pad[16];
} poly_ctx;

static void poly_init(poly_ctx *p, const uint8_t key[32])
{
    uint64_t t0 = le64(key), t1 = le64(key + 8);
    p->r0 = t0 & 0xffc0fffffffULL;
    p->r1 = ((t0 >> 44) | (t1 << 20)) & 0xfffffc0ffffULL;
    p->r2 = (t1 >> 24) & 0x00ffffffc0fULL;
    p->s1 = p->r1 * (5 << 2);
    p->s2 = p->r2 * (5 << 2);
    p->h0 = p->h1 = p->h2 = 0;
    p->n = 0;
    memcpy(p->pad, key + 16, 16);
}

static void poly_blocks(poly_ctx *p, const uint8_t *m, size_t n, uint64_t hibit)
{
    uint64_t h0 = p->h0, h1 = p->h1, h2 = p->h2;
    for (; n >= 16; m += 16, n -= 16) {
        uint64_t t0 = le64(m), t1 = le64(m + 8);
        h0 += t0 & M44;
        h1 += ((t0 >> 44) | (t1 << 20)) & M44;
        h2 += (((t1 >> 24)) & M42) | hibit;
        u128 d0 = (u128)h0 * p->r0 + (u128)h1 * p->s2 + (u128)h2 * p->s1;
        u128 d1 = (u128)h0 * p->r1 + (u128)h1 * p->r0 + (u128)h2 * p->s2;
        u128 d2 = (u128)h0 * p->r2 + (u128)h1 * p->r1 + (u128)h2 * p->r0;
        uint64_t c = (uint64_t)(d0 >> 44);
        h0 = (uint64_t)d0 & M44;
        d1 += c;
        c = (uint64_t)(d1 >> 44);
        h1 = (uint64_t)d1 & M44;
        d2 += c;
        c = (uint64_t)(d2 >> 42);
        h2 = (uint64_t)d2 & M42;
        h0 += c * 5;
        c = h0 >> 44;
        h0 &= M44;
        h1 += c;
    }
    p->h0 = h0; p->h1 = h1; p->h2 = h2;
}

static void poly_update(poly_ctx *p, const uint8_t *m, size_t n)
{
    if (p->n) {
        size_t k = 16 - p->n < n ? 16 - p->n : n;
        memcpy(p->buf + p->n, m, k);
        p->n += k; m += k; n -= k;
        if (p->n < 16) return;
        poly_blocks(p, p->buf, 16, 1ULL << 40);
        p->n = 0;
    }
    size_t full = n & ~(size_t)15;
    poly_blocks(p, m, full, 1ULL << 40);
    memcpy(p->buf, m + full, n - full);
    p->n = n - full;
}

static void poly_final(poly_ctx *p, uint8_t tag[16])
{
    if (p->n) {
        p->buf[p->n] = 1;
        memset(p->buf + p->n + 1, 0, 15 - p->n);
        poly_blocks(p, p->buf, 16, 0);
    }
    uint64_t h0 = p->h0, h1 = p->h1, h2 = p->h2, c;
    c = h1 >> 44; h1 &= M44; h2 += c;
    c = h2 >> 42; h2 &= M42; h0 += c * 5;
    c = h0 >> 44; h0 &= M44; h1 += c;
    c = h1 >> 44; h1 &= M44; h2 += c;
    c = h2 >> 42; h2 &= M42; h0 += c * 5;
    c = h0 >> 44; h0 &= M44; h1 += c;
    /* h - p */
    uint64_t g0 = h0 + 5; c = g0 >> 44; g0 &= M44;
    uint64_t g1 = h1 + c; c = g1 >> 44; g1 &= M44;
    uint64_t g2 = h2 + c - (1ULL << 42);
    c = (g2 >> 63) - 1;             /* all ones if h >= p */
    g0 &= c; g1 &= c; g2 &= c;
    c = ~c;
    h0 = (h0 & c) | g0;
    h1 = (h1 & c) | g1;
    h2 = (h2 & c) | g2;
    uint64_t t0 = le64(p->pad), t1 = le64(p->pad + 8);
    h0 += t0 & M44; c = h0 >> 44; h0 &= M44;
    h1 += (((t0 >> 44) | (t1 << 20)) & M44) + c; c = h1 >> 44; h1 &= M44;
    h2 += ((t1 >> 24) & M42) + c; h2 &= M42;
    putle64(tag, h0 | (h1 << 44));
    putle64(tag + 8, (h1 >> 20) | (h2 << 24));
    secure_zero(p, sizeof *p);
}

void poly1305(const uint8_t key[32], const uint8_t *m, size_t n, uint8_t tag[16])
{
    poly_ctx p;
    poly_init(&p, key);
    poly_update(&p, m, n);
    poly_final(&p, tag);
}

static void chacha_tag(const aead_ctx *c, const uint8_t nonce[12], const uint8_t *aad, size_t alen, const uint8_t *ct,
                       size_t n, uint8_t tag[16])
{
    uint8_t block[64], lens[16];
    static const uint8_t zero[16];
    chacha20_block(c->key, 0, nonce, block);
    poly_ctx p;
    poly_init(&p, block);
    poly_update(&p, aad, alen);
    poly_update(&p, zero, (16 - alen % 16) % 16);
    poly_update(&p, ct, n);
    poly_update(&p, zero, (16 - n % 16) % 16);
    putle64(lens, alen);
    putle64(lens + 8, n);
    poly_update(&p, lens, 16);
    poly_final(&p, tag);
    secure_zero(block, sizeof block);
}

/* ---- the AEAD interface ---- */

void aead_init(aead_ctx *c, int kind, const uint8_t *key, size_t klen)
{
    memset(c, 0, sizeof *c);
    c->kind = kind;
    if (kind == AEAD_CHACHA) {
        memcpy(c->key, key, 32);
        return;
    }
    uint8_t h[16] = { 0 };
    aes_setkey(&c->aes, key, klen);
    aes_encrypt(&c->aes, h, h);
    ghash_table(c, h);
}

void aead_seal(const aead_ctx *c, const uint8_t nonce[12], const void *aad, size_t alen, const uint8_t *in, size_t n,
               uint8_t *out, uint8_t tag[16])
{
    if (c->kind == AEAD_CHACHA) {
        chacha20_xor(c->key, 1, nonce, in, n, out);
        chacha_tag(c, nonce, aad, alen, out, n, tag);
        return;
    }
    uint8_t j0[16], ctr[16];
    memcpy(j0, nonce, 12);
    putbe32(j0 + 12, 1);
    memcpy(ctr, j0, 16);
    gcm_ctr(c, ctr, in, n, out);
    gcm_tag(c, j0, aad, alen, out, n, tag);
}

bool aead_open(const aead_ctx *c, const uint8_t nonce[12], const void *aad, size_t alen, const uint8_t *in, size_t n,
               const uint8_t tag[16], uint8_t *out)
{
    uint8_t want[16];
    if (c->kind == AEAD_CHACHA) chacha_tag(c, nonce, aad, alen, in, n, want);
    else {
        uint8_t j0[16];
        memcpy(j0, nonce, 12);
        putbe32(j0 + 12, 1);
        gcm_tag(c, j0, aad, alen, in, n, want);
    }
    if (!ct_equal(want, tag, 16)) return false;
    if (c->kind == AEAD_CHACHA) chacha20_xor(c->key, 1, nonce, in, n, out);
    else {
        uint8_t ctr[16];
        memcpy(ctr, nonce, 12);
        putbe32(ctr + 12, 1);
        gcm_ctr(c, ctr, in, n, out);
    }
    return true;
}
