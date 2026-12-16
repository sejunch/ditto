/*
 * x509.c: reading X.509 certificates (DER, and PEM files of them),
 * checking a server's chain up to a trusted root, and host names.
 *
 * A chain is good when each certificate is signed by the next one up,
 * every one is within its dates, every issuer is a CA allowed to sign
 * certificates (basic constraints, key usage, path length, name
 * constraints on DNS names and IP addresses), the server's certificate
 * may be used for TLS servers (extended key usage), and the top one is
 * signed by a root in the trust store.  The server's intermediates may
 * come in any order and may include extras; every way up is tried.
 *
 * Unknown critical extensions make a certificate unusable, except the
 * policy ones (certificate policies, policy constraints, inhibit any
 * policy), which browsers do not enforce for the web either.
 *
 * SPDX-License-Identifier: MIT
 */
#include "x509.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <arpa/inet.h>

/* ---- DER ---- */

typedef struct {
    const uint8_t *p, *end;
} der;

/* the next element: its tag, and its contents in *out */
static int der_next(der *d, der *out, const uint8_t **start)
{
    if (d->end - d->p < 2) return -1;
    const uint8_t *s = d->p;
    int tag = *d->p++;
    if ((tag & 0x1f) == 0x1f) return -1;            /* long tags: never in certificates */
    size_t len = *d->p++;
    if (len & 0x80) {
        int k = len & 0x7f;
        if (k == 0 || k > 4 || d->end - d->p < k) return -1;
        len = 0;
        for (int i = 0; i < k; i++) len = len << 8 | *d->p++;
    }
    if ((size_t)(d->end - d->p) < len) return -1;
    out->p = d->p;
    out->end = d->p + len;
    d->p += len;
    if (start) *start = s;
    return tag;
}

static bool der_get(der *d, int tag, der *out)
{
    der save = *d;
    if (der_next(d, out, NULL) != tag) {
        *d = save;
        return false;
    }
    return true;
}

static bool oid_is(const der *o, const uint8_t *want, size_t n)
{
    return (size_t)(o->end - o->p) == n && !memcmp(o->p, want, n);
}

#define OID(d, ...) oid_is(d, (const uint8_t[]){ __VA_ARGS__ }, sizeof((const uint8_t[]){ __VA_ARGS__ }))

static slice to_slice(const der *d) { return (slice){ d->p, (size_t)(d->end - d->p) }; }

/* ---- times ---- */

static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static bool digits(const uint8_t *p, int n, int *v)
{
    *v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return false;
        *v = *v * 10 + (p[i] - '0');
    }
    return true;
}

static bool parse_time(int tag, const der *t, int64_t *out)
{
    const uint8_t *p = t->p;
    size_t n = t->end - t->p;
    int y, mo, d, h, mi, s;
    if (tag == 0x17 && n == 13 && p[12] == 'Z') {           /* UTCTime YYMMDDHHMMSSZ */
        if (!digits(p, 2, &y)) return false;
        y += y < 50 ? 2000 : 1900;
        p += 2;
    } else if (tag == 0x18 && n == 15 && p[14] == 'Z') {    /* GeneralizedTime YYYYMMDDHHMMSSZ */
        if (!digits(p, 4, &y)) return false;
        p += 4;
    } else {
        return false;
    }
    if (!digits(p, 2, &mo) || !digits(p + 2, 2, &d) || !digits(p + 4, 2, &h) || !digits(p + 6, 2, &mi) ||
        !digits(p + 8, 2, &s) || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60)
        return false;
    *out = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
    return true;
}

/* ---- algorithms ---- */

static const hash_alg *hash_oid(const der *o)
{
    if (OID(o, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01)) return &hash_sha256;
    if (OID(o, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02)) return &hash_sha384;
    if (OID(o, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03)) return &hash_sha512;
    return NULL;
}

