/*
 * vm.c: user address spaces (mmap, munmap, mprotect, brk, fork, faults).
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vm.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>
#include <arch/cpu.h>
#include <arch/smp.h>
#include <arch/layout.h>
#include <arch/paging.h>
#include <lib/format.h>
#include <lib/string.h>

#define PG PAGE_SIZE

/* Software bit: a page whose VMA is PROT_NONE, kept but not present. */
#define PTE_PROTNONE (1ULL << 11)

static inline bool pte_has_page(pte_t e) { return (e & PTE_P) || (e & PTE_PROTNONE); }

/* ---- page table helpers ---- */

static paddr_t alloc_table(void) { return pt_alloc_page(); }

static pte_t prot_to_pte(uint32_t prot, uint32_t vflags)
{
    pte_t f = PTE_P | PTE_U;
    if (prot == PROT_NONE) return 0;
    if (prot & PROT_WRITE) f |= PTE_W;
    if (!(prot & PROT_EXEC) && cpu_features.nx) f |= PTE_NX;
    if (vflags & VM_SHARED) f |= PTE_SHARED;
    return f;
}

static bool mm_is_live(struct mm *mm)
{
    return (read_cr3() & PTE_ADDR_MASK) == mm->root;
}

/* A mapping went away or lost a permission: every CPU on this mm must
 * forget it (smp.c).  The other CPUs can only be in user mode or waiting
 * for the kernel lock, so they cannot be walking these tables. */
static void flush_page(struct mm *mm, uint64_t va)
{
    if (mm_is_live(mm)) invlpg(va);
    tlb_shootdown(mm->root, va, va + PG);
}

/* A mapping appeared or gained a permission: only this CPU, and only to be
 * safe (a missing page is never cached; a stale read-only entry faults
 * once and the fault handler sees there is nothing to do). */
static void flush_page_local(struct mm *mm, uint64_t va)
{
    if (mm_is_live(mm)) invlpg(va);
}

/* Leaf PTE for va, or NULL if the tables are not there. */
static pte_t *pte_of(struct mm *mm, uint64_t va, bool create)
{
    uint64_t ps;
    pte_t *e = pt_walk(mm->root, va, &ps, create ? alloc_table : NULL);
    if (e && ps != PG) return NULL;     /* user space only uses 4 KiB pages */
    return e;
}

/* Free a range of leaf pages: drop page references, clear entries. */
static void put_batch(struct page **pages, int *n)
{
    for (int i = 0; i < *n; i++) page_put(pages[i]);
    *n = 0;
}

/* Pages are handed back only after the other CPUs have forgotten them:
 * until then a thread elsewhere could still write into a page that is
 * already someone else's.  One request covers a batch of pages. */
static void zap_range(struct mm *mm, uint64_t start, uint64_t end)
{
    struct page *batch[64];
    int nb = 0;
    uint64_t from = start;
    for (uint64_t va = start; va < end; va += PG) {
        pte_t *e = pte_of(mm, va, false);
        if (!e || !pte_has_page(*e)) {
            /* Skip whole empty page tables quickly. */
            if (!e) {
                uint64_t next = ALIGN_UP(va + 1, 2ULL << 20);
                if (next > va + PG) va = next - PG;
            }
            continue;
        }
        pte_t old = *e;
        *e = 0;
        flush_page_local(mm, va);
        mm->rss_pages--;
        if (old & PTE_NOREF) continue;
        batch[nb++] = phys_to_page(PTE_ADDR(old));
        if (nb == (int)(sizeof batch / sizeof batch[0])) {
            tlb_shootdown(mm->root, from, va + PG);
            put_batch(batch, &nb);
            from = va + PG;
        }
    }
    tlb_shootdown(mm->root, from, end);
    put_batch(batch, &nb);
}

/* Free the page tables of the user half (leaves must be gone). */
static void free_tables(paddr_t table, int level)
{
    pte_t *t = phys_to_virt(table);
    int n = level == 4 ? 256 : 512;     /* top level: user half only */
    for (int i = 0; i < n; i++) {
        if (!pte_has_page(t[i])) continue;
        if (level > 1) free_tables(PTE_ADDR(t[i]), level - 1);
        else {
            /* A leaf left behind would leak; drop it. */
            if (!(t[i] & PTE_NOREF)) page_put(phys_to_page(PTE_ADDR(t[i])));
        }
        t[i] = 0;
    }
    if (level != 4) free_page_phys(table);
}

/* ---- creation and teardown ---- */

