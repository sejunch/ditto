/*
 * n_tty.c: the terminal line discipline.
 *
 * Everything POSIX calls the "general terminal interface" happens here:
 *
 *   input     ICRNL/INLCR/IGNCR, ISTRIP, IXON flow control (^S ^Q),
 *             signals from ISIG characters (^C ^\ ^Z), and, in canonical
 *             mode, the line editor: ERASE, WERASE, KILL, REPRINT, LNEXT,
 *             EOF, EOL and EOL2
 *   echo      ECHO, ECHOE, ECHOK, ECHOKE, ECHONL, ECHOCTL, ECHOPRT
 *   reading   one line at a time in canonical mode; VMIN/VTIME otherwise
 *   output    OPOST: ONLCR, OCRNL, ONOCR, ONLRET, OLCUC, tab expansion
 *
 * The line editor knows how wide characters are.  With IUTF8 (on by
 * default) ERASE takes out a whole UTF-8 character, and the echo backs
 * up as many columns as the character took: two for a Hangul syllable,
 * so "한글" erases cleanly instead of leaving half a character behind.
 * Tabs erase back to the column they started from.
 *
 * The input buffer is one ring of N_TTY_BUF bytes with a flag per byte.
 * rtail..canon_head is ready to read; canon_head..rhead is the line still
 * being edited (always empty outside canonical mode).  A line ends at a
 * byte flagged TTYF_DELIM; the EOF character is stored too, flagged
 * TTYF_EOF, so that ^D at the start of a line reads as end of file and
 * ^D in the middle pushes the line out without a newline.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/tty.h>
#include <kernel/errno.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <lib/string.h>
#include <lib/utf8.h>

#define I_(t, f) ((t)->termios.c_iflag & (f))
#define O_(t, f) ((t)->termios.c_oflag & (f))
#define L_(t, f) ((t)->termios.c_lflag & (f))

static inline uint32_t idx(uint32_t i) { return i % N_TTY_BUF; }
static inline uint32_t rcount(const struct tty *t) { return t->rhead - t->rtail; }

static inline bool is_cc(const struct tty *t, uint8_t c, int which)
{
    uint8_t v = t->termios.c_cc[which];
    return v != _POSIX_VDISABLE && c == v;
}

static inline bool is_cont(const struct tty *t, uint8_t c)
{
    return I_(t, IUTF8) && utf8_is_cont(c);
}

/* ---- output processing ---- */

/* Advance the column for one output byte that is part of a UTF-8 text. */
static void column_utf8(struct tty *t, uint8_t c)
{
    if (utf8_is_cont(c)) {
        if (t->out_utf8_len == 0 || t->out_utf8_len >= 4) return;
        t->out_utf8[t->out_utf8_len++] = c;
        if (t->out_utf8_len < utf8_seq_len(t->out_utf8[0])) return;
        uint32_t cp;
        utf8_decode(t->out_utf8, (size_t)t->out_utf8_len, &cp);
        int w = wcwidth_cp(cp);
        if (w > 0) t->column += (uint32_t)w;
        t->out_utf8_len = 0;
        return;
    }
    t->out_utf8_len = 0;
    if (utf8_seq_len(c) == 1) { t->column++; return; }  /* not a valid lead: one cell */
    t->out_utf8[0] = c;
    t->out_utf8_len = 1;
}

/* Output processing of one byte into out[] (at most 8 bytes); returns the
 * number of bytes to send.  Keeps t->column for tab expansion and erase.
 * Called with t->output_lock held. */
static size_t opost_char(struct tty *t, uint8_t c, uint8_t *out)
{
    bool post = O_(t, OPOST);
    if (c < 0x80) t->out_utf8_len = 0;
    switch (c) {
    case '\n':
        if (post && O_(t, ONLRET)) t->column = 0;
        if (post && O_(t, ONLCR)) {
            out[0] = '\r';
            out[1] = '\n';
            t->column = 0;
            return 2;
        }
        break;
    case '\r':
        if (post && O_(t, ONOCR) && t->column == 0) return 0;
        if (post && O_(t, OCRNL)) {
            c = '\n';
            if (O_(t, ONLRET)) t->column = 0;
            break;
        }
        t->column = 0;
        break;
    case '\t': {
        uint32_t spaces = 8 - (t->column & 7);
        t->column += spaces;
        if (post && (t->termios.c_oflag & TABDLY) == XTABS) {
            memset(out, ' ', spaces);
            return spaces;
        }
        break;
    }
    case '\b':
        if (t->column > 0) t->column--;
        break;
    default:
        if (c < 0x20 || c == 0x7F) break;           /* other controls take no column */
        if (c < 0x80) {
            if (post && O_(t, OLCUC) && c >= 'a' && c <= 'z') c -= 32;
            t->column++;
        } else {
            column_utf8(t, c);
        }
    }
    out[0] = c;
    return 1;
}

