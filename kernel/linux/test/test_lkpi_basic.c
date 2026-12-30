/*
 * Unit tests for the linuxkpi basics: lists, bit operations and bitmaps,
 * atomics, refcount_t and kref, strings and number parsing, the helper
 * macros, errors in pointers and module parameters.
 *
 * SPDX-License-Identifier: MIT
 */
#include <lkpi/ktest.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/rculist.h>
#include <linux/bitmap.h>
#include <linux/atomic.h>
#include <linux/refcount.h>
#include <linux/kref.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/err.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <asm/page.h>
#include <linux/rbtree.h>
#include <linux/random.h>
#include <linux/hashtable.h>

struct item {
    int v;
    struct list_head node;
    struct hlist_node hnode;
};

static int list_values(struct list_head *head, int *out, int max)
{
    struct item *it;
    int n = 0;
    list_for_each_entry(it, head, node) if (n < max) out[n++] = it->v;
    return n;
}

KTEST(lkpi_list_ops)
{
    struct item it[6];
    LIST_HEAD(a);
    LIST_HEAD(b);
    int v[8];
    for (int i = 0; i < 6; i++) it[i].v = i;
    KEXPECT(list_empty(&a));
    list_add_tail(&it[1].node, &a);
    list_add_tail(&it[2].node, &a);
    list_add(&it[0].node, &a);                  /* 0 1 2 */
    KEXPECT_EQ(list_values(&a, v, 8), 3);
    KEXPECT(v[0] == 0 && v[1] == 1 && v[2] == 2);
    KEXPECT_EQ(list_first_entry(&a, struct item, node)->v, 0);
    KEXPECT_EQ(list_last_entry(&a, struct item, node)->v, 2);
    KEXPECT(list_is_first(&it[0].node, &a) && list_is_last(&it[2].node, &a));
    KEXPECT_EQ(list_count_nodes(&a), 3);

    list_move_tail(&it[0].node, &a);            /* 1 2 0 */
    list_values(&a, v, 8);
    KEXPECT(v[0] == 1 && v[2] == 0);
    list_rotate_left(&a);                       /* 2 0 1 */
    KEXPECT_EQ(list_first_entry(&a, struct item, node)->v, 2);

    list_add_tail(&it[3].node, &b);
    list_add_tail(&it[4].node, &b);
    list_splice_tail_init(&b, &a);              /* 2 0 1 3 4 */
    KEXPECT(list_empty(&b));
    KEXPECT_EQ(list_values(&a, v, 8), 5);
    KEXPECT(v[3] == 3 && v[4] == 4);

    /* Delete while walking: the _safe form. */
    struct item *pos, *n;
    list_for_each_entry_safe(pos, n, &a, node)
        if (pos->v % 2) list_del_init(&pos->node);
    KEXPECT_EQ(list_values(&a, v, 8), 3);       /* 2 0 4 */
    KEXPECT(v[0] == 2 && v[1] == 0 && v[2] == 4);
    KEXPECT(list_empty(&it[1].node));

    list_for_each_entry_reverse(pos, &a, node) { KEXPECT_EQ(pos->v, 4); break; }
    list_cut_position(&b, &a, &it[0].node);     /* b: 2 0, a: 4 */
    KEXPECT_EQ(list_values(&b, v, 8), 2);
    KEXPECT(list_is_singular(&a));
    list_replace_init(&it[4].node, &it[5].node);
    KEXPECT_EQ(list_first_entry(&a, struct item, node)->v, 5);
    KEXPECT(list_empty(&it[4].node));
    KEXPECT(list_first_entry_or_null(&b, struct item, node) == &it[2]);
    list_del(&it[2].node);
    list_del(&it[0].node);
    KEXPECT(list_first_entry_or_null(&b, struct item, node) == NULL);
    KEXPECT(it[0].node.next == LIST_POISON1);

    /* hlist, plain and RCU forms */
    HLIST_HEAD(h);
    for (int i = 0; i < 4; i++) hlist_add_head(&it[i].hnode, &h);   /* 3 2 1 0 */
    int sum = 0, first = -1;
    struct item *hp;
    struct hlist_node *tmp;
    hlist_for_each_entry(hp, &h, hnode) { if (first < 0) first = hp->v; sum += hp->v; }
    KEXPECT_EQ(first, 3);
    KEXPECT_EQ(sum, 6);
    hlist_for_each_entry_safe(hp, tmp, &h, hnode) if (hp->v == 2) hlist_del_init(&hp->hnode);
    KEXPECT(hlist_unhashed(&it[2].hnode));
    hlist_add_behind(&it[2].hnode, &it[3].hnode);                    /* 3 2 1 0 */
    hlist_del_rcu(&it[0].hnode);
    sum = 0;
    rcu_read_lock();
    hlist_for_each_entry_rcu(hp, &h, hnode) sum += hp->v;
    rcu_read_unlock();
    KEXPECT_EQ(sum, 6);

    LIST_HEAD(r);
    list_add_tail_rcu(&it[0].node, &r);
    list_add_rcu(&it[1].node, &r);
    sum = 0;
    rcu_read_lock();
    list_for_each_entry_rcu(pos, &r, node) sum = sum * 10 + pos->v;
    rcu_read_unlock();
    KEXPECT_EQ(sum, 10);
    list_del_rcu(&it[1].node);
    KEXPECT(list_first_or_null_rcu(&r, struct item, node) == &it[0]);
}