struct mm *mm_create(void)
{
    struct mm *mm = kzalloc(sizeof *mm);
    if (!mm) return NULL;
    mm->root = alloc_page_phys(GFP_ZERO);
    if (!mm->root) { kfree(mm); return NULL; }
    pte_t *dst = phys_to_virt(mm->root);
    const pte_t *src = phys_to_virt(kernel_root);
    for (int i = 256; i < 512; i++) dst[i] = src[i];   /* shared kernel half */
    deck_init(&mm->vmas);
    mutex_init(&mm->lock);
    mm->users = 1;
    mm->mmap_base = USER_MMAP_BASE;
    mm->stack_top = USER_STACK_TOP;
    return mm;
}

void mm_get(struct mm *mm) { __atomic_add_fetch(&mm->users, 1, __ATOMIC_RELAXED); }

static void vma_free(struct vma *v)
{
    if (v->ops && v->ops->close) v->ops->close(v);
    if (v->file) file_put(v->file);
    kfree(v);
}

void mm_clear(struct mm *mm)
{
    while (!deck_empty(&mm->vmas)) {
        struct vma *v = deck_entry(deck_pop_front(&mm->vmas), struct vma, node);
        zap_range(mm, v->start, v->end);
        vma_free(v);
    }
    tlb_shootdown(mm->root, 0, USER_TOP);  /* nobody may walk the tables now */
    free_tables(mm->root, 4);
    if (mm_is_live(mm)) write_cr3(mm->root);    /* flush the whole user TLB */
    mm->brk_start = mm->brk = 0;
    mm->rss_pages = 0;
}

void mm_put(struct mm *mm)
{
    if (__atomic_sub_fetch(&mm->users, 1, __ATOMIC_ACQ_REL) > 0) return;
    /* Before anything that may sleep: nobody may take a new reference
     * through the linuxkpi's view of it (mmget_not_zero) from now on. */
    if (mm->lkpi) lkpi_os_mm_gone(mm);
    if (mm_is_live(mm)) { write_cr3(kernel_root); smp_set_root(kernel_root); }
    mm_clear(mm);
    if (mm->exe_file) file_put(mm->exe_file);
    free_page_phys(mm->root);
    kfree(mm);
}

void mm_activate(struct mm *mm)
{
    paddr_t root = mm ? mm->root : kernel_root;
    if ((read_cr3() & PTE_ADDR_MASK) != root) write_cr3(root);
    smp_set_root(root);
}

void arch_switch_mm(struct task *prev, struct task *next)
{
    /* Kernel threads run on the kernel's own tables, never on a borrowed
     * user mm that could be freed under them on another CPU. */
    (void)prev;
    mm_activate(next->mm);
}

/* ---- VMAs ---- */

struct vma *vma_find(struct mm *mm, uint64_t addr)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (addr < v->end) return addr >= v->start ? v : NULL;
    }
    return NULL;
}

/* Insert keeping the deck sorted by address. */
static void vma_insert(struct mm *mm, struct vma *nv)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->start >= nv->end) {
            deck_insert_before(&mm->vmas, &v->node, &nv->node);
            return;
        }
    }
    deck_push_back(&mm->vmas, &nv->node);
}

/* Split v at `at` (page aligned, strictly inside); returns the upper part. */
static struct vma *vma_split(struct mm *mm, struct vma *v, uint64_t at)
{
    struct vma *hi = kmalloc(sizeof *hi);
    if (!hi) return NULL;
    *hi = *v;
    deck_node_init(&hi->node);
    hi->start = at;
    if (hi->file) {
        file_get(hi->file);
        hi->pgoff = v->pgoff + (at - v->start);
    }
    v->end = at;
    vma_insert(mm, hi);
    /* A device mapping's driver gets the new part (Linux's __split_vma). */
    if (hi->ops && hi->ops->open && hi->ops->open(hi, v) < 0) {
        deck_remove(&mm->vmas, &hi->node);
        v->end = hi->end;
        hi->ops = NULL;
        vma_free(hi);
        return NULL;
    }
    return hi;
}

static bool range_free(struct mm *mm, uint64_t start, uint64_t end)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->start < end && start < v->end) return false;
    }
    return true;
}

/* Highest free gap of `len` bytes below `below`, top-down like Linux. */
static uint64_t find_gap(struct mm *mm, uint64_t len, uint64_t below)
{
    uint64_t top = below;
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->start >= top) continue;
        if (v->end <= top && top - v->end >= len) return top - len;
        if (v->start < top) top = v->start;
    }
    if (top >= USER_BASE + len) return top - len;
    return 0;
}

