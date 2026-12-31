/*
 * lkpi/os.h: the bridge between the Linux world and Ditto.
 *
 * The linuxkpi (kernel/linux/) lets Linux kernel code, NVIDIA's glue
 * first, build against Linux-shaped headers (include/linux/...) on top of
 * Ditto's own primitives.  Linux and Ditto use many of the same names for
 * different things (kmalloc takes gfp flags in one and not the other,
 * alloc_pages takes its arguments the other way round, struct mutex and
 * wait_event differ), so the two never meet in one file:
 *
 *   - Linux-world files (the kernel/linux/ files but bridge.c, the tests in
 *     kernel/linux/test/, and NVIDIA's sources) include only
 *     kernel/linux/include.  Every function they define with external
 *     linkage is named lkpi_*; the Linux names are static inline wrappers
 *     or macros, so nothing can clash with a Ditto symbol at link time
 *     (`make check-linuxkpi` checks this).
 *   - bridge.c includes only Ditto's headers and implements the lkpi_os_*
 *     functions below, the one way into Ditto.
 *
 * Objects the Linux world embeds whose real layout is Ditto's (a ktimer,
 * an hrtimer) are opaque storage here; bridge.c checks the sizes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LKPI_OS_H
#define LKPI_OS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

struct page;            /* Ditto's struct page; opaque to the Linux world */
#include "task.h"          /* struct task_struct: the Linux view of a Ditto task */

/* ---- log ---- */
int lkpi_os_vprintk(const char *fmt, va_list ap);
__attribute__((noreturn)) void lkpi_os_panic(const char *msg, const char *file, int line);
void lkpi_os_dump_stack(void);

/* ---- memory ---- */
#define LKPI_OS_ZERO  1u        /* clear the memory */
#define LKPI_OS_DMA32 2u        /* below 4 GiB */
void *lkpi_os_kmalloc(size_t size);
void *lkpi_os_krealloc(void *p, size_t size);
void lkpi_os_kfree(void *p);
size_t lkpi_os_ksize(const void *p);
void *lkpi_os_vmalloc(size_t size);             /* zeroed */
void lkpi_os_vfree(void *p);
bool lkpi_os_is_vmalloc_addr(const void *p);
struct page *lkpi_os_vmalloc_to_page(const void *p);
struct page *lkpi_os_alloc_pages(unsigned order, unsigned flags);
/* Wholly below the physical address limit (a DMA mask + 1). */
struct page *lkpi_os_alloc_pages_below(unsigned order, unsigned flags, uint64_t limit);
void lkpi_os_free_pages(struct page *p, unsigned order);
void *lkpi_os_page_address(const struct page *p);
uint64_t lkpi_os_page_to_phys(const struct page *p);
struct page *lkpi_os_phys_to_page(uint64_t pa);
void lkpi_os_page_get(struct page *p);
void lkpi_os_page_put(struct page *p);
int lkpi_os_page_count(const struct page *p);
uint64_t lkpi_os_virt_to_phys(const void *va);
void *lkpi_os_phys_to_virt(uint64_t pa);
uint64_t lkpi_os_total_pages(void);

/* ---- tasks and sleeping ---- */
/* Linux task states, as the Linux world passes them. */
#define LKPI_TASK_RUNNING         0
#define LKPI_TASK_INTERRUPTIBLE   1
#define LKPI_TASK_UNINTERRUPTIBLE 2
struct task_struct *lkpi_os_current(void);
void lkpi_os_set_state(int linux_state);
void lkpi_os_schedule(void);
/* Sleep in the state set before; returns the ticks left (0: timed out). */
long lkpi_os_schedule_timeout(long ticks);
/* As above to a CLOCK_MONOTONIC time; true once it has come. */
bool lkpi_os_schedule_until_ns(uint64_t deadline_ns);
/* Wake t if it sleeps interruptibly (or, with uninterruptible, in either
 * state); returns true if it was asleep. */