/* Send bytes through output processing without waiting: what the driver
 * cannot take now is dropped.  For echo, which runs in interrupt context.
 * Called with t->output_lock held. */
static void output_nowait(struct tty *t, const uint8_t *s, size_t n)
{
    uint8_t buf[64];
    size_t len = 0;
    for (size_t i = 0; i < n; i++) {
        if (len > sizeof buf - 8) {
            t->ops->write(t, buf, len);
            len = 0;
        }
        len += opost_char(t, s[i], buf + len);
    }
    if (len) t->ops->write(t, buf, len);
}

void n_tty_output_kernel(struct tty *t, const char *s, size_t n)
{
    uint64_t f = spin_lock_irqsave(&t->output_lock);
    output_nowait(t, (const uint8_t *)s, n);
    spin_unlock_irqrestore(&t->output_lock, f);
}

/* ---- echo (t->lock held) ---- */

static void echo_raw(struct tty *t, const uint8_t *s, size_t n)
{
    /* A pty master never echoes: its echo would feed the slave, whose
     * echo feeds the master again, while this lock is held. */
    if (t->is_pty_master) return;
    spin_lock(&t->output_lock);
    output_nowait(t, s, n);
    spin_unlock(&t->output_lock);
}

static void echo_str(struct tty *t, const char *s)
{
    echo_raw(t, (const uint8_t *)s, strlen(s));
}

/* Echo one input byte; with ECHOCTL a control character shows as ^X. */
static void echo_char(struct tty *t, uint8_t c)
{
    if (L_(t, ECHOCTL) && ((c < 0x20 && c != '\t' && c != '\n') || c == 0x7F)) {
        uint8_t b[2] = { '^', (uint8_t)(c ^ 0100) };
        echo_raw(t, b, 2);
    } else {
        echo_raw(t, &c, 1);
    }
}

static void finish_erasing(struct tty *t)
{
    if (t->erasing) {
        echo_str(t, "/");
        t->erasing = false;
    }
}

static uint32_t current_column(struct tty *t)
{
    spin_lock(&t->output_lock);
    uint32_t c = t->column;
    spin_unlock(&t->output_lock);
    return c;
}

/* ---- the input buffer (t->lock held) ---- */

static void put_byte(struct tty *t, uint8_t c, uint8_t flags)
{
    uint32_t i = idx(t->rhead);
    t->rbuf[i] = c;
    t->rflags[i] = flags;
    t->rhead++;
}

struct rx_state {
    uint64_t signals;       /* SIGBIT of each signal for the foreground group */
    bool wake_readers, wake_writers, flushed;
};

static void commit_line(struct tty *t, uint8_t c, uint8_t flags, struct rx_state *rx)
{
    if (rcount(t) >= N_TTY_BUF) return;
    put_byte(t, c, flags | TTYF_DELIM);
    t->canon_head = t->rhead;
    rx->wake_readers = true;
}

/* Display width of the input character at [start, end) when echoed. */
static uint32_t echo_width(struct tty *t, uint32_t start, uint32_t end)
{
    uint8_t c = t->rbuf[idx(start)];
    if (end - start == 1) {
        if (c < 0x20 || c == 0x7F) return L_(t, ECHOCTL) ? 2 : 0;
        return 1;
    }
    uint8_t seq[4];
    uint32_t n = end - start > 4 ? 4 : end - start;
    for (uint32_t i = 0; i < n; i++) seq[i] = t->rbuf[idx(start + i)];
    uint32_t cp;
    utf8_decode(seq, n, &cp);
    int w = wcwidth_cp(cp);
    return w > 0 ? (uint32_t)w : 0;
}

/* Column at which the input byte at position `upto` would be echoed. */
static uint32_t column_at(struct tty *t, uint32_t upto)
{
    uint32_t col = t->canon_column;
    uint32_t i = t->canon_head;
    while (i != upto) {
        uint8_t c = t->rbuf[idx(i)];
        uint32_t end = i + 1;
        if (I_(t, IUTF8) && !utf8_is_cont(c))
            while (end != upto && utf8_is_cont(t->rbuf[idx(end)])) end++;
        if (c == '\t') col = (col | 7) + 1;
        else if (!is_cont(t, c)) col += echo_width(t, i, end);
        i = end;
    }
    return col;
}

