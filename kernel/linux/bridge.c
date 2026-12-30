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
#include <kernel/mm.h>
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
