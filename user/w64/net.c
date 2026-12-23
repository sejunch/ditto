/*
 * net.c: Windows Sockets (ws2_32.dll, and wsock32.dll, its WinSock 1.1
 * name) on Ditto's own TCP/IP.
 *
 * A socket is a file handle on a Linux socket fd, as it is a file handle
 * on Windows, so closesocket, CloseHandle, ReadFile and WriteFile all work
 * on it.  What differs between the two is translated here: the values of
 * the socket options and their levels, AF_INET6 (23 on Windows), the
 * fd_set of select (a count and an array of handles), struct timeval and
 * struct linger (32-bit fields on Windows), struct hostent and struct
 * addrinfo (fields in another order) and the error numbers (WSAE*).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "handle.h"
#include "w64.h"

typedef uint64_t SOCKET;
#define INVALID_SOCKET ((SOCKET)~0ull)
#define SOCKET_ERROR (-1)

#define WIN_AF_INET6 23
#define WIN_SOL_SOCKET 0xffff

/* ---- errors ---- */

static int wsa_from_errno(int e)
{
    switch (e) {
    case 0: return 0;
    case EINTR: return 10004;
    case EBADF: return 10009;
    case EACCES: case EPERM: return 10013;
    case EFAULT: return 10014;
    case EINVAL: return 10022;
    case EMFILE: case ENFILE: return 10024;
    case EAGAIN: case EINPROGRESS: return 10035;    /* WSAEWOULDBLOCK, also for a connect under way */
    case EALREADY: return 10037;
    case ENOTSOCK: return 10038;
    case EDESTADDRREQ: return 10039;
    case EMSGSIZE: return 10040;
    case EPROTOTYPE: return 10041;
    case ENOPROTOOPT: return 10042;
    case EPROTONOSUPPORT: return 10043;
    case ESOCKTNOSUPPORT: return 10044;
    case EOPNOTSUPP: return 10045;
    case EAFNOSUPPORT: return 10047;
    case EADDRINUSE: return 10048;
    case EADDRNOTAVAIL: return 10049;
    case ENETDOWN: return 10050;
    case ENETUNREACH: return 10051;
    case ENETRESET: return 10052;
    case ECONNABORTED: return 10053;
    case ECONNRESET: case EPIPE: return 10054;
    case ENOBUFS: case ENOMEM: return 10055;
    case EISCONN: return 10056;
    case ENOTCONN: return 10057;
    case ESHUTDOWN: return 10058;
    case ETIMEDOUT: return 10060;
    case ECONNREFUSED: return 10061;
    case EHOSTDOWN: return 10064;
    case EHOSTUNREACH: return 10065;
    case ENOSYS: return 10045;
    default: return 10022;
    }
}

static int fail(void)
{
    set_error(wsa_from_errno(errno));
    return SOCKET_ERROR;
}

static int fail_with(DWORD wsa)
{
    set_error(wsa);
    return SOCKET_ERROR;
}

static int started;

static int sock_fd(SOCKET s)
{
    if (!started) {
        set_error(10093);           /* WSANOTINITIALISED */
        return -1;
    }
    int fd = h_fd((HANDLE)(uintptr_t)s);
    if (fd < 0) set_error(10038);   /* WSAENOTSOCK */
    return fd;
}

/* ---- addresses: Windows and Linux agree except for AF_INET6's number ---- */

static int family_in(int f)
{
    return f == WIN_AF_INET6 ? AF_INET6 : f;
}

static int family_out(int f)
{
    return f == AF_INET6 ? WIN_AF_INET6 : f;
}

/* a Windows sockaddr to a Linux one (in a caller's buffer) */
static int addr_in(const void *a, int len, struct sockaddr_storage *out, socklen_t *olen)
{
    if (!a || len < 2 || (size_t)len > sizeof *out) return -1;
    memcpy(out, a, len);
    uint16_t f;
    memcpy(&f, a, 2);
    out->ss_family = family_in(f);
    if (out->ss_family != AF_INET && out->ss_family != AF_INET6) return -2;
    *olen = len;
    return 0;
}

/* a Linux sockaddr back to a Windows caller, cut to its buffer as Windows does */
static int addr_out(const struct sockaddr_storage *a, socklen_t len, void *out, int *olen)
{
    if (!out || !olen) return 0;
    if (*olen < 0) return -1;
    struct sockaddr_storage w = *a;
    w.ss_family = family_out(a->ss_family);
    if ((socklen_t)*olen < len) {
        memcpy(out, &w, *olen);
        *olen = len;
        return -1;                  /* WSAEFAULT on Windows */
    }
    memcpy(out, &w, len);
    *olen = len;
    return 0;
}

/* ---- start and stop ---- */

struct wsadata {
    WORD version, high_version;
    uint16_t max_sockets, max_udp;
    char *vendor;
    char description[257], status[129];
};

WINAPI int ws2_WSAStartup(WORD want, struct wsadata *d)
{
    BYTE major = want & 0xff, minor = want >> 8;
    if (!d) return 10014;
    memset(d, 0, sizeof *d);
    /* the newest version the caller asked for, up to 2.2 */
    WORD got = major > 2 || (major == 2 && minor >= 2) ? 0x0202 : want;
    d->version = got;
    d->high_version = 0x0202;
    d->max_sockets = 0;             /* 0 for 2.x, as Windows reports it */
    d->max_udp = 0;
    if (major < 2) {
        d->max_sockets = 32767;
        d->max_udp = 65467;
    }
    strcpy(d->description, "WinSock 2.0");
    strcpy(d->status, "Running");
    if (major < 1 || (major == 1 && minor < 1)) return 10092;   /* WSAVERNOTSUPPORTED */
    __atomic_add_fetch(&started, 1, __ATOMIC_SEQ_CST);
    return 0;
}

WINAPI int ws2_WSACleanup(void)
{
    if (!started) return fail_with(10093);
    __atomic_sub_fetch(&started, 1, __ATOMIC_SEQ_CST);
    return 0;
}

WINAPI int ws2_WSAGetLastError(void)
{
    return get_error();
}

WINAPI void ws2_WSASetLastError(int e)
{
    set_error(e);
}

/* the blocking hooks of WinSock 1.1: gone since 2.0, and here as there */
WINAPI BOOL ws2_WSAIsBlocking(void) { return FALSE; }
WINAPI int ws2_WSACancelBlockingCall(void) { return fail_with(10045); }
WINAPI void *ws2_WSASetBlockingHook(void *fn) { set_error(10045); return NULL; }
WINAPI int ws2_WSAUnhookBlockingHook(void) { return fail_with(10045); }

/* ---- sockets ---- */

static SOCKET new_socket(int fd)
{
    HANDLE h = h_new(H_FILE, NULL, fd);
    if (!h) {
        close(fd);
        set_error(10024);
        return INVALID_SOCKET;
    }
    return (SOCKET)(uintptr_t)h;
}

WINAPI SOCKET ws2_socket(int af, int type, int protocol)
{
    if (!started) {
        set_error(10093);
        return INVALID_SOCKET;
    }
    int f = family_in(af);
    if (f != AF_INET && f != AF_INET6 && f != AF_UNSPEC) {
        set_error(10047);           /* WSAEAFNOSUPPORT: IPX, NetBIOS, Bluetooth... */
        return INVALID_SOCKET;
    }
    if (f == AF_UNSPEC) f = AF_INET;
    int fd = socket(f, type | SOCK_CLOEXEC, protocol);
    if (fd < 0) {
        fail();
        return INVALID_SOCKET;
    }
    return new_socket(fd);
}