enum erase_kind { ERASE, WERASE, KILL };

static void eraser(struct tty *t, uint8_t c, enum erase_kind kind)
{
    if (t->rhead == t->canon_head) return;      /* nothing on this line */

    if (kind == KILL) {
        if (!L_(t, ECHO)) {
            t->rhead = t->canon_head;
            return;
        }
        if (!L_(t, ECHOK) || !L_(t, ECHOKE) || !L_(t, ECHOE)) {
            t->rhead = t->canon_head;
            finish_erasing(t);
            echo_char(t, c);
            if (L_(t, ECHOK)) echo_str(t, "\n");
            return;
        }
    }

    int seen_word = 0;
    while (t->rhead != t->canon_head) {
        /* Back up over one whole character. */
        uint32_t end = t->rhead, start = end;
        uint8_t ch;
        do {
            start--;
            ch = t->rbuf[idx(start)];
        } while (is_cont(t, ch) && start != t->canon_head);
        if (is_cont(t, ch)) break;              /* never leave half a character */

        if (kind == WERASE) {
            bool word = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= 'A' && ch <= 'Z') || ch == '_' || ch >= 0x80;
            if (word) seen_word++;
            else if (seen_word) break;
        }

        if (L_(t, ECHO)) {
            if (L_(t, ECHOPRT)) {
                if (!t->erasing) {
                    echo_str(t, "\\");
                    t->erasing = true;
                }
                for (uint32_t i = start; i != end; i++) {
                    uint8_t b = t->rbuf[idx(i)];
                    if (i == start) echo_char(t, b);
                    else echo_raw(t, &b, 1);
                }
            } else if (kind == ERASE && !L_(t, ECHOE)) {
                echo_char(t, t->termios.c_cc[VERASE]);
            } else if (ch == '\t') {
                /* Back to where the tab started. */
                uint32_t from = column_at(t, start);
                uint32_t now = current_column(t);
                for (uint32_t n = now > from ? now - from : 0; n; n--) echo_str(t, "\b");
            } else {
                for (uint32_t w = echo_width(t, start, end); w; w--) echo_str(t, "\b \b");
            }
        }
        t->rhead = start;
        if (kind == ERASE) break;
    }
    if (t->rhead == t->canon_head && L_(t, ECHO)) finish_erasing(t);
}

static void reprint(struct tty *t, uint8_t c)
{
    if (!L_(t, ECHO)) return;
    finish_erasing(t);
    echo_char(t, c);
    echo_str(t, "\n");
    t->canon_column = current_column(t);
    for (uint32_t i = t->canon_head; i != t->rhead; i++) {
        uint8_t b = t->rbuf[idx(i)];
        if (is_cont(t, b)) echo_raw(t, &b, 1);
        else echo_char(t, b);
    }
}

static void flush_input_locked(struct tty *t)
{
    t->rtail = t->canon_head = t->rhead;
    t->lnext = false;
    t->erasing = false;
}

static void start_output_locked(struct tty *t, struct rx_state *rx)
{
    if (t->stopped) {
        t->stopped = false;
        rx->wake_writers = true;
    }
}

