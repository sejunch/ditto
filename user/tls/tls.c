/*
 * tls.c: the TLS client.
 *
 * TLS 1.3 (RFC 8446) first, with TLS 1.2 (RFC 5246, with RFC 7627's
 * extended master secret and RFC 5746's renegotiation_info) for servers
 * that have nothing newer.  Both use ephemeral elliptic-curve keys only
 * (X25519, P-256, P-384) and AEAD ciphers only (AES-GCM, ChaCha20-
 * Poly1305), so every connection has forward secrecy and none uses the
 * CBC or RSA key exchange that broke older TLS.  A TLS 1.2 answer from a
 * server that says it speaks 1.3 (the downgrade sentinel) is refused.
 *
 * The server's certificate chain must reach a root in the trust store and
 * name the host (x509.c); the server proves it holds the key by signing
 * the handshake.  Client certificates are not offered: a server that asks
 * gets an empty list.  Session resumption, 0-RTT data and renegotiation
 * are left out on purpose.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tls.h"
#include "crypto.h"
#include "x509.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>

enum { CT_CCS = 20, CT_ALERT = 21, CT_HANDSHAKE = 22, CT_APP = 23 };
enum {
    HS_CLIENT_HELLO = 1, HS_SERVER_HELLO = 2, HS_NEW_SESSION_TICKET = 4, HS_ENCRYPTED_EXTENSIONS = 8,
    HS_CERTIFICATE = 11, HS_SERVER_KEY_EXCHANGE = 12, HS_CERTIFICATE_REQUEST = 13, HS_SERVER_HELLO_DONE = 14,
    HS_CERTIFICATE_VERIFY = 15, HS_CLIENT_KEY_EXCHANGE = 16, HS_FINISHED = 20, HS_KEY_UPDATE = 24,
    HS_MESSAGE_HASH = 254,
};
enum { GROUP_P256 = 0x17, GROUP_P384 = 0x18, GROUP_X25519 = 0x1d };
enum {      /* alerts */
    AL_CLOSE = 0, AL_UNEXPECTED = 10, AL_BAD_MAC = 20, AL_OVERFLOW = 22, AL_HANDSHAKE = 40, AL_BAD_CERT = 42,
    AL_UNSUPPORTED_CERT = 43, AL_EXPIRED = 45, AL_UNKNOWN_CA = 48, AL_DECODE = 50, AL_DECRYPT = 51,
    AL_PROTOCOL_VERSION = 70, AL_ILLEGAL = 47, AL_INTERNAL = 80, AL_MISSING_EXT = 109,
};

#define MAX_PLAIN 16384
#define MAX_CERTS 16

typedef struct {
    uint16_t id;
    const char *name;
    int tls13;                  /* 1: TLS 1.3 suite */
    int aead, keylen;
    const hash_alg *h;
    int key;                    /* TLS 1.2: KEY_RSA or 0 for ECDSA keys */
} suite;

static const suite suites[] = {
    { 0x1301, "TLS_AES_128_GCM_SHA256", 1, AEAD_AES_GCM, 16, &hash_sha256, 0 },
    { 0x1303, "TLS_CHACHA20_POLY1305_SHA256", 1, AEAD_CHACHA, 32, &hash_sha256, 0 },
    { 0x1302, "TLS_AES_256_GCM_SHA384", 1, AEAD_AES_GCM, 32, &hash_sha384, 0 },
    { 0xc02b, "ECDHE-ECDSA-AES128-GCM-SHA256", 0, AEAD_AES_GCM, 16, &hash_sha256, KEY_P256 },
    { 0xc02f, "ECDHE-RSA-AES128-GCM-SHA256", 0, AEAD_AES_GCM, 16, &hash_sha256, KEY_RSA },
    { 0xcca9, "ECDHE-ECDSA-CHACHA20-POLY1305", 0, AEAD_CHACHA, 32, &hash_sha256, KEY_P256 },
    { 0xcca8, "ECDHE-RSA-CHACHA20-POLY1305", 0, AEAD_CHACHA, 32, &hash_sha256, KEY_RSA },
    { 0xc02c, "ECDHE-ECDSA-AES256-GCM-SHA384", 0, AEAD_AES_GCM, 32, &hash_sha384, KEY_P256 },
    { 0xc030, "ECDHE-RSA-AES256-GCM-SHA384", 0, AEAD_AES_GCM, 32, &hash_sha384, KEY_RSA },
};

/* signature schemes we can check (RFC 8446 section 4.2.3) */
static const uint16_t sigschemes[] = { 0x0403, 0x0503, 0x0804, 0x0805, 0x0806, 0x0401, 0x0501, 0x0601, 0x0603 };

typedef struct {
    uint8_t *p;
    size_t n, cap;
} buf;

static void buf_add(buf *b, const void *p, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        b->p = realloc(b->p, b->cap);
        if (!b->p) abort();
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

static void buf_u8(buf *b, unsigned v) { uint8_t x = v; buf_add(b, &x, 1); }
static void buf_u16(buf *b, unsigned v) { uint8_t x[2] = { v >> 8, v }; buf_add(b, x, 2); }
static void buf_u24(buf *b, unsigned v) { uint8_t x[3] = { v >> 16, v >> 8, v }; buf_add(b, x, 3); }
/* a length to fill in later: returns where it is */
static size_t buf_len16(buf *b) { buf_u16(b, 0); return b->n; }
static void buf_end16(buf *b, size_t at) { size_t n = b->n - at; b->p[at - 2] = n >> 8; b->p[at - 1] = n; }

typedef struct {
    const uint8_t *p, *end;
    bool bad;
} rd;

static unsigned rd_u8(rd *r) { if (r->end - r->p < 1) { r->bad = true; return 0; } return *r->p++; }
static unsigned rd_u16(rd *r) { unsigned v = rd_u8(r) << 8; return v | rd_u8(r); }
static unsigned rd_u24(rd *r) { unsigned v = rd_u16(r) << 8; return v | rd_u8(r); }
static const uint8_t *rd_bytes(rd *r, size_t n)
{
    if ((size_t)(r->end - r->p) < n) { r->bad = true; r->p = r->end; return NULL; }
    const uint8_t *p = r->p;
    r->p += n;
    return p;
}
static rd rd_sub(rd *r, size_t n)
{
    const uint8_t *p = rd_bytes(r, n);
    rd s = { p, p ? p + n : NULL, !p };
    if (!p) s.p = s.end = (const uint8_t *)"";
    return s;
}

typedef struct {
    aead_ctx aead;
    uint8_t iv[12];
    uint64_t seq;
    bool on;
} direction;

struct tls {
    int fd;
    char host[256];
    struct tls_config cfg;
    trust_store trust;
    int version;                /* 0x0304 or 0x0303 */
    const suite *s;
    int group;
    direction rd, wr;
    /* the last record read: its plain text */
    uint8_t rec[5 + MAX_PLAIN + 2048];
    uint8_t *plain;
    size_t plen, poff;
    int ptype;
    buf hs;                     /* handshake bytes read but not yet taken */
    buf transcript;
    /* TLS 1.3 */
    uint8_t s_traffic[HASH_MAX], c_traffic[HASH_MAX];
    /* the key exchange */
    uint8_t x25519_priv[32], p256_priv[32], p384_priv[48];
    uint8_t client_random[32], server_random[32];
    uint8_t session_id[32];
    cert chain[MAX_CERTS];
    int nchain;
    buf certdata;
    bool ems, cert_requested;
    uint8_t cert_req_ctx[256];
    size_t cert_req_ctx_len;
    bool ended, clean_end, failed, hello_sent;
    char err[256], info[160];
};

static void fail(struct tls *t, const char *fmt, ...)
{
    if (t->failed) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t->err, sizeof t->err, fmt, ap);
    va_end(ap);
    t->failed = true;
}

