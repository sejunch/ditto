/*
 * asm/io.h: memory-mapped and port I/O.  On x86 an uncached load or store
 * is not reordered with other memory accesses, so readl()/writel() are
 * volatile accesses with compiler barriers around them, and the _relaxed
 * forms the same.
 *
 * ioremap() maps device memory in Ditto's direct-map window, where it
 * stays: iounmap() does nothing.  A page mapped once keeps its first
 * cache mode (an ioremap_wc() of a page mapped uncached stays uncached).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_ASM_IO_H
#define _LKPI_ASM_IO_H
#include <linux/types.h>
#include <linux/compiler.h>
#include <asm/page.h>
#include <lkpi/os.h>

#define LKPI_DEFINE_MMIO(sz, type) \
    static inline type read##sz(const volatile void __iomem *a) \
    { barrier(); type v = *(const volatile type __force *)a; barrier(); return v; } \
    static inline void write##sz(type v, volatile void __iomem *a) \
    { barrier(); *(volatile type __force *)a = v; barrier(); }
LKPI_DEFINE_MMIO(b, u8)
LKPI_DEFINE_MMIO(w, u16)
LKPI_DEFINE_MMIO(l, u32)
LKPI_DEFINE_MMIO(q, u64)
#undef LKPI_DEFINE_MMIO
#define readb_relaxed(a) readb(a)
#define readw_relaxed(a) readw(a)
#define readl_relaxed(a) readl(a)
#define readq_relaxed(a) readq(a)
#define writeb_relaxed(v, a) writeb(v, a)
#define writew_relaxed(v, a) writew(v, a)
#define writel_relaxed(v, a) writel(v, a)
#define writeq_relaxed(v, a) writeq(v, a)
#define __raw_readb(a) readb(a)
#define __raw_readw(a) readw(a)
#define __raw_readl(a) readl(a)
#define __raw_readq(a) readq(a)
#define __raw_writeb(v, a) writeb(v, a)
#define __raw_writew(v, a) writew(v, a)
#define __raw_writel(v, a) writel(v, a)
#define __raw_writeq(v, a) writeq(v, a)
#define mmiowb() barrier()

static inline void memcpy_fromio(void *to, const volatile void __iomem *from, size_t n)
{
    const volatile u8 *s = (const volatile u8 __force *)from;
    u8 *d = to;
    while (n--) *d++ = *s++;
}
static inline void memcpy_toio(volatile void __iomem *to, const void *from, size_t n)
{
    volatile u8 *d = (volatile u8 __force *)to;
    const u8 *s = from;
    while (n--) *d++ = *s++;
}
static inline void memset_io(volatile void __iomem *to, int c, size_t n)
{
    volatile u8 *d = (volatile u8 __force *)to;
    while (n--) *d++ = (u8)c;
}

/* ports */
static inline u8 inb(unsigned long port) { u8 v; __asm__ volatile("inb %w1, %0" : "=a"(v) : "Nd"((u16)port)); return v; }
static inline u16 inw(unsigned long port) { u16 v; __asm__ volatile("inw %w1, %0" : "=a"(v) : "Nd"((u16)port)); return v; }
static inline u32 inl(unsigned long port) { u32 v; __asm__ volatile("inl %w1, %0" : "=a"(v) : "Nd"((u16)port)); return v; }
static inline void outb(u8 v, unsigned long port) { __asm__ volatile("outb %0, %w1" : : "a"(v), "Nd"((u16)port)); }
static inline void outw(u16 v, unsigned long port) { __asm__ volatile("outw %0, %w1" : : "a"(v), "Nd"((u16)port)); }
static inline void outl(u32 v, unsigned long port) { __asm__ volatile("outl %0, %w1" : : "a"(v), "Nd"((u16)port)); }

/* ioread/iowrite take either: addresses below 64 Ki are I/O ports (from
 * pci_iomap() of an I/O BAR, or ioport_map()), the rest memory. */
#define LKPI_PIO_LIMIT 0x10000UL
#define LKPI_IODISPATCH(sz, type, in) \
    static inline type ioread##sz(const volatile void __iomem *a) \
    { unsigned long p = (unsigned long)a; return p < LKPI_PIO_LIMIT ? in(p) : read##sz##_lkpi(a); }
static inline u8 read8_lkpi(const volatile void __iomem *a) { return readb(a); }
static inline u16 read16_lkpi(const volatile void __iomem *a) { return readw(a); }
static inline u32 read32_lkpi(const volatile void __iomem *a) { return readl(a); }
LKPI_IODISPATCH(8, u8, inb)
LKPI_IODISPATCH(16, u16, inw)
LKPI_IODISPATCH(32, u32, inl)
#undef LKPI_IODISPATCH
static inline void iowrite8(u8 v, volatile void __iomem *a)
{ unsigned long p = (unsigned long)a; if (p < LKPI_PIO_LIMIT) outb(v, p); else writeb(v, a); }
static inline void iowrite16(u16 v, volatile void __iomem *a)
{ unsigned long p = (unsigned long)a; if (p < LKPI_PIO_LIMIT) outw(v, p); else writew(v, a); }
static inline void iowrite32(u32 v, volatile void __iomem *a)
{ unsigned long p = (unsigned long)a; if (p < LKPI_PIO_LIMIT) outl(v, p); else writel(v, a); }
static inline u64 ioread64(const volatile void __iomem *a) { return readq(a); }
static inline void iowrite64(u64 v, volatile void __iomem *a) { writeq(v, a); }
static inline u32 ioread32be(const volatile void __iomem *a) { return __builtin_bswap32(ioread32(a)); }
static inline void iowrite32be(u32 v, volatile void __iomem *a) { iowrite32(__builtin_bswap32(v), a); }
static inline void __iomem *ioport_map(unsigned long port, unsigned int nr)
{
    (void)nr;
    return port < LKPI_PIO_LIMIT ? (void __iomem *)port : NULL;
}
static inline void ioport_unmap(void __iomem *a) { (void)a; }

/* mappings */
static inline void __iomem *ioremap(phys_addr_t pa, size_t size) { return lkpi_os_ioremap(pa, size, LKPI_OS_UC); }
static inline void __iomem *ioremap_uc(phys_addr_t pa, size_t size) { return lkpi_os_ioremap(pa, size, LKPI_OS_UC); }
#define ioremap_nocache ioremap_uc
static inline void __iomem *ioremap_wc(phys_addr_t pa, size_t size) { return lkpi_os_ioremap(pa, size, LKPI_OS_WC); }
static inline void __iomem *ioremap_cache(phys_addr_t pa, size_t size) { return lkpi_os_ioremap(pa, size, LKPI_OS_WB); }
#define ioremap_wt ioremap_uc
#define ioremap_driver_hardened(pa, size) ioremap(pa, size)
static inline void iounmap(volatile void __iomem *a) { (void)a; }
#endif
