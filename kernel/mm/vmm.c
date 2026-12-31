/*
 * vmm.c: the kernel's own address space.
 *
 * Built once at boot, replacing the loader-era tables from boot.S:
 *
 *   - the direct map: every RAM range at DIRECT_MAP_BASE + phys, using
 *     1 GiB or 2 MiB pages where possible, never executable;
 *   - the kernel image at -2 GiB with per-section permissions: text is
 *     read-only and executable, rodata read-only, data/bss writable and
 *     not executable (W^X everywhere);
 *   - the upper-half PML4 entries are all allocated up front, so every
 *     process's address space can share them by copying 256 pointers, and
 *     later kernel mappings show up in all of them automatically.
 *
 * Device memory (framebuffers, APIC, PCI BARs) is mapped on request by
 * ioremap() into the same direct-map window, with the cache mode the
 * device needs.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vmm.h>
#include <kernel/pmm.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/spinlock.h>
#include <arch/cpu.h>
#include <arch/smp.h>
#include <kernel/errno.h>
#include <lib/string.h>

paddr_t kernel_root;
static bool buddy_ready;
static spinlock_t kmap_lock = SPINLOCK_INIT("kernel map");

paddr_t pt_alloc_page(void)
{
    if (!buddy_ready) return early_alloc_page();
    paddr_t pa = alloc_page_phys(GFP_ZERO);
    if (pa) phys_to_page(pa)->flags |= PG_PAGETABLE;
    return pa;
}

static void map_or_die(vaddr_t va, paddr_t pa, uint64_t size, pte_t flags, bool large)
{
    if (pt_map_range(kernel_root, va, pa, size, flags, large, pt_alloc_page) < 0)
        panic("vmm: out of memory mapping %#lx", va);
}

static void map_kernel_section(char *start, char *end, pte_t flags)
{
    vaddr_t s = ALIGN_DOWN((vaddr_t)start, PAGE_SIZE);
    vaddr_t e = ALIGN_UP((vaddr_t)end, PAGE_SIZE);
    map_or_die(s, s - KERNEL_VMA, e - s, flags, false);
}

void vmm_init(void)
{
    pte_t nx = cpu_features.nx ? PTE_NX : 0;
    pte_t g = cpu_features.pge ? PTE_G : 0;

    kernel_root = early_alloc_page();
    pte_t *pml4 = phys_to_virt(kernel_root);
    for (int i = 256; i < 512; i++) pml4[i] = early_alloc_page() | PTE_P | PTE_W;

    /* Direct map of RAM (and ACPI tables, which live in RAM-like ranges). */
    for (int i = 0; i < boot_info.mmap_count; i++) {
        const struct boot_mem_region *r = &boot_info.mmap[i];
        if (r->type != MB_MEM_AVAILABLE && r->type != MB_MEM_ACPI && r->type != MB_MEM_NVS) continue;
        paddr_t base = ALIGN_DOWN(r->base, PAGE_SIZE);
        paddr_t end = ALIGN_UP(r->base + r->len, PAGE_SIZE);
        if (end > DIRECT_MAP_SIZE) end = DIRECT_MAP_SIZE;
        if (base >= end) continue;
        map_or_die(DIRECT_MAP_BASE + base, base, end - base, PTE_P | PTE_W | g | nx, true);
    }

    map_kernel_section(__text_start, __text_end, PTE_P | g);
    map_kernel_section(__rodata_start, __rodata_end, PTE_P | g | nx);
    map_kernel_section(__data_start, __bss_end, PTE_P | PTE_W | g | nx);

    /* Legacy VGA memory (text mode buffer at 0xB8000), uncached. */
    map_or_die(DIRECT_MAP_BASE + 0xA0000, 0xA0000, 0x20000, PTE_P | PTE_W | nx | PTE_CACHE_UC, false);

    write_cr3(kernel_root);
    paging_init_pat();
}

/* Called by pmm_init's caller once the buddy allocator works. */
void vmm_enable_buddy(void)
{
    buddy_ready = true;
}