KTEST(lkpi_bitops_bitmap)
{
    DECLARE_BITMAP(m, 130);
    DECLARE_BITMAP(o, 130);
    bitmap_zero(m, 130);
    KEXPECT(bitmap_empty(m, 130));
    set_bit(0, m);
    __set_bit(64, m);
    set_bit(129, m);
    KEXPECT(test_bit(64, m) && !test_bit(63, m));
    KEXPECT_EQ(bitmap_weight(m, 130), 3);
    KEXPECT_EQ(find_first_bit(m, 130), 0);
    KEXPECT_EQ(find_next_bit(m, 130, 1), 64);
    KEXPECT_EQ(find_next_bit(m, 130, 65), 129);
    KEXPECT_EQ(find_next_bit(m, 129, 65), 129);     /* none below size: size */
    KEXPECT_EQ(find_last_bit(m, 130), 129);
    KEXPECT_EQ(find_first_zero_bit(m, 130), 1);
    KEXPECT(test_and_clear_bit(64, m));
    KEXPECT(!test_and_clear_bit(64, m));
    KEXPECT(!test_and_set_bit(5, m));
    KEXPECT(test_and_set_bit(5, m));
    unsigned long bit, count = 0;
    for_each_set_bit(bit, m, 130) count += bit;
    KEXPECT_EQ(count, 0 + 5 + 129);

    bitmap_fill(o, 130);
    KEXPECT(bitmap_full(o, 130));
    KEXPECT_EQ(bitmap_weight(o, 130), 130);
    KEXPECT_EQ(find_first_zero_bit(o, 130), 130);
    bitmap_clear(o, 10, 100);
    KEXPECT_EQ(bitmap_weight(o, 130), 30);
    KEXPECT_EQ(find_next_zero_bit(o, 130, 0), 10);
    KEXPECT_EQ(find_next_bit(o, 130, 10), 110);
    bitmap_set(o, 20, 5);
    KEXPECT_EQ(bitmap_weight(o, 130), 35);
    /* a free run of 8 at an 8-aligned place */
    KEXPECT_EQ(bitmap_find_next_zero_area(o, 130, 0, 8, 7), 32);
    DECLARE_BITMAP(x, 130);
    KEXPECT(bitmap_and(x, m, o, 130));                  /* 0 and 5 and 129 */
    KEXPECT_EQ(bitmap_weight(x, 130), 3);
    KEXPECT(bitmap_subset(x, o, 130));
    KEXPECT(bitmap_intersects(m, o, 130));
    bitmap_complement(x, o, 130);
    KEXPECT_EQ(bitmap_weight(x, 130), 95);
    KEXPECT(!bitmap_intersects(x, o, 130));
    bitmap_or(x, x, o, 130);
    KEXPECT(bitmap_full(x, 130));
    bitmap_copy(x, m, 130);
    KEXPECT(bitmap_equal(x, m, 130));
    bitmap_shift_left(x, m, 1, 130);                    /* 1 6 (129 falls off) */
    KEXPECT_EQ(bitmap_weight(x, 130), 2);
    KEXPECT(test_bit(6, x));

    KEXPECT_EQ(ffs(0), 0);
    KEXPECT_EQ(ffs(8), 4);
    KEXPECT_EQ(fls(0), 0);
    KEXPECT_EQ(fls(0x80000000u), 32);
    KEXPECT_EQ(fls64(1ULL << 40), 41);
    KEXPECT_EQ(__ffs(0x100), 8);
    KEXPECT_EQ(__fls(0x100), 8);
    KEXPECT_EQ(ffz(0xff), 8);
    KEXPECT_EQ(hweight32(0xf0f0), 8);
    KEXPECT_EQ(hweight64(~0ULL), 64);
    KEXPECT_EQ(GENMASK(7, 4), 0xf0);
    KEXPECT_EQ(GENMASK_ULL(63, 62), 0xc000000000000000ULL);
    KEXPECT_EQ(BIT(3), 8);
    KEXPECT_EQ(ilog2(1), 0);
    KEXPECT_EQ(ilog2(4096), 12);
    KEXPECT_EQ(ilog2(4097), 12);
    KEXPECT_EQ(roundup_pow_of_two(5), 8);
    KEXPECT_EQ(rounddown_pow_of_two(5), 4);
    KEXPECT(is_power_of_2(64) && !is_power_of_2(65) && !is_power_of_2(0));
    KEXPECT_EQ(order_base_2(1), 0);
    KEXPECT_EQ(order_base_2(5), 3);
    KEXPECT_EQ(get_order(1), 0);
    KEXPECT_EQ(get_order(4096), 0);
    KEXPECT_EQ(get_order(4097), 1);
    KEXPECT_EQ(get_order(8192), 1);
    KEXPECT_EQ(get_order(1 << 20), 8);

    unsigned long *heap = bitmap_zalloc(1000, GFP_KERNEL);
    KEXPECT(heap != NULL);
    KEXPECT(bitmap_empty(heap, 1000));
    bitmap_free(heap);
}

