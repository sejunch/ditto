/*
 * winhttp.c: WinHTTP (winhttp.dll), HTTP/1.1 over Ditto's sockets and
 * Ditto's own TLS client (user/tls: TLS 1.3 and 1.2, the certificate
 * checked against the system's roots).
 *
 * A session (WinHttpOpen) holds the user agent and the proxy, a
 * connection (WinHttpConnect) the server, and a request (WinHttpOpenRequest)
 * one exchange: WinHttpSendRequest connects (through an HTTP proxy's
 * CONNECT for https), sends the request and its body, WinHttpReceiveResponse
 * reads the status line and the headers and follows redirects as Windows
 * does, and WinHttpReadData reads the body, by Content-Length, chunks or
 * until the server closes.  A session opened with WINHTTP_FLAG_ASYNC does
 * each step on the thread pool and tells the status callback, as the
 * asynchronous WinHTTP does.
 *
 * The proxy is the session's own, or, for the default and automatic
 * kinds, HTTPS_PROXY / HTTP_PROXY from the environment (NO_PROXY honoured).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../tls/tls.h"
#include "w64.h"

#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_WINHTTP_TIMEOUT 12002
#define ERROR_WINHTTP_INVALID_URL 12005
#define ERROR_WINHTTP_UNRECOGNIZED_SCHEME 12006
#define ERROR_WINHTTP_NAME_NOT_RESOLVED 12007
#define ERROR_WINHTTP_INVALID_OPTION 12009
#define ERROR_WINHTTP_OPERATION_CANCELLED 12017
#define ERROR_WINHTTP_INCORRECT_HANDLE_TYPE 12018
#define ERROR_WINHTTP_INCORRECT_HANDLE_STATE 12019
#define ERROR_WINHTTP_CANNOT_CONNECT 12029
#define ERROR_WINHTTP_CONNECTION_ERROR 12030
#define ERROR_WINHTTP_HEADER_NOT_FOUND 12150
#define ERROR_WINHTTP_INVALID_SERVER_RESPONSE 12152
#define ERROR_WINHTTP_REDIRECT_FAILED 12156
#define ERROR_WINHTTP_AUTODETECTION_FAILED 12180
#define ERROR_WINHTTP_SECURE_FAILURE 12175

#define WINHTTP_FLAG_ASYNC 0x10000000
#define WINHTTP_FLAG_SECURE 0x00800000
#define WINHTTP_ACCESS_TYPE_NO_PROXY 1
#define WINHTTP_ACCESS_TYPE_NAMED_PROXY 3

#define WINHTTP_QUERY_FLAG_NUMBER 0x20000000
#define WINHTTP_QUERY_FLAG_REQUEST_HEADERS 0x80000000
#define WINHTTP_QUERY_CUSTOM 65535

#define WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING 0x00000800
#define WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE 0x00020000
#define WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE 0x00040000
#define WINHTTP_CALLBACK_STATUS_READ_COMPLETE 0x00080000
#define WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE 0x00100000
#define WINHTTP_CALLBACK_STATUS_REQUEST_ERROR 0x00200000
#define WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE 0x00400000

/* which API call an asynchronous error belongs to (WINHTTP_ASYNC_RESULT) */
#define API_RECEIVE_RESPONSE 1
#define API_QUERY_DATA_AVAILABLE 2
#define API_READ_DATA 3
#define API_WRITE_DATA 4
#define API_SEND_REQUEST 5

typedef void(WINAPI *status_cb)(void *h, ULONG_PTR ctx, DWORD status, void *info, DWORD len);

enum { K_SESSION = 0x5e551, K_CONNECT = 0xc0ec7, K_REQUEST = 0x4e9e5 };

struct wh {
    int kind;
    struct wh *parent;
    ULONG_PTR ctx;              /* WINHTTP_OPTION_CONTEXT_VALUE */
    status_cb cb;
    DWORD cb_mask;
    int closing;
    /* session */
    char *agent, *proxy, *bypass;
    int access, async;
    int t_connect, t_send, t_receive;   /* ms */
    /* connection */
    char *host;
    int port;
    /* request */
    char *verb, *path, *headers;        /* headers: added ones, each ending in \r\n */
    int secure, no_redirect, https_to_http;
    int fd;
    struct tls *tls;
    const void *body;                   /* the optional data of WinHttpSendRequest */
    DWORD body_len, total_len, sent_len;
    int status;
    char *resp;                         /* the response's status line and headers, \r\n each */
    long long left;                     /* body bytes still to come (-1: until the end) */
    int chunked, chunk_state;           /* 0: a size line next, 1: in a chunk, 2: the end */
    int eof;
    uint8_t raw[16384];                 /* read from the connection, not yet used */
    size_t raw_off, raw_len;
};

static void wh_set_error(DWORD e) { set_error(e); }

static struct wh *wh_of(void *h, int kind)
{
    struct wh *w = h;
    if (!w || (kind && w->kind != kind) || (!kind && w->kind != K_SESSION && w->kind != K_CONNECT && w->kind != K_REQUEST)) {
        wh_set_error(w ? ERROR_WINHTTP_INCORRECT_HANDLE_TYPE : 6 /* ERROR_INVALID_HANDLE */);
        return NULL;
    }
    return w;
}

static struct wh *session_of(struct wh *w)
{
    while (w && w->kind != K_SESSION) w = w->parent;
    return w;
}

static char *wdup8(const WCHAR *s) { return s ? w2u(s, -1) : NULL; }

static void tell(struct wh *w, DWORD status, void *info, DWORD len)
{
    if (w->cb && (w->cb_mask & status)) w->cb(w, w->ctx, status, info, len);
}

/* ---- the connection ---- */

static void conn_close(struct wh *r)
{
    if (r->tls) tls_close(r->tls);
    r->tls = NULL;
    if (r->fd >= 0) close(r->fd);
    r->fd = -1;
    r->raw_off = r->raw_len = 0;
}

/* wait until fd is ready, for the session's time limit; 0 on timeout */
static int wait_fd(struct wh *r, int out, int ms)
{
    if (!out && r->tls && tls_pending(r->tls)) return 1;
    struct pollfd p = {r->fd, (short)(out ? POLLOUT : POLLIN), 0};
    int n;
    do n = poll(&p, 1, ms > 0 ? ms : -1);
    while (n < 0 && errno == EINTR);
    return n > 0;
}

static int net_write(struct wh *r, const void *p, size_t n)
{
    const char *s = p;
    while (n) {
        ssize_t k;
        if (!wait_fd(r, 1, session_of(r)->t_send)) {
            wh_set_error(ERROR_WINHTTP_TIMEOUT);
            return 0;
        }
        if (r->tls) k = tls_write(r->tls, s, n);
        else k = send(r->fd, s, n, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            wh_set_error(ERROR_WINHTTP_CONNECTION_ERROR);
            return 0;
        }
        s += k;
        n -= (size_t)k;
    }
    return 1;
}

