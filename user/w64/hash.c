/*
 * hash.c: message digests for Windows programs, through both of
 * Windows' interfaces to them: CryptoAPI's hash objects in advapi32
 * (CryptCreateHash and the rest) and CNG's in bcrypt
 * (BCryptOpenAlgorithmProvider, BCryptCreateHash ...), HMAC included.
 *
 * SHA-256, SHA-384 and SHA-512 are the TLS code's (user/tls/sha2.c);
 * MD5 (RFC 1321) and SHA-1 (FIPS 180-4) are here, for the programs that
 * still ask for them to name or check things rather than to protect
 * them.  There are no keys here: signing fails as having no key.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>

#include "../tls/crypto.h"
#include "w64.h"

/* ---- MD5 ---- */

struct md5 {
    uint32_t h[4];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
};

static uint32_t rol32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static void md5_block(uint32_t h[4], const uint8_t *p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const uint8_t S[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
    uint32_t m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (uint32_t)p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 |
               (uint32_t)p[i * 4 + 3] << 24;
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        uint32_t t = d;
        d = c;
        c = b;
        b = b + rol32(a + f + K[i] + m[g], S[(i >> 4) * 4 + (i & 3)]);
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
}

static void md5_init(struct md5 *c)
{
    static const uint32_t iv[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

/* the 64-byte block feeding MD5 and SHA-1 share */
static void block_update(uint8_t buf[64], size_t *n, uint64_t *len, const uint8_t *p, size_t k, void *h,
                         void (*block)(uint32_t *, const uint8_t *))
{
    *len += k;
    while (k) {
        size_t take = 64 - *n < k ? 64 - *n : k;
        memcpy(buf + *n, p, take);
        *n += take;
        p += take;
        k -= take;
        if (*n == 64) {
            block(h, buf);
            *n = 0;
        }
    }
}

static void md5_update(struct md5 *c, const void *p, size_t k)
{
    block_update(c->buf, &c->n, &c->len, p, k, c->h, md5_block);
}

static void md5_final(struct md5 *c, uint8_t out[16])
{
    uint64_t bits = c->len * 8;
    static const uint8_t pad[64] = {0x80};
    md5_update(c, pad, c->n < 56 ? 56 - c->n : 120 - c->n);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (8 * i));
    md5_update(c, l, 8);
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)(c->h[i / 4] >> (8 * (i % 4)));
}

/* ---- SHA-1 ---- */

struct sha1 {
    uint32_t h[5];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
};

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdc;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6;
        }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol32(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

static void sha1_init(struct sha1 *c)
{
    static const uint32_t iv[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

static void sha1_update(struct sha1 *c, const void *p, size_t k)
{
    block_update(c->buf, &c->n, &c->len, p, k, c->h, sha1_block);
}

static void sha1_final(struct sha1 *c, uint8_t out[20])
{
    uint64_t bits = c->len * 8;
    static const uint8_t pad[64] = {0x80};
    sha1_update(c, pad, c->n < 56 ? 56 - c->n : 120 - c->n);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(c, l, 8);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(c->h[i / 4] >> (24 - 8 * (i % 4)));
}

/* ---- one digest of any of the five ---- */

enum { H_MD5, H_SHA1, H_SHA256, H_SHA384, H_SHA512, H_COUNT };

static const struct {
    const char *name;           /* CNG's name */
    unsigned calg;              /* CryptoAPI's ALG_ID */
    size_t len, block;
} algs[H_COUNT] = {
    {"MD5", 0x8003, 16, 64},
    {"SHA1", 0x8004, 20, 64},
    {"SHA256", 0x800c, 32, 64},
    {"SHA384", 0x800d, 48, 128},
    {"SHA512", 0x800e, 64, 128},
};

struct digest {
    int alg;
    union {
        struct md5 md5;
        struct sha1 sha1;
        sha256_ctx s256;
        sha512_ctx s512;
    } u;
};

static void digest_init(struct digest *d, int alg)
{
    d->alg = alg;
    switch (alg) {
    case H_MD5: md5_init(&d->u.md5); break;
    case H_SHA1: sha1_init(&d->u.sha1); break;
    case H_SHA256: sha256_init(&d->u.s256); break;
    case H_SHA384: sha384_init(&d->u.s512); break;
    default: sha512_init(&d->u.s512); break;
    }
}

static void digest_update(struct digest *d, const void *p, size_t n)
{
    switch (d->alg) {
    case H_MD5: md5_update(&d->u.md5, p, n); break;
    case H_SHA1: sha1_update(&d->u.sha1, p, n); break;
    case H_SHA256: sha256_update(&d->u.s256, p, n); break;
    default: sha512_update(&d->u.s512, p, n); break;
    }
}

static void digest_final(struct digest *d, uint8_t *out)
{
    switch (d->alg) {
    case H_MD5: md5_final(&d->u.md5, out); break;
    case H_SHA1: sha1_final(&d->u.sha1, out); break;
    case H_SHA256: sha256_final(&d->u.s256, out); break;
    case H_SHA384: sha384_final(&d->u.s512, out); break;
    default: sha512_final(&d->u.s512, out); break;
    }
}

/* a digest, keyed (HMAC, RFC 2104) when it has a key; the result is
 * kept once it is finished, as both interfaces let it be read again */
struct whash {
    uint32_t magic;
    int alg, hmac, done;
    struct digest inner;
    uint8_t okey[128];          /* the key XOR opad, for the outer digest */
    uint8_t value[64];
};

#define WHASH_MAGIC 0x48736877u     /* "whsH" */

/* A hash object: its handle is its address, which a 32-bit program keeps
 * in 4 bytes, so for one it is below 4 GiB */
static struct whash *whash_alloc(void)
{
    return w64_low_dibs ? h32_alloc(sizeof(struct whash), 1) : calloc(1, sizeof(struct whash));
}

static struct whash *whash_new(int alg, const uint8_t *key, size_t klen, int hmac)
{
    struct whash *h = whash_alloc();
    if (!h) return NULL;
    h->magic = WHASH_MAGIC;
    h->alg = alg;
    h->hmac = hmac;
    digest_init(&h->inner, alg);
    if (hmac) {
        size_t block = algs[alg].block;
        uint8_t k[128] = {0}, ikey[128];
        if (klen > block) {
            struct digest d;
            digest_init(&d, alg);
            digest_update(&d, key, klen);
            digest_final(&d, k);
        } else if (klen) {
            memcpy(k, key, klen);
        }
        for (size_t i = 0; i < block; i++) {
            ikey[i] = k[i] ^ 0x36;
            h->okey[i] = k[i] ^ 0x5c;
        }
        digest_update(&h->inner, ikey, block);
    }
    return h;
}

static void whash_finish(struct whash *h)
{
    if (h->done) return;
    digest_final(&h->inner, h->value);
    if (h->hmac) {
        struct digest o;
        digest_init(&o, h->alg);
        digest_update(&o, h->okey, algs[h->alg].block);
        digest_update(&o, h->value, algs[h->alg].len);
        digest_final(&o, h->value);
    }
    h->done = 1;
}

static struct whash *whash_get(ULONG_PTR handle)
{
    struct whash *h = (struct whash *)handle;
    return h && h->magic == WHASH_MAGIC ? h : NULL;
}

static void whash_free(struct whash *h)
{
    memset(h, 0, sizeof *h);
    if (w64_low_dibs) h32_free(h);
    else free(h);
}

/* ---- CryptoAPI ---- */

#define NTE_BAD_HASH 0x80090002
#define NTE_BAD_ALGID 0x80090008
#define NTE_BAD_HASH_STATE 0x8009000C
#define NTE_NO_KEY 0x8009000D
#define NTE_BAD_TYPE 0x8009000A
#define NTE_BAD_FLAGS 0x80090009
#define HP_ALGID 1
#define HP_HASHVAL 2
#define HP_HASHSIZE 4

WINAPI BOOL advapi32_CryptCreateHash(ULONG_PTR prov, unsigned calg, ULONG_PTR key, DWORD flags, ULONG_PTR *out)
{
    if (!out) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (key) {                  /* keyed hashes (CALG_HMAC with a key) need keys, which aren't here */
        set_error(NTE_BAD_ALGID);
        return FALSE;
    }
    for (int i = 0; i < H_COUNT; i++)
        if (algs[i].calg == calg) {
            struct whash *h = whash_new(i, NULL, 0, 0);
            if (!h) {
                set_error(ERROR_NOT_ENOUGH_MEMORY);
                return FALSE;
            }
            *out = (ULONG_PTR)h;
            return TRUE;
        }
    set_error(NTE_BAD_ALGID);
    return FALSE;
}

WINAPI BOOL advapi32_CryptHashData(ULONG_PTR handle, const BYTE *data, DWORD n, DWORD flags)
{
    struct whash *h = whash_get(handle);
    if (!h) {
        set_error(NTE_BAD_HASH);
        return FALSE;
    }
    if (h->done) {
        set_error(NTE_BAD_HASH_STATE);
        return FALSE;
    }
    digest_update(&h->inner, data, n);
    return TRUE;
}

static BOOL give(BYTE *buf, DWORD *len, const void *v, DWORD n)
{
    if (!buf) {
        *len = n;
        return TRUE;
    }
    if (*len < n) {
        *len = n;
        set_error(ERROR_MORE_DATA);
        return FALSE;
    }
    memcpy(buf, v, n);
    *len = n;
    return TRUE;
}

WINAPI BOOL advapi32_CryptGetHashParam(ULONG_PTR handle, DWORD param, BYTE *buf, DWORD *len, DWORD flags)
{
    struct whash *h = whash_get(handle);
    if (!h || !len) {
        set_error(h ? ERROR_INVALID_PARAMETER : NTE_BAD_HASH);
        return FALSE;
    }
    DWORD v;
    switch (param) {
    case HP_ALGID:
        v = algs[h->alg].calg;
        return give(buf, len, &v, 4);
    case HP_HASHSIZE:
        v = (DWORD)algs[h->alg].len;
        return give(buf, len, &v, 4);
    case HP_HASHVAL:
        if (buf) whash_finish(h);
        return give(buf, len, h->value, (DWORD)algs[h->alg].len);
    }
    set_error(NTE_BAD_TYPE);
    return FALSE;
}

/* CryptSetHashParam: HP_HASHVAL sets the value to sign, and signing
 * needs keys that aren't here */
WINAPI BOOL advapi32_CryptSetHashParam(ULONG_PTR handle, DWORD param, const BYTE *data, DWORD flags)
{
    struct whash *h = whash_get(handle);
    if (!h) {
        set_error(NTE_BAD_HASH);
        return FALSE;
    }
    if (param == HP_HASHVAL && data) {
        memcpy(h->value, data, algs[h->alg].len);
        h->done = 1;
        return TRUE;
    }
    set_error(NTE_BAD_TYPE);
    return FALSE;
}

WINAPI BOOL advapi32_CryptDuplicateHash(ULONG_PTR handle, DWORD *reserved, DWORD flags, ULONG_PTR *out)
{
    struct whash *h = whash_get(handle);
    if (!h || !out) {
        set_error(h ? ERROR_INVALID_PARAMETER : NTE_BAD_HASH);
        return FALSE;
    }
    struct whash *c = whash_alloc();
    if (!c) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    *c = *h;
    *out = (ULONG_PTR)c;
    return TRUE;
}

WINAPI BOOL advapi32_CryptDestroyHash(ULONG_PTR handle)
{
    struct whash *h = whash_get(handle);
    if (!h) {
        set_error(NTE_BAD_HASH);
        return FALSE;
    }
    whash_free(h);
    return TRUE;
}

WINAPI BOOL advapi32_CryptSignHashW(ULONG_PTR handle, DWORD spec, const WCHAR *desc, DWORD flags, BYTE *sig,
                                    DWORD *len)
{
    set_error(NTE_NO_KEY);
    return FALSE;
}

WINAPI BOOL advapi32_CryptSignHashA(ULONG_PTR handle, DWORD spec, const char *desc, DWORD flags, BYTE *sig,
                                    DWORD *len)
{
    set_error(NTE_NO_KEY);
    return FALSE;
}

/* ---- CNG ---- */

#define STATUS_SUCCESS 0
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#define STATUS_NO_MEMORY ((NTSTATUS)0xC0000017)
#define STATUS_NOT_FOUND ((NTSTATUS)0xC0000225)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define BCRYPT_ALG_HANDLE_HMAC_FLAG 8

/* an algorithm provider: a digest, or the random number generator */
struct balg {
    uint32_t magic;
    int alg;                    /* H_*, or -1 for "RNG" */
    int hmac;
};

#define BALG_MAGIC 0x676c4162u      /* "bAlg" */

static struct balg *balg_get(void *p)
{
    struct balg *a = p;
    return a && a->magic == BALG_MAGIC ? a : NULL;
}

static int wide_is(const WCHAR *w, const char *s)
{
    for (; *s; w++, s++) {
        WCHAR c = *w >= 'a' && *w <= 'z' ? *w - 32 : *w;
        if (c != (WCHAR)*s) return 0;
    }
    return !*w;
}

WINAPI NTSTATUS bcrypt_BCryptOpenAlgorithmProvider(void **out, const WCHAR *name, const WCHAR *impl, ULONG flags)
{
    if (!out || !name) return STATUS_INVALID_PARAMETER;
    int alg = -2;
    if (wide_is(name, "RNG")) alg = -1;
    for (int i = 0; i < H_COUNT; i++)
        if (wide_is(name, algs[i].name)) alg = i;
    if (alg == -2) return STATUS_NOT_FOUND;
    struct balg *a = calloc(1, sizeof *a);
    if (!a) return STATUS_NO_MEMORY;
    a->magic = BALG_MAGIC;
    a->alg = alg;
    a->hmac = alg >= 0 && (flags & BCRYPT_ALG_HANDLE_HMAC_FLAG);
    *out = a;
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptCloseAlgorithmProvider(void *p, ULONG flags)
{
    struct balg *a = balg_get(p);
    if (!a) return STATUS_INVALID_HANDLE;
    a->magic = 0;
    free(a);
    return STATUS_SUCCESS;
}

static NTSTATUS put_prop(uint8_t *out, ULONG cap, ULONG *got, const void *v, ULONG n)
{
    if (got) *got = n;
    if (!out) return STATUS_SUCCESS;
    if (cap < n) return STATUS_BUFFER_TOO_SMALL;
    memcpy(out, v, n);
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptGetProperty(void *obj, const WCHAR *prop, uint8_t *out, ULONG cap, ULONG *got,
                                         ULONG flags)
{
    if (!prop) return STATUS_INVALID_PARAMETER;
    struct balg *a = balg_get(obj);
    struct whash *h = a ? NULL : whash_get((ULONG_PTR)obj);
    int alg = a ? a->alg : h ? h->alg : -2;
    if (alg == -2) return STATUS_INVALID_HANDLE;
    DWORD v;
    if (wide_is(prop, "OBJECTLENGTH") && alg >= 0) {
        v = sizeof(struct whash);
        return put_prop(out, cap, got, &v, 4);
    }
    if (wide_is(prop, "HASHDIGESTLENGTH") && alg >= 0) {
        v = (DWORD)algs[alg].len;
        return put_prop(out, cap, got, &v, 4);
    }
    if (wide_is(prop, "HASHBLOCKLENGTH") && alg >= 0) {
        v = (DWORD)algs[alg].block;
        return put_prop(out, cap, got, &v, 4);
    }
    if (wide_is(prop, "ALGORITHMNAME")) {
        const char *s = alg >= 0 ? algs[alg].name : "RNG";
        WCHAR w[8];
        ULONG n = 0;
        while (s[n]) {
            w[n] = (WCHAR)s[n];
            n++;
        }
        w[n++] = 0;
        return put_prop(out, cap, got, w, n * 2);
    }
    return STATUS_NOT_SUPPORTED;
}

WINAPI NTSTATUS bcrypt_BCryptSetProperty(void *obj, const WCHAR *prop, uint8_t *in, ULONG n, ULONG flags)
{
    return STATUS_NOT_SUPPORTED;
}

/* BCryptCreateHash: the object buffer a program may pass is not needed,
 * as the hash is allocated here */
WINAPI NTSTATUS bcrypt_BCryptCreateHash(void *p, void **out, uint8_t *objbuf, ULONG objlen, const uint8_t *secret,
                                        ULONG slen, ULONG flags)
{
    struct balg *a = balg_get(p);
    if (!a || a->alg < 0) return STATUS_INVALID_HANDLE;
    if (!out) return STATUS_INVALID_PARAMETER;
    struct whash *h = whash_new(a->alg, secret, secret ? slen : 0, a->hmac);
    if (!h) return STATUS_NO_MEMORY;
    *out = h;
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptHashData(void *p, const uint8_t *in, ULONG n, ULONG flags)
{
    struct whash *h = whash_get((ULONG_PTR)p);
    if (!h) return STATUS_INVALID_HANDLE;
    if (h->done) return STATUS_INVALID_PARAMETER;
    digest_update(&h->inner, in, n);
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptFinishHash(void *p, uint8_t *out, ULONG n, ULONG flags)
{
    struct whash *h = whash_get((ULONG_PTR)p);
    if (!h) return STATUS_INVALID_HANDLE;
    if (!out || n != algs[h->alg].len) return STATUS_INVALID_PARAMETER;
    whash_finish(h);
    memcpy(out, h->value, n);
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptDuplicateHash(void *p, void **out, uint8_t *objbuf, ULONG objlen, ULONG flags)
{
    struct whash *h = whash_get((ULONG_PTR)p);
    if (!h) return STATUS_INVALID_HANDLE;
    if (!out) return STATUS_INVALID_PARAMETER;
    struct whash *c = whash_alloc();
    if (!c) return STATUS_NO_MEMORY;
    *c = *h;
    *out = c;
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptDestroyHash(void *p)
{
    struct whash *h = whash_get((ULONG_PTR)p);
    if (!h) return STATUS_INVALID_HANDLE;
    whash_free(h);
    return STATUS_SUCCESS;
}

WINAPI NTSTATUS bcrypt_BCryptHash(void *p, const uint8_t *secret, ULONG slen, const uint8_t *in, ULONG n, uint8_t *out,
                                  ULONG outlen)
{
    void *h;
    NTSTATUS r = bcrypt_BCryptCreateHash(p, &h, NULL, 0, secret, slen, 0);
    if (r) return r;
    r = bcrypt_BCryptHashData(h, in, n, 0);
    if (!r) r = bcrypt_BCryptFinishHash(h, out, outlen, 0);
    bcrypt_BCryptDestroyHash(h);
    return r;
}