int mm_unmap(struct mm *mm, uint64_t addr, uint64_t len)
{
    if (!IS_ALIGNED(addr, PG) || len == 0) return -EINVAL;
    uint64_t end = addr + ALIGN_UP(len, PG);
    if (end < addr || end > USER_TOP) return -EINVAL;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->end <= addr || v->start >= end) continue;
        /* The iterator already holds the old next node, so a split-off
         * part must be handled here rather than left for the loop. */
        if (v->start < addr) {          /* keep the low part */
            v = vma_split(mm, v, addr);
            if (!v) return -ENOMEM;
        }
        if (v->end > end) {             /* keep the high part */
            if (!vma_split(mm, v, end)) return -ENOMEM;
        }
        zap_range(mm, v->start, v->end);
        deck_remove(&mm->vmas, &v->node);
        vma_free(v);
    }
    return 0;
}

/* Remember the largest the address space has been (VmPeak). */
static void note_size(struct mm *mm)
{
    uint64_t n = mm_total_pages(mm);
    if (n > mm->hiwater_vm) mm->hiwater_vm = n;
}

int64_t mm_map(struct mm *mm, uint64_t addr, uint64_t len, uint32_t prot,
               uint32_t mflags, struct file *file, uint64_t off)
{
    if (len == 0) return -EINVAL;
    len = ALIGN_UP(len, PG);
    if (len == 0 || len > USER_TOP - USER_BASE) return -ENOMEM;
    if (!IS_ALIGNED(off, PG)) return -EINVAL;
    uint32_t type = mflags & 0x03;
    if (type != MAP_SHARED && type != MAP_PRIVATE) return -EINVAL;
    if (!(mflags & MAP_ANONYMOUS) && !file) return -EBADF;
    if ((mflags & MAP_ANONYMOUS)) file = NULL;
    /* Without a page cache a shared writable file mapping cannot be kept
     * coherent with the file; refuse it rather than lose writes. */
    /* A device file with its own mmap (the linuxkpi's) sets the mapping up
     * itself: always shared, its frames from the driver (VM_DEVICE). */
    bool devmap = file && file->fops && file->fops->mmap;
    bool fileshared = !devmap && file && type == MAP_SHARED && file->fops && file->fops->map_page;
    if (file && type == MAP_SHARED && (prot & PROT_WRITE) && !fileshared && !devmap) return -ENODEV;
    if (fileshared && (prot & PROT_WRITE) && !(file->flags & O_ACCMODE)) return -EACCES;

    if (mflags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) {
        if (!IS_ALIGNED(addr, PG)) return -EINVAL;
        if (addr < USER_BASE || addr + len > USER_TOP || addr + len < addr) return -ENOMEM;
        if (!range_free(mm, addr, addr + len)) {
            if (mflags & MAP_FIXED_NOREPLACE) return -EEXIST;
            int r = mm_unmap(mm, addr, len);
            if (r) return r;
        }
    } else {
        /* A hint is honoured when the range is free. */
        addr = ALIGN_DOWN(addr, PG);
        if (!(addr >= USER_BASE && addr + len <= USER_TOP && addr + len > addr &&
              range_free(mm, addr, addr + len))) {
            addr = find_gap(mm, len, mm->mmap_base);
            if (!addr) return -ENOMEM;
        }
    }

    struct vma *v = kzalloc(sizeof *v);
    if (!v) return -ENOMEM;
    deck_node_init(&v->node);
    v->start = addr;
    v->end = addr + len;
    v->prot = prot & (PROT_READ | PROT_WRITE | PROT_EXEC);
    v->flags = (type == MAP_SHARED && !file) ? VM_SHARED : 0;
    if (mflags & (MAP_GROWSDOWN | MAP_STACK)) v->flags |= VM_STACK;
    if (type == MAP_SHARED) v->flags |= VM_MAYSHARE;
    if (fileshared) v->flags |= VM_SHARED | VM_FILESHARED;
    if (devmap) v->flags |= VM_SHARED | VM_DEVICE;
    v->mm = mm;
    if (file) {
        v->file = file_get(file);
        v->pgoff = off;
    }
    vma_insert(mm, v);
    note_size(mm);
    if (devmap) {
        int r = file->fops->mmap(file, v);
        if (r < 0) {
            zap_range(mm, v->start, v->end);    /* what it put there before failing */
            deck_remove(&mm->vmas, &v->node);
            v->ops = NULL;                      /* never opened: not closed */
            vma_free(v);
            return r;
        }
    }

    if (mflags & MAP_POPULATE)
        mm_populate(mm, addr, len, prot & PROT_WRITE);
    return (int64_t)addr;
}