/* ---- the record layer ---- */

static bool write_all(struct tls *t, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t k = write(t->fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            fail(t, "보내지 못했습니다: %s", strerror(errno));
            return false;
        }
        p += k;
        n -= (size_t)k;
    }
    return true;
}

static void nonce_for(const direction *d, uint8_t nonce[12])
{
    memcpy(nonce, d->iv, 12);
    for (int i = 0; i < 8; i++) nonce[11 - i] ^= (uint8_t)(d->seq >> (8 * i));
}

static bool send_record(struct tls *t, int type, const uint8_t *data, size_t n)
{
    static uint8_t out[5 + MAX_PLAIN + 64];
    do {
        size_t k = n < MAX_PLAIN ? n : MAX_PLAIN;
        size_t len;
        out[0] = type;
        out[1] = 3;
        /* only the first ClientHello may say TLS 1.0 on the record; after a
         * HelloRetryRequest the record layer is already TLS 1.2 (RFC 8446 5.1) */
        out[2] = type == CT_HANDSHAKE && !t->hello_sent ? 1 : 3;
        if (!t->wr.on) {
            memcpy(out + 5, data, k);
            len = k;
        } else if (t->version == 0x0304) {
            /* inner plain text: data || type; the outer type is application data */
            uint8_t inner[MAX_PLAIN + 1], nonce[12];
            memcpy(inner, data, k);
            inner[k] = type;
            out[0] = CT_APP;
            len = k + 1 + 16;
            out[3] = len >> 8;
            out[4] = len;
            nonce_for(&t->wr, nonce);
            aead_seal(&t->wr.aead, nonce, out, 5, inner, k + 1, out + 5, out + 5 + k + 1);
        } else {
            uint8_t nonce[12], aad[13];
            for (int i = 0; i < 8; i++) aad[i] = (uint8_t)(t->wr.seq >> (56 - 8 * i));
            aad[8] = type; aad[9] = 3; aad[10] = 3; aad[11] = k >> 8; aad[12] = k;
            size_t ex = 0;
            if (t->s->aead == AEAD_AES_GCM) {
                memcpy(nonce, t->wr.iv, 4);
                memcpy(nonce + 4, aad, 8);          /* the explicit part: the sequence number */
                memcpy(out + 5, aad, 8);
                ex = 8;
            } else {
                nonce_for(&t->wr, nonce);
            }
            aead_seal(&t->wr.aead, nonce, aad, 13, data, k, out + 5 + ex, out + 5 + ex + k);
            len = ex + k + 16;
        }
        if (t->wr.on) t->wr.seq++;
        out[3] = len >> 8;
        out[4] = len;
        if (!write_all(t, out, 5 + len)) return false;
        t->hello_sent = true;
        data += k;
        n -= k;
    } while (n);
    return true;
}

static void send_alert(struct tls *t, int desc)
{
    uint8_t a[2] = { desc == AL_CLOSE ? 1 : 2, desc };
    bool was = t->failed;
    t->failed = false;
    send_record(t, CT_ALERT, a, 2);
    t->failed = was;
}

static bool read_full(struct tls *t, uint8_t *p, size_t n, bool eof_ok)
{
    size_t got = 0;
    while (got < n) {
        ssize_t k = read(t->fd, p + got, n - got);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) {
            fail(t, errno == EAGAIN || errno == EWOULDBLOCK ? "서버가 답하지 않습니다 (시간 초과)" : "받지 못했습니다: %s",
                 strerror(errno));
            return false;
        }
        if (k == 0) {
            if (!(eof_ok && got == 0)) fail(t, "서버가 연결을 닫았습니다");
            return false;
        }
        got += (size_t)k;
    }
    return true;
}

static const char *alert_name(int d)
{
    switch (d) {
    case AL_HANDSHAKE: return "handshake_failure";
    case AL_BAD_CERT: return "bad_certificate";
    case AL_UNKNOWN_CA: return "unknown_ca";
    case AL_PROTOCOL_VERSION: return "protocol_version";
    case AL_DECODE: return "decode_error";
    case AL_DECRYPT: return "decrypt_error";
    case AL_BAD_MAC: return "bad_record_mac";
    case AL_ILLEGAL: return "illegal_parameter";
    case AL_MISSING_EXT: return "missing_extension";
    case 112: return "unrecognized_name";
    case 120: return "no_application_protocol";
    case 71: return "insufficient_security";
    case AL_INTERNAL: return "internal_error";
    }
    return "?";
}

/* Reads one record into t->plain; false at the end or on an error.
 * Alerts end the connection here; change_cipher_spec is passed up. */
