/*
 * bridge.c: the linuxkpi's way into Ditto (see include/lkpi/os.h).
 *
 * This is the one file of kernel/linux that includes Ditto's headers and
 * none of the Linux-shaped ones.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/layout.h>
#include <arch/paging.h>
#include <arch/percpu.h>
#include <arch/cpu.h>
#include <arch/smp.h>
#include <kernel/anon.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/random.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/task.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>
#include "include/lkpi/os.h"

STATIC_ASSERT(sizeof(struct ktimer) <= sizeof(struct lkpi_os_timer), "lkpi_os_timer too small");
STATIC_ASSERT(sizeof(struct hrtimer) <= sizeof(struct lkpi_os_hrtimer), "lkpi_os_hrtimer too small");
STATIC_ASSERT(_Alignof(struct ktimer) <= _Alignof(struct lkpi_os_timer), "lkpi_os_timer alignment");
STATIC_ASSERT(_Alignof(struct hrtimer) <= _Alignof(struct lkpi_os_hrtimer), "lkpi_os_hrtimer alignment");
STATIC_ASSERT(sizeof(jiffies) == sizeof(unsigned long), "jiffies is an unsigned long in Linux");

/* The Ditto task behind a Linux task_struct. */
#define TASK(ts) ((struct task *)(ts)->lkpi_os)
#define LKPI_PF_KTHREAD 0x00200000      /* linux/sched.h PF_KTHREAD */

/* ---- log ---- */

int lkpi_os_vprintk(const char *fmt, va_list ap) { return vprintk(fmt, ap); }

void arch_backtrace(uint64_t rbp);

void lkpi_os_panic(const char *msg, const char *file, int line)
{
    panic("%s at %s:%d", msg, file, line);
}

void lkpi_os_dump_stack(void)
{
    arch_backtrace((uint64_t)__builtin_frame_address(0));
}

/* ---- memory ---- */

void *lkpi_os_kmalloc(size_t size) { return kmalloc(size); }
void *lkpi_os_krealloc(void *p, size_t size) { return krealloc(p, size); }
void lkpi_os_kfree(void *p) { kfree(p); }
size_t lkpi_os_ksize(const void *p) { return p ? ksize(p) : 0; }
void *lkpi_os_vmalloc(size_t size) { return vmalloc(size); }
void lkpi_os_vfree(void *p) { vfree(p); }

bool lkpi_os_is_vmalloc_addr(const void *p)
{
    vaddr_t v = (vaddr_t)p;
    return v >= VMALLOC_BASE && v < VMALLOC_BASE + VMALLOC_SIZE;
}

struct page *lkpi_os_vmalloc_to_page(const void *p)
{
    if (!lkpi_os_is_vmalloc_addr(p)) return NULL;
    uint64_t size = 0;
    pte_t *e = pt_walk(kernel_root, ALIGN_DOWN((vaddr_t)p, PAGE_SIZE), &size, NULL);
    if (!e || !(*e & PTE_P) || size != PAGE_SIZE) return NULL;
    return phys_to_page(PTE_ADDR(*e));
}

struct page *lkpi_os_alloc_pages(unsigned order, unsigned flags)
{
    if (order > MAX_ORDER) return NULL;
    unsigned gfp = GFP_KERNEL;
    if (flags & LKPI_OS_ZERO) gfp |= GFP_ZERO;
    if (flags & LKPI_OS_DMA32) gfp |= GFP_DMA32;
    return alloc_pages(order, gfp);
}

struct page *lkpi_os_alloc_pages_below(unsigned order, unsigned flags, uint64_t limit)
{
    if (order > MAX_ORDER) return NULL;
    return alloc_pages_below(order, (flags & LKPI_OS_ZERO) ? GFP_ZERO : 0, limit);
}

void lkpi_os_free_pages(struct page *p, unsigned order) { free_pages(p, order); }
void *lkpi_os_page_address(const struct page *p) { return page_address(p); }
uint64_t lkpi_os_page_to_phys(const struct page *p) { return page_to_phys(p); }
struct page *lkpi_os_phys_to_page(uint64_t pa) { return phys_to_page(pa); }
void lkpi_os_page_get(struct page *p) { page_get(p); }
void lkpi_os_page_put(struct page *p) { page_put(p); }
int lkpi_os_page_count(const struct page *p) { return p->refcount; }
uint64_t lkpi_os_virt_to_phys(const void *va) { return virt_to_phys(va); }
void *lkpi_os_phys_to_virt(uint64_t pa) { return phys_to_virt(pa); }

uint64_t lkpi_os_total_pages(void)
{
    struct pmm_stats s;
    pmm_get_stats(&s);
    return s.total_pages;
}

/* ---- tasks and sleeping ---- */

/* t's task_struct, made the first time it is asked for (in any context:
 * Ditto's heap works in interrupts too) and freed with the task. */