/* mremap's move.  The page table entries of [old, old + oldlen) go to the
 * new place as they are, so private pages keep their contents without a
 * copy and shared ones (MAP_SHARED anonymous memory, shared file pages)
 * stay shared with every process that maps them, which a copy would
 * break (apt's package cache is such a mapping).  The range must lie
 * inside one VMA.  Returns the new address or -errno. */
int64_t mm_move(struct mm *mm, uint64_t old, uint64_t oldlen, uint64_t newlen,
                uint64_t newaddr, bool fixed)
{
    if (!IS_ALIGNED(old, PG) || !oldlen || !newlen) return -EINVAL;
    oldlen = ALIGN_UP(oldlen, PG);
    newlen = ALIGN_UP(newlen, PG);
    struct vma *v = vma_find(mm, old);
    if (!v || old + oldlen > v->end) return -EFAULT;
    if (v->flags & VM_DEVICE) return -EINVAL;   /* its driver keeps its addresses */
    uint64_t na;
    if (fixed) {
        if (!IS_ALIGNED(newaddr, PG)) return -EINVAL;
        if (newaddr < USER_BASE || newaddr + newlen > USER_TOP || newaddr + newlen < newaddr) return -EINVAL;
        if (newaddr < old + oldlen && old < newaddr + newlen) return -EINVAL;
        if (!range_free(mm, newaddr, newaddr + newlen)) {
            int r = mm_unmap(mm, newaddr, newlen);
            if (r) return r;
        }
        na = newaddr;
        v = vma_find(mm, old);          /* the unmap may have split it */
        if (!v || old + oldlen > v->end) return -EFAULT;
    } else {
        na = find_gap(mm, newlen, mm->mmap_base);
        if (!na) return -ENOMEM;
    }
    uint64_t n = oldlen < newlen ? oldlen : newlen;
    /* Page tables for the new place first, so the move cannot fail halfway. */
    for (uint64_t o = 0; o < n; o += PG) {
        pte_t *e = pte_of(mm, old + o, false);
        if (!e) {
            uint64_t next = ALIGN_UP(old + o + 1, 2ULL << 20) - old;
            if (next > o + PG) o = next - PG;
            continue;
        }
        if (pte_has_page(*e) && !pte_of(mm, na + o, true)) return -ENOMEM;
    }
    struct vma *nv = kmalloc(sizeof *nv);
    if (!nv) return -ENOMEM;
    /* The old range becomes a VMA of its own. */
    if (v->start < old) {
        v = vma_split(mm, v, old);
        if (!v) { kfree(nv); return -ENOMEM; }
    }
    if (v->end > old + oldlen && !vma_split(mm, v, old + oldlen)) { kfree(nv); return -ENOMEM; }
    *nv = *v;
    deck_node_init(&nv->node);
    nv->start = na;
    nv->end = na + newlen;
    nv->flags &= ~VM_HEAP;              /* brk no longer ends there */
    if (nv->file) file_get(nv->file);
    if (v->file_limit) nv->file_limit = v->file_limit > old ? v->file_limit - old + na : na;
    for (uint64_t o = 0; o < n; o += PG) {
        pte_t *e = pte_of(mm, old + o, false);
        if (!e) {
            uint64_t next = ALIGN_UP(old + o + 1, 2ULL << 20) - old;
            if (next > o + PG) o = next - PG;
            continue;
        }
        if (!pte_has_page(*e)) continue;
        pte_t *ne = pte_of(mm, na + o, true);
        *ne = *e;
        *e = 0;
        flush_page_local(mm, old + o);
    }
    tlb_shootdown(mm->root, old, old + oldlen);
    if (n < oldlen) zap_range(mm, old + n, old + oldlen);   /* shrunk: the tail goes */
    deck_remove(&mm->vmas, &v->node);
    vma_free(v);
    vma_insert(mm, nv);
    note_size(mm);
    return (int64_t)na;
}

