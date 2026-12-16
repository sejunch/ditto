/*
 * ws2tcpip.h: name lookup and address text for Winsock 2 (getaddrinfo, inet_pton).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_WS2TCPIP_H
#define DITTO_SDK_WS2TCPIP_H
#include <winsock2.h>
typedef int socklen_t;
struct addrinfo {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t ai_addrlen;
    char *ai_canonname;
    struct sockaddr *ai_addr;
    struct addrinfo *ai_next;
};
typedef struct addrinfo ADDRINFOA, *PADDRINFOA;
#define AI_PASSIVE 0x01
#define AI_CANONNAME 0x02
#define AI_NUMERICHOST 0x04
#define AI_NUMERICSERV 0x08
#define AI_ADDRCONFIG 0x0400
#define AI_V4MAPPED 0x0800
#define NI_NOFQDN 0x01
#define NI_NUMERICHOST 0x02
#define NI_NAMEREQD 0x04
#define NI_NUMERICSERV 0x08
#define NI_DGRAM 0x10
#define NI_MAXHOST 1025
#define NI_MAXSERV 32
#define EAI_AGAIN WSATRY_AGAIN
#define EAI_BADFLAGS WSAEINVAL
#define EAI_FAIL WSANO_RECOVERY
#define EAI_FAMILY WSAEAFNOSUPPORT
#define EAI_MEMORY WSA_NOT_ENOUGH_MEMORY
#define EAI_NONAME WSAHOST_NOT_FOUND
#define EAI_SERVICE WSATYPE_NOT_FOUND
#define EAI_SOCKTYPE WSAESOCKTNOSUPPORT
#define WSA_NOT_ENOUGH_MEMORY 8
#define WSATYPE_NOT_FOUND (WSABASEERR + 109)
#define INET_ADDRSTRLEN 22
#define INET6_ADDRSTRLEN 65
int WSAAPI getaddrinfo(const char *, const char *, const struct addrinfo *, struct addrinfo **);
void WSAAPI freeaddrinfo(struct addrinfo *);
int WSAAPI getnameinfo(const struct sockaddr *, socklen_t, char *, DWORD, char *, DWORD, int);
int WSAAPI inet_pton(int, const char *, void *);
const char *WSAAPI inet_ntop(int, const void *, char *, size_t);
#define gai_strerror(e) "name lookup failed"
#define IN6_IS_ADDR_UNSPECIFIED(a) ({ const unsigned char *b_ = (a)->s6_addr; int i_, z_ = 1; for (i_ = 0; i_ < 16; i_++) z_ &= !b_[i_]; z_; })
#define IN6_IS_ADDR_LOOPBACK(a) ({ const unsigned char *b_ = (a)->s6_addr; int i_, z_ = 1; for (i_ = 0; i_ < 15; i_++) z_ &= !b_[i_]; z_ && b_[15] == 1; })
#define IN6_IS_ADDR_MULTICAST(a) ((a)->s6_addr[0] == 0xff)
#define IN6_IS_ADDR_LINKLOCAL(a) ((a)->s6_addr[0] == 0xfe && ((a)->s6_addr[1] & 0xc0) == 0x80)
#define IN6_IS_ADDR_SITELOCAL(a) ((a)->s6_addr[0] == 0xfe && ((a)->s6_addr[1] & 0xc0) == 0xc0)
#define IN6_IS_ADDR_V4MAPPED(a) ({ const unsigned char *b_ = (a)->s6_addr; int i_, z_ = 1; for (i_ = 0; i_ < 10; i_++) z_ &= !b_[i_]; z_ && b_[10] == 0xff && b_[11] == 0xff; })
#endif