/* One received byte.  t->lock held. */
static void receive_char(struct tty *t, uint8_t c, struct rx_state *rx)
{
    if (I_(t, ISTRIP)) c &= 0x7F;
    if (I_(t, IUCLC) && L_(t, IEXTEN) && c >= 'A' && c <= 'Z') c += 32;

    if (t->lnext) {
        /* ^V: the byte goes in as it is, whatever it is. */
        t->lnext = false;
        if (L_(t, ICANON) && rcount(t) >= N_TTY_BUF - 1) return;
        if (!L_(t, ICANON) && rcount(t) >= N_TTY_BUF) return;
        if (L_(t, ECHO)) {
            if (L_(t, ECHOCTL)) echo_str(t, "\b");  /* over the '^' shown for ^V */
            echo_char(t, c);
        }
        put_byte(t, c, 0);
        if (!L_(t, ICANON)) {
            t->canon_head = t->rhead;
            rx->wake_readers = true;
        }
        return;
    }

    if (I_(t, IXON)) {
        if (is_cc(t, c, VSTOP) && is_cc(t, c, VSTART)) {
            /* START and STOP the same character: it toggles. */
            if (t->stopped) start_output_locked(t, rx);
            else t->stopped = true;
            return;
        }
        if (is_cc(t, c, VSTOP)) { t->stopped = true; return; }
        if (is_cc(t, c, VSTART)) { start_output_locked(t, rx); return; }
        if (t->stopped && I_(t, IXANY)) start_output_locked(t, rx);
    }

    if (L_(t, ISIG)) {
        int sig = is_cc(t, c, VINTR) ? SIGINT : is_cc(t, c, VQUIT) ? SIGQUIT
                : is_cc(t, c, VSUSP) ? SIGTSTP : 0;
        if (sig) {
            if (!L_(t, NOFLSH)) {
                flush_input_locked(t);
                rx->flushed = true;
            }
            if (I_(t, IXON)) start_output_locked(t, rx);
            if (L_(t, ECHO)) {
                finish_erasing(t);
                echo_char(t, c);
            }
            rx->signals |= SIGBIT(sig);
            return;
        }
    }

    if (c == '\r') {
        if (I_(t, IGNCR)) return;
        if (I_(t, ICRNL)) c = '\n';
    } else if (c == '\n' && I_(t, INLCR)) {
        c = '\r';
    }

    if (L_(t, ICANON)) {
        if (is_cc(t, c, VERASE)) { eraser(t, c, ERASE); return; }
        if (is_cc(t, c, VKILL)) { eraser(t, c, KILL); return; }
        if (L_(t, IEXTEN) && is_cc(t, c, VWERASE)) { eraser(t, c, WERASE); return; }
        if (L_(t, IEXTEN) && is_cc(t, c, VLNEXT)) {
            t->lnext = true;
            if (L_(t, ECHO)) {
                finish_erasing(t);
                if (L_(t, ECHOCTL)) echo_str(t, "^");
            }
            return;
        }
        if (L_(t, IEXTEN) && is_cc(t, c, VREPRINT)) { reprint(t, c); return; }
        if (c == '\n') {
            finish_erasing(t);
            if (L_(t, ECHO) || L_(t, ECHONL)) echo_str(t, "\n");
            commit_line(t, c, 0, rx);
            return;
        }
        if (is_cc(t, c, VEOF)) {
            finish_erasing(t);
            commit_line(t, c, TTYF_EOF, rx);
            return;
        }
        if (is_cc(t, c, VEOL) || (L_(t, IEXTEN) && is_cc(t, c, VEOL2))) {
            finish_erasing(t);
            if (L_(t, ECHO)) echo_char(t, c);
            commit_line(t, c, 0, rx);
            return;
        }
        /* An ordinary character: leave room for the line's end. */
        if (rcount(t) >= N_TTY_BUF - 1) {
            if (I_(t, IMAXBEL) && L_(t, ECHO)) echo_str(t, "\a");
            return;
        }
        finish_erasing(t);
        if (t->rhead == t->canon_head) t->canon_column = current_column(t);
        if (L_(t, ECHO)) {
            if (is_cont(t, c)) echo_raw(t, &c, 1);
            else echo_char(t, c);
        }
        put_byte(t, c, 0);
        return;
    }

    if (rcount(t) >= N_TTY_BUF) return;
    if (L_(t, ECHO)) {
        if (c >= 0x80 || c == '\n' || c == '\t' || !L_(t, ECHOCTL)) echo_raw(t, &c, 1);
        else echo_char(t, c);
    }
    put_byte(t, c, 0);
    t->canon_head = t->rhead;
    rx->wake_readers = true;
}

void tty_receive(struct tty *t, const uint8_t *buf, size_t n)
{
    struct rx_state rx = { 0 };
    uint64_t f = spin_lock_irqsave(&t->lock);
    if (!(t->termios.c_cflag & CREAD) && !t->link) {
        spin_unlock_irqrestore(&t->lock, f);
        return;
    }
    for (size_t i = 0; i < n; i++) receive_char(t, buf[i], &rx);
    spin_unlock_irqrestore(&t->lock, f);

    if (rx.wake_readers) wake_up(&t->read_wait);
    if (rx.wake_writers) wake_up(&t->write_wait);
    if (rx.flushed && t->ops->unthrottle) t->ops->unthrottle(t);
    for (int sig = 1; sig < 64; sig++)
        if (rx.signals & SIGBIT(sig)) tty_signal_pgrp(t, sig);
}

void tty_wakeup(struct tty *t)
{
    wake_up(&t->write_wait);
}

