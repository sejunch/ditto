/*
 * input.h: input devices for programs, as Linux has them: each device is
 * /dev/input/eventN (evdev: every key, button and axis with its code and
 * time) and, when it is a joystick or game pad, /dev/input/jsN (joydev).
 * drivers/input.c keeps them; the drivers (usb_pad.c) describe a device,
 * register it and report its changes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_INPUT_H
#define KERNEL_INPUT_H

#include <kernel/types.h>
#include <uapi/linux/input.h>

struct input_client;

struct input_dev {
    char name[80], phys[32];
    struct input_id id;
    uint64_t evbit[1], keybit[KEY_CNT / 64], absbit[1];
    struct input_absinfo abs[ABS_CNT];
    uint64_t key[KEY_CNT / 64];     /* buttons held */
    /* the input core's */
    int num;                        /* eventN; jsN too when js >= 0 */
    int js;
    bool gone, changed;
    struct input_client *grab;
    uint8_t axmap[ABS_CNT];         /* joydev: axis number to code */
    uint16_t btnmap[KEY_CNT - BTN_MISC];
    int naxes, nbuttons;
};

/* A device with no capabilities yet; then the keys and axes it has. */
struct input_dev *input_new(const char *name, uint16_t bus, uint16_t vendor, uint16_t product, uint16_t version);
void input_set_key(struct input_dev *d, unsigned code);
void input_set_abs(struct input_dev *d, unsigned code, int min, int max, int fuzz, int flat);

/* /dev/input/eventN (and jsN for joysticks and pads); 0 or -errno. */
int input_register(struct input_dev *d);

/* A change (only changes are passed on), then the end of one report.
 * Any context, interrupts included. */
void input_report(struct input_dev *d, unsigned type, unsigned code, int value);
void input_sync(struct input_dev *d);

/* Unplugged: programs reading it get ENODEV; the device is kept. */
void input_gone(struct input_dev *d);

/* major 13 for the mice too (ps2mouse.c's fops at minor 63) */
void input_core_init(void);
extern const struct file_ops mice_fops;

#endif
