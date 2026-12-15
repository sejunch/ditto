/* uts.h: the system's names (uname, /proc/sys/kernel).  SPDX-License-Identifier: MIT */
#ifndef KERNEL_UTS_H
#define KERNEL_UTS_H

#include <kernel/types.h>

#define UTS_LEN 64
#define UTS_SYSNAME "Ditto"
/* Programs compare the release with Linux versions to pick features; it
 * names the Linux ABI level the system calls follow. */
#define UTS_RELEASE "6.6.0-ditto"
#define UTS_VERSION "#1 Ditto 0.1 (designed by Sejun Cheon)"
#define UTS_MACHINE "x86_64"

void uts_get_hostname(char out[UTS_LEN + 1]);
void uts_get_domainname(char out[UTS_LEN + 1]);
/* Set the host (domain=false) or domain name from a kernel buffer; root only. */
int uts_set_name(bool domain, const char *name, size_t len);

#endif