bool lkpi_os_wake(struct task_struct *t, bool uninterruptible);
bool lkpi_os_signal_pending(struct task_struct *t);
void lkpi_os_yield(void);
void lkpi_os_cond_resched(void);
void lkpi_os_msleep(uint64_t ms);
void lkpi_os_udelay(uint64_t us);
void lkpi_os_ndelay(uint64_t ns);
int lkpi_os_task_pid(struct task_struct *t);
const char *lkpi_os_task_comm(struct task_struct *t);
void lkpi_os_task_get(struct task_struct *t);
void lkpi_os_task_put(struct task_struct *t);
unsigned lkpi_os_cpu_id(void);
unsigned lkpi_os_cpu_count(void);

/* Kernel threads: fn(arg) runs in a new Ditto kernel thread, which ends
 * when fn returns.  The thread is created asleep; lkpi_os_thread_start()
 * runs it.  lkpi_os_thread_arg() is the arg of the current thread if it
 * is one of these, else NULL. */
struct task_struct *lkpi_os_thread_create(void (*fn)(void *), void *arg, const char *name);
void lkpi_os_thread_start(struct task_struct *t);
void *lkpi_os_thread_arg(struct task_struct *t, void (*fn)(void *));

/* ---- time ---- */
extern volatile unsigned long jiffies;          /* Ditto's tick count */
uint64_t lkpi_os_monotonic_ns(void);
int64_t lkpi_os_realtime_ns(void);
unsigned lkpi_os_hz(void);

/* ---- timers (Ditto ktimer and hrtimer; callbacks in interrupt context) ---- */
struct lkpi_os_timer { unsigned long opaque[8]; };
void lkpi_os_timer_init(struct lkpi_os_timer *t, void (*fn)(void *), void *arg);
void lkpi_os_timer_arm(struct lkpi_os_timer *t, uint64_t ticks);
bool lkpi_os_timer_cancel(struct lkpi_os_timer *t);
struct lkpi_os_hrtimer { unsigned long opaque[6]; };
void lkpi_os_hrtimer_init(struct lkpi_os_hrtimer *t, void (*fn)(void *), void *arg);
void lkpi_os_hrtimer_arm(struct lkpi_os_hrtimer *t, uint64_t expires_ns);
bool lkpi_os_hrtimer_cancel(struct lkpi_os_hrtimer *t);

/* ---- randomness (Ditto's ChaCha20 generator) ---- */
void lkpi_os_get_random_bytes(void *buf, size_t len);

/* ---- device memory ---- */
#define LKPI_OS_UC 0            /* uncached */
#define LKPI_OS_WC 1            /* write-combining */
#define LKPI_OS_WB 2            /* write-back */
void *lkpi_os_ioremap(uint64_t pa, size_t size, int cache);
/* The cache mode of direct-map memory: nruns runs of run_pages pages
 * starting at va[i], to LKPI_OS_UC/WC/WB; 0 or -errno. */
int lkpi_os_set_cache(void *const *va, size_t nruns, size_t run_pages, int cache);
/* The PAT memory type of the kernel mapping of va (0 UC, 1 WC, 4 WT,
 * 5 WP, 6 WB, 7 UC-), and its page-table entry in *pte; -1 unmapped. */
int lkpi_os_cache_type(const void *va, uint64_t *pte);
/* Frames into one virtual range; prot is x86 page-table bits (a Linux
 * pgprot_t).  NULL on failure. */
void *lkpi_os_vmap(const uint64_t *frames, size_t n, uint64_t prot);
void lkpi_os_vunmap(void *p);
void lkpi_os_clflush(const void *va, size_t len);
void lkpi_os_flush_tlb_kernel(uint64_t start, uint64_t end);

