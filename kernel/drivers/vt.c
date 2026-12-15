/*
 * vt.c: the screen as a terminal, /dev/tty1.
 *
 * The screen is two things at once: the kernel console that printk
 * writes to from the first instruction of boot, and /dev/tty1, a
 * terminal programs read and write.  Both draw through the same
 * terminal emulator (term.c) under the console lock, so a kernel message
 * and program output never tear each other's escape sequences.
 *
 * The terminal sometimes answers (a cursor position report for CSI 6 n).
 * The answer is typed into tty1's input as if from the keyboard, from a
 * timer, because the emulator runs with the console lock held and the
 * line discipline must not be entered from there.
 *
 * Keyboard input comes with the PS/2 and framebuffer console work; until
 * then tty1 is output only, and the serial port is the way in.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/tty.h>
#include <kernel/printk.h>
#include <kernel/term.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

struct screen *vga_text_screen(void);

static struct term vt_term;
static struct tty vt_tty;
static bool vt_tty_ready;

static void screen_console_write(struct console *c, const char *s, size_t n)
{
    (void)c;
    term_write(&vt_term, s, n);
}

static struct console screen_console = { .name = "screen", .write = screen_console_write };

/* ---- answers from the terminal (console lock held) ---- */

static char reply_buf[64];
static size_t reply_len;
static spinlock_t reply_lock = SPINLOCK_INIT("vt reply");
static struct ktimer reply_timer;

static void reply_deliver(struct ktimer *k)
{
    char buf[sizeof reply_buf];
    uint64_t f = spin_lock_irqsave(&reply_lock);
    size_t n = reply_len;
    for (size_t i = 0; i < n; i++) buf[i] = reply_buf[i];
    reply_len = 0;
    spin_unlock_irqrestore(&reply_lock, f);
    if (n && vt_tty_ready) tty_receive(&vt_tty, (const uint8_t *)buf, n);
}

static void vt_reply(struct term *t, const char *s, size_t n)
{
    uint64_t f = spin_lock_irqsave(&reply_lock);
    for (size_t i = 0; i < n && reply_len < sizeof reply_buf; i++) reply_buf[reply_len++] = s[i];
    spin_unlock_irqrestore(&reply_lock, f);
    ktimer_arm(&reply_timer, 1);
}

void vt_early_init(void)
{
    term_init(&vt_term, vga_text_screen());
    console_register(&screen_console);
}

/* ---- tty driver: drawing is synchronous, so there is always room ---- */

static size_t vt_write(struct tty *t, const uint8_t *s, size_t n)
{
    console_write_to(&screen_console, (const char *)s, n);
    return n;
}

static size_t vt_write_room(struct tty *t) { return 4096; }

static const struct tty_ops vt_ops = {
    .write = vt_write,
    .write_room = vt_write_room,
};

void vt_tty_init(void)
{
    ktimer_init(&reply_timer, reply_deliver, NULL);
    tty_init(&vt_tty, "tty1", MKDEV(TTY_MAJOR, 1), &vt_ops);
    vt_tty.winsize.ws_col = (uint16_t)vt_term.scr->cols;
    vt_tty.winsize.ws_row = (uint16_t)vt_term.scr->rows;
    vt_term.reply = vt_reply;
    vt_tty_ready = true;
    tty_register(&vt_tty);
}
