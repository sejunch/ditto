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
 * Keyboard input arrives from the keyboard driver (ps2kbd.c) through the
 * vt_key_* calls below.  In Hangul mode letter keys go through the 2-set
 * (두벌식) input method (lib/hangul.c): the syllable being typed is drawn
 * at the cursor in reverse video, and only finished syllables reach the
 * program, as UTF-8, the way the IME of any other system works.  The
 * 한/영 key, Right Alt or Shift+Space switches between Hangul and Latin.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/tty.h>
#include <kernel/fbcon.h>
#include <kernel/vmm.h>
#include <kernel/printk.h>
#include <kernel/term.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <lib/hangul.h>
#include <lib/utf8.h>
#include <kernel/errno.h>
#include <kernel/uaccess.h>
#include <uapi/linux/kd.h>

struct screen *vga_text_screen(void);

static struct term vt_term;
static struct cell vt_cells[FBCON_MAX_COLS * FBCON_MAX_ROWS];
static struct tty vt_tty;
static bool vt_tty_ready;

/* Kernel messages end lines with a bare LF; the screen needs CR LF. */
static void write_lines(const char *s, size_t n)
{
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '\n') continue;
        term_write(&vt_term, s + start, i - start);
        term_write(&vt_term, "\r\n", 2);
        start = i + 1;
    }
    term_write(&vt_term, s + start, n - start);
}

static void screen_console_write(struct console *c, const char *s, size_t n)
{
    (void)c;
    write_lines(s, n);
}

static struct console screen_console = { .name = "screen", .write = screen_console_write };

/* tty1's own output: the line discipline already turned LF into CR LF. */
static void screen_tty_write(struct console *c, const char *s, size_t n)
{
    (void)c;
    term_write(&vt_term, s, n);
}

static struct console screen_tty = { .name = "tty1", .write = screen_tty_write };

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
    term_init(&vt_term, vga_text_screen(), vt_cells);
    console_register(&screen_console);
}

struct switch_arg { struct screen *scr; const char *log; size_t n; };

static void do_switch(void *p)
{
    struct switch_arg *a = p;
    struct term old = vt_term;
    a->scr->cursor_tall = old.scr->cursor_tall;
    term_init(&vt_term, a->scr, vt_cells);
    vt_term.reply = old.reply;
    write_lines(a->log, a->n);
}

void vt_switch_screen(struct screen *scr)
{
    /* The log so far, drawn again on the new screen. */
    char *log = vmalloc(LOG_BUF_SIZE);
    struct switch_arg a = { scr, log, log ? log_read(log, LOG_BUF_SIZE) : 0 };
    if (!log) a.log = "";
    console_run_locked(do_switch, &a);
    if (log) vfree(log);
    if (vt_tty_ready) {
        vt_tty.winsize.ws_col = (uint16_t)scr->cols;
        vt_tty.winsize.ws_row = (uint16_t)scr->rows;
    }
}

/* ---- keyboard input (interrupt context) ---- */

static struct hangul_ime ime;
static bool hangul_mode;
static spinlock_t ime_lock = SPINLOCK_INIT("vt ime");

static void set_overlay(void *p)
{
    term_set_overlay(&vt_term, *(uint32_t *)p);
}

/* Show what is being typed (ime_lock held). */
static void show_preedit(void)
{
    uint32_t ch = hangul_preedit(&ime);
    console_run_locked(set_overlay, &ch);
}

static void send_cp(uint32_t cp)
{
    char b[4];
    int n = utf8_encode(cp, b);
    if (vt_tty_ready) tty_receive(&vt_tty, (const uint8_t *)b, (size_t)n);
}

/* Finish the syllable being typed, if any (ime_lock held). */
static void commit_preedit(void)
{
    uint32_t c = hangul_flush(&ime);
    if (!c) return;
    show_preedit();
    send_cp(c);
}

void vt_key_text(const char *s, size_t n)
{
    uint64_t f = spin_lock_irqsave(&ime_lock);
    commit_preedit();
    if (vt_tty_ready) tty_receive(&vt_tty, (const uint8_t *)s, n);
    spin_unlock_irqrestore(&ime_lock, f);
}

void vt_key_letter(char lower, bool shift, bool caps)
{
    uint64_t f = spin_lock_irqsave(&ime_lock);
    if (hangul_mode) {
        /* Shift picks the double consonants; Caps Lock means nothing here. */
        uint32_t c[2];
        int nc;
        char k = shift ? (char)(lower - 'a' + 'A') : lower;
        if (hangul_key(&ime, k, c, &nc)) {
            show_preedit();
            for (int i = 0; i < nc; i++) send_cp(c[i]);
            spin_unlock_irqrestore(&ime_lock, f);
            return;
        }
    }
    char ch = shift != caps ? (char)(lower - 'a' + 'A') : lower;
    commit_preedit();
    if (vt_tty_ready) tty_receive(&vt_tty, (const uint8_t *)&ch, 1);
    spin_unlock_irqrestore(&ime_lock, f);
}

