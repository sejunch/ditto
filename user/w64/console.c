/*
 * console.c: the console as a stream of key events (ReadConsoleInput,
 * PeekConsoleInput, GetNumberOfConsoleInputEvents, WriteConsoleInput),
 * and the rest of the console that programs size and place.
 *
 * The console is the terminal.  Its bytes are read raw and decoded into
 * the records Windows gives: each key a key-down and a key-up with its
 * virtual key code, scan code, character and shift state.  Arrow keys,
 * the editing keys and F1 to F12 come as escape sequences, the way
 * terminals send them; UTF-8 becomes UTF-16.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "handle.h"
#include "w64.h"

struct key_record {
    WORD type, pad;
    BOOL down;
    WORD repeat, vk, scan;
    WCHAR ch;
    DWORD ctrl;
};

#define KEY_EVENT 1
#define SHIFT_PRESSED 0x10
#define LEFT_CTRL_PRESSED 0x08
#define LEFT_ALT_PRESSED 0x02
#define ENHANCED_KEY 0x100

#define QLEN 512
static struct key_record queue[QLEN];
static int q_head, q_count;
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;

static int tty_fd(HANDLE h)
{
    int fd = h_fd(h);
    return fd >= 0 && isatty(fd) ? fd : -1;
}

static void push(const struct key_record *r)
{
    if (q_count == QLEN) {                  /* full: the oldest goes */
        q_head = (q_head + 1) % QLEN;
        q_count--;
    }
    queue[(q_head + q_count) % QLEN] = *r;
    q_count++;
}

/* set-1 scan codes, by virtual key */
static WORD scan_of(WORD vk)
{
    static const char row1[] = "1234567890", row2[] = "QWERTYUIOP", row3[] = "ASDFGHJKL", row4[] = "ZXCVBNM";
    const char *p;
    if (vk >= '0' && vk <= '9') return (WORD)(2 + (strchr(row1, vk) - row1));
    if ((p = strchr(row2, vk)) && vk) return (WORD)(16 + (p - row2));
    if ((p = strchr(row3, vk)) && vk) return (WORD)(30 + (p - row3));
    if ((p = strchr(row4, vk)) && vk) return (WORD)(44 + (p - row4));
    if (vk >= 0x70 && vk <= 0x79) return (WORD)(59 + vk - 0x70);   /* F1..F10 */
    switch (vk) {
    case 0x1b: return 1;
    case 0xbd: return 12;
    case 0xbb: return 13;
    case 0x08: return 14;
    case 0x09: return 15;
    case 0xdb: return 26;
    case 0xdd: return 27;
    case 0x0d: return 28;
    case 0xba: return 39;
    case 0xde: return 40;
    case 0xc0: return 41;
    case 0xdc: return 43;
    case 0xbc: return 51;
    case 0xbe: return 52;
    case 0xbf: return 53;
    case 0x20: return 57;
    case 0x7a: return 87;                   /* F11 */
    case 0x7b: return 88;                   /* F12 */
    case 0x24: return 71;
    case 0x26: return 72;
    case 0x21: return 73;
    case 0x25: return 75;
    case 0x27: return 77;
    case 0x23: return 79;
    case 0x28: return 80;
    case 0x22: return 81;
    case 0x2d: return 82;
    case 0x2e: return 83;
    }
    return 0;
}

static void key(WORD vk, WCHAR ch, DWORD ctrl)
{
    struct key_record r = {KEY_EVENT, 0, TRUE, 1, vk, scan_of(vk), ch, ctrl};
    push(&r);
    r.down = FALSE;
    push(&r);
}