/* AlgorithmIdentifier of a signature */
static int sig_alg(der *alg)
{
    der oid, params;
    if (!der_get(alg, 0x06, &oid)) return SIG_NONE;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b)) return SIG_RSA_PKCS1_SHA256;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0c)) return SIG_RSA_PKCS1_SHA384;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0d)) return SIG_RSA_PKCS1_SHA512;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02)) return SIG_ECDSA_SHA256;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x03)) return SIG_ECDSA_SHA384;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x04)) return SIG_ECDSA_SHA512;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0a)) {
        /* RSASSA-PSS-params: [0] hashAlgorithm (SHA-1 if absent: not taken) */
        if (!der_get(alg, 0x30, &params)) return SIG_NONE;
        der h, hs, ho;
        if (!der_get(&params, 0xa0, &h) || !der_get(&h, 0x30, &hs) || !der_get(&hs, 0x06, &ho)) return SIG_NONE;
        const hash_alg *ha = hash_oid(&ho);
        return ha == &hash_sha256 ? SIG_RSA_PSS_SHA256 : ha == &hash_sha384 ? SIG_RSA_PSS_SHA384
             : ha == &hash_sha512 ? SIG_RSA_PSS_SHA512 : SIG_NONE;
    }
    return SIG_NONE;
}

static const hash_alg *sig_hash(int sig)
{
    switch (sig) {
    case SIG_RSA_PKCS1_SHA256: case SIG_RSA_PSS_SHA256: case SIG_ECDSA_SHA256: return &hash_sha256;
    case SIG_RSA_PKCS1_SHA384: case SIG_RSA_PSS_SHA384: case SIG_ECDSA_SHA384: return &hash_sha384;
    case SIG_RSA_PKCS1_SHA512: case SIG_RSA_PSS_SHA512: case SIG_ECDSA_SHA512: return &hash_sha512;
    }
    return NULL;
}

bool cert_verify_sig(const cert *key, int sig, const uint8_t *msg, size_t len, const uint8_t *sigval, size_t slen)
{
    const hash_alg *h = sig_hash(sig);
    if (!h) return false;
    uint8_t dg[HASH_MAX];
    hash(h, msg, len, dg);
    switch (sig) {
    case SIG_RSA_PKCS1_SHA256: case SIG_RSA_PKCS1_SHA384: case SIG_RSA_PKCS1_SHA512:
        return key->key == KEY_RSA &&
               rsa_verify_pkcs1(key->rsa_n.p, key->rsa_n.len, key->rsa_e.p, key->rsa_e.len, h, dg, sigval, slen);
    case SIG_RSA_PSS_SHA256: case SIG_RSA_PSS_SHA384: case SIG_RSA_PSS_SHA512:
        return key->key == KEY_RSA &&
               rsa_verify_pss(key->rsa_n.p, key->rsa_n.len, key->rsa_e.p, key->rsa_e.len, h, dg, sigval, slen);
    default:
        if (key->key == KEY_P256) return ec_verify(&ec_p256, key->ec_point.p, key->ec_point.len, dg, h->len, sigval, slen);
        if (key->key == KEY_P384) return ec_verify(&ec_p384, key->ec_point.p, key->ec_point.len, dg, h->len, sigval, slen);
        return false;
    }
}

/* ---- certificates ---- */

static void name_cn(const der *name, char *out, size_t n)
{
    der d = *name, rdn;
    out[0] = 0;
    while (der_get(&d, 0x31, &rdn)) {
        der atv;
        while (der_get(&rdn, 0x30, &atv)) {
            der oid, v;
            if (!der_get(&atv, 0x06, &oid) || !OID(&oid, 0x55, 0x04, 0x03)) continue;
            int tag = der_next(&atv, &v, NULL);
            if (tag != 0x0c && tag != 0x13 && tag != 0x16 && tag != 0x14) continue;
            size_t k = v.end - v.p < (long)n - 1 ? (size_t)(v.end - v.p) : n - 1;
            memcpy(out, v.p, k);
            out[k] = 0;
        }
    }
}

