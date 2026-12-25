/*
 * input.h: Linux's event interface (/dev/input/event*), the part Ditto
 * has: the event, the device's id and axis ranges, the codes of game
 * controllers' buttons and axes, and the ioctls that read them.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef UAPI_LINUX_INPUT_H
#define UAPI_LINUX_INPUT_H

#define INPUT_MAJOR 13
#define EVDEV_MINOR_BASE 64
#define JOYDEV_MINOR_BASE 0
#define EV_VERSION 0x010001

/* 24 bytes on x86-64: the time (struct timeval), then type, code, value */
struct input_event {
    long tv_sec, tv_usec;
    unsigned short type, code;
    int value;
};

struct input_id {
    unsigned short bustype, vendor, product, version;
};

struct input_absinfo {
    int value, minimum, maximum, fuzz, flat, resolution;
};

#define EVIOC(dir, nr, size) (((unsigned)(dir) << 30) | ((unsigned)(size) << 16) | ('E' << 8) | (unsigned)(nr))
#define EVIOCGVERSION EVIOC(2, 0x01, sizeof(int))
#define EVIOCGID EVIOC(2, 0x02, sizeof(struct input_id))
#define EVIOCGREP EVIOC(2, 0x03, 2 * sizeof(unsigned))
#define EVIOCGNAME(len) EVIOC(2, 0x06, len)
#define EVIOCGPHYS(len) EVIOC(2, 0x07, len)
#define EVIOCGUNIQ(len) EVIOC(2, 0x08, len)
#define EVIOCGPROP(len) EVIOC(2, 0x09, len)
#define EVIOCGKEY(len) EVIOC(2, 0x18, len)
#define EVIOCGLED(len) EVIOC(2, 0x19, len)
#define EVIOCGSND(len) EVIOC(2, 0x1a, len)
#define EVIOCGSW(len) EVIOC(2, 0x1b, len)
#define EVIOCGBIT(ev, len) EVIOC(2, 0x20 + (ev), len)
#define EVIOCGABS(abs) EVIOC(2, 0x40 + (abs), sizeof(struct input_absinfo))
#define EVIOCSABS(abs) EVIOC(1, 0xc0 + (abs), sizeof(struct input_absinfo))
#define EVIOCGEFFECTS EVIOC(2, 0x84, sizeof(int))
#define EVIOCRMFF EVIOC(1, 0x81, sizeof(int))
#define EVIOCGRAB EVIOC(1, 0x90, sizeof(int))
#define EVIOCREVOKE EVIOC(1, 0x91, sizeof(int))
#define EVIOCSCLOCKID EVIOC(1, 0xa0, sizeof(int))

#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02
#define EV_ABS 0x03
#define EV_MSC 0x04
#define EV_FF 0x15
#define EV_MAX 0x1f
#define EV_CNT (EV_MAX + 1)

#define SYN_REPORT 0
#define SYN_DROPPED 3

#define BUS_USB 0x03

#define BTN_MISC 0x100
#define BTN_JOYSTICK 0x120
#define BTN_TRIGGER 0x120
#define BTN_GAMEPAD 0x130
#define BTN_SOUTH 0x130
#define BTN_A BTN_SOUTH
#define BTN_EAST 0x131
#define BTN_B BTN_EAST
#define BTN_C 0x132
#define BTN_NORTH 0x133
#define BTN_X BTN_NORTH
#define BTN_WEST 0x134
#define BTN_Y BTN_WEST
#define BTN_Z 0x135
#define BTN_TL 0x136
#define BTN_TR 0x137
#define BTN_TL2 0x138
#define BTN_TR2 0x139
#define BTN_SELECT 0x13a
#define BTN_START 0x13b
#define BTN_MODE 0x13c
#define BTN_THUMBL 0x13d
#define BTN_THUMBR 0x13e
#define BTN_DPAD_UP 0x220
#define BTN_DPAD_DOWN 0x221
#define BTN_DPAD_LEFT 0x222
#define BTN_DPAD_RIGHT 0x223
#define BTN_TRIGGER_HAPPY 0x2c0
#define KEY_MAX 0x2ff
#define KEY_CNT (KEY_MAX + 1)

#define ABS_X 0x00
#define ABS_Y 0x01
#define ABS_Z 0x02
#define ABS_RX 0x03
#define ABS_RY 0x04
#define ABS_RZ 0x05
#define ABS_THROTTLE 0x06
#define ABS_RUDDER 0x07
#define ABS_WHEEL 0x08
#define ABS_GAS 0x09
#define ABS_BRAKE 0x0a
#define ABS_HAT0X 0x10
#define ABS_HAT0Y 0x11
#define ABS_MISC 0x28
#define ABS_MAX 0x3f
#define ABS_CNT (ABS_MAX + 1)

#endif
