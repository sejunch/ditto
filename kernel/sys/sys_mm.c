/*
 * sys_mm.c: memory-management system calls.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/vm.h>
#include <arch/layout.h>
#include <lib/string.h>

#define PG PAGE_SIZE

int64_t sys_brk(uint64_t want)
{
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    uint64_t r = mm_brk(mm, want);
    mutex_unlock(&mm->lock);
    return (int64_t)r;
}

#define MAP_TYPE 0x0f
#define MAP_SHARED_VALIDATE 0x03
#define MAP_KNOWN (MAP_SHARED | MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS | MAP_GROWSDOWN | \
                   MAP_DENYWRITE | MAP_EXECUTABLE | 0x2000 /* MAP_LOCKED */ | MAP_NORESERVE | \
                   MAP_POPULATE | 0x10000 /* MAP_NONBLOCK */ | MAP_STACK | 0x40000 /* MAP_HUGETLB */ | \
                   MAP_FIXED_NOREPLACE | 0x40 /* MAP_32BIT */)

int64_t sys_mmap(uint64_t addr, uint64_t len, uint32_t prot, uint32_t flags, int fd, int64_t off)
{
    if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC | 0x01000000 /* GROWSDOWN */ | 0x02000000))
        return -EINVAL;
    uint32_t type = flags & MAP_TYPE;
    if (type == MAP_SHARED_VALIDATE) {
        if (flags & ~MAP_KNOWN & ~MAP_TYPE) return -EOPNOTSUPP;
        flags = (flags & ~MAP_TYPE) | MAP_SHARED;
    } else if (type != MAP_SHARED && type != MAP_PRIVATE) {
        return -EINVAL;
    }
    if (flags & 0x40000) return -EINVAL;                /* no huge pages */
    if (off < 0 || (off & (PG - 1))) return -EINVAL;
    if (len == 0) return -EINVAL;
    if (flags & 0x40) {                                 /* MAP_32BIT: a hint below 2 GiB */
        if (!(flags & MAP_FIXED) && !addr) addr = 0x40000000;
    }
    struct file *f = NULL;
    if (!(flags & MAP_ANONYMOUS)) {
        f = fd_get(fd);
        if (!f) return -EBADF;
        uint32_t acc = f->flags & O_ACCMODE;
        if (acc == O_WRONLY || (f->flags & O_PATH)) { file_put(f); return -EACCES; }
        if ((flags & MAP_TYPE) == MAP_SHARED && (prot & PROT_WRITE) && acc != O_RDWR) {
            file_put(f);
            return -EACCES;
        }
        /* A memfd sealed against writing takes no new writable shared mapping. */
        if ((flags & MAP_TYPE) == MAP_SHARED && (prot & PROT_WRITE) &&
            (ramfs_seals(f->inode) & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))) {
            file_put(f);
            return -EPERM;
        }
        if (!S_ISREG(f->inode->mode) && !S_ISBLK(f->inode->mode) && !S_ISCHR(f->inode->mode)) {
            file_put(f);
            return -ENODEV;
        }
    }
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    int64_t r = mm_map(mm, addr, len, prot & 7, flags, f, (uint64_t)off);
    mutex_unlock(&mm->lock);
    if (f) file_put(f);
    return r;
}

int64_t sys_munmap(uint64_t addr, uint64_t len)
{
    if (addr & (PG - 1)) return -EINVAL;
    if (len == 0) return -EINVAL;
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    int r = mm_unmap(mm, addr, len);
    mutex_unlock(&mm->lock);
    return r;
}

int64_t sys_mprotect(uint64_t addr, uint64_t len, uint32_t prot)
{
    if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC | 0x01000000 | 0x02000000)) return -EINVAL;
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    int r = mm_protect(mm, addr, len, prot & 7);
    mutex_unlock(&mm->lock);
    return r;
}

#define MADV_NORMAL 0
#define MADV_RANDOM 1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED 3
#define MADV_DONTNEED 4
#define MADV_FREE 8

/* Drop the pages of the private anonymous parts of [addr, end): they read
 * as zero afterwards, as MADV_DONTNEED promises.  mm->lock held. */
static int zap_anon(struct mm *mm, uint64_t addr, uint64_t end)
{
    uint64_t a = addr;
    while (a < end) {
        struct vma *v = vma_find(mm, a);
        if (!v) return -ENOMEM;
        uint64_t e = v->end < end ? v->end : end;
        if (!v->file && !(v->flags & VM_SHARED)) {
            uint32_t prot = v->prot, vflags = v->flags;
            int r = mm_unmap(mm, a, e - a);
            if (r) return r;
            int64_t m = mm_map(mm, a, e - a, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, NULL, 0);
            if (m < 0) return (int)m;
            struct vma *nv = vma_find(mm, a);
            if (nv) nv->flags |= vflags & (VM_STACK | VM_HEAP);
        }
        a = e;
    }
    return 0;
}