WINAPI SOCKET ws2_WSASocketA(int af, int type, int protocol, void *info, UINT group, DWORD flags)
{
    return ws2_socket(af, type, protocol);
}

WINAPI SOCKET ws2_WSASocketW(int af, int type, int protocol, void *info, UINT group, DWORD flags)
{
    return ws2_socket(af, type, protocol);
}

WINAPI int ws2_closesocket(SOCKET s)
{
    if (sock_fd(s) < 0) return SOCKET_ERROR;
    return h_close((HANDLE)(uintptr_t)s) ? 0 : fail_with(10038);
}

WINAPI int ws2_bind(SOCKET s, const void *addr, int len)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockaddr_storage a;
    socklen_t al;
    int r = addr_in(addr, len, &a, &al);
    if (r) return fail_with(r == -2 ? 10047 : 10014);
    return bind(fd, (struct sockaddr *)&a, al) ? fail() : 0;
}

WINAPI int ws2_connect(SOCKET s, const void *addr, int len)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockaddr_storage a;
    socklen_t al;
    int r = addr_in(addr, len, &a, &al);
    if (r) return fail_with(r == -2 ? 10047 : 10014);
    return connect(fd, (struct sockaddr *)&a, al) ? fail() : 0;
}

WINAPI int ws2_listen(SOCKET s, int backlog)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    if (backlog == 0x7fffffff) backlog = SOMAXCONN;     /* SOMAXCONN on Windows */
    return listen(fd, backlog) ? fail() : 0;
}

WINAPI SOCKET ws2_accept(SOCKET s, void *addr, int *len)
{
    int fd = sock_fd(s);
    if (fd < 0) return INVALID_SOCKET;
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    int n = accept4(fd, (struct sockaddr *)&a, &al, SOCK_CLOEXEC);
    if (n < 0) {
        fail();
        return INVALID_SOCKET;
    }
    if (addr_out(&a, al, addr, len)) {
        close(n);
        set_error(10014);
        return INVALID_SOCKET;
    }
    return new_socket(n);
}

/* MSG_OOB, MSG_PEEK and MSG_DONTROUTE have the same values; MSG_WAITALL is 8 on Windows */
static int msg_flags(int f)
{
    int out = f & (MSG_OOB | MSG_PEEK | MSG_DONTROUTE);
    if (f & 8) out |= MSG_WAITALL;
    return out;
}

WINAPI int ws2_send(SOCKET s, const char *buf, int len, int flags)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    ssize_t n = send(fd, buf, len, msg_flags(flags) | MSG_NOSIGNAL);
    return n < 0 ? fail() : (int)n;
}

WINAPI int ws2_recv(SOCKET s, char *buf, int len, int flags)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    ssize_t n = recv(fd, buf, len, msg_flags(flags));
    return n < 0 ? fail() : (int)n;
}

WINAPI int ws2_sendto(SOCKET s, const char *buf, int len, int flags, const void *to, int tolen)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockaddr_storage a;
    socklen_t al = 0;
    if (to) {
        int r = addr_in(to, tolen, &a, &al);
        if (r) return fail_with(r == -2 ? 10047 : 10014);
    }
    ssize_t n = sendto(fd, buf, len, msg_flags(flags) | MSG_NOSIGNAL, to ? (struct sockaddr *)&a : NULL, al);
    return n < 0 ? fail() : (int)n;
}

WINAPI int ws2_recvfrom(SOCKET s, char *buf, int len, int flags, void *from, int *fromlen)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    ssize_t n = recvfrom(fd, buf, len, msg_flags(flags), (struct sockaddr *)&a, &al);
    if (n < 0) return fail();
    if (from && addr_out(&a, al, from, fromlen)) return fail_with(10014);
    return (int)n;
}

WINAPI int ws2_shutdown(SOCKET s, int how)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    return shutdown(fd, how) ? fail() : 0;     /* SD_RECEIVE 0, SD_SEND 1, SD_BOTH 2: the same */
}

WINAPI int ws2_getsockname(SOCKET s, void *addr, int *len)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    if (getsockname(fd, (struct sockaddr *)&a, &al)) return fail();
    return addr_out(&a, al, addr, len) ? fail_with(10014) : 0;
}

WINAPI int ws2_getpeername(SOCKET s, void *addr, int *len)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    if (getpeername(fd, (struct sockaddr *)&a, &al)) return fail();
    return addr_out(&a, al, addr, len) ? fail_with(10014) : 0;
}

/* ---- options ---- */

enum optkind { O_INT, O_BOOL, O_LINGER, O_TIMEO };

/* a Windows (level, name) to a Linux one; returns -1 for one there is
 * nothing like, 1 for one taken and ignored */
static int opt_map(int level, int name, int *lv, int *nm, enum optkind *k)
{
    *k = O_INT;
    switch (level) {
    case WIN_SOL_SOCKET:
        *lv = SOL_SOCKET;
        switch (name) {
        case 0x0001: *nm = SO_DEBUG; return 0;
        case 0x0004: *nm = SO_REUSEADDR; *k = O_BOOL; return 0;
        case 0x0008: *nm = SO_KEEPALIVE; *k = O_BOOL; return 0;
        case 0x0010: *nm = SO_DONTROUTE; *k = O_BOOL; return 0;
        case 0x0020: *nm = SO_BROADCAST; *k = O_BOOL; return 0;
        case 0x0080: *nm = SO_LINGER; *k = O_LINGER; return 0;
        case 0x0100: *nm = SO_OOBINLINE; *k = O_BOOL; return 0;
        case 0x1001: *nm = SO_SNDBUF; return 0;
        case 0x1002: *nm = SO_RCVBUF; return 0;
        case 0x1003: *nm = SO_SNDLOWAT; return 0;
        case 0x1004: *nm = SO_RCVLOWAT; return 0;
        case 0x1005: *nm = SO_SNDTIMEO; *k = O_TIMEO; return 0;
        case 0x1006: *nm = SO_RCVTIMEO; *k = O_TIMEO; return 0;
        case 0x1007: *nm = SO_ERROR; return 0;
        case 0x1008: *nm = SO_TYPE; return 0;
        case 0x0002: *nm = SO_ACCEPTCONN; return 0;
        case ~0x0004:               /* SO_EXCLUSIVEADDRUSE: a Linux socket is already exclusive */
        case 0x700B:                /* SO_UPDATE_ACCEPT_CONTEXT */
        case 0x700C:                /* SO_CONNECT_TIME */
        case 0x7010:                /* SO_UPDATE_CONNECT_CONTEXT */
            return 1;
        }
        return -1;
    case IPPROTO_TCP:
        *lv = IPPROTO_TCP;
        if (name == 0x0001) { *nm = TCP_NODELAY; *k = O_BOOL; return 0; }
        if (name == 0x0003) { *nm = TCP_KEEPIDLE; return 0; }
        if (name == 0x0010) { *nm = TCP_KEEPCNT; return 0; }
        if (name == 0x0011) { *nm = TCP_KEEPINTVL; return 0; }
        return -1;
    case IPPROTO_IP:
        *lv = IPPROTO_IP;
        if (name == 4) { *nm = IP_TTL; return 0; }
        if (name == 3) { *nm = IP_TOS; return 0; }
        return -1;
    case IPPROTO_IPV6:
        *lv = IPPROTO_IPV6;
        if (name == 27) { *nm = IPV6_V6ONLY; *k = O_BOOL; return 0; }
        if (name == 4) { *nm = IPV6_UNICAST_HOPS; return 0; }
        return -1;
    }
    return -1;
}

