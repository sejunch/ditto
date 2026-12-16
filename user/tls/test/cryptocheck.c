/*
 * cryptocheck: runs one primitive per input line, for tools/tlstest.py to
 * compare with Python's cryptography package.  Arguments and results are
 * hex ("-" for empty).
 *
 *   hash ALG DATA                      digest
 *   hmac ALG KEY DATA                  tag
 *   hkdf ALG SALT IKM INFO LEN         okm
 *   prf ALG SECRET LABEL SEED LEN      TLS 1.2 PRF output (LABEL as hex)
 *   seal gcm|chacha KEY NONCE AAD PT   ciphertext || tag
 *   open gcm|chacha KEY NONCE AAD CT   plaintext, or "bad"
 *   x25519 SCALAR POINT                shared
 *   ecpub p256|p384 PRIV               uncompressed public key
 *   ecdh p256|p384 PRIV PEER           x, or "bad"
 *   ecverify p256|p384 PUB DIGEST SIG  1 or 0
 *   rsa pkcs1|pss ALG N E DIGEST SIG   1 or 0
 *
 * SPDX-License-Identifier: MIT
 */
#include "../crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t unhex(const char *s, uint8_t *out)
{
    if (!strcmp(s, "-")) return 0;
    size_t n = strlen(s) / 2;
    for (size_t i = 0; i < n; i++) sscanf(s + 2 * i, "%2hhx", &out[i]);
    return n;
}

static void hexout(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
}

static const hash_alg *alg(const char *s)
{
    return !strcmp(s, "sha256") ? &hash_sha256 : !strcmp(s, "sha384") ? &hash_sha384 : &hash_sha512;
}

static const ec_curve *curve(const char *s) { return !strcmp(s, "p256") ? &ec_p256 : &ec_p384; }

int main(void)
{
    static char line[1 << 20];
    static uint8_t a[1 << 17], b[1 << 17], c[1 << 17], d[1 << 17], out[1 << 17];
    while (fgets(line, sizeof line, stdin)) {
        char *argv[8] = { 0 };
        int argc = 0;
        for (char *t = strtok(line, " \n"); t && argc < 8; t = strtok(NULL, " \n")) argv[argc++] = t;
        if (!argc) continue;
        const char *cmd = argv[0];
        if (!strcmp(cmd, "hash")) {
            size_t n = unhex(argv[2], a);
            const hash_alg *h = alg(argv[1]);
            hash(h, a, n, out);
            hexout(out, h->len);
        } else if (!strcmp(cmd, "hmac")) {
            const hash_alg *h = alg(argv[1]);
            size_t kl = unhex(argv[2], a), n = unhex(argv[3], b);
            hmac(h, a, kl, b, n, out);
            hexout(out, h->len);
        } else if (!strcmp(cmd, "hkdf")) {
            const hash_alg *h = alg(argv[1]);
            size_t sl = unhex(argv[2], a), il = unhex(argv[3], b), nl = unhex(argv[4], c);
            size_t len = atoi(argv[5]);
            uint8_t prk[HASH_MAX];
            hkdf_extract(h, a, sl, b, il, prk);
            hkdf_expand(h, prk, c, nl, out, len);
            hexout(out, len);
        } else if (!strcmp(cmd, "prf")) {
            const hash_alg *h = alg(argv[1]);
            size_t sl = unhex(argv[2], a), ll = unhex(argv[3], b), dl = unhex(argv[4], c);
            b[ll] = 0;
            size_t len = atoi(argv[5]);
            tls12_prf(h, a, sl, (char *)b, c, dl, out, len);
            hexout(out, len);
        } else if (!strcmp(cmd, "seal") || !strcmp(cmd, "open")) {
            int kind = !strcmp(argv[1], "gcm") ? AEAD_AES_GCM : AEAD_CHACHA;
            uint8_t key[32], nonce[12];
            size_t kl = unhex(argv[2], key);
            unhex(argv[3], nonce);
            size_t al = unhex(argv[4], a), n = unhex(argv[5], b);
            aead_ctx ctx;
            aead_init(&ctx, kind, key, kl);
            if (!strcmp(cmd, "seal")) {
                aead_seal(&ctx, nonce, a, al, b, n, out, out + n);
                hexout(out, n + 16);
            } else if (n < 16 || !aead_open(&ctx, nonce, a, al, b, n - 16, b + n - 16, out)) {
                printf("bad\n");
            } else {
                hexout(out, n - 16);
            }
        } else if (!strcmp(cmd, "x25519")) {
            unhex(argv[1], a);
            unhex(argv[2], b);
            x25519(out, a, b);
            hexout(out, 32);
        } else if (!strcmp(cmd, "ecpub")) {
            const ec_curve *ec = curve(argv[1]);
            unhex(argv[2], a);
            if (!ec_public(ec, a, out)) printf("bad\n");
            else hexout(out, 2 * ec_bytes(ec) + 1);
        } else if (!strcmp(cmd, "ecdh")) {
            const ec_curve *ec = curve(argv[1]);
            unhex(argv[2], a);
            size_t pl = unhex(argv[3], b);
            if (!ec_ecdh(ec, a, b, pl, out)) printf("bad\n");
            else hexout(out, ec_bytes(ec));
        } else if (!strcmp(cmd, "ecverify")) {
            const ec_curve *ec = curve(argv[1]);
            size_t pl = unhex(argv[2], a), dl = unhex(argv[3], b), sl = unhex(argv[4], c);
            printf("%d\n", ec_verify(ec, a, pl, b, dl, c, sl));
        } else if (!strcmp(cmd, "rsa")) {
            const hash_alg *h = alg(argv[2]);
            size_t nl = unhex(argv[3], a), el = unhex(argv[4], b);
            unhex(argv[5], c);
            size_t sl = unhex(argv[6], d);
            bool ok = !strcmp(argv[1], "pss") ? rsa_verify_pss(a, nl, b, el, h, c, d, sl)
                                              : rsa_verify_pkcs1(a, nl, b, el, h, c, d, sl);
            printf("%d\n", ok);
        } else {
            printf("?\n");
        }
        fflush(stdout);
    }
    return 0;
}