static bool parse_spki(cert *c, der *spki)
{
    der alg, oid, bits;
    if (!der_get(spki, 0x30, &alg) || !der_get(&alg, 0x06, &oid) || !der_get(spki, 0x03, &bits)) return false;
    if (bits.end - bits.p < 1 || bits.p[0] != 0) return false;
    bits.p++;
    if (OID(&oid, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01)) {
        der key, n, e;
        if (!der_get(&bits, 0x30, &key) || !der_get(&key, 0x02, &n) || !der_get(&key, 0x02, &e)) return false;
        c->key = KEY_RSA;
        c->rsa_n = to_slice(&n);
        c->rsa_e = to_slice(&e);
        return true;
    }
    if (OID(&oid, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01)) {
        der curve;
        if (!der_get(&alg, 0x06, &curve)) return false;
        if (OID(&curve, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07)) c->key = KEY_P256;
        else if (OID(&curve, 0x2b, 0x81, 0x04, 0x00, 0x22)) c->key = KEY_P384;
        else c->key = KEY_NONE;                 /* P-521 and others: the certificate reads, but cannot sign */
        c->ec_point = to_slice(&bits);
        return true;
    }
    c->key = KEY_NONE;
    return true;
}

static bool parse_ext(cert *c, der *ext)
{
    der oid, crit, val;
    bool critical = false;
    if (!der_get(ext, 0x06, &oid)) return false;
    if (der_get(ext, 0x01, &crit)) critical = crit.end - crit.p == 1 && crit.p[0];
    if (!der_get(ext, 0x04, &val)) return false;
    if (OID(&oid, 0x55, 0x1d, 0x13)) {                      /* basic constraints */
        der seq, b, pl;
        if (!der_get(&val, 0x30, &seq)) return false;
        if (der_get(&seq, 0x01, &b)) c->ca = b.end - b.p == 1 && b.p[0];
        if (der_get(&seq, 0x02, &pl)) {
            if (pl.end - pl.p != 1 || pl.p[0] & 0x80) return false;
            c->path_len = pl.p[0];
        }
    } else if (OID(&oid, 0x55, 0x1d, 0x0f)) {               /* key usage */
        der bits;
        if (!der_get(&val, 0x03, &bits) || bits.end - bits.p < 2) return false;
        /* bit 0 is the top bit of the first byte */
        uint16_t v = 0;
        for (int i = 0; i < 9 && 1 + i / 8 < bits.end - bits.p; i++)
            if (bits.p[1 + i / 8] & (0x80 >> (i % 8))) v |= 1u << i;
        c->has_ku = true;
        c->ku = v;
    } else if (OID(&oid, 0x55, 0x1d, 0x25)) {               /* extended key usage */
        der seq, o;
        if (!der_get(&val, 0x30, &seq)) return false;
        c->has_eku = true;
        while (der_get(&seq, 0x06, &o))
            if (OID(&o, 0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01) || OID(&o, 0x55, 0x1d, 0x25, 0x00))
                c->eku_server = true;
    } else if (OID(&oid, 0x55, 0x1d, 0x11)) {               /* subject alternative name */
        der seq;
        if (!der_get(&val, 0x30, &seq)) return false;
        c->san = to_slice(&seq);
    } else if (OID(&oid, 0x55, 0x1d, 0x1e)) {               /* name constraints */
        der seq, sub;
        if (!der_get(&val, 0x30, &seq)) return false;
        if (der_get(&seq, 0xa0, &sub)) c->permitted = to_slice(&sub);
        if (der_get(&seq, 0xa1, &sub)) c->excluded = to_slice(&sub);
    } else if (critical && !OID(&oid, 0x55, 0x1d, 0x20) && !OID(&oid, 0x55, 0x1d, 0x24) && !OID(&oid, 0x55, 0x1d, 0x36)) {
        return false;                                       /* a critical extension we do not know */
    }
    return true;
}