WINAPI int ws2_setsockopt(SOCKET s, int level, int name, const char *val, int len)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    int lv, nm;
    enum optkind k;
    int m = opt_map(level, name, &lv, &nm, &k);
    if (m < 0) return fail_with(10042);         /* WSAENOPROTOOPT */
    if (m > 0) return 0;
    if (!val) return fail_with(10014);
    switch (k) {
    case O_LINGER: {
        if (len < 4) return fail_with(10014);
        uint16_t w[2];
        memcpy(w, val, 4);
        struct linger l = {w[0] != 0, w[1]};
        return setsockopt(fd, lv, nm, &l, sizeof l) ? fail() : 0;
    }
    case O_TIMEO: {
        if (len < 4) return fail_with(10014);
        DWORD ms;
        memcpy(&ms, val, 4);
        struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
        return setsockopt(fd, lv, nm, &tv, sizeof tv) ? fail() : 0;
    }
    default: {
        /* Windows takes a BOOL as an int, or as a single byte (a char) */
        int v = 0;
        if (len >= 4) memcpy(&v, val, 4);
        else if (len >= 1) v = (unsigned char)val[0];
        else return fail_with(10014);
        if (k == O_BOOL) v = v != 0;
        return setsockopt(fd, lv, nm, &v, sizeof v) ? fail() : 0;
    }
    }
}

WINAPI int ws2_getsockopt(SOCKET s, int level, int name, char *val, int *len)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    if (!val || !len) return fail_with(10014);
    int lv, nm;
    enum optkind k;
    int m = opt_map(level, name, &lv, &nm, &k);
    if (m < 0) return fail_with(10042);
    if (m > 0) {
        if (*len < 4) return fail_with(10014);
        memset(val, 0, 4);
        *len = 4;
        return 0;
    }
    switch (k) {
    case O_LINGER: {
        struct linger l;
        socklen_t ll = sizeof l;
        if (getsockopt(fd, lv, nm, &l, &ll)) return fail();
        if (*len < 4) return fail_with(10014);
        uint16_t w[2] = {(uint16_t)(l.l_onoff != 0), (uint16_t)l.l_linger};
        memcpy(val, w, 4);
        *len = 4;
        return 0;
    }
    case O_TIMEO: {
        struct timeval tv;
        socklen_t tl = sizeof tv;
        if (getsockopt(fd, lv, nm, &tv, &tl)) return fail();
        if (*len < 4) return fail_with(10014);
        DWORD ms = tv.tv_sec * 1000 + tv.tv_usec / 1000;
        memcpy(val, &ms, 4);
        *len = 4;
        return 0;
    }
    default: {
        int v;
        socklen_t vl = sizeof v;
        if (getsockopt(fd, lv, nm, &v, &vl)) return fail();
        if (nm == SO_ERROR && lv == SOL_SOCKET) v = wsa_from_errno(v);
        if (*len < 1) return fail_with(10014);
        if (*len < 4) {
            val[0] = (char)v;
            *len = 1;
        } else {
            memcpy(val, &v, 4);
            *len = 4;
        }
        return 0;
    }
    }
}

#define W_FIONBIO 0x8004667eu
#define W_FIONREAD 0x4004667fu
#define W_SIOCATMARK 0x40047307u

WINAPI int ws2_ioctlsocket(SOCKET s, LONG cmd, ULONG *arg)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    if (!arg) return fail_with(10014);
    switch ((uint32_t)cmd) {
    case W_FIONBIO: {
        int fl = fcntl(fd, F_GETFL);
        if (fl < 0) return fail();
        fl = *arg ? fl | O_NONBLOCK : fl & ~O_NONBLOCK;
        return fcntl(fd, F_SETFL, fl) ? fail() : 0;
    }
    case W_FIONREAD: {
        int n = 0;
        if (ioctl(fd, FIONREAD, &n)) return fail();
        *arg = n;
        return 0;
    }
    case W_SIOCATMARK: {
        int at = 0;
        if (ioctl(fd, SIOCATMARK, &at)) return fail();
        *arg = at != 0;
        return 0;
    }
    }
    return fail_with(10045);
}

/* ---- select and WSAPoll ---- */

struct win_fd_set {
    UINT count;
    SOCKET fds[64];
};

struct win_timeval {
    int32_t sec, usec;
};

static int set_poll(struct win_fd_set *set, short ev, struct pollfd *p, SOCKET *who, int n)
{
    if (!set) return n;
    for (UINT i = 0; i < set->count && i < 64; i++) {
        int fd = sock_fd(set->fds[i]);
        if (fd < 0) return -1;
        p[n].fd = fd;
        p[n].events = ev;
        p[n].revents = 0;
        who[n] = set->fds[i];
        n++;
    }
    return n;
}

static int set_back(struct win_fd_set *set, short ev, struct pollfd *p, int *k)
{
    if (!set) return 0;
    UINT in = set->count < 64 ? set->count : 64, out = 0;
    for (UINT i = 0; i < in; i++, (*k)++)
        if (p[*k].revents & ev) set->fds[out++] = set->fds[i];
    set->count = out;
    return out;
}

WINAPI int ws2_select(int nfds, struct win_fd_set *rd, struct win_fd_set *wr, struct win_fd_set *ex,
                      const struct win_timeval *tv)
{
    if (!started) return fail_with(10093);
    struct pollfd p[192];
    SOCKET who[192];
    int n = 0;
    if ((n = set_poll(rd, POLLIN, p, who, n)) < 0) return SOCKET_ERROR;
    if ((n = set_poll(wr, POLLOUT, p, who, n)) < 0) return SOCKET_ERROR;
    if ((n = set_poll(ex, POLLPRI, p, who, n)) < 0) return SOCKET_ERROR;
    if (n == 0 && !tv) return fail_with(10022);   /* Windows refuses three empty sets */
    int ms = -1;
    if (tv) {
        if (tv->sec < 0 || tv->usec < 0) return fail_with(10022);
        long long t = (long long)tv->sec * 1000 + (tv->usec + 999) / 1000;
        ms = t > 0x7fffffff ? 0x7fffffff : (int)t;
    }
    int r;
    do r = poll(p, n, ms);
    while (r < 0 && errno == EINTR);
    if (r < 0) return fail();
    /* a socket whose connect failed is in the exception set, and one at
     * end of file or with an error is readable, as on Windows */
    for (int i = 0; i < n; i++)
        if (p[i].revents & (POLLERR | POLLHUP)) p[i].revents |= p[i].events & (POLLIN | POLLPRI);
    int k = 0;
    return set_back(rd, POLLIN, p, &k) + set_back(wr, POLLOUT, p, &k) + set_back(ex, POLLPRI, p, &k);
}

