/*
 * ktest.c: runner for in-kernel unit tests.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/ktest.h>
#include <kernel/printk.h>
#include <lib/string.h>

extern const struct ktest __ktest_start[], __ktest_end[];

void ktest_fail(int *failures, const char *file, int line, const char *expr)
{
    printk("    FAILED %s:%d: %s\n", file, line, expr);
    (*failures)++;
}

int ktest_run_all(const char *filter)
{
    int failed_tests = 0, ran = 0;
    for (const struct ktest *t = __ktest_start; t < __ktest_end; t++) {
        if (filter && *filter && !strstr(t->name, filter)) continue;
        int failures = 0;
        t->fn(&failures);
        ran++;
        if (failures) failed_tests++;
        printk("ktest: %-32s %s\n", t->name, failures ? "FAIL" : "ok");
    }
    printk("ktest: %d tests, %d failed\n", ran, failed_tests);
    return failed_tests;
}