int mm_protect(struct mm *mm, uint64_t addr, uint64_t len, uint32_t prot)
{
    if (!IS_ALIGNED(addr, PG)) return -EINVAL;
    if (len == 0) return 0;
    uint64_t end = addr + ALIGN_UP(len, PG);
    if (end < addr || end > USER_TOP) return -ENOMEM;
    /* The whole range must be mapped. */
    for (uint64_t a = addr; a < end;) {
        struct vma *v = vma_find(mm, a);
        if (!v) return -ENOMEM;
        a = v->end;
    }
    prot &= PROT_READ | PROT_WRITE | PROT_EXEC;
    /* A file from a noexec mount never becomes executable. */
    if (prot & PROT_EXEC) {
        for (uint64_t a = addr; a < end;) {
            struct vma *v = vma_find(mm, a);
            if (v->flags & VM_NOEXEC) return -EACCES;
            a = v->end;
        }
    }
    /* A shared file mapping may only become writable if the file is. */

    if (prot & PROT_WRITE) {
        for (uint64_t a = addr; a < end;) {
            struct vma *v = vma_find(mm, a);
            if ((v->flags & VM_FILESHARED) && !(v->file->flags & O_ACCMODE)) return -EACCES;
            if (v->flags & VM_NOMAYWRITE) return -EACCES;   /* a driver's read-only mapping */
            if ((v->flags & VM_FILESHARED) && !(v->prot & PROT_WRITE) &&
                (ramfs_seals(v->file->inode) & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)))
                return -EPERM;
            a = v->end;
        }
    }
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->end <= addr || v->start >= end) continue;
        if (v->start < addr) {          /* see mm_unmap */
            v = vma_split(mm, v, addr);
            if (!v) return -ENOMEM;
        }
        if (v->end > end && !vma_split(mm, v, end)) return -ENOMEM;
        v->prot = prot;
        /* Rewrite the PTEs of pages already there.  COW pages stay
         * read-only until written; PROT_NONE pages keep their frame in a
         * not-present entry so a later mprotect brings the data back. */
        pte_t want = prot_to_pte(prot, v->flags);
        for (uint64_t va = v->start; va < v->end; va += PG) {
            pte_t *e = pte_of(mm, va, false);
            if (!e || !pte_has_page(*e)) continue;
            pte_t keep = *e & (PTE_ADDR_MASK | PTE_COW | PTE_A | PTE_D | PTE_NOREF);
            if ((*e & PTE_NOREF) || (v->flags & VM_DEVICE)) keep |= *e & (PTE_PWT | PTE_PCD | PTE_PAT);
            if (!want) {
                *e = keep | PTE_PROTNONE;
            } else {
                pte_t nf = want;
                if (*e & PTE_COW) nf &= ~PTE_W;
                *e = keep | nf;
            }
            flush_page_local(mm, va);
        }
        tlb_shootdown(mm->root, v->start, v->end);
    }
    return 0;
}

uint64_t mm_brk(struct mm *mm, uint64_t want)
{
    uint64_t cur = mm->brk;
    if (want < mm->brk_start) return cur;
    uint64_t old_end = ALIGN_UP(cur, PG), new_end = ALIGN_UP(want, PG);
    if (new_end > old_end) {
        if (!range_free(mm, old_end, new_end)) return cur;
        struct vma *heap = old_end > mm->brk_start ? vma_find(mm, old_end - 1) : NULL;
        if (heap && (heap->flags & VM_HEAP) && heap->end == old_end) {
            heap->end = new_end;
            note_size(mm);
        } else {
            int64_t r = mm_map(mm, old_end, new_end - old_end, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, NULL, 0);
            if (r < 0) return cur;
            vma_find(mm, old_end)->flags |= VM_HEAP;
        }
    } else if (new_end < old_end) {
        mm_unmap(mm, new_end, old_end - new_end);
    }
    mm->brk = want;
    return want;
}

/* ---- fork ---- */