static struct task_struct *shadow(struct task *t)
{
    if (!t) return NULL;
    struct task_struct *s = __atomic_load_n((struct task_struct **)&t->lkpi, __ATOMIC_ACQUIRE);
    if (s) return s;
    s = kzalloc(sizeof *s);
    if (!s) panic("linuxkpi: no memory for the task_struct of %s", t->name);
    s->lkpi_os = t;
    s->pid = t->tid;
    s->tgid = t->tgid;
    s->flags = (t->flags & TF_KTHREAD) ? LKPI_PF_KTHREAD : 0;
    strlcpy(s->comm, t->name, sizeof s->comm);
    s->stack = t->kstack;
    s->group_leader = s;
    void *expect = NULL;
    if (!__atomic_compare_exchange_n(&t->lkpi, &expect, s, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        kfree(s);           /* an interrupt made one first */
        s = expect;
    }
    return s;
}

/* current->mm follows the task's address space (execve changes it). */
struct task_struct *lkpi_os_current(void)
{
    struct task_struct *s = shadow(current);
    if (s) {
        s->mm = s->active_mm = lkpi_os_mm_of(current->mm);
        s->files = current->files;
        lkpi_os_cred_ids(s->lkpi_ids);
        s->cred = s->real_cred = (const void *)s->lkpi_ids;
    }
    return s;
}

void lkpi_os_set_state(int linux_state)
{
    /* Linux's TASK_KILLABLE and TASK_IDLE arrive as one of these two. */
    switch (linux_state) {
    case LKPI_TASK_RUNNING:         current->state = TASK_RUNNING; break;
    case LKPI_TASK_INTERRUPTIBLE:   current->state = TASK_SLEEPING; break;
    default:                        current->state = TASK_UNINTERRUPTIBLE; break;
    }
}

void lkpi_os_schedule(void) { schedule(); }

long lkpi_os_schedule_timeout(long ticks)
{
    if (ticks <= 0) {
        current->state = TASK_RUNNING;
        return 0;
    }
    return (long)schedule_timeout((uint64_t)ticks);
}

bool lkpi_os_schedule_until_ns(uint64_t deadline_ns) { return schedule_until_ns(deadline_ns); }

bool lkpi_os_wake(struct task_struct *t, bool uninterruptible)
{
    return wake_up_state(TASK(t), WAKE_SLEEPING | (uninterruptible ? WAKE_UNINTERRUPTIBLE : 0));
}

bool lkpi_os_signal_pending(struct task_struct *t) { return signal_pending(TASK(t)); }
void lkpi_os_yield(void) { yield(); }
void lkpi_os_cond_resched(void) { cond_resched(); }
void lkpi_os_msleep(uint64_t ms) { msleep(ms); }
void lkpi_os_udelay(uint64_t us) { udelay(us); }
void lkpi_os_ndelay(uint64_t ns) { ndelay(ns); }
int lkpi_os_task_pid(struct task_struct *t) { return TASK(t)->tid; }
const char *lkpi_os_task_comm(struct task_struct *t)
{
    strlcpy(t->comm, TASK(t)->name, sizeof t->comm);     /* names change (prctl) */
    return t->comm;
}
void lkpi_os_task_get(struct task_struct *t) { get_task(TASK(t)); }
void lkpi_os_task_put(struct task_struct *t) { put_task(TASK(t)); }
unsigned lkpi_os_cpu_id(void) { return this_cpu()->id; }
unsigned lkpi_os_cpu_count(void) { return cpu_count > 0 ? (unsigned)cpu_count : 1; }

struct task_struct *lkpi_os_thread_create(void (*fn)(void *), void *arg, const char *name)
{
    return shadow(kthread_create(fn, arg, name));
}

void lkpi_os_thread_start(struct task_struct *t) { wake_up_new(TASK(t)); }

void *lkpi_os_thread_arg(struct task_struct *t, void (*fn)(void *))
{
    struct task *k = t ? TASK(t) : NULL;
    if (!k || !(k->flags & TF_KTHREAD) || k->kfn != fn) return NULL;
    return k->karg;
}

/* ---- time ---- */

uint64_t lkpi_os_monotonic_ns(void) { return clock_monotonic_ns(); }
int64_t lkpi_os_realtime_ns(void) { return clock_realtime_ns(); }
unsigned lkpi_os_hz(void) { return HZ; }

/* ---- timers ---- */

struct timer_glue { struct ktimer k; void (*fn)(void *); };
struct hrtimer_glue { struct hrtimer h; void (*fn)(void *); };
STATIC_ASSERT(sizeof(struct timer_glue) <= sizeof(struct lkpi_os_timer), "lkpi_os_timer too small");
STATIC_ASSERT(sizeof(struct hrtimer_glue) <= sizeof(struct lkpi_os_hrtimer), "lkpi_os_hrtimer too small");

static void timer_fire(struct ktimer *k)
{
    struct timer_glue *g = container_of(k, struct timer_glue, k);
    g->fn(k->data);
}

void lkpi_os_timer_init(struct lkpi_os_timer *t, void (*fn)(void *), void *arg)
{
    struct timer_glue *g = (struct timer_glue *)t;
    ktimer_init(&g->k, timer_fire, arg);
    g->fn = fn;
}

void lkpi_os_timer_arm(struct lkpi_os_timer *t, uint64_t ticks)
{
    ktimer_arm(&((struct timer_glue *)t)->k, ticks ? ticks : 1);
}

bool lkpi_os_timer_cancel(struct lkpi_os_timer *t)
{
    return ktimer_cancel(&((struct timer_glue *)t)->k);
}

static void hrtimer_fire(struct hrtimer *h)
{
    struct hrtimer_glue *g = container_of(h, struct hrtimer_glue, h);
    g->fn(h->data);
}

void lkpi_os_hrtimer_init(struct lkpi_os_hrtimer *t, void (*fn)(void *), void *arg)
{
    struct hrtimer_glue *g = (struct hrtimer_glue *)t;
    hrtimer_init(&g->h, hrtimer_fire, arg);
    g->fn = fn;
}

void lkpi_os_hrtimer_arm(struct lkpi_os_hrtimer *t, uint64_t expires_ns)
{
    hrtimer_arm(&((struct hrtimer_glue *)t)->h, expires_ns);
}

bool lkpi_os_hrtimer_cancel(struct lkpi_os_hrtimer *t)
{
    return hrtimer_cancel(&((struct hrtimer_glue *)t)->h);
}

/* ---- strings ---- */

int lkpi_os_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    return vsnprintf(buf, size, fmt, ap);
}

/* ---- randomness ---- */

void lkpi_os_get_random_bytes(void *buf, size_t len) { get_random_bytes(buf, len); }

/* ---- device memory ---- */

void *lkpi_os_ioremap(uint64_t pa, size_t size, int cache)
{
    if (!size) return NULL;
    pte_t mode = cache == LKPI_OS_WC ? PTE_CACHE_WC : cache == LKPI_OS_WB ? PTE_CACHE_WB : PTE_CACHE_UC;
    return ioremap(pa, size, mode);
}

