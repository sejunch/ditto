/* linux/capability.h: capable() asks Ditto, whose root (euid 0) holds
 * every capability and nobody else any.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CAPABILITY_H
#define _LKPI_LINUX_CAPABILITY_H
#include <linux/types.h>
#include <lkpi/os.h>
#define CAP_CHOWN            0
#define CAP_DAC_OVERRIDE     1
#define CAP_FOWNER           3
#define CAP_KILL             5
#define CAP_SETUID           7
#define CAP_NET_ADMIN        12
#define CAP_IPC_LOCK         14
#define CAP_SYS_RAWIO        17
#define CAP_SYS_PTRACE       19
#define CAP_SYS_ADMIN        21
#define CAP_SYS_NICE         23
#define CAP_SYS_RESOURCE     24
#define CAP_PERFMON          38
#define CAP_LAST_CAP         40
static inline bool capable(int cap) { return lkpi_os_capable(cap); }
static inline bool ns_capable(void *ns, int cap) { (void)ns; return lkpi_os_capable(cap); }
#endif
