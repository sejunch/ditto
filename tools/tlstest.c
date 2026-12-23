/*
 * tlstest: Ditto's TLS, from the cryptography up.
 *
 *   tlstest crypto CRYPTOCHECK
 *       Each primitive in user/tls against OpenSSL's libcrypto, on random
 *       inputs of many lengths (and the edge cases that catch carries):
 *       SHA-2, HMAC, HKDF, the TLS 1.2 PRF, AES-GCM and ChaCha20-Poly1305
 *       (sealing, opening, and refusing a changed byte), X25519, P-256 and
 *       P-384 keys, ECDH and ECDSA, and RSA signatures (PKCS #1 v1.5 and
 *       PSS, 1024 to 4096 bits, wrong ones refused).
 *
 *   tlstest client TLSCLIENT
 *       The TLS client (user/tls/tls.c, through user/tls/test/tlsclient.c)
 *       against OpenSSL's s_server and against small fake servers: TLS 1.3
 *       and 1.2, every cipher suite, X25519, P-256 and P-384 (the last two
 *       through a HelloRetryRequest), RSA, ECDSA P-256 and P-384 keys, a
 *       chain through an intermediate, ALPN, a server that asks for a
 *       client certificate, KeyUpdate, a megabyte of data; and the
 *       refusals: wrong host name, expired certificate, missing
 *       intermediate, unknown root, a changed byte on the wire, a
 *       downgrade, an old TLS version, and 150 garbled answers.
 *
 *   tlstest vm KERNEL INITRD
 *       Ditto on QEMU's user network, against HTTPS servers on the build
 *       machine (OpenSSL's libssl) with a test root: fetch https:// (TLS 1.3
 *       and 1.2, a megabyte, chunked, a redirect from http to https, a name
 *       from /etc/hosts), tls -n and tls as a pipe, the refusals (Mozilla's
 *       roots do not know the test root, wrong name, expired, -k), and
 *       ditto-rr replaying a recorded HTTPS download after the server is
 *       gone.
 *
 * The test certificates are made here with libcrypto; the servers of the
 * client part are the openssl command's s_server.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

static int passed, failed;

static void check(const char *name, bool ok, const char *detail)
{
    if (ok) {
        passed++;
        return;
    }
    failed++;
    char *line = xasprintf("  FAIL %s %s", name, detail ? detail : "");
    /* at most 600 characters, as the line was cut before */
    size_t chars = 0, i = 0;
    for (; line[i] && chars < 600; i++) chars += ((uint8_t)line[i] & 0xC0) != 0x80;
    while (line[i] && ((uint8_t)line[i] & 0xC0) == 0x80) i++;
    line[i] = 0;
    printf("%s\n", line);
    free(line);
}

/* ---- inputs: random, but the same every run ---- */

static uint64_t rng_state;

static uint64_t rng_next(void)
{
    uint64_t z = (rng_state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static size_t randrange(size_t n) { return n ? rng_next() % n : 0; }

static uint8_t *randbytes(size_t n)
{
    uint8_t *p = xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) p[i] = rng_next();
    return p;
}

static int choice(const int *v, size_t n) { return v[randrange(n)]; }

/* ---- the program under test, one line in, one line out ---- */

struct prog {
    pid_t pid;
    FILE *in, *out;
};

static void prog_start(struct prog *p, const char *path)
{
    int a[2], b[2];
    if (pipe(a) || pipe(b)) die_errno("pipe");
    fflush(NULL);
    p->pid = fork();
    if (p->pid < 0) die_errno("fork");
    if (!p->pid) {
        dup2(a[0], 0);
        dup2(b[1], 1);
        close(a[0]), close(a[1]), close(b[0]), close(b[1]);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    close(a[0]);
    close(b[1]);
    p->in = fdopen(a[1], "w");
    p->out = fdopen(b[0], "r");
}

/* one argument of a line: bytes as hex ("-" when empty) */
struct arg {
    const uint8_t *p;
    size_t n;
    const char *s;              /* a word instead */
};

#define B(p, n) ((struct arg){(p), (n), NULL})
#define S(s) ((struct arg){NULL, 0, (s)})

static char *hex(const uint8_t *p, size_t n)
{
    char *s = xmalloc(2 * n + 1);
    for (size_t i = 0; i < n; i++) sprintf(s + 2 * i, "%02x", p[i]);
    s[2 * n] = 0;
    return s;
}

static char *call(struct prog *p, int n, const struct arg *a)
{
    for (int i = 0; i < n; i++) {
        if (i) fputc(' ', p->in);
        if (a[i].s) {
            fputs(a[i].s, p->in);
        } else if (!a[i].n) {
            fputc('-', p->in);
        } else {
            for (size_t k = 0; k < a[i].n; k++) fprintf(p->in, "%02x", a[i].p[k]);
        }
    }
    fputc('\n', p->in);
    fflush(p->in);
    static char *line;
    static size_t cap;
    if (getline(&line, &cap, p->out) < 0) return "";
    return rstrip(line);
}

#define RUN(...) call(&prog, sizeof((struct arg[]){__VA_ARGS__}) / sizeof(struct arg), (struct arg[]){__VA_ARGS__})

static bool is_hex_of(const char *got, const uint8_t *p, size_t n)
{
    char *h = hex(p, n);
    bool ok = !strcmp(got, h);
    free(h);
    return ok;
}

static void ossl_die(const char *what)
{
    ERR_print_errors_fp(stderr);
    die("OpenSSL: %s failed", what);
}

static const EVP_MD *md_of(const char *a)
{
    return !strcmp(a, "sha256") ? EVP_sha256() : !strcmp(a, "sha384") ? EVP_sha384() : EVP_sha512();
}

/* ---- the reference: libcrypto ---- */

static size_t ref_hmac(const EVP_MD *md, const uint8_t *k, size_t kl, const uint8_t *d, size_t n, uint8_t *out)
{
    static const uint8_t none[1];
    unsigned len = 0;
    if (!HMAC(md, kl ? k : none, kl, n ? d : none, n, out, &len)) ossl_die("HMAC");
    return len;
}

static void ref_hkdf(const EVP_MD *md, const uint8_t *salt, size_t sl, const uint8_t *ikm, size_t il,
                     const uint8_t *info, size_t nl, uint8_t *out, size_t len)
{
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, NULL);
    if (!c || EVP_PKEY_derive_init(c) <= 0 || EVP_PKEY_CTX_set_hkdf_md(c, md) <= 0 ||
        (sl && EVP_PKEY_CTX_set1_hkdf_salt(c, salt, sl) <= 0) || EVP_PKEY_CTX_set1_hkdf_key(c, ikm, il) <= 0 ||
        (nl && EVP_PKEY_CTX_add1_hkdf_info(c, info, nl) <= 0) || EVP_PKEY_derive(c, out, &len) <= 0)
        ossl_die("HKDF");
    EVP_PKEY_CTX_free(c);
}

/* the TLS 1.2 PRF, P_hash as RFC 5246 has it */
static void p_hash(const EVP_MD *md, const uint8_t *secret, size_t sl, const uint8_t *seed, size_t dl, uint8_t *out,
                   size_t n)
{
    uint8_t a[64], t[64], buf[64 + 256];
    size_t al = ref_hmac(md, secret, sl, seed, dl, a), got = 0;
    while (got < n) {
        memcpy(buf, a, al);
        memcpy(buf + al, seed, dl);
        size_t tl = ref_hmac(md, secret, sl, buf, al + dl, t);
        memcpy(out + got, t, n - got < tl ? n - got : tl);
        got += tl;
        al = ref_hmac(md, secret, sl, a, al, a);
    }
}

static size_t ref_seal(bool gcm, const uint8_t *key, size_t kl, const uint8_t *nonce, const uint8_t *aad, size_t al,
                       const uint8_t *pt, size_t n, uint8_t *out)
{
    const EVP_CIPHER *c = !gcm ? EVP_chacha20_poly1305() : kl == 16 ? EVP_aes_128_gcm() : EVP_aes_256_gcm();
    EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
    int len = 0, fin = 0;
    if (!EVP_EncryptInit_ex(x, c, NULL, NULL, NULL) || !EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) ||
        !EVP_EncryptInit_ex(x, NULL, NULL, key, nonce) || (al && !EVP_EncryptUpdate(x, NULL, &len, aad, al)) ||
        (n && !EVP_EncryptUpdate(x, out, &len, pt, n)) || !EVP_EncryptFinal_ex(x, out + (n ? len : 0), &fin) ||
        !EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_GET_TAG, 16, out + n))
        ossl_die("AEAD");
    EVP_CIPHER_CTX_free(x);
    return n + 16;
}

static size_t raw_key(EVP_PKEY *k, bool priv, uint8_t *out)
{
    size_t n = 64;
    if ((priv ? EVP_PKEY_get_raw_private_key(k, out, &n) : EVP_PKEY_get_raw_public_key(k, out, &n)) <= 0)
        ossl_die("raw key");
    return n;
}

static size_t derive(EVP_PKEY *k, EVP_PKEY *peer, uint8_t *out)
{
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(k, NULL);
    size_t n = 0;
    if (!c || EVP_PKEY_derive_init(c) <= 0 || EVP_PKEY_derive_set_peer(c, peer) <= 0 || EVP_PKEY_derive(c, NULL, &n) <= 0 ||
        EVP_PKEY_derive(c, out, &n) <= 0)
        ossl_die("derive");
    EVP_PKEY_CTX_free(c);
    return n;
}

static size_t ec_pub(EVP_PKEY *k, uint8_t *out)
{
    size_t n = 0;
    if (EVP_PKEY_get_octet_string_param(k, OSSL_PKEY_PARAM_PUB_KEY, out, 133, &n) <= 0) ossl_die("EC public key");
    return n;
}

static void bn_param(EVP_PKEY *k, const char *name, uint8_t *out, size_t n)
{
    BIGNUM *bn = NULL;
    if (EVP_PKEY_get_bn_param(k, name, &bn) <= 0 || BN_bn2binpad(bn, out, n) < 0) ossl_die(name);
    BN_free(bn);
}

