/* linux/cpuset.h: cpusets: none (every task may use every node)
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CPUSET_H
#define _LKPI_LINUX_CPUSET_H
#include <linux/nodemask.h>
static inline bool cpusets_enabled(void) { return false; }
#endif
