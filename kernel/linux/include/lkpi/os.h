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
uint64_t lkpi_os_free_page_count(void);     /* free pages now */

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
bool lkpi_os_capable(int cap);           /* the current task: Ditto's root has them all */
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

/* ---- address spaces: struct mm_struct (linux/mm_types.h) ---- */
/* The Linux view of a Ditto address space, made on first use and kept
 * until the address space goes (lkpi_mm_gone below); NULL for NULL. */
struct mm_struct;
struct mm_struct *lkpi_os_mm_of(void *os_mm);
/* mmget_not_zero/mmput: references to the address space itself. */
bool lkpi_os_mm_get(void *os_mm);
void lkpi_os_mm_put(void *os_mm);

/* ---- character devices and their files ---- */
/* Ditto's character device major (0-255) goes to the Linux side's
 * lkpi_chr_* below; minors are 0-255 (Ditto's device numbers). */
int lkpi_os_chrdev_register(unsigned major, const char *name);
void lkpi_os_chrdev_unregister(unsigned major);
/* A free major from the top of the dynamic range down (Linux's
 * 234-254), or -EBUSY. */
int lkpi_os_chrdev_free_major(void);
/* /dev/NAME as a character device node; mode the permission bits.  NAME
 * may hold directories (made 0755 when missing).  -EEXIST when there is
 * one. */
int lkpi_os_devnode_add(const char *name, unsigned mode, unsigned major, unsigned minor);
/* Its owner. */
void lkpi_os_devnode_owner(const char *name, unsigned uid, unsigned gid);
void lkpi_os_devnode_remove(const char *name);
/* References to a Ditto open file (the os_file of lkpi_chr_open). */
void lkpi_os_file_get(void *os_file);
void lkpi_os_file_put(void *os_file);
/* The Linux struct file behind descriptor fd of the current task, with a
 * reference (lkpi_os_file_put), or NULL: no such descriptor, or a file
 * that is not one of the linuxkpi's devices. */
void *lkpi_os_fget(int fd);
/* Descriptors: reserve one (a placeholder file sits in the slot), fill
 * the reservation with an open file (taking over its reference), or give
 * it back unused.  -errno from reserve. */
int lkpi_os_fd_reserve(bool cloexec);
void lkpi_os_fd_fill(int fd, void *os_file);
void lkpi_os_fd_unreserve(int fd);
int lkpi_os_fd_close(int fd);             /* close(2): 0 or -EBADF */
/* Call fn(p, lfile, fd) for each linuxkpi device file of the table os_files
 * from descriptor n on, until it returns non-zero (that value), under the
 * table's lock; 0 when none did. */
int lkpi_os_iterate_fd(void *os_files, unsigned n, int (*fn)(const void *p, void *lfile, unsigned fd), const void *p);

/* ---- files the kernel opens (filp_open, request_firmware) ---- */
int lkpi_os_kfile_open(const char *path, int flags, unsigned mode, void **os_file);
void lkpi_os_kfile_close(void *os_file);
long lkpi_os_kfile_read(void *os_file, void *buf, size_t len, int64_t pos);
long lkpi_os_kfile_write(void *os_file, const void *buf, size_t len, int64_t pos);
int64_t lkpi_os_kfile_size(void *os_file);

/* ---- /proc entries (the kernel's dynamic entries, kernel/fs/proc) ----
 * parent -1 is /proc itself.  show writes the text with put(out, ...).
 * Returns the entry's id or -errno; removing one removes its children. */
typedef int (*lkpi_os_proc_show_fn)(void *ctx, void (*put)(void *out, const void *data, size_t n), void *out);
int lkpi_os_proc_add(int parent, const char *name, bool dir, unsigned perm, lkpi_os_proc_show_fn show, void *ctx);
void lkpi_os_proc_remove(int id);

/* ---- firmware tables ---- */
/* An SMBIOS string (LKPI_DMI_* of linux/dmi.h), or NULL. */
const char *lkpi_os_dmi_string(int field);
bool lkpi_os_efi_boot(void);              /* booted through UEFI */
const char *lkpi_os_cmdline(void);       /* the kernel command line */
/* Ids of the current task: uid gid suid sgid euid egid fsuid fsgid. */
void lkpi_os_cred_ids(unsigned ids[8]);
/* Wake whoever polls the file (the os_pollwq of lkpi_chr_open). */
void lkpi_os_poll_wake(void *os_pollwq);

/* The Linux side's file operations, which the bridge calls for Ditto.
 * lfile is the Linux struct file that lkpi_chr_open made. */
int lkpi_chr_open(void *os_file, void *os_inode, unsigned major, unsigned minor, unsigned flags,
                  void *os_pollwq, void **lfile);