bool cert_parse(cert *c, const uint8_t *data, size_t len)
{
    memset(c, 0, sizeof *c);
    c->path_len = -1;
    der all = { data, data + len }, crt, tbs, alg, sigv, v;
    const uint8_t *tbs_start;
    if (!der_get(&all, 0x30, &crt) || all.p != all.end) return false;
    c->der = (slice){ data, len };
    if (der_next(&crt, &tbs, &tbs_start) != 0x30) return false;
    c->tbs = (slice){ tbs_start, (size_t)(tbs.end - tbs_start) };
    if (!der_get(&crt, 0x30, &alg)) return false;
    c->sig = sig_alg(&alg);
    if (!der_get(&crt, 0x03, &sigv) || sigv.end - sigv.p < 1 || sigv.p[0]) return false;
    c->sigval = (slice){ sigv.p + 1, (size_t)(sigv.end - sigv.p - 1) };
    /* TBSCertificate */
    der ver, serial, talg, iss, val, subj, spki, exts;
    const uint8_t *s;
    int version = 0;
    if (der_get(&tbs, 0xa0, &ver)) {
        der vi;
        if (!der_get(&ver, 0x02, &vi) || vi.end - vi.p != 1) return false;
        version = vi.p[0];
    }
    if (!der_get(&tbs, 0x02, &serial) || !der_get(&tbs, 0x30, &talg)) return false;
    if (der_next(&tbs, &iss, &s) != 0x30) return false;
    c->issuer = (slice){ s, (size_t)(iss.end - s) };
    if (!der_get(&tbs, 0x30, &val)) return false;
    int t1 = der_next(&val, &v, NULL);
    if (!parse_time(t1, &v, &c->not_before)) return false;
    int t2 = der_next(&val, &v, NULL);
    if (!parse_time(t2, &v, &c->not_after)) return false;
    if (der_next(&tbs, &subj, &s) != 0x30) return false;
    c->subject = (slice){ s, (size_t)(subj.end - s) };
    name_cn(&subj, c->cn, sizeof c->cn);
    if (!der_get(&tbs, 0x30, &spki) || !parse_spki(c, &spki)) return false;
    der skip;
    der_get(&tbs, 0x81, &skip);                 /* issuerUniqueID */
    der_get(&tbs, 0x82, &skip);                 /* subjectUniqueID */
    if (der_get(&tbs, 0xa3, &exts)) {
        der seq, ext;
        if (version != 2 || !der_get(&exts, 0x30, &seq)) return false;
        while (der_get(&seq, 0x30, &ext))
            if (!parse_ext(c, &ext)) return false;
        if (seq.p != seq.end) return false;
    }
    if (version < 2) c->ca = true;              /* a v1 certificate can only be an old root */
    return true;
}

/* ---- the trust store ---- */

static int b64(int ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

int trust_load(trust_store *t, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = malloc(size + 1);
    if (!text || fread(text, 1, size, f) != (size_t)size) {
        free(text);
        fclose(f);
        return -1;
    }
    fclose(f);
    text[size] = 0;
    /* the DER is shorter than the base64: one buffer for all of it */
    size_t old = 0;
    for (int i = 0; i < t->n; i++) old += t->certs[i].der.len;
    uint8_t *data = malloc(old + size);
    size_t used = 0;
    for (int i = 0; i < t->n; i++) {
        memcpy(data + used, t->certs[i].der.p, t->certs[i].der.len);
        used += t->certs[i].der.len;
    }
    int count = 0, cap = t->n + 16;
    cert *certs = malloc(cap * sizeof *certs);
    /* re-read the old ones out of the new buffer */
    size_t off = 0;
    for (int i = 0; i < t->n; i++) {
        cert_parse(&certs[i], data + off, t->certs[i].der.len);
        off += t->certs[i].der.len;
    }
    int n = t->n;
    static const char begin[] = "-----BEGIN CERTIFICATE-----", end[] = "-----END CERTIFICATE-----";
    for (char *p = strstr(text, begin); p; p = strstr(p, begin)) {
        p += sizeof begin - 1;
        char *e = strstr(p, end);
        if (!e) break;
        size_t start = used;
        uint32_t acc = 0;
        int bits = 0;
        for (; p < e; p++) {
            int v = b64((unsigned char)*p);
            if (v < 0) continue;
            acc = acc << 6 | v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                data[used++] = (uint8_t)(acc >> bits);
            }
        }
        if (n == cap) certs = realloc(certs, (cap *= 2) * sizeof *certs);
        if (cert_parse(&certs[n], data + start, used - start)) {
            n++;
            count++;
        } else {
            used = start;
        }
    }
    free(text);
    free(t->certs);
    free(t->data);
    t->certs = certs;
    t->data = data;
    t->n = n;
    return count;
}

