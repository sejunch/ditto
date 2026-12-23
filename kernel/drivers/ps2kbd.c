/*
 * ps2kbd.c: the PS/2 keyboard, as the keyboard of /dev/tty1.
 *
 * The i8042 controller translates the keyboard's codes to scancode set 1,
 * which is what is decoded here: a byte per key press, the same byte with
 * bit 7 set on release, and 0xE0 before the keys that were added later
 * (arrows, Right Ctrl, Right Alt).  The layout is US QWERTY, which is
 * also what the 2-set Hangul layout is drawn on.
 *
 * What a key types follows the Linux console (TERM=linux): arrows send
 * ESC [ A..D, F1..F5 ESC [ [ A..E, Home ESC [ 1 ~, Backspace DEL (0x7f),
 * Ctrl+letter the control character, Alt+key ESC before the key.
 *
 * Switching 한/영: the 한/영 key of a Korean keyboard, Right Alt (which is where 한/영 sits on most Korean
 * laptops) or Shift+Space.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/fbcon.h>
#include <kernel/irq.h>
#include <kernel/printk.h>
#include <kernel/multiboot.h>
#include <kernel/spinlock.h>
#include <arch/io.h>

#define I8042_DATA   0x60
#define I8042_STATUS 0x64
#define I8042_CMD    0x64

#define ST_OUT_FULL 0x01
#define ST_IN_FULL  0x02

#define KEY_HANGEUL 122
#define KEY_HANJA   123

#define CFG_IRQ1      0x01
#define CFG_PORT1_OFF 0x10
#define CFG_TRANSLATE 0x40

static bool wait_write(void)
{
    for (int i = 0; i < 100000; i++)
        if (!(inb(I8042_STATUS) & ST_IN_FULL)) return true;
    return false;
}

static bool wait_read(void)
{
    for (int i = 0; i < 100000; i++)
        if (inb(I8042_STATUS) & ST_OUT_FULL) return true;
    return false;
}

static void cmd(uint8_t c)
{
    wait_write();
    outb(I8042_CMD, c);
}

/* ---- the keymap ---- */

/* Unshifted and shifted characters for set 1 codes 0x00..0x39. */
static const char plain[0x3A] =
    "\0\x1b" "1234567890-=\x7f\t"
    "qwertyuiop[]\r\0"
    "asdfghjkl;'`\0\\"
    "zxcvbnm,./\0*\0 ";
static const char shifted[0x3A] =
    "\0\x1b" "!@#$%^&*()_+\x7f\t"
    "QWERTYUIOP{}\r\0"
    "ASDFGHJKL:\"~\0|"
    "ZXCVBNM<>?\0*\0 ";

/* Keypad 0x47..0x53 with Num Lock on. */
static const char keypad[0x0D] = "789-456+1230.";

enum {
    SC_LCTRL = 0x1D, SC_LSHIFT = 0x2A, SC_RSHIFT = 0x36, SC_LALT = 0x38,
    SC_CAPS = 0x3A, SC_NUMLOCK = 0x45, SC_SCROLL = 0x46, SC_SPACE = 0x39, SC_BACKSPACE = 0x0E,
    SC_HANGUL = 0xF2, SC_HANJA = 0xF1,
};

static struct {
    bool e0;
    bool lshift, rshift, lctrl, rctrl, lalt, ralt;
    bool caps, numlock;
    bool hangul_down;
} kb = { .numlock = true };

static void send(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    vt_key_text(s, n);
}

/* Keys that send an escape sequence; the code is with or without 0xE0
 * (the keypad's arrows and Home/End work like the gray ones when Num
 * Lock is off). */