void *ioremap(paddr_t pa, uint64_t size, pte_t cache)
{
    pte_t nx = cpu_features.nx ? PTE_NX : 0;
    paddr_t base = ALIGN_DOWN(pa, PAGE_SIZE);
    paddr_t end = ALIGN_UP(pa + size, PAGE_SIZE);
    uint64_t f = spin_lock_irqsave(&kmap_lock);
    for (paddr_t p = base; p < end; p += PAGE_SIZE) {
        uint64_t ps;
        pte_t *e = pt_walk(kernel_root, DIRECT_MAP_BASE + p, &ps, NULL);
        if (e && (*e & PTE_P)) continue;    /* already mapped (RAM, or an earlier ioremap) */
        if (pt_map_range(kernel_root, DIRECT_MAP_BASE + p, p, PAGE_SIZE,
                         PTE_P | PTE_W | nx | cache, false, pt_alloc_page) < 0)
            panic("ioremap: out of memory");
        invlpg(DIRECT_MAP_BASE + p);
    }
    spin_unlock_irqrestore(&kmap_lock, f);
    return phys_to_virt(pa);
}

/* ------------------------------------------------------------------ */
/* vmalloc: a simple bump-and-reuse allocator for the VMALLOC window.  */
/* ------------------------------------------------------------------ */

struct vm_area {
    vaddr_t start;
    uint64_t pages;
    bool owns_pages;                /* vmalloc: freed with the area; vmap: the caller's */
    struct vm_area *next;
};

static vaddr_t vmalloc_next = VMALLOC_BASE;
static struct vm_area *vm_areas;

void *kmalloc(size_t size);
void kfree(void *p);

void *vmalloc(uint64_t size)
{
    uint64_t pages = DIV_ROUND_UP(size, PAGE_SIZE);
    struct vm_area *a = kmalloc(sizeof *a);
    if (!a) return NULL;
    pte_t nx = cpu_features.nx ? PTE_NX : 0;

    uint64_t f = spin_lock_irqsave(&kmap_lock);
    vaddr_t va = vmalloc_next;
    vmalloc_next += (pages + 1) * PAGE_SIZE;   /* one unmapped guard page */
    spin_unlock_irqrestore(&kmap_lock, f);

    for (uint64_t i = 0; i < pages; i++) {
        paddr_t pa = alloc_page_phys(GFP_ZERO);
        if (!pa || pt_map_range(kernel_root, va + i * PAGE_SIZE, pa, PAGE_SIZE,
                                PTE_P | PTE_W | nx, false, pt_alloc_page) < 0) {
            a->start = va;
            a->pages = i;
            a->next = NULL;
            /* undo what we mapped */
            for (uint64_t j = 0; j < i; j++) {
                pte_t *e = pt_walk(kernel_root, va + j * PAGE_SIZE, NULL, NULL);
                free_page_phys(PTE_ADDR(*e));
                *e = 0;
                invlpg(va + j * PAGE_SIZE);
            }
            if (pa) free_page_phys(pa);
            kfree(a);
            return NULL;
        }
    }
    a->start = va;
    a->pages = pages;
    a->owns_pages = true;
    f = spin_lock_irqsave(&kmap_lock);
    a->next = vm_areas;
    vm_areas = a;
    spin_unlock_irqrestore(&kmap_lock, f);
    return (void *)va;
}

/* Unlink and return the area starting at p, or NULL. */
static struct vm_area *take_area(void *p)
{
    uint64_t f = spin_lock_irqsave(&kmap_lock);
    struct vm_area **pp = &vm_areas, *a;
    while ((a = *pp) && a->start != (vaddr_t)p) pp = &a->next;
    if (a) *pp = a->next;
    spin_unlock_irqrestore(&kmap_lock, f);
    return a;
}

