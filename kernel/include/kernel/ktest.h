/*
 * ktest.h: in-kernel unit tests.
 *
 *   KTEST(deck_push_pop) { KEXPECT(...); }
 *
 * Booting with `ktest` on the command line runs every test, prints a
 * summary on the serial port and powers QEMU off with the result as the
 * exit status (see tests/).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_KTEST_H
#define KERNEL_KTEST_H

#include <kernel/types.h>
#include <kernel/printk.h>

struct ktest {
    const char *name;
    const char *file;
    void (*fn)(int *failures);
};

#define KTEST(name_) \
    static void ktest_fn_##name_(int *ktest_failures); \
    static const struct ktest ktest_##name_ __attribute__((used, section(".ktest"))) = \
        { #name_, __FILE__, ktest_fn_##name_ }; \
    static void ktest_fn_##name_(int *ktest_failures)

void ktest_fail(int *failures, const char *file, int line, const char *expr);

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

/* Runs all tests; returns the number that failed. */
int ktest_run_all(const char *filter);

#endif
