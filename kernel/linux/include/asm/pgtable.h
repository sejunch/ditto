/* asm/pgtable.h: the page protection helpers (the page-table walking side
 * is step 4's).  SPDX-License-Identifier: MIT */
#ifndef _LKPI_ASM_PGTABLE_H
#define _LKPI_ASM_PGTABLE_H
#include <asm/pgtable_types.h>
#include <asm/page.h>

static inline pgprot_t lkpi_pgprot_cache(pgprot_t p, unsigned long bits)
{ return __pgprot((pgprot_val(p) & ~_PAGE_CACHE_MASK) | bits); }
#define pgprot_writecombine(p) lkpi_pgprot_cache(p, _PAGE_PWT)
#define pgprot_noncached(p)    lkpi_pgprot_cache(p, _PAGE_PCD)     /* UC-, as Linux */
#define pgprot_device(p)       pgprot_noncached(p)
#define pgprot_encrypted(p)    (p)
#define pgprot_decrypted(p)    (p)
static inline bool pgprot_equal_lkpi(pgprot_t a, pgprot_t b) { return pgprot_val(a) == pgprot_val(b); }
#endif
