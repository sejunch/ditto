/*
 * netcheck.exe: a Windows program that tests what games and network
 * programs need beyond kernel32: Windows Sockets (ws2_32 and wsock32),
 * winmm's timers and wave output, console input records, and a few
 * kernel32 calls old games make (GlobalMemoryStatusEx, GetVersionExA,
 * PulseEvent).
 *
 * The network checks use the loopback address only, so they run on any
 * machine.  Built with clang for x86_64-pc-windows-msvc and lld-link
 * against msvcrt.dll, with every Windows structure written out here from
 * Microsoft's documentation.  It prints a line per check ("통과" or
 * "실패") and exits with the number of failures.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"

int _fltused;

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

/* ---- Windows Sockets ---- */

typedef ULONG_PTR SOCKET;
#define INVALID_SOCKET ((SOCKET)~0ull)
#define SOCKET_ERROR (-1)
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define SOL_SOCKET 0xffff
#define SO_REUSEADDR 4
#define SO_RCVBUF 0x1002
#define SO_TYPE 0x1008
#define SO_RCVTIMEO 0x1006
#define TCP_NODELAY 1
#define FIONBIO ((long)0x8004667e)
#define FIONREAD ((long)0x4004667f)
#define SD_SEND 1
#define WSAEWOULDBLOCK 10035
#define WSAENOTSOCK 10038
#define WSAETIMEDOUT 10060
#define WSAECONNREFUSED 10061
#define INADDR_LOOPBACK 0x7f000001

struct in_addr { ULONG s_addr; };
struct sockaddr { WORD sa_family; char sa_data[14]; };
struct sockaddr_in { short sin_family; unsigned short sin_port; struct in_addr sin_addr; char sin_zero[8]; };
typedef struct { UINT fd_count; SOCKET fd_array[64]; } fd_set;
struct timeval { LONG tv_sec, tv_usec; };
struct hostent { char *h_name; char **h_aliases; short h_addrtype, h_length; char **h_addr_list; };
struct addrinfo {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    SIZE_T ai_addrlen;
    char *ai_canonname;
    struct sockaddr *ai_addr;
    struct addrinfo *ai_next;
};

IMP int WINAPI WSAStartup(WORD version, void *data);
IMP int WINAPI WSACleanup(void);
IMP int WINAPI WSAGetLastError(void);
IMP SOCKET WINAPI socket(int af, int type, int proto);
IMP int WINAPI closesocket(SOCKET s);
IMP int WINAPI bind(SOCKET s, const struct sockaddr *a, int n);
IMP int WINAPI connect(SOCKET s, const struct sockaddr *a, int n);
IMP int WINAPI listen(SOCKET s, int backlog);
IMP SOCKET WINAPI accept(SOCKET s, struct sockaddr *a, int *n);
IMP int WINAPI send(SOCKET s, const char *buf, int n, int flags);
IMP int WINAPI recv(SOCKET s, char *buf, int n, int flags);
IMP int WINAPI sendto(SOCKET s, const char *buf, int n, int flags, const struct sockaddr *a, int an);
IMP int WINAPI recvfrom(SOCKET s, char *buf, int n, int flags, struct sockaddr *a, int *an);
IMP int WINAPI shutdown(SOCKET s, int how);
IMP int WINAPI getsockname(SOCKET s, struct sockaddr *a, int *n);
IMP int WINAPI getpeername(SOCKET s, struct sockaddr *a, int *n);
IMP int WINAPI setsockopt(SOCKET s, int level, int name, const char *v, int n);
IMP int WINAPI getsockopt(SOCKET s, int level, int name, char *v, int *n);
IMP int WINAPI ioctlsocket(SOCKET s, long cmd, ULONG *arg);
IMP int WINAPI select(int nfds, fd_set *r, fd_set *w, fd_set *e, const struct timeval *t);
IMP int WINAPI __WSAFDIsSet(SOCKET s, fd_set *set);
IMP unsigned short WINAPI htons(unsigned short v);
IMP unsigned short WINAPI ntohs(unsigned short v);
IMP ULONG WINAPI htonl(ULONG v);
IMP ULONG WINAPI inet_addr(const char *s);
IMP char *WINAPI inet_ntoa(struct in_addr a);
IMP int WINAPI gethostname(char *name, int n);
IMP struct hostent *WINAPI gethostbyname(const char *name);
IMP int WINAPI getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res);
IMP void WINAPI freeaddrinfo(struct addrinfo *ai);

/* ---- winmm ---- */

typedef UINT MMRESULT;
#define TIME_ONESHOT 0
#define TIME_PERIODIC 1
#define TIME_MS 1
#define TIME_SAMPLES 2
#define TIME_BYTES 4
#define WAVE_MAPPER ((UINT)-1)
#define CALLBACK_NULL 0
#define CALLBACK_FUNCTION 0x30000
#define WAVE_FORMAT_QUERY 1
#define WAVE_FORMAT_PCM 1
#define WHDR_DONE 1
#define WHDR_PREPARED 2
#define WAVERR_BADFORMAT 32
#define WOM_OPEN 0x3bb
#define WOM_CLOSE 0x3bc
#define WOM_DONE 0x3bd

