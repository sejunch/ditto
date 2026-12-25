/*
 * pads.c: the game controllers Ditto's kernel has as /dev/input/event*
 * (evdev), for XInput (xinput.c) and DirectInput (dinput.c).
 *
 * A device is a controller when it has X and Y axes and the buttons of a
 * joystick or pad.  They are looked for again at most once a second, and
 * read without blocking whenever a program asks for their state, so
 * nothing runs while no one asks.  Each pad's axes are scaled to
 * -32768..32767, its hat becomes a POV in hundredths of a degree, and its
 * buttons are numbered in order of their codes.  For XInput a pad is also
 * seen as an Xbox pad: one that has Linux's xpad codes as it is; any
 * other by place (the first four buttons A B X Y, then the shoulders,
 * the triggers, Back, Start and the sticks' buttons; Z and Rz as the
 * right stick when there are no Rx and Ry).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "../../kernel/include/uapi/linux/input.h"
#include "gameinput.h"

struct dev {
    int fd;
    int num;                        /* eventN */
    struct input_absinfo ai[ABS_CNT];
    uint8_t keybit[KEY_CNT / 8], absbit[8];
    int abs[ABS_CNT];
    uint8_t key[KEY_CNT / 8];
    uint16_t btn[PAD_BUTTONS];      /* button number to code */
    struct pad_state st;
};

static struct dev devs[PAD_MAX];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static double last_scan = -10;

static int bit(const uint8_t *b, unsigned n) { return (b[n / 8] >> (n % 8)) & 1; }

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static void open_one(int num)
{
    for (int i = 0; i < PAD_MAX; i++)
        if (devs[i].st.connected && devs[i].num == num) return;
    int slot = -1;
    for (int i = 0; i < PAD_MAX && slot < 0; i++)
        if (!devs[i].st.connected) slot = i;
    if (slot < 0) return;
    char path[32];
    snprintf(path, sizeof path, "/dev/input/event%d", num);
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct dev *d = &devs[slot];
    memset(d, 0, sizeof *d);
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof d->keybit), d->keybit);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof d->absbit), d->absbit);
    int pad = bit(d->absbit, ABS_X) && bit(d->absbit, ABS_Y);
    int buttons = 0;
    for (unsigned c = BTN_JOYSTICK; c < BTN_JOYSTICK + 0x20; c++) buttons |= bit(d->keybit, c);
    if (!pad || !buttons) {
        close(fd);
        return;
    }
    d->fd = fd;
    d->num = num;
    struct input_id id;
    if (ioctl(fd, EVIOCGID, &id) == 0) d->st.vendor = id.vendor, d->st.product = id.product;
    ioctl(fd, EVIOCGNAME(sizeof d->st.name - 1), d->st.name);
    for (unsigned c = BTN_MISC; c < KEY_CNT && d->st.nbuttons < PAD_BUTTONS; c++)
        if (bit(d->keybit, c)) d->btn[d->st.nbuttons++] = (uint16_t)c;
    for (int a = 0; a < ABS_CNT; a++)
        if (bit(d->absbit, a)) {
            ioctl(fd, EVIOCGABS(a), &d->ai[a]);
            d->abs[a] = d->ai[a].value;
        }
    ioctl(fd, EVIOCGKEY(sizeof d->key), d->key);
    d->st.xbox = bit(d->keybit, BTN_A) && bit(d->keybit, BTN_MODE) && bit(d->keybit, BTN_THUMBR) &&
                 bit(d->absbit, ABS_RX) && bit(d->absbit, ABS_Z);
    d->st.connected = 1;
}

static void scan(void)
{
    for (int n = 0; n < 32; n++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", n);
        if (access(path, F_OK) == 0) open_one(n);
    }
}

