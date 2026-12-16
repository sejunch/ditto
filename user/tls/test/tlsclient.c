/*
 * tlsclient: a test driver for user/tls on the build host.
 *
 *     tlsclient [--ca FILE] [-k] [--tls12] [--alpn P] [--name HOST] [--proxy HOST:PORT] HOST PORT [MESSAGE]
 *
 * Connects, prints "ok <info>" or "fail <reason>", sends MESSAGE (with
 * "\n" turned into newlines), then prints everything the server sends
 * until it closes, and "clean" or "unclean" for how the connection ended.
 *
 * SPDX-License-Identifier: MIT
 */
#include "../tls.h"
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct tls_config cfg = { 0 };
    const char *name = NULL, *proxy = NULL;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--ca") && i + 1 < argc) cfg.ca_file = argv[++i];
        else if (!strcmp(argv[i], "-k")) cfg.insecure = true;
        else if (!strcmp(argv[i], "--tls12")) cfg.max_version = 0x0303;
        else if (!strcmp(argv[i], "--alpn") && i + 1 < argc) cfg.alpn = argv[++i];
        else if (!strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "--proxy") && i + 1 < argc) proxy = argv[++i];
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (argc - i < 2) { fprintf(stderr, "usage\n"); return 2; }
    const char *host = argv[i], *port = argv[i + 1], *msg = argc - i > 2 ? argv[i + 2] : NULL;
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM }, *ai;
    char ph[256] = "", *pp = NULL;
    if (proxy) {            /* an HTTP CONNECT proxy, for trying servers outside */
        snprintf(ph, sizeof ph, "%s", proxy);
        pp = strrchr(ph, ':');
        if (!pp) { printf("fail proxy\n"); return 1; }
        *pp++ = 0;
    }
    if (getaddrinfo(proxy ? ph : host, proxy ? pp : port, &hints, &ai)) { printf("fail resolve\n"); return 1; }
    int fd = socket(ai->ai_family, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, ai->ai_addr, ai->ai_addrlen)) { printf("fail connect\n"); return 1; }
    freeaddrinfo(ai);
    if (proxy) {
        char req[600], resp[4096];
        int n = snprintf(req, sizeof req, "CONNECT %s:%s HTTP/1.1\r\nHost: %s:%s\r\n\r\n", host, port, host, port);
        if (write(fd, req, n) != n) { printf("fail proxy\n"); return 1; }
        size_t got = 0;
        while (got < sizeof resp - 1) {     /* one byte at a time: the TLS bytes follow */
            if (read(fd, resp + got, 1) != 1) { printf("fail proxy\n"); return 1; }
            got++;
            resp[got] = 0;
            if (got >= 4 && !memcmp(resp + got - 4, "\r\n\r\n", 4)) break;
        }
        if (!strstr(resp, " 200")) { printf("fail proxy %.40s\n", resp); return 1; }
    }
    char err[300];
    struct tls *t = tls_connect(fd, name ? name : host, &cfg, err, sizeof err);
    if (!t) { printf("fail %s\n", err); return 1; }
    printf("ok %s\n", tls_info(t));
    if (msg) {
        char *m = strdup(msg), *o = m;
        for (const char *p = msg; *p; p++) {
            if (p[0] == '\\' && p[1] == 'n') { *o++ = '\n'; p++; }
            else *o++ = *p;
        }
        if (tls_write(t, m, o - m) < 0) { printf("fail write %s\n", tls_error(t)); return 1; }
        free(m);
    }
    char buf[8192];
    ssize_t n;
    size_t total = 0;
    while ((n = tls_read(t, buf, sizeof buf)) > 0) {
        fwrite(buf, 1, n, stdout);
        total += n;
    }
    if (n < 0) printf("\nreaderr %s\n", tls_error(t));
    printf("\n%s %zu\n", tls_clean_end(t) ? "clean" : "unclean", total);
    tls_close(t);
    close(fd);
    return 0;
}