/* more raw bytes from the connection: 1, 0 at its end, -1 on an error (set) */
static int net_fill(struct wh *r)
{
    if (r->raw_off && r->raw_off == r->raw_len) r->raw_off = r->raw_len = 0;
    if (r->raw_off > 0 && r->raw_len == sizeof r->raw) {
        memmove(r->raw, r->raw + r->raw_off, r->raw_len - r->raw_off);
        r->raw_len -= r->raw_off;
        r->raw_off = 0;
    }
    if (r->raw_len == sizeof r->raw) return 1;
    if (!wait_fd(r, 0, session_of(r)->t_receive)) {
        wh_set_error(ERROR_WINHTTP_TIMEOUT);
        return -1;
    }
    ssize_t k;
    do {
        if (r->tls) k = tls_read(r->tls, r->raw + r->raw_len, sizeof r->raw - r->raw_len);
        else k = recv(r->fd, r->raw + r->raw_len, sizeof r->raw - r->raw_len, 0);
    } while (k < 0 && errno == EINTR);
    if (k < 0) {
        wh_set_error(ERROR_WINHTTP_CONNECTION_ERROR);
        return -1;
    }
    r->raw_len += (size_t)k;
    return k > 0;
}

/* a line (without its \r\n), or NULL (malloc'd) */
static char *net_line(struct wh *r)
{
    for (;;) {
        for (size_t i = r->raw_off; i + 1 < r->raw_len; i++)
            if (r->raw[i] == '\r' && r->raw[i + 1] == '\n') {
                size_t n = i - r->raw_off;
                char *s = malloc(n + 1);
                if (!s) return NULL;
                memcpy(s, r->raw + r->raw_off, n);
                s[n] = 0;
                r->raw_off = i + 2;
                return s;
            }
        if (r->raw_len - r->raw_off >= sizeof r->raw - 1) {
            wh_set_error(ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
            return NULL;
        }
        int f = net_fill(r);
        if (f <= 0) {
            if (!f) wh_set_error(ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
            return NULL;
        }
    }
}

static int tcp_connect(struct wh *r, const char *host, int port)
{
    struct addrinfo hints = {0}, *ai = NULL;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof ps, "%d", port);
    if (getaddrinfo(host, ps, &hints, &ai) || !ai) {
        wh_set_error(ERROR_WINHTTP_NAME_NOT_RESOLVED);
        return 0;
    }
    int ok = 0;
    for (struct addrinfo *a = ai; a && !ok; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, a->ai_protocol);
        if (fd < 0) continue;
        int c = connect(fd, a->ai_addr, a->ai_addrlen);
        if (c && errno == EINPROGRESS) {
            struct pollfd p = {fd, POLLOUT, 0};
            int ms = session_of(r)->t_connect;
            if (poll(&p, 1, ms > 0 ? ms : -1) > 0) {
                int e = 0;
                socklen_t el = sizeof e;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el);
                c = e ? -1 : 0;
            }
        }
        if (c) {
            close(fd);
            continue;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        r->fd = fd;
        ok = 1;
    }
    freeaddrinfo(ai);
    if (!ok) wh_set_error(ERROR_WINHTTP_CANNOT_CONNECT);
    return ok;
}

/* the proxy for this request, "host:port" (malloc'd), or NULL */
static char *proxy_for(struct wh *r)
{
    struct wh *s = session_of(r);
    if (s->access == WINHTTP_ACCESS_TYPE_NO_PROXY) return NULL;
    const char *p = NULL;
    if (s->access == WINHTTP_ACCESS_TYPE_NAMED_PROXY) {
        p = s->proxy;
    } else {
        const char *np = getenv("NO_PROXY") ? getenv("NO_PROXY") : getenv("no_proxy");
        if (np) {
            /* a comma list of names and domain endings */
            const char *h = r->parent->host;
            size_t hl = strlen(h);
            for (const char *q = np; *q;) {
                const char *e = strchr(q, ',');
                size_t n = e ? (size_t)(e - q) : strlen(q);
                while (n && *q == ' ') q++, n--;
                if (n && *q == '.') q++, n--;
                if (n == 1 && *q == '*') return NULL;
                if (n && hl >= n && !strncasecmp(h + hl - n, q, n) && (hl == n || h[hl - n - 1] == '.')) return NULL;
                if (!e) break;
                q = e + 1;
            }
        }
        p = r->secure ? (getenv("HTTPS_PROXY") ? getenv("HTTPS_PROXY") : getenv("https_proxy")) : NULL;
        if (!p) p = getenv("HTTP_PROXY") ? getenv("HTTP_PROXY") : getenv("http_proxy");
    }
    if (!p || !*p) return NULL;
    if (!strncasecmp(p, "http://", 7)) p += 7;
    char *d = strdup(p);
    if (!d) return NULL;
    char *slash = strchr(d, '/');
    if (slash) *slash = 0;
    char *at = strrchr(d, '@');         /* user:password@ is not used */
    if (at) memmove(d, at + 1, strlen(at + 1) + 1);
    return d;
}

static int connect_server(struct wh *r)
{
    struct wh *c = r->parent;
    char *proxy = proxy_for(r);
    int ok;
    if (proxy) {
        int pport = 80;
        char *colon = strrchr(proxy, ':');
        if (colon && !strchr(colon, ']')) {
            pport = atoi(colon + 1);
            *colon = 0;
        }
        const char *ph = proxy;
        if (ph[0] == '[') {
            ph++;
            char *e = strchr(proxy, ']');
            if (e) *e = 0;
        }
        ok = tcp_connect(r, ph, pport);
        free(proxy);
        if (ok && r->secure) {
            /* a tunnel through the proxy */
            char req[600];
            int n = snprintf(req, sizeof req, "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n", c->host, c->port,
                             c->host, c->port);
            ok = n > 0 && (size_t)n < sizeof req && net_write(r, req, (size_t)n);
            char *line = ok ? net_line(r) : NULL;
            int code = 0;
            if (line && sscanf(line, "HTTP/%*d.%*d %d", &code) != 1) code = 0;
            free(line);
            while (ok && line) {
                char *h = net_line(r);
                if (!h) break;
                int end = !*h;
                free(h);
                if (end) break;
            }
            if (code != 200) {
                wh_set_error(ERROR_WINHTTP_CANNOT_CONNECT);
                ok = 0;
            }
            r->raw_off = r->raw_len = 0;
        }
        if (!ok) conn_close(r);
        if (!ok) return 0;
        if (!r->secure) return 2;       /* 2: through a proxy, plainly */
    } else if (!tcp_connect(r, c->host, c->port)) {
        return 0;
    }
    if (r->secure) {
        char err[256] = "";
        struct tls_config cfg = {0};
        cfg.ca_file = getenv("SSL_CERT_FILE");
        cfg.alpn = "http/1.1";
        r->tls = tls_connect(r->fd, c->host, &cfg, err, sizeof err);
        if (!r->tls) {
            if (w64_trace) fprintf(stderr, "winrun: winhttp: %s: %s\n", c->host, err);
            conn_close(r);
            wh_set_error(ERROR_WINHTTP_SECURE_FAILURE);
            return 0;
        }
    }
    return 1;
}

/* ---- sending ---- */