/* evdev's value of axis a as -32768..32767 */
static int scaled(const struct dev *d, int a)
{
    const struct input_absinfo *ai = &d->ai[a];
    long range = (long)ai->maximum - ai->minimum;
    if (range <= 0) return 0;
    long v = ((long)d->abs[a] - ai->minimum) * 65535 / range - 32768;
    return (int)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

static int16_t neg(int v) { return (int16_t)(v <= -32768 ? 32767 : -v > 32767 ? 32767 : -v); }

/* the state from the evdev values */
static void derive(struct dev *d)
{
    struct pad_state *s = &d->st;
    static const int axes[PAD_AXES] = { ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_THROTTLE, ABS_RUDDER };
    for (int i = 0; i < PAD_AXES; i++) {
        s->has_axis[i] = bit(d->absbit, axes[i]);
        s->axis[i] = s->has_axis[i] ? scaled(d, axes[i]) : 0;
    }
    int hx = bit(d->absbit, ABS_HAT0X) ? d->abs[ABS_HAT0X] : 0, hy = bit(d->absbit, ABS_HAT0Y) ? d->abs[ABS_HAT0Y] : 0;
    static const int pov[3][3] = { { 31500, 0, 4500 }, { 27000, -1, 9000 }, { 22500, 18000, 13500 } };
    s->hat = hx || hy ? pov[(hy > 0) - (hy < 0) + 1][(hx > 0) - (hx < 0) + 1] : -1;
    for (int i = 0; i < s->nbuttons; i++) s->button[i] = (uint8_t)bit(d->key, d->btn[i]);

    /* as an Xbox pad */
    uint16_t b = 0;
    b |= hy < 0 ? 0x1 : 0;
    b |= hy > 0 ? 0x2 : 0;
    b |= hx < 0 ? 0x4 : 0;
    b |= hx > 0 ? 0x8 : 0;
    if (s->xbox) {
        static const struct { uint16_t code, mask; } m[] = {
            { BTN_START, 0x10 }, { BTN_SELECT, 0x20 }, { BTN_THUMBL, 0x40 }, { BTN_THUMBR, 0x80 }, { BTN_TL, 0x100 },
            { BTN_TR, 0x200 }, { BTN_MODE, 0x400 }, { BTN_A, 0x1000 }, { BTN_B, 0x2000 }, { BTN_X, 0x4000 },
            { BTN_Y, 0x8000 },
        };
        for (unsigned i = 0; i < sizeof m / sizeof *m; i++)
            if (bit(d->key, m[i].code)) b |= m[i].mask;
        s->lt = (uint8_t)((s->axis[2] + 32768) >> 8);
        s->rt = (uint8_t)((s->axis[5] + 32768) >> 8);
        s->lx = (int16_t)s->axis[0];
        s->ly = neg(s->axis[1]);
        s->rx = (int16_t)s->axis[3];
        s->ry = neg(s->axis[4]);
    } else {
        static const uint16_t by_place[12] = { 0x1000, 0x2000, 0x4000, 0x8000, 0x100, 0x200, 0, 0, 0x20, 0x10, 0x40, 0x80 };
        for (int i = 0; i < s->nbuttons && i < 12; i++)
            if (s->button[i]) b |= by_place[i];
        int right_x = s->has_axis[3] ? 3 : 2, right_y = s->has_axis[4] ? 4 : 5;
        s->lx = (int16_t)s->axis[0];
        s->ly = neg(s->axis[1]);
        s->rx = (int16_t)s->axis[right_x];
        s->ry = neg(s->axis[right_y]);
        int gas = bit(d->absbit, ABS_GAS), brake = bit(d->absbit, ABS_BRAKE);
        s->lt = brake ? (uint8_t)((scaled(d, ABS_BRAKE) + 32768) >> 8) : s->nbuttons > 6 && s->button[6] ? 255 : 0;
        s->rt = gas ? (uint8_t)((scaled(d, ABS_GAS) + 32768) >> 8) : s->nbuttons > 7 && s->button[7] ? 255 : 0;
    }
    s->xbuttons = b;
}

/* what has come since the last look */
static void drain(struct dev *d)
{
    struct input_event ev[64];
    int changed = 0;
    for (;;) {
        ssize_t n = read(d->fd, ev, sizeof ev);
        if (n < 0 && errno == ENODEV) {
            close(d->fd);
            d->st.connected = 0;
            return;
        }
        if (n <= 0) break;
        for (ssize_t i = 0; i < n / (ssize_t)sizeof *ev; i++) {
            const struct input_event *e = &ev[i];
            if (e->type == EV_KEY && e->code < KEY_CNT) {
                if (e->value) d->key[e->code / 8] |= (uint8_t)(1u << (e->code % 8));
                else d->key[e->code / 8] &= (uint8_t)~(1u << (e->code % 8));
                changed = 1;
            } else if (e->type == EV_ABS && e->code < ABS_CNT) {
                d->abs[e->code] = e->value;
                changed = 1;
            }
        }
    }
    if (changed) d->st.packet++;
}

int pads_poll(struct pad_state *out)
{
    pthread_mutex_lock(&lock);
    double t = now_s();
    if (t - last_scan >= 1) {
        last_scan = t;
        scan();
    }
    int used = 0;
    for (int i = 0; i < PAD_MAX; i++) {
        struct dev *d = &devs[i];
        if (d->st.connected) {
            drain(d);
            if (d->st.connected) derive(d);
        }
        out[i] = d->st;
        if (d->st.connected) used = i + 1;
    }
    pthread_mutex_unlock(&lock);
    return used;
}