WINAPI int ws2___WSAFDIsSet(SOCKET s, struct win_fd_set *set)
{
    for (UINT i = 0; set && i < set->count && i < 64; i++)
        if (set->fds[i] == s) return 1;
    return 0;
}

struct win_pollfd {
    SOCKET fd;
    int16_t events, revents;
};

#define W_POLLERR 0x0001
#define W_POLLHUP 0x0002
#define W_POLLNVAL 0x0004
#define W_POLLWRNORM 0x0010
#define W_POLLRDNORM 0x0100
#define W_POLLRDBAND 0x0200
#define W_POLLPRI 0x0400

WINAPI int ws2_WSAPoll(struct win_pollfd *fds, ULONG n, int timeout)
{
    if (!started) return fail_with(10093);
    struct pollfd *p = calloc(n ? n : 1, sizeof *p);
    if (!p) return fail_with(10055);
    for (ULONG i = 0; i < n; i++) {
        int fd = h_fd((HANDLE)(uintptr_t)fds[i].fd);
        p[i].fd = fds[i].fd == INVALID_SOCKET ? -1 : (fd < 0 ? -2 : fd);
        short e = 0;
        if (fds[i].events & (W_POLLRDNORM | W_POLLRDBAND)) e |= POLLIN;
        if (fds[i].events & W_POLLPRI) e |= POLLPRI;
        if (fds[i].events & W_POLLWRNORM) e |= POLLOUT;
        p[i].events = e;
    }
    int r;
    do r = poll(p, n, timeout);
    while (r < 0 && errno == EINTR);
    if (r < 0) {
        free(p);
        return fail();
    }
    int ready = 0;
    for (ULONG i = 0; i < n; i++) {
        short w = 0, re = p[i].revents;
        if (p[i].fd == -2) re = POLLNVAL;
        if (re & POLLIN) w |= fds[i].events & (W_POLLRDNORM | W_POLLRDBAND);
        if (re & POLLPRI) w |= W_POLLPRI & fds[i].events;
        if (re & POLLOUT) w |= W_POLLWRNORM;
        if (re & POLLERR) w |= W_POLLERR;
        if (re & POLLHUP) w |= W_POLLHUP;
        if (re & POLLNVAL) w |= W_POLLNVAL;
        fds[i].revents = w;
        if (w) ready++;
    }
    free(p);
    return ready;
}

/* ---- byte order and dotted addresses ---- */

WINAPI uint16_t ws2_htons(uint16_t v) { return htons(v); }
WINAPI uint16_t ws2_ntohs(uint16_t v) { return ntohs(v); }
WINAPI ULONG ws2_htonl(ULONG v) { return htonl(v); }
WINAPI ULONG ws2_ntohl(ULONG v) { return ntohl(v); }

WINAPI ULONG ws2_inet_addr(const char *s)
{
    struct in_addr a;
    if (!s) return INADDR_NONE;
    if (!*s) return INADDR_ANY;     /* Windows: "" is 0.0.0.0 */
    return inet_aton(s, &a) ? a.s_addr : INADDR_NONE;
}

static __thread char ntoa_buf[16];

