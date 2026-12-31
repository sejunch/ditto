/*
 * linux/printk.h: printk and pr_* into Ditto's kernel log.
 *
 * The log level prefix (KERN_ERR, ...) is taken off; the text goes to
 * the log as it is (Linux's callers end their lines with "\n").
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_PRINTK_H
#define _LKPI_LINUX_PRINTK_H
#include <linux/compiler.h>
#include <linux/types.h>
#include <stdarg.h>

#define KERN_SOH        "\001"
#define KERN_SOH_ASCII  '\001'
#define KERN_EMERG      KERN_SOH "0"
#define KERN_ALERT      KERN_SOH "1"
#define KERN_CRIT       KERN_SOH "2"
#define KERN_ERR        KERN_SOH "3"
#define KERN_WARNING    KERN_SOH "4"
#define KERN_NOTICE     KERN_SOH "5"
#define KERN_INFO       KERN_SOH "6"
#define KERN_DEBUG      KERN_SOH "7"
#define KERN_DEFAULT    ""
#define KERN_CONT       KERN_SOH "c"
#define LOGLEVEL_DEFAULT -1
#define LOGLEVEL_EMERG   0
#define LOGLEVEL_ALERT   1
#define LOGLEVEL_CRIT    2
#define LOGLEVEL_ERR     3
#define LOGLEVEL_WARNING 4
#define LOGLEVEL_NOTICE  5
#define LOGLEVEL_INFO    6
#define LOGLEVEL_DEBUG   7
#define CONSOLE_LOGLEVEL_DEFAULT 7

int lkpi_vprintk(const char *fmt, va_list ap);
__printf(1, 2) int lkpi_printk(const char *fmt, ...);
void lkpi_dump_stack(void);

static inline int vprintk(const char *fmt, va_list ap) { return lkpi_vprintk(fmt, ap); }
#define printk(fmt, ...)        lkpi_printk(fmt, ##__VA_ARGS__)
#define printk_deferred(fmt, ...) lkpi_printk(fmt, ##__VA_ARGS__)
#define dump_stack()            lkpi_dump_stack()
#define no_printk(fmt, ...)     ({ if (0) lkpi_printk(fmt, ##__VA_ARGS__); 0; })

#ifndef pr_fmt
#define pr_fmt(fmt) fmt
#endif
#define pr_emerg(fmt, ...)   printk(KERN_EMERG pr_fmt(fmt), ##__VA_ARGS__)
#define pr_alert(fmt, ...)   printk(KERN_ALERT pr_fmt(fmt), ##__VA_ARGS__)
#define pr_crit(fmt, ...)    printk(KERN_CRIT pr_fmt(fmt), ##__VA_ARGS__)
#define pr_err(fmt, ...)     printk(KERN_ERR pr_fmt(fmt), ##__VA_ARGS__)
#define pr_warn(fmt, ...)    printk(KERN_WARNING pr_fmt(fmt), ##__VA_ARGS__)
#define pr_warning(fmt, ...) pr_warn(fmt, ##__VA_ARGS__)
#define pr_notice(fmt, ...)  printk(KERN_NOTICE pr_fmt(fmt), ##__VA_ARGS__)
#define pr_info(fmt, ...)    printk(KERN_INFO pr_fmt(fmt), ##__VA_ARGS__)
#define pr_cont(fmt, ...)    printk(KERN_CONT fmt, ##__VA_ARGS__)
#ifdef DEBUG
#define pr_debug(fmt, ...)   printk(KERN_DEBUG pr_fmt(fmt), ##__VA_ARGS__)
#else
#define pr_debug(fmt, ...)   no_printk(KERN_DEBUG pr_fmt(fmt), ##__VA_ARGS__)
#endif
#define pr_devel(fmt, ...)   pr_debug(fmt, ##__VA_ARGS__)

#define printk_once(fmt, ...) ({ static bool __done; bool __first = !__done; \
        if (__first) { __done = true; printk(fmt, ##__VA_ARGS__); } __first; })
#define pr_err_once(fmt, ...)    printk_once(KERN_ERR pr_fmt(fmt), ##__VA_ARGS__)
#define pr_warn_once(fmt, ...)   printk_once(KERN_WARNING pr_fmt(fmt), ##__VA_ARGS__)
#define pr_info_once(fmt, ...)   printk_once(KERN_INFO pr_fmt(fmt), ##__VA_ARGS__)
#define pr_notice_once(fmt, ...) printk_once(KERN_NOTICE pr_fmt(fmt), ##__VA_ARGS__)
#define pr_debug_once(fmt, ...)  pr_debug(fmt, ##__VA_ARGS__)
/* No rate limit yet: every message is printed. */
#define printk_ratelimit()        1
#define printk_ratelimited(fmt, ...) printk(fmt, ##__VA_ARGS__)
#define pr_err_ratelimited(fmt, ...)    pr_err(fmt, ##__VA_ARGS__)
#define pr_warn_ratelimited(fmt, ...)   pr_warn(fmt, ##__VA_ARGS__)
#define pr_info_ratelimited(fmt, ...)   pr_info(fmt, ##__VA_ARGS__)
#define pr_notice_ratelimited(fmt, ...) pr_notice(fmt, ##__VA_ARGS__)
#define pr_debug_ratelimited(fmt, ...)  pr_debug(fmt, ##__VA_ARGS__)

#endif