static int send_head(struct wh *r, int via_proxy)
{
    struct wh *c = r->parent, *s = session_of(r);
    size_t cap = 1024 + strlen(r->path) + strlen(c->host) + (r->headers ? strlen(r->headers) : 0) +
                 (s->agent ? strlen(s->agent) : 0);
    char *h = malloc(cap);
    if (!h) return 0;
    int def = c->port == (r->secure ? 443 : 80);
    char hostport[300];
    snprintf(hostport, sizeof hostport, def ? "%s" : "%s:%d", c->host, c->port);
    int n = snprintf(h, cap, "%s %s%s%s HTTP/1.1\r\nHost: %s\r\n", r->verb, via_proxy ? "http://" : "",
                     via_proxy ? hostport : "", r->path, hostport);
    if (s->agent && !(r->headers && strcasestr(r->headers, "\nuser-agent:")))
        n += snprintf(h + n, cap - (size_t)n, "User-Agent: %s\r\n", s->agent);
    if (r->total_len || strcmp(r->verb, "GET"))
        if (!(r->headers && strcasestr(r->headers, "content-length:")))
            n += snprintf(h + n, cap - (size_t)n, "Content-Length: %lu\r\n", (unsigned long)r->total_len);
    if (r->headers) n += snprintf(h + n, cap - (size_t)n, "%s", r->headers);
    n += snprintf(h + n, cap - (size_t)n, "\r\n");
    int ok = net_write(r, h, (size_t)n);
    free(h);
    if (ok && r->body && r->body_len) {
        ok = net_write(r, r->body, r->body_len);
        r->sent_len = r->body_len;
    }
    return ok;
}

static int do_send(struct wh *r)
{
    conn_close(r);
    free(r->resp);
    r->resp = NULL;
    r->status = 0;
    r->eof = 0;
    r->sent_len = 0;
    int how = connect_server(r);
    if (!how) return 0;
    return send_head(r, how == 2);
}

/* ---- receiving ---- */

/* a response header's value (the first, or the index-th), or NULL; *len its length */
static const char *find_header(const char *resp, const char *name, int index, size_t *len)
{
    if (!resp) return NULL;
    size_t nl = strlen(name);
    const char *p = strstr(resp, "\r\n");
    while (p && p[2]) {
        p += 2;
        const char *e = strstr(p, "\r\n");
        if (!e) break;
        if ((size_t)(e - p) > nl && p[nl] == ':' && !strncasecmp(p, name, nl)) {
            if (index-- == 0) {
                const char *v = p + nl + 1;
                while (*v == ' ' || *v == '\t') v++;
                *len = (size_t)(e - v);
                while (*len && (v[*len - 1] == ' ' || v[*len - 1] == '\t')) (*len)--;
                return v;
            }
        }
        p = e;
    }
    return NULL;
}