WINAPI char *ws2_inet_ntoa(ULONG addr)
{
    const unsigned char *b = (const unsigned char *)&addr;
    snprintf(ntoa_buf, sizeof ntoa_buf, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return ntoa_buf;
}

WINAPI int ws2_inet_pton(int af, const char *src, void *dst)
{
    int r = inet_pton(family_in(af), src, dst);
    if (r < 0) set_error(10047);
    return r;
}

WINAPI const char *ws2_inet_ntop(int af, const void *src, char *dst, SIZE_T size)
{
    const char *r = inet_ntop(family_in(af), src, dst, size);
    if (!r) set_error(errno == ENOSPC ? 10022 : 10047);
    return r;
}

/* ---- host names ---- */

WINAPI int ws2_gethostname(char *name, int len)
{
    struct utsname u;
    if (!name) return fail_with(10014);
    const char *h = uname(&u) == 0 && u.nodename[0] ? u.nodename : "ditto";
    if ((int)strlen(h) + 1 > len) return fail_with(10014);
    strcpy(name, h);
    return 0;
}

/* Windows's struct hostent: two shorts where Linux has two ints */
struct win_hostent {
    char *name;
    char **aliases;
    int16_t addrtype, length;
    char **addr_list;
};

struct host_store {
    struct win_hostent h;
    char name[256];
    char *aliases[1];
    char *addrs[17];
    char data[16 * 16];
};

static __thread struct host_store host;

static struct win_hostent *host_out(const char *name, int af, int len, char *const *addrs)
{
    struct host_store *s = &host;
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", name);
    int n = 0;
    for (; addrs && addrs[n] && n < 16 && len <= 16; n++) {
        memcpy(s->data + n * 16, addrs[n], len);
        s->addrs[n] = s->data + n * 16;
    }
    s->h.name = s->name;
    s->h.aliases = s->aliases;
    s->h.addrtype = family_out(af);
    s->h.length = len;
    s->h.addr_list = s->addrs;
    return &s->h;
}

static int resolve_err(int e)
{
    switch (e) {
    case HOST_NOT_FOUND: return 11001;
    case TRY_AGAIN: return 11002;
    case NO_RECOVERY: return 11003;
    default: return 11004;                      /* WSANO_DATA */
    }
}

WINAPI struct win_hostent *ws2_gethostbyname(const char *name)
{
    if (!started) {
        set_error(10093);
        return NULL;
    }
    char self[256];
    if (!name) {
        ws2_gethostname(self, sizeof self);
        name = self;
    }
    struct hostent *h = gethostbyname(name);
    if (h) return host_out(h->h_name, h->h_addrtype, h->h_length, h->h_addr_list);
    int e = h_errno;
    /* the machine's own name, and "localhost", without a resolver */
    char me[256];
    if (!strcasecmp(name, "localhost") || (ws2_gethostname(me, sizeof me) == 0 && !strcasecmp(name, me))) {
        uint32_t lo = htonl(INADDR_LOOPBACK);
        char *one[2] = {(char *)&lo, NULL};
        return host_out(name, AF_INET, 4, one);
    }
    set_error(resolve_err(e));
    return NULL;
}

WINAPI struct win_hostent *ws2_gethostbyaddr(const char *addr, int len, int type)
{
    if (!started) {
        set_error(10093);
        return NULL;
    }
    struct hostent *h = gethostbyaddr(addr, len, family_in(type));
    if (h) return host_out(h->h_name, h->h_addrtype, h->h_length, h->h_addr_list);
    /* an address with no name: answered with the address itself, as Windows does */
    char text[64];
    if (!inet_ntop(family_in(type), addr, text, sizeof text)) {
        set_error(11004);
        return NULL;
    }
    char *one[2] = {(char *)addr, NULL};
    return host_out(text, family_in(type), len, one);
}

/* ---- getaddrinfo: Windows's struct addrinfo has ai_canonname before ai_addr ---- */

struct win_addrinfo {
    int flags, family, socktype, protocol;
    SIZE_T addrlen;
    char *canonname;
    void *addr;
    struct win_addrinfo *next;
};

static int eai_out(int e)
{
    switch (e) {
    case 0: return 0;
    case EAI_AGAIN: return 11002;
    case EAI_BADFLAGS: return 10022;
    case EAI_FAIL: return 11003;
    case EAI_FAMILY: return 10047;
    case EAI_MEMORY: return 8;
    case EAI_NONAME: return 11001;
    case EAI_SERVICE: return 10109;
    case EAI_SOCKTYPE: return 10044;
    default: return 11003;
    }
}

WINAPI void ws2_freeaddrinfo(struct win_addrinfo *ai)
{
    while (ai) {
        struct win_addrinfo *n = ai->next;
        free(ai);
        ai = n;
    }
}

WINAPI int ws2_getaddrinfo(const char *node, const char *service, const struct win_addrinfo *hints,
                           struct win_addrinfo **res)
{
    if (!res) return 10022;
    *res = NULL;
    struct addrinfo h, *got = NULL;
    memset(&h, 0, sizeof h);
    if (hints) {
        /* AI_PASSIVE 1, AI_CANONNAME 2 and AI_NUMERICHOST 4 agree; Windows's
         * AI_NUMERICSERV is 8, AI_ADDRCONFIG 0x400, AI_V4MAPPED 0x800 */
        h.ai_flags = hints->flags & 7;
        if (hints->flags & 0x8) h.ai_flags |= AI_NUMERICSERV;
        if (hints->flags & 0x400) h.ai_flags |= AI_ADDRCONFIG;
        if (hints->flags & 0x800) h.ai_flags |= AI_V4MAPPED;
        h.ai_family = family_in(hints->family);
        h.ai_socktype = hints->socktype;
        h.ai_protocol = hints->protocol;
    }
    int e = getaddrinfo(node, service, hints ? &h : NULL, &got);
    if (e) {
        int w = eai_out(e);
        set_error(w);
        return w;
    }
    struct win_addrinfo **tail = res;
    for (struct addrinfo *a = got; a; a = a->ai_next) {
        size_t cn = a->ai_canonname ? strlen(a->ai_canonname) + 1 : 0;
        struct win_addrinfo *w = calloc(1, sizeof *w + a->ai_addrlen + cn);
        if (!w) {
            freeaddrinfo(got);
            ws2_freeaddrinfo(*res);
            *res = NULL;
            set_error(8);
            return 8;
        }
        w->flags = a->ai_flags & 7;
        w->family = family_out(a->ai_family);
        w->socktype = a->ai_socktype;
        w->protocol = a->ai_protocol;
        w->addrlen = a->ai_addrlen;
        w->addr = (char *)(w + 1);
        memcpy(w->addr, a->ai_addr, a->ai_addrlen);
        uint16_t f = family_out(a->ai_addr->sa_family);
        memcpy(w->addr, &f, 2);
        if (cn) {
            w->canonname = (char *)w->addr + a->ai_addrlen;
            memcpy(w->canonname, a->ai_canonname, cn);
        }
        *tail = w;
        tail = &w->next;
    }
    freeaddrinfo(got);
    return 0;
}

WINAPI int ws2_getnameinfo(const void *sa, int salen, char *host, DWORD hostlen, char *serv, DWORD servlen, int flags)
{
    struct sockaddr_storage a;
    socklen_t al;
    int r = addr_in(sa, salen, &a, &al);
    if (r) return r == -2 ? 10047 : 10014;
    /* NI_NOFQDN 1, NI_NUMERICHOST 2, NI_NAMEREQD 4, NI_NUMERICSERV 8, NI_DGRAM 16: the same */
    int e = getnameinfo((struct sockaddr *)&a, al, host, hostlen, serv, servlen, flags & 31);
    if (e) set_error(eai_out(e));
    return eai_out(e);
}


/* ---- overlapped operations ----
 * WSARecv, WSASend, WSARecvFrom, WSASendTo, AcceptEx, ConnectEx and
 * DisconnectEx.  Without an OVERLAPPED they are the plain calls.  With
 * one, an operation that can end at once ends at once, and still the
 * Windows way (its event set, a packet for the socket's completion port,
 * its completion routine queued); one that can't is left to iocp.c's
 * poller (w64_io_later), which tries it again when the socket is ready,
 * and the call says WSA_IO_PENDING.  The OVERLAPPED's status is an
 * NTSTATUS, as on Windows; WSAGetOverlappedResult turns it back. */

int w64_io_later(HANDLE h, const int *fd, short events, void *ov, int (*act)(void *ctx, NTSTATUS *st, DWORD *n), void *ctx,
                 void (*ended)(void *ctx, NTSTATUS st, DWORD n));
void w64_io_complete(HANDLE h, void *ov, NTSTATUS status, DWORD n);
long w64_apc_tid(void);
int w64_queue_apc_tid(long tid, void (WINAPI *fn)(ULONG_PTR), ULONG_PTR arg);
WINAPI BOOL k32_GetOverlappedResult(HANDLE h, void *ov, DWORD *n, BOOL wait);

#define WSA_IO_PENDING 997
#define WSA_IO_INCOMPLETE 996
#define WSA_OPERATION_ABORTED 995

struct wsaoverlapped {
    uint64_t internal, internal_high;
    uint32_t offset, offset_high;
    HANDLE event;
};

struct wsabuf {
    ULONG len;
    char *buf;
};

static const struct {
    int err;
    uint32_t status;
    int wsa;
} sock_errs[] = {
    {ECONNRESET, 0xC000020D, 10054},    /* STATUS_CONNECTION_RESET */
    {EPIPE, 0xC000013B, 10054},         /* STATUS_LOCAL_DISCONNECT */
    {ECONNREFUSED, 0xC0000236, 10061},  /* STATUS_CONNECTION_REFUSED */
    {ECONNABORTED, 0xC0000241, 10053},  /* STATUS_CONNECTION_ABORTED */
    {ETIMEDOUT, 0xC00000B5, 10060},     /* STATUS_IO_TIMEOUT */
    {ENETUNREACH, 0xC000023C, 10051},   /* STATUS_NETWORK_UNREACHABLE */
    {EHOSTUNREACH, 0xC000023D, 10065},  /* STATUS_HOST_UNREACHABLE */
    {ENOTCONN, 0xC0000184, 10057},      /* STATUS_INVALID_DEVICE_STATE */
    {EMSGSIZE, 0x80000005, 10040},      /* STATUS_BUFFER_OVERFLOW */
    {ECANCELED, 0xC0000120, WSA_OPERATION_ABORTED},
};

static NTSTATUS sock_status(int e)
{
    for (size_t i = 0; i < sizeof sock_errs / sizeof *sock_errs; i++)
        if (sock_errs[i].err == e) return (NTSTATUS)sock_errs[i].status;
    return (NTSTATUS)0xC0000001;        /* STATUS_UNSUCCESSFUL */
}

static int status_wsa(NTSTATUS st)
{
    if (st == STATUS_SUCCESS) return 0;
    for (size_t i = 0; i < sizeof sock_errs / sizeof *sock_errs; i++)
        if ((NTSTATUS)sock_errs[i].status == st) return sock_errs[i].wsa;
    return 10022;
}

enum { OP_RECV, OP_SEND, OP_ACCEPT, OP_CONNECT };

struct sockop {
    int kind, fd, flags;
    struct iovec iov[16];
    int niov;
    size_t total, done;             /* a send: how much in all, how much sent */
    struct sockaddr_storage addr;   /* a send's destination, a receive's sender */
    socklen_t alen;
    void *from;                     /* a receive's: where the sender goes (the program's) */
    int *fromlen;
    /* AcceptEx */
    int acc_fd;
    char *out;
    DWORD recvlen, locallen, remotelen;
    int accepted;
    /* ConnectEx */
    int nonblock_before;
    /* the completion routine */
    void (WINAPI *routine)(DWORD err, DWORD n, void *ov, DWORD flags);
    long tid;
    void *ov;
};

struct routine_call {
    void (WINAPI *routine)(DWORD err, DWORD n, void *ov, DWORD flags);
    DWORD err, n;
    void *ov;
};

static WINAPI void routine_apc(ULONG_PTR p)
{
    struct routine_call c = *(struct routine_call *)p;
    free((void *)p);
    c.routine(c.err, c.n, c.ov, 0);
}

/* an operation has ended: its completion routine, an APC of the thread that started it */
static void op_ended(void *ctx, NTSTATUS st, DWORD n)
{
    struct sockop *o = ctx;
    if (!o->routine) return;
    struct routine_call *c = malloc(sizeof *c);
    if (!c) return;
    *c = (struct routine_call){o->routine, (DWORD)status_wsa(st), n, o->ov};
    if (!w64_queue_apc_tid(o->tid, routine_apc, (ULONG_PTR)c)) free(c);
}

/* the AcceptEx buffer's address areas: the length, then the address (GetAcceptExSockaddrs reads them) */
static void accept_addrs(struct sockop *o)
{
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    char *p = o->out + o->recvlen;
    int room = (int)o->locallen - 4;
    if (room > 0 && !getsockname(o->acc_fd, (struct sockaddr *)&a, &al) && !addr_out(&a, al, p + 4, &room))
        memcpy(p, &room, 4);
    al = sizeof a;
    p += o->locallen;
    room = (int)o->remotelen - 4;
    if (room > 0 && !getpeername(o->acc_fd, (struct sockaddr *)&a, &al) && !addr_out(&a, al, p + 4, &room))
        memcpy(p, &room, 4);
}

/* Try the operation without waiting: 1 when it has ended (*st, *n). */
static int op_try(void *ctx, NTSTATUS *st, DWORD *n)
{
    struct sockop *o = ctx;
    ssize_t r;
    *st = STATUS_SUCCESS;
    switch (o->kind) {
    case OP_RECV: {
        if (!o->total) {                /* a zero-byte receive: it ends when there is something to read */
            struct pollfd pf = {o->fd, POLLIN, 0};
            if (poll(&pf, 1, 0) <= 0) return 0;
            *n = 0;
            return 1;
        }
        struct msghdr m = {0};
        m.msg_iov = o->iov;
        m.msg_iovlen = o->niov;
        if (o->from) {
            m.msg_name = &o->addr;
            m.msg_namelen = sizeof o->addr;
        }
        do r = recvmsg(o->fd, &m, o->flags | MSG_DONTWAIT);
        while (r < 0 && errno == EINTR);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (r < 0) {
            *st = sock_status(errno);
            *n = 0;
            return 1;
        }
        if (o->from) addr_out(&o->addr, m.msg_namelen, o->from, o->fromlen);
        *n = (DWORD)r;
        return 1;
    }
    case OP_SEND:
        while (o->done < o->total) {
            struct msghdr m = {0};
            m.msg_iov = o->iov;
            m.msg_iovlen = o->niov;
            if (o->alen) {
                m.msg_name = &o->addr;
                m.msg_namelen = o->alen;
            }
            do r = sendmsg(o->fd, &m, o->flags | MSG_DONTWAIT | MSG_NOSIGNAL);
            while (r < 0 && errno == EINTR);
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
            if (r < 0) {
                *st = sock_status(errno);
                *n = (DWORD)o->done;
                return 1;
            }
            o->done += (size_t)r;
            /* what is left: past the iovecs sent */
            while (r > 0 && o->niov) {
                if ((size_t)r >= o->iov[0].iov_len) {
                    r -= (ssize_t)o->iov[0].iov_len;
                    memmove(o->iov, o->iov + 1, sizeof *o->iov * (size_t)--o->niov);
                } else {
                    o->iov[0].iov_base = (char *)o->iov[0].iov_base + r;
                    o->iov[0].iov_len -= (size_t)r;
                    r = 0;
                }
            }
            if (o->alen) break;         /* a datagram goes whole or not at all */
        }
        *n = (DWORD)o->done;
        return 1;
    case OP_ACCEPT:
        if (!o->accepted) {
            struct pollfd pf = {o->fd, POLLIN, 0};
            if (poll(&pf, 1, 0) <= 0) return 0;
            int c = accept4(o->fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (c < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
            if (c < 0) {
                *st = sock_status(errno);
                *n = 0;
                return 1;
            }
            int fl = fcntl(c, F_GETFL);
            fcntl(c, F_SETFL, fl & ~O_NONBLOCK);
            /* the connection takes the place of the socket the program gave */
            if (dup3(c, o->acc_fd, O_CLOEXEC) < 0) {
                *st = sock_status(errno);
                close(c);
                *n = 0;
                return 1;
            }
            close(c);
            o->accepted = 1;
            accept_addrs(o);
            /* AcceptEx's first receive waits on the new connection */
            o->fd = o->acc_fd;
            o->kind = OP_RECV;
            o->iov[0] = (struct iovec){o->out, o->recvlen};
            o->niov = 1;
            o->total = o->recvlen;
            if (!o->recvlen) {
                *n = 0;
                return 1;
            }
            if (!op_try(o, st, n)) return 0;
            return 1;
        }
        return 0;
    case OP_CONNECT: {
        struct pollfd pf = {o->fd, POLLOUT, 0};
        if (poll(&pf, 1, 0) <= 0) return 0;
        int e = 0;
        socklen_t el = sizeof e;
        getsockopt(o->fd, SOL_SOCKET, SO_ERROR, &e, &el);
        if (!o->nonblock_before) fcntl(o->fd, F_SETFL, fcntl(o->fd, F_GETFL) & ~O_NONBLOCK);
        if (e) {
            *st = sock_status(e);
            *n = 0;
            return 1;
        }
        DWORD sent = 0;
        if (o->total) {                 /* ConnectEx's data, then */
            r = send(o->fd, o->iov[0].iov_base, o->iov[0].iov_len, MSG_NOSIGNAL);
            if (r > 0) sent = (DWORD)r;
        }
        *n = sent;
        return 1;
    }
    }
    return 1;
}

/* start op on socket s; got: what a call that ends at once says it moved */
static int op_start(SOCKET s, struct sockop *o, struct wsaoverlapped *ov, void *routine, DWORD *got)
{
    HANDLE h = (HANDLE)(uintptr_t)s;
    o->routine = (void (WINAPI *)(DWORD, DWORD, void *, DWORD))routine;
    o->ov = ov;
    o->tid = routine ? w64_apc_tid() : 0;
    NTSTATUS st;
    DWORD n = 0;
    short ev = o->kind == OP_SEND || o->kind == OP_CONNECT ? POLLOUT : POLLIN;
    if (op_try(o, &st, &n)) {
        if (st != STATUS_SUCCESS) {         /* it fails at once: no packet, no routine */
            int e = status_wsa(st);
            free(o);
            return fail_with((DWORD)e);
        }
        if (got) *got = n;
        w64_io_complete(h, ov, st, n);
        op_ended(o, st, n);
        free(o);
        return 0;
    }
    if (!w64_io_later(h, &o->fd, ev, ov, op_try, o, op_ended)) {
        free(o);
        return fail_with(10055);
    }
    return fail_with(WSA_IO_PENDING);
}

static int bufs_in(struct sockop *o, const struct wsabuf *b, DWORD nb)
{
    if (nb > 16) return -1;
    for (DWORD i = 0; i < nb; i++) {
        o->iov[i] = (struct iovec){b[i].buf, b[i].len};
        o->total += b[i].len;
    }
    o->niov = (int)nb;
    return 0;
}

static int wsa_recv(SOCKET s, struct wsabuf *bufs, DWORD nb, DWORD *got, DWORD *flags, void *from, int *fromlen,
                    struct wsaoverlapped *ov, void *routine)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockop *o = calloc(1, sizeof *o);
    if (!o) return fail_with(10055);
    o->kind = OP_RECV;
    o->fd = fd;
    o->flags = flags ? msg_flags((int)*flags) : 0;
    o->from = from;
    o->fromlen = fromlen;
    if (bufs_in(o, bufs, nb)) {
        free(o);
        return fail_with(10055);
    }
    if (flags) *flags = 0;
    if (!ov && !routine) {
        /* the plain call: it waits, unless the socket is non-blocking */
        struct msghdr m = {0};
        m.msg_iov = o->iov;
        m.msg_iovlen = o->niov;
        if (from) {
            m.msg_name = &o->addr;
            m.msg_namelen = sizeof o->addr;
        }
        ssize_t r = recvmsg(fd, &m, o->flags);
        int e = errno;
        if (r >= 0 && from) addr_out(&o->addr, m.msg_namelen, from, fromlen);
        free(o);
        if (r < 0) {
            errno = e;
            return fail();
        }
        if (got) *got = (DWORD)r;
        return 0;
    }
    struct wsaoverlapped dummy = {0};
    return op_start(s, o, ov ? ov : &dummy, routine, got);
}

static int wsa_send(SOCKET s, const struct wsabuf *bufs, DWORD nb, DWORD *sent, DWORD flags, const void *to, int tolen,
                    struct wsaoverlapped *ov, void *routine)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    struct sockop *o = calloc(1, sizeof *o);
    if (!o) return fail_with(10055);
    o->kind = OP_SEND;
    o->fd = fd;
    o->flags = msg_flags((int)flags);
    if (bufs_in(o, bufs, nb)) {
        free(o);
        return fail_with(10055);
    }
    if (to) {
        int r = addr_in(to, tolen, &o->addr, &o->alen);
        if (r) {
            free(o);
            return fail_with(r == -2 ? 10047 : 10014);
        }
    }
    if (!ov && !routine) {
        struct msghdr m = {0};
        m.msg_iov = o->iov;
        m.msg_iovlen = o->niov;
        if (o->alen) {
            m.msg_name = &o->addr;
            m.msg_namelen = o->alen;
        }
        ssize_t r = sendmsg(fd, &m, o->flags | MSG_NOSIGNAL);
        int e = errno;
        free(o);
        if (r < 0) {
            errno = e;
            return fail();
        }
        if (sent) *sent = (DWORD)r;
        return 0;
    }
    struct wsaoverlapped dummy = {0};
    return op_start(s, o, ov ? ov : &dummy, routine, sent);
}

WINAPI int ws2_WSARecv(SOCKET s, struct wsabuf *bufs, DWORD nb, DWORD *got, DWORD *flags, struct wsaoverlapped *ov,
                       void *routine)
{
    return wsa_recv(s, bufs, nb, got, flags, NULL, NULL, ov, routine);
}

WINAPI int ws2_WSARecvFrom(SOCKET s, struct wsabuf *bufs, DWORD nb, DWORD *got, DWORD *flags, void *from,
                           int *fromlen, struct wsaoverlapped *ov, void *routine)
{
    return wsa_recv(s, bufs, nb, got, flags, from, fromlen, ov, routine);
}

WINAPI int ws2_WSASend(SOCKET s, const struct wsabuf *bufs, DWORD nb, DWORD *sent, DWORD flags,
                       struct wsaoverlapped *ov, void *routine)
{
    return wsa_send(s, bufs, nb, sent, flags, NULL, 0, ov, routine);
}

WINAPI int ws2_WSASendTo(SOCKET s, const struct wsabuf *bufs, DWORD nb, DWORD *sent, DWORD flags, const void *to,
                         int tolen, struct wsaoverlapped *ov, void *routine)
{
    return wsa_send(s, bufs, nb, sent, flags, to, tolen, ov, routine);
}

WINAPI BOOL ws2_WSAGetOverlappedResult(SOCKET s, struct wsaoverlapped *ov, DWORD *n, BOOL wait, DWORD *flags)
{
    if (flags) *flags = 0;
    if (k32_GetOverlappedResult((HANDLE)(uintptr_t)s, ov, n, wait)) return TRUE;
    DWORD e = w64_teb()->last_error;
    if (e != WSA_IO_INCOMPLETE) set_error((DWORD)status_wsa((NTSTATUS)ov->internal));
    return FALSE;
}

/* AcceptEx: the next connection on ls becomes as, and the first data
 * from it go to out (recvlen bytes; 0: don't wait for any), followed by
 * the local and the remote address */
WINAPI BOOL ws2_AcceptEx(SOCKET ls, SOCKET as, void *out, DWORD recvlen, DWORD locallen, DWORD remotelen, DWORD *got,
                         struct wsaoverlapped *ov)
{
    int fd = sock_fd(ls), afd = sock_fd(as);
    if (fd < 0 || afd < 0) return FALSE;
    if (!ov || !out || locallen < 20 || remotelen < 20) {
        set_error(10014);
        return FALSE;
    }
    struct sockop *o = calloc(1, sizeof *o);
    if (!o) return fail_with(10055), FALSE;
    o->kind = OP_ACCEPT;
    o->fd = fd;
    o->acc_fd = afd;
    o->out = out;
    o->recvlen = recvlen;
    o->locallen = locallen;
    o->remotelen = remotelen;
    memset((char *)out + recvlen, 0, locallen + remotelen);
    return op_start(ls, o, ov, NULL, got) == 0;
}

WINAPI void ws2_GetAcceptExSockaddrs(void *out, DWORD recvlen, DWORD locallen, DWORD remotelen, void **local,
                                     int *local_len, void **remote, int *remote_len)
{
    char *p = (char *)out + recvlen;
    int l = 0;
    memcpy(&l, p, 4);
    if (local) *local = p + 4;
    if (local_len) *local_len = l;
    p += locallen;
    memcpy(&l, p, 4);
    if (remote) *remote = p + 4;
    if (remote_len) *remote_len = l;
}

static BOOL WINAPI connect_ex(SOCKET s, const void *name, int namelen, void *data, DWORD datalen, DWORD *sent,
                              struct wsaoverlapped *ov)
{
    int fd = sock_fd(s);
    if (fd < 0) return FALSE;
    if (!ov) {
        set_error(10014);
        return FALSE;
    }
    struct sockop *o = calloc(1, sizeof *o);
    if (!o) return fail_with(10055), FALSE;
    o->kind = OP_CONNECT;
    o->fd = fd;
    int r = addr_in(name, namelen, &o->addr, &o->alen);
    if (r) {
        free(o);
        fail_with(r == -2 ? 10047 : 10014);
        return FALSE;
    }
    if (data && datalen) {
        o->iov[0] = (struct iovec){data, datalen};
        o->niov = 1;
        o->total = datalen;
    }
    int fl = fcntl(fd, F_GETFL);
    o->nonblock_before = (fl & O_NONBLOCK) != 0;
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&o->addr, o->alen) && errno != EINPROGRESS) {
        int e = errno;
        if (!o->nonblock_before) fcntl(fd, F_SETFL, fl);
        free(o);
        errno = e;
        fail();
        return FALSE;
    }
    return op_start(s, o, ov, NULL, sent) == 0;
}