static pte_t cache_bits(int cache)
{
    return cache == LKPI_OS_WC ? PTE_CACHE_WC : cache == LKPI_OS_WB ? PTE_CACHE_WB : PTE_CACHE_UC;
}

int lkpi_os_set_cache(void *const *va, size_t nruns, size_t run_pages, int cache)
{
    if (!nruns || !run_pages) return 0;
    if (cache != LKPI_OS_UC && cache != LKPI_OS_WC && cache != LKPI_OS_WB) return -EINVAL;
    STATIC_ASSERT(sizeof(vaddr_t) == sizeof(void *), "addresses");
    return kmap_set_cache((const vaddr_t *)va, nruns, run_pages, cache_bits(cache));
}

int lkpi_os_cache_type(const void *va, uint64_t *pte) { return kmap_cache_type((vaddr_t)va, pte); }

void *lkpi_os_vmap(const uint64_t *frames, size_t n, uint64_t prot)
{
    /* The bits a kernel mapping may have; the PAT entries past 3 are not
     * Linux's (WP, WT there; WT, UC here), so those become UC. */
    pte_t f = prot & (PTE_W | PTE_PWT | PTE_PCD | PTE_PAT | PTE_A | PTE_D | PTE_G | PTE_NX);
    if (f & PTE_PAT) f = (f & ~PTE_PAT) | PTE_CACHE_UC;
    if (!cpu_features.nx) f &= ~PTE_NX;
    if (!cpu_features.pge) f &= ~PTE_G;
    return vmap_phys(frames, n, f);
}

void lkpi_os_vunmap(void *p) { vunmap(p); }

