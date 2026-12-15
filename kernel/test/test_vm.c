/* Unit tests: user address spaces, faults, copy-on-write.
 * SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/errno.h>
#include <kernel/sched.h>
#include <kernel/task.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <lib/string.h>

#define RW (PROT_READ | PROT_WRITE)
#define ANON (MAP_PRIVATE | MAP_ANONYMOUS)

/* Make `mm` the current task's address space (or none). */
static void use_mm(struct mm *mm)
{
    current->mm = mm;
    mm_activate(mm);
}

KTEST(vm_anonymous_pages_fill_on_first_touch)
{
    struct mm *mm = mm_create();
    KEXPECT(mm != NULL);
    use_mm(mm);
    int64_t a = mm_map(mm, 0, 3 * PAGE_SIZE, RW, ANON, NULL, 0);
    KEXPECT(a > 0 && (a & (PAGE_SIZE - 1)) == 0);
    KEXPECT_EQ(mm->rss_pages, 0);

    char buf[16] = { 0 };
    KEXPECT_EQ(copy_from_user(buf, (void *)(a + PAGE_SIZE), sizeof buf), 0);
    char zero[16] = { 0 };
    KEXPECT(memcmp(buf, zero, sizeof buf) == 0);
    KEXPECT_EQ(mm->rss_pages, 1);

    KEXPECT_EQ(copy_to_user((void *)(a + 2 * PAGE_SIZE - 3), "hello", 6), 0);  /* spans 2 pages */
    KEXPECT_EQ(copy_from_user(buf, (void *)(a + 2 * PAGE_SIZE - 3), 6), 0);
    KEXPECT_STREQ(buf, "hello");
    KEXPECT_EQ(mm->rss_pages, 2);

    use_mm(NULL);
    mm_put(mm);
}

KTEST(vm_bad_user_access_returns_efault)
{
    struct mm *mm = mm_create();
    use_mm(mm);
    char c = 'x';
    KEXPECT_EQ(copy_to_user((void *)0x500000, &c, 1), -EFAULT);           /* nothing mapped */
    KEXPECT_EQ(copy_to_user((void *)0xFFFF800000001000ull, &c, 1), -EFAULT); /* kernel address */
    int64_t a = mm_map(mm, 0, PAGE_SIZE, PROT_READ, ANON, NULL, 0);
    KEXPECT_EQ(copy_to_user((void *)a, &c, 1), -EFAULT);                  /* read-only */
    KEXPECT_EQ(copy_from_user(&c, (void *)a, 1), 0);
    KEXPECT_EQ(c, 0);
    KEXPECT_EQ(mm_protect(mm, (uint64_t)a, PAGE_SIZE, RW), 0);
    c = 'y';
    KEXPECT_EQ(copy_to_user((void *)a, &c, 1), 0);
    KEXPECT_EQ(mm_protect(mm, (uint64_t)a, PAGE_SIZE, PROT_NONE), 0);
    KEXPECT_EQ(copy_from_user(&c, (void *)a, 1), -EFAULT);                /* PROT_NONE */
    KEXPECT_EQ(mm_protect(mm, (uint64_t)a, PAGE_SIZE, PROT_READ), 0);
    c = 0;
    KEXPECT_EQ(copy_from_user(&c, (void *)a, 1), 0);
    KEXPECT_EQ(c, 'y');                                                   /* data kept */
    use_mm(NULL);
    mm_put(mm);
}

KTEST(vm_unmap_splits_mapping)
{
    struct mm *mm = mm_create();
    use_mm(mm);
    uint64_t a = 0x40000000;
    KEXPECT_EQ(mm_map(mm, a, 4 * PAGE_SIZE, RW, ANON | MAP_FIXED, NULL, 0), (int64_t)a);
    for (int i = 0; i < 4; i++) {
        char c = (char)('a' + i);
        KEXPECT_EQ(copy_to_user((void *)(a + i * PAGE_SIZE), &c, 1), 0);
    }
    KEXPECT_EQ(mm_unmap(mm, a + PAGE_SIZE, PAGE_SIZE), 0);
    char c;
    KEXPECT_EQ(copy_from_user(&c, (void *)(a + PAGE_SIZE), 1), -EFAULT);
    KEXPECT_EQ(copy_from_user(&c, (void *)(a + 2 * PAGE_SIZE), 1), 0);
    KEXPECT_EQ(c, 'c');
    struct vma *lo = vma_find(mm, a), *hi = vma_find(mm, a + 3 * PAGE_SIZE);
    KEXPECT(lo && hi && lo != hi);
    KEXPECT_EQ(lo->end, a + PAGE_SIZE);
    KEXPECT_EQ(hi->start, a + 2 * PAGE_SIZE);
    /* MAP_FIXED_NOREPLACE refuses to overlap. */
    KEXPECT_EQ(mm_map(mm, a, PAGE_SIZE, RW, ANON | MAP_FIXED_NOREPLACE, NULL, 0), -EEXIST);
    KEXPECT_EQ(mm_map(mm, a + PAGE_SIZE, PAGE_SIZE, RW, ANON | MAP_FIXED_NOREPLACE, NULL, 0),
               (int64_t)(a + PAGE_SIZE));
    use_mm(NULL);
    mm_put(mm);
}