static int copy_tables(struct mm *dst, struct mm *src, struct vma *v)
{
    for (uint64_t va = v->start; va < v->end; va += PG) {
        pte_t *se = pte_of(src, va, false);
        if (!se) {
            uint64_t next = ALIGN_UP(va + 1, 2ULL << 20);
            if (next > va + PG) va = next - PG;
            continue;
        }
        if (!*se) continue;
        pte_t *de = pte_of(dst, va, true);
        if (!de) return -ENOMEM;
        /* A pinned private page (a device DMAs into it) stays the
         * parent's: the child gets a copy now.  Shared copy-on-write, the
         * parent's next write would move it off the page the device
         * uses (Linux decides the same with page_maybe_dma_pinned). */
        if ((*se & PTE_P) && !(*se & (PTE_NOREF | PTE_COW)) && !(v->flags & VM_SHARED) &&
            page_pinned(phys_to_page(PTE_ADDR(*se)))) {
            struct page *np = alloc_pages(0, 0);
            if (!np) return -ENOMEM;
            memcpy(page_address(np), page_address(phys_to_page(PTE_ADDR(*se))), PG);
            np->flags |= PG_USER;
            *de = page_to_phys(np) | PTE_FLAGS(*se);
            if (++dst->rss_pages > dst->hiwater_rss) dst->hiwater_rss = dst->rss_pages;
            continue;
        }
        /* Every private page becomes copy-on-write, writable or not:
         * a later mprotect(PROT_WRITE) must not hand both processes the
         * same frame. */
        if (pte_has_page(*se) && !(v->flags & VM_SHARED)) {
            bool was_writable = *se & PTE_W;
            *se = (*se & ~PTE_W) | PTE_COW;
            if (was_writable) flush_page_local(src, va);
        }
        *de = *se;
        if (!(*se & PTE_NOREF)) page_get(phys_to_page(PTE_ADDR(*se)));
        dst->rss_pages++;
        if (dst->rss_pages > dst->hiwater_rss) dst->hiwater_rss = dst->rss_pages;
    }
    tlb_shootdown(src->root, v->start, v->end);     /* the parent's pages are read-only now */
    return 0;
}

struct mm *mm_dup(struct mm *src)
{
    struct mm *dst = mm_create();
    if (!dst) return NULL;
    dst->brk_start = src->brk_start;
    dst->brk = src->brk;
    dst->mmap_base = src->mmap_base;
    dst->ia32 = src->ia32;
    dst->stack_top = src->stack_top;
    dst->start_stack = src->start_stack;
    dst->arg_start = src->arg_start; dst->arg_end = src->arg_end;
    dst->env_start = src->env_start; dst->env_end = src->env_end;
    dst->start_code = src->start_code; dst->end_code = src->end_code;
    dst->start_data = src->start_data; dst->end_data = src->end_data;
    dst->hiwater_vm = src->hiwater_vm;
    dst->hiwater_rss = src->hiwater_rss;
    dst->exe_file = file_get(src->exe_file);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &src->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->flags & VM_DONTCOPY) continue;  /* the child has a hole there */
        struct vma *nv = kmalloc(sizeof *nv);
        if (!nv) goto fail;
        *nv = *v;
        deck_node_init(&nv->node);
        nv->mm = dst;
        if (nv->file) file_get(nv->file);
        deck_push_back(&dst->vmas, &nv->node);  /* same order */
        /* A device mapping's driver learns of the copy before it is used
         * (Linux's dup_mmap); its frames are shared like MAP_SHARED ones. */
        if (nv->ops && nv->ops->open && nv->ops->open(nv, v) < 0) {
            nv->ops = NULL;
            goto fail;
        }
        if (copy_tables(dst, src, v) < 0) goto fail;
    }
    return dst;
fail:
    mm_put(dst);
    return NULL;
}

/* ---- faults ---- */

uint64_t page_fills_file;

static int fill_page(struct vma *v, uint64_t va, void *kpage)
{
    if (!v->file) return 0;             /* already zero */
    __atomic_add_fetch(&page_fills_file, 1, __ATOMIC_RELAXED);
    uint64_t off = v->pgoff + (va - v->start);
    uint64_t want = PG;
    if (v->file_limit && va + PG > v->file_limit)
        want = v->file_limit > va ? v->file_limit - va : 0;
    if (!want) return 0;
    int64_t n = file_read_at(v->file, kpage, want, off);
    /* Past end of file reads as zeros (SIGBUS in Linux; zeros is kinder). */
    return n < 0 ? (int)n : 0;
}