/* a character's key on a US keyboard, and whether shift is down for it */
static void char_key(uint32_t c)
{
    static const char shifted_digits[] = ")!@#$%^&*(";
    static const struct { char plain, shifted; WORD vk; } oem[] = {
        {'-', '_', 0xbd}, {'=', '+', 0xbb}, {',', '<', 0xbc}, {'.', '>', 0xbe}, {'/', '?', 0xbf},
        {';', ':', 0xba}, {'\'', '"', 0xde}, {'[', '{', 0xdb}, {']', '}', 0xdd}, {'\\', '|', 0xdc},
        {'`', '~', 0xc0},
    };
    WORD vk = 0;
    DWORD ctrl = 0;
    const char *p;
    if (c >= 'a' && c <= 'z') vk = (WORD)(c - 32);
    else if (c >= 'A' && c <= 'Z') vk = (WORD)c, ctrl = SHIFT_PRESSED;
    else if (c >= '0' && c <= '9') vk = (WORD)c;
    else if (c == ' ') vk = 0x20;
    else if (c && c < 0x80 && (p = strchr(shifted_digits, (int)c))) vk = (WORD)('0' + (p - shifted_digits)), ctrl = SHIFT_PRESSED;
    else
        for (size_t i = 0; i < sizeof oem / sizeof *oem; i++) {
            if (c == (uint32_t)oem[i].plain) vk = oem[i].vk;
            if (c == (uint32_t)oem[i].shifted) vk = oem[i].vk, ctrl = SHIFT_PRESSED;
        }
    if (c >= 0x10000) {                     /* outside the BMP: two events, the surrogates */
        c -= 0x10000;
        key(0, (WCHAR)(0xd800 + (c >> 10)), 0);
        key(0, (WCHAR)(0xdc00 + (c & 0x3ff)), 0);
        return;
    }
    key(vk, (WCHAR)c, ctrl);
}

/* one escape sequence (after ESC); returns the bytes it took */
static int escape(const unsigned char *s, int n)
{
    if (n == 0) {
        key(0x1b, 0x1b, 0);
        return 0;
    }
    if (s[0] == 'O' && n >= 2) {            /* SS3: F1..F4, and Home/End on some terminals */
        switch (s[1]) {
        case 'P': key(0x70, 0, 0); return 2;
        case 'Q': key(0x71, 0, 0); return 2;
        case 'R': key(0x72, 0, 0); return 2;
        case 'S': key(0x73, 0, 0); return 2;
        case 'H': key(0x24, 0, ENHANCED_KEY); return 2;
        case 'F': key(0x23, 0, ENHANCED_KEY); return 2;
        case 'A': key(0x26, 0, ENHANCED_KEY); return 2;
        case 'B': key(0x28, 0, ENHANCED_KEY); return 2;
        case 'C': key(0x27, 0, ENHANCED_KEY); return 2;
        case 'D': key(0x25, 0, ENHANCED_KEY); return 2;
        }
    }
    if (s[0] == '[') {
        int i = 1, num = 0, mod = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') num = num * 10 + (s[i++] - '0');
        if (i < n && s[i] == ';') {
            i++;
            while (i < n && s[i] >= '0' && s[i] <= '9') mod = mod * 10 + (s[i++] - '0');
        }
        if (i >= n) goto alt;
        DWORD ctrl = ENHANCED_KEY;
        if (mod > 1) {                      /* xterm modifiers: 1 + shift 1, alt 2, ctrl 4 */
            if ((mod - 1) & 1) ctrl |= SHIFT_PRESSED;
            if ((mod - 1) & 2) ctrl |= LEFT_ALT_PRESSED;
            if ((mod - 1) & 4) ctrl |= LEFT_CTRL_PRESSED;
        }
        WORD vk = 0;
        switch (s[i]) {
        case 'A': vk = 0x26; break;
        case 'B': vk = 0x28; break;
        case 'C': vk = 0x27; break;
        case 'D': vk = 0x25; break;
        case 'H': vk = 0x24; break;
        case 'F': vk = 0x23; break;
        case 'Z': vk = 0x09; ctrl = SHIFT_PRESSED; break;
        case '~':
            switch (num) {
            case 1: case 7: vk = 0x24; break;
            case 2: vk = 0x2d; break;
            case 3: vk = 0x2e; break;
            case 4: case 8: vk = 0x23; break;
            case 5: vk = 0x21; break;
            case 6: vk = 0x22; break;
            case 11: vk = 0x70; break;
            case 12: vk = 0x71; break;
            case 13: vk = 0x72; break;
            case 14: vk = 0x73; break;
            case 15: vk = 0x74; break;
            case 17: case 18: case 19: case 20: case 21: vk = (WORD)(0x75 + num - 17); break;
            case 23: vk = 0x7a; break;
            case 24: vk = 0x7b; break;
            }
            if (vk >= 0x70) ctrl &= ~ENHANCED_KEY;
            break;
        }
        if (vk) {
            key(vk, vk == 0x09 ? '\t' : 0, ctrl);
            return i + 1;
        }
        return i + 1;                       /* a sequence we don't know: dropped */
    }
alt:
    /* ESC then a character: that character with Alt */
    {
        size_t before = q_count;
        char_key(s[0]);
        for (int k = (int)before; k < q_count; k++) queue[(q_head + k) % QLEN].ctrl |= LEFT_ALT_PRESSED;
        return 1;
    }
}

