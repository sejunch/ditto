/*
 * tty.h: terminals.
 *
 * A tty is three layers:
 *
 *   device files    /dev/ttyS0, /dev/tty1, /dev/pts/N, /dev/tty, /dev/console
 *                   (tty.c: open, ioctl, sessions and job control)
 *   line discipline the POSIX "general terminal interface": line editing,
 *                   echo, signals from ^C ^Z ^\, VMIN/VTIME, output
 *                   processing (n_tty.c)
 *   driver          moves bytes to and from hardware: a UART (serial.c),
 *                   the screen (vt.c) or the other half of a pty (pty.c)
 *
 * Drivers push received bytes in with tty_receive() from any context,
 * interrupts included, and take processed output through ops->write.
 *
 * Locks, outermost first:
 *   tasklist_lock     session and foreground group (tty->session, ->pgrp)
 *   tty->lock         input buffer and termios; taken from interrupts
 *   tty->output_lock  output processing (column) and the driver's write
 *   driver locks
 * Signals are sent only after tty->lock is dropped.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_TTY_H
#define KERNEL_TTY_H

#include <kernel/types.h>
#include <kernel/spinlock.h>
#include <kernel/wait.h>

/* ---- termios, as the Linux x86-64 ioctl ABI lays it out ---- */

#define NCCS 19
struct termios_k {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t c_line;
    uint8_t c_cc[NCCS];
};

struct termios2_k {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t c_line;
    uint8_t c_cc[NCCS];
    uint32_t c_ispeed, c_ospeed;
};

struct winsize_k {
    uint16_t ws_row, ws_col, ws_xpixel, ws_ypixel;
};

/* c_cc */
#define VINTR 0
#define VQUIT 1
#define VERASE 2
#define VKILL 3
#define VEOF 4
#define VTIME 5
#define VMIN 6
#define VSWTC 7
#define VSTART 8
#define VSTOP 9
#define VSUSP 10
#define VEOL 11
#define VREPRINT 12
#define VDISCARD 13
#define VWERASE 14
#define VLNEXT 15
#define VEOL2 16
#define _POSIX_VDISABLE 0

/* c_iflag */
#define IGNBRK  0000001
#define BRKINT  0000002
#define IGNPAR  0000004
#define PARMRK  0000010
#define INPCK   0000020
#define ISTRIP  0000040
#define INLCR   0000100
#define IGNCR   0000200
#define ICRNL   0000400
#define IUCLC   0001000
#define IXON    0002000
#define IXANY   0004000
#define IXOFF   0010000
#define IMAXBEL 0020000
#define IUTF8   0040000

/* c_oflag */
#define OPOST   0000001
#define OLCUC   0000002
#define ONLCR   0000004
#define OCRNL   0000010
#define ONOCR   0000020
#define ONLRET  0000040
#define OFILL   0000100
#define OFDEL   0000200
#define TABDLY  0014000
#define XTABS   0014000

/* c_cflag */
#define CBAUD   0010017
#define B0      0000000
#define B9600   0000015
#define B19200  0000016
#define B38400  0000017
#define CBAUDEX 0010000
#define B57600  0010001
#define B115200 0010002
#define CSIZE   0000060
#define CS7     0000040
#define CS8     0000060
#define CSTOPB  0000100
#define CREAD   0000200
#define PARENB  0000400
#define PARODD  0001000
#define HUPCL   0002000
#define CLOCAL  0004000

/* c_lflag */
#define ISIG    0000001
#define ICANON  0000002
#define ECHO    0000010
#define ECHOE   0000020
#define ECHOK   0000040
#define ECHONL  0000100
#define NOFLSH  0000200
#define TOSTOP  0000400
#define ECHOCTL 0001000
#define ECHOPRT 0002000
#define ECHOKE  0004000
#define FLUSHO  0010000
#define PENDIN  0040000
#define IEXTEN  0100000
#define EXTPROC 0200000

/* ---- ioctls ---- */
#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TCSBRK      0x5409
#define TCXONC      0x540A
#define TCFLSH      0x540B
#define TIOCEXCL    0x540C
#define TIOCNXCL    0x540D
#define TIOCSCTTY   0x540E
#define TIOCGPGRP   0x540F
#define TIOCSPGRP   0x5410
#define TIOCOUTQ    0x5411
#define TIOCSTI     0x5412
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414
#define TIOCINQ     0x541B
#define TIOCNOTTY   0x5422
#define TIOCSETD    0x5423
#define TIOCGETD    0x5424
#define TCSBRKP     0x5425
#define TIOCGSID    0x5429
#define TCGETS2     0x802C542A
#define TCSETS2     0x402C542B
#define TCSETSW2    0x402C542C
#define TCSETSF2    0x402C542D
#define TIOCGPTN    0x80045430
#define TIOCSPTLCK  0x40045431
#define TIOCGPTLCK  0x80045439
#define TIOCGPTPEER 0x5441

#define TCOOFF 0
#define TCOON 1
#define TCIOFF 2
#define TCION 3
#define TCIFLUSH 0
#define TCOFLUSH 1
#define TCIOFLUSH 2

