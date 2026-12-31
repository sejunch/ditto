/*
 * generated/autoconf.h: the kernel configuration Linux code sees.  Only
 * what the linuxkpi does is set (x86-64, SMP, 64-bit); every other
 * CONFIG_ option is off, so IS_ENABLED() takes the plain path.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_GENERATED_AUTOCONF_H
#define _LKPI_GENERATED_AUTOCONF_H
#define CONFIG_X86 1
#define CONFIG_X86_64 1
#define CONFIG_64BIT 1
#define CONFIG_SMP 1
#define CONFIG_NR_CPUS 64
#define CONFIG_HZ 250
#define CONFIG_MMU 1
#define CONFIG_PCI 1
#define CONFIG_PCI_MSI 1
#define CONFIG_PROC_FS 1
#endif
