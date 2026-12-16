/*
 * x509.h: X.509 certificates (RFC 5280), as far as a TLS client needs
 * them: reading, checking a chain up to a trusted root, and matching a
 * host name.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include "crypto.h"
#include <time.h>

typedef struct {
    const uint8_t *p;
    size_t len;
} slice;

enum { KEY_NONE, KEY_RSA, KEY_P256, KEY_P384 };
enum {
    SIG_NONE,
    SIG_RSA_PKCS1_SHA256, SIG_RSA_PKCS1_SHA384, SIG_RSA_PKCS1_SHA512,
    SIG_RSA_PSS_SHA256, SIG_RSA_PSS_SHA384, SIG_RSA_PSS_SHA512,
    SIG_ECDSA_SHA256, SIG_ECDSA_SHA384, SIG_ECDSA_SHA512,
};

typedef struct cert {
    slice der, tbs, issuer, subject;
    int key;                    /* KEY_* */
    slice rsa_n, rsa_e, ec_point;
    int sig;                    /* SIG_*: how the issuer signed this */
    slice sigval;
    int64_t not_before, not_after;
    bool ca;
    int path_len;               /* -1: no limit */
    bool has_ku, has_eku, eku_server;
    uint16_t ku;                /* bit 0 digitalSignature ... bit 5 keyCertSign */
    slice san;                  /* GeneralNames, or empty */
    slice permitted, excluded;  /* name constraints: GeneralSubtrees, or empty */
    char cn[128];               /* the subject's common name, for messages */
} cert;

bool cert_parse(cert *c, const uint8_t *der, size_t len);

/* A list of trusted roots. */
typedef struct {
    cert *certs;
    int n;
    uint8_t *data;              /* the DER of every certificate */
} trust_store;

/* Reads PEM certificates from a file (adding to what is there); the
 * number read, or -1 if the file cannot be read. */
int trust_load(trust_store *t, const char *path);
void trust_free(trust_store *t);

/* Checks that sig is key's signature of msg, by the given SIG_*. */
bool cert_verify_sig(const cert *key, int sig, const uint8_t *msg, size_t len, const uint8_t *sigval, size_t slen);

/* Checks chain[0] (the server's) up to a root in t, with chain[1..] as
 * the intermediates to choose from, at time now, for host.  On failure
 * writes why (in Korean) to err. */
bool cert_check_chain(const cert *chain, int n, const trust_store *t, const char *host, int64_t now, char *err,
                      size_t errlen);