/* a signature of msg with the hash md: RSA with padding (0: ECDSA) and salt */
#define PAD_PKCS1 1
#define PAD_PSS 2
static uint8_t *sign(EVP_PKEY *k, const EVP_MD *md, int pad, int salt, const uint8_t *msg, size_t n, size_t *sl)
{
    EVP_MD_CTX *mc = EVP_MD_CTX_new();
    EVP_PKEY_CTX *pc = NULL;
    static const uint8_t none[1];
    if (!EVP_DigestSignInit(mc, &pc, md, NULL, k)) ossl_die("sign");
    if (pad == PAD_PKCS1 && EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PADDING) <= 0) ossl_die("PKCS #1");
    if (pad == PAD_PSS && (EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PSS_PADDING) <= 0 ||
                           EVP_PKEY_CTX_set_rsa_pss_saltlen(pc, salt) <= 0 || EVP_PKEY_CTX_set_rsa_mgf1_md(pc, md) <= 0))
        ossl_die("PSS");
    if (!EVP_DigestSign(mc, NULL, sl, n ? msg : none, n)) ossl_die("sign");
    uint8_t *s = xmalloc(*sl);
    if (!EVP_DigestSign(mc, s, sl, n ? msg : none, n)) ossl_die("sign");
    EVP_MD_CTX_free(mc);
    return s;
}

static size_t digest(const EVP_MD *md, const uint8_t *p, size_t n, uint8_t *out)
{
    unsigned len = 0;
    static const uint8_t none[1];
    if (!EVP_Digest(n ? p : none, n, out, &len, md, NULL)) ossl_die("digest");
    return len;
}

static EVP_PKEY *rsa_key(int bits, unsigned e)
{
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
    BIGNUM *be = BN_new();
    EVP_PKEY *k = NULL;
    BN_set_word(be, e);
    if (!c || EVP_PKEY_keygen_init(c) <= 0 || EVP_PKEY_CTX_set_rsa_keygen_bits(c, bits) <= 0 ||
        EVP_PKEY_CTX_set1_rsa_keygen_pubexp(c, be) <= 0 || EVP_PKEY_generate(c, &k) <= 0)
        ossl_die("RSA key");
    BN_free(be);
    EVP_PKEY_CTX_free(c);
    return k;
}

