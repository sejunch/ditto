/*
 * gameinput.h: between the window code (gui.c), which gets the keys and
 * the mouse from the window system, and the game input APIs (dinput.c,
 * xinput.c, the pads in pads.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_GAMEINPUT_H
#define W64_GAMEINPUT_H

#include <stdint.h>

/* gui.c to dinput.c: a key by its DirectInput code (the scan code, 0x80
 * for E0 keys); the mouse's movement, wheel (steps) and buttons (0 left,
 * 1 right, 2 middle; down 1, up 0) */
void dinput_key(unsigned dik, int down);
void dinput_mouse(int dx, int dy, int wheel, int button, int down);

/* dinput.c to gui.c: the mouse taken alone (DISCL_EXCLUSIVE): the
 * pointer locked and hidden over the active window */
void gui_mouse_lock(int on);

/* pads.c: the game controllers (evdev), read when asked */
#define PAD_MAX 8
#define PAD_AXES 8              /* X Y Z RX RY RZ, two sliders: -32768..32767 (triggers 0..32767) */
#define PAD_BUTTONS 32

struct pad_state {
    int connected, xbox;        /* xbox: buttons and axes as an Xbox pad's */
    char name[64];
    uint16_t vendor, product;
    int has_axis[PAD_AXES];
    int axis[PAD_AXES];
    int hat;                    /* -1 centred, else degrees x 100 (DirectInput's POV) */
    int nbuttons;
    uint8_t button[PAD_BUTTONS];
    uint32_t packet;            /* changes so far */
    /* as an Xbox pad (XInput): its buttons, triggers and sticks */
    uint16_t xbuttons;
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;
};

int pads_poll(struct pad_state *out);   /* every pad's state now; the number of slots used */

#endif
