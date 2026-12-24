/*
 * vm.h: user address spaces.
 *
 * An mm is one page table root plus a deck of VMAs (virtual memory areas)
 * kept sorted by address.  Pages are filled in on first touch: zeros for
 * anonymous memory, file contents for file mappings.  fork() shares every
 * private page copy-on-write.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_VM_H
#define KERNEL_VM_H

#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/wait.h>

/* Linux mmap flag values (the ABI). */
#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_GROWSDOWN 0x0100
#define MAP_DENYWRITE 0x0800
#define MAP_EXECUTABLE 0x1000
#define MAP_NORESERVE 0x4000
#define MAP_POPULATE  0x8000
#define MAP_STACK     0x20000
#define MAP_FIXED_NOREPLACE 0x100000

/* vma->flags */
#define VM_SHARED  (1u << 0)
#define VM_STACK   (1u << 1)
#define VM_HEAP    (1u << 2)
#define VM_MAYSHARE (1u << 3)    /* mapped MAP_SHARED (shown as 's' in maps) */
#define VM_FILESHARED (1u << 4)  /* shared file mapping through file_ops.map_page */
#define VM_NOEXEC  (1u << 5)     /* a file from a noexec mount: PROT_EXEC never */

struct file;

struct vma {
    struct deck_node node;
    uint64_t start, end;            /* [start, end), page aligned */
    uint32_t prot;
    uint32_t flags;
    struct file *file;              /* NULL: anonymous */
    uint64_t pgoff;                 /* file offset that maps to `start` */
    uint64_t file_limit;            /* addresses at or past this read as zero (0: none) */
};

struct mm {
    paddr_t root;
    struct deck vmas;
    int users;
    struct mutex lock;
    uint64_t brk_start, brk;
    uint64_t mmap_base;
    uint64_t stack_top;
    uint64_t start_stack;           /* initial stack pointer (argc) */
    uint64_t arg_start, arg_end, env_start, env_end;
    uint64_t rss_pages;
    uint64_t hiwater_vm;            /* peak size in pages (VmPeak) */
    uint64_t hiwater_rss;           /* peak resident pages (VmHWM) */
    uint64_t start_code, end_code, start_data, end_data;
    struct file *exe_file;          /* the program this address space runs */
    bool ia32;                      /* an i386 program: 32-bit system calls, below 4 GiB */
};

#define USER_STACK_TOP   0x00007FFFFF000000ULL
#define USER_STACK_SIZE  (8ULL << 20)
#define USER_MMAP_BASE   0x00007F0000000000ULL

struct mm *mm_create(void);
void mm_get(struct mm *mm);
void mm_put(struct mm *mm);             /* destroys on the last reference */
struct mm *mm_dup(struct mm *mm);       /* fork: copy-on-write duplicate */
void mm_clear(struct mm *mm);           /* drop every mapping (execve) */

struct vma *vma_find(struct mm *mm, uint64_t addr);

/* mmap/munmap/mprotect/brk with Linux semantics; addresses or -errno. */
int64_t mm_map(struct mm *mm, uint64_t addr, uint64_t len, uint32_t prot,
               uint32_t mflags, struct file *file, uint64_t off);
int mm_unmap(struct mm *mm, uint64_t addr, uint64_t len);
int mm_protect(struct mm *mm, uint64_t addr, uint64_t len, uint32_t prot);
/* mremap: move [old, old + oldlen) to a newlen-byte mapping at newaddr
 * (fixed) or anywhere free, page table entries and all; mm->lock held. */
int64_t mm_move(struct mm *mm, uint64_t old, uint64_t oldlen, uint64_t newlen,
                uint64_t newaddr, bool fixed);
uint64_t mm_brk(struct mm *mm, uint64_t want);

/* Resolve a fault; 0, -EFAULT (bad access: SIGSEGV) or -ENOMEM. */
int mm_fault(struct mm *mm, uint64_t addr, bool write, bool exec);
/* Fault pages in ahead of a kernel access (MAP_POPULATE, ptrace). */
int mm_populate(struct mm *mm, uint64_t addr, uint64_t len, bool write);

/* Switch CR3 when the address space changes. */
void mm_activate(struct mm *mm);
/* Fault in the page holding `addr` (writable if `write`) and return it
 * with a reference (page_put it), or ERR_PTR.  The futex code reads and
 * updates user words through the kernel's direct map with it.  `shared`
 * (optional) says whether the mapping is MAP_SHARED. */
struct page;
struct page *mm_get_user_page(struct mm *mm, uint64_t addr, bool write, bool *shared);

/* Size of the address space in pages (all VMAs). */
uint64_t mm_total_pages(struct mm *mm);

/* Counters for /proc/vmstat. */
extern uint64_t page_faults_total;     /* every page fault */
extern uint64_t page_fills_file;       /* pages read from a file on a fault */
/* Copy len bytes at addr in another address space into kbuf, faulting
 * pages in as needed.  Returns bytes copied (short at an unmapped hole). */
size_t mm_read_remote(struct mm *mm, uint64_t addr, void *kbuf, size_t len);
/* Write into another (or this) address space through the kernel mapping.
 * force: also into read-only and PROT_NONE memory (breaks copy-on-write). */
size_t mm_write_remote(struct mm *mm, uint64_t addr, const void *kbuf, size_t len, bool force);

/* Filled in by the VFS. */
int64_t file_read_at(struct file *f, void *kbuf, uint64_t len, uint64_t off);
struct file *file_get(struct file *f);
void file_put(struct file *f);
const char *file_path_hint(struct file *f);

#endif