void lkpi_chr_release(void *lfile);
long lkpi_chr_read(void *lfile, void *ubuf, size_t len, int64_t *pos);
long lkpi_chr_write(void *lfile, const void *ubuf, size_t len, int64_t *pos);
int64_t lkpi_chr_llseek(void *lfile, int64_t *pos, int64_t off, int whence);
long lkpi_chr_ioctl(void *lfile, unsigned cmd, unsigned long arg, bool compat);
unsigned lkpi_chr_poll(void *lfile, bool wait);
int lkpi_chr_mmap(void *lfile, void *os_vma);

/* ---- mappings: struct vm_area_struct over a Ditto VMA ---- */
struct lkpi_os_vma_info {
    uint64_t start, end;                /* [start, end) */
    uint64_t pgoff;                     /* in pages */
    bool read, write, exec, shared;     /* shared: MAP_SHARED */
    void *os_mm;
};
void lkpi_os_vma_info(void *os_vma, struct lkpi_os_vma_info *i);
/* After the driver's mmap: the VMA's faults and its copies and end go to
 * lkpi_vma_* with lvma; flags LKPI_OS_VMA_* as the driver left vm_flags. */
#define LKPI_OS_VMA_NOWRITE    1u       /* VM_WRITE cleared */
#define LKPI_OS_VMA_NOMAYWRITE 2u       /* VM_MAYWRITE cleared */
#define LKPI_OS_VMA_IO         4u       /* VM_IO or VM_PFNMAP: no get_user_pages */
#define LKPI_OS_VMA_DONTCOPY   8u       /* VM_DONTCOPY: not in a fork's child */
void lkpi_os_vma_attach(void *os_vma, void *lvma, unsigned flags);
/* vma_insert_frame (kernel/include/kernel/vm.h): prot is the Linux
 * pgprot (its cache bits and _PAGE_RW count).  0 or -errno. */
int lkpi_os_vma_insert(void *os_vma, uint64_t addr, struct page *page, uint64_t phys, uint64_t prot);
void lkpi_os_vma_zap(void *os_vma, uint64_t start, uint64_t end);
/* The first VMA of os_mm that ends past addr (Linux's find_vma), or
 * NULL: its description, and in *lvma the Linux side's vm_area_struct if
 * it is an attached device mapping (else NULL). */
void *lkpi_os_vma_find(void *os_mm, uint64_t addr, struct lkpi_os_vma_info *i, void **lvma);
/* The Linux side's callbacks for an attached VMA (Ditto's vma_ops). */
int lkpi_vma_fault(void *lvma, uint64_t addr, bool write);
int lkpi_vma_open(void *lvma_from, void *os_vma_new, void **lvma_new);
void lkpi_vma_close(void *lvma);
/* The Linux side's view of an address space: made, and let go of. */
struct mm_struct *lkpi_mm_new(void *os_mm);
void lkpi_mm_gone(struct mm_struct *mm);

/* ---- for the tests: address spaces without a process ---- */
void *lkpi_os_ktest_mm_new(void);                       /* and use it */
void lkpi_os_ktest_mm_use(void *os_mm);                 /* NULL: none */
void lkpi_os_ktest_mm_put(void *os_mm);
void *lkpi_os_ktest_mm_fork(void *os_mm);
int64_t lkpi_os_ktest_mm_map(void *os_mm, uint64_t len, bool writable);
int lkpi_os_ktest_mm_unmap(void *os_mm, uint64_t addr, uint64_t len);
/* Device memory at addr (not yet touched), as remap_pfn_range would. */
int lkpi_os_ktest_mm_map_io(void *os_mm, uint64_t addr, uint64_t phys);
/* Files and mappings for the tests, as the system calls would (user
 * buffers in the test address space). */
void *lkpi_os_ktest_open(const char *path, unsigned flags, int *err);
/* stat: 0 and the node's mode (with its type), owner and device, or -errno. */
int lkpi_os_ktest_stat(const char *path, unsigned *mode, unsigned *uid, unsigned *gid, unsigned *major,
                       unsigned *minor);
void lkpi_os_ktest_close(void *os_file);
long lkpi_os_ktest_read(void *os_file, void *ubuf, size_t len);
long lkpi_os_ktest_write(void *os_file, const void *ubuf, size_t len);
int64_t lkpi_os_ktest_lseek(void *os_file, int64_t off, int whence);
long lkpi_os_ktest_ioctl(void *os_file, unsigned cmd, unsigned long arg);
/* poll(2) of one file: its mask once it has one of want, or after ms. */
unsigned lkpi_os_ktest_poll(void *os_file, unsigned want, unsigned ms);
int64_t lkpi_os_ktest_mm_map_file(void *os_mm, void *os_file, uint64_t len, bool write, bool shared, uint64_t off);
/* A page fault at addr as the fault handler takes it: 0, -EFAULT
 * (SIGSEGV), -EIO (SIGBUS), -ENOMEM. */
int lkpi_os_ktest_fault(void *os_mm, uint64_t addr, bool write);
/* The page table entry of addr, or 0. */
uint64_t lkpi_os_ktest_pte(void *os_mm, uint64_t addr);

/* ---- strings (Ditto's formatter) ---- */
int lkpi_os_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

#endif