KTEST(lkpi_atomics)
{
    atomic_t a = ATOMIC_INIT(5);
    KEXPECT_EQ(atomic_read(&a), 5);
    atomic_inc(&a);
    KEXPECT_EQ(atomic_inc_return(&a), 7);
    KEXPECT_EQ(atomic_fetch_add(3, &a), 7);
    KEXPECT_EQ(atomic_sub_return(10, &a), 0);
    KEXPECT(atomic_inc_and_test(&(atomic_t)ATOMIC_INIT(-1)));
    KEXPECT(!atomic_dec_and_test(&a));                  /* -1 */
    KEXPECT_EQ(atomic_cmpxchg(&a, -1, 9), -1);
    KEXPECT_EQ(atomic_cmpxchg(&a, -1, 10), 9);          /* no change */
    KEXPECT_EQ(atomic_xchg(&a, 3), 9);
    KEXPECT(atomic_add_unless(&a, 1, 4));               /* 4 */
    KEXPECT(!atomic_add_unless(&a, 1, 4));
    KEXPECT(atomic_inc_not_zero(&a));                   /* 5 */
    atomic_set(&a, 0);
    KEXPECT(!atomic_inc_not_zero(&a));
    KEXPECT_EQ(atomic_dec_if_positive(&a), -1);
    KEXPECT_EQ(atomic_read(&a), 0);
    int old = 0;
    KEXPECT(atomic_try_cmpxchg(&a, &old, 2));
    old = 0;
    KEXPECT(!atomic_try_cmpxchg(&a, &old, 3));
    KEXPECT_EQ(old, 2);
    atomic_or(0x10, &a);
    atomic_andnot(0x2, &a);
    KEXPECT_EQ(atomic_read(&a), 0x10);

    atomic64_t b = ATOMIC64_INIT(1LL << 40);
    atomic64_add(1, &b);
    KEXPECT_EQ(atomic64_read(&b), (1LL << 40) + 1);
    KEXPECT_EQ(atomic64_dec_return(&b), 1LL << 40);
    KEXPECT_EQ(atomic64_cmpxchg(&b, 1LL << 40, 7), 1LL << 40);
    KEXPECT_EQ(atomic64_read(&b), 7);
    atomic_long_t c = ATOMIC_LONG_INIT(2);
    KEXPECT(!atomic_long_dec_and_test(&c));
    KEXPECT(atomic_long_dec_and_test(&c));

    unsigned long word = 1;
    KEXPECT_EQ(cmpxchg(&word, 1UL, 2UL), 1);
    KEXPECT_EQ(xchg(&word, 3UL), 2);
    KEXPECT_EQ(READ_ONCE(word), 3);
    WRITE_ONCE(word, 4);
    KEXPECT_EQ(smp_load_acquire(&word), 4);
}

