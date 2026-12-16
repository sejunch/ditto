/*
 * winsock2.h: Windows Sockets 2 on top of winsock.h, as ws2_32.dll has
 * them: IPv6 addresses, address storage, multicast.  Written out from
 * Microsoft's documentation.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_WINSOCK2_H
#define DITTO_SDK_WINSOCK2_H
#include <winsock.h>
typedef unsigned short ADDRESS_FAMILY;
#define AF_INET6 23
#define PF_INET6 AF_INET6
#define PF_UNSPEC AF_UNSPEC
#define IPPROTO_IPV6 41
#define IPPROTO_ICMP 1
#define SOMAXCONN 0x7fffffff
#define SO_LINGER 0x0080
#define SO_RCVTIMEO 0x1006
#define SO_SNDTIMEO 0x1005
#define SO_EXCLUSIVEADDRUSE ((int)(~SO_REUSEADDR))
#define SD_RECEIVE 0
#define SD_SEND 1
#define SD_BOTH 2
#define IP_TTL 4
#define IP_MULTICAST_IF 9
#define IP_MULTICAST_TTL 10
#define IP_MULTICAST_LOOP 11
#define IP_ADD_MEMBERSHIP 12
#define IP_DROP_MEMBERSHIP 13
#define IPV6_UNICAST_HOPS 4
#define IPV6_MULTICAST_IF 9
#define IPV6_MULTICAST_HOPS 10
#define IPV6_MULTICAST_LOOP 11
#define IPV6_ADD_MEMBERSHIP 12
#define IPV6_JOIN_GROUP IPV6_ADD_MEMBERSHIP
#define IPV6_DROP_MEMBERSHIP 13
#define IPV6_LEAVE_GROUP IPV6_DROP_MEMBERSHIP
#define IPV6_V6ONLY 27
#define WSAEAFNOSUPPORT (WSABASEERR + 47)
#define WSAEPROTONOSUPPORT (WSABASEERR + 43)
#define WSAEOPNOTSUPP (WSABASEERR + 45)
#define WSAENETRESET (WSABASEERR + 52)
#define WSAECONNABORTED (WSABASEERR + 53)
#define WSAEISCONN (WSABASEERR + 56)
#define WSAESHUTDOWN (WSABASEERR + 58)
#define WSAEDESTADDRREQ (WSABASEERR + 39)
#define WSAEPROTOTYPE (WSABASEERR + 41)
#define WSAENOPROTOOPT (WSABASEERR + 42)
#define WSAESOCKTNOSUPPORT (WSABASEERR + 44)
#define WSAEPFNOSUPPORT (WSABASEERR + 46)
#define WSAEHOSTDOWN (WSABASEERR + 64)
#define WSAEPROCLIM (WSABASEERR + 67)
#define WSAELOOP (WSABASEERR + 62)
#define WSAENAMETOOLONG (WSABASEERR + 63)
#define WSAETOOMANYREFS (WSABASEERR + 59)
#define WSAENOTEMPTY (WSABASEERR + 66)
#define WSAEUSERS (WSABASEERR + 68)
#define WSAEDQUOT (WSABASEERR + 69)
#define WSAESTALE (WSABASEERR + 70)
#define WSAEREMOTE (WSABASEERR + 71)
#define WSAEDISCON (WSABASEERR + 101)
#define WSATRY_AGAIN (WSABASEERR + 1002)
#define WSANO_RECOVERY (WSABASEERR + 1003)
#define WSANO_DATA (WSABASEERR + 1004)
#define WSAHOST_NOT_FOUND_ WSAHOST_NOT_FOUND
struct in6_addr { union { u_char Byte[16]; u_short Word[8]; } u; };
#define in_addr6 in6_addr
#define s6_addr u.Byte
#define s6_words u.Word
typedef struct in6_addr IN6_ADDR;
struct sockaddr_in6 {
    ADDRESS_FAMILY sin6_family;
    u_short sin6_port;
    u_long sin6_flowinfo;
    struct in6_addr sin6_addr;
    u_long sin6_scope_id;
};
typedef struct sockaddr_in6 SOCKADDR_IN6;
#define _SS_MAXSIZE 128
#define _SS_ALIGNSIZE 8
struct sockaddr_storage {
    ADDRESS_FAMILY ss_family;
    char __ss_pad1[_SS_ALIGNSIZE - sizeof(short)];
    long long __ss_align;
    char __ss_pad2[_SS_MAXSIZE - sizeof(short) - (_SS_ALIGNSIZE - sizeof(short)) - _SS_ALIGNSIZE];
};
typedef struct sockaddr_storage SOCKADDR_STORAGE;
struct ip_mreq { struct in_addr imr_multiaddr, imr_interface; };
struct ipv6_mreq { struct in6_addr ipv6mr_multiaddr; unsigned int ipv6mr_interface; };
typedef struct ipv6_mreq IPV6_MREQ;
static const struct in6_addr in6addr_any = { { { 0 } } };
static const struct in6_addr in6addr_loopback = { { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 } } };
#define IN6ADDR_ANY_INIT { { { 0 } } }
#define IN6ADDR_LOOPBACK_INIT { { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 } } }
#define FD_CLR(fd, set) do { u_int i_; for (i_ = 0; i_ < (set)->fd_count; i_++) if ((set)->fd_array[i_] == (fd)) { (set)->fd_array[i_] = (set)->fd_array[--(set)->fd_count]; break; } } while (0)
#define FD_SET(fd, set) do { u_int i_; for (i_ = 0; i_ < (set)->fd_count && (set)->fd_array[i_] != (fd); i_++) ; if (i_ == (set)->fd_count && i_ < FD_SETSIZE) (set)->fd_array[(set)->fd_count++] = (fd); } while (0)
#define FD_ZERO(set) ((set)->fd_count = 0)
int WSAAPI __WSAFDIsSet(SOCKET, fd_set *);
#define FD_ISSET(fd, set) __WSAFDIsSet((SOCKET)(fd), (fd_set *)(set))
#endif
