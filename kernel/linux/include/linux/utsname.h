/* linux/utsname.h: the kernel's names, as `uname` shows them for the
 * Linux release the linuxkpi stands for (generated/utsrelease.h).
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_UTSNAME_H
#define _LKPI_LINUX_UTSNAME_H
#include <generated/utsrelease.h>
#define __NEW_UTS_LEN 64
struct new_utsname {
    char sysname[__NEW_UTS_LEN + 1];
    char nodename[__NEW_UTS_LEN + 1];
    char release[__NEW_UTS_LEN + 1];
    char version[__NEW_UTS_LEN + 1];
    char machine[__NEW_UTS_LEN + 1];
    char domainname[__NEW_UTS_LEN + 1];
};
static inline struct new_utsname *init_utsname(void)
{
    static struct new_utsname u = { "Linux", "ditto", UTS_RELEASE, "#1 Ditto", "x86_64", "(none)" };
    return &u;
}
static inline struct new_utsname *utsname(void) { return init_utsname(); }
#endif