static const char *special(uint8_t code)
{
    switch (code) {
    case 0x48: return "\x1b[A";
    case 0x50: return "\x1b[B";
    case 0x4D: return "\x1b[C";
    case 0x4B: return "\x1b[D";
    case 0x47: return "\x1b[1~";
    case 0x4F: return "\x1b[4~";
    case 0x52: return "\x1b[2~";
    case 0x53: return "\x1b[3~";
    case 0x49: return "\x1b[5~";
    case 0x51: return "\x1b[6~";
    case 0x4C: return "\x1b[G";
    case 0x3B: return "\x1b[[A";
    case 0x3C: return "\x1b[[B";
    case 0x3D: return "\x1b[[C";
    case 0x3E: return "\x1b[[D";
    case 0x3F: return "\x1b[[E";
    case 0x40: return "\x1b[17~";
    case 0x41: return "\x1b[18~";
    case 0x42: return "\x1b[19~";
    case 0x43: return "\x1b[20~";
    case 0x44: return "\x1b[21~";
    case 0x57: return "\x1b[23~";
    case 0x58: return "\x1b[24~";
    }
    return NULL;
}

static void press(uint8_t code, bool e0)
{
    bool shift = kb.lshift || kb.rshift;
    bool ctrl = kb.lctrl || kb.rctrl;
    bool alt = kb.lalt;     /* Right Alt is 한/영 */

    if (e0) {
        if (code == 0x1C) { send("\r"); return; }           /* keypad Enter */
        if (code == 0x35) { send("/"); return; }            /* keypad / */
        const char *seq = special(code);
        if (seq) send(seq);
        return;
    }

    if (code == SC_SPACE && shift && !ctrl && !alt) { vt_key_hangul(); return; }

    if (code >= 0x47 && code <= 0x53 && code != 0x4A && code != 0x4E) {
        if (kb.numlock && !shift) {
            char s[2] = { keypad[code - 0x47], 0 };
            send(s);
            return;
        }
        const char *seq = special(code);
        if (seq) send(seq);
        return;
    }
    if (code == 0x4A || code == 0x4E) {
        char s[2] = { keypad[code - 0x47], 0 };
        send(s);
        return;
    }

    const char *seq = special(code);
    if (seq) { send(seq); return; }
    if (code >= sizeof plain) return;

    char base = plain[code];
    if (!base) return;

    if (code == SC_BACKSPACE && !ctrl && !alt) { vt_key_backspace(); return; }

    if (base >= 'a' && base <= 'z' && !ctrl && !alt) {
        vt_key_letter(base, shift, kb.caps);
        return;
    }

    char c = shift ? shifted[code] : base;
    if (base >= 'a' && base <= 'z' && kb.caps) c = shift ? base : (char)(base - 'a' + 'A');
    if (ctrl) {
        if (base >= 'a' && base <= 'z') c = (char)(base & 0x1f);
        else if (base == ' ' || c == '@' || base == '2') c = 0;
        else if (base == '[') c = 0x1b;
        else if (base == '\\') c = 0x1c;
        else if (base == ']') c = 0x1d;
        else if (base == '6') c = 0x1e;
        else if (base == '-' || base == '/') c = 0x1f;
        else if (base == '\x7f') c = 0x08;
    }
    char s[2] = { c, 0 };
    if (alt) {
        char a[2] = { 0x1b, c };
        vt_key_text(a, 2);
    } else {
        vt_key_text(s, 1);
    }
}

/* Linux key codes for the keys behind 0xE0 (KEY_* in <linux/input.h>). */
static uint8_t e0_keycode(uint8_t code)
{
    switch (code) {
    case 0x1C: return 96;   /* keypad Enter */
    case 0x1D: return 97;   /* right Ctrl */
    case 0x35: return 98;   /* keypad / */
    case 0x37: return 99;   /* Print Screen */
    case 0x38: return 100;  /* right Alt */
    case 0x47: return 102;  /* Home */
    case 0x48: return 103;  /* Up */
    case 0x49: return 104;  /* Page Up */
    case 0x4B: return 105;  /* Left */
    case 0x4D: return 106;  /* Right */
    case 0x4F: return 107;  /* End */
    case 0x50: return 108;  /* Down */
    case 0x51: return 109;  /* Page Down */
    case 0x52: return 110;  /* Insert */
    case 0x53: return 111;  /* Delete */
    case 0x5B: return 125;  /* left Windows */
    case 0x5C: return 126;  /* right Windows */
    case 0x5D: return 127;  /* menu */
    }
    return 0;
}