void lkpi_os_clflush(const void *va, size_t len)
{
    __asm__ volatile("mfence" ::: "memory");
    for (uintptr_t p = ALIGN_DOWN((uintptr_t)va, 64); p < (uintptr_t)va + len; p += 64)
        __asm__ volatile("clflush (%0)" :: "r"(p) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

void lkpi_os_flush_tlb_kernel(uint64_t start, uint64_t end) { tlb_shootdown_kernel(start, end); }

/* ---- PCI ---- */

STATIC_ASSERT(LKPI_OS_RES_IO == PCI_RES_IO && LKPI_OS_RES_MEM == PCI_RES_MEM &&
              LKPI_OS_RES_MEM64 == PCI_RES_MEM64 && LKPI_OS_RES_PREFETCH == PCI_RES_PREFETCH &&
              LKPI_OS_RES_ROM == PCI_RES_ROM, "resource flags as kernel/pci.h");
STATIC_ASSERT(LKPI_OS_INTR_INTX == PCI_INTR_INTX && LKPI_OS_INTR_MSI == PCI_INTR_MSI &&
              LKPI_OS_INTR_MSIX == PCI_INTR_MSIX, "interrupt kinds as kernel/pci.h");

void *lkpi_os_pci_next(void *prev) { return pci_next(prev); }

void lkpi_os_pci_info(void *h, struct lkpi_os_pci_info *i)
{
    struct pci_dev *d = h;
    memset(i, 0, sizeof *i);
    i->vendor = d->vendor;
    i->device = d->device;
    i->subvendor = d->subvendor;
    i->subdevice = d->subdevice;
    i->class_code = (uint32_t)d->class_code << 16 | (uint32_t)d->subclass << 8 | d->prog_if;
    i->revision = d->revision;
    i->bus = d->bus;
    i->slot = d->slot;
    i->func = d->func;
    i->hdr_type = d->hdr_type;
    i->irq_pin = d->irq_pin;
    i->irq_line = d->irq_line;
    i->cfg_size = d->cfg_size;
    for (int r = 0; r < 7; r++) {
        i->res[r].start = d->res[r].start;
        i->res[r].len = d->res[r].len;
        i->res[r].flags = d->res[r].flags;
    }
}

uint32_t lkpi_os_pci_read(void *h, unsigned off, int size)
{
    if (size == 1) return pci_read8(h, (uint16_t)off);
    if (size == 2) return pci_read16(h, (uint16_t)off);
    return pci_read32(h, (uint16_t)off);
}

void lkpi_os_pci_write(void *h, unsigned off, int size, uint32_t v)
{
    if (size == 1) pci_write8(h, (uint16_t)off, (uint8_t)v);
    else if (size == 2) pci_write16(h, (uint16_t)off, (uint16_t)v);
    else pci_write32(h, (uint16_t)off, v);
}

unsigned lkpi_os_pci_find_cap(void *h, unsigned pos, unsigned id) { return pci_find_next_cap(h, (uint8_t)pos, (uint8_t)id); }
unsigned lkpi_os_pci_find_ext_cap(void *h, unsigned pos, unsigned id) { return pci_find_next_ext_cap(h, (uint16_t)pos, (uint16_t)id); }
void lkpi_os_pci_set_decode(void *h, bool io, bool mem) { pci_set_decode(h, io, mem); }
void lkpi_os_pci_set_master(void *h, bool on) { pci_set_master(h, on); }
void lkpi_os_pci_set_intx(void *h, bool on) { pci_set_intx(h, on); }
int lkpi_os_pci_power_state(void *h) { return pci_power_state(h); }
int lkpi_os_pci_set_power_state(void *h, int state) { return pci_set_power_state(h, state); }
int lkpi_os_pci_reset(void *h) { return pci_reset_function(h); }
void lkpi_os_pci_save(void *h) { pci_save_state(h); }
void lkpi_os_pci_restore(void *h) { pci_restore_state(h); }

static bool br_match(const struct pci_driver *drv, struct pci_dev *dev)
{
    const struct lkpi_os_pci_driver *ld = drv->ctx;
    return ld->match(ld->ctx, dev);
}

static int br_probe(struct pci_dev *dev)
{
    const struct lkpi_os_pci_driver *ld = dev->driver->ctx;
    return ld->probe(ld->ctx, dev);
}

static void br_remove(struct pci_dev *dev)
{
    const struct lkpi_os_pci_driver *ld = dev->driver->ctx;
    if (ld->remove) ld->remove(ld->ctx, dev);
}

int lkpi_os_pci_register(struct lkpi_os_pci_driver *ld)
{
    struct pci_driver *drv = kzalloc(sizeof *drv);
    if (!drv) return -ENOMEM;
    drv->name = ld->name;
    drv->match = br_match;
    drv->probe = br_probe;
    drv->remove = br_remove;
    drv->ctx = ld;
    ld->os = drv;
    pci_register_driver(drv);
    return 0;
}

void lkpi_os_pci_unregister(struct lkpi_os_pci_driver *ld)
{
    if (!ld->os) return;
    pci_unregister_driver(ld->os);
    kfree(ld->os);
    ld->os = NULL;
}

int lkpi_os_pci_intr_alloc(void *h, int min, int max, unsigned kinds) { return pci_intr_alloc(h, min, max, kinds); }
int lkpi_os_pci_intr_kind(void *h) { return pci_intr_kind(h); }
int lkpi_os_pci_intr_vector(void *h, int n) { return pci_intr_vector(h, n); }
void lkpi_os_pci_intr_free(void *h) { pci_intr_free(h); }
int lkpi_os_pci_msi_count(void *h, bool msix) { return msix ? pci_msix_count(h) : pci_msi_count(h); }

/* ---- interrupts ---- */

/* An MSI vector's handler takes no answer; the Linux side's does. */
struct vec_hook { lkpi_os_irq_fn fn; void *ctx; };
static struct vec_hook vec_hook[256];

static void vec_dispatch(void *arg)
{
    struct vec_hook *h = arg;
    h->fn(h->ctx);
}

int lkpi_os_irq_attach(unsigned irq, lkpi_os_irq_fn fn, void *ctx, const char *name)
{
    if (irq > 0 && irq < LKPI_OS_IRQ_LINES) return pci_line_request((uint8_t)irq, fn, ctx, name);
    int n;
    struct pci_dev *d = irq < 256 ? pci_intr_owner((int)irq, &n) : NULL;
    if (!d) return -EINVAL;
    vec_hook[irq].fn = fn;
    vec_hook[irq].ctx = ctx;
    return pci_intr_set_handler(d, n, vec_dispatch, &vec_hook[irq], name);
}

void lkpi_os_irq_detach(unsigned irq, lkpi_os_irq_fn fn, void *ctx)
{
    if (irq > 0 && irq < LKPI_OS_IRQ_LINES) {
        pci_line_free((uint8_t)irq, fn, ctx);
        return;
    }
    int n;
    struct pci_dev *d = irq < 256 ? pci_intr_owner((int)irq, &n) : NULL;
    if (d) pci_intr_set_handler(d, n, NULL, NULL, NULL);
}

void lkpi_os_irq_mask(unsigned irq, bool masked)
{
    if (irq > 0 && irq < LKPI_OS_IRQ_LINES) {
        pci_line_mask((uint8_t)irq, masked);
        return;
    }
    int n;
    struct pci_dev *d = irq < 256 ? pci_intr_owner((int)irq, &n) : NULL;
    if (d) pci_intr_mask(d, n, masked);
}

/* ---- user memory ---- */

long lkpi_os_get_user_pages(void *os_mm, uint64_t start, size_t n, bool write, bool pin, struct page **pages)
{
    struct mm *mm = os_mm ? os_mm : current->mm;
    if (!mm) return -EFAULT;
    if (pin && !pages) return -EINVAL;
    if (!n) return 0;
    start = ALIGN_DOWN(start, PAGE_SIZE);
    uint64_t len;
    if (__builtin_mul_overflow((uint64_t)n, PAGE_SIZE, &len) || start + len < start ||
        start + len > USER_TOP)
        return -EFAULT;
    size_t i;
    for (i = 0; i < n; i++) {
        struct page *pg = mm_get_user_page(mm, start + i * PAGE_SIZE, write, NULL);
        if (IS_ERR(pg)) {
            if (i == 0) return PTR_ERR(pg);
            break;
        }
        if (pin) {
            page_pin(pg);
            page_put(pg);       /* the pin is the reference now */
        }
        if (pages) pages[i] = pg;
        else page_put(pg);
    }
    return (long)i;
}

void lkpi_os_unpin_page(struct page *p) { page_unpin(p); }
int lkpi_os_copy_to_user(void *udst, const void *src, size_t n) { return copy_to_user(udst, src, n); }
int lkpi_os_copy_from_user(void *dst, const void *usrc, size_t n) { return copy_from_user(dst, usrc, n); }
int lkpi_os_clear_user(void *udst, size_t n) { return clear_user(udst, n); }

/* ---- for the tests ---- */

void lkpi_os_ktest_mm_use(void *os_mm)
{
    current->mm = os_mm;
    mm_activate(os_mm);
}

void *lkpi_os_ktest_mm_new(void)
{
    struct mm *mm = mm_create();
    if (mm) lkpi_os_ktest_mm_use(mm);
    return mm;
}

void lkpi_os_ktest_mm_put(void *os_mm) { mm_put(os_mm); }
void *lkpi_os_ktest_mm_fork(void *os_mm) { return mm_dup(os_mm); }

int64_t lkpi_os_ktest_mm_map(void *os_mm, uint64_t len, bool writable)
{
    return mm_map(os_mm, 0, len, PROT_READ | (writable ? PROT_WRITE : 0),
                  MAP_PRIVATE | MAP_ANONYMOUS, NULL, 0);
}

int lkpi_os_ktest_mm_unmap(void *os_mm, uint64_t addr, uint64_t len)
{
    struct mm *mm = os_mm;
    mutex_lock(&mm->lock);
    int r = mm_unmap(mm, addr, len);
    mutex_unlock(&mm->lock);
    return r;
}

int lkpi_os_ktest_mm_map_io(void *os_mm, uint64_t addr, uint64_t phys)
{
    struct mm *mm = os_mm;
    uint64_t ps;
    pte_t *e = pt_walk(mm->root, addr, &ps, pt_alloc_page);
    if (!e || ps != PAGE_SIZE || *e) return -EINVAL;
    *e = (phys & PTE_ADDR_MASK) | PTE_P | PTE_U | PTE_W | PTE_SHARED | PTE_NOREF | PTE_CACHE_UC |
         (cpu_features.nx ? PTE_NX : 0);
    mm->rss_pages++;
    return 0;
}

/* ---- address spaces ---- */

/* The Linux view of mm, made the first time it is asked for (in any
 * context, as shadow() above) and let go of when mm goes.  An address
 * space on its way out (no users left) has none. */
struct mm_struct *lkpi_os_mm_of(void *os_mm)
{
    struct mm *mm = os_mm;
    if (!mm || __atomic_load_n(&mm->users, __ATOMIC_ACQUIRE) <= 0) return NULL;
    struct mm_struct *l = __atomic_load_n((struct mm_struct **)&mm->lkpi, __ATOMIC_ACQUIRE);
    if (l) return l;
    l = lkpi_mm_new(mm);
    if (!l) panic("linuxkpi: no memory for an mm_struct");
    void *expect = NULL;
    if (!__atomic_compare_exchange_n(&mm->lkpi, &expect, l, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        lkpi_mm_gone(l);    /* an interrupt made one first */
        l = expect;
    }
    return l;
}

void lkpi_os_mm_gone(struct mm *mm)
{
    struct mm_struct *l = __atomic_exchange_n((struct mm_struct **)&mm->lkpi, NULL, __ATOMIC_ACQ_REL);
    if (l) lkpi_mm_gone(l);
}

bool lkpi_os_mm_get(void *os_mm)
{
    if (!os_mm) return false;
    mm_get(os_mm);
    return true;
}

void lkpi_os_mm_put(void *os_mm) { if (os_mm) mm_put(os_mm); }

/* ---- character devices ---- */

/* f->priv of an open file of one of the linuxkpi's devices. */
struct chr_open {
    void *lfile;                        /* its Linux struct file */
    struct wait_queue pollwq;           /* woken by the Linux wait queues it polls */
};

static int chr_open(struct inode *ino, struct file *f)
{
    struct chr_open *co = kzalloc(sizeof *co);
    if (!co) return -ENOMEM;
    wait_queue_init(&co->pollwq);
    int r = lkpi_chr_open(f, ino, MAJOR(ino->rdev), MINOR(ino->rdev), f->flags, &co->pollwq, &co->lfile);
    if (r) {
        kfree(co);
        return r;
    }
    f->priv = co;
    return 0;
}

static int chr_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct chr_open *co = f->priv;
    lkpi_chr_release(co->lfile);
    kfree(co);
    f->priv = NULL;
    return 0;
}

/* Linux drivers take user pointers: the kernel's own reads (user false)
 * do not reach them. */
static int64_t chr_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    if (!user) return -EINVAL;
    struct chr_open *co = f->priv;
    int64_t p = (int64_t)*pos;
    long r = lkpi_chr_read(co->lfile, buf, len, &p);
    *pos = (uint64_t)p;
    return r;
}

static int64_t chr_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    if (!user) return -EINVAL;
    struct chr_open *co = f->priv;
    int64_t p = (int64_t)*pos;
    long r = lkpi_chr_write(co->lfile, buf, len, &p);
    *pos = (uint64_t)p;
    return r;
}