static BOOL WINAPI disconnect_ex(SOCKET s, struct wsaoverlapped *ov, DWORD flags, DWORD reserved)
{
    int fd = sock_fd(s);
    if (fd < 0) return FALSE;
    if (shutdown(fd, SHUT_RDWR) && errno != ENOTCONN) return fail(), FALSE;
    if (ov) w64_io_complete((HANDLE)(uintptr_t)s, ov, STATUS_SUCCESS, 0);
    return TRUE;
}

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

static const struct {
    struct guid id;
    void *fn;
} extensions[] = {
    {{0xb5367df1, 0xcbac, 0x11cf, {0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92}}, (void *)ws2_AcceptEx},
    {{0xb5367df2, 0xcbac, 0x11cf, {0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92}}, (void *)ws2_GetAcceptExSockaddrs},
    {{0x25a207b9, 0xddf3, 0x4660, {0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e}}, (void *)connect_ex},
    {{0x7fda2e11, 0x8630, 0x436f, {0xa0, 0x31, 0xf5, 0x36, 0xa6, 0xee, 0xc1, 0x57}}, (void *)disconnect_ex},
};

/* WSAIoctl: the extension functions (AcceptEx, ConnectEx and the like),
 * the base handle (there are no layered providers: the socket itself),
 * keep-alive times, and FIONBIO and FIONREAD */