/* K_MEDIUMRAW: key codes, bit 7 set on release, for a program that does
 * its own keymap (the display server).  The 한/영 key is KEY_HANGEUL. */
static void raw_scancode(uint8_t b, bool e0)
{
    uint8_t code = b & 0x7F;
    bool up = b & 0x80;
    if (!e0 && b == 0x72) { kb.hangul_down = true; vt_key_raw(KEY_HANGEUL); return; }
    if (!e0 && b == SC_HANGUL) {
        if (!kb.hangul_down) vt_key_raw(KEY_HANGEUL);
        kb.hangul_down = false;
        vt_key_raw(KEY_HANGEUL | 0x80);
        return;
    }
    if (!e0 && (b == 0x71 || b == SC_HANJA)) {
        vt_key_raw(KEY_HANJA | (b == SC_HANJA ? 0x80 : 0));
        return;
    }
    if (e0 && (code == 0x2A || code == 0x36)) return;   /* fake shifts around PrtSc */
    uint8_t k = e0 ? e0_keycode(code) : code;   /* set 1 codes are key codes up to 0x58 */
    if (!k) return;
    vt_key_raw((uint8_t)(k | (up ? 0x80 : 0)));
}

static void scancode(uint8_t b)
{
    if (b == 0xE0) { kb.e0 = true; return; }
    if (b == 0xFA || b == 0xFE || b == 0x00 || b == 0xFF) return;   /* acks, errors */
    bool e0 = kb.e0;
    kb.e0 = false;
    if (vt_keyboard_raw()) {
        raw_scancode(b, e0);
        return;
    }
    /* 한/영 and 한자: a Korean keyboard sends 0xF2 / 0xF1 alone; keyboards
     * that speak set 1 natively send 0x72 / 0x71 and then those as the
     * release.  Either way it switches once. */
    if (!e0 && b == 0x72) { kb.hangul_down = true; vt_key_hangul(); return; }
    if (!e0 && b == SC_HANGUL) {
        if (kb.hangul_down) kb.hangul_down = false;
        else vt_key_hangul();
        return;
    }
    if (!e0 && (b == 0x71 || b == SC_HANJA)) return;

    bool up = b & 0x80;
    uint8_t code = b & 0x7F;

    if (e0 && (code == 0x2A || code == 0x36)) return;   /* fake shifts around PrtSc */
    switch (code) {
    case SC_LSHIFT: if (!e0) { kb.lshift = !up; return; } break;
    case SC_RSHIFT: if (!e0) { kb.rshift = !up; return; } break;
    case SC_LCTRL:
        if (e0) kb.rctrl = !up; else kb.lctrl = !up;
        return;
    case SC_LALT:
        if (e0) {
            if (!up && !kb.ralt) vt_key_hangul();
            kb.ralt = !up;
        } else {
            kb.lalt = !up;
        }
        return;
    case SC_CAPS: if (!e0) { if (!up) kb.caps = !kb.caps; return; } break;
    case SC_NUMLOCK: if (!e0) { if (!up) kb.numlock = !kb.numlock; return; } break;
    case SC_SCROLL: return;
    }
    if (up) return;
    press(code, e0);
}

/* Every keyboard goes through scancode(): the PS/2 one from its interrupt,
 * USB ones (drivers/usb_hid.c) translated to the same set 1 bytes. */
static spinlock_t kbd_lock = SPINLOCK_INIT("kbd");
static int rep_delay = 500, rep_period = 33;     /* what the keyboard was set to */
static bool have_ps2kbd;

/* The lock keys, as HID numbers its LEDs: Num 1, Caps 2. */
uint8_t kbd_leds(void)
{
    return (uint8_t)((kb.numlock ? 1 : 0) | (kb.caps ? 2 : 0));
}