static int64_t chr_lseek(struct file *f, int64_t off, int whence)
{
    struct chr_open *co = f->priv;
    mutex_lock(&f->pos_lock);
    int64_t p = (int64_t)f->pos;
    int64_t r = lkpi_chr_llseek(co->lfile, &p, off, whence);
    if (r >= 0) f->pos = (uint64_t)p;
    mutex_unlock(&f->pos_lock);
    return r;
}

static int64_t chr_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    struct chr_open *co = f->priv;
    bool compat = current->mm && current->mm->ia32;     /* an i386 program: compat_ioctl */
    return lkpi_chr_ioctl(co->lfile, cmd, arg, compat);
}

static uint32_t chr_poll(struct file *f, struct poll_table *pt)
{
    struct chr_open *co = f->priv;
    poll_wait(pt, &co->pollwq);         /* first: a wake-up after the check is not lost */
    return lkpi_chr_poll(co->lfile, pt != NULL);
}

static int chr_mmap(struct file *f, struct vma *v)
{
    struct chr_open *co = f->priv;
    return lkpi_chr_mmap(co->lfile, v);
}

static const struct file_ops chr_fops = {
    .open = chr_open, .release = chr_release, .read = chr_read, .write = chr_write,
    .lseek = chr_lseek, .ioctl = chr_ioctl, .poll = chr_poll, .mmap = chr_mmap,
};

int lkpi_os_chrdev_register(unsigned major, const char *name)
{
    return chrdev_register(major, name, &chr_fops);
}

void lkpi_os_chrdev_unregister(unsigned major) { chrdev_unregister(major, &chr_fops); }

int lkpi_os_chrdev_free_major(void)
{
    for (unsigned m = 254; m >= 234; m--)
        if (!chrdev_name(m)) return (int)m;
    return -EBUSY;
}