static bool read_record(struct tls *t)
{
    uint8_t *h = t->rec;
    for (;;) {
        if (!read_full(t, h, 5, true)) {
            if (!t->failed) t->ended = true;
            return false;
        }
        size_t len = h[3] << 8 | h[4];
        int type = h[0];
        if (h[1] != 3 || len > MAX_PLAIN + 2048 || type < CT_CCS || type > CT_APP) {
            fail(t, "TLS가 아닌 답이 왔습니다");
            send_alert(t, AL_DECODE);
            return false;
        }
        if (!read_full(t, h + 5, len, false)) return false;
        uint8_t *body = h + 5;
        if (type == CT_CCS) {
            /* TLS 1.3 sends it only for middleboxes; TLS 1.2 uses it to switch keys */
            if (len != 1 || body[0] != 1) { fail(t, "잘못된 change_cipher_spec"); return false; }
            if (t->version == 0x0304 || !t->version) continue;
            t->plain = body; t->plen = 1; t->poff = 0; t->ptype = CT_CCS;
            return true;
        }
        if (!t->rd.on) {
            if (type == CT_APP) { fail(t, "암호화되지 않은 데이터가 왔습니다"); send_alert(t, AL_UNEXPECTED); return false; }
            t->plain = body; t->plen = len; t->poff = 0; t->ptype = type;
        } else if (t->version == 0x0304) {
            uint8_t nonce[12];
            if (type != CT_APP || len < 17) { fail(t, "잘못된 레코드"); send_alert(t, AL_UNEXPECTED); return false; }
            nonce_for(&t->rd, nonce);
            if (!aead_open(&t->rd.aead, nonce, h, 5, body, len - 16, body + len - 16, body)) {
                fail(t, "받은 데이터가 위조되었거나 깨졌습니다");
                send_alert(t, AL_BAD_MAC);
                return false;
            }
            t->rd.seq++;
            size_t n = len - 16;
            while (n && !body[n - 1]) n--;                  /* padding */
            if (!n) { fail(t, "잘못된 레코드"); send_alert(t, AL_UNEXPECTED); return false; }
            t->ptype = body[n - 1];
            t->plain = body; t->plen = n - 1; t->poff = 0;
            if (t->ptype != CT_HANDSHAKE && t->ptype != CT_APP && t->ptype != CT_ALERT) {
                fail(t, "잘못된 레코드"); send_alert(t, AL_UNEXPECTED); return false;
            }
        } else {
            uint8_t nonce[12], aad[13];
            size_t ex = t->s->aead == AEAD_AES_GCM ? 8 : 0;
            if (len < ex + 16) { fail(t, "잘못된 레코드"); send_alert(t, AL_DECODE); return false; }
            size_t n = len - ex - 16;
            for (int i = 0; i < 8; i++) aad[i] = (uint8_t)(t->rd.seq >> (56 - 8 * i));
            aad[8] = type; aad[9] = 3; aad[10] = 3; aad[11] = n >> 8; aad[12] = n;
            if (ex) { memcpy(nonce, t->rd.iv, 4); memcpy(nonce + 4, body, 8); }
            else nonce_for(&t->rd, nonce);
            if (!aead_open(&t->rd.aead, nonce, aad, 13, body + ex, n, body + ex + n, body + ex)) {
                fail(t, "받은 데이터가 위조되었거나 깨졌습니다");
                send_alert(t, AL_BAD_MAC);
                return false;
            }
            t->rd.seq++;
            t->plain = body + ex; t->plen = n; t->poff = 0; t->ptype = type;
        }
        if (t->ptype == CT_ALERT) {
            if (t->plen != 2) { fail(t, "잘못된 알림"); return false; }
            int desc = t->plain[1];
            if (desc == AL_CLOSE) {
                t->ended = t->clean_end = true;
                return false;
            }
            if (desc == 90) continue;                       /* user_canceled: a close_notify follows */
            fail(t, "서버가 연결을 끊었습니다 (%s, %d)", alert_name(desc), desc);
            return false;
        }
        if (t->ptype == CT_APP && !t->plen) continue;
        return true;
    }
}

/* The next handshake message: type, body; added to the transcript. */
static bool next_hs(struct tls *t, int *type, uint8_t **body, size_t *len)
{
    for (;;) {
        if (t->hs.n >= 4) {
            size_t n = t->hs.p[1] << 16 | t->hs.p[2] << 8 | t->hs.p[3];
            if (n > 1 << 17) { fail(t, "핸드셰이크 메시지가 너무 깁니다"); send_alert(t, AL_DECODE); return false; }
            if (t->hs.n >= 4 + n) {
                static uint8_t msg[4 + (1 << 17)];
                memcpy(msg, t->hs.p, 4 + n);
                memmove(t->hs.p, t->hs.p + 4 + n, t->hs.n - 4 - n);
                t->hs.n -= 4 + n;
                if (msg[0] != HS_KEY_UPDATE && !(msg[0] == HS_NEW_SESSION_TICKET && t->version == 0x0304))
                    buf_add(&t->transcript, msg, 4 + n);
#ifdef TLS_DEBUG
                fprintf(stderr, "tls: <- handshake %d (%zu bytes)\n", msg[0], n);
#endif
                *type = msg[0];
                *body = msg + 4;
                *len = n;
                return true;
            }
        }
        if (!read_record(t)) {
            if (!t->failed) fail(t, "핸드셰이크 중에 연결이 끝났습니다");
            return false;
        }
        if (t->ptype != CT_HANDSHAKE) {
            fail(t, "핸드셰이크 중에 다른 데이터가 왔습니다");
            send_alert(t, AL_UNEXPECTED);
            return false;
        }
        buf_add(&t->hs, t->plain, t->plen);
        t->plen = 0;
    }
}

static bool expect_hs(struct tls *t, int want, uint8_t **body, size_t *len)
{
    int type;
    if (!next_hs(t, &type, body, len)) return false;
    if (type != want) {
        fail(t, "핸드셰이크 순서가 맞지 않습니다 (%d 대신 %d)", want, type);
        send_alert(t, AL_UNEXPECTED);
        return false;
    }
    return true;
}

static bool send_hs(struct tls *t, int type, const buf *body)
{
    buf m = { 0 };
    buf_u8(&m, type);
    buf_u24(&m, body ? body->n : 0);
    if (body) buf_add(&m, body->p, body->n);
    buf_add(&t->transcript, m.p, m.n);
#ifdef TLS_DEBUG
    fprintf(stderr, "tls: -> handshake %d (%zu bytes)\n", type, m.n - 4);
#endif
    bool ok = send_record(t, CT_HANDSHAKE, m.p, m.n);
    free(m.p);
    return ok;
}

static void transcript_hash(struct tls *t, uint8_t *out) { hash(t->s->h, t->transcript.p, t->transcript.n, out); }

/* ---- TLS 1.3 key schedule ---- */

static void expand_label(const hash_alg *h, const uint8_t *secret, const char *label, const uint8_t *ctx, size_t clen,
                         uint8_t *out, size_t olen)
{
    uint8_t info[2 + 1 + 255 + 1 + 255];
    size_t ll = strlen(label), n = 0;
    info[n++] = olen >> 8;
    info[n++] = olen;
    info[n++] = 6 + ll;
    memcpy(info + n, "tls13 ", 6); n += 6;
    memcpy(info + n, label, ll); n += ll;
    info[n++] = clen;
    if (clen) memcpy(info + n, ctx, clen);
    n += clen;
    hkdf_expand(h, secret, info, n, out, olen);
}

static void derive_secret(struct tls *t, const uint8_t *secret, const char *label, uint8_t *out)
{
    uint8_t th[HASH_MAX];
    transcript_hash(t, th);
    expand_label(t->s->h, secret, label, th, t->s->h->len, out, t->s->h->len);
}

