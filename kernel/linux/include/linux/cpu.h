/* linux/cpu.h: CPU hotplug: CPUs never come or go, so the locks do nothing
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CPU_H
#define _LKPI_LINUX_CPU_H
#include <linux/smp.h>
#include <linux/bitmap.h>
static inline void cpus_read_lock(void) {}
static inline void cpus_read_unlock(void) {}
static inline void get_online_cpus(void) {}
static inline void put_online_cpus(void) {}
#endif