void vfree(void *p)
{
    if (!p) return;
    struct vm_area *a = take_area(p);
    if (!a || !a->owns_pages) panic("vfree: %p was not vmalloc'd", p);
    for (uint64_t i = 0; i < a->pages; i++) {
        vaddr_t va = a->start + i * PAGE_SIZE;
        pte_t *e = pt_walk(kernel_root, va, NULL, NULL);
        free_page_phys(PTE_ADDR(*e));
        *e = 0;
        invlpg(va);
    }
    /* The address range itself is not reused (1 TiB of window). */
    kfree(a);
}

/* ------------------------------------------------------------------ */
/* Cache attributes of the direct map (set_memory_uc/wc/wb).           */
/* ------------------------------------------------------------------ */

/* In 2 MiB and 1 GiB entries the PAT selector is bit 12, not bit 7. */
#define PTE_PAT_LARGE (1ULL << 12)
#define PTE_CACHE_BITS (PTE_PWT | PTE_PCD | PTE_PAT)

/* Replace the large leaf *e (size ps) by a table of the next size down
 * with the same frames and attributes.  kmap_lock held. */
static int split_large(pte_t *e, uint64_t ps)
{
    paddr_t t = pt_alloc_page();
    if (!t) return -ENOMEM;
    pte_t old = *e;
    paddr_t pa = PTE_ADDR(old) & ~(ps - 1);
    pte_t fl = PTE_FLAGS(old) | (old & PTE_PAT_LARGE);
    pte_t *n = phys_to_virt(t);
    if (ps == PAGE_1G) {
        for (int i = 0; i < 512; i++) n[i] = (pa + (uint64_t)i * PAGE_2M) | fl;
    } else {
        pte_t small = (fl & ~(PTE_PS | PTE_PAT_LARGE)) | ((fl & PTE_PAT_LARGE) ? PTE_PAT : 0);
        for (int i = 0; i < 512; i++) n[i] = (pa + (uint64_t)i * PAGE_4K) | small;
    }
    __atomic_store_n(e, t | PTE_P | PTE_W, __ATOMIC_RELEASE);
    return 0;
}

/* Write back and drop the cache lines of [va, va + len): lines cached
 * while the memory was write-back must not be written over it later. */