void trust_free(trust_store *t)
{
    free(t->certs);
    free(t->data);
    memset(t, 0, sizeof *t);
}

/* ---- names ---- */

static bool host_is_ip(const char *host, uint8_t *ip, size_t *iplen)
{
    if (inet_pton(AF_INET, host, ip) == 1) { *iplen = 4; return true; }
    if (inet_pton(AF_INET6, host, ip) == 1) { *iplen = 16; return true; }
    return false;
}

/* a DNS name pattern from a certificate against the host */
static bool dns_match(const uint8_t *pat, size_t plen, const char *host)
{
    size_t hlen = strlen(host);
    if (hlen && host[hlen - 1] == '.') hlen--;
    if (plen && pat[plen - 1] == '.') plen--;
    if (plen >= 2 && pat[0] == '*' && pat[1] == '.') {
        /* "*.example.com": one label, not empty, in place of the star */
        const char *dot = memchr(host, '.', hlen);
        if (!dot || dot == host) return false;
        size_t rest = hlen - (dot - host);
        return rest == plen - 1 && !strncasecmp(dot, (const char *)pat + 1, rest) && rest > 1 &&
               memchr(pat + 2, '.', plen - 2);      /* no "*.com" */
    }
    return plen == hlen && !strncasecmp((const char *)pat, host, hlen);
}

static bool host_matches(const cert *c, const char *host)
{
    uint8_t ip[16];
    size_t iplen;
    bool is_ip = host_is_ip(host, ip, &iplen);
    der san = { c->san.p, c->san.p + c->san.len }, gn;
    int tag;
    while ((tag = der_next(&san, &gn, NULL)) >= 0) {
        size_t n = gn.end - gn.p;
        if (tag == 0x82 && !is_ip && dns_match(gn.p, n, host)) return true;
        if (tag == 0x87 && is_ip && n == iplen && !memcmp(gn.p, ip, n)) return true;
    }
    return false;
}

/* a name constraint subtree base against the host */
static bool subtree_has(slice trees, const char *host, bool *any_of_kind)
{
    uint8_t ip[16];
    size_t iplen;
    bool is_ip = host_is_ip(host, ip, &iplen);
    der d = { trees.p, trees.p + trees.len }, sub;
    *any_of_kind = false;
    while (der_get(&d, 0x30, &sub)) {
        der base;
        int tag = der_next(&sub, &base, NULL);
        size_t n = base.end - base.p;
        if (tag == 0x82 && !is_ip) {
            *any_of_kind = true;
            /* "example.com" covers it and its subdomains; ".example.com" only subdomains */
            size_t hlen = strlen(host);
            const char *b = (const char *)base.p;
            if (!n) return true;
            if (b[0] == '.') {
                if (hlen > n && !strncasecmp(host + hlen - n, b, n)) return true;
            } else if ((hlen == n && !strncasecmp(host, b, n)) ||
                       (hlen > n && host[hlen - n - 1] == '.' && !strncasecmp(host + hlen - n, b, n))) {
                return true;
            }
        } else if (tag == 0x87 && is_ip && n == 2 * iplen) {
            *any_of_kind = true;
            bool in = true;
            for (size_t i = 0; i < iplen; i++)
                if ((ip[i] & base.p[iplen + i]) != (base.p[i] & base.p[iplen + i])) in = false;
            if (in) return true;
        } else if ((tag == 0x82 && is_ip) || (tag == 0x87 && !is_ip)) {
            /* a constraint on the other kind of name says nothing here */
        }
    }
    return false;
}