static int read_head(struct wh *r)
{
    for (;;) {
        char *line = net_line(r);
        if (!line) return 0;
        int major = 0, minor = 0, code = 0;
        if (sscanf(line, "HTTP/%d.%d %d", &major, &minor, &code) != 3 || code < 100 || code > 999) {
            free(line);
            wh_set_error(ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
            return 0;
        }
        size_t cap = strlen(line) + 256, len = 0;
        char *resp = malloc(cap);
        if (!resp) {
            free(line);
            return 0;
        }
        len = (size_t)snprintf(resp, cap, "%s\r\n", line);
        free(line);
        for (;;) {
            char *h = net_line(r);
            if (!h) {
                free(resp);
                return 0;
            }
            size_t hl = strlen(h);
            if (len + hl + 3 > cap) {
                cap = (len + hl + 3) * 2;
                char *nr = realloc(resp, cap);
                if (!nr) {
                    free(h);
                    free(resp);
                    return 0;
                }
                resp = nr;
            }
            memcpy(resp + len, h, hl);
            len += hl;
            memcpy(resp + len, "\r\n", 3);
            len += 2;
            free(h);
            if (!hl) break;
        }
        if (code == 100 || (code >= 102 && code < 200)) {   /* 100 Continue and the like: the real one follows */
            free(resp);
            continue;
        }
        free(r->resp);
        r->resp = resp;
        r->status = code;
        break;
    }
    size_t vl;
    const char *te = find_header(r->resp, "Transfer-Encoding", 0, &vl);
    const char *cl = find_header(r->resp, "Content-Length", 0, &vl);
    r->chunked = te && strncasecmp(te, "identity", 8) != 0;
    r->chunk_state = 0;
    r->left = cl && !r->chunked ? strtoll(cl, NULL, 10) : -1;
    if (!strcmp(r->verb, "HEAD") || r->status == 204 || r->status == 304) {
        r->left = 0;
        r->chunked = 0;
    }
    r->eof = r->left == 0;
    return 1;
}

/* up to n bytes of the body; 0 at its end, -1 on an error */
static long body_read(struct wh *r, void *dst, size_t n)
{
    if (r->eof || !n) return 0;
    for (;;) {
        if (r->chunked && r->chunk_state != 1) {
            if (r->chunk_state == 2) {
                r->eof = 1;
                return 0;
            }
            char *line = net_line(r);
            if (!line) return -1;
            if (!*line) {               /* the \r\n after a chunk */
                free(line);
                continue;
            }
            long long size = strtoll(line, NULL, 16);
            free(line);
            if (size <= 0) {
                /* the last chunk, then trailers up to an empty line */
                for (;;) {
                    char *t = net_line(r);
                    if (!t) break;
                    int end = !*t;
                    free(t);
                    if (end) break;
                }
                r->chunk_state = 2;
                r->eof = 1;
                return 0;
            }
            r->left = size;
            r->chunk_state = 1;
        }
        if (r->raw_off == r->raw_len) {
            int f = net_fill(r);
            if (f < 0) return -1;
            if (!f) {
                if (r->left > 0 || r->chunked) {
                    wh_set_error(ERROR_WINHTTP_CONNECTION_ERROR);
                    return -1;
                }
                r->eof = 1;
                return 0;
            }
        }
        size_t have = r->raw_len - r->raw_off;
        if (have > n) have = n;
        if (r->left >= 0 && (long long)have > r->left) have = (size_t)r->left;
        memcpy(dst, r->raw + r->raw_off, have);
        r->raw_off += have;
        if (r->left >= 0) {
            r->left -= (long long)have;
            if (!r->left) {
                if (r->chunked) r->chunk_state = 0;
                else r->eof = 1;
            }
        }
        if (have) return (long)have;
    }
}

/* what is ready without waiting (or after one read), for QueryDataAvailable */
static long body_available(struct wh *r)
{
    if (r->eof) return 0;
    if (r->chunked && r->chunk_state != 1) {
        /* a size line first: read it into place */
        if (r->chunk_state == 0) {
            char *line = net_line(r);
            if (!line) return -1;
            while (line && !*line) {
                free(line);
                line = net_line(r);
            }
            if (!line) return -1;
            long long size = strtoll(line, NULL, 16);
            free(line);
            if (size <= 0) {
                for (;;) {
                    char *t = net_line(r);
                    if (!t) break;
                    int end = !*t;
                    free(t);
                    if (end) break;
                }
                r->chunk_state = 2;
                r->eof = 1;
                return 0;
            }
            r->left = size;
            r->chunk_state = 1;
        }
        if (r->eof) return 0;
    }
    if (r->raw_off == r->raw_len) {
        int f = net_fill(r);
        if (f < 0) return -1;
        if (!f) {
            if (r->left > 0 || r->chunked) {
                wh_set_error(ERROR_WINHTTP_CONNECTION_ERROR);
                return -1;
            }
            r->eof = 1;
            return 0;
        }
    }
    size_t have = r->raw_len - r->raw_off;
    if (r->left >= 0 && (long long)have > r->left) have = (size_t)r->left;
    return (long)have;
}

/* a URL, absolute or not, into r's connection and path; 0 if it can't be followed */
static int retarget(struct wh *r, const char *loc, size_t len)
{
    char *u = strndup(loc, len);
    if (!u) return 0;
    struct wh *c = r->parent;
    int ok = 1;
    if (!strncasecmp(u, "http://", 7) || !strncasecmp(u, "https://", 8)) {
        int sec = u[4] == 's' || u[4] == 'S';
        if (r->secure && !sec && !r->https_to_http) ok = 0;
        char *h = u + (sec ? 8 : 7), *path = strchr(h, '/');
        char *hp = path ? strndup(h, (size_t)(path - h)) : strdup(h);
        if (!hp) ok = 0;
        if (ok) {
            int port = sec ? 443 : 80;
            char *colon = strrchr(hp, ':');
            if (colon && !strchr(colon, ']')) {
                port = atoi(colon + 1);
                *colon = 0;
            }
            char *host = hp[0] == '[' ? strndup(hp + 1, strlen(hp) - 2) : strdup(hp);
            free(c->host);
            c->host = host;
            c->port = port;
            r->secure = sec;
            free(r->path);
            r->path = strdup(path ? path : "/");
        }
        free(hp);
    } else if (u[0] == '/') {
        free(r->path);
        r->path = strdup(u);
    } else {
        /* relative to the current path's directory */
        const char *slash = strrchr(r->path, '/');
        size_t dl = slash ? (size_t)(slash - r->path) + 1 : 1;
        char *np = malloc(dl + strlen(u) + 2);
        if (np) {
            if (slash) memcpy(np, r->path, dl);
            else np[0] = '/';
            strcpy(np + dl, u);
            free(r->path);
            r->path = np;
        }
    }
    free(u);
    return ok && c->host && r->path;
}

static int do_receive(struct wh *r)
{
    for (int hops = 0;; hops++) {
        if (r->sent_len < r->total_len) {
            wh_set_error(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
            return 0;
        }
        if (!read_head(r)) return 0;
        int code = r->status;
        size_t ll;
        const char *loc = find_header(r->resp, "Location", 0, &ll);
        if (r->no_redirect || !loc || !(code == 301 || code == 302 || code == 303 || code == 307 || code == 308))
            return 1;
        if (hops >= 10) {
            wh_set_error(ERROR_WINHTTP_REDIRECT_FAILED);
            return 0;
        }
        if (!retarget(r, loc, ll)) return 1;      /* not followed: the program sees the redirect */
        if (code == 303 || ((code == 301 || code == 302) && !strcmp(r->verb, "POST"))) {
            free(r->verb);
            r->verb = strdup("GET");
            r->body = NULL;
            r->body_len = r->total_len = 0;
        }
        if (!do_send(r)) return 0;
    }
}

/* ---- the API ---- */

static struct wh *wh_new(int kind, struct wh *parent)
{
    struct wh *w = calloc(1, sizeof *w);
    if (!w) {
        wh_set_error(8);
        return NULL;
    }
    w->kind = kind;
    w->parent = parent;
    w->fd = -1;
    if (parent) {
        w->cb = parent->cb;
        w->cb_mask = parent->cb_mask;
        w->ctx = parent->ctx;
    }
    return w;
}

WINAPI void *winhttp_WinHttpOpen(const WCHAR *agent, DWORD access, const WCHAR *proxy, const WCHAR *bypass, DWORD flags)
{
    struct wh *s = wh_new(K_SESSION, NULL);
    if (!s) return NULL;
    s->agent = wdup8(agent);
    s->access = (int)access;
    s->proxy = access == WINHTTP_ACCESS_TYPE_NAMED_PROXY ? wdup8(proxy) : NULL;
    s->bypass = wdup8(bypass);
    s->async = (flags & WINHTTP_FLAG_ASYNC) != 0;
    s->t_connect = 60000;
    s->t_send = 30000;
    s->t_receive = 30000;
    return s;
}

WINAPI void *winhttp_WinHttpConnect(void *session, const WCHAR *server, WORD port, DWORD reserved)
{
    struct wh *s = wh_of(session, K_SESSION);
    (void)reserved;
    if (!s) return NULL;
    if (!server || !*server) {
        wh_set_error(ERROR_WINHTTP_INVALID_URL);
        return NULL;
    }
    struct wh *c = wh_new(K_CONNECT, s);
    if (!c) return NULL;
    c->host = wdup8(server);
    c->port = port ? port : 0;          /* INTERNET_DEFAULT_PORT: by the request's scheme */
    return c;
}

WINAPI void *winhttp_WinHttpOpenRequest(void *conn, const WCHAR *verb, const WCHAR *path, const WCHAR *version,
                                        const WCHAR *referrer, const WCHAR **accept, DWORD flags)
{
    struct wh *c = wh_of(conn, K_CONNECT);
    (void)version;
    if (!c) return NULL;
    struct wh *r = wh_new(K_REQUEST, c);
    if (!r) return NULL;
    r->verb = verb && *verb ? wdup8(verb) : strdup("GET");
    char *p = path && *path ? wdup8(path) : strdup("/");
    if (p && p[0] != '/' && strncasecmp(p, "http", 4)) {
        char *q = malloc(strlen(p) + 2);
        if (q) {
            q[0] = '/';
            strcpy(q + 1, p);
        }
        free(p);
        p = q;
    }
    r->path = p;
    r->secure = (flags & WINHTTP_FLAG_SECURE) != 0;
    if (!c->port) c->port = r->secure ? 443 : 80;
    if (referrer && *referrer) {
        char *ref = wdup8(referrer);
        size_t n = strlen(ref ? ref : "") + 16;
        r->headers = malloc(n);
        if (r->headers) snprintf(r->headers, n, "Referer: %s\r\n", ref ? ref : "");
        free(ref);
    }
    if (accept && accept[0]) {
        size_t n = 16;
        for (int i = 0; accept[i]; i++) n += wlen(accept[i]) * 3 + 2;
        char *a = malloc(n);
        if (a) {
            size_t k = (size_t)snprintf(a, n, "Accept: ");
            for (int i = 0; accept[i]; i++) {
                char *t = wdup8(accept[i]);
                k += (size_t)snprintf(a + k, n - k, "%s%s", i ? ", " : "", t ? t : "");
                free(t);
            }
            snprintf(a + k, n - k, "\r\n");
            size_t old = r->headers ? strlen(r->headers) : 0;
            char *nh = realloc(r->headers, old + strlen(a) + 1);
            if (nh) {
                if (!old) nh[0] = 0;
                strcat(nh, a);
                r->headers = nh;
            }
            free(a);
        }
    }
    return r;
}

/* WINHTTP_ADDREQ_FLAG_REPLACE (0x80000000) takes out a header of the same name first */
WINAPI BOOL winhttp_WinHttpAddRequestHeaders(void *req, const WCHAR *headers, DWORD len, DWORD mods)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r || !headers) return FALSE;
    char *h = len == (DWORD)-1 ? w2u(headers, -1) : w2u(headers, (long)len);
    if (!h) return FALSE;
    /* each line, ending in \r\n */
    for (char *line = h, *next; line && *line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) {
            *next++ = 0;
            while (*next == '\r' || *next == '\n') next++;
        }
        if (!*line) continue;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        size_t nl = (size_t)(colon - line);
        if ((mods & 0x80000000u) && r->headers) {
            /* REPLACE: out with the old one */
            for (char *p = r->headers; *p;) {
                char *e = strstr(p, "\r\n");
                if (!e) break;
                if (!strncasecmp(p, line, nl) && p[nl] == ':') {
                    memmove(p, e + 2, strlen(e + 2) + 1);
                    continue;
                }
                p = e + 2;
            }
            if (!colon[1] || (colon[1] == ' ' && !colon[2])) continue;     /* an empty value: removed only */
        }
        size_t old = r->headers ? strlen(r->headers) : 0;
        char *nh = realloc(r->headers, old + strlen(line) + 3);
        if (!nh) break;
        if (!old) nh[0] = 0;
        strcat(nh, line);
        strcat(nh, "\r\n");
        r->headers = nh;
    }
    free(h);
    return TRUE;
}

