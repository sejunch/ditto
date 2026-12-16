/*
 * winsock.h: Windows Sockets 1.1, as wsock32.dll and ws2_32.dll have it.
 * Written out from Microsoft's documentation.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_WINSOCK_H
#define DITTO_SDK_WINSOCK_H
#include <windows.h>
#define WSAAPI WINAPI
typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef UINT_PTR SOCKET;
#define INVALID_SOCKET ((SOCKET)(~0))
#define SOCKET_ERROR (-1)
#define FD_SETSIZE 64
typedef struct fd_set { u_int fd_count; SOCKET fd_array[FD_SETSIZE]; } fd_set;
struct timeval { long tv_sec, tv_usec; };
struct in_addr {
    union {
        struct { u_char s_b1, s_b2, s_b3, s_b4; } S_un_b;
        struct { u_short s_w1, s_w2; } S_un_w;
        u_long S_addr;
    } S_un;
};
#define s_addr S_un.S_addr
struct sockaddr { u_short sa_family; char sa_data[14]; };
struct sockaddr_in { short sin_family; u_short sin_port; struct in_addr sin_addr; char sin_zero[8]; };
struct hostent { char *h_name; char **h_aliases; short h_addrtype, h_length; char **h_addr_list; };
#define h_addr h_addr_list[0]
#define WSADESCRIPTION_LEN 256
#define WSASYS_STATUS_LEN 128
typedef struct WSAData {
    WORD wVersion, wHighVersion;
    unsigned short iMaxSockets, iMaxUdpDg;
    char *lpVendorInfo;
    char szDescription[WSADESCRIPTION_LEN + 1], szSystemStatus[WSASYS_STATUS_LEN + 1];
} WSADATA, *LPWSADATA;
typedef struct sockaddr SOCKADDR, *PSOCKADDR, *LPSOCKADDR;
typedef struct sockaddr_in SOCKADDR_IN, *PSOCKADDR_IN;
typedef struct hostent HOSTENT, *PHOSTENT, *LPHOSTENT;
typedef struct in_addr IN_ADDR;
#define AF_UNSPEC 0
#define AF_INET 2
#define AF_IPX 6
#define PF_INET AF_INET
#define PF_IPX AF_IPX
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define IPPROTO_IP 0
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define INADDR_ANY ((u_long)0x00000000)
#define INADDR_LOOPBACK 0x7f000001
#define INADDR_BROADCAST ((u_long)0xffffffff)
#define INADDR_NONE 0xffffffff
#define SOL_SOCKET 0xffff
#define SO_DEBUG 0x0001
#define SO_REUSEADDR 0x0004
#define SO_KEEPALIVE 0x0008
#define SO_BROADCAST 0x0020
#define SO_SNDBUF 0x1001
#define SO_RCVBUF 0x1002
#define SO_ERROR 0x1007
#define TCP_NODELAY 0x0001
#define MSG_OOB 0x1
#define MSG_PEEK 0x2
#define IOCPARM_MASK 0x7f
#define IOC_IN 0x80000000
#define IOC_OUT 0x40000000
#define _IOR(x, y, t) (IOC_OUT | (((long)sizeof(t) & IOCPARM_MASK) << 16) | ((x) << 8) | (y))
#define _IOW(x, y, t) (IOC_IN | (((long)sizeof(t) & IOCPARM_MASK) << 16) | ((x) << 8) | (y))
#define FIONREAD _IOR('f', 127, u_long)
#define FIONBIO _IOW('f', 126, u_long)
#define MAXGETHOSTSTRUCT 1024
#define WSABASEERR 10000
#define WSAEINTR (WSABASEERR + 4)
#define WSAEBADF (WSABASEERR + 9)
#define WSAEACCES (WSABASEERR + 13)
#define WSAEFAULT (WSABASEERR + 14)
#define WSAEINVAL (WSABASEERR + 22)
#define WSAEMFILE (WSABASEERR + 24)
#define WSAEWOULDBLOCK (WSABASEERR + 35)
#define WSAEINPROGRESS (WSABASEERR + 36)
#define WSAEALREADY (WSABASEERR + 37)
#define WSAENOTSOCK (WSABASEERR + 38)
#define WSAEMSGSIZE (WSABASEERR + 40)
#define WSAEADDRINUSE (WSABASEERR + 48)
#define WSAEADDRNOTAVAIL (WSABASEERR + 49)
#define WSAENETDOWN (WSABASEERR + 50)
#define WSAENETUNREACH (WSABASEERR + 51)
#define WSAECONNRESET (WSABASEERR + 54)
#define WSAENOBUFS (WSABASEERR + 55)
#define WSAENOTCONN (WSABASEERR + 57)
#define WSAETIMEDOUT (WSABASEERR + 60)
#define WSAECONNREFUSED (WSABASEERR + 61)
#define WSAEHOSTUNREACH (WSABASEERR + 65)
#define WSASYSNOTREADY (WSABASEERR + 91)
#define WSAVERNOTSUPPORTED (WSABASEERR + 92)
#define WSANOTINITIALISED (WSABASEERR + 93)
#define WSAHOST_NOT_FOUND (WSABASEERR + 1001)
#define MAKEWORD_WS(a, b) MAKEWORD(a, b)
SOCKET WSAAPI socket(int, int, int);
int WSAAPI closesocket(SOCKET), bind(SOCKET, const struct sockaddr *, int), connect(SOCKET, const struct sockaddr *, int);
int WSAAPI listen(SOCKET, int), send(SOCKET, const char *, int, int), recv(SOCKET, char *, int, int);
int WSAAPI sendto(SOCKET, const char *, int, int, const struct sockaddr *, int);
int WSAAPI recvfrom(SOCKET, char *, int, int, struct sockaddr *, int *);
SOCKET WSAAPI accept(SOCKET, struct sockaddr *, int *);
int WSAAPI getsockname(SOCKET, struct sockaddr *, int *), getpeername(SOCKET, struct sockaddr *, int *);
int WSAAPI setsockopt(SOCKET, int, int, const char *, int), getsockopt(SOCKET, int, int, char *, int *);
int WSAAPI ioctlsocket(SOCKET, long, u_long *), shutdown(SOCKET, int);
int WSAAPI select(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
u_long WSAAPI htonl(u_long), ntohl(u_long);
u_short WSAAPI htons(u_short), ntohs(u_short);
unsigned long WSAAPI inet_addr(const char *);
char *WSAAPI inet_ntoa(struct in_addr);
struct hostent *WSAAPI gethostbyname(const char *), *WSAAPI gethostbyaddr(const char *, int, int);
int WSAAPI gethostname(char *, int);
int WSAAPI WSAStartup(WORD, LPWSADATA), WSACleanup(void), WSAGetLastError(void);
void WSAAPI WSASetLastError(int);
int WSAAPI WSACancelBlockingCall(void), WSAUnhookBlockingHook(void);
FARPROC WSAAPI WSASetBlockingHook(FARPROC);
BOOL WSAAPI WSAIsBlocking(void);
#endif