static bool constraints_allow(const cert *ca, const char *host)
{
    bool kind;
    if (ca->excluded.len && subtree_has(ca->excluded, host, &kind)) return false;
    if (ca->permitted.len && !subtree_has(ca->permitted, host, &kind) && kind) return false;
    return true;
}

/* ---- chains ---- */

static bool same_name(slice a, slice b) { return a.len == b.len && !memcmp(a.p, b.p, a.len); }

typedef struct {
    const cert *chain;
    int n;
    const trust_store *t;
    const char *host;
    int64_t now;
    bool used[16];
    char why[160];
} walk;

static bool usable_ca(walk *w, const cert *ca, int below)
{
    if (!ca->ca) return false;
    if (ca->has_ku && !(ca->ku & (1u << 5))) return false;
    if (ca->path_len >= 0 && below > ca->path_len) return false;
    if (ca->has_eku && !ca->eku_server) return false;
    if (w->now < ca->not_before || w->now > ca->not_after) {
        snprintf(w->why, sizeof w->why, "중간 인증서 \"%.80s\"의 기한이 맞지 않습니다", ca->cn);
        return false;
    }
    if (!constraints_allow(ca, w->host)) {
        snprintf(w->why, sizeof w->why, "\"%.80s\"는 이 이름에 인증서를 줄 수 없습니다", ca->cn);
        return false;
    }
    return true;
}

/* cur is good; below is the number of CA certificates under it */
static bool climb(walk *w, const cert *cur, int depth, int below)
{
    if (depth > 10) return false;
    for (int i = 0; i < w->t->n; i++) {
        const cert *r = &w->t->certs[i];
        if (!same_name(r->subject, cur->issuer)) continue;
        if (w->now > r->not_after || w->now < r->not_before) {
            snprintf(w->why, sizeof w->why, "루트 인증서 \"%.80s\"의 기한이 지났습니다", r->cn);
            continue;
        }
        if (!constraints_allow(r, w->host)) continue;
        if (cert_verify_sig(r, cur->sig, cur->tbs.p, cur->tbs.len, cur->sigval.p, cur->sigval.len)) return true;
    }
    for (int i = 1; i < w->n && i < 16; i++) {
        const cert *ca = &w->chain[i];
        if (w->used[i] || !same_name(ca->subject, cur->issuer)) continue;
        if (!usable_ca(w, ca, below)) continue;
        if (!cert_verify_sig(ca, cur->sig, cur->tbs.p, cur->tbs.len, cur->sigval.p, cur->sigval.len)) continue;
        w->used[i] = true;
        if (climb(w, ca, depth + 1, below + 1)) return true;
        w->used[i] = false;
    }
    return false;
}

bool cert_check_chain(const cert *chain, int n, const trust_store *t, const char *host, int64_t now, char *err,
                      size_t errlen)
{
    const cert *leaf = &chain[0];
    if (!host_matches(leaf, host)) {
        snprintf(err, errlen, "인증서가 %s의 것이 아닙니다 (\"%.80s\"의 인증서)", host, leaf->cn);
        return false;
    }
    if (now < leaf->not_before) {
        snprintf(err, errlen, "인증서가 아직 쓸 수 없습니다 (시계가 맞는지 확인해 주세요)");
        return false;
    }
    if (now > leaf->not_after) {
        snprintf(err, errlen, "인증서의 기한이 지났습니다");
        return false;
    }
    if ((leaf->has_eku && !leaf->eku_server) || (leaf->has_ku && !(leaf->ku & 1))) {
        snprintf(err, errlen, "이 인증서는 서버용이 아닙니다");
        return false;
    }
    walk w = { .chain = chain, .n = n, .t = t, .host = host, .now = now };
    if (climb(&w, leaf, 0, 0)) return true;
    if (w.why[0]) snprintf(err, errlen, "%s", w.why);
    else snprintf(err, errlen, "믿을 수 있는 루트 인증서까지 이어지지 않습니다 (\"%.80s\" 발급)", leaf->cn);
    return false;
}