#pragma pack(push, 1)
typedef struct {
    WORD wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX;
#pragma pack(pop)
typedef struct wavehdr {
    char *lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    ULONG_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct wavehdr *lpNext;
    ULONG_PTR reserved;
} WAVEHDR;
typedef struct { UINT wType; union { DWORD ms, sample, cb; BYTE pad[8]; } u; } MMTIME;
typedef void *HWAVEOUT;

IMP DWORD WINAPI timeGetTime(void);
IMP MMRESULT WINAPI timeBeginPeriod(UINT ms);
IMP MMRESULT WINAPI timeEndPeriod(UINT ms);
IMP UINT WINAPI timeSetEvent(UINT delay, UINT res, void (WINAPI *cb)(UINT, UINT, ULONG_PTR, ULONG_PTR, ULONG_PTR),
                             ULONG_PTR user, UINT flags);
IMP MMRESULT WINAPI timeKillEvent(UINT id);
IMP UINT WINAPI waveOutGetNumDevs(void);
IMP MMRESULT WINAPI waveOutOpen(HWAVEOUT *h, UINT dev, const WAVEFORMATEX *f, ULONG_PTR cb, ULONG_PTR inst, DWORD flags);
IMP MMRESULT WINAPI waveOutPrepareHeader(HWAVEOUT h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutUnprepareHeader(HWAVEOUT h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutWrite(HWAVEOUT h, WAVEHDR *w, UINT n);
IMP MMRESULT WINAPI waveOutPause(HWAVEOUT h);
IMP MMRESULT WINAPI waveOutRestart(HWAVEOUT h);
IMP MMRESULT WINAPI waveOutReset(HWAVEOUT h);
IMP MMRESULT WINAPI waveOutClose(HWAVEOUT h);
IMP MMRESULT WINAPI waveOutGetPosition(HWAVEOUT h, MMTIME *t, UINT n);
IMP UINT WINAPI joyGetNumDevs(void);

/* ---- kernel32 extras ---- */

typedef struct {
    WORD EventType;
    union {
        struct {
            BOOL bKeyDown;
            WORD wRepeatCount, wVirtualKeyCode, wVirtualScanCode;
            WCHAR UnicodeChar;
            DWORD dwControlKeyState;
        } Key;
        BYTE pad[16];
    } Event;
} INPUT_RECORD;
typedef struct {
    DWORD dwLength, dwMemoryLoad;
    ULONGLONG ullTotalPhys, ullAvailPhys, ullTotalPageFile, ullAvailPageFile, ullTotalVirtual, ullAvailVirtual,
        ullAvailExtendedVirtual;
} MEMORYSTATUSEX;
typedef struct {
    DWORD dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId;
    char szCSDVersion[128];
} OSVERSIONINFOA;

IMP BOOL WINAPI GlobalMemoryStatusEx(MEMORYSTATUSEX *m);
IMP BOOL WINAPI GetVersionExA(OSVERSIONINFOA *v);
IMP BOOL WINAPI PulseEvent(HANDLE h);
IMP BOOL WINAPI WriteConsoleInputW(HANDLE h, const INPUT_RECORD *r, DWORD n, DWORD *put);
IMP BOOL WINAPI ReadConsoleInputW(HANDLE h, INPUT_RECORD *r, DWORD n, DWORD *got);
IMP BOOL WINAPI PeekConsoleInputW(HANDLE h, INPUT_RECORD *r, DWORD n, DWORD *got);
IMP BOOL WINAPI GetNumberOfConsoleInputEvents(HANDLE h, DWORD *n);
IMP BOOL WINAPI FlushConsoleInputBuffer(HANDLE h);

/* ---- checks ---- */

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    printf("%s: %s", ok ? "통과" : "실패", what);
    if (!ok) printf(" (WSA 오류 %d, 마지막 오류 %u)", WSAGetLastError(), GetLastError());
    printf("\n");
}

static struct sockaddr_in loopback(unsigned short port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

static unsigned short port_of(SOCKET s)
{
    struct sockaddr_in a;
    int n = sizeof a;
    if (getsockname(s, (struct sockaddr *)&a, &n)) return 0;
    return ntohs(a.sin_port);
}

static void names(void)
{
    check(htons(0x1234) == 0x3412 && htonl(0x01020304) == 0x04030201, "htons, htonl");
    ULONG a = inet_addr("10.1.2.3");
    check(a == htonl(0x0a010203), "inet_addr");
    check(inet_addr("not an address") == 0xffffffffu, "inet_addr rejects a name");
    struct in_addr in = {htonl(0xc0a80001)};
    check(!strcmp(inet_ntoa(in), "192.168.0.1"), "inet_ntoa");
    char host[256] = "";
    check(gethostname(host, sizeof host) == 0 && host[0], "gethostname");
    struct hostent *h = gethostbyname("localhost");
    check(h && h->h_addrtype == AF_INET && h->h_length == 4 && h->h_addr_list[0] &&
              *(ULONG *)h->h_addr_list[0] == htonl(INADDR_LOOPBACK),
          "gethostbyname(\"localhost\") is 127.0.0.1, in the 64-bit hostent layout");
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    int r = getaddrinfo("127.0.0.1", "27500", &hints, &res);
    check(r == 0 && res && res->ai_family == AF_INET && res->ai_addrlen == sizeof(struct sockaddr_in) &&
              res->ai_addr && ntohs(((struct sockaddr_in *)res->ai_addr)->sin_port) == 27500,
          "getaddrinfo, in the Windows addrinfo layout");
    if (res) freeaddrinfo(res);
}

static void udp(void)
{
    SOCKET a = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), b = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    check(a != INVALID_SOCKET && b != INVALID_SOCKET, "two UDP sockets");
    struct sockaddr_in any = loopback(0);
    check(!bind(a, (struct sockaddr *)&any, sizeof any) && !bind(b, (struct sockaddr *)&any, sizeof any),
          "bind both to 127.0.0.1 port 0");
    unsigned short pa = port_of(a), pb = port_of(b);
    check(pa && pb && pa != pb, "getsockname gives each its own port");
    int type = 0, tl = sizeof type;
    check(!getsockopt(a, SOL_SOCKET, SO_TYPE, (char *)&type, &tl) && type == SOCK_DGRAM, "getsockopt SO_TYPE");

    ULONG on = 1, avail = 99;
    check(!ioctlsocket(b, FIONBIO, &on), "ioctlsocket FIONBIO");
    char buf[600];
    int got = recv(b, buf, sizeof buf, 0);
    check(got == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, "recv on an empty socket: WSAEWOULDBLOCK");
    fd_set rs = {1, {b}};
    struct timeval zero = {0, 0};
    check(select(0, &rs, NULL, NULL, &zero) == 0 && rs.fd_count == 0, "select: nothing to read yet");

    char msg[512];
    for (int i = 0; i < (int)sizeof msg; i++) msg[i] = (char)(i * 7 + 3);
    struct sockaddr_in to = loopback(pb);
    check(sendto(a, msg, sizeof msg, 0, (struct sockaddr *)&to, sizeof to) == (int)sizeof msg, "sendto");
    struct timeval half = {0, 500000};
    rs.fd_count = 1;
    rs.fd_array[0] = b;
    check(select(0, &rs, NULL, NULL, &half) == 1 && __WSAFDIsSet(b, &rs), "select: the datagram is there");
    check(!ioctlsocket(b, FIONREAD, &avail) && avail == sizeof msg, "ioctlsocket FIONREAD counts its bytes");
    struct sockaddr_in from;
    int fl = sizeof from;
    got = recvfrom(b, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
    check(got == (int)sizeof msg && !memcmp(buf, msg, sizeof msg), "recvfrom: the same 512 bytes");
    check(fl == sizeof from && from.sin_family == AF_INET && ntohs(from.sin_port) == pa &&
              from.sin_addr.s_addr == htonl(INADDR_LOOPBACK),
          "recvfrom: the sender's address");
    check(!closesocket(a) && !closesocket(b), "closesocket");
}

static unsigned short tcp_port;
static volatile LONG client_sent;

static DWORD WINAPI client(void *arg)
{
    (void)arg;
    SOCKET c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in to = loopback(tcp_port);
    if (connect(c, (struct sockaddr *)&to, sizeof to)) return 1;
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
    static char data[100000];
    for (int i = 0; i < (int)sizeof data; i++) data[i] = (char)(i % 251);
    int off = 0;
    while (off < (int)sizeof data) {
        int n = send(c, data + off, (int)sizeof data - off, 0);
        if (n <= 0) return 2;
        off += n;
    }
    client_sent = off;
    shutdown(c, SD_SEND);
    char echo[16];
    int n = recv(c, echo, sizeof echo, 0);
    closesocket(c);
    return n == 2 && echo[0] == 'o' && echo[1] == 'k' ? 0 : 3;
}

static void tcp(void)
{
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1;
    check(l != INVALID_SOCKET && !setsockopt(l, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof one),
          "a TCP socket, SO_REUSEADDR");
    struct sockaddr_in any = loopback(0);
    check(!bind(l, (struct sockaddr *)&any, sizeof any) && !listen(l, 4) && (tcp_port = port_of(l)) != 0,
          "bind and listen");
    HANDLE t = CreateThread(NULL, 0, client, NULL, 0, NULL);
    struct sockaddr_in peer;
    int pl = sizeof peer;
    SOCKET s = accept(l, (struct sockaddr *)&peer, &pl);
    check(s != INVALID_SOCKET && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "accept, with the peer's address");
    struct sockaddr_in p2;
    int p2l = sizeof p2;
    check(!getpeername(s, (struct sockaddr *)&p2, &p2l) && p2.sin_port == peer.sin_port, "getpeername");
    static char got[100000];
    int total = 0, ok = 1;
    for (;;) {
        int n = recv(s, got + total, (int)sizeof got - total, 0);
        if (n <= 0) break;
        total += n;
        if (total == (int)sizeof got) {
            char extra;
            if (recv(s, &extra, 1, 0) != 0) ok = 0;
            break;
        }
    }
    for (int i = 0; i < total; i++)
        if (got[i] != (char)(i % 251)) ok = 0;
    check(ok && total == (int)sizeof got, "100000 bytes across, in order, then the end of the stream");
    check(send(s, "ok", 2, 0) == 2, "send back");
    DWORD code = 99;
    check(WaitForSingleObject(t, 10000) == 0 && GetExitCodeThread(t, &code) && code == 0,
          "the client saw the answer and finished");
    CloseHandle(t);
    closesocket(s);

    SOCKET c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in to = loopback(tcp_port);
    closesocket(l);
    check(connect(c, (struct sockaddr *)&to, sizeof to) == SOCKET_ERROR && WSAGetLastError() == WSAECONNREFUSED,
          "connect to a closed port: WSAECONNREFUSED");
    closesocket(c);
    check(closesocket(c) == SOCKET_ERROR && WSAGetLastError() == WSAENOTSOCK, "closesocket twice: WSAENOTSOCK");
}

/* ---- overlapped sockets: a completion port, AcceptEx and ConnectEx (as libuv uses them) ---- */

typedef struct {
    ULONG_PTR Internal, InternalHigh;
    DWORD Offset, OffsetHigh;
    HANDLE hEvent;
} WSAOVERLAPPED;
typedef struct {
    ULONG len;
    char *buf;
} WSABUF;
typedef BOOL(WINAPI *ACCEPTEX)(SOCKET, SOCKET, void *, DWORD, DWORD, DWORD, DWORD *, WSAOVERLAPPED *);
typedef BOOL(WINAPI *CONNECTEX)(SOCKET, const struct sockaddr *, int, void *, DWORD, DWORD *, WSAOVERLAPPED *);
typedef void(WINAPI *GETACCEPTEXSOCKADDRS)(void *, DWORD, DWORD, DWORD, struct sockaddr **, int *, struct sockaddr **,
                                           int *);
IMP int WINAPI WSARecv(SOCKET, WSABUF *, DWORD, DWORD *, DWORD *, WSAOVERLAPPED *, void *);
IMP int WINAPI WSASend(SOCKET, WSABUF *, DWORD, DWORD *, DWORD, WSAOVERLAPPED *, void *);
IMP int WINAPI WSAIoctl(SOCKET, DWORD, void *, DWORD, void *, DWORD, DWORD *, WSAOVERLAPPED *, void *);
IMP BOOL WINAPI WSAGetOverlappedResult(SOCKET, WSAOVERLAPPED *, DWORD *, BOOL, DWORD *);
#define WSA_IO_PENDING 997
#define SIO_GET_EXTENSION_FUNCTION_POINTER 0xC8000006
#define SIO_BASE_HANDLE 0x48000022

static void *extension(SOCKET s, DWORD a, WORD b, WORD c, const unsigned char *d)
{
    struct {
        DWORD a;
        WORD b, c;
        unsigned char d[8];
    } g = {a, b, c, {0}};
    memcpy(g.d, d, 8);
    void *fn = NULL;
    DWORD got = 0;
    if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &g, sizeof g, &fn, sizeof fn, &got, NULL, NULL)) return NULL;
    return fn;
}

static volatile DWORD routine_err = 99, routine_n;
static void WINAPI recv_routine(DWORD err, DWORD n, WSAOVERLAPPED *ov, DWORD flags)
{
    (void)ov, (void)flags;
    routine_err = err;
    routine_n = n;
}

static void overlapped(void)
{
    static const unsigned char ms[8] = {0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92};
    static const unsigned char cx[8] = {0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e};
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ACCEPTEX acceptex = (ACCEPTEX)extension(l, 0xb5367df1, 0xcbac, 0x11cf, ms);
    GETACCEPTEXSOCKADDRS addrs = (GETACCEPTEXSOCKADDRS)extension(l, 0xb5367df2, 0xcbac, 0x11cf, ms);
    CONNECTEX connectex = (CONNECTEX)extension(l, 0x25a207b9, 0xddf3, 0x4660, cx);
    SOCKET base = 0;
    DWORD got = 0;
    check(acceptex && addrs && connectex &&
              !WSAIoctl(l, SIO_BASE_HANDLE, NULL, 0, &base, sizeof base, &got, NULL, NULL) && base == l,
          "WSAIoctl: AcceptEx, GetAcceptExSockaddrs, ConnectEx and the base handle");
    if (!acceptex || !connectex || !addrs) return;
    struct sockaddr_in any = loopback(0);
    bind(l, (struct sockaddr *)&any, sizeof any);
    listen(l, 4);
    unsigned short port = port_of(l);
    HANDLE port_h = CreateIoCompletionPort((HANDLE)l, NULL, 1, 0);
    SOCKET a = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    char abuf[2 * (sizeof(struct sockaddr_in) + 16)];
    WSAOVERLAPPED aov = {0};
    BOOL r = acceptex(l, a, abuf, 0, sizeof abuf / 2, sizeof abuf / 2, &got, &aov);
    check(!r && WSAGetLastError() == WSA_IO_PENDING, "AcceptEx with no one connecting yet: pending");

    SOCKET c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in me = loopback(0);
    bind(c, (struct sockaddr *)&me, sizeof me);
    CreateIoCompletionPort((HANDLE)c, port_h, 2, 0);
    struct sockaddr_in to = loopback(port);
    WSAOVERLAPPED cov = {0};
    r = connectex(c, (struct sockaddr *)&to, sizeof to, "hi", 2, &got, &cov);
    int connect_ok = r || WSAGetLastError() == WSA_IO_PENDING;
    int seen_accept = 0, seen_connect = 0;
    for (int i = 0; i < 2; i++) {
        DWORD n = 0;
        ULONG_PTR key = 0;
        void *ov = NULL;
        if (!GetQueuedCompletionStatus(port_h, &n, &key, &ov, 5000)) break;
        if (key == 1 && ov == &aov) seen_accept = 1;
        if (key == 2 && ov == &cov && n == 2) seen_connect = 1;
    }
    check(connect_ok && seen_accept && seen_connect, "ConnectEx with data and AcceptEx both end on the completion port");
    struct sockaddr *la = NULL, *ra = NULL;
    int lal = 0, ral = 0;
    addrs(abuf, 0, sizeof abuf / 2, sizeof abuf / 2, &la, &lal, &ra, &ral);
    check(la && ra && lal == sizeof(struct sockaddr_in) && ral == sizeof(struct sockaddr_in) &&
              ((struct sockaddr_in *)la)->sin_port == htons(port) &&
              ((struct sockaddr_in *)ra)->sin_port == htons(port_of(c)),
          "GetAcceptExSockaddrs: both ends' addresses");

    /* the accepted socket reads what ConnectEx sent; then a receive that waits */
    char buf[16] = {0};
    WSABUF wb = {sizeof buf, buf};
    DWORD flags = 0, n = 0;
    check(!WSARecv(a, &wb, 1, &n, &flags, NULL, NULL) && n == 2 && buf[0] == 'h' && buf[1] == 'i',
          "WSARecv without an OVERLAPPED on the socket AcceptEx filled");
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    WSAOVERLAPPED rov = {0};
    rov.hEvent = ev;
    flags = 0;
    int rr = WSARecv(a, &wb, 1, &n, &flags, &rov, NULL);
    int pending = rr == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING &&
                  WaitForSingleObject(ev, 50) == WAIT_TIMEOUT;
    WSABUF sb = {5, "hello"};
    check(!WSASend(c, &sb, 1, &n, 0, NULL, NULL) && n == 5, "WSASend");
    check(pending && WaitForSingleObject(ev, 5000) == 0 && WSAGetOverlappedResult(a, &rov, &n, FALSE, &flags) &&
              n == 5 && !memcmp(buf, "hello", 5),
          "an overlapped WSARecv waits, then its event and WSAGetOverlappedResult");

    /* a zero-byte receive ends when there is something to read; a completion routine runs in SleepEx */
    WSABUF zb = {0, NULL};
    ResetEvent(ev);
    memset(&rov, 0, sizeof rov);
    rov.hEvent = ev;
    rr = WSARecv(a, &zb, 1, &n, &flags, &rov, NULL);
    int zpending = rr == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING;
    sb.buf = "again";
    WSASend(c, &sb, 1, &n, 0, NULL, NULL);
    check(zpending && WaitForSingleObject(ev, 5000) == 0 && rov.InternalHigh == 0, "a zero-byte WSARecv ends when data come");
    memset(&rov, 0, sizeof rov);
    flags = 0;
    rr = WSARecv(a, &wb, 1, &n, &flags, &rov, recv_routine);
    int slept = 0;
    for (int i = 0; i < 50 && routine_err == 99; i++) slept |= SleepEx(100, TRUE) == 0xC0;
    check((rr == 0 || WSAGetLastError() == WSA_IO_PENDING) && slept && routine_err == 0 && routine_n == 5,
          "a WSARecv completion routine runs in an alertable wait");

    /* closing the socket ends a receive still waiting, as aborted */
    ResetEvent(ev);
    memset(&rov, 0, sizeof rov);
    rov.hEvent = ev;
    rr = WSARecv(a, &wb, 1, &n, &flags, &rov, NULL);
    closesocket(a);
    check(rr == SOCKET_ERROR && WaitForSingleObject(ev, 5000) == 0 && rov.Internal == 0xC0000120,
          "closesocket ends a pending WSARecv as cancelled");
    CloseHandle(ev);
    closesocket(c);
    closesocket(l);
    CloseHandle(port_h);
}

/* ---- WinHTTP against a server of its own on the loopback ---- */

typedef void *HINTERNET;
IMP HINTERNET WINAPI WinHttpOpen(const WCHAR *, DWORD, const WCHAR *, const WCHAR *, DWORD);
IMP HINTERNET WINAPI WinHttpConnect(HINTERNET, const WCHAR *, WORD, DWORD);
IMP HINTERNET WINAPI WinHttpOpenRequest(HINTERNET, const WCHAR *, const WCHAR *, const WCHAR *, const WCHAR *,
                                        const WCHAR **, DWORD);
IMP BOOL WINAPI WinHttpAddRequestHeaders(HINTERNET, const WCHAR *, DWORD, DWORD);
IMP BOOL WINAPI WinHttpSendRequest(HINTERNET, const WCHAR *, DWORD, void *, DWORD, DWORD, ULONG_PTR);
IMP BOOL WINAPI WinHttpWriteData(HINTERNET, const void *, DWORD, DWORD *);
IMP BOOL WINAPI WinHttpReceiveResponse(HINTERNET, void *);
IMP BOOL WINAPI WinHttpQueryHeaders(HINTERNET, DWORD, const WCHAR *, void *, DWORD *, DWORD *);
IMP BOOL WINAPI WinHttpQueryDataAvailable(HINTERNET, DWORD *);
IMP BOOL WINAPI WinHttpReadData(HINTERNET, void *, DWORD, DWORD *);
IMP BOOL WINAPI WinHttpCloseHandle(HINTERNET);
IMP void *WINAPI WinHttpSetStatusCallback(HINTERNET, void *, DWORD, ULONG_PTR);
typedef struct {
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
} URL_COMPONENTS;
IMP BOOL WINAPI WinHttpCrackUrl(const WCHAR *, DWORD, DWORD, URL_COMPONENTS *);

static int pfx(const char *s, const char *p) { return !memcmp(s, p, strlen(p)); }

static int wsame(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static unsigned short http_port;
static volatile LONG http_served;

/* one request per connection, answered by its path */
static DWORD WINAPI http_server(void *arg)
{
    SOCKET l = (SOCKET)arg;
    for (;;) {
        SOCKET c = accept(l, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        char req[4096];
        int n = 0;
        while (n < (int)sizeof req - 1) {
            int k = recv(c, req + n, (int)sizeof req - 1 - n, 0);
            if (k <= 0) break;
            n += k;
            req[n] = 0;
            char *end = strstr(req, "\r\n\r\n");
            if (end) {
                char *cl = strstr(req, "Content-Length: ");
                int want = cl ? atoi(cl + 16) : 0;
                if (n - (int)(end + 4 - req) >= want) break;
            }
        }
        req[n] = 0;
        char out[512];
        const char *body = strstr(req, "\r\n\r\n");
        body = body ? body + 4 : req + n;
        if (pfx(req, "GET /hello ")) {
            int agent = strstr(req, "User-Agent: netcheck") != NULL, extra = strstr(req, "X-Asked: yes") != NULL;
            snprintf(out, sizeof out, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Ditto: %d%d\r\nContent-Length: 11\r\n\r\nhello world",
                    agent, extra);
        } else if (pfx(req, "GET /chunked ")) {
            snprintf(out, sizeof out, "%s", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n7\r\n, again\r\n0\r\n\r\n");
        } else if (pfx(req, "GET /old ")) {
            snprintf(out, sizeof out, "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%u/hello\r\nContent-Length: 0\r\n\r\n", http_port);
        } else if (pfx(req, "POST /post ")) {
            int len = (int)strlen(body);
            snprintf(out, sizeof out, "HTTP/1.1 201 Created\r\nContent-Length: %d\r\n\r\n", len + 4);
            snprintf(out + strlen(out), sizeof out - strlen(out), "got %s", body);
        } else if (pfx(req, "GET /close ")) {
            snprintf(out, sizeof out, "%s", "HTTP/1.0 200 OK\r\n\r\nuntil the end");
        } else {
            snprintf(out, sizeof out, "%s", "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
        }
        send(c, out, (int)strlen(out), 0);
        shutdown(c, SD_SEND);
        closesocket(c);
        http_served++;
    }
    return 0;
}

/* the whole body */
static int read_all(HINTERNET r, char *buf, int cap)
{
    int n = 0;
    DWORD avail = 0, got = 0;
    while (WinHttpQueryDataAvailable(r, &avail) && avail) {
        if (n + (int)avail > cap - 1) avail = (DWORD)(cap - 1 - n);
        if (!avail || !WinHttpReadData(r, buf + n, avail, &got) || !got) break;
        n += (int)got;
    }
    buf[n] = 0;
    return n;
}

static volatile LONG cb_send, cb_headers, cb_read, cb_bytes;
static char cb_buf[64];
static void WINAPI http_callback(HINTERNET h, ULONG_PTR ctx, DWORD status, void *info, DWORD len)
{
    if (ctx != 77) return;
    if (status == 0x00400000) cb_send++;                        /* SENDREQUEST_COMPLETE */
    if (status == 0x00020000) cb_headers++;                     /* HEADERS_AVAILABLE */
    if (status == 0x00080000) {                                 /* READ_COMPLETE */
        cb_read++;
        cb_bytes = (LONG)len;
    }
}

static void winhttp(void)
{
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in any = loopback(0);
    bind(l, (struct sockaddr *)&any, sizeof any);
    listen(l, 8);
    http_port = port_of(l);
    HANDLE t = CreateThread(NULL, 0, http_server, (void *)l, 0, NULL);
    HINTERNET s = WinHttpOpen(L"netcheck/1.0", 1 /* NO_PROXY */, NULL, NULL, 0);
    HINTERNET c = WinHttpConnect(s, L"127.0.0.1", http_port, 0);
    HINTERNET r = WinHttpOpenRequest(c, L"GET", L"/hello", NULL, NULL, NULL, 0);
    WinHttpAddRequestHeaders(r, L"X-Asked: yes\r\n", (DWORD)-1, 0x20000000);
    BOOL ok = WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL);
    DWORD code = 0, len = sizeof code;
    WinHttpQueryHeaders(r, 19 | 0x20000000, NULL, &code, &len, NULL);
    WCHAR type[64], x[8];
    DWORD tl = sizeof type, xl = sizeof x;
    BOOL got_type = WinHttpQueryHeaders(r, 1, NULL, type, &tl, NULL);
    BOOL got_x = WinHttpQueryHeaders(r, 65535, L"X-Ditto", x, &xl, NULL);
    char body[128];
    read_all(r, body, sizeof body);
    check(ok && code == 200 && got_type && wsame(type, L"text/plain") && got_x && wsame(x, L"11") &&
              !strcmp(body, "hello world"),
          "WinHTTP: GET, the status, headers (one by name), the body; User-Agent and an added header sent");
    DWORD need = 0;
    check(!WinHttpQueryHeaders(r, 65535, L"X-None", NULL, &need, NULL) && GetLastError() == 12150 &&
              !WinHttpQueryHeaders(r, 22, NULL, NULL, &need, NULL) && GetLastError() == 122 && need > 40,
          "WinHTTP: a missing header, and the size the raw headers need");
    WinHttpCloseHandle(r);

    r = WinHttpOpenRequest(c, NULL, L"/chunked", NULL, NULL, NULL, 0);
    ok = WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL);
    read_all(r, body, sizeof body);
    check(ok && !strcmp(body, "hello, again"), "WinHTTP: a chunked body");
    WinHttpCloseHandle(r);

    r = WinHttpOpenRequest(c, L"GET", L"/old", NULL, NULL, NULL, 0);
    ok = WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL);
    code = 0;
    len = sizeof code;
    WinHttpQueryHeaders(r, 19 | 0x20000000, NULL, &code, &len, NULL);
    read_all(r, body, sizeof body);
    check(ok && code == 200 && !strcmp(body, "hello world"), "WinHTTP: a redirect is followed");
    WinHttpCloseHandle(r);

    r = WinHttpOpenRequest(c, L"POST", L"/post", NULL, NULL, NULL, 0);
    DWORD put = 0;
    ok = WinHttpSendRequest(r, L"Content-Type: text/plain\r\n", (DWORD)-1, "abc", 3, 7, 0) &&
         WinHttpWriteData(r, "defg", 4, &put) && WinHttpReceiveResponse(r, NULL);
    code = 0;
    len = sizeof code;
    WinHttpQueryHeaders(r, 19 | 0x20000000, NULL, &code, &len, NULL);
    read_all(r, body, sizeof body);
    check(ok && put == 4 && code == 201 && !strcmp(body, "got abcdefg"), "WinHTTP: POST, part sent with the request, part with WinHttpWriteData");
    WinHttpCloseHandle(r);

    r = WinHttpOpenRequest(c, L"GET", L"/close", NULL, NULL, NULL, 0);
    ok = WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL);
    read_all(r, body, sizeof body);
    check(ok && !strcmp(body, "until the end"), "WinHTTP: a body that ends when the server closes");
    WinHttpCloseHandle(r);
    WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);

    /* asynchronous: each step ends in the status callback */
    s = WinHttpOpen(L"netcheck/1.0", 1, NULL, NULL, 0x10000000 /* WINHTTP_FLAG_ASYNC */);
    WinHttpSetStatusCallback(s, (void *)http_callback, 0xffffffff, 0);
    c = WinHttpConnect(s, L"127.0.0.1", http_port, 0);
    r = WinHttpOpenRequest(c, L"GET", L"/hello", NULL, NULL, NULL, 0);
    ok = WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 77);
    for (int i = 0; i < 500 && !cb_send; i++) Sleep(10);
    ok = ok && cb_send && WinHttpReceiveResponse(r, NULL);
    for (int i = 0; i < 500 && !cb_headers; i++) Sleep(10);
    ok = ok && cb_headers && WinHttpReadData(r, cb_buf, sizeof cb_buf, NULL);
    for (int i = 0; i < 500 && !cb_read; i++) Sleep(10);
    check(ok && cb_read && cb_bytes == 11 && !memcmp(cb_buf, "hello world", 11),
          "WinHTTP asynchronous: SENDREQUEST_COMPLETE, HEADERS_AVAILABLE, READ_COMPLETE");
    WinHttpCloseHandle(r);
    WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);

    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.size = sizeof uc;
    uc.host_len = uc.path_len = uc.extra_len = uc.scheme_len = (DWORD)-1;
    const WCHAR *url = L"https://example.org:8443/a/b.txt?x=1";
    check(WinHttpCrackUrl(url, 0, 0, &uc) && uc.nscheme == 2 && uc.port == 8443 && uc.host == url + 8 &&
              uc.host_len == 11 && uc.path_len == 8 && uc.extra_len == 4,
          "WinHttpCrackUrl");
    closesocket(l);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
}

