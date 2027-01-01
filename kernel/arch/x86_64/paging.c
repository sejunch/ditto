/*
 * paging.c: page-table walking and mapping.
 *
 * All page tables are reached through the direct map, so these routines
 * work on any address space, not just the current one.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <arch/cpu.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <lib/string.h>

static inline pte_t *table(paddr_t pa) { return phys_to_virt(pa); }

/* Flags for an intermediate (non-leaf) entry: as permissive as possible,
 * so the leaf alone decides.  User bit only for the lower half. */
static pte_t dir_flags(vaddr_t va)
{
    return PTE_P | PTE_W | (va < 0x0000800000000000ULL ? PTE_U : 0);
}

pte_t *pt_walk(paddr_t root, vaddr_t va, uint64_t *page_size, pt_alloc_fn alloc)
{
    pte_t *t = table(root);
    for (int level = 4; level >= 1; level--) {
        pte_t *e = &t[pt_index(va, level)];
        if (level == 1) {
            if (page_size) *page_size = PAGE_4K;
            return e;
        }
        if (*e & PTE_P) {
            if (*e & PTE_PS) {
                if (page_size) *page_size = level == 3 ? PAGE_1G : PAGE_2M;
                return e;
            }
        } else {
            if (!alloc) return NULL;
            paddr_t p = alloc();
            if (!p) return NULL;
            *e = p | dir_flags(va);
        }
        t = table(PTE_ADDR(*e));
    }
    return NULL;
}

int pt_map_range(paddr_t root, vaddr_t va, paddr_t pa, uint64_t size, pte_t flags,
                 bool allow_large, pt_alloc_fn alloc)
{
    vaddr_t end = va + size;
    while (va < end) {
        uint64_t remain = end - va;
        if (allow_large && cpu_features.pdpe1gb && IS_ALIGNED(va, PAGE_1G) &&
            IS_ALIGNED(pa, PAGE_1G) && remain >= PAGE_1G) {
            pte_t *t = table(root);
            pte_t *e = &t[pt_index(va, 4)];
            if (!(*e & PTE_P)) {
                paddr_t p = alloc();
                if (!p) return -ENOMEM;
                *e = p | dir_flags(va);
            }
            pte_t *slot = &table(PTE_ADDR(*e))[pt_index(va, 3)];
            if (!(*slot & PTE_P)) {
                *slot = pa | flags | PTE_PS;
                va += PAGE_1G;
                pa += PAGE_1G;
                continue;
            }
            /* Something is already mapped below: use smaller pages. */
        }
        if (allow_large && IS_ALIGNED(va, PAGE_2M) && IS_ALIGNED(pa, PAGE_2M) && remain >= PAGE_2M) {
            pte_t *t = table(root);
            bool ok = true;
            for (int level = 4; level > 2 && ok; level--) {
                pte_t *e = &t[pt_index(va, level)];
                if ((*e & PTE_P) && (*e & PTE_PS)) { ok = false; break; }
                if (!(*e & PTE_P)) {
                    paddr_t p = alloc();
                    if (!p) return -ENOMEM;
                    *e = p | dir_flags(va);
                }
                t = table(PTE_ADDR(*e));
            }
            pte_t *slot = &t[pt_index(va, 2)];
            if (ok && !(*slot & PTE_P)) {
                *slot = pa | flags | PTE_PS;
                va += PAGE_2M;
                pa += PAGE_2M;
                continue;
            }
        }
        uint64_t ps;
        pte_t *e = pt_walk(root, va, &ps, alloc);
        if (!e || ps != PAGE_4K) return -ENOMEM;
        /* 4 KiB PTEs keep the PAT selector in bit 7, which is PS above. */
        *e = pa | flags;
        va += PAGE_4K;
        pa += PAGE_4K;
    }
    return 0;
}

paddr_t pt_translate(paddr_t root, vaddr_t va)
{
    uint64_t ps;
    pte_t *e = pt_walk(root, va, &ps, NULL);
    if (!e || !(*e & PTE_P)) return (paddr_t)-1;
    return (PTE_ADDR(*e) & ~(ps - 1)) | (va & (ps - 1));
}

/*
 * Page Attribute Table.  The power-on default is WB, WT, UC-, UC for
 * entries 0..3 (repeated for 4..7).  We change entry 1 to write-combining,
 * which framebuffers want, and leave the rest:
 *   PWT=0 PCD=0 -> 0 WB,  PWT=1 PCD=0 -> 1 WC,  PWT=0 PCD=1 -> 2 UC-,
 *   PWT=1 PCD=1 -> 3 UC.
 */
void paging_init_pat(void)
{
    /* All eight entries, not just entry 1: firmware may leave its own
     * layout behind (it need not be the power-on one), and every CPU must
     * read the PTE bits the same way.  WB WC UC- UC, then the power-on
     * WB WT UC- UC for the PAT-bit half. */
    wrmsr(MSR_PAT, 0x0007040600070106ULL);
    tlb_flush_all();
}