int64_t sys_madvise(uint64_t addr, uint64_t len, int advice)
{
    if (addr & (PG - 1)) return -EINVAL;
    uint64_t end = addr + ((len + PG - 1) & ~(PG - 1));
    if (end < addr) return -EINVAL;
    if (end == addr) return 0;
    switch (advice) {
    case MADV_DONTNEED:
    case MADV_FREE: {
        struct mm *mm = current->mm;
        mutex_lock(&mm->lock);
        int r = zap_anon(mm, addr, end);
        mutex_unlock(&mm->lock);
        return r;
    }
    case MADV_NORMAL: case MADV_RANDOM: case MADV_SEQUENTIAL: case MADV_WILLNEED:
        return 0;
    default:
        return advice >= 9 && advice <= 25 ? 0 : -EINVAL;      /* hints we may ignore */
    }
}

#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED 2

int64_t sys_mremap(uint64_t old, uint64_t oldlen, uint64_t newlen, uint32_t flags, uint64_t newaddr)
{
    if (flags & ~(MREMAP_MAYMOVE | MREMAP_FIXED)) return -EINVAL;
    if ((flags & MREMAP_FIXED) && !(flags & MREMAP_MAYMOVE)) return -EINVAL;
    if (old & (PG - 1)) return -EINVAL;
    oldlen = (oldlen + PG - 1) & ~(PG - 1);
    newlen = (newlen + PG - 1) & ~(PG - 1);
    if (!newlen || !oldlen) return -EINVAL;             /* oldlen 0 (duplicate shared) unsupported */
    struct mm *mm = current->mm;
    mutex_lock(&mm->lock);
    int64_t r;
    struct vma *v = vma_find(mm, old);
    if (!v || old + oldlen > v->end) { r = -EFAULT; goto out; }
    if (flags & MREMAP_FIXED) goto move;
    if (newlen <= oldlen) {
        if (newlen < oldlen) mm_unmap(mm, old + newlen, oldlen - newlen);
        r = (int64_t)old;
        goto out;
    }
    /* Grow in place when the next pages are free. */
    if (old + oldlen == v->end) {
        int64_t m = mm_map(mm, old + oldlen, newlen - oldlen, v->prot,
                           ((v->flags & VM_MAYSHARE) ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED_NOREPLACE | (v->file ? 0 : MAP_ANONYMOUS),
                           v->file, v->file ? v->pgoff + (old + oldlen - v->start) : 0);
        if (m >= 0) { r = (int64_t)old; goto out; }
    }
    if (!(flags & MREMAP_MAYMOVE)) { r = -ENOMEM; goto out; }
move: ;
    /* Move: a new mapping, the contents copied over, the old one removed.
     * Pages are copied rather than moved; mremap is rare enough. */
    uint32_t prot = v->prot;
    struct file *file = v->file ? file_get(v->file) : NULL;
    uint64_t pgoff = v->file ? v->pgoff + (old - v->start) : 0;
    uint32_t mf = MAP_PRIVATE | (file ? 0 : MAP_ANONYMOUS) | ((flags & MREMAP_FIXED) ? MAP_FIXED : 0);
    if (v->flags & VM_SHARED) { r = -EINVAL; if (file) file_put(file); goto out; }
    int64_t na = mm_map(mm, (flags & MREMAP_FIXED) ? newaddr : 0, newlen, prot | PROT_READ | PROT_WRITE,
                        mf, file, pgoff);
    if (file) file_put(file);
    if (na < 0) { r = na; goto out; }
    mutex_unlock(&mm->lock);
    /* Copy through a kernel page; the fault handler fills both sides. */
    void *buf = kmalloc(PG);
    int err = buf ? 0 : -ENOMEM;
    uint64_t n = oldlen < newlen ? oldlen : newlen;
    for (uint64_t o = 0; !err && o < n; o += PG) {
        if (copy_from_user(buf, (void *)(old + o), PG) ||
            copy_to_user((void *)((uint64_t)na + o), buf, PG))
            err = -EFAULT;
    }
    kfree(buf);
    mutex_lock(&mm->lock);
    if (err) { mm_unmap(mm, (uint64_t)na, newlen); r = err; goto out; }
    mm_unmap(mm, old, oldlen);
    if (!(prot & PROT_WRITE) || !(prot & PROT_READ)) mm_protect(mm, (uint64_t)na, newlen, prot);
    r = na;
out:
    mutex_unlock(&mm->lock);
    return r;
}

int64_t sys_msync(uint64_t addr, uint64_t len, int flags)
{
    if (addr & (PG - 1)) return -EINVAL;
    if (flags & ~7) return -EINVAL;
    return 0;                       /* no shared file mappings to write back */
}

int64_t sys_mlock(uint64_t addr, uint64_t len) { return 0; }
int64_t sys_munlock(uint64_t addr, uint64_t len) { return 0; }
int64_t sys_mlockall(int flags) { return 0; }
int64_t sys_mlock2(uint64_t addr, uint64_t len, uint32_t flags) { return flags & ~1u ? -EINVAL : 0; }
int64_t sys_munlockall(void) { return 0; }

int64_t sys_mincore(uint64_t addr, uint64_t len, uint8_t *vec)
{
    if (addr & (PG - 1)) return -EINVAL;
    uint64_t pages = (len + PG - 1) / PG;
    struct mm *mm = current->mm;
    for (uint64_t i = 0; i < pages; i++) {
        mutex_lock(&mm->lock);
        struct vma *v = vma_find(mm, addr + i * PG);
        mutex_unlock(&mm->lock);
        if (!v) return -ENOMEM;
        uint8_t one = 1;
        if (copy_to_user(vec + i, &one, 1)) return -EFAULT;
    }
    return 0;
}