int lkpi_os_devnode_add(const char *name, unsigned mode, unsigned major, unsigned minor)
{
    if (major > 255 || minor > 255) return -EINVAL;
    if (!*name || strstr(name, "..") || name[0] == '/' || strlen(name) > NAME_MAX) return -EINVAL;
    /* the directories on the way, as udev makes them */
    char path[NAME_MAX + 8];
    snprintf(path, sizeof path, "/dev/%s", name);
    for (char *s = path + 5; (s = strchr(s, '/')); s++) {
        *s = 0;
        int r = vfs_mkdir_at(vfs_root(), path, 0755);
        *s = '/';
        if (r && r != -EEXIST) return r;
    }
    return devfs_add(name, S_IFCHR | (mode & 07777), MKDEV(major, minor));
}

void lkpi_os_devnode_owner(const char *name, unsigned uid, unsigned gid)
{
    char path[NAME_MAX + 8];
    snprintf(path, sizeof path, "dev/%s", name);      /* from the first root, as devfs_set_owner */
    struct dentry *d;
    if (vfs_lookup_at(vfs_root(), path, LOOKUP_NOPERM, &d, NULL)) return;
    d->inode->uid = uid;
    d->inode->gid = gid;
    dput(d);
}

void lkpi_os_devnode_remove(const char *name)
{
    char path[NAME_MAX + 8];
    snprintf(path, sizeof path, "/dev/%s", name);
    vfs_unlink_at(vfs_root(), path, false);
}

void lkpi_os_file_get(void *os_file) { file_get(os_file); }
void lkpi_os_file_put(void *os_file) { file_put(os_file); }

void *lkpi_os_fget(int fd)
{
    struct file *f = fd_get(fd);
    if (!f) return NULL;
    if (f->fops != &chr_fops || !f->priv) {
        file_put(f);
        return NULL;
    }
    return ((struct chr_open *)f->priv)->lfile;     /* the reference stays */
}

/* What sits in a reserved descriptor until it is filled. */
static const struct file_ops fd_placeholder_fops = { 0 };

int lkpi_os_fd_reserve(bool cloexec)
{
    if (!current->files) return -EMFILE;
    struct file *f = anon_file_new("[lkpi-fd]", &fd_placeholder_fops, NULL, O_RDONLY);
    if (IS_ERR(f)) return (int)PTR_ERR(f);
    int fd = fd_install(current->files, f, 0, cloexec);
    if (fd < 0) file_put(f);
    return fd;
}

void lkpi_os_fd_fill(int fd, void *os_file)
{
    if (!current->files) { file_put(os_file); return; }
    fd_replace(current->files, fd, &fd_placeholder_fops, os_file);
}

void lkpi_os_fd_unreserve(int fd)
{
    struct file *f = fd_get(fd);
    if (!f) return;
    bool ours = f->fops == &fd_placeholder_fops;
    file_put(f);
    if (ours) fd_close(current->files, fd);
}

void lkpi_os_poll_wake(void *os_pollwq) { wake_up(os_pollwq); }

/* ---- mappings ---- */

static int br_vma_fault(struct vma *v, uint64_t addr, bool write)
{
    return lkpi_vma_fault(v->ops_priv, addr, write);
}

static int br_vma_open(struct vma *nv, struct vma *from)
{
    void *l = NULL;
    int r = lkpi_vma_open(from->ops_priv, nv, &l);
    if (r) return r;
    nv->ops_priv = l;
    return 0;
}

static void br_vma_close(struct vma *v) { lkpi_vma_close(v->ops_priv); }

static const struct vma_ops br_vma_ops = { .fault = br_vma_fault, .open = br_vma_open, .close = br_vma_close };

void lkpi_os_vma_info(void *os_vma, struct lkpi_os_vma_info *i)
{
    struct vma *v = os_vma;
    i->start = v->start;
    i->end = v->end;
    i->pgoff = v->pgoff >> PAGE_SHIFT;
    i->read = v->prot & PROT_READ;
    i->write = v->prot & PROT_WRITE;
    i->exec = v->prot & PROT_EXEC;
    i->shared = v->flags & VM_MAYSHARE;
    i->os_mm = v->mm;
}

void lkpi_os_vma_attach(void *os_vma, void *lvma, unsigned flags)
{
    struct vma *v = os_vma;
    v->ops = &br_vma_ops;
    v->ops_priv = lvma;
    if ((flags & LKPI_OS_VMA_NOWRITE) && (v->prot & PROT_WRITE))
        mm_protect(v->mm, v->start, v->end - v->start, v->prot & ~PROT_WRITE);  /* the frames it put in too */
    if (flags & LKPI_OS_VMA_NOMAYWRITE) v->flags |= VM_NOMAYWRITE;
    if (flags & LKPI_OS_VMA_IO) v->flags |= VM_IO;
    if (flags & LKPI_OS_VMA_DONTCOPY) v->flags |= VM_DONTCOPY;
}

int lkpi_os_vma_insert(void *os_vma, uint64_t addr, struct page *page, uint64_t phys, uint64_t prot)
{
    /* Linux's x86 PAT layout is Ditto's (0 WB, 1 WC, 2 UC-, 3 UC); the
     * upper four entries (the PAT bit) are not, and become UC. */
    uint64_t cache = prot & (PTE_PWT | PTE_PCD);
    if (prot & PTE_PAT) cache = PTE_CACHE_UC;
    return vma_insert_frame(os_vma, addr, page, phys, cache, !(prot & PTE_W));
}

void lkpi_os_vma_zap(void *os_vma, uint64_t start, uint64_t end) { vma_zap(os_vma, start, end); }

void *lkpi_os_vma_find(void *os_mm, uint64_t addr, struct lkpi_os_vma_info *i, void **lvma)
{
    struct mm *mm = os_mm;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &mm->vmas) {
        struct vma *v = deck_entry(pos, struct vma, node);
        if (v->end <= addr) continue;
        lkpi_os_vma_info(v, i);
        *lvma = v->ops == &br_vma_ops ? v->ops_priv : NULL;
        return v;
    }
    return NULL;
}

/* ---- files and mappings for the tests ---- */