size_t n_tty_receive_room(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    uint32_t used = rcount(t);
    size_t room = used < N_TTY_BUF - 1 ? N_TTY_BUF - 1 - used : 0;
    /* A full buffer with no complete line would wait forever for a newline
     * that cannot fit: keep taking bytes (they are dropped) so it can. */
    if (room == 0 && L_(t, ICANON) && t->canon_head == t->rtail) room = 1;
    spin_unlock_irqrestore(&t->lock, f);
    return room;
}

/* ---- reading ---- */

static bool input_ready(struct tty *t)
{
    if (L_(t, ICANON)) return t->rtail != t->canon_head;
    return t->rtail != t->rhead;
}

uint32_t n_tty_inq(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    uint32_t n = 0;
    if (L_(t, ICANON)) {
        for (uint32_t i = t->rtail; i != t->canon_head; i++)
            if (!(t->rflags[idx(i)] & TTYF_EOF)) n++;
    } else {
        n = rcount(t);
    }
    spin_unlock_irqrestore(&t->lock, f);
    return n;
}

/* Sleep until input is ready, the line hangs up, a signal comes or
 * `ticks` pass (0: no limit).  0 when there may be something to read,
 * -ETIMEDOUT, or -ERESTARTSYS. */
static int wait_input(struct tty *t, uint64_t ticks)
{
    prepare_to_wait(&t->read_wait, TASK_SLEEPING);
    uint64_t f = spin_lock_irqsave(&t->lock);
    bool ready = input_ready(t) || t->hung_up || t->other_closed;
    spin_unlock_irqrestore(&t->lock, f);
    int r = 0;
    if (!ready) {
        if (signal_pending(current)) r = -ERESTARTSYS;
        else if (ticks) r = schedule_timeout(ticks) == 0 ? -ETIMEDOUT : 0;
        else schedule();
        if (!r && signal_pending(current)) r = -ERESTARTSYS;
    }
    finish_wait(&t->read_wait);
    return r;
}

int64_t n_tty_read(struct tty *t, struct file *f, void *buf, uint64_t len, bool user)
{
    if (len == 0) return 0;
    uint8_t chunk[256];
    uint64_t done = 0;
    uint64_t start = jiffies;
    uint64_t last_byte = start;

    for (;;) {
        uint64_t fl = spin_lock_irqsave(&t->lock);
        bool canon = L_(t, ICANON);
        uint8_t vmin = t->termios.c_cc[VMIN], vtime = t->termios.c_cc[VTIME];
        size_t got = 0;
        bool line_end = false;
        if (canon) {
            while (got < sizeof chunk && done + got < len && t->rtail != t->canon_head) {
                uint32_t i = idx(t->rtail++);
                if (t->rflags[i] & TTYF_EOF) { line_end = true; break; }
                chunk[got++] = t->rbuf[i];
                if (t->rflags[i] & TTYF_DELIM) { line_end = true; break; }
            }
        } else {
            while (got < sizeof chunk && done + got < len && t->rtail != t->rhead)
                chunk[got++] = t->rbuf[idx(t->rtail++)];
        }
        bool hung = t->hung_up;
        spin_unlock_irqrestore(&t->lock, fl);

        if (got) {
            if (t->ops->unthrottle) t->ops->unthrottle(t);
            if (vfs_copy_out((char *)buf + done, chunk, got, user))
                return done ? (int64_t)done : -EFAULT;
            done += got;
            last_byte = jiffies;
        }
        if (done >= len) return (int64_t)done;
        if (canon) {
            if (line_end) return (int64_t)done;
            if (got) continue;
        } else {
            if (got) continue;                      /* there may be more */
            if (vmin == 0 && vtime == 0) return (int64_t)done;
            if (vmin == 0 && done) return (int64_t)done;
            if (vmin && done >= vmin) return (int64_t)done;
        }

        /* Nothing more to read now. */
        if (hung) return (int64_t)done;             /* hung up: end of file */
        if (t->other_closed) return done ? (int64_t)done : -EIO;
        if (f && (f->flags & O_NONBLOCK)) return done ? (int64_t)done : -EAGAIN;

        uint64_t limit = 0;
        if (!canon && vtime) {
            /* VMIN 0: one timer for the whole read.  VMIN > 0: an
             * inter-byte timer that starts with the first byte. */
            uint64_t span = (uint64_t)vtime * HZ / 10;
            if (!span) span = 1;
            if (vmin == 0) {
                uint64_t end = start + span, now = jiffies;
                if (now >= end) return (int64_t)done;
                limit = end - now;
            } else if (done) {
                uint64_t end = last_byte + span, now = jiffies;
                if (now >= end) return (int64_t)done;
                limit = end - now;
            }
        }
        int r = wait_input(t, limit);
        if (r == -ETIMEDOUT) return (int64_t)done;
        if (r) return done ? (int64_t)done : r;
    }
}

