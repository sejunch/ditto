/* linux/io.h: MMIO (asm/io.h) and the PCI helpers that live here.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_IO_H
#define _LKPI_LINUX_IO_H
#include <linux/types.h>
#include <linux/err.h>
#include <asm/io.h>
#include <linux/ioport.h>

struct device;
static inline void __iomem *devm_ioremap(struct device *dev, resource_size_t pa, resource_size_t size)
{
    (void)dev;
    return ioremap(pa, size);
}

/* Write-combining for frame buffers is already the mapping's (PAT). */
static inline int arch_phys_wc_add(unsigned long base, unsigned long size) { (void)base; (void)size; return 0; }
static inline void arch_phys_wc_del(int handle) { (void)handle; }
static inline int arch_phys_wc_index(int handle) { (void)handle; return -1; }
static inline int arch_io_reserve_memtype_wc(resource_size_t base, resource_size_t size) { (void)base; (void)size; return 0; }
static inline void arch_io_free_memtype_wc(resource_size_t base, resource_size_t size) { (void)base; (void)size; }
#endif