KTEST(vm_fork_copies_on_write)
{
    struct mm *parent = mm_create();
    use_mm(parent);
    int64_t a = mm_map(parent, 0, 2 * PAGE_SIZE, RW, ANON, NULL, 0);
    KEXPECT_EQ(copy_to_user((void *)a, "parent", 7), 0);

    struct mm *child = mm_dup(parent);
    KEXPECT(child != NULL);
    use_mm(child);
    char buf[8];
    KEXPECT_EQ(copy_from_user(buf, (void *)a, 7), 0);
    KEXPECT_STREQ(buf, "parent");
    KEXPECT_EQ(copy_to_user((void *)a, "child!", 7), 0);       /* breaks the sharing */
    KEXPECT_EQ(copy_to_user((void *)(a + PAGE_SIZE), "x", 2), 0);  /* never touched before */

    use_mm(parent);
    KEXPECT_EQ(copy_from_user(buf, (void *)a, 7), 0);
    KEXPECT_STREQ(buf, "parent");
    KEXPECT_EQ(copy_from_user(buf, (void *)(a + PAGE_SIZE), 2), 0);
    KEXPECT_EQ(buf[0], 0);
    KEXPECT_EQ(copy_to_user((void *)a, "again", 6), 0);         /* last owner: no copy */

    use_mm(child);
    KEXPECT_EQ(copy_from_user(buf, (void *)a, 7), 0);
    KEXPECT_STREQ(buf, "child!");
    use_mm(NULL);
    mm_put(child);
    mm_put(parent);
}

KTEST(vm_brk_grows_and_shrinks)
{
    struct mm *mm = mm_create();
    use_mm(mm);
    mm->brk_start = mm->brk = 0x600000;
    KEXPECT_EQ(mm_brk(mm, 0x600000 + 10000), 0x600000 + 10000);
    KEXPECT_EQ(copy_to_user((void *)(0x600000 + 9000), "h", 1), 0);
    KEXPECT_EQ(mm_brk(mm, 0x600000 + 3 * PAGE_SIZE), 0x600000 + 3 * PAGE_SIZE);
    KEXPECT_EQ(mm_brk(mm, 0x600000 + 100), 0x600000 + 100);
    char c;
    KEXPECT_EQ(copy_from_user(&c, (void *)(0x600000 + 9000), 1), -EFAULT);
    KEXPECT_EQ(mm_brk(mm, 0x500000), 0x600000 + 100);           /* below the start: refused */
    use_mm(NULL);
    mm_put(mm);
}

KTEST(vm_file_mapping_reads_file)
{
    struct file *f;
    KEXPECT_EQ(vfs_open("/tmp/vm_map_test", O_RDWR | O_CREAT | O_TRUNC, 0644, &f), 0);
    static char data[PAGE_SIZE + 100];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (char)('A' + i % 26);
    KEXPECT_EQ(vfs_write(f, data, sizeof data, false), (int64_t)sizeof data);

    struct mm *mm = mm_create();
    use_mm(mm);
    int64_t a = mm_map(mm, 0, 2 * PAGE_SIZE, PROT_READ, MAP_PRIVATE, f, 0);
    KEXPECT(a > 0);
    char buf[4];
    KEXPECT_EQ(copy_from_user(buf, (void *)(a + PAGE_SIZE + 1), 3), 0);
    KEXPECT(memcmp(buf, data + PAGE_SIZE + 1, 3) == 0);
    KEXPECT_EQ(copy_from_user(buf, (void *)(a + PAGE_SIZE + 200), 1), 0);
    KEXPECT_EQ(buf[0], 0);                                      /* past EOF: zero */
    use_mm(NULL);
    mm_put(mm);
    file_put(f);
    KEXPECT_EQ(vfs_unlink_at(vfs_root(), "/tmp/vm_map_test", false), 0);
}

KTEST(vm_fork_then_mprotect_keeps_pages_private)
{
    /* A page that was read-only at fork time must still be copied when
     * one side later makes it writable. */
    struct mm *parent = mm_create();
    use_mm(parent);
    int64_t a = mm_map(parent, 0, PAGE_SIZE, RW, ANON, NULL, 0);
    KEXPECT_EQ(copy_to_user((void *)a, "A", 2), 0);
    KEXPECT_EQ(mm_protect(parent, (uint64_t)a, PAGE_SIZE, PROT_READ), 0);
    struct mm *child = mm_dup(parent);
    use_mm(child);
    KEXPECT_EQ(mm_protect(child, (uint64_t)a, PAGE_SIZE, RW), 0);
    KEXPECT_EQ(copy_to_user((void *)a, "B", 2), 0);
    use_mm(parent);
    char c;
    KEXPECT_EQ(copy_from_user(&c, (void *)a, 1), 0);
    KEXPECT_EQ(c, 'A');
    use_mm(NULL);
    mm_put(child);
    mm_put(parent);
}