static void crypto(const char *path)
{
    rng_state = 1217;
    struct prog prog;
    prog_start(&prog, path);
    static const size_t lens[] = {0, 1, 15, 16, 17, 55, 56, 63, 64, 65, 111, 112, 127, 128, 129, 1000, 4096 + 3};
    const size_t nlens = sizeof lens / sizeof lens[0];
    static const char *const algs[] = {"sha256", "sha384", "sha512"};
    uint8_t out[1 << 13];

    printf("hashes, HMAC, HKDF, PRF\n");
    bool ok = true;
    for (int a = 0; a < 3; a++)
        for (size_t i = 0; i < nlens; i++) {
            uint8_t *d = randbytes(lens[i]);
            size_t n = digest(md_of(algs[a]), d, lens[i], out);
            ok &= is_hex_of(RUN(S("hash"), S(algs[a]), B(d, lens[i])), out, n);
            free(d);
        }
    check("sha2", ok, NULL);
    ok = true;
    static const size_t kls[] = {0, 16, 64, 128, 200};
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < 5; i++) {
            uint8_t *k = randbytes(kls[i]);
            size_t dl = randrange(300);
            uint8_t *d = randbytes(dl);
            size_t n = ref_hmac(md_of(algs[a]), k, kls[i], d, dl, out);
            ok &= is_hex_of(RUN(S("hmac"), S(algs[a]), B(k, kls[i]), B(d, dl)), out, n);
            free(k), free(d);
        }
    check("hmac", ok, NULL);
    ok = true;
    static const int salts[] = {0, 13, 32}, hlens[] = {1, 32, 48, 100, 255};
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < 5; i++) {
            size_t sl = choice(salts, 3);
            uint8_t *salt = randbytes(sl), *ikm = randbytes(22);
            size_t nl = randrange(40);
            uint8_t *info = randbytes(nl);
            ref_hkdf(md_of(algs[a]), salt, sl, ikm, 22, info, nl, out, hlens[i]);
            char len[16];
            snprintf(len, sizeof len, "%d", hlens[i]);
            ok &= is_hex_of(RUN(S("hkdf"), S(algs[a]), B(salt, sl), B(ikm, 22), B(info, nl), S(len)), out, hlens[i]);
            free(salt), free(ikm), free(info);
        }
    check("hkdf", ok, NULL);
    ok = true;
    static const int prf_lens[] = {12, 48, 104, 200};
    for (int a = 0; a < 2; a++)
        for (int i = 0; i < 4; i++) {
            uint8_t *s = randbytes(48), *seed = randbytes(64), ls[13 + 64];
            memcpy(ls, "key expansion", 13);
            memcpy(ls + 13, seed, 64);
            p_hash(md_of(algs[a]), s, 48, ls, 13 + 64, out, prf_lens[i]);
            char len[16];
            snprintf(len, sizeof len, "%d", prf_lens[i]);
            ok &= is_hex_of(RUN(S("prf"), S(algs[a]), B(s, 48), B((const uint8_t *)"key expansion", 13), B(seed, 64),
                                S(len)),
                            out, prf_lens[i]);
            free(s), free(seed);
        }
    check("tls12_prf", ok, NULL);

    printf("AEADs\n");
    static const int aads[] = {0, 5, 13, 16, 40};
    for (int kind = 0; kind < 2; kind++) {
        bool gcm = kind == 0, bad = true;
        const char *name = gcm ? "gcm" : "chacha";
        ok = true;
        static const size_t gcm_kls[] = {16, 32}, chacha_kls[] = {32};
        const size_t *kl = gcm ? gcm_kls : chacha_kls;
        for (int ki = 0; ki < (gcm ? 2 : 1); ki++)
            for (size_t i = 0; i < nlens; i++) {
                size_t al = choice(aads, 5), n = lens[i];
                uint8_t *key = randbytes(kl[ki]), *nonce = randbytes(12), *aad = randbytes(al), *pt = randbytes(n);
                size_t cl = ref_seal(gcm, key, kl[ki], nonce, aad, al, pt, n, out);
                ok &= is_hex_of(RUN(S("seal"), S(name), B(key, kl[ki]), B(nonce, 12), B(aad, al), B(pt, n)), out, cl);
                ok &= is_hex_of(RUN(S("open"), S(name), B(key, kl[ki]), B(nonce, 12), B(aad, al), B(out, cl)), pt, n);
                out[randrange(cl)] ^= 1 << randrange(8);
                bad &= !strcmp(RUN(S("open"), S(name), B(key, kl[ki]), B(nonce, 12), B(aad, al), B(out, cl)), "bad");
                free(key), free(nonce), free(aad), free(pt);
            }
        char *c1 = xasprintf("%s_seal_open", name), *c2 = xasprintf("%s_refuses_changes", name);
        check(c1, ok, NULL);
        check(c2, bad, NULL);
        free(c1), free(c2);
    }

    printf("X25519\n");
    ok = true;
    /* RFC 7748 section 5.2 */
    {
        uint8_t k[32], u[32];
        static const char ks[] = "a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4",
                          us[] = "e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c";
        for (int i = 0; i < 32; i++) sscanf(ks + 2 * i, "%2hhx", &k[i]), sscanf(us + 2 * i, "%2hhx", &u[i]);
        ok &= !strcmp(RUN(S("x25519"), B(k, 32), B(u, 32)),
                      "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    }
    for (int i = 0; i < 40; i++) {
        EVP_PKEY *k1 = EVP_PKEY_Q_keygen(NULL, NULL, "X25519"), *k2 = EVP_PKEY_Q_keygen(NULL, NULL, "X25519");
        if (!k1 || !k2) ossl_die("X25519 key");
        uint8_t raw1[64], pub2[64];
        size_t rl = raw_key(k1, true, raw1), pl = raw_key(k2, false, pub2), n = derive(k1, k2, out);
        ok &= is_hex_of(RUN(S("x25519"), B(raw1, rl), B(pub2, pl)), out, n);
        EVP_PKEY_free(k1), EVP_PKEY_free(k2);
    }
    /* a point with the top bit set, and p + small (non-canonical) */
    {
        uint8_t *pt = randbytes(32), *k = randbytes(32), pt2[32];
        pt[31] |= 0x80;
        memcpy(pt2, pt, 32);
        pt2[31] &= 0x7f;
        char *a = xstrdup(RUN(S("x25519"), B(k, 32), B(pt, 32)));
        ok &= !strcmp(a, RUN(S("x25519"), B(k, 32), B(pt2, 32)));
        free(a), free(pt), free(k);
    }
    check("x25519", ok, NULL);

    printf("P-256, P-384\n");
    for (int c = 0; c < 2; c++) {
        const char *name = c ? "p384" : "p256", *group = c ? "P-384" : "P-256";
        const EVP_MD *h = c ? EVP_sha384() : EVP_sha256();
        size_t nb = c ? 48 : 32;
        bool okp = true, okdh = true, okv = true, refuse = true;
        uint8_t priv[48], pub[133], opub[133];
        size_t publ = 0, opubl = 0;
        for (int i = 0; i < 25; i++) {
            EVP_PKEY *k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", group), *other = EVP_PKEY_Q_keygen(NULL, NULL, "EC", group);
            if (!k || !other) ossl_die("EC key");
            bn_param(k, OSSL_PKEY_PARAM_PRIV_KEY, priv, nb);
            publ = ec_pub(k, pub);
            okp &= is_hex_of(RUN(S("ecpub"), S(name), B(priv, nb)), pub, publ);
            opubl = ec_pub(other, opub);
            size_t n = derive(k, other, out);
            okdh &= is_hex_of(RUN(S("ecdh"), S(name), B(priv, nb), B(opub, opubl)), out, n);
            size_t ml = randrange(200), sl, dl;
            uint8_t *msg = randbytes(ml), dg[64];
            uint8_t *sig = sign(k, h, 0, 0, msg, ml, &sl);
            dl = digest(h, msg, ml, dg);
            okv &= !strcmp(RUN(S("ecverify"), S(name), B(pub, publ), B(dg, dl), B(sig, sl)), "1");
            /* a SHA-256 digest on P-384 and a SHA-512 one on P-256 (truncated) */
            const EVP_MD *h2s[2] = {EVP_sha256(), EVP_sha512()};
            for (int j = 0; j < 2; j++) {
                size_t s2l;
                uint8_t *s2 = sign(k, h2s[j], 0, 0, msg, ml, &s2l), d2[64];
                size_t d2l = digest(h2s[j], msg, ml, d2);
                okv &= !strcmp(RUN(S("ecverify"), S(name), B(pub, publ), B(d2, d2l), B(s2, s2l)), "1");
                free(s2);
            }
            uint8_t wrong[64];
            memcpy(wrong, dg, dl);
            wrong[0] ^= 1;
            refuse &= !strcmp(RUN(S("ecverify"), S(name), B(pub, publ), B(wrong, dl), B(sig, sl)), "0");
            refuse &= !strcmp(RUN(S("ecverify"), S(name), B(opub, opubl), B(dg, dl), B(sig, sl)), "0");
            free(msg), free(sig);
            EVP_PKEY_free(k), EVP_PKEY_free(other);
        }
        /* a point not on the curve */
        uint8_t badpt[133];
        memcpy(badpt, opub, opubl);
        badpt[opubl - 1] ^= 1;
        refuse &= !strcmp(RUN(S("ecdh"), S(name), B(priv, nb), B(badpt, opubl)), "bad");
        uint8_t zero[97] = {4};
        refuse &= !strcmp(RUN(S("ecdh"), S(name), B(priv, nb), B(zero, 1 + 2 * nb)), "bad");
        char *n1 = xasprintf("%s_public_keys", name), *n2 = xasprintf("%s_ecdh", name), *n3 = xasprintf("%s_ecdsa", name),
             *n4 = xasprintf("%s_refuses_bad", name);
        check(n1, okp, NULL);
        check(n2, okdh, NULL);
        check(n3, okv, NULL);
        check(n4, refuse, NULL);
        free(n1), free(n2), free(n3), free(n4);
    }

    printf("RSA\n");
    ok = true;
    bool refuse = true;
    static const int bitss[] = {1024, 2048, 3072, 4096};
    for (int b = 0; b < 4; b++) {
        int bits = bitss[b];
        EVP_PKEY *k = rsa_key(bits, bits != 3072 ? 65537 : 3);
        uint8_t n[512], e[3];
        bn_param(k, OSSL_PKEY_PARAM_RSA_N, n, bits / 8);
        bn_param(k, OSSL_PKEY_PARAM_RSA_E, e, 3);
        for (int a = 0; a < 3; a++) {
            const EVP_MD *md = md_of(algs[a]);
            uint8_t *msg = randbytes(100), dg[64];
            size_t dl = digest(md, msg, 100, dg), l1, l2, l3;
            uint8_t *s1 = sign(k, md, PAD_PKCS1, 0, msg, 100, &l1);
            ok &= !strcmp(RUN(S("rsa"), S("pkcs1"), S(algs[a]), B(n, bits / 8), B(e, 3), B(dg, dl), B(s1, l1)), "1");
            if (bits >= 2048 || a != 2) {
                uint8_t *s2 = sign(k, md, PAD_PSS, RSA_PSS_SALTLEN_DIGEST, msg, 100, &l2);
                ok &= !strcmp(RUN(S("rsa"), S("pss"), S(algs[a]), B(n, bits / 8), B(e, 3), B(dg, dl), B(s2, l2)), "1");
                uint8_t *s3 = sign(k, md, PAD_PSS, 0, msg, 100, &l3);
                ok &= !strcmp(RUN(S("rsa"), S("pss"), S(algs[a]), B(n, bits / 8), B(e, 3), B(dg, dl), B(s3, l3)), "1");
                refuse &=
                    !strcmp(RUN(S("rsa"), S("pkcs1"), S(algs[a]), B(n, bits / 8), B(e, 3), B(dg, dl), B(s2, l2)), "0");
                free(s2), free(s3);
            }
            uint8_t wrong[64];
            memcpy(wrong, dg, dl);
            wrong[dl - 1] ^= 1;
            refuse &= !strcmp(RUN(S("rsa"), S("pkcs1"), S(algs[a]), B(n, bits / 8), B(e, 3), B(wrong, dl), B(s1, l1)), "0");
            free(msg), free(s1);
        }
        EVP_PKEY_free(k);
    }
    /* a modulus with a bit count that is 1 mod 8 (emLen one byte short);
       key generation only makes even sizes, so the primes are found here */
    {
        BN_CTX *bc = BN_CTX_new();
        BIGNUM *p = BN_new(), *q = BN_new(), *nn = BN_new(), *e = BN_new(), *d = BN_new(), *p1 = BN_new(),
               *q1 = BN_new(), *phi = BN_new(), *dp = BN_new(), *dq = BN_new(), *qi = BN_new(), *r = BN_new();
        BN_set_word(e, 65537);
        for (;;) {
            if (!BN_generate_prime_ex2(p, 1025, 0, NULL, NULL, NULL, bc) ||
                !BN_generate_prime_ex2(q, 1024, 0, NULL, NULL, NULL, bc))
                ossl_die("prime");
            BN_mul(nn, p, q, bc);
            BN_sub(p1, p, BN_value_one());
            BN_sub(q1, q, BN_value_one());
            if (BN_num_bits(nn) == 2049 && BN_mod_word(p1, 65537) && BN_mod_word(q1, 65537)) break;
        }
        BN_mul(phi, p1, q1, bc);
        BN_mod_inverse(d, e, phi, bc);
        BN_mod(dp, d, p1, bc);
        BN_mod(dq, d, q1, bc);
        BN_mod_inverse(qi, q, p, bc);
        OSSL_PARAM_BLD *pb = OSSL_PARAM_BLD_new();
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_N, nn);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_E, e);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_D, d);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_FACTOR1, p);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_FACTOR2, q);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_EXPONENT1, dp);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_EXPONENT2, dq);
        OSSL_PARAM_BLD_push_BN(pb, OSSL_PKEY_PARAM_RSA_COEFFICIENT1, qi);
        OSSL_PARAM *params = OSSL_PARAM_BLD_to_param(pb);
        EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
        EVP_PKEY *k = NULL;
        if (!c || EVP_PKEY_fromdata_init(c) <= 0 || EVP_PKEY_fromdata(c, &k, EVP_PKEY_KEYPAIR, params) <= 0)
            ossl_die("RSA from numbers");
        uint8_t n[257], dg[32];
        static const uint8_t e3[3] = {1, 0, 1};
        BN_bn2binpad(nn, n, 257);
        digest(EVP_sha256(), (const uint8_t *)"odd", 3, dg);
        size_t sl;
        uint8_t *s = sign(k, EVP_sha256(), PAD_PSS, 32, (const uint8_t *)"odd", 3, &sl);
        ok &= !strcmp(RUN(S("rsa"), S("pss"), S("sha256"), B(n, 257), B(e3, 3), B(dg, 32), B(s, sl)), "1");
        free(s);
        s = sign(k, EVP_sha256(), PAD_PKCS1, 0, (const uint8_t *)"odd", 3, &sl);
        ok &= !strcmp(RUN(S("rsa"), S("pkcs1"), S("sha256"), B(n, 257), B(e3, 3), B(dg, 32), B(s, sl)), "1");
        free(s);
        EVP_PKEY_free(k);
        EVP_PKEY_CTX_free(c);
        OSSL_PARAM_free(params);
        OSSL_PARAM_BLD_free(pb);
        BN_free(p), BN_free(q), BN_free(nn), BN_free(e), BN_free(d), BN_free(p1), BN_free(q1), BN_free(phi);
        BN_free(dp), BN_free(dq), BN_free(qi), BN_free(r);
        BN_CTX_free(bc);
    }
    check("rsa_verify", ok, NULL);
    check("rsa_refuses_bad", refuse, NULL);
    fclose(prog.in);
    fclose(prog.out);
    waitpid(prog.pid, NULL, 0);
}

/* ---- a test PKI: roots, an intermediate, leaves ---- */

static X509_NAME *cert_name(const char *cn)
{
    X509_NAME *n = X509_NAME_new();
    X509_NAME_add_entry_by_txt(n, "CN", MBSTRING_UTF8, (const unsigned char *)cn, -1, -1, 0);
    X509_NAME_add_entry_by_txt(n, "O", MBSTRING_UTF8, (const unsigned char *)"Ditto test", -1, -1, 0);
    return n;
}

static void add_ext(X509 *x, int nid, const char *value)
{
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, NULL, x, NULL, NULL, 0);
    X509_EXTENSION *e = X509V3_EXT_conf_nid(NULL, &ctx, nid, value);
    if (!e || !X509_add_ext(x, e, -1)) ossl_die(value);
    X509_EXTENSION_free(e);
}

static X509 *build(const char *subject, EVP_PKEY *key, const char *issuer, EVP_PKEY *ikey, bool ca, bool leaf,
                   int before, int after, int pathlen, const EVP_MD *h)
{
    X509 *x = X509_new();
    X509_set_version(x, 2);
    BIGNUM *serial = BN_new();
    BN_rand(serial, 159, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY);
    BN_to_ASN1_INTEGER(serial, X509_get_serialNumber(x));
    BN_free(serial);
    X509_NAME *s = cert_name(subject), *i = cert_name(issuer);
    X509_set_subject_name(x, s);
    X509_set_issuer_name(x, i);
    X509_NAME_free(s), X509_NAME_free(i);
    X509_gmtime_adj(X509_getm_notBefore(x), (long)before * 86400);
    X509_gmtime_adj(X509_getm_notAfter(x), (long)after * 86400);
    X509_set_pubkey(x, key);
    if (ca) {
        char bc[64];
        if (pathlen >= 0) snprintf(bc, sizeof bc, "critical,CA:TRUE,pathlen:%d", pathlen);
        else snprintf(bc, sizeof bc, "critical,CA:TRUE");
        add_ext(x, NID_basic_constraints, bc);
        add_ext(x, NID_key_usage, "critical,keyCertSign,cRLSign");
    } else if (leaf) {
        add_ext(x, NID_basic_constraints, "critical,CA:FALSE");
        add_ext(x, NID_key_usage,
                EVP_PKEY_is_a(key, "RSA") ? "critical,digitalSignature,keyEncipherment" : "critical,digitalSignature");
        add_ext(x, NID_ext_key_usage, "serverAuth");
        add_ext(x, NID_subject_alt_name, "DNS:localhost,DNS:*.ditto.test,IP:10.0.2.2,IP:127.0.0.1");
    }
    if (!X509_sign(x, ikey, h)) ossl_die("X509_sign");
    return x;
}