/* ---- PCI (Ditto's struct pci_dev, opaque here: a "handle") ---- */
struct lkpi_os_pci_info {
    uint16_t vendor, device, subvendor, subdevice;
    uint32_t class_code;                /* base << 16 | sub << 8 | prog-if */
    uint8_t revision, bus, slot, func, hdr_type, irq_pin, irq_line;
    uint16_t cfg_size;
    struct { uint64_t start, len; uint32_t flags; } res[7];  /* LKPI_OS_RES_* */
};
#define LKPI_OS_RES_IO       0x01
#define LKPI_OS_RES_MEM      0x02
#define LKPI_OS_RES_MEM64    0x04
#define LKPI_OS_RES_PREFETCH 0x08
#define LKPI_OS_RES_ROM      0x10
void *lkpi_os_pci_next(void *prev);     /* every function, from NULL */
void lkpi_os_pci_info(void *h, struct lkpi_os_pci_info *info);
uint32_t lkpi_os_pci_read(void *h, unsigned off, int size);
void lkpi_os_pci_write(void *h, unsigned off, int size, uint32_t v);
unsigned lkpi_os_pci_find_cap(void *h, unsigned pos, unsigned id);
unsigned lkpi_os_pci_find_ext_cap(void *h, unsigned pos, unsigned id);
void lkpi_os_pci_set_decode(void *h, bool io, bool mem);
void lkpi_os_pci_set_master(void *h, bool on);
void lkpi_os_pci_set_intx(void *h, bool on);
int lkpi_os_pci_power_state(void *h);
int lkpi_os_pci_set_power_state(void *h, int state);
int lkpi_os_pci_reset(void *h);         /* FLR; -ENOTTY without it */
void lkpi_os_pci_save(void *h);
void lkpi_os_pci_restore(void *h);
/* A driver: match and probe run in pci_register_driver's caller. */
struct lkpi_os_pci_driver {
    const char *name;
    bool (*match)(void *ctx, void *h);
    int (*probe)(void *ctx, void *h);
    void (*remove)(void *ctx, void *h);
    void *ctx;
    void *os;                           /* Ditto's struct pci_driver */
};
int lkpi_os_pci_register(struct lkpi_os_pci_driver *drv);
void lkpi_os_pci_unregister(struct lkpi_os_pci_driver *drv);
/* MSI and MSI-X: kinds as LKPI_OS_INTR_*; returns messages or -errno. */
#define LKPI_OS_INTR_INTX 1
#define LKPI_OS_INTR_MSI  2
#define LKPI_OS_INTR_MSIX 4
int lkpi_os_pci_intr_alloc(void *h, int min, int max, unsigned kinds);
int lkpi_os_pci_intr_kind(void *h);
int lkpi_os_pci_intr_vector(void *h, int n);
void lkpi_os_pci_intr_free(void *h);
int lkpi_os_pci_msi_count(void *h, bool msix);

/* ---- interrupts: numbers 1-15 are INTx lines, 0x30-0xEF MSI vectors ---- */
#define LKPI_OS_IRQ_LINES 16
typedef bool (*lkpi_os_irq_fn)(void *ctx);  /* true: it was ours */
int lkpi_os_irq_attach(unsigned irq, lkpi_os_irq_fn fn, void *ctx, const char *name);
void lkpi_os_irq_detach(unsigned irq, lkpi_os_irq_fn fn, void *ctx);
void lkpi_os_irq_mask(unsigned irq, bool masked);

/* ---- user memory ---- */
/* Fault in and take n pages of an address space from start (NULL: the
 * current task's), writable if write; with pin, as pins (page_pin).
 * pages may be NULL without pin.  The count taken (short at a hole), or
 * -errno if not even the first: -EFAULT for no mapping, no permission
 * or device memory (no struct page). */
long lkpi_os_get_user_pages(void *os_mm, uint64_t start, size_t n, bool write, bool pin, struct page **pages);
void lkpi_os_unpin_page(struct page *p);
/* 0, or -EFAULT (nothing is copied past a bad address). */
int lkpi_os_copy_to_user(void *udst, const void *src, size_t n);
int lkpi_os_copy_from_user(void *dst, const void *usrc, size_t n);
int lkpi_os_clear_user(void *udst, size_t n);

/* ---- for the tests: address spaces without a process ---- */
void *lkpi_os_ktest_mm_new(void);                       /* and use it */
void lkpi_os_ktest_mm_use(void *os_mm);                 /* NULL: none */
void lkpi_os_ktest_mm_put(void *os_mm);
void *lkpi_os_ktest_mm_fork(void *os_mm);
int64_t lkpi_os_ktest_mm_map(void *os_mm, uint64_t len, bool writable);
int lkpi_os_ktest_mm_unmap(void *os_mm, uint64_t addr, uint64_t len);
/* Device memory at addr (not yet touched), as remap_pfn_range would. */
int lkpi_os_ktest_mm_map_io(void *os_mm, uint64_t addr, uint64_t phys);

/* ---- strings (Ditto's formatter) ---- */
int lkpi_os_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

#endif