int mm_fault(struct mm *mm, uint64_t addr, bool write, bool exec)
{
    uint64_t va = ALIGN_DOWN(addr, PG);
    struct vma *v = vma_find(mm, addr);
    if (!v) return -EFAULT;
    if (write && !(v->prot & PROT_WRITE)) return -EFAULT;
    if (exec && !(v->prot & PROT_EXEC)) return -EFAULT;
    if (!write && !exec && !(v->prot & (PROT_READ | PROT_EXEC | PROT_WRITE))) return -EFAULT;

    pte_t *e = pte_of(mm, va, true);
    if (!e) return -ENOMEM;
    pte_t want = prot_to_pte(v->prot, v->flags);
    if (*e & PTE_PROTNONE) return -EFAULT;

    if (*e & PTE_P) {
        if (!write) return 0;           /* spurious (another thread got here) */
        if (!(*e & PTE_COW)) return (*e & PTE_W) ? 0 : -EFAULT;
        struct page *old = phys_to_page(PTE_ADDR(*e));
        if (__atomic_load_n(&old->refcount, __ATOMIC_ACQUIRE) == 1) {
            *e = (*e & ~PTE_COW) | PTE_W;   /* last user: just take it */
        } else {
            struct page *np = alloc_pages(0, 0);
            if (!np) return -ENOMEM;
            memcpy(page_address(np), page_address(old), PG);
            np->flags |= PG_USER;
            *e = page_to_phys(np) | want;
            page_put(old);
        }
        flush_page(mm, va);
        return 0;
    }

    /* Not present: first touch. */
    if (v->flags & VM_DEVICE) {
        /* The driver puts in what it likes (vma_insert_frame).  Nothing
         * there afterwards means try again (the device is not ready): let
         * others run first, the driver's helpers among them. */
        if (!v->ops || !v->ops->fault) return -EIO;
        int r = v->ops->fault(v, va, write);
        if (r < 0) return r;
        e = pte_of(mm, va, false);
        if (!e || !(*e & PTE_P)) cond_resched();
        return 0;
    }
    if (v->flags & VM_FILESHARED) {
        struct map_frame mf = { 0 };
        int r = v->file->fops->map_page(v->file, v->pgoff + (va - v->start), write, &mf);
        if (r < 0) return r;
        if (mf.page) *e = page_to_phys(mf.page) | want;
        else *e = (mf.phys & PTE_ADDR_MASK) | want | mf.cache | PTE_NOREF;
        if (++mm->rss_pages > mm->hiwater_rss) mm->hiwater_rss = mm->rss_pages;
        flush_page_local(mm, va);
        return 0;
    }
    struct page *np = alloc_pages(0, GFP_ZERO);
    if (!np) return -ENOMEM;
    int r = fill_page(v, va, page_address(np));
    if (r < 0) { free_pages(np, 0); return r; }
    np->flags |= PG_USER;
    *e = page_to_phys(np) | want;
    if (++mm->rss_pages > mm->hiwater_rss) mm->hiwater_rss = mm->rss_pages;
    flush_page_local(mm, va);
    return 0;
}

int mm_populate(struct mm *mm, uint64_t addr, uint64_t len, bool write)
{
    uint64_t end = ALIGN_UP(addr + len, PG);
    for (uint64_t va = ALIGN_DOWN(addr, PG); va < end; va += PG) {
        pte_t *e = pte_of(mm, va, false);
        if (e && (*e & PTE_P) && (!write || (*e & PTE_W))) continue;
        int r = mm_fault(mm, va, write, false);
        if (r) return r;
    }
    return 0;
}

/* ---- device mappings ----
 *
 * The driver of a VM_DEVICE mapping fills it from its fault callback or
 * at mmap time, and takes frames away again when the device goes (the
 * linuxkpi's unmap_mapping_range).  That can happen while the driver
 * holds its own locks, which its fault callback takes under mm->lock, so
 * these two must not take mm->lock: they never sleep, and the kernel lock
 * keeps the rest of vm.c out (it never sleeps between looking at a page
 * table entry and changing it).  The VMA and its page tables stay until
 * its close callback has run, so the driver may call them until then. */

int vma_insert_frame(struct vma *v, uint64_t addr, struct page *page, uint64_t phys, uint64_t cache,
                     bool readonly)
{
    struct mm *mm = v->mm;
    if (!IS_ALIGNED(addr, PG) || addr < v->start || addr >= v->end) return -EFAULT;
    pte_t *e = pte_of(mm, addr, true);
    if (!e) return -ENOMEM;
    if (pte_has_page(*e)) return -EBUSY;
    pte_t want = prot_to_pte(v->prot, v->flags);
    if (readonly) want &= ~PTE_W;
    if (!want) want = PTE_PROTNONE;     /* mprotect brings it in */
    want |= cache & (PTE_PWT | PTE_PCD);
    if (page) {
        page_get(page);
        *e = page_to_phys(page) | want;
    } else {
        *e = (phys & PTE_ADDR_MASK) | want | PTE_NOREF;
    }
    if (++mm->rss_pages > mm->hiwater_rss) mm->hiwater_rss = mm->rss_pages;
    flush_page_local(mm, addr);
    return 0;
}

void vma_zap(struct vma *v, uint64_t start, uint64_t end)
{
    if (start < v->start) start = v->start;
    if (end > v->end) end = v->end;
    start = ALIGN_DOWN(start, PG);
    end = ALIGN_UP(end, PG);
    if (start < end) zap_range(v->mm, start, end);
}