static volatile long ticks;
static void WINAPI tick(UINT id, UINT msg, ULONG_PTR user, ULONG_PTR a, ULONG_PTR b)
{
    (void)id, (void)msg, (void)a, (void)b;
    if (user == 77) _InterlockedIncrement(&ticks);
}

static volatile long wom_open, wom_done, wom_close;
static void WINAPI wave_cb(HWAVEOUT h, UINT msg, ULONG_PTR inst, ULONG_PTR p1, ULONG_PTR p2)
{
    (void)h, (void)p1, (void)p2;
    if (inst != 5) return;
    if (msg == WOM_OPEN) wom_open++;
    if (msg == WOM_DONE) _InterlockedIncrement(&wom_done);
    if (msg == WOM_CLOSE) wom_close++;
}

static void multimedia(void)
{
    check(timeBeginPeriod(1) == 0, "timeBeginPeriod(1)");
    DWORD t0 = timeGetTime();
    Sleep(100);
    DWORD dt = timeGetTime() - t0;
    check(dt >= 90 && dt < 1000, "timeGetTime counts milliseconds");
    UINT id = timeSetEvent(10, 1, tick, 77, TIME_PERIODIC);
    Sleep(300);
    check(id != 0 && timeKillEvent(id) == 0, "timeSetEvent, timeKillEvent");
    long n = ticks;
    Sleep(50);
    check(n >= 10 && n <= 40 && ticks == n, "a 10 ms periodic timer fired about 30 times, then stopped");
    timeEndPeriod(1);

    check(waveOutGetNumDevs() >= 1, "waveOutGetNumDevs");
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, 22050, 22050 * 4, 4, 16, 0};
    WAVEFORMATEX bad = f;
    bad.wBitsPerSample = 12;
    check(waveOutOpen(NULL, WAVE_MAPPER, &bad, 0, 0, WAVE_FORMAT_QUERY) == WAVERR_BADFORMAT,
          "a 12-bit format: WAVERR_BADFORMAT");
    HWAVEOUT w = NULL;
    check(waveOutOpen(&w, WAVE_MAPPER, &f, (ULONG_PTR)wave_cb, 5, CALLBACK_FUNCTION) == 0 && w && wom_open == 1,
          "waveOutOpen 22050 Hz 16-bit stereo, WOM_OPEN");
    static char pcm[2][22050 * 4 / 10];  /* 100 ms each */
    WAVEHDR h[2];
    memset(h, 0, sizeof h);
    for (int i = 0; i < 2; i++) {
        h[i].lpData = pcm[i];
        h[i].dwBufferLength = sizeof pcm[i];
        waveOutPrepareHeader(w, &h[i], sizeof h[i]);
    }
    check((h[0].dwFlags & WHDR_PREPARED) && waveOutWrite(w, &h[0], sizeof h[0]) == 0 &&
              waveOutWrite(w, &h[1], sizeof h[1]) == 0,
          "waveOutPrepareHeader, waveOutWrite twice");
    check(!(h[1].dwFlags & WHDR_DONE), "the second buffer is not done at once");
    DWORD start = timeGetTime();
    while (!(h[1].dwFlags & WHDR_DONE) && timeGetTime() - start < 3000) Sleep(5);
    DWORD took = timeGetTime() - start;
    check((h[0].dwFlags & WHDR_DONE) && (h[1].dwFlags & WHDR_DONE) && took >= 150 && took < 1500,
          "both buffers played in about 200 ms of real time");
    check(wom_done == 2, "WOM_DONE once per buffer");
    MMTIME mt = {TIME_BYTES};
    check(waveOutGetPosition(w, &mt, sizeof mt) == 0 && mt.wType == TIME_BYTES && mt.u.cb == 2 * sizeof pcm[0],
          "waveOutGetPosition: the bytes played");
    h[0].dwFlags &= ~WHDR_DONE;
    waveOutWrite(w, &h[0], sizeof h[0]);
    check(waveOutPause(w) == 0, "waveOutPause");
    Sleep(200);
    check(!(h[0].dwFlags & WHDR_DONE), "nothing plays while paused");
    check(waveOutReset(w) == 0 && (h[0].dwFlags & WHDR_DONE), "waveOutReset returns the buffer");
    for (int i = 0; i < 2; i++) waveOutUnprepareHeader(w, &h[i], sizeof h[i]);
    check(waveOutClose(w) == 0 && wom_close == 1, "waveOutClose, WOM_CLOSE");
    check(joyGetNumDevs() == 0, "no joysticks");
}