/* run fn for r now, or (an asynchronous session) on the thread pool */
struct job {
    struct wh *r;
    int (*fn)(struct wh *r, struct job *j);
    void *buf;
    DWORD n, *out;
    int api;
};

WINAPI BOOL k32_TrySubmitThreadpoolCallback(void *fn, void *ctx, void *env);

static WINAPI void job_run(void *instance, void *ctx)
{
    struct job *j = ctx;
    (void)instance;
    if (!j->fn(j->r, j)) {
        struct {
            ULONG_PTR result;
            DWORD error;
        } ar = {(ULONG_PTR)j->api, w64_teb()->last_error};
        tell(j->r, WINHTTP_CALLBACK_STATUS_REQUEST_ERROR, &ar, sizeof ar);
    }
    free(j);
}

static BOOL start(struct wh *r, int (*fn)(struct wh *, struct job *), void *buf, DWORD n, DWORD *out, int api)
{
    struct job j = {r, fn, buf, n, out, api};
    if (!session_of(r)->async) return fn(r, &j);
    struct job *a = malloc(sizeof *a);
    if (!a) {
        wh_set_error(8);
        return FALSE;
    }
    *a = j;
    a->out = NULL;                      /* answered through the callback */
    if (!k32_TrySubmitThreadpoolCallback((void *)job_run, a, NULL)) {
        free(a);
        return FALSE;
    }
    return TRUE;
}

static int job_send(struct wh *r, struct job *j)
{
    (void)j;
    if (!do_send(r)) return 0;
    tell(r, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, NULL, 0);
    return 1;
}

WINAPI BOOL winhttp_WinHttpSendRequest(void *req, const WCHAR *headers, DWORD hlen, const void *body, DWORD body_len,
                                       DWORD total, ULONG_PTR ctx)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r) return FALSE;
    if (headers && hlen && !winhttp_WinHttpAddRequestHeaders(req, headers, hlen, 0x20000000u /* ADD */)) return FALSE;
    r->body = body;
    r->body_len = body ? body_len : 0;
    r->total_len = total > r->body_len ? total : r->body_len;
    if (ctx) r->ctx = ctx;
    return start(r, job_send, NULL, 0, NULL, API_SEND_REQUEST);
}

static int job_write(struct wh *r, struct job *j)
{
    if (!net_write(r, j->buf, j->n)) return 0;
    r->sent_len += j->n;
    if (j->out) *j->out = j->n;
    DWORD n = j->n;
    tell(r, WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE, &n, sizeof n);
    return 1;
}

WINAPI BOOL winhttp_WinHttpWriteData(void *req, const void *buf, DWORD n, DWORD *written)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r) return FALSE;
    if (r->fd < 0) {
        wh_set_error(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
        return FALSE;
    }
    if (written) *written = 0;
    return start(r, job_write, (void *)buf, n, written, API_WRITE_DATA);
}

static int job_receive(struct wh *r, struct job *j)
{
    (void)j;
    if (!do_receive(r)) return 0;
    tell(r, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, NULL, 0);
    return 1;
}

WINAPI BOOL winhttp_WinHttpReceiveResponse(void *req, void *reserved)
{
    struct wh *r = wh_of(req, K_REQUEST);
    (void)reserved;
    if (!r) return FALSE;
    if (r->fd < 0) {
        wh_set_error(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
        return FALSE;
    }
    return start(r, job_receive, NULL, 0, NULL, API_RECEIVE_RESPONSE);
}

static int job_available(struct wh *r, struct job *j)
{
    long n = r->resp ? body_available(r) : -1;
    if (n < 0) {
        if (!r->resp) wh_set_error(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
        return 0;
    }
    if (j->out) *j->out = (DWORD)n;
    DWORD v = (DWORD)n;
    tell(r, WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE, &v, sizeof v);
    return 1;
}

WINAPI BOOL winhttp_WinHttpQueryDataAvailable(void *req, DWORD *avail)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r) return FALSE;
    if (avail) *avail = 0;
    return start(r, job_available, NULL, 0, avail, API_QUERY_DATA_AVAILABLE);
}

static int job_read(struct wh *r, struct job *j)
{
    DWORD got = 0;
    while (got < j->n) {
        long k = body_read(r, (uint8_t *)j->buf + got, j->n - got);
        if (k < 0) return 0;
        if (!k) break;
        got += (DWORD)k;
        /* what is here already; one more read only while nothing is */
        if (r->raw_off == r->raw_len && got) break;
    }
    if (j->out) *j->out = got;
    tell(r, WINHTTP_CALLBACK_STATUS_READ_COMPLETE, j->buf, got);
    return 1;
}

WINAPI BOOL winhttp_WinHttpReadData(void *req, void *buf, DWORD n, DWORD *got)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r) return FALSE;
    if (got) *got = 0;
    if (!r->resp) {
        wh_set_error(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
        return FALSE;
    }
    return start(r, job_read, buf, n, got, API_READ_DATA);
}

