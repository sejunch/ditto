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

struct task_struct *lkpi_os_current(void) { return shadow(current); }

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