static int kref_released;
static void kref_release(struct kref *k) { (void)k; kref_released++; }

KTEST(lkpi_refcount_kref)
{
    refcount_t r = REFCOUNT_INIT(1);
    refcount_inc(&r);
    KEXPECT_EQ(refcount_read(&r), 2);
    KEXPECT(!refcount_dec_and_test(&r));
    KEXPECT(refcount_dec_and_test(&r));
    KEXPECT(!refcount_inc_not_zero(&r));            /* 0 stays 0 */
    KEXPECT_EQ(refcount_read(&r), 0);
    refcount_set(&r, 2);
    KEXPECT(refcount_dec_not_one(&r));              /* 2 -> 1 */
    KEXPECT(!refcount_dec_not_one(&r));             /* stays at 1 */
    KEXPECT_EQ(refcount_read(&r), 1);
    KEXPECT(refcount_sub_and_test(1, &r));
    /* Saturation: a decrement past zero warns and pins the count. */
    printk("ktest: (a refcount_t warning follows, on purpose)\n");
    refcount_set(&r, 0);
    KEXPECT(!refcount_dec_and_test(&r));
    KEXPECT_EQ((int)refcount_read(&r), REFCOUNT_SATURATED);

    struct kref k;
    kref_released = 0;
    kref_init(&k);
    kref_get(&k);
    KEXPECT_EQ(kref_read(&k), 2);
    KEXPECT_EQ(kref_put(&k, kref_release), 0);
    KEXPECT_EQ(kref_released, 0);
    KEXPECT_EQ(kref_put(&k, kref_release), 1);
    KEXPECT_EQ(kref_released, 1);
    KEXPECT(!kref_get_unless_zero(&k));
}