static void kernel_extras(void)
{
    MEMORYSTATUSEX m;
    memset(&m, 0, sizeof m);
    m.dwLength = sizeof m;
    check(GlobalMemoryStatusEx(&m) && m.ullTotalPhys > (16ull << 20) && m.ullAvailPhys <= m.ullTotalPhys &&
              m.dwMemoryLoad <= 100,
          "GlobalMemoryStatusEx");
    OSVERSIONINFOA v;
    memset(&v, 0, sizeof v);
    v.dwOSVersionInfoSize = sizeof v;
    check(GetVersionExA(&v) && v.dwMajorVersion == 10 && v.dwPlatformId == 2, "GetVersionExA: Windows 10");
    HANDLE e = CreateEventW(NULL, TRUE, FALSE, NULL);
    check(e && PulseEvent(e) && WaitForSingleObject(e, 0) != 0, "PulseEvent leaves the event unset");
    CloseHandle(e);

    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    if (!GetConsoleMode(in, &mode)) {
        printf("netcheck: input is not a console; the console input checks are skipped\n");
        return;
    }
    FlushConsoleInputBuffer(in);
    INPUT_RECORD r[2];
    memset(r, 0, sizeof r);
    for (int i = 0; i < 2; i++) {
        r[i].EventType = 1;
        r[i].Event.Key.bKeyDown = i == 0;
        r[i].Event.Key.wRepeatCount = 1;
        r[i].Event.Key.wVirtualKeyCode = 0x41;
        r[i].Event.Key.UnicodeChar = 0xac00;  /* 가 */
    }
    DWORD put = 0, cnt = 0, got = 0;
    check(WriteConsoleInputW(in, r, 2, &put) && put == 2, "WriteConsoleInputW");
    check(GetNumberOfConsoleInputEvents(in, &cnt) && cnt == 2, "GetNumberOfConsoleInputEvents");
    INPUT_RECORD o[2];
    memset(o, 0, sizeof o);
    check(PeekConsoleInputW(in, o, 2, &got) && got == 2 && GetNumberOfConsoleInputEvents(in, &cnt) && cnt == 2,
          "PeekConsoleInputW leaves them there");
    memset(o, 0, sizeof o);
    check(ReadConsoleInputW(in, o, 2, &got) && got == 2 && o[0].EventType == 1 && o[0].Event.Key.bKeyDown &&
              !o[1].Event.Key.bKeyDown && o[0].Event.Key.wVirtualKeyCode == 0x41 &&
              o[0].Event.Key.UnicodeChar == 0xac00,
          "ReadConsoleInputW gives the same key, down then up");
}

static int run(void)
{
    char wsa[512];
    check(WSAStartup(0x0202, wsa) == 0 && *(WORD *)wsa == 0x0202, "WSAStartup 2.2");
    names();
    udp();
    tcp();
    overlapped();
    winhttp();
    check(WSACleanup() == 0, "WSACleanup");
    multimedia();
    kernel_extras();
    printf("netcheck: %d개 통과, %d개 실패\n", checks - failures, failures);
    return failures;
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    exit(run());
}
