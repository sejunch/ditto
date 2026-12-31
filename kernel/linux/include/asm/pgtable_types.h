/*
 * asm/pgtable_types.h: x86 page protections.  pgprot_t holds the
 * hardware page-table bits, as in Linux; the cache bits select a PAT
 * entry, which Ditto programs as Linux does for the first four: 0 WB,
 * 1 WC (PWT), 2 UC- (PCD), 3 UC (PCD | PWT).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_ASM_PGTABLE_TYPES_H
#define _LKPI_ASM_PGTABLE_TYPES_H
#include <linux/types.h>

typedef struct { unsigned long pgprot; } pgprot_t;
#define pgprot_val(x) ((x).pgprot)
#define __pgprot(x)   ((pgprot_t){ (x) })

#define _PAGE_PRESENT  (1UL << 0)
#define _PAGE_RW       (1UL << 1)
#define _PAGE_USER     (1UL << 2)
#define _PAGE_PWT      (1UL << 3)
#define _PAGE_PCD      (1UL << 4)
#define _PAGE_ACCESSED (1UL << 5)
#define _PAGE_DIRTY    (1UL << 6)
#define _PAGE_PSE      (1UL << 7)
#define _PAGE_PAT      (1UL << 7)       /* in 4 KiB entries */
#define _PAGE_GLOBAL   (1UL << 8)
#define _PAGE_PAT_LARGE (1UL << 12)
#define _PAGE_NX       (1UL << 63)
#define _PAGE_ENC      0UL              /* no memory encryption */
#define _PAGE_CACHE_MASK (_PAGE_PWT | _PAGE_PCD | _PAGE_PAT)
#define _PAGE_NOCACHE  (_PAGE_PWT | _PAGE_PCD)

/* The cache modes by PAT entry (Linux's order for 0-3; WT and WP, which
 * Linux puts at 7 and 5, are UC here: Ditto's entries past 3 differ). */
enum page_cache_mode {
    _PAGE_CACHE_MODE_WB = 0,
    _PAGE_CACHE_MODE_WC = 1,
    _PAGE_CACHE_MODE_UC_MINUS = 2,
    _PAGE_CACHE_MODE_UC = 3,
    _PAGE_CACHE_MODE_WT = 4,
    _PAGE_CACHE_MODE_WP = 5,
    _PAGE_CACHE_MODE_NUM = 8,
};
static inline unsigned long cachemode2protval(enum page_cache_mode m)
{
    switch (m) {
    case _PAGE_CACHE_MODE_WB:       return 0;
    case _PAGE_CACHE_MODE_WC:       return _PAGE_PWT;
    case _PAGE_CACHE_MODE_UC_MINUS: return _PAGE_PCD;
    default:                        return _PAGE_PCD | _PAGE_PWT;
    }
}
static inline enum page_cache_mode pgprot2cachemode_lkpi(unsigned long v)
{
    if (v & _PAGE_PAT) return _PAGE_CACHE_MODE_UC;
    return (enum page_cache_mode)(((v & _PAGE_PWT) ? 1 : 0) | ((v & _PAGE_PCD) ? 2 : 0));
}
#define pgprot2cachemode(p) pgprot2cachemode_lkpi(pgprot_val(p))

#define __PAGE_KERNEL_EXEC (_PAGE_PRESENT | _PAGE_RW | _PAGE_ACCESSED | _PAGE_DIRTY | _PAGE_GLOBAL)
#define __PAGE_KERNEL      (__PAGE_KERNEL_EXEC | _PAGE_NX)
#define __PAGE_KERNEL_NOCACHE (__PAGE_KERNEL | _PAGE_NOCACHE)
#define PAGE_KERNEL         __pgprot(__PAGE_KERNEL)
#define PAGE_KERNEL_NOENC   __pgprot(__PAGE_KERNEL)
#define PAGE_KERNEL_EXEC    __pgprot(__PAGE_KERNEL_EXEC)
#define PAGE_KERNEL_RO      __pgprot(__PAGE_KERNEL & ~_PAGE_RW)
#define PAGE_KERNEL_NOCACHE __pgprot(__PAGE_KERNEL | _PAGE_NOCACHE)
#define PAGE_KERNEL_IO      __pgprot(__PAGE_KERNEL | _PAGE_NOCACHE)
#define PAGE_KERNEL_IO_NOCACHE PAGE_KERNEL_IO
#define PAGE_NONE      __pgprot(_PAGE_ACCESSED)
#define PAGE_SHARED    __pgprot(_PAGE_PRESENT | _PAGE_RW | _PAGE_USER | _PAGE_ACCESSED | _PAGE_NX)
#define PAGE_READONLY  __pgprot(_PAGE_PRESENT | _PAGE_USER | _PAGE_ACCESSED | _PAGE_NX)
#define PAGE_COPY      PAGE_READONLY
#endif