static void set_keys13(struct tls *t, direction *d, const uint8_t *secret)
{
    uint8_t key[32];
    expand_label(t->s->h, secret, "key", NULL, 0, key, t->s->keylen);
    expand_label(t->s->h, secret, "iv", NULL, 0, d->iv, 12);
    aead_init(&d->aead, t->s->aead, key, t->s->keylen);
    d->seq = 0;
    d->on = true;
    secure_zero(key, sizeof key);
}

/* ---- the server's certificate ---- */

static bool take_certificates(struct tls *t, uint8_t *body, size_t len)
{
    rd r = { body, body + len, false };
    if (t->version == 0x0304) {
        rd ctx = rd_sub(&r, rd_u8(&r));
        (void)ctx;
    }
    rd list = rd_sub(&r, rd_u24(&r));
    if (r.bad || r.p != r.end) goto bad;
    /* keep copies: the message buffer is reused */
    t->certdata.n = 0;
    size_t offs[MAX_CERTS], lens[MAX_CERTS];
    int n = 0;
    while (list.p < list.end && !list.bad) {
        size_t cl = rd_u24(&list);
        const uint8_t *c = rd_bytes(&list, cl);
        if (t->version == 0x0304) rd_sub(&list, rd_u16(&list));     /* per-certificate extensions */
        if (!c || list.bad) goto bad;
        if (n == MAX_CERTS) continue;
        offs[n] = t->certdata.n;
        lens[n] = cl;
        buf_add(&t->certdata, c, cl);
        n++;
    }
    if (!n) {
        fail(t, "서버가 인증서를 보내지 않았습니다");
        send_alert(t, AL_BAD_CERT);
        return false;
    }
    for (int i = 0; i < n; i++)
        if (!cert_parse(&t->chain[i], t->certdata.p + offs[i], lens[i])) {
            if (i == 0) {
                fail(t, "서버의 인증서를 읽을 수 없습니다");
                send_alert(t, AL_BAD_CERT);
                return false;
            }
            memset(&t->chain[i], 0, sizeof t->chain[i]);   /* an extra we cannot read: never used */
            t->chain[i].subject = (slice){ (const uint8_t *)"", 0 };
        }
    t->nchain = n;
    if (t->cfg.insecure) return true;
    char why[200];
    if (!cert_check_chain(t->chain, n, &t->trust, t->host, time(NULL), why, sizeof why)) {
        fail(t, "%s", why);
        send_alert(t, AL_BAD_CERT);
        return false;
    }
    return true;
bad:
    fail(t, "인증서 메시지를 읽을 수 없습니다");
    send_alert(t, AL_DECODE);
    return false;
}

static int scheme_sig(int scheme, int key, bool tls13)
{
    switch (scheme) {
    case 0x0403: return (key == KEY_P256 || !tls13) ? SIG_ECDSA_SHA256 : SIG_NONE;
    case 0x0503: return (key == KEY_P384 || !tls13) ? SIG_ECDSA_SHA384 : SIG_NONE;
    case 0x0603: return tls13 ? SIG_NONE : SIG_ECDSA_SHA512;
    case 0x0804: return SIG_RSA_PSS_SHA256;
    case 0x0805: return SIG_RSA_PSS_SHA384;
    case 0x0806: return SIG_RSA_PSS_SHA512;
    case 0x0401: return tls13 ? SIG_NONE : SIG_RSA_PKCS1_SHA256;
    case 0x0501: return tls13 ? SIG_NONE : SIG_RSA_PKCS1_SHA384;
    case 0x0601: return tls13 ? SIG_NONE : SIG_RSA_PKCS1_SHA512;
    }
    return SIG_NONE;
}

static bool check_signature(struct tls *t, int scheme, const uint8_t *msg, size_t mlen, const uint8_t *sig, size_t slen)
{
    int s = scheme_sig(scheme, t->chain[0].key, t->version == 0x0304);
    if (s == SIG_NONE) {
        fail(t, "서버가 모르는 서명 방식을 썼습니다 (0x%04x)", scheme);
        send_alert(t, AL_ILLEGAL);
        return false;
    }
    if (!cert_verify_sig(&t->chain[0], s, msg, mlen, sig, slen)) {
        fail(t, "서버의 서명이 맞지 않습니다 (인증서의 키를 가진 서버가 아닙니다)");
        send_alert(t, AL_DECRYPT);
        return false;
    }
    return true;
}

/* ---- key exchange ---- */

static bool share_for(struct tls *t, int group, buf *b)
{
    uint8_t pub[1 + 2 * 48];
    switch (group) {
    case GROUP_X25519:
        random_bytes(t->x25519_priv, 32);
        x25519_base(pub, t->x25519_priv);
        buf_add(b, pub, 32);
        return true;
    case GROUP_P256:
        if (!ec_keygen(&ec_p256, t->p256_priv, pub)) return false;
        buf_add(b, pub, 65);
        return true;
    case GROUP_P384:
        if (!ec_keygen(&ec_p384, t->p384_priv, pub)) return false;
        buf_add(b, pub, 97);
        return true;
    }
    return false;
}

/* the shared secret with the server's share; its length, or 0 */
static size_t shared_secret(struct tls *t, int group, const uint8_t *peer, size_t plen, uint8_t *out)
{
    switch (group) {
    case GROUP_X25519: {
        static const uint8_t zero[32];
        if (plen != 32) return 0;
        x25519(out, t->x25519_priv, peer);
        return ct_equal(out, zero, 32) ? 0 : 32;        /* a small-order point */
    }
    case GROUP_P256:
        return ec_ecdh(&ec_p256, t->p256_priv, peer, plen, out) ? 32 : 0;
    case GROUP_P384:
        return ec_ecdh(&ec_p384, t->p384_priv, peer, plen, out) ? 48 : 0;
    }
    return 0;
}

static const char *group_name(int g)
{
    return g == GROUP_X25519 ? "X25519" : g == GROUP_P256 ? "P-256" : g == GROUP_P384 ? "P-384" : "?";
}

/* ---- ClientHello ---- */

static bool host_is_name(const char *h)
{
    uint8_t ip[16];
    return inet_pton(AF_INET, h, ip) != 1 && inet_pton(AF_INET6, h, ip) != 1;
}

