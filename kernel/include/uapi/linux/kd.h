/*
 * linux/kd.h: console modes, as Linux defines them.
 *
 * A graphics program switches the console to KD_GRAPHICS so the text
 * console stops drawing over its picture, and back to KD_TEXT when done.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef UAPI_LINUX_KD_H
#define UAPI_LINUX_KD_H

#define KDGKBTYPE  0x4B33       /* keyboard type: KB_101 */
#define KDSETMODE  0x4B3A
#define KDGETMODE  0x4B3B
#define KDGKBMODE  0x4B44
#define KDSKBMODE  0x4B45
#define KDKBDREP   0x4B52       /* key repeat: struct kbd_repeat, -1 fields only read */

struct kbd_repeat {
    int delay;                  /* ms before a held key repeats */
    int period;                 /* ms between repeats */
};

#define KB_101       0x02
#define KD_TEXT      0x00
#define KD_GRAPHICS  0x01

#define K_RAW        0x00
#define K_XLATE      0x01
#define K_MEDIUMRAW  0x02
#define K_UNICODE    0x03
#define K_OFF        0x04

#endif
