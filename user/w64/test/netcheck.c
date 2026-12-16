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
