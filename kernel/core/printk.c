/*
 * printk.c: kernel log, consoles and panic.
 *
 * Each printk is formatted into a line buffer first and then written to
 * every console and to the log ring in one piece, so lines from different
 * CPUs or interrupt handlers never interleave mid-line.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/printk.h>
#include <kernel/serial.h>
#include <kernel/spinlock.h>
#include <lib/format.h>
#include <lib/string.h>
#include <arch/cpu.h>

static struct console *consoles;
static spinlock_t console_lock = SPINLOCK_INIT("console");

static char log_buf[LOG_BUF_SIZE];
static size_t log_head;     /* total bytes ever written */

void console_register(struct console *c)
{
    uint64_t f = spin_lock_irqsave(&console_lock);
    struct console **pp = &consoles;
    while (*pp) pp = &(*pp)->next;
    c->next = NULL;
    *pp = c;
    spin_unlock_irqrestore(&console_lock, f);
}

static void write_locked(const char *s, size_t n)
{
    for (struct console *c = consoles; c; c = c->next) c->write(c, s, n);
}

void console_write(const char *s, size_t n)
{
    uint64_t f = spin_lock_irqsave(&console_lock);
    write_locked(s, n);
    spin_unlock_irqrestore(&console_lock, f);
}

void console_write_to(struct console *c, const char *s, size_t n)
{
    uint64_t f = spin_lock_irqsave(&console_lock);
    c->write(c, s, n);
    spin_unlock_irqrestore(&console_lock, f);
}

void console_run_locked(void (*fn)(void *), void *arg)
{
    uint64_t f = spin_lock_irqsave(&console_lock);
    fn(arg);
    spin_unlock_irqrestore(&console_lock, f);
}

static void log_append(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) log_buf[(log_head + i) % LOG_BUF_SIZE] = s[i];
    log_head += n;
}

size_t log_read(char *buf, size_t size)
{
    uint64_t f = spin_lock_irqsave(&console_lock);
    size_t avail = log_head < LOG_BUF_SIZE ? log_head : LOG_BUF_SIZE;
    size_t n = avail < size ? avail : size;
    size_t start = log_head - n;
    for (size_t i = 0; i < n; i++) buf[i] = log_buf[(start + i) % LOG_BUF_SIZE];
    spin_unlock_irqrestore(&console_lock, f);
    return n;
}

struct line {
    char buf[512];
    size_t len;
    bool truncated;
};

static void line_sink(void *ctx, const char *s, size_t n)
{
    struct line *l = ctx;
    size_t room = sizeof l->buf - l->len;
    if (n > room) { n = room; l->truncated = true; }
    memcpy(l->buf + l->len, s, n);
    l->len += n;
}

int vprintk(const char *fmt, va_list ap)
{
    struct line l;
    l.len = 0;
    l.truncated = false;
    int n = vformat(line_sink, &l, fmt, ap);
    if (l.truncated) {
        static const char mark[] = "...\n";
        memcpy(l.buf + sizeof l.buf - (sizeof mark - 1), mark, sizeof mark - 1);
    }
    uint64_t f = spin_lock_irqsave(&console_lock);
    log_append(l.buf, l.len);
    write_locked(l.buf, l.len);
    spin_unlock_irqrestore(&console_lock, f);
    return n;
}

int printk(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vprintk(fmt, ap);
    va_end(ap);
    return n;
}

void arch_backtrace(uint64_t rbp);
void arch_halt_others(void);

/* Set by `ktest`/`panic=exit` boot options: leave QEMU instead of halting,
 * so automated runs fail fast.  QEMU's isa-debug-exit reports 2 as 5. */
bool panic_exits_qemu;

__noreturn void panic(const char *fmt, ...)
{
    static volatile int in_panic;
    cli();
    if (__atomic_exchange_n(&in_panic, 1, __ATOMIC_SEQ_CST)) {
        for (;;) hlt();
    }
    arch_halt_others();
    /* Never deadlock on the console lock we may already hold. */
    console_lock = (spinlock_t)SPINLOCK_INIT("console");
    serial_break_locks();

    va_list ap;
    va_start(ap, fmt);
    printk("\n*** KERNEL PANIC: ");
    vprintk(fmt, ap);
    va_end(ap);
    printk("\n");
    arch_backtrace((uint64_t)__builtin_frame_address(0));
    printk("*** system halted\n");
    if (panic_exits_qemu)
        __asm__ volatile("outl %0, %1" :: "a"(2u), "Nd"((uint16_t)0xF4));
    for (;;) hlt();
}