/* the header names WinHttpQueryHeaders has numbers for */
static const struct {
    int level;
    const char *name;
} hnames[] = {
    {0, "Mime-Version"}, {1, "Content-Type"}, {2, "Content-Transfer-Encoding"}, {3, "Content-ID"},
    {4, "Content-Description"}, {5, "Content-Length"}, {6, "Content-Language"}, {7, "Allow"}, {8, "Public"},
    {9, "Date"}, {10, "Expires"}, {11, "Last-Modified"}, {12, "Message-ID"}, {13, "URI"}, {14, "Derived-From"},
    {15, "Cost"}, {16, "Link"}, {17, "Pragma"}, {23, "Connection"}, {24, "Accept"}, {25, "Accept-Charset"},
    {26, "Accept-Encoding"}, {27, "Accept-Language"}, {28, "Authorization"}, {29, "Content-Encoding"},
    {30, "Forwarded"}, {31, "From"}, {32, "If-Modified-Since"}, {33, "Location"}, {34, "Orig-URI"},
    {35, "Referer"}, {36, "Retry-After"}, {37, "Server"}, {38, "Title"}, {39, "User-Agent"},
    {40, "WWW-Authenticate"}, {41, "Proxy-Authenticate"}, {42, "Accept-Ranges"}, {43, "Set-Cookie"},
    {44, "Cookie"}, {47, "Refresh"}, {48, "Content-Disposition"}, {49, "Age"}, {50, "Cache-Control"},
    {51, "Content-Base"}, {52, "Content-Location"}, {53, "Content-MD5"}, {54, "Content-Range"}, {55, "ETag"},
    {56, "Host"}, {57, "If-Match"}, {58, "If-None-Match"}, {59, "If-Range"}, {60, "If-Unmodified-Since"},
    {61, "Max-Forwards"}, {62, "Proxy-Authorization"}, {63, "Range"}, {64, "Transfer-Encoding"}, {65, "Upgrade"},
    {66, "Vary"}, {67, "Via"}, {68, "Warning"}, {69, "Expect"}, {70, "Proxy-Connection"}, {71, "Unless-Modified-Since"},
};

/* give out text (UTF-8) as WCHARs, or as a number with WINHTTP_QUERY_FLAG_NUMBER */
static BOOL give(const char *s, size_t n, DWORD level, void *buf, DWORD *len)
{
    if (level & WINHTTP_QUERY_FLAG_NUMBER) {
        if (!buf || !len || *len < 4) {
            if (len) *len = 4;
            wh_set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        char t[32];
        size_t k = n < sizeof t - 1 ? n : sizeof t - 1;
        memcpy(t, s, k);
        t[k] = 0;
        *(DWORD *)buf = (DWORD)strtoul(t, NULL, 10);
        *len = 4;
        return TRUE;
    }
    char *t = strndup(s, n);
    size_t wl = 0;
    WCHAR *w = t ? u2w(t, -1, &wl) : NULL;
    free(t);
    if (!w) {
        wh_set_error(8);
        return FALSE;
    }
    wl = wlen(w);
    DWORD need = (DWORD)((wl + 1) * sizeof(WCHAR));
    if (!len || !buf || *len < need) {
        if (len) *len = need;
        free(w);
        wh_set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, w, need);
    *len = need - sizeof(WCHAR);
    free(w);
    return TRUE;
}

WINAPI BOOL winhttp_WinHttpQueryHeaders(void *req, DWORD level, const WCHAR *name, void *buf, DWORD *len, DWORD *index)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r) return FALSE;
    int what = (int)(level & 0xffff);
    if (level & WINHTTP_QUERY_FLAG_REQUEST_HEADERS) {
        /* the request's own: only the added headers are kept */
        if (what != WINHTTP_QUERY_CUSTOM && what != 22) {
            wh_set_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
            return FALSE;
        }
    } else if (!r->resp) {
        wh_set_error(ERROR_WINHTTP_INCORRECT_HANDLE_STATE);
        return FALSE;
    }
    const char *src = (level & WINHTTP_QUERY_FLAG_REQUEST_HEADERS) ? r->headers : r->resp;
    switch (what) {
    case 19: {                          /* WINHTTP_QUERY_STATUS_CODE */
        char t[8];
        int n = snprintf(t, sizeof t, "%d", r->status);
        return give(t, (size_t)n, level, buf, len);
    }
    case 20: {                          /* WINHTTP_QUERY_STATUS_TEXT */
        const char *sp = strchr(r->resp, ' ');
        sp = sp ? strchr(sp + 1, ' ') : NULL;
        const char *e = strstr(r->resp, "\r\n");
        return sp && e > sp ? give(sp + 1, (size_t)(e - sp - 1), level, buf, len) : give("", 0, level, buf, len);
    }
    case 18: {                          /* WINHTTP_QUERY_VERSION */
        const char *sp = strchr(r->resp, ' ');
        return give(r->resp, sp ? (size_t)(sp - r->resp) : 0, level, buf, len);
    }
    case 21:                            /* WINHTTP_QUERY_RAW_HEADERS: NUL between, two at the end */
    case 22: {                          /* WINHTTP_QUERY_RAW_HEADERS_CRLF */
        if (what == 22) return give(src ? src : "", src ? strlen(src) : 0, level & ~WINHTTP_QUERY_FLAG_NUMBER, buf, len);
        char *t = strdup(src ? src : "");
        if (!t) return FALSE;
        size_t n = strlen(t);
        for (size_t i = 0; i + 1 < n; i++)
            if (t[i] == '\r' && t[i + 1] == '\n') {
                t[i] = 0;
                memmove(t + i + 1, t + i + 2, n - i - 1);
                n--;
            }
        size_t wl = 0;
        WCHAR *w = malloc((n + 2) * sizeof *w);
        if (!w) {
            free(t);
            return FALSE;
        }
        /* each NUL-ended piece, converted */
        for (size_t i = 0; i < n;) {
            size_t k = strlen(t + i), cl = 0;
            WCHAR *piece = u2w(t + i, (long)k, &cl);
            cl = piece ? wlen(piece) : 0;
            WCHAR *nw = realloc(w, (wl + cl + 2) * sizeof *w);
            if (!nw) {
                free(piece);
                break;
            }
            w = nw;
            if (cl) memcpy(w + wl, piece, cl * sizeof *w);
            wl += cl;
            w[wl++] = 0;
            free(piece);
            i += k + 1;
        }
        w[wl++] = 0;
        free(t);
        DWORD need = (DWORD)(wl * sizeof *w);
        if (!buf || !len || *len < need) {
            if (len) *len = need;
            free(w);
            wh_set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        memcpy(buf, w, need);
        *len = need - sizeof *w;
        free(w);
        return TRUE;
    }
    }
    const char *hname = NULL;
    char *custom = NULL;
    if (what == WINHTTP_QUERY_CUSTOM) {
        hname = custom = name ? w2u(name, -1) : NULL;
    } else {
        for (size_t i = 0; i < sizeof hnames / sizeof *hnames; i++)
            if (hnames[i].level == what) hname = hnames[i].name;
    }
    if (!hname) {
        free(custom);
        wh_set_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
        return FALSE;
    }
    int at = index ? (int)*index : 0;
    size_t vl = 0;
    const char *v;
    if (src == r->headers && src) {
        /* the request's headers have no status line: look from the start */
        char *tmp = malloc(strlen(src) + 3);
        if (!tmp) {
            free(custom);
            return FALSE;
        }
        strcpy(tmp, "\r\n");
        strcat(tmp, src);
        v = find_header(tmp, hname, at, &vl);
        char *val = v ? strndup(v, vl) : NULL;
        free(tmp);
        free(custom);
        if (!val) {
            wh_set_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
            return FALSE;
        }
        BOOL ok = give(val, strlen(val), level, buf, len);
        free(val);
        if (ok && index) (*index)++;
        return ok;
    }
    v = find_header(src, hname, at, &vl);
    free(custom);
    if (!v) {
        wh_set_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
        return FALSE;
    }
    BOOL ok = give(v, vl, level, buf, len);
    if (ok && index) (*index)++;
    return ok;
}

