/* wsipx.h: IPX addresses for Windows Sockets.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_WSIPX_H
#define DITTO_SDK_WSIPX_H
typedef struct sockaddr_ipx { short sa_family; char sa_netnum[4], sa_nodenum[6]; unsigned short sa_socket; } SOCKADDR_IPX, *PSOCKADDR_IPX;
#define NSPROTO_IPX 1000
#define NSPROTO_SPX 1256
#define NSPROTO_SPXII 1257
#endif