static void save_key(const char *d, EVP_PKEY *k, const char *f)
{
    char *p = xasprintf("%s/%s", d, f);
    FILE *o = fopen(p, "wb");
    if (!o || !PEM_write_PrivateKey(o, k, NULL, NULL, 0, NULL, NULL)) die_errno("%s", p);
    fclose(o);
    free(p);
}

static void save_cert(const char *d, X509 *c, const char *f)
{
    char *p = xasprintf("%s/%s", d, f);
    FILE *o = fopen(p, "ab");
    if (!o || !PEM_write_X509(o, c)) die_errno("%s", p);
    fclose(o);
    free(p);
    X509_free(c);
}

static void make_pki(const char *d)
{
    EVP_PKEY *root = rsa_key(2048, 65537);
    save_cert(d, build("Ditto Test Root", root, "Ditto Test Root", root, true, false, -1, 30, -1, EVP_sha256()),
              "root.pem");
    EVP_PKEY *other = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-384");
    save_cert(d, build("Other Root", other, "Other Root", other, true, false, -1, 30, -1, EVP_sha256()), "other.pem");
    EVP_PKEY *inter = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-384");
    X509 *interc = build("Ditto Test Intermediate", inter, "Ditto Test Root", root, true, false, -1, 30, 0, EVP_sha256());
    struct {
        const char *tag;
        EVP_PKEY *k;
    } leaves[] = {
        {"p256", EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256")},
        {"p384", EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-384")},
        {"rsa", rsa_key(2048, 65537)},
        {"rsa4096", rsa_key(4096, 65537)},
    };
    for (int i = 0; i < 4; i++) {
        char *f = xasprintf("%s.key", leaves[i].tag), *c = xasprintf("%s.pem", leaves[i].tag);
        save_key(d, leaves[i].k, f);
        save_cert(d, build("localhost", leaves[i].k, "Ditto Test Intermediate", inter, false, true, -1, 30, -1, EVP_sha384()),
                  c);
        free(f), free(c);
    }
    save_cert(d, build("localhost", leaves[0].k, "Ditto Test Intermediate", inter, false, true, -30, -1, -1, EVP_sha256()),
              "expired.pem");
    save_cert(d, interc, "inter.pem");          /* the chain the servers send */
    for (int i = 0; i < 4; i++) EVP_PKEY_free(leaves[i].k);
    EVP_PKEY_free(root), EVP_PKEY_free(other), EVP_PKEY_free(inter);
}

/* ---- programs and sockets ---- */

static int free_port(void)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t l = sizeof a;
    if (bind(s, (struct sockaddr *)&a, sizeof a) || getsockname(s, (struct sockaddr *)&a, &l)) die_errno("bind");
    close(s);
    return ntohs(a.sin_port);
}

static int connect_to(int port, double timeout)
{
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {(time_t)timeout, (long)((timeout - (time_t)timeout) * 1e6)};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(s, (struct sockaddr *)&a, sizeof a)) {
        close(s);
        return -1;
    }
    return s;
}

/* Start a program with its output (stdout and stderr) into a file or a
   pipe; with in, its stdin is a pipe we write. */
static pid_t spawn(char *const argv[], const char *cwd, int *in, int *out, const char *out_file)
{
    int pi[2] = {-1, -1}, po[2] = {-1, -1};
    if ((in && pipe(pi)) || (out && pipe(po))) die_errno("pipe");
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (!pid) {
        int null = open("/dev/null", O_RDWR);
        dup2(in ? pi[0] : null, 0);
        int o = out ? po[1] : out_file ? open(out_file, O_WRONLY | O_CREAT | O_TRUNC, 0644) : null;
        dup2(o, 1);
        dup2(o, 2);
        if (cwd && chdir(cwd)) _exit(127);
        execvp(argv[0], argv);
        _exit(127);
    }
    if (in) close(pi[0]), *in = pi[1], fcntl(pi[1], F_SETFD, FD_CLOEXEC);
    if (out) close(po[1]), *out = po[0], fcntl(po[0], F_SETFD, FD_CLOEXEC);
    return pid;
}

/* Read a pipe to its end, or until the deadline; false on the deadline. */
static bool read_all(int fd, struct buf *b, double deadline)
{
    buf_reserve(b, 0);
    for (;;) {
        double left = deadline - now();
        if (left <= 0) return false;
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, (int)(left * 1000) + 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) continue;
        char tmp[65536];
        ssize_t n = read(fd, tmp, sizeof tmp);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return true;
        buf_add(b, tmp, n);
    }
}

/* Run a program, its output (stderr too) into out; its exit code, -signal
   when a signal ended it, or -1000 when it did not end within timeout. */
static int run_timeout(char *const argv[], struct buf *out, double timeout)
{
    int fd;
    pid_t pid = spawn(argv, NULL, NULL, &fd, NULL);
    bool done = read_all(fd, out, now() + timeout);
    close(fd);
    int st;
    if (!done) kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    if (!done) return -1000;
    return WIFSIGNALED(st) ? -WTERMSIG(st) : WEXITSTATUS(st);
}

static char *run_client(const char *path, struct argv *args, double timeout)
{
    struct argv a = {0};
    argv_add(&a, path);
    for (size_t i = 0; i < args->n; i++) argv_add(&a, args->v[i]);
    struct buf out = {0};
    int r = run_timeout(argv_get(&a), &out, timeout);
    if (r == -1000) {
        buf_free(&out);
        return xstrdup("timeout");
    }
    /* the text, with no NUL bytes in it */
    size_t k = 0;
    for (size_t i = 0; i < out.len; i++)
        if (out.data[i]) out.data[k++] = out.data[i];
    out.data[k] = 0;
    return (char *)out.data;
}

/* openssl s_server for one connection */
struct server {
    pid_t pid;
    int port, in;
    char *log;
};

static void server_start(struct server *s, const char *d, char *const *args, bool stdin_, bool chain)
{
    s->port = free_port();
    struct argv a = {0};
    argv_add(&a, "openssl");
    argv_add(&a, "s_server");
    argv_add(&a, "-accept");
    argv_addf(&a, "%d", s->port);
    argv_add(&a, "-naccept");
    argv_add(&a, "1");
    if (!stdin_) argv_add(&a, "-quiet");
    for (char *const *p = args; *p; p++) argv_add(&a, *p);
    if (chain) {
        argv_add(&a, "-cert_chain");
        argv_add(&a, "inter.pem");
    }
    s->log = xasprintf("%s/s_server.log", d);
    s->pid = spawn(argv_get(&a), d, stdin_ ? &s->in : NULL, NULL, s->log);
    for (int i = 0; i < 100; i++) {
        int c = connect_to(s->port, 0.2);
        if (c >= 0) {
            close(c);
            break;
        }
        sleep_s(0.05);
    }
    /* that probe used up the one connection: start it again */
    kill(s->pid, SIGKILL);
    waitpid(s->pid, NULL, 0);
    if (stdin_) close(s->in);
    s->pid = spawn(argv_get(&a), d, stdin_ ? &s->in : NULL, NULL, s->log);
    sleep_s(0.4);
}

/* stop it; the last up to 300 characters of what it printed */
static char *server_stop(struct server *s)
{
    kill(s->pid, SIGKILL);
    waitpid(s->pid, NULL, 0);
    size_t n = 0;
    char *t = (char *)try_read_file(s->log, &n);
    if (!t) return xstrdup("");
    for (size_t i = 0; i < n; i++)
        if (!t[i]) t[i] = ' ';
    char *r = xstrdup(n > 300 ? t + n - 300 : t);
    free(t);
    return r;
}

/* a TLS record: its type (-1: the connection ended first) and body */
static int read_record(int c, struct buf *body)
{
    uint8_t h[5];
    size_t got = 0;
    buf_reserve(body, 0);
    body->len = 0;
    while (got < 5) {
        ssize_t n = recv(c, h + got, 5 - got, 0);
        if (n <= 0) return -1;
        got += n;
    }
    size_t len = h[3] << 8 | h[4];
    while (body->len < len) {
        uint8_t tmp[65536];
        ssize_t n = recv(c, tmp, len - body->len < sizeof tmp ? len - body->len : sizeof tmp, 0);
        if (n <= 0) break;
        buf_add(body, tmp, n);
    }
    return h[0];
}

static void send_all(int fd, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = send(fd, b, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        b += w, n -= w;
    }
}

static void server_hello(struct buf *out, int version, const uint8_t *random32, const uint8_t *sid, size_t sl, int suite,
                         const uint8_t *exts, size_t el)
{
    struct buf body = {0};
    buf_addc(&body, version >> 8), buf_addc(&body, version);
    buf_add(&body, random32, 32);
    buf_addc(&body, sl);
    buf_add(&body, sid, sl);
    buf_addc(&body, suite >> 8), buf_addc(&body, suite), buf_addc(&body, 0);
    buf_addc(&body, el >> 8), buf_addc(&body, el);
    buf_add(&body, exts, el);
    size_t hl = body.len + 4;
    uint8_t rec[9] = {22, 3, 3, hl >> 8, hl, 2, body.len >> 16, body.len >> 8, body.len};
    buf_add(out, rec, 9);
    buf_add(out, body.data, body.len);
    buf_free(&body);
}

