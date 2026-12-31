/* linux/cpufreq.h: CPU frequency: unknown (0 kHz), no policies
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CPUFREQ_H
#define _LKPI_LINUX_CPUFREQ_H
static inline unsigned int cpufreq_get(unsigned int cpu) { (void)cpu; return 0; }
static inline unsigned int cpufreq_quick_get(unsigned int cpu) { (void)cpu; return 0; }
static inline unsigned int cpufreq_quick_get_max(unsigned int cpu) { (void)cpu; return 0; }
#endif
