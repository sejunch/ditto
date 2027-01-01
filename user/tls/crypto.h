/*
 * crypto.h: the cryptography TLS needs, written for Ditto.
 *
 *   hashes     SHA-256, SHA-384, SHA-512; HMAC, HKDF (RFC 5869) and the
 *              TLS 1.2 PRF (RFC 5246)
 *   ciphers    AES-128/256-GCM (FIPS 197, SP 800-38D),
 *              ChaCha20-Poly1305 (RFC 8439)
 *   keys       X25519 (RFC 7748); P-256 and P-384 (FIPS 186) for ECDH and
 *              ECDSA; RSA signatures, PKCS #1 v1.5 and PSS (RFC 8017)
 *
 * Everything here is plain C with no tables a secret indexes, apart from
 * AES's S-box (see aes.c), and is checked against published test vectors
 * by tools/tlstest.c.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- hashes ---- */

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sha256_ctx;

typedef struct {
    uint64_t h[8];
    uint64_t len;
    uint8_t buf[128];
    size_t n;
} sha512_ctx;

typedef union {
    sha256_ctx s256;
    sha512_ctx s512;
} hash_ctx;

typedef struct hash_alg {
    const char *name;
    size_t len;         /* output bytes */
    size_t block;       /* block bytes (for HMAC) */
    void (*init)(hash_ctx *);
    void (*update)(hash_ctx *, const void *, size_t);
    void (*final)(hash_ctx *, uint8_t *);
} hash_alg;

#define HASH_MAX 64

extern const hash_alg hash_sha256, hash_sha384, hash_sha512;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *p, size_t n);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha384_init(sha512_ctx *c);
void sha512_init(sha512_ctx *c);
void sha512_update(sha512_ctx *c, const void *p, size_t n);
void sha384_final(sha512_ctx *c, uint8_t out[48]);
void sha512_final(sha512_ctx *c, uint8_t out[64]);
void hash(const hash_alg *h, const void *p, size_t n, uint8_t *out);

typedef struct {
    const hash_alg *h;
    hash_ctx inner, outer;
} hmac_ctx;

void hmac_init(hmac_ctx *c, const hash_alg *h, const void *key, size_t klen);
void hmac_update(hmac_ctx *c, const void *p, size_t n);
void hmac_final(hmac_ctx *c, uint8_t *out);
void hmac(const hash_alg *h, const void *key, size_t klen, const void *p, size_t n, uint8_t *out);

void hkdf_extract(const hash_alg *h, const void *salt, size_t slen, const void *ikm, size_t ilen, uint8_t *prk);
void hkdf_expand(const hash_alg *h, const uint8_t *prk, const void *info, size_t ilen, uint8_t *out, size_t olen);
void tls12_prf(const hash_alg *h, const void *secret, size_t slen, const char *label, const void *seed, size_t sdlen,
               uint8_t *out, size_t olen);

/* ---- ciphers ---- */

typedef struct {
    uint32_t rk[60];
    int rounds;
} aes_ctx;

void aes_setkey(aes_ctx *c, const uint8_t *key, size_t klen);
void aes_encrypt(const aes_ctx *c, const uint8_t in[16], uint8_t out[16]);

/* An AEAD (RFC 5116): 12-byte nonce, 16-byte tag. */
typedef struct {
    int kind;                   /* AEAD_AES_GCM or AEAD_CHACHA */
    aes_ctx aes;
    uint64_t hl[16], hh[16];    /* GHASH: multiples of H */
    uint8_t key[32];            /* ChaCha20 */
} aead_ctx;

enum { AEAD_AES_GCM = 1, AEAD_CHACHA = 2 };

void aead_init(aead_ctx *c, int kind, const uint8_t *key, size_t klen);
void aead_seal(const aead_ctx *c, const uint8_t nonce[12], const void *aad, size_t alen, const uint8_t *in, size_t n,
               uint8_t *out, uint8_t tag[16]);
bool aead_open(const aead_ctx *c, const uint8_t nonce[12], const void *aad, size_t alen, const uint8_t *in, size_t n,
               const uint8_t tag[16], uint8_t *out);

void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]);
void poly1305(const uint8_t key[32], const uint8_t *m, size_t n, uint8_t tag[16]);

/* ---- keys ---- */

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/* NIST prime curves */
typedef struct ec_curve ec_curve;
extern const ec_curve ec_p256, ec_p384;
size_t ec_bytes(const ec_curve *c);     /* 32 or 48 */
/* An uncompressed public key (0x04 || x || y) for a random private key. */
bool ec_keygen(const ec_curve *c, uint8_t *priv, uint8_t *pub);
bool ec_public(const ec_curve *c, const uint8_t *priv, uint8_t *pub);
/* x of priv * peer; false if peer is not on the curve. */
bool ec_ecdh(const ec_curve *c, const uint8_t *priv, const uint8_t *peer, size_t plen, uint8_t *x);
/* ECDSA: digest of any length, signature as DER (r, s). */
bool ec_verify(const ec_curve *c, const uint8_t *pub, size_t plen, const uint8_t *digest, size_t dlen,
               const uint8_t *sig, size_t slen);

/* RSA public keys: n and e big-endian.  hash is the hash of the message. */
bool rsa_verify_pkcs1(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, const hash_alg *h,
                      const uint8_t *digest, const uint8_t *sig, size_t slen);
bool rsa_verify_pss(const uint8_t *n, size_t nlen, const uint8_t *e, size_t elen, const hash_alg *h,
                    const uint8_t *digest, const uint8_t *sig, size_t slen);

/* Ed25519 (RFC 8032): the public key of a 32-byte secret seed, a
 * signature of a message, and checking one (ed25519.c). */
void ed25519_public(uint8_t pub[32], const uint8_t seed[32]);
void ed25519_sign(uint8_t sig[64], const void *msg, size_t n, const uint8_t seed[32]);
bool ed25519_verify(const uint8_t sig[64], const void *msg, size_t n, const uint8_t pub[32]);

/* random bytes from the kernel */
void random_bytes(void *p, size_t n);
/* constant time */
bool ct_equal(const void *a, const void *b, size_t n);
void secure_zero(void *p, size_t n);
