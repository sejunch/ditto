/*
 * fbcon.h: the framebuffer console (kernel/drivers/fbcon.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_FBCON_H
#define KERNEL_FBCON_H

#include <kernel/types.h>

struct screen;

/* The largest text screen: 2048x1536 pixels at 8x16 a cell. */
#define FBCON_MAX_COLS 256
#define FBCON_MAX_ROWS 96

/* After the root file system and PCI are up: a screen on the framebuffer
 * with the console font, or NULL (no framebuffer, no font, fb=off). */
struct screen *fbcon_init(void);

/* The framebuffer behind the console, for /dev/fb0. */
struct fbcon_info {
    uint64_t phys;
    uint8_t *vram;
    uint32_t width, height, pitch, bpp;
    uint8_t rpos, gpos, bpos;
    bool ram;                       /* ordinary memory (a virtio GPU shows it): mapped write-back */
};
bool fbcon_get_info(struct fbcon_info *out);
/* The modes the screen can be switched to (WxH pairs), and switching:
 * only the std VGA can; 0 or -errno. */
int fbcon_modes(uint32_t (*out)[2], int max);
int fbcon_set_mode(uint32_t w, uint32_t h);
void drm_screen_changed(void);          /* drm.c: the mode changed */
/* KD_GRAPHICS (on) or KD_TEXT; call with the console lock held. */
void fbcon_set_graphics(bool on);

/* The console's mode, KD_TEXT or KD_GRAPHICS (see <uapi/linux/kd.h>). */
int vt_get_mode(void);
void vt_set_mode(int mode);
struct tty;
int64_t vt_kd_ioctl(struct tty *t, uint32_t cmd, uint64_t arg);
void fbdev_init(void);
void drm_init(void);                    /* /dev/dri/card0 on the same screen (drivers/drm.c) */
void ps2mouse_init(void);
/* For other mice (USB): movement as a PS/2 mouse counts it (y up, the
 * wheel positive towards the user), and /dev/input/mice for them. */
void mice_input(int dx, int dy, int dz, uint8_t buttons);
void mice_absolute(int x, int y, int w, int h, int dz, uint8_t buttons);
void mice_register(void);

/* Move the console and tty1 onto `scr`, drawing the kernel log again. */
void vt_switch_screen(struct screen *scr);

/* Keyboard input for tty1, from the keyboard driver (any context). */
void vt_key_text(const char *s, size_t n);          /* bytes as they are */
void vt_key_letter(char lower, bool shift, bool caps); /* a..z, no Ctrl or Alt */
void vt_key_backspace(void);
void vt_key_hangul(void);
void vt_key_raw(uint8_t code);                     /* K_MEDIUMRAW: a key code */
bool vt_keyboard_raw(void);
/* Text mode and the ordinary keyboard again (the last /dev/fb0 closed). */
void vt_reset_console(void);                           /* switch 한/영 */
bool vt_hangul_mode(void);

/* The PS/2 keyboard as tty1's keyboard; `kbd=off` leaves it alone. */
void ps2kbd_init(void);
/* Scancode set 1 bytes from any keyboard (0xE0 prefixes included). */
void kbd_scancodes(const uint8_t *b, int n);
uint8_t kbd_leds(void);                 /* bit 0 Num Lock, bit 1 Caps Lock */
/* Key repeat for every keyboard: the PS/2 one's typematic rate, the USB
 * ones' repeat thread.  Values are rounded to what the PS/2 keyboard can
 * do (250-1000 ms, 33-500 ms) and the rounded ones are kept. */
void kbd_set_repeat(int *delay_ms, int *period_ms);
void kbd_get_repeat(int *delay_ms, int *period_ms);

#endif
