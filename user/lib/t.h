/*
 * t.h: a tiny test framework for user-space tests.
 *
 * Each test program is a list of T(name) functions.  A failed CHECK prints
 * the file, line and expression (and errno, when set) and marks the test
 * failed; the program's exit status is the number of failed tests, which
 * /sbin/utest turns into PASS or FAIL.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_T_H
#define DITTO_T_H

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int t_failed_checks;

#define CHECK(cond) do { \
    if (!(cond)) { \
        int e_ = errno; \
        printf("    %s:%d: CHECK(%s) failed", __FILE__, __LINE__, #cond); \
        if (e_) printf(" (errno %d: %s)", e_, strerror(e_)); \
        printf("\n"); \
        t_failed_checks++; \
    } \
} while (0)

/* CHECK_EQ prints both sides, which usually explains the failure. */
#define CHECK_EQ(a, b) do { \
    long long a_ = (long long)(a), b_ = (long long)(b); \
    if (a_ != b_) { \
        int e_ = errno; \
        printf("    %s:%d: %s == %s failed: %lld != %lld", __FILE__, __LINE__, \
               #a, #b, a_, b_); \
        if (e_) printf(" (errno %d: %s)", e_, strerror(e_)); \
        printf("\n"); \
        t_failed_checks++; \
    } \
} while (0)

/* A call that must fail with a given errno. */
#define CHECK_ERR(call, err) do { \
    errno = 0; \
    long long r_ = (long long)(call); \
    if (r_ != -1 || errno != (err)) { \
        printf("    %s:%d: %s: expected -1/%s, got %lld/errno %d\n", __FILE__, \
               __LINE__, #call, #err, r_, errno); \
        t_failed_checks++; \
    } \
} while (0)

typedef void (*t_fn)(void);
struct t_case { const char *name; t_fn fn; };

#define T(name) static void t_##name(void)
#define TCASE(name) { #name, t_##name }

/* Runs every case and returns the number that failed. */
static inline int t_run(const char *suite, const struct t_case *cases, int n)
{
    int failed = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 0; i < n; i++) {
        int before = t_failed_checks;
        errno = 0;
        cases[i].fn();
        bool ok = t_failed_checks == before;
        printf("  %s %s.%s\n", ok ? "ok  " : "FAIL", suite, cases[i].name);
        if (!ok) failed++;
    }
    return failed;
}

#define T_MAIN(suite, ...) \
    int main(void) \
    { \
        static const struct t_case cases_[] = { __VA_ARGS__ }; \
        return t_run(suite, cases_, (int)(sizeof cases_ / sizeof cases_[0])); \
    }

#endif
