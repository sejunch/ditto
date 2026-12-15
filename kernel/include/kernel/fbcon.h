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

/* Move the console and tty1 onto `scr`, drawing the kernel log again. */
void vt_switch_screen(struct screen *scr);

/* Keyboard input for tty1, from the keyboard driver (any context). */
void vt_key_text(const char *s, size_t n);          /* bytes as they are */
void vt_key_letter(char lower, bool shift, bool caps); /* a..z, no Ctrl or Alt */
void vt_key_backspace(void);
void vt_key_hangul(void);                           /* switch 한/영 */
bool vt_hangul_mode(void);

/* The PS/2 keyboard as tty1's keyboard; `kbd=off` leaves it alone. */
void ps2kbd_init(void);

#endif
