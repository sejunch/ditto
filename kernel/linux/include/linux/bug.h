/*
 * linux/bug.h: BUG, WARN and build-time checks.
 *
 * BUG() is a Ditto panic; WARN prints the condition, the place and a
 * backtrace, and goes on.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_BUG_H
#define _LKPI_LINUX_BUG_H
#include <linux/build_bug.h>
#include <linux/compiler.h>
#include <linux/printk.h>

__noreturn void lkpi_bug(const char *what, const char *file, int line);
void lkpi_warn(const char *file, int line);

#define BUG() lkpi_bug("BUG()", __FILE__, __LINE__)
#define BUG_ON(cond) do { if (unlikely(cond)) lkpi_bug("BUG_ON(" #cond ")", __FILE__, __LINE__); } while (0)

#define WARN_ON(cond) ({ int __ret = !!(cond); \
        if (unlikely(__ret)) { printk(KERN_WARNING "WARN_ON(%s)\n", #cond); lkpi_warn(__FILE__, __LINE__); } \
        unlikely(__ret); })
#define WARN(cond, fmt, ...) ({ int __ret = !!(cond); \
        if (unlikely(__ret)) { printk(KERN_WARNING fmt, ##__VA_ARGS__); lkpi_warn(__FILE__, __LINE__); } \
        unlikely(__ret); })
#define WARN_ON_ONCE(cond) ({ static bool __warned; int __ret = !!(cond); \
        if (unlikely(__ret) && !__warned) { __warned = true; \
            printk(KERN_WARNING "WARN_ON_ONCE(%s)\n", #cond); lkpi_warn(__FILE__, __LINE__); } \
        unlikely(__ret); })
#define WARN_ONCE(cond, fmt, ...) ({ static bool __warned; int __ret = !!(cond); \
        if (unlikely(__ret) && !__warned) { __warned = true; \
            printk(KERN_WARNING fmt, ##__VA_ARGS__); lkpi_warn(__FILE__, __LINE__); } \
        unlikely(__ret); })
#define WARN_TAINT(cond, taint, fmt, ...) WARN(cond, fmt, ##__VA_ARGS__)
#define WARN_TAINT_ONCE(cond, taint, fmt, ...) WARN_ONCE(cond, fmt, ##__VA_ARGS__)
#define BUILD_BUG_ON_INVALID(e) ((void)(sizeof((long)(e))))
#endif