static bool send_client_hello(struct tls *t, int share_group, const uint8_t *cookie, size_t cookie_len)
{
    bool tls13 = t->cfg.max_version >= 0x0304;
    buf b = { 0 };
    buf_u16(&b, 0x0303);
    buf_add(&b, t->client_random, 32);
    buf_u8(&b, 32);
    buf_add(&b, t->session_id, 32);
    size_t at = buf_len16(&b);
    for (size_t i = 0; i < sizeof suites / sizeof *suites; i++)
        if (tls13 || !suites[i].tls13) buf_u16(&b, suites[i].id);
    buf_u16(&b, 0x00ff);                            /* TLS_EMPTY_RENEGOTIATION_INFO_SCSV */
    buf_end16(&b, at);
    buf_u8(&b, 1);
    buf_u8(&b, 0);                                  /* no compression */
    size_t ext = buf_len16(&b), e;
    if (host_is_name(t->host)) {                    /* server_name */
        buf_u16(&b, 0);
        e = buf_len16(&b);
        size_t l = buf_len16(&b);
        buf_u8(&b, 0);
        buf_u16(&b, strlen(t->host));
        buf_add(&b, t->host, strlen(t->host));
        buf_end16(&b, l);
        buf_end16(&b, e);
    }
    buf_u16(&b, 10);                                /* supported_groups */
    e = buf_len16(&b);
    size_t l = buf_len16(&b);
    buf_u16(&b, GROUP_X25519);
    buf_u16(&b, GROUP_P256);
    buf_u16(&b, GROUP_P384);
    buf_end16(&b, l);
    buf_end16(&b, e);
    buf_u16(&b, 11);                                /* ec_point_formats: uncompressed */
    buf_u16(&b, 2);
    buf_u8(&b, 1);
    buf_u8(&b, 0);
    buf_u16(&b, 13);                                /* signature_algorithms */
    e = buf_len16(&b);
    l = buf_len16(&b);
    for (size_t i = 0; i < sizeof sigschemes / sizeof *sigschemes; i++) buf_u16(&b, sigschemes[i]);
    buf_end16(&b, l);
    buf_end16(&b, e);
    if (t->cfg.alpn) {                              /* application_layer_protocol_negotiation */
        size_t al = strlen(t->cfg.alpn);
        buf_u16(&b, 16);
        e = buf_len16(&b);
        l = buf_len16(&b);
        buf_u8(&b, al);
        buf_add(&b, t->cfg.alpn, al);
        buf_end16(&b, l);
        buf_end16(&b, e);
    }
    buf_u16(&b, 23);                                /* extended_master_secret */
    buf_u16(&b, 0);
    buf_u16(&b, 0xff01);                            /* renegotiation_info: none yet */
    buf_u16(&b, 1);
    buf_u8(&b, 0);
    if (tls13) {
        buf_u16(&b, 43);                            /* supported_versions */
        buf_u16(&b, 5);
        buf_u8(&b, 4);
        buf_u16(&b, 0x0304);
        buf_u16(&b, 0x0303);
        if (cookie_len) {
            buf_u16(&b, 44);                        /* cookie, from a HelloRetryRequest */
            e = buf_len16(&b);
            buf_u16(&b, cookie_len);
            buf_add(&b, cookie, cookie_len);
            buf_end16(&b, e);
        }
        buf_u16(&b, 51);                            /* key_share */
        e = buf_len16(&b);
        l = buf_len16(&b);
        buf_u16(&b, share_group);
        size_t k = buf_len16(&b);
        if (!share_for(t, share_group, &b)) { free(b.p); fail(t, "키를 만들지 못했습니다"); return false; }
        buf_end16(&b, k);
        buf_end16(&b, l);
        buf_end16(&b, e);
    }
    /* Some old middleboxes hang on a ClientHello of 256 to 511 bytes:
     * pad it to 512, as browsers do (RFC 7685). */
    size_t total = 4 + b.n;
    if (total > 0xff && total < 0x200) {
        size_t pad = 0x200 - total;
        pad = pad >= 5 ? pad - 4 : 1;
        buf_u16(&b, 21);
        buf_u16(&b, pad);
        uint8_t zero[512] = { 0 };
        buf_add(&b, zero, pad);
    }
    buf_end16(&b, ext);
    bool ok = send_hs(t, HS_CLIENT_HELLO, &b);
    free(b.p);
    return ok;
}

/* ---- TLS 1.3 ---- */

static bool finished_ok(struct tls *t, const uint8_t *base, const uint8_t *got, size_t len, const uint8_t *th)
{
    uint8_t fk[HASH_MAX], want[HASH_MAX];
    size_t hl = t->s->h->len;
    expand_label(t->s->h, base, "finished", NULL, 0, fk, hl);
    hmac(t->s->h, fk, hl, th, hl, want);
    return len == hl && ct_equal(want, got, hl);
}