WINAPI int ws2_WSAIoctl(SOCKET s, DWORD code, void *in, DWORD inlen, void *out, DWORD outlen, DWORD *got,
                        void *overlapped, void *completion)
{
    int fd = sock_fd(s);
    if (fd < 0) return SOCKET_ERROR;
    if (got) *got = 0;
    switch (code) {
    case W_FIONBIO:
    case W_FIONREAD: {
        if ((code == W_FIONBIO && inlen < 4) || (code == W_FIONREAD && outlen < 4)) return fail_with(10014);
        ULONG v = 0;
        if (code == W_FIONBIO) memcpy(&v, in, 4);
        if (ws2_ioctlsocket(s, (LONG)code, &v)) return SOCKET_ERROR;
        if (code == W_FIONREAD) memcpy(out, &v, 4);
        if (got) *got = code == W_FIONREAD ? 4 : 0;
        return 0;
    }
    case 0xC8000006:                    /* SIO_GET_EXTENSION_FUNCTION_POINTER */
        if (!in || inlen < sizeof(struct guid) || !out || outlen < sizeof(void *)) return fail_with(10014);
        for (size_t i = 0; i < sizeof extensions / sizeof *extensions; i++)
            if (!memcmp(in, &extensions[i].id, sizeof(struct guid))) {
                memcpy(out, &extensions[i].fn, sizeof(void *));
                if (got) *got = sizeof(void *);
                return 0;
            }
        return fail_with(10045);
    case 0x48000022:                    /* SIO_BASE_HANDLE */
    case 0x4800001B:                    /* SIO_BSP_HANDLE */
    case 0x4800001C:                    /* SIO_BSP_HANDLE_SELECT */
    case 0x4800001D:                    /* SIO_BSP_HANDLE_POLL */
        if (!out || outlen < sizeof s) return fail_with(10014);
        memcpy(out, &s, sizeof s);
        if (got) *got = sizeof s;
        return 0;
    case 0x98000004: {                  /* SIO_KEEPALIVE_VALS: on, time and interval in ms */
        ULONG kv[3];
        if (!in || inlen < sizeof kv) return fail_with(10014);
        memcpy(kv, in, sizeof kv);
        int on = kv[0] != 0, idle = (int)(kv[1] / 1000), every = (int)(kv[2] / 1000);
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
        if (on && idle > 0) setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
        if (on && every > 0) setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every);
        return 0;
    }
    case 0x9800000C:                    /* SIO_UDP_CONNRESET: a Linux UDP socket reports no such thing */
    case 0x98000010:                    /* SIO_LOOPBACK_FAST_PATH */
        return 0;
    }
    return fail_with(10045);
}