WINAPI BOOL winhttp_WinHttpCloseHandle(void *h)
{
    struct wh *w = wh_of(h, 0);
    if (!w) return FALSE;
    void *self = w;
    tell(w, WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING, &self, sizeof self);
    if (w->kind == K_REQUEST) conn_close(w);
    w->kind = 0;
    free(w->agent);
    free(w->proxy);
    free(w->bypass);
    free(w->host);
    free(w->verb);
    free(w->path);
    free(w->headers);
    free(w->resp);
    free(w);
    return TRUE;
}

WINAPI BOOL winhttp_WinHttpSetTimeouts(void *h, int resolve, int conn, int send_ms, int recv_ms)
{
    struct wh *w = wh_of(h, 0);
    (void)resolve;
    if (!w) return FALSE;
    struct wh *s = session_of(w);
    s->t_connect = conn;
    s->t_send = send_ms;
    s->t_receive = recv_ms;
    return TRUE;
}

#define WINHTTP_OPTION_CONNECT_TIMEOUT 3
#define WINHTTP_OPTION_SEND_TIMEOUT 5
#define WINHTTP_OPTION_RECEIVE_TIMEOUT 6
#define WINHTTP_OPTION_CONTEXT_VALUE 45
#define WINHTTP_OPTION_REDIRECT_POLICY 88
#define WINHTTP_OPTION_DISABLE_FEATURE 63
#define WINHTTP_OPTION_SECURITY_FLAGS 31
#define WINHTTP_OPTION_USER_AGENT 41
#define WINHTTP_OPTION_URL 34
#define WINHTTP_OPTION_PROXY 38

WINAPI BOOL winhttp_WinHttpSetOption(void *h, DWORD option, const void *buf, DWORD len)
{
    struct wh *w = h ? wh_of(h, 0) : NULL;
    if (h && !w) return FALSE;
    DWORD v = buf && len >= 4 ? *(const DWORD *)buf : 0;
    switch (option) {
    case WINHTTP_OPTION_CONNECT_TIMEOUT:
        if (w) session_of(w)->t_connect = (int)v;
        return TRUE;
    case WINHTTP_OPTION_SEND_TIMEOUT:
        if (w) session_of(w)->t_send = (int)v;
        return TRUE;
    case WINHTTP_OPTION_RECEIVE_TIMEOUT:
        if (w) session_of(w)->t_receive = (int)v;
        return TRUE;
    case WINHTTP_OPTION_CONTEXT_VALUE:
        if (w && buf && len >= sizeof(ULONG_PTR)) w->ctx = *(const ULONG_PTR *)buf;
        return TRUE;
    case WINHTTP_OPTION_REDIRECT_POLICY:
        /* 0: never, 1: not from https to http (the default), 2: always */
        if (w && w->kind == K_REQUEST) {
            w->no_redirect = v == 0;
            w->https_to_http = v == 2;
        }
        return TRUE;
    case WINHTTP_OPTION_DISABLE_FEATURE:
        if (w && w->kind == K_REQUEST && (v & 2 /* WINHTTP_DISABLE_REDIRECTS */)) w->no_redirect = 1;
        return TRUE;
    case WINHTTP_OPTION_SECURITY_FLAGS:
        /* asking to ignore certificate errors: the certificate is still checked */
        return TRUE;
    case WINHTTP_OPTION_USER_AGENT:
        if (w) {
            struct wh *s = session_of(w);
            free(s->agent);
            s->agent = buf ? w2u((const WCHAR *)buf, (long)len) : NULL;
        }
        return TRUE;
    }
    return TRUE;                        /* the others change nothing here */
}