static bool handshake13(struct tls *t, const uint8_t *share, size_t share_len)
{
    const hash_alg *h = t->s->h;
    size_t hl = h->len;
    uint8_t shared[48], secret[HASH_MAX], derived[HASH_MAX], hs_secret[HASH_MAX], c_hs[HASH_MAX], s_hs[HASH_MAX];
    size_t sl = shared_secret(t, t->group, share, share_len, shared);
    if (!sl) {
        fail(t, "서버의 키 공유 값이 잘못되었습니다");
        send_alert(t, AL_ILLEGAL);
        return false;
    }
    static const uint8_t zero[HASH_MAX];
    uint8_t empty[HASH_MAX];
    hash(h, "", 0, empty);
    hkdf_extract(h, NULL, 0, zero, hl, secret);                     /* early secret, no PSK */
    expand_label(h, secret, "derived", empty, hl, derived, hl);
    hkdf_extract(h, derived, hl, shared, sl, hs_secret);
    derive_secret(t, hs_secret, "c hs traffic", c_hs);
    derive_secret(t, hs_secret, "s hs traffic", s_hs);
    secure_zero(shared, sizeof shared);
    set_keys13(t, &t->rd, s_hs);

    uint8_t *body;
    size_t len;
    int type;
    /* EncryptedExtensions */
    if (!expect_hs(t, HS_ENCRYPTED_EXTENSIONS, &body, &len)) return false;
    /* CertificateRequest?, Certificate, CertificateVerify */
    if (!next_hs(t, &type, &body, &len)) return false;
    if (type == HS_CERTIFICATE_REQUEST) {
        rd r = { body, body + len, false };
        size_t cl = rd_u8(&r);
        const uint8_t *c = rd_bytes(&r, cl);
        if (!c) { fail(t, "잘못된 인증서 요청"); send_alert(t, AL_DECODE); return false; }
        memcpy(t->cert_req_ctx, c, cl);
        t->cert_req_ctx_len = cl;
        t->cert_requested = true;
        if (!next_hs(t, &type, &body, &len)) return false;
    }
    if (type != HS_CERTIFICATE) {
        fail(t, "서버가 인증서를 보내지 않았습니다");
        send_alert(t, AL_UNEXPECTED);
        return false;
    }
    if (!take_certificates(t, body, len)) return false;
    uint8_t th[HASH_MAX];
    transcript_hash(t, th);
    if (!expect_hs(t, HS_CERTIFICATE_VERIFY, &body, &len)) return false;
    {
        rd r = { body, body + len, false };
        int scheme = rd_u16(&r);
        size_t sl2 = rd_u16(&r);
        const uint8_t *sig = rd_bytes(&r, sl2);
        if (!sig || r.p != r.end) { fail(t, "잘못된 CertificateVerify"); send_alert(t, AL_DECODE); return false; }
        uint8_t content[64 + 34 + HASH_MAX];
        memset(content, 0x20, 64);
        memcpy(content + 64, "TLS 1.3, server CertificateVerify", 34);   /* with its 0 */
        memcpy(content + 98, th, hl);
        if (!check_signature(t, scheme, content, 98 + hl, sig, sl2)) return false;
    }
    /* Finished */
    transcript_hash(t, th);
    if (!expect_hs(t, HS_FINISHED, &body, &len)) return false;
    if (!finished_ok(t, s_hs, body, len, th)) {
        fail(t, "서버의 Finished가 맞지 않습니다");
        send_alert(t, AL_DECRYPT);
        return false;
    }
    /* application secrets, from the transcript through the server's Finished */
    uint8_t master[HASH_MAX];
    expand_label(h, hs_secret, "derived", empty, hl, derived, hl);
    hkdf_extract(h, derived, hl, zero, hl, master);
    derive_secret(t, master, "c ap traffic", t->c_traffic);
    derive_secret(t, master, "s ap traffic", t->s_traffic);
    /* our side: change_cipher_spec (for middleboxes), then encrypted */
    static const uint8_t ccs = 1;
    int v = t->version;
    t->version = 0x0303;                            /* sent as a plain record */
    bool ok = send_record(t, CT_CCS, &ccs, 1);
    t->version = v;
    if (!ok) return false;
    set_keys13(t, &t->wr, c_hs);
    if (t->cert_requested) {
        buf c = { 0 };
        buf_u8(&c, t->cert_req_ctx_len);
        buf_add(&c, t->cert_req_ctx, t->cert_req_ctx_len);
        buf_u24(&c, 0);
        ok = send_hs(t, HS_CERTIFICATE, &c);
        free(c.p);
        if (!ok) return false;
    }
    uint8_t fk[HASH_MAX], fin[HASH_MAX];
    transcript_hash(t, th);
    expand_label(h, c_hs, "finished", NULL, 0, fk, hl);
    hmac(h, fk, hl, th, hl, fin);
    buf f = { 0 };
    buf_add(&f, fin, hl);
    ok = send_hs(t, HS_FINISHED, &f);
    free(f.p);
    if (!ok) return false;
    set_keys13(t, &t->wr, t->c_traffic);
    set_keys13(t, &t->rd, t->s_traffic);
    secure_zero(hs_secret, sizeof hs_secret);
    secure_zero(master, sizeof master);
    return true;
}

/* ---- TLS 1.2 ---- */

static bool handshake12(struct tls *t)
{
    const hash_alg *h = t->s->h;
    uint8_t *body;
    size_t len;
    int type;
    if (!expect_hs(t, HS_CERTIFICATE, &body, &len) || !take_certificates(t, body, len)) return false;
    int want = t->s->key;
    int have = t->chain[0].key;
    if ((want == KEY_RSA) != (have == KEY_RSA)) {
        fail(t, "인증서의 키가 고른 방식과 맞지 않습니다");
        send_alert(t, AL_ILLEGAL);
        return false;
    }
    if (!expect_hs(t, HS_SERVER_KEY_EXCHANGE, &body, &len)) return false;
    rd r = { body, body + len, false };
    const uint8_t *params = r.p;
    int curve_type = rd_u8(&r), group = rd_u16(&r);
    size_t pl = rd_u8(&r);
    const uint8_t *point = rd_bytes(&r, pl);
    size_t params_len = r.p - params;
    int scheme = rd_u16(&r);
    size_t sl = rd_u16(&r);
    const uint8_t *sig = rd_bytes(&r, sl);
    if (r.bad || r.p != r.end || curve_type != 3 || !point) {
        fail(t, "잘못된 ServerKeyExchange");
        send_alert(t, AL_DECODE);
        return false;
    }
    if (group != GROUP_X25519 && group != GROUP_P256 && group != GROUP_P384) {
        fail(t, "서버가 모르는 곡선을 골랐습니다");
        send_alert(t, AL_ILLEGAL);
        return false;
    }
    t->group = group;
    {
        uint8_t *signed_data = malloc(64 + params_len);
        memcpy(signed_data, t->client_random, 32);
        memcpy(signed_data + 32, t->server_random, 32);
        memcpy(signed_data + 64, params, params_len);
        bool ok = check_signature(t, scheme, signed_data, 64 + params_len, sig, sl);
        free(signed_data);
        if (!ok) return false;
    }
    if (!next_hs(t, &type, &body, &len)) return false;
    if (type == HS_CERTIFICATE_REQUEST) {
        t->cert_requested = true;
        if (!next_hs(t, &type, &body, &len)) return false;
    }
    if (type != HS_SERVER_HELLO_DONE) {
        fail(t, "핸드셰이크 순서가 맞지 않습니다");
        send_alert(t, AL_UNEXPECTED);
        return false;
    }
    if (t->cert_requested) {
        buf c = { 0 };
        buf_u24(&c, 0);
        bool ok = send_hs(t, HS_CERTIFICATE, &c);
        free(c.p);
        if (!ok) return false;
    }
    /* our share, and the pre-master secret */
    buf kx = { 0 }, share = { 0 };
    if (!share_for(t, group, &share)) { fail(t, "키를 만들지 못했습니다"); return false; }
    buf_u8(&kx, share.n);
    buf_add(&kx, share.p, share.n);
    free(share.p);
    uint8_t pms[48];
    size_t pmslen = shared_secret(t, group, point, pl, pms);
    if (!pmslen) {
        free(kx.p);
        fail(t, "서버의 키 공유 값이 잘못되었습니다");
        send_alert(t, AL_ILLEGAL);
        return false;
    }
    bool ok = send_hs(t, HS_CLIENT_KEY_EXCHANGE, &kx);
    free(kx.p);
    if (!ok) return false;
    uint8_t master[48], seed[64];
    if (t->ems) {
        uint8_t sh[HASH_MAX];
        transcript_hash(t, sh);
        tls12_prf(h, pms, pmslen, "extended master secret", sh, h->len, master, 48);
    } else {
        memcpy(seed, t->client_random, 32);
        memcpy(seed + 32, t->server_random, 32);
        tls12_prf(h, pms, pmslen, "master secret", seed, 64, master, 48);
    }
    secure_zero(pms, sizeof pms);
    /* keys: client key, server key, client IV, server IV */
    uint8_t block[2 * 32 + 2 * 12];
    memcpy(seed, t->server_random, 32);
    memcpy(seed + 32, t->client_random, 32);
    size_t kl = t->s->keylen, ivl = t->s->aead == AEAD_AES_GCM ? 4 : 12;
    tls12_prf(h, master, 48, "key expansion", seed, 64, block, 2 * kl + 2 * ivl);
    aead_init(&t->wr.aead, t->s->aead, block, kl);
    aead_init(&t->rd.aead, t->s->aead, block + kl, kl);
    memset(t->wr.iv, 0, 12);
    memset(t->rd.iv, 0, 12);
    memcpy(t->wr.iv, block + 2 * kl, ivl);
    memcpy(t->rd.iv, block + 2 * kl + ivl, ivl);
    secure_zero(block, sizeof block);
    static const uint8_t ccs = 1;
    if (!send_record(t, CT_CCS, &ccs, 1)) return false;
    t->wr.on = true;
    t->wr.seq = 0;
    uint8_t th[HASH_MAX], fin[12];
    transcript_hash(t, th);
    tls12_prf(h, master, 48, "client finished", th, h->len, fin, 12);
    buf f = { 0 };
    buf_add(&f, fin, 12);
    ok = send_hs(t, HS_FINISHED, &f);
    free(f.p);
    if (!ok) return false;
    /* the server's change_cipher_spec and Finished */
    if (!read_record(t)) {
        if (!t->failed) fail(t, "핸드셰이크 중에 연결이 끝났습니다");
        return false;
    }
    if (t->ptype != CT_CCS || t->hs.n) {
        fail(t, "핸드셰이크 순서가 맞지 않습니다");
        send_alert(t, AL_UNEXPECTED);
        return false;
    }
    t->rd.on = true;
    t->rd.seq = 0;
    transcript_hash(t, th);
    tls12_prf(h, master, 48, "server finished", th, h->len, fin, 12);
    if (!expect_hs(t, HS_FINISHED, &body, &len)) return false;
    if (len != 12 || !ct_equal(body, fin, 12)) {
        fail(t, "서버의 Finished가 맞지 않습니다");
        send_alert(t, AL_DECRYPT);
        return false;
    }
    secure_zero(master, sizeof master);
    return true;
}

