/* uts.h: the system's names (uname, /proc/sys/kernel).  SPDX-License-Identifier: MIT */
#ifndef KERNEL_UTS_H
#define KERNEL_UTS_H

#include <kernel/types.h>

#define UTS_LEN 64
/* The kernel's name as uname(2), /proc/sys/kernel/ostype and the first
 * word of /proc/version give it: "Linux".  Every program on Ditto runs
 * the Linux system call ABI, and install scripts (Claude Code's,
 * rustup's, Node's and most others) refuse to go on unless `uname -s`
 * says Linux.  Ditto names itself where nothing parses it: the version
 * string below (uname -v, uname -a), /proc/ditto/version, /etc/os-release
 * (NAME=Ditto), the host name and the boot banner. */
#define UTS_SYSNAME "Linux"
/* Programs compare the release with Linux versions to pick features; it
 * names the Linux ABI level the system calls follow. */
#define UTS_RELEASE "6.6.0-ditto"
#define UTS_VERSION "#1 Ditto 0.1"
#define UTS_MACHINE "x86_64"

void uts_get_hostname(char out[UTS_LEN + 1]);
void uts_get_domainname(char out[UTS_LEN + 1]);
/* Set the host (domain=false) or domain name from a kernel buffer; root only. */
int uts_set_name(bool domain, const char *name, size_t len);

#endif