/* the session id of a ClientHello's body */
static void client_sid(const struct buf *body, const uint8_t **sid, size_t *sl)
{
    size_t p = 4 + 2 + 32;
    static const uint8_t none[1];
    if (body->len <= p) {
        *sid = none, *sl = 0;
        return;
    }
    *sl = body->data[p];
    if (p + 1 + *sl > body->len) *sl = body->len - p - 1;
    *sid = body->data + p + 1;
}

/* A raw TCP server for one connection; the handler does the talking and
   keeps what it got back (the client's next record, for most). */
struct fake {
    int fd, port;
    pthread_t thread;
    void (*handler)(struct fake *f, int c);
    int i;                      /* for the junk */
    bool have;                  /* got something back */
    int type;
    uint8_t head[5];
    struct buf body;
};

static void *fake_go(void *arg)
{
    struct fake *f = arg;
    int c = accept(f->fd, NULL, NULL);
    if (c >= 0) {
        struct timeval tv = {10, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        f->handler(f, c);
        close(c);
    }
    close(f->fd);
    return NULL;
}

static void fake_start(struct fake *f, void (*handler)(struct fake *, int), int i)
{
    memset(f, 0, sizeof *f);
    f->handler = handler;
    f->i = i;
    f->fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(f->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t l = sizeof a;
    if (bind(f->fd, (struct sockaddr *)&a, sizeof a) || listen(f->fd, 1) || getsockname(f->fd, (struct sockaddr *)&a, &l))
        die_errno("fake server");
    f->port = ntohs(a.sin_port);
    if (pthread_create(&f->thread, NULL, fake_go, f)) die("pthread_create failed");
}

/* join, as a thread join with a timeout of 5 s would: give up after that */
static void fake_join(struct fake *f)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;
    if (pthread_timedjoin_np(f->thread, NULL, &ts)) pthread_detach(f->thread);
}

/* the last byte of the record the client sent back, as a two-digit hex, or "" */
static char *fake_got(struct fake *f)
{
    if (!f->have) return xstrdup("{}");
    char *h = hex(f->body.data, f->body.len);
    char *s = xasprintf("{'alert': (%d, %s)}", f->type, h);
    free(h);
    return s;
}

static int last_byte(struct fake *f) { return f->have && f->body.len ? f->body.data[f->body.len - 1] : -1; }

static void downgrade(struct fake *f, int c)
{
    struct buf body = {0}, out = {0};
    read_record(c, &body);
    const uint8_t *sid;
    size_t sl;
    client_sid(&body, &sid, &sl);
    uint8_t rnd[32];
    RAND_bytes(rnd, 24);
    memcpy(rnd + 24, "DOWNGRD\x01", 8);
    static const uint8_t exts[] = {0xff, 0x01, 0x00, 0x01, 0x00};
    server_hello(&out, 0x0303, rnd, sid, sl, 0xc02b, exts, sizeof exts);
    send_all(c, out.data, out.len);
    f->type = read_record(c, &f->body);
    f->have = f->type >= 0 || f->body.len;
    buf_free(&body), buf_free(&out);
}

static void old_version(struct fake *f, int c)
{
    struct buf body = {0}, out = {0};
    read_record(c, &body);
    const uint8_t *sid;
    size_t sl;
    client_sid(&body, &sid, &sl);
    uint8_t rnd[32];
    RAND_bytes(rnd, 32);
    server_hello(&out, 0x0301, rnd, sid, sl, 0xc013, NULL, 0);
    send_all(c, out.data, out.len);
    f->type = read_record(c, &f->body);
    f->have = f->type >= 0 || f->body.len;
    buf_free(&body), buf_free(&out);
}

/* after a HelloRetryRequest the record layer must say TLS 1.2, not 1.0:
   BoringSSL and Go refuse anything else (OpenSSL does not mind) */
static void hello_retry(struct fake *f, int c)
{
    struct buf body = {0}, out = {0};
    read_record(c, &body);
    const uint8_t *sid;
    size_t sl;
    client_sid(&body, &sid, &sl);
    static const uint8_t hrr[32] = {0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C,
                                    0x02, 0x1E, 0x65, 0xB8, 0x91, 0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB,
                                    0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C};
    static const uint8_t exts[] = {0x00, 0x2b, 0x00, 0x02, 0x03, 0x04, 0x00, 0x33, 0x00, 0x02, 0x00, 0x17};
    server_hello(&out, 0x0303, hrr, sid, sl, 0x1301, exts, sizeof exts);
    send_all(c, out.data, out.len);
    size_t got = 0;
    while (got < 5) {
        ssize_t n = recv(c, f->head + got, 5 - got, 0);
        if (n <= 0) goto out;
        got += n;
    }
    size_t len = f->head[3] << 8 | f->head[4];
    buf_reserve(&f->body, 0);
    while (f->body.len < len) {
        uint8_t tmp[65536];
        ssize_t n = recv(c, tmp, len - f->body.len < sizeof tmp ? len - f->body.len : sizeof tmp, 0);
        if (n <= 0) goto out;
        buf_add(&f->body, tmp, n);
    }
    f->have = true;
out:
    buf_free(&body), buf_free(&out);
}

static void not_tls(struct fake *f, int c)
{
    (void)f;
    char tmp[4096];
    if (recv(c, tmp, sizeof tmp, 0) < 0) return;
    static const char resp[] = "HTTP/1.1 400 Bad Request\r\n\r\n";
    send_all(c, resp, strlen(resp));
}

/* garbage and half-right answers */
static struct buf junk_data;

static void make_junk(int i, const uint8_t *sid, size_t sl)
{
    junk_data.len = 0;
    buf_reserve(&junk_data, 0);
    int kind = i % 3;
    if (kind == 0) {
        static const int types[] = {20, 21, 22, 23};
        buf_addc(&junk_data, choice(types, 4));
        buf_addc(&junk_data, 3), buf_addc(&junk_data, 3);
        size_t n = randrange(300);
        uint8_t *r = randbytes(n);
        buf_add(&junk_data, r, n);
        free(r);
        return;
    }
    struct buf exts = {0};
    size_t en = randrange(60);
    uint8_t *e = randbytes(en);
    if (kind == 2) {
        static const uint8_t pre[] = {0x00, 0x2b, 0x00, 0x02, 0x03, 0x04, 0x00, 0x33}, share[] = {0x00, 0x1d, 0x00, 0x20};
        buf_add(&exts, pre, sizeof pre);
        buf_add(&exts, share, 1 + randrange(4));
    }
    buf_add(&exts, e, en);
    free(e);
    static const int versions[] = {0x0303, 0x0304}, suites[] = {0x1301, 0xc02b, 0x1303, 0x1234};
    int v = choice(versions, 2);
    uint8_t *rnd = randbytes(32);
    int suite = choice(suites, 4);
    server_hello(&junk_data, v, rnd, sid, sl, suite, exts.data, exts.len);
    free(rnd);
    for (size_t k = 0, flips = randrange(4); k < flips; k++)
        junk_data.data[5 + randrange(junk_data.len - 5)] ^= 1 << randrange(8);
    size_t n = randrange(200);
    uint8_t *r = randbytes(n);
    buf_add(&junk_data, r, n);
    free(r);
    buf_free(&exts);
}

/* the client's hello, then junk (drawn here: the main thread waits) */
static void junk(struct fake *f, int c)
{
    struct buf body = {0};
    read_record(c, &body);
    const uint8_t *sid;
    size_t sl;
    client_sid(&body, &sid, &sl);
    make_junk(f->i, sid, sl);
    send_all(c, junk_data.data, junk_data.len);
    sleep_s(0.05);
    buf_free(&body);
}

/* Passes bytes both ways, but flips one bit in the server's n-th
   application-data record. */
struct proxy {
    int fd, port, target, nth;
    int c, u;
};

static void *proxy_up(void *arg)
{
    struct proxy *p = arg;
    char tmp[65536];
    for (;;) {
        ssize_t n = recv(p->c, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        send_all(p->u, tmp, n);
    }
    return NULL;
}

static void *proxy_go(void *arg)
{
    struct proxy *p = arg;
    p->c = accept(p->fd, NULL, NULL);
    p->u = connect_to(p->target, 5);
    if (p->c < 0 || p->u < 0) return NULL;
    pthread_t t;
    pthread_create(&t, NULL, proxy_up, p);
    pthread_detach(t);
    int count = 0;
    struct buf body = {0};
    for (;;) {
        int type = read_record(p->u, &body);
        if (type < 0) break;
        if (type == 23 && ++count == p->nth && body.len >= 20) body.data[body.len - 20] ^= 1;
        uint8_t h[5] = {type, 3, 3, body.len >> 8, body.len};
        send_all(p->c, h, 5);
        send_all(p->c, body.data, body.len);
    }
    buf_free(&body);
    close(p->c);
    close(p->u);
    close(p->fd);
    return NULL;
}

static void proxy_start(struct proxy *p, int target, int nth)
{
    memset(p, 0, sizeof *p);
    p->target = target;
    p->nth = nth;
    p->fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t l = sizeof a;
    if (bind(p->fd, (struct sockaddr *)&a, sizeof a) || listen(p->fd, 1) || getsockname(p->fd, (struct sockaddr *)&a, &l))
        die_errno("proxy");
    p->port = ntohs(a.sin_port);
    pthread_t t;
    pthread_create(&t, NULL, proxy_go, p);
    pthread_detach(t);
}

/* ---- the client against servers ---- */

static const char *tmp_dir, *client_path;

#define GET "GET / HTTP/1.0\\n\\n"

/* a server, the client, and the check: info (or fail) on its first line */
static char *www(const char *name, char *const *sargs, char *const *cargs, const char *want_info, const char *want_fail,
                 const char *msg, const char *want_body, bool chain)
{
    struct server srv;
    server_start(&srv, tmp_dir, sargs, false, chain);
    struct argv a = {0};
    for (char *const *p = cargs; *p; p++) argv_add(&a, *p);
    argv_add(&a, "localhost");
    argv_addf(&a, "%d", srv.port);
    if (msg) argv_add(&a, msg);
    char *out = run_client(client_path, &a, 60);
    char *log = server_stop(&srv);
    char *nl = strchr(out, '\n');
    char *first = nl ? xstrndup(out, nl - out) : xstrdup(out);
    if (want_fail) {
        char *d = xasprintf("[%s] %s", first, log);
        check(name, starts_with(first, "fail") && has(first, want_fail), d);
        free(d);
    } else {
        bool ok = starts_with(first, "ok") && (!want_info || has(first, want_info)) && has(out, want_body);
        /* the first 300 characters of what the client said */
        size_t i = 0, chars = 0;
        for (; out[i] && chars < 300; i++) chars += ((uint8_t)out[i] & 0xC0) != 0x80;
        while (out[i] && ((uint8_t)out[i] & 0xC0) == 0x80) i++;
        char *d = xasprintf("[%.*s] %s", (int)i, out, log);
        check(name, ok, d);
        free(d);
    }
    free(first), free(log);
    return out;
}

#define L(...) ((char *const[]){__VA_ARGS__, NULL})

static void client(const char *path)
{
    client_path = path;
    char *d = make_temp_dir("tlstest-");
    tmp_dir = d;
    rng_state = 1216;
    make_pki(d);
    uint8_t *big = xmalloc(1 << 20);
    RAND_bytes(big, 1 << 20);
    char *p = xasprintf("%s/big.bin", d);
    write_file(p, big, 1 << 20);
    free(p);
    char *root = xasprintf("%s/root.pem", d), *otherp = xasprintf("%s/other.pem", d);
    char *const *ca = L("--ca", root);

    printf("TLS 1.3\n");
    static const char *const keys[] = {"p256", "p384", "rsa", "rsa4096"};
    for (int i = 0; i < 4; i++) {
        char *n = xasprintf("tls13_%s", keys[i]), *c = xasprintf("%s.pem", keys[i]), *k = xasprintf("%s.key", keys[i]);
        free(www(n, L("-www", "-cert", c, "-key", k), ca, "TLS 1.3", NULL, GET, "<HTML>", true));
        free(n), free(c), free(k);
    }
    static const char *const suites[] = {"TLS_AES_128_GCM_SHA256", "TLS_AES_256_GCM_SHA384", "TLS_CHACHA20_POLY1305_SHA256"};
    for (int i = 0; i < 3; i++) {
        char *n = xasprintf("tls13_%s", suites[i]), *info = xasprintf("TLS 1.3 %s", suites[i]);
        free(www(n, L("-www", "-cert", "p256.pem", "-key", "p256.key", "-ciphersuites", (char *)suites[i]), ca, info, NULL,
                 GET, "<HTML>", true));
        free(n), free(info);
    }
    static const char *const groups[] = {"X25519", "P-256", "P-384"};
    for (int i = 0; i < 3; i++) {
        char *n = xasprintf("tls13_group_%s", groups[i]);
        free(www(n, L("-www", "-cert", "p256.pem", "-key", "p256.key", "-groups", (char *)groups[i]), ca, groups[i], NULL,
                 GET, "<HTML>", true));
        free(n);
    }
    free(www("tls13_rsa_pss_sha512", L("-www", "-cert", "rsa.pem", "-key", "rsa.key", "-sigalgs", "rsa_pss_rsae_sha512"),
             ca, "TLS 1.3", NULL, GET, "<HTML>", true));
    free(www("tls13_alpn", L("-www", "-cert", "p256.pem", "-key", "p256.key", "-alpn", "http/1.1"),
             L("--ca", root, "--alpn", "http/1.1"), "TLS 1.3", NULL, GET, "<HTML>", true));
    free(www("tls13_client_cert_asked", L("-www", "-cert", "p256.pem", "-key", "p256.key", "-verify", "1"), ca, "TLS 1.3",
             NULL, GET, "<HTML>", true));
    free(www("tls13_wildcard_name", L("-www", "-cert", "p256.pem", "-key", "p256.key"),
             L("--ca", root, "--name", "box.ditto.test"), "TLS 1.3", NULL, GET, "<HTML>", true));
    char *out = www("tls13_megabyte", L("-WWW", "-cert", "p256.pem", "-key", "p256.key"), ca, "TLS 1.3", NULL,
                    "GET /big.bin HTTP/1.0\\n\\n", "200", true);
    {
        /* the size on a line of its own, or a last word other than 0 */
        char *copy = rstrip(xstrdup(out)), *last = strrchr(copy, '\n'), *word;
        last = last ? last + 1 : copy;
        word = strrchr(last, ' ');
        word = word ? word + 1 : last;
        size_t ol = strlen(out);
        check("tls13_megabyte_size", has(out, "\n1048576") || strcmp(word, "0"), ol > 100 ? out + ol - 100 : out);
        free(copy);
    }
    free(out);

    printf("TLS 1.2\n");
    static const char *const kinds[][2] = {{"p256", "ECDSA"}, {"p384", "ECDSA"}, {"rsa", "RSA"}};
    for (int i = 0; i < 3; i++) {
        char *n = xasprintf("tls12_%s", kinds[i][0]), *c = xasprintf("%s.pem", kinds[i][0]),
             *k = xasprintf("%s.key", kinds[i][0]), *info = xasprintf("TLS 1.2 ECDHE-%s", kinds[i][1]);
        free(www(n, L("-www", "-tls1_2", "-cert", c, "-key", k), ca, info, NULL, GET, "<HTML>", true));
        free(n), free(c), free(k), free(info);
    }
    static const char *const ciphers[][2] = {
        {"ECDHE-ECDSA-AES128-GCM-SHA256", "p256"}, {"ECDHE-ECDSA-AES256-GCM-SHA384", "p256"},
        {"ECDHE-ECDSA-CHACHA20-POLY1305", "p256"}, {"ECDHE-RSA-AES128-GCM-SHA256", "rsa"},
        {"ECDHE-RSA-AES256-GCM-SHA384", "rsa"},    {"ECDHE-RSA-CHACHA20-POLY1305", "rsa"},
    };
    for (int i = 0; i < 6; i++) {
        char *n = xasprintf("tls12_%s", ciphers[i][0]), *c = xasprintf("%s.pem", ciphers[i][1]),
             *k = xasprintf("%s.key", ciphers[i][1]);
        free(www(n, L("-www", "-tls1_2", "-cert", c, "-key", k, "-cipher", (char *)ciphers[i][0]), ca, ciphers[i][0], NULL,
                 GET, "<HTML>", true));
        free(n), free(c), free(k);
    }
    static const char *const groups12[] = {"P-256", "P-384", "X25519"};
    for (int i = 0; i < 3; i++) {
        char *n = xasprintf("tls12_group_%s", groups12[i]);
        free(www(n, L("-www", "-tls1_2", "-cert", "p256.pem", "-key", "p256.key", "-groups", (char *)groups12[i]), ca,
                 groups12[i], NULL, GET, "<HTML>", true));
        free(n);
    }
    free(www("tls12_rsa_pkcs1", L("-www", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key", "-sigalgs", "RSA+SHA256"), ca,
             "TLS 1.2", NULL, GET, "<HTML>", true));
    free(www("tls12_rsa_pss", L("-www", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key", "-sigalgs", "rsa_pss_rsae_sha256"),
             ca, "TLS 1.2", NULL, GET, "<HTML>", true));
    free(www("tls12_client_only", L("-www", "-cert", "p256.pem", "-key", "p256.key"), L("--ca", root, "--tls12"),
             "TLS 1.2", NULL, GET, "<HTML>", true));
    free(www("tls12_megabyte", L("-WWW", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key"), ca, "TLS 1.2", NULL,
             "GET /big.bin HTTP/1.0\\n\\n", "200", true));

    printf("refusals\n");
    char *const *p256 = L("-www", "-cert", "p256.pem", "-key", "p256.key");
    free(www("wrong_host", p256, L("--ca", root, "--name", "example.com"), NULL, "example.com", GET, "<HTML>", true));
    free(www("wrong_host_wildcard_depth", p256, L("--ca", root, "--name", "a.b.ditto.test"), NULL, "a.b.ditto.test", GET,
             "<HTML>", true));
    free(www("expired", L("-www", "-cert", "expired.pem", "-key", "p256.key"), ca, NULL, "기한", GET, "<HTML>", true));
    free(www("missing_intermediate", p256, ca, NULL, "루트", GET, "<HTML>", false));
    free(www("unknown_root", p256, L("--ca", otherp), NULL, "루트", GET, "<HTML>", true));
    free(www("unknown_root_tls12", L("-www", "-tls1_2", "-cert", "rsa.pem", "-key", "rsa.key"), L("--ca", otherp), NULL,
             "루트", GET, "<HTML>", true));
    free(www("insecure_flag", p256, L("-k"), "인증서 확인 안 함", NULL, GET, "<HTML>", true));

    for (int t = 0; t < 2; t++) {
        struct server srv;
        server_start(&srv, d, t ? L("-www", "-cert", "p256.pem", "-key", "p256.key", "-tls1_2") : p256, false, true);
        struct proxy px;
        proxy_start(&px, srv.port, t ? 1 : 3);
        struct argv a = {0};
        argv_add(&a, "--ca");
        argv_add(&a, root);
        argv_add(&a, "localhost");
        argv_addf(&a, "%d", px.port);
        argv_add(&a, GET);
        out = run_client(path, &a, 60);
        free(server_stop(&srv));
        char *d3 = xstrndup(out, 300);
        check(t ? "tamper_tls12" : "tamper", has(out, "위조") && !has(out, "<HTML>"), d3);
        free(d3), free(out);
    }

    /* a server that answers TLS 1.2 with the TLS 1.3 downgrade sentinel */
    struct fake f;
    struct argv a = {0};
    argv_add(&a, "--ca");
    argv_add(&a, root);
    argv_add(&a, "localhost");
    argv_add(&a, "0");
    fake_start(&f, downgrade, 0);
    free(a.v[3]);
    a.v[3] = xasprintf("%d", f.port);
    out = run_client(path, &a, 60);
    fake_join(&f);
    char *g = fake_got(&f), *dd = xasprintf("%s %s", out, g);
    check("downgrade_sentinel", starts_with(out, "fail") && has(out, "낮추") && last_byte(&f) == 0x2f, dd);
    free(g), free(dd), free(out);

    fake_start(&f, old_version, 0);
    free(a.v[3]);
    a.v[3] = xasprintf("%d", f.port);
    out = run_client(path, &a, 60);
    fake_join(&f);
    g = fake_got(&f), dd = xasprintf("%s %s", out, g);
    check("old_version", starts_with(out, "fail") && has(out, "낡은") && last_byte(&f) == 0x46, dd);
    free(g), free(dd), free(out);

    fake_start(&f, hello_retry, 0);
    free(a.v[3]);
    a.v[3] = xasprintf("%d", f.port);
    out = run_client(path, &a, 60);
    fake_join(&f);
    char *hh = f.have ? hex(f.head, 5) : xstrdup("");
    g = fake_got(&f), dd = xasprintf("%s %s", hh, g);
    check("hrr_record_version",
          f.have && !memcmp(f.head, "\x16\x03\x03", 3) && f.body.len && f.body.data[0] == 1, dd);
    free(dd);
    size_t bl = f.have ? f.body.len : 0;
    dd = xasprintf("%zu", bl);
    check("hrr_padded_hello", bl == 512 || bl > 511 || bl < 256, dd);
    free(hh), free(g), free(dd), free(out);

    fake_start(&f, not_tls, 0);
    free(a.v[3]);
    a.v[3] = xasprintf("%d", f.port);
    out = run_client(path, &a, 60);
    fake_join(&f);
    check("not_tls", starts_with(out, "fail") && has(out, "TLS가 아닌"), out);
    free(out);

    /* garbage and half-right answers must end in a refusal, never a crash */
    struct buf crashes = {0};
    int ncrash = 0;
    for (int i = 0; i < 150; i++) {
        struct fake jf;
        fake_start(&jf, junk, i);
        free(a.v[3]);
        a.v[3] = xasprintf("%d", jf.port);
        struct argv b = {0};
        argv_add(&b, path);
        for (size_t k = 0; k < a.n; k++) argv_add(&b, a.v[k]);
        struct buf o = {0};
        int r = run_timeout(argv_get(&b), &o, 30);
        fake_join(&jf);
        if (r < 0 || !starts_with((char *)o.data, "fail")) {
            if (ncrash++ < 5) buf_printf(&crashes, "%s(%d, %d, %.100s)", crashes.len ? ", " : "[", i, r, (char *)o.data);
        }
        buf_free(&o);
    }
    if (crashes.len) buf_adds(&crashes, "]");
    check("junk_answers", !ncrash, crashes.len ? (char *)crashes.data : "[]");
    buf_free(&crashes);

    /* KeyUpdate: s_server sends one, asking for ours back, between two lines */
    printf("key update\n");
    struct server srv;
    server_start(&srv, d, L("-cert", "p256.pem", "-key", "p256.key"), true, true);
    struct argv c = {0};
    argv_add(&c, path);
    argv_add(&c, "--ca");
    argv_add(&c, root);
    argv_add(&c, "localhost");
    argv_addf(&c, "%d", srv.port);
    int cfd;
    pid_t cpid = spawn(argv_get(&c), NULL, NULL, &cfd, NULL);
    sleep_s(1.5);
    static const char *const lines[] = {"first\n", "K\n", "second\n", "k\n", "third\n", "Q\n"};
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < 6; i++) {
        if (write(srv.in, lines[i], strlen(lines[i])) < 0) break;
        sleep_s(0.4);
    }
    struct buf co = {0};
    bool done = read_all(cfd, &co, now() + 20);
    close(cfd);
    if (!done) kill(cpid, SIGKILL);
    waitpid(cpid, NULL, 0);
    char *cout = done ? (char *)co.data : "timeout";
    close(srv.in);
    char *log = server_stop(&srv);
    char *kd = xasprintf("[%s] %s", cout, log);
    check("key_update", has(cout, "first\nsecond\nthird") && !has(cout, "readerr"), kd);
    free(kd), free(log);
    buf_free(&co);
    remove_tree(d);
}

/* ---- Ditto against HTTPS servers here ---- */

static uint8_t *BIG;
static size_t BIG_LEN;
static const char SMALL[] = "안녕, Ditto! 암호화해서 왔습니다\n";

struct https {
    int fd, port;
    SSL_CTX *ctx;               /* NULL: plain HTTP */
    const char *dir;
    volatile bool stopped;
};

struct conn {
    struct https *s;
    int fd;
};

static int io_read(SSL *ssl, int fd, void *p, size_t n)
{
    return ssl ? SSL_read(ssl, p, n) : (int)recv(fd, p, n, 0);
}

static void io_write(SSL *ssl, int fd, const void *p, size_t n)
{
    if (!ssl) {
        send_all(fd, p, n);
        return;
    }
    const uint8_t *b = p;
    while (n) {
        int w = SSL_write(ssl, b, n);
        if (w <= 0) return;
        b += w, n -= w;
    }
}

static void respond(SSL *ssl, int fd, const char *status, const char *headers, const void *body, size_t n)
{
    char *h = xasprintf("HTTP/1.1 %s\r\nServer: ditto-test\r\n%s\r\n", status, headers);
    io_write(ssl, fd, h, strlen(h));
    free(h);
    if (n) io_write(ssl, fd, body, n);
}

static void *https_conn(void *arg)
{
    struct conn *c = arg;
    SSL *ssl = NULL;
    if (c->s->ctx) {
        ssl = SSL_new(c->s->ctx);
        SSL_set_fd(ssl, c->fd);
        if (SSL_accept(ssl) <= 0) goto out;
    }
    struct buf req = {0};
    for (;;) {
        /* one request: its head */
        char *end;
        while (!(end = req.len ? strstr((char *)req.data, "\r\n\r\n") : NULL)) {
            char tmp[4096];
            int n = io_read(ssl, c->fd, tmp, sizeof tmp);
            if (n <= 0) goto done;
            buf_add(&req, tmp, n);
        }
        *end = 0;
        char method[16] = "", path[2048] = "", version[16] = "";
        sscanf((char *)req.data, "%15s %2047s %15s", method, path, version);
        bool keep = !strcmp(version, "HTTP/1.1") && !strcasestr((char *)req.data, "Connection: close");
        size_t used = end + 4 - (char *)req.data;
        memmove(req.data, req.data + used, req.len - used);
        req.len -= used;
        req.data[req.len] = 0;
        const char *conn_h = keep ? "" : "Connection: close\r\n";
        if (!strcmp(path, "/root.pem") || !strcmp(path, "/small.txt") || !strcmp(path, "/big.txt")) {
            size_t n;
            uint8_t *body;
            if (!strcmp(path, "/root.pem")) {
                char *p = xasprintf("%s/root.pem", c->s->dir);
                body = read_file(p, &n);
                free(p);
            } else if (!strcmp(path, "/small.txt")) {
                body = (uint8_t *)xstrdup(SMALL);
                n = strlen(SMALL);
            } else {
                body = xmalloc(BIG_LEN);
                memcpy(body, BIG, BIG_LEN);
                n = BIG_LEN;
            }
            char *h = xasprintf("Content-Length: %zu\r\n%s", n, conn_h);
            respond(ssl, c->fd, "200 OK", h, body, n);
            free(h), free(body);
        } else if (starts_with(path, "/to/")) {
            /* a redirect to another URL: ~ stands for :// */
            char *to = xstrdup(path + 4), *t = strchr(to, '~');
            char *loc = t ? xasprintf("%.*s://%s", (int)(t - to), to, t + 1) : xstrdup(to);
            char *h = xasprintf("Location: %s\r\nContent-Length: 0\r\n%s", loc, conn_h);
            respond(ssl, c->fd, "301 Moved Permanently", h, NULL, 0);
            free(h), free(loc), free(to);
        } else if (!strcmp(path, "/chunked.txt")) {
            respond(ssl, c->fd, "200 OK", "Transfer-Encoding: chunked\r\n", NULL, 0);
            for (size_t i = 0; i < 120000; i += 9999) {
                size_t n = i + 9999 < 120000 ? 9999 : 120000 - i;
                char *h = xasprintf("%zx\r\n", n);
                io_write(ssl, c->fd, h, strlen(h));
                io_write(ssl, c->fd, BIG + i, n);
                io_write(ssl, c->fd, "\r\n", 2);
                free(h);
            }
            io_write(ssl, c->fd, "0\r\n\r\n", 5);
        } else {
            static const char nf[] = "<html><body>404 Not Found</body></html>\n";
            char *h = xasprintf("Content-Type: text/html\r\nContent-Length: %zu\r\n%s", strlen(nf), conn_h);
            respond(ssl, c->fd, "404 Not Found", h, nf, strlen(nf));
            free(h);
        }
        if (!keep) break;
    }
done:
    buf_free(&req);
    if (ssl) SSL_shutdown(ssl);
out:
    if (ssl) SSL_free(ssl);
    close(c->fd);
    free(c);
    return NULL;
}

static void *https_accept(void *arg)
{
    struct https *s = arg;
    for (;;) {
        int fd = accept(s->fd, NULL, NULL);
        if (s->stopped) {
            if (fd >= 0) close(fd);
            return NULL;
        }
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            return NULL;
        }
        struct conn *c = xmalloc(sizeof *c);
        c->s = s;
        c->fd = fd;
        pthread_t t;
        if (pthread_create(&t, NULL, https_conn, c)) {
            close(fd);
            free(c);
            continue;
        }
        pthread_detach(t);
    }
}

static struct https *https_server(const char *d, const char *cert, const char *key, bool max12)
{
    struct https *s = xcalloc(1, sizeof *s);
    s->dir = d;
    if (cert) {
        s->ctx = SSL_CTX_new(TLS_server_method());
        char *c = xasprintf("%s/%s", d, cert), *k = xasprintf("%s/%s", d, key);
        /* the leaf, then the intermediate */
        if (!s->ctx || SSL_CTX_use_certificate_chain_file(s->ctx, c) != 1 ||
            SSL_CTX_use_PrivateKey_file(s->ctx, k, SSL_FILETYPE_PEM) != 1)
            ossl_die("the HTTPS server's certificate");
        if (max12) SSL_CTX_set_max_proto_version(s->ctx, TLS1_2_VERSION);
        free(c), free(k);
    }
    s->fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(s->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t l = sizeof a;
    if (bind(s->fd, (struct sockaddr *)&a, sizeof a) || listen(s->fd, 16) || getsockname(s->fd, (struct sockaddr *)&a, &l))
        die_errno("https server");
    s->port = ntohs(a.sin_port);
    pthread_t t;
    if (pthread_create(&t, NULL, https_accept, s)) die("pthread_create failed");
    pthread_detach(t);
    return s;
}

static void https_stop(struct https *s)
{
    s->stopped = true;
    shutdown(s->fd, SHUT_RDWR);
    close(s->fd);
}

static struct vm vmm;

static void type_line(const char *line) { vm_type(&vmm, line); }

static bool prompt(double timeout) { return vm_wait_re(&vmm, "[#$] ", timeout, NULL); }

static void ask(const char *name, const char *cmd, const char *expect, double timeout)
{
    char *line = xasprintf("echo \"<$(%s)>\"", cmd);
    type_line(line);
    free(line);
    struct vm_match m;
    char *got = vm_wait_re(&vmm, "\r?\n<([^\r\n]*)>\r?\n", timeout, &m) ? vm_group(&vmm, &m, 1) : NULL;
    char *r = py_repr(got), *detail = xasprintf("expected /%s/, got %s", expect, r);
    check(name, got && re_full(expect, got), detail);
    free(r), free(detail), free(got);
    prompt(10);
}

/* cmd, waiting until it has really finished: the shell redraws its prompt
   while a line is typed, so a prompt alone is not enough */
static void run(const char *cmd, double timeout)
{
    static int n;
    n++;
    char *line = xasprintf("%s; echo __D%d__", cmd, n), *re = xasprintf("\n__D%d__\r?\n", n);
    type_line(line);
    vm_wait_re(&vmm, re, timeout, NULL);
    prompt(10);
    free(line), free(re);
}

static void vm_part(const char *kernel, const char *initrd)
{
    char *d = make_temp_dir("tlstest-vm-");
    make_pki(d);
    static const char *const ks[] = {"p256", "rsa", "expired"};
    char *inter = xasprintf("%s/inter.pem", d);
    size_t il;
    uint8_t *it = read_file(inter, &il);
    for (int i = 0; i < 3; i++) {
        char *p = xasprintf("%s/%s.pem", d, ks[i]), *o = xasprintf("%s/%s-chain.pem", d, ks[i]);
        size_t n;
        uint8_t *t = read_file(p, &n);
        struct buf b = {0};
        buf_add(&b, t, n);
        buf_add(&b, it, il);
        write_file(o, b.data, b.len);
        buf_free(&b);
        free(t), free(p), free(o);
    }
    free(it), free(inter);
    struct buf big = {0};
    for (int i = 0; i < 26000; i++) buf_printf(&big, "secure line %07d of the Ditto TLS test\n", i);
    BIG = big.data;
    BIG_LEN = big.len;
    struct https *s13 = https_server(d, "p256-chain.pem", "p256.key", false),
                 *s12 = https_server(d, "rsa-chain.pem", "rsa.key", true),
                 *sold = https_server(d, "expired-chain.pem", "p256.key", false), *plain = https_server(d, NULL, NULL, false);
    int p13 = s13->port, p12 = s12->port, pold = sold->port, pplain = plain->port;

    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_split(&a, env_or("QEMU_FLAGS", "-m 512M -no-reboot"));
    const char *rest[] = {"-kernel", kernel, "-initrd", initrd, "-append", "console=ttyS0", "-display", "none",
                          "-serial", "stdio", "-monitor", "none", "-netdev", "user,id=n0", "-device",
                          "virtio-net-pci,netdev=n0"};
    for (size_t i = 0; i < sizeof rest / sizeof rest[0]; i++) argv_add(&a, rest[i]);
    vm_spawn(&vmm, argv_get(&a));
    char *kdir = dir_of(kernel), *logp = xasprintf("%s/tlstest-vm.log", kdir);
    vmm.log = fopen(logp, "wb");
    free(kdir), free(logp);
    printf("tls: Ditto 안에서 https를 받아 봅니다\n");
    check("prompt", prompt(120), "");
    char *small_line = rstrip(xstrdup(SMALL)), *small = ere_escape(small_line);
    char *c;
#define ASK(name, expect, t, ...) (c = xasprintf(__VA_ARGS__), ask(name, c, expect, t), free(c))
#define RUNF(t, ...) (c = xasprintf(__VA_ARGS__), run(c, t), free(c))
    ask("mozilla_roots", "grep -c 'BEGIN CERTIFICATE' /etc/ssl/certs/ca-certificates.crt", "112", 60);
    RUNF(60, "fetch -q -o /tmp/root.pem http://10.0.2.2:%d/root.pem", pplain);
    ask("test_root", "grep -c 'BEGIN CERTIFICATE' /tmp/root.pem", "1", 60);
    run("echo '10.0.2.2 secure.ditto.test wrong.example' >> /etc/hosts", 60);
    char *h13 = xasprintf("https://10.0.2.2:%d", p13);
    ASK("fetch_tls13", small, 120, "fetch -c /tmp/root.pem %s/small.txt", h13);
    ASK("fetch_tls13_info", "TLS 1\\.3 TLS_AES_(128|256)_GCM_SHA(256|384)|TLS 1\\.3 TLS_CHACHA20_POLY1305_SHA256", 120,
        "fetch -v -q -c /tmp/root.pem -o /dev/null %s/small.txt 2>&1 | grep -o 'TLS 1.3 TLS_[A-Z0-9_]*'", h13);
    ASK("fetch_name_wildcard", small, 120, "fetch -q -c /tmp/root.pem https://secure.ditto.test:%d/small.txt", p13);
    RUNF(300, "fetch -q -c /tmp/root.pem -o /tmp/big.txt %s/big.txt", h13);
    char *biglen = xasprintf("%zu", BIG_LEN);
    ask("fetch_big_size", "wc -c < /tmp/big.txt", biglen, 60);
    free(biglen);
    ask("fetch_big_last", "tail -1 /tmp/big.txt", "secure line 0025999 of the Ditto TLS test", 60);
    RUNF(120, "fetch -q -c /tmp/root.pem -o /tmp/ch.txt %s/chunked.txt", h13);
    ask("fetch_chunked", "wc -c < /tmp/ch.txt", "120000", 60);
    ASK("http_to_https", small, 120, "fetch -q -c /tmp/root.pem http://10.0.2.2:%d/to/https~10.0.2.2:%d/small.txt", pplain,
        p13);
    ASK("fetch_tls12_rsa", "TLS 1\\.2 ECDHE-RSA-(AES128-GCM-SHA256|AES256-GCM-SHA384|CHACHA20-POLY1305)", 120,
        "fetch -v -q -c /tmp/root.pem -o /dev/null https://10.0.2.2:%d/small.txt 2>&1 | grep -o 'TLS 1.2 ECDHE-RSA-[A-Z0-9-]*'",
        p12);
    ASK("tls_show", "2", 120, "tls -n -c /tmp/root.pem 10.0.2.2:%d 2>&1 | grep -c '인증서 [01]: '", p13);
    ASK("tls_pipe", small, 120,
        "printf 'GET /small.txt HTTP/1.0\\r\\n\\r\\n' | tls -c /tmp/root.pem 10.0.2.2:%d 2>/dev/null | tail -1", p13);
    ASK("refuse_unknown_root", "1", 120, "fetch %s/small.txt 2>&1 | grep -c '루트 인증서까지'", h13);
    ASK("refuse_wrong_name", "1", 120,
        "fetch -c /tmp/root.pem https://wrong.example:%d/small.txt 2>&1 | grep -c 'wrong.example의 것이 아닙니다'", p13);
    ASK("refuse_expired", "1", 120, "fetch -c /tmp/root.pem https://10.0.2.2:%d/small.txt 2>&1 | grep -c '기한이 지났습니다'",
        pold);
    ASK("insecure_warns", "1", 120, "fetch -k https://10.0.2.2:%d/small.txt 2>&1 | grep -c '확인하지 않았습니다'", pold);
    /* record an HTTPS download, stop the server, replay it bit for bit */
    RUNF(180, "ditto-rr record -o /tmp/https.drr fetch -q -c /tmp/root.pem %s/small.txt > /tmp/rec.txt", h13);
    https_stop(s13);
    ASK("server_gone", "1", 60, "fetch -q -t 5 -c /tmp/root.pem %s/small.txt > /dev/null 2>&1; echo $?", h13);
    run("ditto-rr replay /tmp/https.drr > /tmp/rep.txt", 180);
    ask("replay_same", "[ \"$(cksum < /tmp/rec.txt)\" = \"$(cksum < /tmp/rep.txt)\" ] && cat /tmp/rep.txt", small, 60);
#undef ASK
#undef RUNF
    type_line("poweroff");
    if (vm_wait_exit(&vmm, 30) < 0) {
        kill(vmm.pid, SIGKILL);
        waitpid(vmm.pid, NULL, 0);
        vmm.ended = true;
    }
    vm_close(&vmm);
    free(small), free(small_line), free(h13);
    (void)s12, (void)sold, (void)plain;
    remove_tree(d);
}

int main(int argc, char **argv)
{
    tool_name = "tlstest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    if (argc < 3) die("usage: tlstest crypto CRYPTOCHECK | client TLSCLIENT | vm KERNEL INITRD");
    const char *what = argv[1];
    if (!strcmp(what, "crypto")) crypto(argv[2]);
    else if (!strcmp(what, "client")) client(argv[2]);
    else if (!strcmp(what, "vm") && argc > 3) vm_part(argv[2], argv[3]);
    else die("unknown part %s", what);
    printf("tlstest %s: %d passed, %d failed\n", what, passed, failed);
    return failed ? 1 : 0;
}