/* ---- the handshake ---- */

static const uint8_t hrr_random[32] = {
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c,
};

static bool handshake(struct tls *t)
{
    random_bytes(t->client_random, 32);
    random_bytes(t->session_id, 32);
    t->group = GROUP_X25519;
    if (!send_client_hello(t, t->group, NULL, 0)) return false;
    bool retried = false;
    for (;;) {
        uint8_t *body;
        size_t len;
        if (!expect_hs(t, HS_SERVER_HELLO, &body, &len)) return false;
        rd r = { body, body + len, false };
        int legacy = rd_u16(&r);
        const uint8_t *random = rd_bytes(&r, 32);
        size_t sidl = rd_u8(&r);
        const uint8_t *sid = rd_bytes(&r, sidl);
        int cs = rd_u16(&r), comp = rd_u8(&r);
        rd exts = { (const uint8_t *)"", (const uint8_t *)"", false };
        if (r.p < r.end) exts = rd_sub(&r, rd_u16(&r));
        if (r.bad || exts.bad || r.p != r.end || !random || comp != 0) {
            fail(t, "잘못된 ServerHello");
            send_alert(t, AL_DECODE);
            return false;
        }
        memcpy(t->server_random, random, 32);
        int version = legacy, share_group = 0, cookie_len = 0;
        const uint8_t *share = NULL, *cookie = NULL;
        size_t share_len = 0;
        bool reneg = false;
        while (exts.p < exts.end && !exts.bad) {
            int et = rd_u16(&exts);
            rd ed = rd_sub(&exts, rd_u16(&exts));
            if (et == 43) version = rd_u16(&ed);
            else if (et == 51) {
                share_group = rd_u16(&ed);
                if (ed.p < ed.end) {
                    share_len = rd_u16(&ed);
                    share = rd_bytes(&ed, share_len);
                }
            } else if (et == 44) {
                cookie_len = rd_u16(&ed);
                cookie = rd_bytes(&ed, cookie_len);
            } else if (et == 23) t->ems = true;
            else if (et == 0xff01) reneg = rd_u8(&ed) == 0;
        }
        if (exts.bad) { fail(t, "잘못된 ServerHello"); send_alert(t, AL_DECODE); return false; }
        t->s = NULL;
        for (size_t i = 0; i < sizeof suites / sizeof *suites; i++)
            if (suites[i].id == cs) t->s = &suites[i];
        if (version == 0x0304 && t->cfg.max_version >= 0x0304) {
            if (!t->s || !t->s->tls13) { fail(t, "서버가 고른 암호 방식이 맞지 않습니다"); send_alert(t, AL_ILLEGAL); return false; }
            if (sidl != 32 || memcmp(sid, t->session_id, 32)) { fail(t, "잘못된 ServerHello"); send_alert(t, AL_ILLEGAL); return false; }
            t->version = 0x0304;
            if (!memcmp(random, hrr_random, 32)) {
                /* HelloRetryRequest: the transcript starts again from a hash of the first hello */
                if (retried || (share_group != GROUP_P256 && share_group != GROUP_P384 && share_group != GROUP_X25519) ||
                    share_group == t->group) {
                    fail(t, "서버와 키 교환 방식이 맞지 않습니다");
                    send_alert(t, AL_ILLEGAL);
                    return false;
                }
                retried = true;
                size_t ch_len = t->transcript.n - (len + 4);
                uint8_t hrr[4 + 65536], ch_hash[HASH_MAX];
                memcpy(hrr, t->transcript.p + ch_len, len + 4);
                hash(t->s->h, t->transcript.p, ch_len, ch_hash);
                t->transcript.n = 0;
                uint8_t mh[4] = { HS_MESSAGE_HASH, 0, 0, t->s->h->len };
                buf_add(&t->transcript, mh, 4);
                buf_add(&t->transcript, ch_hash, t->s->h->len);
                buf_add(&t->transcript, hrr, len + 4);
                uint8_t ck[65536];
                if (cookie) memcpy(ck, cookie, cookie_len);
                t->group = share_group;
                t->version = 0;
                if (!send_client_hello(t, t->group, ck, cookie ? cookie_len : 0)) return false;
                continue;
            }
            if (share_group != t->group || !share) {
                fail(t, "서버의 키 공유 값이 잘못되었습니다");
                send_alert(t, AL_ILLEGAL);
                return false;
            }
            return handshake13(t, share, share_len);
        }
        if (version != 0x0303) {
            fail(t, "서버가 TLS 1.2보다 낡은 판만 씁니다 (0x%04x)", version);
            t->version = 0x0303;
            send_alert(t, AL_PROTOCOL_VERSION);
            return false;
        }
        t->version = 0x0303;
        if (t->cfg.max_version >= 0x0304 && !memcmp(random + 24, "DOWNGRD\x01", 8)) {
            fail(t, "누군가 TLS 1.3을 1.2로 낮추려 했습니다");
            send_alert(t, AL_ILLEGAL);
            return false;
        }
        if (!t->s || t->s->tls13 || retried) {
            fail(t, "서버가 고른 암호 방식이 맞지 않습니다");
            send_alert(t, AL_HANDSHAKE);
            return false;
        }
        if (!reneg) {
            fail(t, "서버가 안전한 재협상(RFC 5746)을 지원하지 않습니다");
            send_alert(t, AL_HANDSHAKE);
            return false;
        }
        return handshake12(t);
    }
}

