/*
 * joystick.h: Linux's joystick interface (/dev/input/js*): events of
 * 8 bytes, axes scaled to -32767..32767, and its ioctls.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef UAPI_LINUX_JOYSTICK_H
#define UAPI_LINUX_JOYSTICK_H

#define JS_VERSION 0x020100

#define JS_EVENT_BUTTON 0x01
#define JS_EVENT_AXIS 0x02
#define JS_EVENT_INIT 0x80

struct js_event {
    unsigned int time;          /* ms */
    short value;
    unsigned char type, number;
};

#define JSIOC(dir, nr, size) (((unsigned)(dir) << 30) | ((unsigned)(size) << 16) | ('j' << 8) | (unsigned)(nr))
#define JSIOCGVERSION JSIOC(2, 0x01, 4)
#define JSIOCGAXES JSIOC(2, 0x11, 1)
#define JSIOCGBUTTONS JSIOC(2, 0x12, 1)
#define JSIOCGNAME(len) JSIOC(2, 0x13, len)
#define JSIOCSCORR(len) JSIOC(1, 0x21, len)
#define JSIOCGCORR(len) JSIOC(2, 0x22, len)
#define JSIOCSAXMAP(len) JSIOC(1, 0x31, len)
#define JSIOCGAXMAP(len) JSIOC(2, 0x32, len)
#define JSIOCSBTNMAP(len) JSIOC(1, 0x33, len)
#define JSIOCGBTNMAP(len) JSIOC(2, 0x34, len)

#endif