KTEST(lkpi_strings_numbers)
{
    char buf[16];
    KEXPECT_EQ(strscpy(buf, "hello", sizeof buf), 5);
    KEXPECT_STREQ(buf, "hello");
    KEXPECT_EQ(strscpy(buf, "a string longer than sixteen"), -E2BIG);
    KEXPECT_EQ(strlen(buf), 15);
    char pad[8];
    memset(pad, 'x', sizeof pad);
    KEXPECT_EQ(strscpy_pad(pad, "ab"), 2);
    KEXPECT(pad[2] == 0 && pad[7] == 0);
    char s[32] = "  key=value,next  ";
    char *p = strim(s);
    KEXPECT_STREQ(p, "key=value,next");
    char *tok = strsep(&p, "=,");
    KEXPECT_STREQ(tok, "key");
    KEXPECT_STREQ(strsep(&p, "=,"), "value");
    KEXPECT_STREQ(strsep(&p, "=,"), "next");
    KEXPECT(p == NULL);
    KEXPECT_EQ(strspn("aabbc", "ab"), 4);
    KEXPECT_EQ(strcspn("abc,d", ","), 3);
    KEXPECT(strcasecmp("NVreg", "nvREG") == 0);
    KEXPECT(strncasecmp("abcX", "ABCy", 3) == 0);
    KEXPECT(strnstr("find the needle", "needle", 15) != NULL);
    KEXPECT(strnstr("find the needle", "needle", 10) == NULL);
    strcpy(buf, "ab");
    strcat(buf, "cd");
    strncat(buf, "efgh", 2);
    KEXPECT_STREQ(buf, "abcdef");
    KEXPECT(sysfs_streq("on\n", "on") && !sysfs_streq("on", "onx"));
    KEXPECT(str_has_prefix("NVreg_Foo", "NVreg_") == 6);
    char *dup = kstrdup("dup", GFP_KERNEL);
    KEXPECT_STREQ(dup, "dup");
    kfree(dup);
    char *fmt = kasprintf(GFP_KERNEL, "%s-%d", "gpu", 42);
    KEXPECT_STREQ(fmt, "gpu-42");
    kfree(fmt);
    KEXPECT_EQ(scnprintf(buf, 4, "%d", 123456), 3);
    KEXPECT_EQ(snprintf(buf, 4, "%d", 123456), 6);
    KEXPECT(memchr_inv("aaaab", 'a', 5) != NULL && memchr_inv("aaaa", 'a', 4) == NULL);

    unsigned int u;
    int i;
    u64 q;
    bool b;
    KEXPECT_EQ(kstrtouint("42", 10, &u), 0);
    KEXPECT_EQ(u, 42);
    KEXPECT_EQ(kstrtouint("0x1f\n", 0, &u), 0);
    KEXPECT_EQ(u, 31);
    KEXPECT_EQ(kstrtouint("010", 0, &u), 0);
    KEXPECT_EQ(u, 8);
    KEXPECT_EQ(kstrtouint("4294967296", 10, &u), -ERANGE);
    KEXPECT_EQ(kstrtouint("12x", 10, &u), -EINVAL);
    KEXPECT_EQ(kstrtouint("", 10, &u), -EINVAL);
    KEXPECT_EQ(kstrtoint("-17", 0, &i), 0);
    KEXPECT_EQ(i, -17);
    KEXPECT_EQ(kstrtoint("-2147483649", 10, &i), -ERANGE);
    KEXPECT_EQ(kstrtou64("18446744073709551615", 10, &q), 0);
    KEXPECT(q == ~0ULL);
    KEXPECT_EQ(kstrtou64("18446744073709551616", 10, &q), -ERANGE);
    KEXPECT_EQ(kstrtobool("on", &b), 0);
    KEXPECT(b);
    KEXPECT_EQ(kstrtobool("N", &b), 0);
    KEXPECT(!b);
    char *end;
    KEXPECT_EQ(simple_strtoul("123abc", &end, 10), 123);
    KEXPECT_STREQ(end, "abc");
}

