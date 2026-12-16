/*
 * tls.h: Ditto's TLS client (TLS 1.3, RFC 8446, and TLS 1.2, RFC 5246),
 * on a connected socket.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

struct tls;

struct tls_config {
    const char *ca_file;        /* PEM roots; NULL for the system's (TLS_CA_FILE) */
    bool insecure;              /* do not check the certificate (says so, loudly, in tls_info) */
    const char *alpn;           /* e.g. "http/1.1", or NULL */
    int max_version;            /* 0x0304 (default) or 0x0303 to stop at TLS 1.2 */
};

#define TLS_CA_FILE "/etc/ssl/certs/ca-certificates.crt"

/* The handshake, as the client of host.  NULL on failure, with why (in
 * Korean) in err. */
struct tls *tls_connect(int fd, const char *host, const struct tls_config *cfg, char *err, size_t errlen);

/* Like read and write: tls_read returns 0 at the end (the server's
 * close_notify, or the connection closing), -1 on an error. */
ssize_t tls_read(struct tls *t, void *buf, size_t n);
ssize_t tls_write(struct tls *t, const void *buf, size_t n);
/* Sends close_notify and frees t (the socket stays open). */
void tls_close(struct tls *t);

/* "TLS 1.3 TLS_AES_128_GCM_SHA256 X25519", and the error after a -1 */
const char *tls_info(struct tls *t);
const char *tls_error(struct tls *t);
/* whether tls_read's end came with close_notify (else it may be cut short) */
bool tls_clean_end(struct tls *t);
/* bytes tls_read can return without reading the socket (for poll) */
size_t tls_pending(struct tls *t);

/* The certificates the server sent, the server's own first. */
struct tls_peer {
    const char *cn;             /* subject common name */
    long long not_before, not_after;    /* seconds since 1970 */
    const char *key;            /* "RSA-2048", "P-256", ... */
};
int tls_peer_count(struct tls *t);
bool tls_peer_cert(struct tls *t, int i, struct tls_peer *out);