/* device numbers */
#define TTY_MAJOR 4         /* tty0 (minor 0), tty1.. (1..63), ttyS0.. (64..) */
#define TTYAUX_MAJOR 5      /* /dev/tty (0), /dev/console (1), /dev/ptmx (2) */
#define PTS_MAJOR 136       /* /dev/pts/N: 136 + N / 256, minor N % 256 */
#define TTYS_MINOR_BASE 64

/* ---- the tty ---- */

#define N_TTY_BUF 4096      /* input buffer; also the longest canonical line + 1 */

struct tty;
struct file;
struct poll_table;
struct file_ops;

struct tty_ops {
    /* Take up to n bytes of processed output; returns how many were taken.
     * Called with tty->output_lock held, from any context. */
    size_t (*write)(struct tty *t, const uint8_t *s, size_t n);
    /* Bytes write() would take now. */
    size_t (*write_room)(struct tty *t);
    /* Output queued but not yet on the wire (TIOCOUTQ, tcdrain). */
    size_t (*chars_in_buffer)(struct tty *t);
    void (*flush_output)(struct tty *t);            /* tcflush(TCOFLUSH) */
    void (*set_termios)(struct tty *t, const struct termios_k *old);
    /* The line discipline consumed input: the other side may send more
     * (a pty master blocked on a full slave). */
    void (*unthrottle)(struct tty *t);
    int (*open)(struct tty *t, struct file *f);
    void (*close)(struct tty *t, struct file *f);
    /* No more references: free driver state (ptys). */
    void (*destroy)(struct tty *t);
};

/* rflags[] */
#define TTYF_DELIM 1        /* ends a line: '\n', EOL, EOL2 or EOF */
#define TTYF_EOF 2          /* the EOF character: ends a line, never read */

struct tty {
    char name[16];
    uint64_t dev;
    const struct tty_ops *ops;
    void *driver_data;
    struct tty *link;                   /* the other half of a pty */
    int refs;                           /* open files + the driver's own */

    spinlock_t lock;
    struct termios_k termios;
    uint32_t ispeed, ospeed;
    struct winsize_k winsize;

    /* input: rtail <= canon_head <= rhead, free running, mod N_TTY_BUF */
    uint8_t rbuf[N_TTY_BUF];
    uint8_t rflags[N_TTY_BUF];
    uint32_t rhead, rtail, canon_head;
    uint32_t canon_column;              /* where the line being edited began */
    bool lnext;                         /* ^V: take the next byte literally */
    bool erasing;                       /* ECHOPRT: inside a \...\ erase */

    /* output */
    spinlock_t output_lock;
    uint32_t column;
    uint8_t out_utf8[4];                /* a character split across writes */
    int out_utf8_len;
    bool stopped;                       /* ^S or tcflow(TCOOFF) */
    struct mutex write_mutex;           /* one writer at a time: no torn lines */

    struct wait_queue read_wait, write_wait;

    /* job control (tasklist_lock) */
    int session, pgrp;
    bool exclusive;                     /* TIOCEXCL */
    bool hung_up;                       /* the line went away: reads EOF, writes EIO */
    bool other_closed;                  /* pty master: no slave open; reads EIO when empty */
    bool no_ctty_on_open;               /* /dev/console, tty0: never become a ctty by open */
    bool is_pty_master;
};

/* tty.c */
void tty_init(struct tty *t, const char *name, uint64_t dev, const struct tty_ops *ops);
void tty_register(struct tty *t);           /* reachable by its device number */
void tty_unregister(struct tty *t);
struct tty *tty_get(struct tty *t);
void tty_put(struct tty *t);
void tty_set_console(struct tty *t);        /* what /dev/console opens */
struct tty *tty_console(void);
void tty_hangup(struct tty *t);             /* the line went away (pty master closed) */
void tty_signal_pgrp(struct tty *t, int sig);
extern const struct termios_k tty_std_termios;
void tty_devices_init(void);
extern const struct file_ops tty_fops;
int tty_open_file(struct tty *t, struct file *f);

/* n_tty.c: the line discipline */
void tty_receive(struct tty *t, const uint8_t *buf, size_t n);  /* any context */
void tty_wakeup(struct tty *t);             /* driver: output room is free again */
size_t n_tty_receive_room(struct tty *t);
int64_t n_tty_read(struct tty *t, struct file *f, void *buf, uint64_t len, bool user);
int64_t n_tty_write(struct tty *t, struct file *f, const void *buf, uint64_t len, bool user);
uint32_t n_tty_poll(struct tty *t, struct file *f, struct poll_table *pt);
void n_tty_set_termios(struct tty *t, const struct termios_k *old);
void n_tty_flush_input(struct tty *t);
uint32_t n_tty_inq(struct tty *t);
void n_tty_start_output(struct tty *t);
void n_tty_stop_output(struct tty *t);
/* Write bytes through output processing from kernel code (echo, tests). */
void n_tty_output_kernel(struct tty *t, const char *s, size_t n);

/* drivers */
void serial_tty_init(void);
void vt_early_init(void);       /* the screen as the first kernel console */
void vt_tty_init(void);
void pty_init(void);

#endif