static void clflush_range(vaddr_t va, uint64_t len)
{
    __asm__ volatile("mfence" ::: "memory");
    for (vaddr_t p = ALIGN_DOWN(va, 64); p < va + len; p += 64)
        __asm__ volatile("clflush (%0)" :: "r"(p) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

int kmap_set_cache(const vaddr_t *starts, uint64_t nruns, uint64_t run_pages, pte_t cache)
{
    if (cache & ~PTE_CACHE_BITS) return -EINVAL;
    for (uint64_t r = 0; r < nruns; r++) {
        vaddr_t s = starts[r];
        if (!IS_ALIGNED(s, PAGE_SIZE) || s < DIRECT_MAP_BASE ||
            run_pages > (DIRECT_MAP_BASE + DIRECT_MAP_SIZE - s) / PAGE_SIZE)
            return -EINVAL;
    }
    /* First 4 KiB entries for every page (the direct map is mostly 1 GiB
     * and 2 MiB pages), with the same attributes as before... */
    bool split = false;
    uint64_t f = spin_lock_irqsave(&kmap_lock);
    for (uint64_t r = 0; r < nruns; r++) {
        for (uint64_t i = 0; i < run_pages; i++) {
            vaddr_t va = starts[r] + i * PAGE_SIZE;
            uint64_t ps;
            pte_t *e;
            while ((e = pt_walk(kernel_root, va, &ps, NULL)) && (*e & PTE_P) && ps != PAGE_4K) {
                if (split_large(e, ps) < 0) { spin_unlock_irqrestore(&kmap_lock, f); return -ENOMEM; }
                split = true;
            }
            if (!e || !(*e & PTE_P)) { spin_unlock_irqrestore(&kmap_lock, f); return -EINVAL; }
        }
    }
    spin_unlock_irqrestore(&kmap_lock, f);
    /* ...forgotten everywhere in their large form, before any of them
     * changes (no CPU may hold a large and a small entry that differ)... */
    if (split) tlb_shootdown_kernel(0, ~0ULL);
    /* ...then the new mode, flushed, and the old cache lines dropped. */
    f = spin_lock_irqsave(&kmap_lock);
    for (uint64_t r = 0; r < nruns; r++) {
        for (uint64_t i = 0; i < run_pages; i++) {
            pte_t *e = pt_walk(kernel_root, starts[r] + i * PAGE_SIZE, NULL, NULL);
            __atomic_store_n(e, (*e & ~PTE_CACHE_BITS) | cache, __ATOMIC_RELEASE);
        }
    }
    spin_unlock_irqrestore(&kmap_lock, f);
    if (nruns == 1) tlb_shootdown_kernel(starts[0], starts[0] + run_pages * PAGE_SIZE);
    else tlb_shootdown_kernel(0, ~0ULL);
    if (cache != PTE_CACHE_WB)
        for (uint64_t r = 0; r < nruns; r++) clflush_range(starts[r], run_pages * PAGE_SIZE);
    return 0;
}

int kmap_cache_type(vaddr_t va, pte_t *pte_out)
{
    uint64_t ps;
    pte_t *e = pt_walk(kernel_root, ALIGN_DOWN(va, PAGE_SIZE), &ps, NULL);
    if (!e || !(*e & PTE_P)) return -1;
    pte_t v = *e;
    if (pte_out) *pte_out = v;
    unsigned idx = ((v & PTE_PWT) ? 1 : 0) | ((v & PTE_PCD) ? 2 : 0) |
                   (((ps == PAGE_4K ? v & PTE_PAT : v & PTE_PAT_LARGE)) ? 4 : 0);
    return (int)((rdmsr(MSR_PAT) >> (8 * idx)) & 7);
}

/* ------------------------------------------------------------------ */
/* vmap: given frames, virtually contiguous, with the caller's flags.   */
/* ------------------------------------------------------------------ */

void *vmap_phys(const paddr_t *frames, uint64_t n, pte_t flags)
{
    if (!n) return NULL;
    struct vm_area *a = kmalloc(sizeof *a);
    if (!a) return NULL;
    uint64_t f = spin_lock_irqsave(&kmap_lock);
    vaddr_t va = vmalloc_next;
    vmalloc_next += (n + 1) * PAGE_SIZE;        /* one unmapped guard page */
    spin_unlock_irqrestore(&kmap_lock, f);
    for (uint64_t i = 0; i < n; i++) {
        if (pt_map_range(kernel_root, va + i * PAGE_SIZE, frames[i] & PTE_ADDR_MASK, PAGE_SIZE,
                         flags | PTE_P, false, pt_alloc_page) < 0) {
            for (uint64_t j = 0; j < i; j++) *pt_walk(kernel_root, va + j * PAGE_SIZE, NULL, NULL) = 0;
            tlb_shootdown_kernel(va, va + i * PAGE_SIZE);
            kfree(a);
            return NULL;
        }
    }
    a->start = va;
    a->pages = n;
    a->owns_pages = false;
    f = spin_lock_irqsave(&kmap_lock);
    a->next = vm_areas;
    vm_areas = a;
    spin_unlock_irqrestore(&kmap_lock, f);
    return (void *)va;
}

void vunmap(void *p)
{
    if (!p) return;
    struct vm_area *a = take_area(p);
    if (!a || a->owns_pages) panic("vunmap: %p was not vmap'd", p);
    for (uint64_t i = 0; i < a->pages; i++) *pt_walk(kernel_root, a->start + i * PAGE_SIZE, NULL, NULL) = 0;
    /* The pages go back to their owner, perhaps to be mapped another way:
     * no CPU may keep this mapping (and its cache mode) for them. */
    tlb_shootdown_kernel(a->start, a->start + a->pages * PAGE_SIZE);
    kfree(a);
}