void vt_key_backspace(void)
{
    uint64_t f = spin_lock_irqsave(&ime_lock);
    if (hangul_backspace(&ime)) {
        show_preedit();
    } else {
        static const char del = 0x7f;
        if (vt_tty_ready) tty_receive(&vt_tty, (const uint8_t *)&del, 1);
    }
    spin_unlock_irqrestore(&ime_lock, f);
}

static void show_mode(void *p)
{
    (void)p;
    vt_term.scr->cursor_tall = hangul_mode;
    term_set_overlay(&vt_term, vt_term.overlay);    /* draws the cursor again */
}

void vt_key_hangul(void)
{
    uint64_t f = spin_lock_irqsave(&ime_lock);
    commit_preedit();
    hangul_mode = !hangul_mode;
    console_run_locked(show_mode, NULL);
    spin_unlock_irqrestore(&ime_lock, f);
}

bool vt_hangul_mode(void)
{
    return hangul_mode;
}

/* ---- tty driver: drawing is synchronous, so there is always room ---- */

static size_t vt_write(struct tty *t, const uint8_t *s, size_t n)
{
    console_write_to(&screen_tty, (const char *)s, n);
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

/* ---- console mode: text, or a program's picture (KDSETMODE) ---- */

static int vt_mode;             /* KD_TEXT or KD_GRAPHICS */
static volatile int kbd_mode = K_UNICODE;

bool vt_keyboard_raw(void) { return kbd_mode == K_MEDIUMRAW; }

void vt_key_raw(uint8_t code)
{
    if (vt_tty_ready) tty_receive(&vt_tty, &code, 1);
}

void vt_reset_console(void)
{
    kbd_mode = K_UNICODE;
    vt_set_mode(KD_TEXT);
}

static void set_mode_locked(void *p)
{
    int m = *(int *)p;
    vt_mode = m;
    fbcon_set_graphics(m == KD_GRAPHICS);
}

int vt_get_mode(void) { return vt_mode; }

void vt_set_mode(int mode)
{
    if (mode != KD_TEXT && mode != KD_GRAPHICS) return;
    console_run_locked(set_mode_locked, &mode);
}

int64_t vt_kd_ioctl(struct tty *t, uint32_t cmd, uint64_t arg)
{
    if (t != &vt_tty) return -ENOTTY;           /* only the screen has modes */
    switch (cmd) {
    case KDGKBTYPE: {
        uint8_t k = KB_101;
        return copy_to_user((void *)arg, &k, 1) ? -EFAULT : 0;
    }
    case KDGETMODE: {
        int m = vt_mode;
        return copy_to_user((void *)arg, &m, sizeof m) ? -EFAULT : 0;
    }
    case KDSETMODE:
        if (arg != KD_TEXT && arg != KD_GRAPHICS) return -EINVAL;
        vt_set_mode((int)arg);
        return 0;
    case KDKBDREP: {
        /* Key repeat for every keyboard; a field below 0 is only read. */
        struct kbd_repeat r;
        if (copy_from_user(&r, (void *)arg, sizeof r)) return -EFAULT;
        if (r.delay >= 0 || r.period >= 0) {
            if (!capable()) return -EPERM;
            kbd_set_repeat(&r.delay, &r.period);
        } else {
            kbd_get_repeat(&r.delay, &r.period);
        }
        return copy_to_user((void *)arg, &r, sizeof r) ? -EFAULT : 0;
    }
    case KDGKBMODE: {
        int m = kbd_mode;
        return copy_to_user((void *)arg, &m, sizeof m) ? -EFAULT : 0;
    }
    case KDSKBMODE:
        /* Text (UTF-8, Hangul composed here), or key codes for a program
         * with its own keymap.  K_XLATE is taken as text. */
        if (arg == K_UNICODE || arg == K_XLATE) {
            uint64_t f = spin_lock_irqsave(&ime_lock);
            hangul_flush(&ime);
            show_preedit();
            kbd_mode = K_UNICODE;
            spin_unlock_irqrestore(&ime_lock, f);
            return 0;
        }
        if (arg == K_MEDIUMRAW) {
            uint64_t f = spin_lock_irqsave(&ime_lock);
            commit_preedit();
            kbd_mode = K_MEDIUMRAW;
            spin_unlock_irqrestore(&ime_lock, f);
            return 0;
        }
        return -EINVAL;
    }
    return -ENOTTY;
}