KTEST(lkpi_helpers)
{
    KEXPECT_EQ(min(3, 7), 3);
    KEXPECT_EQ(max(3u, 7u), 7);
    KEXPECT_EQ(min_t(int, -1, 2u), -1);
    KEXPECT_EQ(clamp(15, 0, 10), 10);
    KEXPECT_EQ(clamp(-5, 0, 10), 0);
    KEXPECT_EQ(clamp_val(5, 0, 10), 5);
    int x = 1, y = 2;
    swap(x, y);
    KEXPECT(x == 2 && y == 1);
    KEXPECT_EQ(ALIGN(4097, 4096), 8192);
    KEXPECT_EQ(ALIGN_DOWN(4097, 4096), 4096);
    KEXPECT(IS_ALIGNED(8192, 4096) && !IS_ALIGNED(8193, 4096));
    KEXPECT_EQ(DIV_ROUND_UP(10, 3), 4);
    KEXPECT_EQ(DIV_ROUND_CLOSEST(10, 4), 3);
    KEXPECT_EQ(roundup(10, 3), 12);
    KEXPECT_EQ(round_up(9, 8), 16);
    KEXPECT_EQ(upper_32_bits(0x1234567800000000ULL), 0x12345678);
    KEXPECT_EQ(lower_32_bits(0x12345678abcdULL), 0x5678abcd);
    u64 n = 1000003;
    KEXPECT_EQ(do_div(n, 1000), 3);
    KEXPECT_EQ(n, 1000);
    KEXPECT_EQ(div_u64(10000000000ULL, 3), 3333333333ULL);
    KEXPECT_EQ(ARRAY_SIZE((int[5]){0}), 5);
    struct item it;
    KEXPECT(container_of(&it.node, struct item, node) == &it);
    KEXPECT_EQ(be32_to_cpu(cpu_to_be32(0x11223344)), 0x11223344);
    KEXPECT_EQ(cpu_to_be16(0x1122), 0x2211);
    size_t sz;
    KEXPECT(check_mul_overflow((size_t)1 << 40, (size_t)1 << 30, &sz));
    KEXPECT(!check_add_overflow((size_t)1, (size_t)2, &sz) && sz == 3);

    void *e = ERR_PTR(-ENOMEM);
    KEXPECT(IS_ERR(e));
    KEXPECT_EQ(PTR_ERR(e), -ENOMEM);
    KEXPECT(IS_ERR_OR_NULL(NULL) && !IS_ERR(NULL));
    KEXPECT_EQ(PTR_ERR_OR_ZERO(&it), 0);

    KEXPECT_EQ(HZ, 250);
    KEXPECT_EQ(msecs_to_jiffies(1000), 250);
    KEXPECT_EQ(msecs_to_jiffies(1), 1);             /* rounds up */
    KEXPECT_EQ(jiffies_to_msecs(250), 1000);
    KEXPECT_EQ(usecs_to_jiffies(4000), 1);
    KEXPECT(time_after(10UL, 5UL) && time_before(ULONG_MAX, 2UL));  /* wraps */
    KEXPECT_EQ(ktime_to_us(ktime_set(1, 500)), 1000000);
    KEXPECT_EQ(ktime_to_ms(ms_to_ktime(1500)), 1500);
    ktime_t t0 = ktime_get();
    KEXPECT(ktime_after(ktime_add_ms(t0, 1), t0));
    struct timespec64 ts = ns_to_timespec64(-1);
    KEXPECT(ts.tv_sec == -1 && ts.tv_nsec == NSEC_PER_SEC - 1);
    KEXPECT(ktime_get_real_seconds() > 1700000000);     /* after 2023 */
}

/* Module parameters: the static configuration, and setting one by name. */
#undef KBUILD_MODNAME
#define KBUILD_MODNAME "lkpitest"
static int lkpi_test_int = 7;
static unsigned int lkpi_test_uint = 1;
static bool lkpi_test_bool;
static char *lkpi_test_charp = "default";
static char lkpi_test_str[8] = "abc";
module_param(lkpi_test_int, int, 0444);
module_param(lkpi_test_uint, uint, 0444);
module_param_named(flag, lkpi_test_bool, bool, 0444);
module_param(lkpi_test_charp, charp, 0444);
module_param_string(lkpi_test_str, lkpi_test_str, sizeof lkpi_test_str, 0444);
MODULE_PARM_DESC(lkpi_test_int, "a test parameter");
MODULE_LICENSE("Dual MIT/GPL");
EXPORT_SYMBOL(lkpi_test_int);