static void decode(const unsigned char *s, int n)
{
    for (int i = 0; i < n;) {
        unsigned c = s[i++];
        if (c == 0x1b) {
            i += escape(s + i, n - i);
            continue;
        }
        if (c == '\r' || c == '\n') key(0x0d, '\r', 0);
        else if (c == 0x7f || c == 8) key(0x08, 8, 0);
        else if (c == '\t') key(0x09, '\t', 0);
        else if (c == 0) key(0x20, 0, LEFT_CTRL_PRESSED);
        else if (c < 0x20) key((WORD)('A' + c - 1), (WCHAR)c, LEFT_CTRL_PRESSED);
        else if (c < 0x80) char_key(c);
        else {
            /* UTF-8 */
            int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
            uint32_t cp = c & (0x3f >> more);
            for (int k = 0; k < more && i < n && (s[i] & 0xc0) == 0x80; k++) cp = cp << 6 | (s[i++] & 0x3f);
            char_key(more ? cp : 0xfffd);
        }
    }
}

/* read what the terminal has (waiting for something if block), raw */
static void fill(int fd, int block)
{
    struct termios t, raw;
    int have_t = tcgetattr(fd, &t) == 0;
    if (have_t) {
        raw = t;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &raw);
    }
    struct pollfd p = {fd, POLLIN, 0};
    if (block)
        while (poll(&p, 1, -1) < 0 && errno == EINTR) {}
    unsigned char buf[256];
    int n = 0;
    for (;;) {
        if (poll(&p, 1, n && buf[n - 1] == 0x1b ? 30 : 0) <= 0) break;  /* an ESC: wait for the rest */
        ssize_t r = read(fd, buf + n, sizeof buf - n);
        if (r <= 0) break;
        n += r;
        if (n == (int)sizeof buf) break;
    }
    if (have_t) tcsetattr(fd, TCSANOW, &t);
    decode(buf, n);
}

/* wait, raw (a key is enough, not a line), until the terminal has something */
static void raw_wait(int fd)
{
    struct termios t, raw;
    int have_t = tcgetattr(fd, &t) == 0;
    if (have_t) {
        raw = t;
        raw.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(fd, TCSANOW, &raw);
    }
    struct pollfd p = {fd, POLLIN, 0};
    while (poll(&p, 1, -1) < 0 && errno == EINTR) {}
    if (have_t) tcsetattr(fd, TCSANOW, &t);
}

static BOOL take(HANDLE h, struct key_record *out, DWORD n, DWORD *got, int wide, int block, int remove)
{
    int fd = tty_fd(h);
    if (fd < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&q_lock);
    fill(fd, 0);
    while (block && n && !q_count) {
        /* wait for the terminal without holding the queue, then read */
        pthread_mutex_unlock(&q_lock);
        raw_wait(fd);
        pthread_mutex_lock(&q_lock);
        fill(fd, 0);
    }
    DWORD k = 0;
    for (; k < n && k < (DWORD)q_count; k++) {
        out[k] = queue[(q_head + k) % QLEN];
        if (!wide && out[k].ch >= 0x80) out[k].ch = '?';
    }
    if (remove) {
        q_head = (q_head + k) % QLEN;
        q_count -= k;
    }
    pthread_mutex_unlock(&q_lock);
    if (got) *got = k;
    return TRUE;
}