void *lkpi_os_ktest_open(const char *path, unsigned flags, int *err)
{
    struct file *f = NULL;
    *err = vfs_open(path, flags, 0, &f);
    return *err ? NULL : f;
}

int lkpi_os_ktest_stat(const char *path, unsigned *mode, unsigned *uid, unsigned *gid, unsigned *major,
                       unsigned *minor)
{
    struct dentry *d;
    int r = vfs_lookup(path, 0, &d);
    if (r) return r;
    *mode = d->inode->mode;
    *uid = d->inode->uid;
    *gid = d->inode->gid;
    *major = MAJOR(d->inode->rdev);
    *minor = MINOR(d->inode->rdev);
    dput(d);
    return 0;
}

void lkpi_os_ktest_close(void *os_file) { file_put(os_file); }
long lkpi_os_ktest_read(void *os_file, void *ubuf, size_t len) { return vfs_read(os_file, ubuf, len, true); }
long lkpi_os_ktest_write(void *os_file, const void *ubuf, size_t len) { return vfs_write(os_file, ubuf, len, true); }
int64_t lkpi_os_ktest_lseek(void *os_file, int64_t off, int whence) { return vfs_lseek(os_file, off, whence); }

long lkpi_os_ktest_ioctl(void *os_file, unsigned cmd, unsigned long arg)
{
    struct file *f = os_file;
    return f->fops && f->fops->ioctl ? f->fops->ioctl(f, cmd, arg) : -ENOTTY;
}

struct ktest_poll { struct wait_queue *wq; };

static void ktest_poll_add(struct poll_table *pt, struct wait_queue *wq)
{
    ((struct ktest_poll *)pt->priv)->wq = wq;
}

unsigned lkpi_os_ktest_poll(void *os_file, unsigned want, unsigned ms)
{
    struct file *f = os_file;
    struct ktest_poll kp = { NULL };
    struct poll_table pt = { ktest_poll_add, &kp };
    uint32_t m = f->fops->poll(f, &pt);
    uint64_t end = clock_monotonic_ns() + (uint64_t)ms * 1000000;
    while (!(m & want) && kp.wq && clock_monotonic_ns() < end) {
        prepare_to_wait(kp.wq, TASK_SLEEPING);
        m = f->fops->poll(f, NULL);
        if (!(m & want)) schedule_until_ns(end);
        finish_wait(kp.wq);
        m = f->fops->poll(f, NULL);
    }
    return m;
}

int64_t lkpi_os_ktest_mm_map_file(void *os_mm, void *os_file, uint64_t len, bool write, bool shared, uint64_t off)
{
    struct mm *mm = os_mm;
    mutex_lock(&mm->lock);
    int64_t r = mm_map(mm, 0, len, PROT_READ | (write ? PROT_WRITE : 0), shared ? MAP_SHARED : MAP_PRIVATE,
                       os_file, off);
    mutex_unlock(&mm->lock);
    return r;
}

int lkpi_os_ktest_fault(void *os_mm, uint64_t addr, bool write)
{
    struct mm *mm = os_mm;
    mutex_lock(&mm->lock);
    int r = mm_fault(mm, addr, write, false);
    mutex_unlock(&mm->lock);
    return r;
}

uint64_t lkpi_os_ktest_pte(void *os_mm, uint64_t addr)
{
    struct mm *mm = os_mm;
    uint64_t ps;
    pte_t *e = pt_walk(mm->root, ALIGN_DOWN(addr, PAGE_SIZE), &ps, NULL);
    return e && ps == PAGE_SIZE ? *e : 0;
}

int lkpi_os_fd_close(int fd) { return current->files ? fd_close(current->files, fd) : -EBADF; }

bool lkpi_os_capable(int cap) { (void)cap; return capable(); }

/* ---- step 5: descriptors, kernel files, /proc, firmware tables ---- */

#include <kernel/procdyn.h>
#include <kernel/efi.h>
#include <kernel/multiboot.h>
#include <kernel/proc.h>

int lkpi_os_iterate_fd(void *os_files, unsigned n, int (*fn)(const void *p, void *lfile, unsigned fd), const void *p)
{
    struct files *fs = os_files;
    if (!fs) return 0;
    int r = 0;
    spin_lock(&fs->lock);
    for (int fd = (int)n; fd < fs->count && !r; fd++) {
        struct file *f = fs->fd[fd];
        if (f && f->fops == &chr_fops && f->priv)
            r = fn(p, ((struct chr_open *)f->priv)->lfile, (unsigned)fd);
    }
    spin_unlock(&fs->lock);
    return r;
}

int lkpi_os_kfile_open(const char *path, int flags, unsigned mode, void **os_file)
{
    struct file *f = NULL;
    int r = vfs_open(path, (uint32_t)flags, mode, &f);
    if (r) return r;
    *os_file = f;
    return 0;
}

void lkpi_os_kfile_close(void *os_file) { if (os_file) file_put(os_file); }

long lkpi_os_kfile_read(void *os_file, void *buf, size_t len, int64_t pos)
{
    if (pos < 0) return -EINVAL;
    return (long)vfs_pread(os_file, buf, len, (uint64_t)pos, false);
}

long lkpi_os_kfile_write(void *os_file, const void *buf, size_t len, int64_t pos)
{
    if (pos < 0) return -EINVAL;
    return (long)vfs_pwrite(os_file, buf, len, (uint64_t)pos, false);
}

int64_t lkpi_os_kfile_size(void *os_file)
{
    struct file *f = os_file;
    return f && f->inode ? (int64_t)f->inode->size : -EBADF;
}

int lkpi_os_proc_add(int parent, const char *name, bool dir, unsigned perm, lkpi_os_proc_show_fn show, void *ctx)
{
    return proc_dyn_add(parent, name, dir, perm, show, ctx);
}

void lkpi_os_proc_remove(int id) { proc_dyn_remove(id); }

bool lkpi_os_efi_boot(void) { return efi_runtime(); }