KTEST(lkpi_module_params)
{
    KEXPECT_EQ(lkpi_test_int, 7);
    KEXPECT(lkpi_param_find("lkpitest", "lkpi_test_int") != NULL);
    KEXPECT(lkpi_param_find("lkpitest", "nope") == NULL);
    KEXPECT_EQ(lkpi_param_set("lkpitest", "lkpi_test_int", "-12"), 0);
    KEXPECT_EQ(lkpi_test_int, -12);
    KEXPECT_EQ(lkpi_param_set("lkpitest", "lkpi_test_uint", "0x10"), 0);
    KEXPECT_EQ(lkpi_test_uint, 16);
    KEXPECT_EQ(lkpi_param_set("lkpitest", "lkpi_test_uint", "-1"), -EINVAL);
    KEXPECT_EQ(lkpi_param_set("lkpitest", "flag", "Y"), 0);
    KEXPECT(lkpi_test_bool);
    KEXPECT_EQ(lkpi_param_set("lkpitest", "lkpi_test_charp", "RmMsg=1"), 0);
    KEXPECT_STREQ(lkpi_test_charp, "RmMsg=1");
    KEXPECT_EQ(lkpi_param_set("lkpitest", "lkpi_test_str", "1234567"), 0);
    KEXPECT_STREQ(lkpi_test_str, "1234567");
    KEXPECT_EQ(lkpi_param_set("lkpitest", "lkpi_test_str", "12345678"), -ENOSPC);
    KEXPECT_EQ(lkpi_param_set("lkpitest", "missing", "1"), -ENOENT);
    lkpi_test_int = 7;
}

/* printk takes the level prefix off. */
KTEST(lkpi_printk_levels)
{
    KEXPECT(printk(KERN_INFO "ktest: lkpi printk at KERN_INFO\n") > 0);
    KEXPECT(pr_err("ktest: lkpi pr_err %d\n", 1) > 0);
    int once = 0;
    for (int i = 0; i < 3; i++) if (printk_once(KERN_INFO "ktest: printed once\n")) once++;
    KEXPECT_EQ(once, 1);
    KEXPECT(!WARN_ON(0));
    KEXPECT(!WARN_ON_ONCE(false));
}

/* ---- red-black trees ---- */

struct rbitem { struct rb_node node; u32 key; };

/* The black height of n's subtree, or -1 if a rule is broken: a red node
 * with a red child, unequal black heights, a wrong parent or order. */
static int rb_check(struct rb_node *n, struct rb_node *parent, u32 lo, u32 hi)
{
    if (!n) return 1;
    struct rbitem *it = rb_entry(n, struct rbitem, node);
    if (rb_parent(n) != parent || it->key < lo || it->key > hi) return -1;
    bool red = !(n->__rb_parent_color & 1);
    if (red && ((n->rb_left && !(n->rb_left->__rb_parent_color & 1)) ||
                (n->rb_right && !(n->rb_right->__rb_parent_color & 1)))) return -1;
    int l = rb_check(n->rb_left, n, lo, it->key), r = rb_check(n->rb_right, n, it->key, hi);
    if (l < 0 || r < 0 || l != r) return -1;
    return l + (red ? 0 : 1);
}

static bool rb_less(struct rb_node *a, const struct rb_node *b)
{
    return rb_entry(a, struct rbitem, node)->key < rb_entry(b, struct rbitem, node)->key;
}

static int rb_cmp(const void *key, const struct rb_node *n)
{
    u32 k = *(const u32 *)key, m = rb_entry(n, struct rbitem, node)->key;
    return k < m ? -1 : k > m ? 1 : 0;
}