/* wininet: Ditto has no WinINet yet, so opening a session fails the way
   it does on a machine that cannot reach the network; programs (an
   installer's report that it finished, an updater) go on without it. */
WINAPI HANDLE wininet_InternetOpenW(const WCHAR *agent, DWORD access, const WCHAR *proxy, const WCHAR *bypass, DWORD flags)
{
    set_error(12029);                   /* ERROR_INTERNET_CANNOT_CONNECT */
    return NULL;
}

WINAPI HANDLE wininet_InternetOpenA(const char *agent, DWORD access, const char *proxy, const char *bypass, DWORD flags)
{
    set_error(12029);
    return NULL;
}

WINAPI BOOL wininet_InternetCloseHandle(HANDLE h)
{
    set_error(6);
    return FALSE;
}

WINAPI BOOL wininet_InternetGetConnectedState(DWORD *flags, DWORD reserved)
{
    if (flags) *flags = 0x20;           /* INTERNET_CONNECTION_OFFLINE */
    return FALSE;
}

WINAPI BOOL wininet_InternetGetConnectedStateExW(DWORD *flags, WCHAR *name, DWORD len, DWORD reserved)
{
    if (name && len) name[0] = 0;
    return wininet_InternetGetConnectedState(flags, reserved);
}

WINAPI BOOL wininet_InternetGetConnectedStateExA(DWORD *flags, char *name, DWORD len, DWORD reserved)
{
    if (name && len) name[0] = 0;
    return wininet_InternetGetConnectedState(flags, reserved);
}

/* no option can be read without a session */
WINAPI BOOL wininet_InternetQueryOptionW(HANDLE h, DWORD option, void *buf, DWORD *len)
{
    set_error(12018);                   /* ERROR_INTERNET_INCORRECT_HANDLE_TYPE */
    return FALSE;
}

/* ---- the service-provider catalogue ----
 * No layered service providers are installed, and the catalogue lists
 * none: a program that looks for them finds none. */

WINAPI int ws2_WSCEnumProtocols(const int *protocols, void *buf, DWORD *len, int *err)
{
    if (len) *len = 0;
    return 0;
}

WINAPI int ws2_WSCGetProviderPath(const void *id, WCHAR *path, int *len, int *err)
{
    if (err) *err = 10022;          /* WSAEINVAL: no such provider */
    return -1;
}

WINAPI int ws2_WSCGetProviderInfo(const void *id, int type, void *info, size_t *size, DWORD flags, int *err)
{
    if (err) *err = 10022;
    return -1;
}