struct tls *tls_connect(int fd, const char *host, const struct tls_config *cfg, char *err, size_t errlen)
{
    struct tls *t = calloc(1, sizeof *t);
    if (!t) {
        snprintf(err, errlen, "메모리가 모자랍니다");
        return NULL;
    }
    t->fd = fd;
    snprintf(t->host, sizeof t->host, "%s", host);
    if (cfg) t->cfg = *cfg;
    if (!t->cfg.max_version) t->cfg.max_version = 0x0304;
    if (!t->cfg.insecure) {
        const char *ca = t->cfg.ca_file ? t->cfg.ca_file : TLS_CA_FILE;
        if (trust_load(&t->trust, ca) <= 0) {
            snprintf(err, errlen, "믿을 수 있는 루트 인증서를 읽지 못했습니다 (%s)", ca);
            free(t);
            return NULL;
        }
    }
    if (!handshake(t)) {
        snprintf(err, errlen, "%s", t->err[0] ? t->err : "TLS 연결에 실패했습니다");
        tls_close(t);
        return NULL;
    }
    t->hs.n = 0;
    snprintf(t->info, sizeof t->info, "TLS %s %s %s%s", t->version == 0x0304 ? "1.3" : "1.2", t->s->name,
             group_name(t->group), t->cfg.insecure ? " (인증서 확인 안 함)" : "");
    free(t->transcript.p);
    t->transcript = (buf){ 0 };
    trust_free(&t->trust);
    return t;
}

/* a handshake message after the handshake (TLS 1.3) */
static bool post_handshake(struct tls *t)
{
    buf_add(&t->hs, t->plain, t->plen);
    t->plen = 0;
    while (t->hs.n >= 4) {
        size_t n = t->hs.p[1] << 16 | t->hs.p[2] << 8 | t->hs.p[3];
        if (t->hs.n < 4 + n) break;
        int type = t->hs.p[0];
        if (t->version != 0x0304) {
            fail(t, "서버가 재협상을 요청했습니다");    /* not supported: refused */
            send_alert(t, 100);                         /* no_renegotiation */
            return false;
        }
        if (type == HS_KEY_UPDATE) {
            if (n != 1 || t->hs.p[4] > 1) { fail(t, "잘못된 KeyUpdate"); send_alert(t, AL_DECODE); return false; }
            bool requested = t->hs.p[4] == 1;
            const hash_alg *h = t->s->h;
            expand_label(h, t->s_traffic, "traffic upd", NULL, 0, t->s_traffic, h->len);
            set_keys13(t, &t->rd, t->s_traffic);
            if (requested) {
                uint8_t ku[5] = { HS_KEY_UPDATE, 0, 0, 1, 0 };
                if (!send_record(t, CT_HANDSHAKE, ku, 5)) return false;
                expand_label(h, t->c_traffic, "traffic upd", NULL, 0, t->c_traffic, h->len);
                set_keys13(t, &t->wr, t->c_traffic);
            }
        } else if (type != HS_NEW_SESSION_TICKET) {
            fail(t, "핸드셰이크 뒤에 예상하지 못한 메시지가 왔습니다 (%d)", type);
            send_alert(t, AL_UNEXPECTED);
            return false;
        }
        memmove(t->hs.p, t->hs.p + 4 + n, t->hs.n - 4 - n);
        t->hs.n -= 4 + n;
    }
    return true;
}

ssize_t tls_read(struct tls *t, void *out, size_t n)
{
    while (!(t->ptype == CT_APP && t->poff < t->plen)) {
        if (t->failed) return -1;
        if (t->ended) return 0;
        if (!read_record(t)) return t->failed ? -1 : 0;
        if (t->ptype == CT_HANDSHAKE && !post_handshake(t)) return -1;
        if (t->ptype == CT_CCS) {
            fail(t, "잘못된 change_cipher_spec");
            return -1;
        }
    }
    size_t k = t->plen - t->poff < n ? t->plen - t->poff : n;
    memcpy(out, t->plain + t->poff, k);
    t->poff += k;
    return (ssize_t)k;
}

ssize_t tls_write(struct tls *t, const void *p, size_t n)
{
    if (t->failed) return -1;
    if (!send_record(t, CT_APP, p, n)) return -1;
    return (ssize_t)n;
}

void tls_close(struct tls *t)
{
    if (!t) return;
    if (t->wr.on && !t->failed) send_alert(t, AL_CLOSE);
    free(t->hs.p);
    free(t->transcript.p);
    free(t->certdata.p);
    trust_free(&t->trust);
    secure_zero(t, sizeof *t);
    free(t);
}

const char *tls_info(struct tls *t) { return t->info; }
const char *tls_error(struct tls *t) { return t->err; }
bool tls_clean_end(struct tls *t) { return t->clean_end; }
size_t tls_pending(struct tls *t) { return t->ptype == CT_APP && t->poff < t->plen ? t->plen - t->poff : 0; }
int tls_peer_count(struct tls *t) { return t->nchain; }

bool tls_peer_cert(struct tls *t, int i, struct tls_peer *out)
{
    if (i < 0 || i >= t->nchain || !t->chain[i].der.len) return false;
    const cert *c = &t->chain[i];
    out->cn = c->cn;
    out->not_before = c->not_before;
    out->not_after = c->not_after;
    static char key[32];
    if (c->key == KEY_RSA) {
        size_t n = c->rsa_n.len;
        while (n && !c->rsa_n.p[c->rsa_n.len - n]) n--;
        snprintf(key, sizeof key, "RSA-%zu", n * 8);
    } else snprintf(key, sizeof key, "%s", c->key == KEY_P256 ? "P-256" : c->key == KEY_P384 ? "P-384" : "?");
    out->key = key;
    return true;
}