struct page *mm_get_user_page(struct mm *mm, uint64_t addr, bool write, bool *shared)
{
    uint64_t va = ALIGN_DOWN(addr, PG);
    mutex_lock(&mm->lock);
    struct vma *v = vma_find(mm, addr);
    /* Device memory (VM_IO) has no pages to hand out, as in Linux. */
    if (!v || (v->flags & VM_IO)) { mutex_unlock(&mm->lock); return ERR_PTR(-EFAULT); }
    if (shared) *shared = v->flags & VM_SHARED;
    pte_t *e = pte_of(mm, va, false);
    if (!e || !(*e & PTE_P) || (write && !(*e & PTE_W))) {
        int r = mm_fault(mm, addr, write, false);
        if (r) { mutex_unlock(&mm->lock); return ERR_PTR(r); }
        e = pte_of(mm, va, false);
    }
    if (*e & PTE_NOREF) { mutex_unlock(&mm->lock); return ERR_PTR(-EFAULT); }
    struct page *pg = phys_to_page(PTE_ADDR(*e));
    page_get(pg);
    mutex_unlock(&mm->lock);
    return pg;
}

uint64_t mm_total_pages(struct mm *mm)
{
    uint64_t n = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        n += (v->end - v->start) / PG;
    }
    return n;
}

size_t mm_read_remote(struct mm *mm, uint64_t addr, void *kbuf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        uint64_t a = addr + done;
        if (a < addr) break;                    /* wrapped */
        struct page *pg = mm_get_user_page(mm, a, false, NULL);
        if (IS_ERR(pg)) break;
        size_t off = a & (PG - 1), n = PG - off;
        if (n > len - done) n = len - done;
        memcpy((char *)kbuf + done, (char *)page_address(pg) + off, n);
        page_put(pg);
        done += n;
    }
    return done;
}

/* Make the page at va present and private to mm, breaking copy-on-write
 * whatever the protection, and return it.  For writes the kernel does on a
 * process's behalf (record/replay, the debugger): they must land even in
 * read-only memory such as program text.  Caller holds mm->lock. */
static struct page *own_page(struct mm *mm, struct vma *v, uint64_t va)
{
    pte_t *e = pte_of(mm, va, true);
    if (!e) return NULL;
    pte_t want = prot_to_pte(v->prot, v->flags);
    if (!want) want = PTE_PROTNONE;
    if (!pte_has_page(*e) && (v->flags & VM_FILESHARED)) {
        if (mm_fault(mm, va, false, false) < 0) return NULL;
    }
    if (*e & PTE_NOREF) return NULL;       /* device memory */
    if (!pte_has_page(*e)) {
        struct page *np = alloc_pages(0, GFP_ZERO);
        if (!np) return NULL;
        if (fill_page(v, va, page_address(np)) < 0) { free_pages(np, 0); return NULL; }
        np->flags |= PG_USER;
        *e = page_to_phys(np) | want;
        if (++mm->rss_pages > mm->hiwater_rss) mm->hiwater_rss = mm->rss_pages;
        flush_page_local(mm, va);
        return np;
    }
    struct page *pg = phys_to_page(PTE_ADDR(*e));
    if (!(v->flags & VM_SHARED) && __atomic_load_n(&pg->refcount, __ATOMIC_ACQUIRE) > 1) {
        struct page *np = alloc_pages(0, 0);
        if (!np) return NULL;
        memcpy(page_address(np), page_address(pg), PG);
        np->flags |= PG_USER;
        *e = page_to_phys(np) | want;
        page_put(pg);
        flush_page(mm, va);
        return np;
    }
    if (*e & PTE_COW) {
        *e = PTE_ADDR(*e) | want;
        flush_page_local(mm, va);
    }
    return pg;
}

size_t mm_write_remote(struct mm *mm, uint64_t addr, const void *kbuf, size_t len, bool force)
{
    size_t done = 0;
    while (done < len) {
        uint64_t a = addr + done;
        if (a < addr || a >= USER_TOP) break;
        mutex_lock(&mm->lock);
        struct vma *v = vma_find(mm, a);
        struct page *pg = NULL;
        if (v && (force || (v->prot & PROT_WRITE))) pg = own_page(mm, v, ALIGN_DOWN(a, PG));
        if (!pg) { mutex_unlock(&mm->lock); break; }
        size_t off = a & (PG - 1), n = PG - off;
        if (n > len - done) n = len - done;
        memcpy((char *)page_address(pg) + off, (const char *)kbuf + done, n);
        mutex_unlock(&mm->lock);
        done += n;
    }
    return done;
}
