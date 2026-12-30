/*
 * lkpi/ktest.h: Ditto's in-kernel unit tests (kernel/ktest.h) for
 * Linux-world files, which cannot include Ditto's headers.  The record
 * is the same struct ktest in the same .ktest section.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LKPI_KTEST_H
#define LKPI_KTEST_H
#include <linux/kernel.h>

struct ktest {
    const char *name;
    const char *file;
    void (*fn)(int *failures);
};
_Static_assert(sizeof(struct ktest) == 24, "struct ktest as kernel/ktest.h");

void ktest_fail(int *failures, const char *file, int line, const char *expr);

#define KTEST(name_) \
    static void ktest_fn_##name_(int *ktest_failures); \
    static const struct ktest ktest_##name_ __attribute__((used, section(".ktest"))) = \
        { #name_, __FILE__, ktest_fn_##name_ }; \
    static void ktest_fn_##name_(int *ktest_failures)

#define KEXPECT(cond) do { \
    if (!(cond)) ktest_fail(ktest_failures, __FILE__, __LINE__, #cond); \
} while (0)

#define KEXPECT_EQ(a, b) do { \
    long long __a = (long long)(a), __b = (long long)(b); \
    if (__a != __b) { \
        printk("    %s == %lld, expected %lld\n", #a, __a, __b); \
        ktest_fail(ktest_failures, __FILE__, __LINE__, #a " == " #b); \
    } \
} while (0)

#define KEXPECT_STREQ(a, b) do { \
    const char *__a = (a), *__b = (b); \
    if (strcmp(__a, __b)) { \
        printk("    %s == \"%s\", expected \"%s\"\n", #a, __a, __b); \
        ktest_fail(ktest_failures, __FILE__, __LINE__, #a " == " #b); \
    } \
} while (0)
#endif
