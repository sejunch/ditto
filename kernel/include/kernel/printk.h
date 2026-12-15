/* printk.h: kernel logging.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_PRINTK_H
#define KERNEL_PRINTK_H

#include <kernel/types.h>

/* A console receives every printk line and (for the tty) user output. */
struct console {
    const char *name;
    void (*write)(struct console *c, const char *s, size_t n);
    struct console *next;
};

void console_register(struct console *c);
void console_write(const char *s, size_t n);
/* Write to one console only (a tty on the same device as a console). */
void console_write_to(struct console *c, const char *s, size_t n);

/* fn(arg) with the console lock held: nothing is drawn meanwhile. */
void console_run_locked(void (*fn)(void *), void *arg);

int printk(const char *fmt, ...) __printf(1, 2);
int vprintk(const char *fmt, va_list ap);

/* The last LOG_BUF_SIZE bytes of kernel output, for `dmesg`. */
#define LOG_BUF_SIZE (64 * 1024)
size_t log_read(char *buf, size_t size);

__noreturn void panic(const char *fmt, ...) __printf(1, 2);

#define pr_info(fmt, ...) printk(fmt "\n", ##__VA_ARGS__)
#define pr_warn(fmt, ...) printk("warning: " fmt "\n", ##__VA_ARGS__)
#define pr_err(fmt, ...)  printk("error: " fmt "\n", ##__VA_ARGS__)

#define BUG_ON(cond) do { \
    if (unlikely(cond)) panic("BUG_ON(%s) at %s:%d", #cond, __FILE__, __LINE__); \
} while (0)

#define assert(cond) do { \
    if (unlikely(!(cond))) panic("assertion failed: %s at %s:%d", #cond, __FILE__, __LINE__); \
} while (0)

/* `ktest` or `panic=exit`: panics and init exiting leave QEMU. */
extern bool panic_exits_qemu;

#endif