WINAPI BOOL winhttp_WinHttpQueryOption(void *h, DWORD option, void *buf, DWORD *len)
{
    struct wh *w = wh_of(h, 0);
    if (!w || !len) return FALSE;
    if (option == WINHTTP_OPTION_CONTEXT_VALUE) {
        if (!buf || *len < sizeof(ULONG_PTR)) {
            *len = sizeof(ULONG_PTR);
            wh_set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        *(ULONG_PTR *)buf = w->ctx;
        *len = sizeof(ULONG_PTR);
        return TRUE;
    }
    if (option == WINHTTP_OPTION_URL && w->kind == K_REQUEST) {
        char url[2048];
        struct wh *c = w->parent;
        int def = c->port == (w->secure ? 443 : 80);
        int n = def ? snprintf(url, sizeof url, "%s://%s%s", w->secure ? "https" : "http", c->host, w->path)
                    : snprintf(url, sizeof url, "%s://%s:%d%s", w->secure ? "https" : "http", c->host, c->port, w->path);
        return give(url, (size_t)n, 0, buf, len);
    }
    if (option == WINHTTP_OPTION_SECURITY_FLAGS || option == WINHTTP_OPTION_CONNECT_TIMEOUT ||
        option == WINHTTP_OPTION_SEND_TIMEOUT || option == WINHTTP_OPTION_RECEIVE_TIMEOUT) {
        if (!buf || *len < 4) {
            *len = 4;
            wh_set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        struct wh *s = session_of(w);
        *(DWORD *)buf = option == WINHTTP_OPTION_CONNECT_TIMEOUT ? (DWORD)s->t_connect
                        : option == WINHTTP_OPTION_SEND_TIMEOUT  ? (DWORD)s->t_send
                        : option == WINHTTP_OPTION_RECEIVE_TIMEOUT ? (DWORD)s->t_receive
                                                                   : 0;
        *len = 4;
        return TRUE;
    }
    wh_set_error(ERROR_WINHTTP_INVALID_OPTION);
    return FALSE;
}

WINAPI status_cb winhttp_WinHttpSetStatusCallback(void *h, status_cb cb, DWORD mask, ULONG_PTR reserved)
{
    struct wh *w = wh_of(h, 0);
    (void)reserved;
    if (!w) return (status_cb)(intptr_t)-1;    /* WINHTTP_INVALID_STATUS_CALLBACK */
    status_cb old = w->cb;
    w->cb = cb;
    w->cb_mask = mask;
    return old;
}

WINAPI BOOL winhttp_WinHttpCheckPlatform(void) { return TRUE; }

/* URL_COMPONENTS: each part either copied to the program's buffer, or pointed at in the URL */
struct url_parts {
    DWORD size;
    WCHAR *scheme;
    DWORD scheme_len;
    int nscheme;
    WCHAR *host;
    DWORD host_len;
    WORD port;
    WCHAR *user;
    DWORD user_len;
    WCHAR *pass;
    DWORD pass_len;
    WCHAR *path;
    DWORD path_len;
    WCHAR *extra;
    DWORD extra_len;
};

static BOOL part(const WCHAR *src, DWORD n, WCHAR **dst, DWORD *dlen)
{
    if (!*dst) {
        if (*dlen) {
            *dst = (WCHAR *)src;
            *dlen = n;
        }
        return TRUE;
    }
    if (*dlen <= n) {
        *dlen = n + 1;
        wh_set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(*dst, src, n * sizeof(WCHAR));
    (*dst)[n] = 0;
    *dlen = n;
    return TRUE;
}

WINAPI BOOL winhttp_WinHttpCrackUrl(const WCHAR *url, DWORD len, DWORD flags, struct url_parts *uc)
{
    (void)flags;
    if (!url || !uc) {
        wh_set_error(87);
        return FALSE;
    }
    DWORD n = len ? len : (DWORD)wlen(url);
    const WCHAR *e = url + n, *p = url;
    while (p < e && *p != ':') p++;
    if (p + 2 >= e || p[1] != '/' || p[2] != '/') {
        wh_set_error(ERROR_WINHTTP_UNRECOGNIZED_SCHEME);
        return FALSE;
    }
    DWORD sl = (DWORD)(p - url);
    int https = sl == 5 && (url[4] | 32) == 's' && (url[0] | 32) == 'h';
    int http = sl == 4 && (url[0] | 32) == 'h' && (url[3] | 32) == 'p';
    if (!http && !https) {
        wh_set_error(ERROR_WINHTTP_UNRECOGNIZED_SCHEME);
        return FALSE;
    }
    uc->nscheme = https ? 2 : 1;
    if (!part(url, sl, &uc->scheme, &uc->scheme_len)) return FALSE;
    const WCHAR *auth = p + 3, *ae = auth;
    while (ae < e && *ae != '/' && *ae != '?' && *ae != '#') ae++;
    const WCHAR *at = NULL;
    for (const WCHAR *q = auth; q < ae; q++)
        if (*q == '@') at = q;
    const WCHAR *hs = auth;
    if (at) {
        const WCHAR *colon = auth;
        while (colon < at && *colon != ':') colon++;
        if (!part(auth, (DWORD)(colon - auth), &uc->user, &uc->user_len)) return FALSE;
        if (!part(colon < at ? colon + 1 : at, colon < at ? (DWORD)(at - colon - 1) : 0, &uc->pass, &uc->pass_len))
            return FALSE;
        hs = at + 1;
    } else {
        if (!part(auth, 0, &uc->user, &uc->user_len) || !part(auth, 0, &uc->pass, &uc->pass_len)) return FALSE;
    }
    const WCHAR *he = hs;
    if (he < ae && *he == '[') {
        while (he < ae && *he != ']') he++;
        if (he < ae) he++;
    } else {
        while (he < ae && *he != ':') he++;
    }
    if (he == hs) {
        wh_set_error(ERROR_WINHTTP_INVALID_URL);
        return FALSE;
    }
    if (!part(hs, (DWORD)(he - hs), &uc->host, &uc->host_len)) return FALSE;
    uc->port = https ? 443 : 80;
    if (he < ae && *he == ':') {
        unsigned v = 0;
        for (const WCHAR *q = he + 1; q < ae; q++) {
            if (*q < '0' || *q > '9') {
                wh_set_error(ERROR_WINHTTP_INVALID_URL);
                return FALSE;
            }
            v = v * 10 + (unsigned)(*q - '0');
        }
        uc->port = (WORD)v;
    }
    const WCHAR *ps = ae, *pe = ps;
    while (pe < e && *pe != '?' && *pe != '#') pe++;
    if (!part(ps, (DWORD)(pe - ps), &uc->path, &uc->path_len)) return FALSE;
    if (!part(pe, (DWORD)(e - pe), &uc->extra, &uc->extra_len)) return FALSE;
    return TRUE;
}

/* no proxy configured for Internet Explorer, no automatic proxy found */
WINAPI BOOL winhttp_WinHttpGetIEProxyConfigForCurrentUser(void *cfg)
{
    /* WINHTTP_CURRENT_USER_IE_PROXY_CONFIG: fAutoDetect, then three strings */
    if (!cfg) {
        wh_set_error(87);
        return FALSE;
    }
    memset(cfg, 0, 32);
    return TRUE;
}

WINAPI BOOL winhttp_WinHttpGetDefaultProxyConfiguration(void *info)
{
    /* WINHTTP_PROXY_INFO: dwAccessType, then two strings */
    if (!info) return FALSE;
    memset(info, 0, 24);
    *(DWORD *)info = WINHTTP_ACCESS_TYPE_NO_PROXY;
    return TRUE;
}

WINAPI BOOL winhttp_WinHttpGetProxyForUrl(void *session, const WCHAR *url, void *opts, void *info)
{
    (void)session, (void)url, (void)opts, (void)info;
    wh_set_error(ERROR_WINHTTP_AUTODETECTION_FAILED);
    return FALSE;
}

WINAPI BOOL winhttp_WinHttpDetectAutoProxyConfigUrl(DWORD flags, WCHAR **url)
{
    (void)flags;
    if (url) *url = NULL;
    wh_set_error(ERROR_WINHTTP_AUTODETECTION_FAILED);
    return FALSE;
}

WINAPI BOOL winhttp_WinHttpSetCredentials(void *req, DWORD target, DWORD scheme, const WCHAR *user, const WCHAR *pass,
                                          void *reserved)
{
    (void)target, (void)scheme, (void)reserved;
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r || !user) return FALSE;
    /* Basic: an Authorization header for the next send */
    char *u = w2u(user, -1), *p = pass ? w2u(pass, -1) : strdup("");
    if (!u || !p) {
        free(u);
        free(p);
        return FALSE;
    }
    size_t n = strlen(u) + strlen(p) + 1;
    char *plain = malloc(n + 1);
    snprintf(plain, n + 1, "%s:%s", u, p);
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *enc = malloc(n * 4 / 3 + 8), hdr[1024];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)(uint8_t)plain[i] << 16 | (i + 1 < n ? (unsigned)(uint8_t)plain[i + 1] << 8 : 0) |
                     (i + 2 < n ? (uint8_t)plain[i + 2] : 0);
        enc[k++] = b64[v >> 18 & 63];
        enc[k++] = b64[v >> 12 & 63];
        enc[k++] = i + 1 < n ? b64[v >> 6 & 63] : '=';
        enc[k++] = i + 2 < n ? b64[v & 63] : '=';
    }
    enc[k] = 0;
    snprintf(hdr, sizeof hdr, "Authorization: Basic %s\r\n", enc);
    WCHAR *wh = u2w(hdr, -1, NULL);
    BOOL ok = wh && winhttp_WinHttpAddRequestHeaders(req, wh, (DWORD)-1, 0x80000000u | 0x20000000u);
    free(wh);
    free(u);
    free(p);
    free(plain);
    free(enc);
    return ok;
}

WINAPI BOOL winhttp_WinHttpQueryAuthSchemes(void *req, DWORD *supported, DWORD *first, DWORD *target)
{
    struct wh *r = wh_of(req, K_REQUEST);
    if (!r || !r->resp) return FALSE;
    size_t vl;
    const char *v = find_header(r->resp, "WWW-Authenticate", 0, &vl);
    if (!v || strncasecmp(v, "Basic", 5)) {
        wh_set_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
        return FALSE;
    }
    if (supported) *supported = 1;      /* WINHTTP_AUTH_SCHEME_BASIC */
    if (first) *first = 1;
    if (target) *target = 0;            /* WINHTTP_AUTH_TARGET_SERVER */
    return TRUE;
}