KTEST(lkpi_rbtree)
{
    enum { N = 600 };
    struct rbitem *items = kcalloc(N, sizeof *items, GFP_KERNEL);
    struct rb_root root = RB_ROOT;
    KEXPECT(items != NULL);
    KEXPECT(RB_EMPTY_ROOT(&root) && rb_first(&root) == NULL);
    for (int i = 0; i < N; i++) {
        items[i].key = (u32)((i * 7919u) % N) * 2;      /* distinct, scrambled */
        rb_add(&items[i].node, &root, rb_less);
    }
    KEXPECT(rb_check(root.rb_node, NULL, 0, ~0u) > 0);
    u32 prev = 0, count = 0;
    bool sorted = true;
    for (struct rb_node *n = rb_first(&root); n; n = rb_next(n)) {
        u32 k = rb_entry(n, struct rbitem, node)->key;
        if (count && k <= prev) sorted = false;
        prev = k;
        count++;
    }
    KEXPECT(sorted);
    KEXPECT_EQ(count, N);
    KEXPECT_EQ(rb_entry(rb_last(&root), struct rbitem, node)->key, 2 * (N - 1));
    KEXPECT_EQ(rb_entry(rb_prev(rb_last(&root)), struct rbitem, node)->key, 2 * (N - 2));
    u32 key = 2 * 123, odd = 7;
    KEXPECT(rb_find(&key, &root, rb_cmp) != NULL);
    KEXPECT(rb_find(&odd, &root, rb_cmp) == NULL);

    /* Erase every third (in a scrambled order); the tree stays valid. */
    int left = N;
    for (int i = 0; i < N; i += 3) {
        rb_erase(&items[i].node, &root);
        RB_CLEAR_NODE(&items[i].node);
        left--;
        if (i % 60 == 0) KEXPECT(rb_check(root.rb_node, NULL, 0, ~0u) > 0);
    }
    KEXPECT(rb_check(root.rb_node, NULL, 0, ~0u) > 0);
    count = 0;
    for (struct rb_node *n = rb_first(&root); n; n = rb_next(n)) count++;
    KEXPECT_EQ(count, left);
    KEXPECT(RB_EMPTY_NODE(&items[0].node));
    struct rbitem spare = { .key = items[1].key };
    rb_replace_node(&items[1].node, &spare.node, &root);
    KEXPECT(rb_find(&spare.key, &root, rb_cmp) == &spare.node);
    KEXPECT(rb_check(root.rb_node, NULL, 0, ~0u) > 0);

    /* Postorder visits children first, every node once. */
    struct rbitem *pos, *nx;
    count = 0;
    rbtree_postorder_for_each_entry_safe(pos, nx, &root, node) count++;
    KEXPECT_EQ(count, left);
    /* Erase the rest; empty again. */
    while (!RB_EMPTY_ROOT(&root)) rb_erase(rb_first(&root), &root);
    KEXPECT(rb_first(&root) == NULL);
    kfree(items);
}

KTEST(lkpi_random_hash)
{
    u64 a = get_random_u64(), b = get_random_u64();
    KEXPECT(a != b);
    unsigned int hist[10] = { 0 };
    for (int i = 0; i < 1000; i++) {
        u32 v = get_random_u32_below(10);
        KEXPECT(v < 10);
        hist[v]++;
    }
    for (int i = 0; i < 10; i++) KEXPECT(hist[i] > 40 && hist[i] < 200);
    u8 buf[32] = { 0 };
    get_random_bytes(buf, sizeof buf);
    KEXPECT(memchr_inv(buf, 0, sizeof buf) != NULL);

    KEXPECT_EQ(hash_32(1, 8), (u32)(GOLDEN_RATIO_32 * 1u) >> 24);
    KEXPECT(hash_64(12345, 10) < 1024);
    DEFINE_HASHTABLE(ht, 4);
    struct item it[5];
    for (int i = 0; i < 5; i++) { it[i].v = i * 100; hash_add(ht, &it[i].hnode, it[i].v); }
    struct item *found = NULL, *p;
    hash_for_each_possible(ht, p, hnode, 300) if (p->v == 300) found = p;
    KEXPECT(found == &it[3]);
    int bkt, n = 0;
    hash_for_each(ht, bkt, p, hnode) n++;
    KEXPECT_EQ(n, 5);
    hash_del(&it[3].hnode);
    found = NULL;
    hash_for_each_possible(ht, p, hnode, 300) if (p->v == 300) found = p;
    KEXPECT(found == NULL);
}