void kbd_scancodes(const uint8_t *b, int n)
{
    uint64_t fl = spin_lock_irqsave(&kbd_lock);
    for (int i = 0; i < n; i++) scancode(b[i]);
    spin_unlock_irqrestore(&kbd_lock, fl);
}

static void kbd_irq(void *ctx)
{
    (void)ctx;
    /* Bit 5 of the status says the byte is from the mouse port. */
    while ((inb(I8042_STATUS) & (ST_OUT_FULL | 0x20)) == ST_OUT_FULL) {
        uint8_t b = inb(I8042_DATA);
        kbd_scancodes(&b, 1);
    }
}

void ps2kbd_init(void)
{
    const char *opt = boot_cmdline_get("kbd");
    if (opt && opt[0] == 'o' && opt[1] == 'f' && opt[2] == 'f') return;

    if (inb(I8042_STATUS) == 0xFF) {
        printk("ps2kbd: 키보드 컨트롤러 없음\n");
        return;
    }
    cmd(0xAD);                                  /* disable both ports */
    cmd(0xA7);
    for (int i = 0; i < 64 && (inb(I8042_STATUS) & ST_OUT_FULL); i++) inb(I8042_DATA);

    cmd(0x20);
    if (!wait_read()) {
        printk("ps2kbd: 컨트롤러가 응답하지 않음\n");
        return;
    }
    uint8_t cfg = inb(I8042_DATA);
    cfg |= CFG_IRQ1 | CFG_TRANSLATE;
    cfg &= (uint8_t)~CFG_PORT1_OFF;
    cmd(0x60);
    wait_write();
    outb(I8042_DATA, cfg);
    ps2mouse_init();                            /* the second port, while it is quiet */

    if (irq_request_isa(1, kbd_irq, NULL, "keyboard") < 0) {
        printk("ps2kbd: 인터럽트를 받지 못함\n");
        return;
    }
    cmd(0xAE);                                  /* enable the keyboard port */
    wait_write();
    outb(I8042_DATA, 0xF4);                     /* and scanning */
    have_ps2kbd = true;
    printk("ps2kbd: 키보드 준비됨 (한/영: 한/영 키, 오른쪽 Alt, Shift+Space)\n");
}

/* ---- key repeat ---- */

/* The typematic byte: bits 5-6 the delay (250 ms steps from 250), bits
 * 0-4 the period, (8 + A) * 2^B * 4.17 ms with A bits 0-2 and B bits 3-4. */
static uint8_t typematic(int *delay, int *period)
{
    int d = (*delay + 125) / 250 - 1;
    if (d < 0) d = 0;
    if (d > 3) d = 3;
    *delay = (d + 1) * 250;
    int best = 0, best_ms = 0, best_err = 1 << 30;
    for (int r = 0; r < 32; r++) {
        int a = r & 7, b = r >> 3;
        int ms = ((8 + a) << b) * 417 / 100;
        int err = ms > *period ? ms - *period : *period - ms;
        if (err < best_err) { best_err = err; best = r; best_ms = ms; }
    }
    *period = best_ms;
    return (uint8_t)(d << 5 | best);
}

void kbd_set_repeat(int *delay_ms, int *period_ms)
{
    int d = *delay_ms < 0 ? rep_delay : *delay_ms, p = *period_ms < 0 ? rep_period : *period_ms;
    uint8_t t = typematic(&d, &p);
    rep_delay = d;
    rep_period = p;
    *delay_ms = d;
    *period_ms = p;
    if (!have_ps2kbd) return;
    /* The keyboard answers each byte with 0xFA, which scancode() drops. */
    uint64_t fl = spin_lock_irqsave(&kbd_lock);
    wait_write();
    outb(I8042_DATA, 0xF3);
    for (int i = 0; i < 100000 && !(inb(I8042_STATUS) & ST_OUT_FULL); i++) { }
    wait_write();
    outb(I8042_DATA, t);
    spin_unlock_irqrestore(&kbd_lock, fl);
}

void kbd_get_repeat(int *delay_ms, int *period_ms)
{
    *delay_ms = rep_delay;
    *period_ms = rep_period;
}
