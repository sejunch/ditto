/* uaccess.c: checked user copies.  SPDX-License-Identifier: MIT */
#include <kernel/uaccess.h>
#include <arch/trap.h>
#include <kernel/rr.h>
#include <kernel/task.h>

bool smap_enabled;

struct extable_entry { uint64_t from, to; };
extern const struct extable_entry __ex_table_start[], __ex_table_end[];

static const struct extable_entry *extable_search(uint64_t rip)
{
    for (const struct extable_entry *e = __ex_table_start; e < __ex_table_end; e++)
        if (e->from == rip) return e;
    return NULL;
}

bool uaccess_insn(uint64_t rip)
{
    return extable_search(rip) != NULL;
}

bool uaccess_fixup(struct trap_frame *f)
{
    const struct extable_entry *e = extable_search(f->rip);
    if (!e) return false;
    f->rip = e->to;
    return true;
}


int copy_from_user(void *dst, const void *usrc, size_t n)
{
    if (!n) return 0;
    if (!access_ok((uint64_t)usrc, n)) return -EFAULT;
    return __copy_user(dst, usrc, n) ? -EFAULT : 0;
}

int copy_to_user(void *udst, const void *src, size_t n)
{
    if (!n) return 0;
    if (!access_ok((uint64_t)udst, n)) return -EFAULT;
    if (current->rr) rr_before_copy_to_user();
    if (__copy_user(udst, src, n)) return -EFAULT;
    if (current->rr) rr_note_copy_to_user(udst, src, n);
    return 0;
}

int clear_user(void *udst, size_t n)
{
    if (!n) return 0;
    if (!access_ok((uint64_t)udst, n)) return -EFAULT;
    if (current->rr) rr_before_copy_to_user();
    if (__clear_user(udst, n)) return -EFAULT;
    if (!current->rr) return 0;
    static const char zeros[256];
    /* Record as copies of zeros, in chunks. */
    for (size_t off = 0; off < n; off += sizeof zeros)
        rr_note_copy_to_user((char *)udst + off, zeros,
                             n - off < sizeof zeros ? n - off : sizeof zeros);
    return 0;
}

long strncpy_from_user(char *dst, const char *usrc, size_t n)
{
    if (!n) return -ENAMETOOLONG;
    uint64_t a = (uint64_t)usrc;
    if (a < USER_BASE || a >= USER_TOP) return -EFAULT;
    size_t lim = n;
    if (USER_TOP - a < lim) lim = USER_TOP - a;
    long r = __strncpy_from_user(dst, usrc, lim);
    if (r < 0) return -EFAULT;
    if ((size_t)r == lim) {
        dst[lim - 1] = 0;
        return lim == n ? -ENAMETOOLONG : -EFAULT;
    }
    return r;
}