void lkpi_os_cred_ids(unsigned ids[8])
{
    const struct cred *c = caller_cred();
    unsigned v[8] = { 0 };
    if (c) {
        v[0] = c->uid; v[1] = c->gid; v[2] = c->suid; v[3] = c->sgid;
        v[4] = c->euid; v[5] = c->egid; v[6] = c->fsuid; v[7] = c->fsgid;
    }
    memcpy(ids, v, sizeof v);
}

uint64_t lkpi_os_free_page_count(void)
{
    struct pmm_stats s;
    pmm_get_stats(&s);
    return s.free_pages;
}

/* SMBIOS: the legacy entry point in 0xF0000-0xFFFFF ("_SM3_" for 3.x, else
 * "_SM_"), its structure table, and from it the strings of types 0 (BIOS),
 * 1 (system), 2 (board) and the chassis type (3) as a number.  Read once.
 * A machine that boots only through UEFI publishes the entry point in the
 * EFI configuration table instead, which Ditto does not keep yet: there
 * every field is NULL. */
#define DMI_FIELDS 24
static char *dmi_str[DMI_FIELDS];
static bool dmi_done;
static spinlock_t dmi_lock = SPINLOCK_INIT("lkpi-dmi");

static const char *smbios_string(const uint8_t *s, const uint8_t *end, unsigned n)
{
    const uint8_t *p = s + s[1];
    if (!n) return NULL;
    for (unsigned i = 1; p < end && *p; i++) {
        const uint8_t *q = p;
        while (q < end && *q) q++;
        if (q >= end) return NULL;
        if (i == n) return (const char *)p;
        p = q + 1;
    }
    return NULL;
}

static void dmi_keep(int field, const char *s)
{
    if (!s || field <= 0 || field >= DMI_FIELDS || dmi_str[field]) return;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') n--;
    char *c = kmalloc(n + 1);
    if (!c) return;
    memcpy(c, s, n);
    c[n] = 0;
    dmi_str[field] = c;
}

static void dmi_scan(void)
{
    const uint8_t *base = phys_to_virt(0xF0000);
    uint64_t table = 0, len = 0;
    for (unsigned off = 0; off + 32 <= 0x10000; off += 16) {
        const uint8_t *e = base + off;
        if (!memcmp(e, "_SM3_", 5) && e[6] >= 0x18) {
            len = *(const uint32_t *)(e + 12);
            table = *(const uint64_t *)(e + 16);
            break;
        }
        if (!memcmp(e, "_SM_", 4) && !memcmp(e + 16, "_DMI_", 5)) {
            len = *(const uint16_t *)(e + 22);
            table = *(const uint32_t *)(e + 24);
            break;
        }
    }
    if (!table || !len || len > (1u << 20) || table + len > (4ULL << 30)) return;
    const uint8_t *p = phys_to_virt(table);     /* firmware tables lie in the direct map */
    const uint8_t *end = p + len;
    /* The fields as linux/dmi.h numbers them. */
    while (p + 4 <= end && p[1] >= 4 && p + p[1] <= end) {
        unsigned type = p[0], slen = p[1];
        if (type == 127) break;
        if (type == 0 && slen >= 9) {
            dmi_keep(1, smbios_string(p, end, p[4]));
            dmi_keep(2, smbios_string(p, end, p[5]));
            dmi_keep(3, smbios_string(p, end, p[8]));
        } else if (type == 1 && slen >= 8) {
            dmi_keep(6, smbios_string(p, end, p[4]));
            dmi_keep(7, smbios_string(p, end, p[5]));
            dmi_keep(8, smbios_string(p, end, p[6]));
            if (slen >= 0x1b) {
                dmi_keep(11, smbios_string(p, end, p[0x19]));
                dmi_keep(12, smbios_string(p, end, p[0x1a]));
            }
        } else if (type == 2 && slen >= 8) {
            dmi_keep(13, smbios_string(p, end, p[4]));
            dmi_keep(14, smbios_string(p, end, p[5]));
            dmi_keep(15, smbios_string(p, end, p[6]));
        } else if (type == 3 && slen >= 6) {
            char t[8];
            snprintf(t, sizeof t, "%u", p[5] & 0x7f);
            dmi_keep(18, smbios_string(p, end, p[4]));
            dmi_keep(19, t);
            dmi_keep(20, smbios_string(p, end, p[6]));
        }
        /* next structure: past the formatted part and its strings (two NULs) */
        const uint8_t *q = p + slen;
        while (q + 1 < end && (q[0] || q[1])) q++;
        p = q + 2;
    }
}

const char *lkpi_os_dmi_string(int field)
{
    spin_lock(&dmi_lock);
    if (!dmi_done) { dmi_done = true; dmi_scan(); }
    spin_unlock(&dmi_lock);
    return field > 0 && field < DMI_FIELDS ? dmi_str[field] : NULL;
}

/* ---- Linux drivers linked into the kernel ----
 * The NVIDIA kernel (make kernel NVIDIA=1, docs/nvidia.md step 5) links
 * kernel/linux/nvidia/start.c, whose lkpi_nvidia_boot runs NVIDIA's
 * module init; the default kernel has no such symbol and does nothing.
 * nvidia.off on the command line skips it. */
extern int lkpi_nvidia_boot(void) __attribute__((weak));

int lkpi_testdev_boot(void);           /* kernel/linux/test/lkpi_testdev.c */

void lkpi_drivers_init(void)
{
    /* make check-pci's user-space test of a driver's mapping */
    if (boot_cmdline_has("lkpi_testdev")) lkpi_testdev_boot();
    if (!lkpi_nvidia_boot) return;
    if (boot_cmdline_has("nvidia.off")) {
        printk("nvidia: skipped (nvidia.off)\n");
        return;
    }
    lkpi_nvidia_boot();
}

const char *lkpi_os_cmdline(void) { return boot_info.cmdline; }