/* ---- writing ---- */

/* Wait until output may go and the driver has room for `need` bytes. */
static int wait_output(struct tty *t, struct file *f, size_t need)
{
    for (;;) {
        prepare_to_wait(&t->write_wait, TASK_SLEEPING);
        uint64_t fl = spin_lock_irqsave(&t->output_lock);
        bool ok = !t->stopped && t->ops->write_room(t) >= need;
        spin_unlock_irqrestore(&t->output_lock, fl);
        int r = 0;
        if (t->hung_up) r = -EIO;
        else if (!ok) {
            if (f && (f->flags & O_NONBLOCK)) r = -EAGAIN;
            else if (signal_pending(current)) r = -ERESTARTSYS;
            else {
                schedule();
                finish_wait(&t->write_wait);
                continue;
            }
        }
        finish_wait(&t->write_wait);
        return r;
    }
}

int64_t n_tty_write(struct tty *t, struct file *f, const void *buf, uint64_t len, bool user)
{
    if (t->hung_up) return -EIO;
    if (mutex_lock_interruptible(&t->write_mutex)) return -ERESTARTSYS;
    uint8_t in[256], out[512];
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        size_t n = len - done < sizeof in ? (size_t)(len - done) : sizeof in;
        if (vfs_copy_in(in, (const char *)buf + done, n, user)) { err = -EFAULT; break; }
        size_t i = 0;
        while (i < n) {
            size_t need = O_(t, OPOST) ? 8 : 1;
            int r = wait_output(t, f, need);
            if (r) { err = r; goto out; }
            uint64_t fl = spin_lock_irqsave(&t->output_lock);
            size_t room = t->stopped ? 0 : t->ops->write_room(t);
            size_t cap = room < sizeof out ? room : sizeof out;
            size_t olen = 0;
            while (i < n && olen + need <= cap) olen += opost_char(t, in[i++], out + olen);
            if (olen) t->ops->write(t, out, olen);
            spin_unlock_irqrestore(&t->output_lock, fl);
        }
        done += n;
        cond_resched();
    }
out:
    mutex_unlock(&t->write_mutex);
    if (err && !done) return err;
    return (int64_t)done;
}

/* ---- poll, termios, flow control ---- */

uint32_t n_tty_poll(struct tty *t, struct file *f, struct poll_table *pt)
{
    poll_wait(pt, &t->read_wait);
    poll_wait(pt, &t->write_wait);
    uint32_t mask = 0;
    uint64_t fl = spin_lock_irqsave(&t->lock);
    if (input_ready(t)) mask |= POLLIN | POLLRDNORM;
    if (t->hung_up) mask |= POLLHUP | POLLIN | POLLRDNORM;
    spin_unlock_irqrestore(&t->lock, fl);
    if (t->other_closed && !(mask & POLLIN)) mask |= POLLHUP;
    fl = spin_lock_irqsave(&t->output_lock);
    if (!t->stopped && !t->hung_up && t->ops->write_room(t) >= 8) mask |= POLLOUT | POLLWRNORM;
    spin_unlock_irqrestore(&t->output_lock, fl);
    return mask;
}

/* termios changed (t->lock held, new settings in place). */
void n_tty_set_termios(struct tty *t, const struct termios_k *old)
{
    if ((old->c_lflag ^ t->termios.c_lflag) & ICANON) {
        /* Whatever is in the buffer becomes readable as it is. */
        t->canon_head = t->rhead;
        t->lnext = false;
        t->erasing = false;
    }
    if (!I_(t, IXON) && t->stopped) t->stopped = false;
}

void n_tty_flush_input(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    flush_input_locked(t);
    spin_unlock_irqrestore(&t->lock, f);
    if (t->ops->unthrottle) t->ops->unthrottle(t);
}

void n_tty_stop_output(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    t->stopped = true;
    spin_unlock_irqrestore(&t->lock, f);
}

void n_tty_start_output(struct tty *t)
{
    uint64_t f = spin_lock_irqsave(&t->lock);
    t->stopped = false;
    spin_unlock_irqrestore(&t->lock, f);
    wake_up(&t->write_wait);
}