WINAPI BOOL k32_ReadConsoleInputW(HANDLE h, struct key_record *r, DWORD n, DWORD *got)
{
    return take(h, r, n, got, 1, 1, 1);
}

WINAPI BOOL k32_ReadConsoleInputA(HANDLE h, struct key_record *r, DWORD n, DWORD *got)
{
    return take(h, r, n, got, 0, 1, 1);
}

WINAPI BOOL k32_PeekConsoleInputW(HANDLE h, struct key_record *r, DWORD n, DWORD *got)
{
    return take(h, r, n, got, 1, 0, 0);
}

WINAPI BOOL k32_PeekConsoleInputA(HANDLE h, struct key_record *r, DWORD n, DWORD *got)
{
    return take(h, r, n, got, 0, 0, 0);
}

WINAPI BOOL k32_GetNumberOfConsoleInputEvents(HANDLE h, DWORD *n)
{
    int fd = tty_fd(h);
    if (fd < 0 || !n) {
        set_error(fd < 0 ? ERROR_INVALID_HANDLE : ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    pthread_mutex_lock(&q_lock);
    fill(fd, 0);
    *n = q_count;
    pthread_mutex_unlock(&q_lock);
    return TRUE;
}

static BOOL put(HANDLE h, const struct key_record *r, DWORD n, DWORD *put_n)
{
    if (tty_fd(h) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&q_lock);
    for (DWORD i = 0; i < n; i++) push(&r[i]);
    pthread_mutex_unlock(&q_lock);
    if (put_n) *put_n = n;
    return TRUE;
}

WINAPI BOOL k32_WriteConsoleInputW(HANDLE h, const struct key_record *r, DWORD n, DWORD *put_n)
{
    return put(h, r, n, put_n);
}

WINAPI BOOL k32_WriteConsoleInputA(HANDLE h, const struct key_record *r, DWORD n, DWORD *put_n)
{
    return put(h, r, n, put_n);
}

void w64_console_input_flush(void)
{
    pthread_mutex_lock(&q_lock);
    q_head = q_count = 0;
    pthread_mutex_unlock(&q_lock);
}

/* ---- the console's size and its own window: the terminal decides both ---- */

/* the terminal's size as a COORD (x in the low half) */
static DWORD term_size(HANDLE h)
{
    struct winsize ws = {0};
    int fd = tty_fd(h);
    if (fd < 0 || ioctl(fd, TIOCGWINSZ, &ws) < 0 || !ws.ws_col) {
        ws.ws_col = 80;
        ws.ws_row = 25;
    }
    return (DWORD)ws.ws_col | (DWORD)ws.ws_row << 16;
}

WINAPI DWORD k32_GetLargestConsoleWindowSize(HANDLE h)
{
    if (tty_fd(h) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return term_size(h);
}

WINAPI BOOL k32_SetConsoleScreenBufferSize(HANDLE h, DWORD size)
{
    if (tty_fd(h) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;                            /* the terminal keeps its own size */
}

WINAPI BOOL k32_SetConsoleWindowInfo(HANDLE h, BOOL absolute, const void *rect)
{
    if (tty_fd(h) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

/* what is on the screen isn't kept: it reads back as blanks */
WINAPI BOOL k32_ReadConsoleOutputCharacterA(HANDLE h, char *buf, DWORD n, DWORD at, DWORD *got)
{
    if (tty_fd(h) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    memset(buf, ' ', n);
    if (got) *got = n;
    return TRUE;
}

WINAPI BOOL k32_ReadConsoleOutputCharacterW(HANDLE h, WCHAR *buf, DWORD n, DWORD at, DWORD *got)
{
    if (tty_fd(h) < 0) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    for (DWORD i = 0; i < n; i++) buf[i] = ' ';
    if (got) *got = n;
    return TRUE;
}

/* a program run here already has the terminal as its console */
WINAPI BOOL k32_AllocConsole(void)
{
    return TRUE;
}

WINAPI BOOL k32_FreeConsole(void)
{
    return TRUE;
}

WINAPI BOOL k32_AttachConsole(DWORD pid)
{
    return TRUE;
}
