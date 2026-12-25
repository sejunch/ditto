/*
 * gamepad: game controllers through /dev/input/event* (evdev) and
 * /dev/input/js* (joydev).
 *
 * Without controllers (plain `make test`) there is nothing to check.
 * `make check-gameio` plugs two into QEMU's xHCI through usb-redir,
 * played by the host (tools/gameiotest.c): a HID game pad of 12 buttons,
 * four axes and a hat, and an Xbox 360 pad.  The host changes what they
 * report when these tests say "pad: 단계 N":
 *
 *   1. the HID pad: buttons 1 and 12, X right, Y up, the hat right;
 *      the Xbox pad: A and Start, the left stick right and down, the left
 *      trigger full, the pad up
 *   2. both let go
 *   3. the HID pad: button 3; the Xbox pad: B and the right stick left
 *   4-6. padcheck.exe's and padcheck32.exe's (XInput, DirectInput)
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <time.h>

#include "../../kernel/include/uapi/linux/input.h"
#include "../../kernel/include/uapi/linux/joystick.h"

#define HID_VENDOR 0x1209
#define HID_PRODUCT 0xd170
#define XBOX_VENDOR 0x045e
#define XBOX_PRODUCT 0x028e

static bool bit(const uint8_t *b, unsigned n) { return (b[n / 8] >> (n % 8)) & 1; }

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* the event device of vendor:product, or -1 */
static int open_pad(unsigned vendor, unsigned product, int *num)
{
    for (int i = 0; i < 32; i++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/input/event%d", i);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        struct input_id id;
        if (ioctl(fd, EVIOCGID, &id) == 0 && id.vendor == vendor && id.product == product) {
            if (num) *num = i;
            return fd;
        }
        close(fd);
    }
    return -1;
}

/* the pads are there: check-gameio boots with "pads=2" and they may still
 * be coming up when the tests start, so they are waited for (20 s) */
static bool have_pads(void)
{
    static int known = -1;
    if (known >= 0) return known;
    char cmd[512] = "";
    FILE *f = fopen("/proc/cmdline", "r");
    if (f) {
        if (!fgets(cmd, sizeof cmd, f)) cmd[0] = 0;
        fclose(f);
    }
    known = strstr(cmd, "pads=2") != NULL;
    if (!known) return false;
    for (int i = 0; i < 200; i++) {
        int a = open_pad(HID_VENDOR, HID_PRODUCT, NULL), b = open_pad(XBOX_VENDOR, XBOX_PRODUCT, NULL);
        if (a >= 0) close(a);
        if (b >= 0) close(b);
        if (a >= 0 && b >= 0) break;
        usleep(100000);
    }
    return true;
}

static void phase(int n)
{
    printf("    pad: 단계 %d\n", n);
    fflush(stdout);
}

/* what a device holds, as its events say */
struct state {
    uint8_t keys[KEY_CNT / 8];
    int abs[ABS_CNT];
};

static void read_state(int fd, struct state *s)
{
    memset(s, 0, sizeof *s);
    ioctl(fd, EVIOCGKEY(sizeof s->keys), s->keys);
    for (int a = 0; a < ABS_CNT; a++) {
        struct input_absinfo ai;
        if (ioctl(fd, EVIOCGABS(a), &ai) == 0) s->abs[a] = ai.value;
    }
}

struct want {
    int keys[8], nkeys;             /* held; every other key up */
    int abs[8][2], nabs;            /* code, value */
};

static bool matches(const struct state *s, const struct want *w)
{
    for (unsigned k = 0; k < KEY_CNT; k++) {
        bool held = false;
        for (int i = 0; i < w->nkeys; i++) held |= w->keys[i] == (int)k;
        if (bit(s->keys, k) != held) return false;
    }
    for (int i = 0; i < w->nabs; i++)
        if (s->abs[w->abs[i][0]] != w->abs[i][1]) return false;
    return true;
}

/* Events until the state is w (true), or 5 s; the events also count
 * SYN_REPORTs into *syns */
static bool wait_for(int fd, struct state *s, const struct want *w, int *syns)
{
    double end = now() + 5;
    while (now() < end) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 100) <= 0) continue;
        struct input_event ev[32];
        ssize_t n = read(fd, ev, sizeof ev);
        for (ssize_t i = 0; i < n / (ssize_t)sizeof *ev; i++) {
            if (ev[i].type == EV_KEY && ev[i].code < KEY_CNT) {
                if (ev[i].value) s->keys[ev[i].code / 8] |= (uint8_t)(1u << (ev[i].code % 8));
                else s->keys[ev[i].code / 8] &= (uint8_t)~(1u << (ev[i].code % 8));
            } else if (ev[i].type == EV_ABS && ev[i].code < ABS_CNT) s->abs[ev[i].code] = ev[i].value;
            else if (ev[i].type == EV_SYN && ev[i].code == SYN_REPORT) {
                if (syns) (*syns)++;
                if (matches(s, w)) return true;
            }
        }
    }
    return false;
}

T(evdev_describes_the_pads)
{
    if (!have_pads()) return;
    int hid = open_pad(HID_VENDOR, HID_PRODUCT, NULL), xbox = open_pad(XBOX_VENDOR, XBOX_PRODUCT, NULL);
    CHECK(hid >= 0);
    CHECK(xbox >= 0);
    if (hid < 0 || xbox < 0) return;
    int v = 0;
    CHECK(ioctl(hid, EVIOCGVERSION, &v) == 0 && v == EV_VERSION);
    char name[80] = "";
    CHECK(ioctl(hid, EVIOCGNAME(sizeof name), name) > 0);
    CHECK(!strcmp(name, "Ditto Test Pad"));
    CHECK(ioctl(xbox, EVIOCGNAME(sizeof name), name) > 0);
    CHECK(!strcmp(name, "Ditto Xbox Pad"));
    struct input_id id;
    CHECK(ioctl(xbox, EVIOCGID, &id) == 0 && id.bustype == BUS_USB);
    char phys[64] = "";
    CHECK(ioctl(hid, EVIOCGPHYS(sizeof phys), phys) > 0 && !strncmp(phys, "usb-", 4));

    uint8_t ev[4] = { 0 }, keys[KEY_CNT / 8] = { 0 }, abs[8] = { 0 };
    CHECK(ioctl(hid, EVIOCGBIT(0, sizeof ev), ev) > 0 && bit(ev, EV_KEY) && bit(ev, EV_ABS));
    CHECK(ioctl(hid, EVIOCGBIT(EV_KEY, sizeof keys), keys) > 0);
    int nbtn = 0;
    for (unsigned k = 0; k < KEY_CNT; k++) nbtn += bit(keys, k);
    CHECK_EQ(nbtn, 12);
    CHECK(bit(keys, BTN_GAMEPAD) && bit(keys, BTN_GAMEPAD + 11));
    CHECK(ioctl(hid, EVIOCGBIT(EV_ABS, sizeof abs), abs) > 0);
    CHECK(bit(abs, ABS_X) && bit(abs, ABS_Y) && bit(abs, ABS_Z) && bit(abs, ABS_RZ) && bit(abs, ABS_HAT0X) &&
          bit(abs, ABS_HAT0Y) && !bit(abs, ABS_RX));
    struct input_absinfo ai;
    CHECK(ioctl(hid, EVIOCGABS(ABS_X), &ai) == 0 && ai.minimum == -127 && ai.maximum == 127);
    CHECK(ioctl(hid, EVIOCGABS(ABS_HAT0X), &ai) == 0 && ai.minimum == -1 && ai.maximum == 1);

    memset(keys, 0, sizeof keys);
    CHECK(ioctl(xbox, EVIOCGBIT(EV_KEY, sizeof keys), keys) > 0);
    CHECK(bit(keys, BTN_A) && bit(keys, BTN_Y) && bit(keys, BTN_START) && bit(keys, BTN_THUMBR) && bit(keys, BTN_MODE));
    CHECK(ioctl(xbox, EVIOCGABS(ABS_X), &ai) == 0 && ai.minimum == -32768 && ai.maximum == 32767 && ai.flat == 128);
    CHECK(ioctl(xbox, EVIOCGABS(ABS_Z), &ai) == 0 && ai.minimum == 0 && ai.maximum == 255);
    CHECK(ioctl(hid, EVIOCGRAB, 1) == 0);
    CHECK(ioctl(hid, EVIOCGRAB, 0) == 0);
    close(hid);
    close(xbox);
}

T(pads_report_their_changes)
{
    if (!have_pads()) return;
    int hid = open_pad(HID_VENDOR, HID_PRODUCT, NULL), xbox = open_pad(XBOX_VENDOR, XBOX_PRODUCT, NULL);
    CHECK(hid >= 0 && xbox >= 0);
    if (hid < 0 || xbox < 0) return;
    struct state hs, xs;
    read_state(hid, &hs);
    read_state(xbox, &xs);
    int clk = CLOCK_MONOTONIC;
    CHECK(ioctl(hid, EVIOCSCLOCKID, &clk) == 0);
    phase(1);
    struct want h1 = { { BTN_GAMEPAD, BTN_GAMEPAD + 11 }, 2,
                       { { ABS_X, 127 }, { ABS_Y, -127 }, { ABS_HAT0X, 1 }, { ABS_HAT0Y, 0 } }, 4 };
    struct want x1 = { { BTN_A, BTN_START }, 2,
                       { { ABS_X, 32767 }, { ABS_Y, 32767 }, { ABS_Z, 255 }, { ABS_HAT0Y, -1 }, { ABS_HAT0X, 0 } }, 5 };
    int syns = 0;
    CHECK(wait_for(hid, &hs, &h1, &syns));
    CHECK(wait_for(xbox, &xs, &x1, NULL));
    phase(2);
    struct want h2 = { { 0 }, 0, { { ABS_X, 0 }, { ABS_Y, 0 }, { ABS_HAT0X, 0 }, { ABS_HAT0Y, 0 } }, 4 };
    struct want x2 = { { 0 }, 0, { { ABS_X, 0 }, { ABS_Y, -1 }, { ABS_Z, 0 }, { ABS_HAT0Y, 0 } }, 4 };
    CHECK(wait_for(hid, &hs, &h2, &syns));
    CHECK(wait_for(xbox, &xs, &x2, NULL));
    CHECK(syns >= 2);
    /* the state read back agrees */
    struct state now_h;
    read_state(hid, &now_h);
    CHECK(matches(&now_h, &h2));
    close(hid);
    close(xbox);
}

/* what a joystick holds, as its events say */
struct jstate {
    short axis[ABS_CNT];
    uint8_t button[KEY_CNT];
};

/* js events into s until button or axis number is value, or 5 s */
static bool js_wait(int fd, struct jstate *s, int type, int number, int value)
{
    double end = now() + 5;
    for (;;) {
        if ((type == JS_EVENT_BUTTON ? s->button[number] : s->axis[number]) == value) return true;
        if (now() > end) return false;
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 100) <= 0) continue;
        struct js_event e[16];
        ssize_t n = read(fd, e, sizeof e);
        for (ssize_t i = 0; i < n / (ssize_t)sizeof *e; i++) {
            if ((e[i].type & ~JS_EVENT_INIT) == JS_EVENT_BUTTON) s->button[e[i].number] = (uint8_t)e[i].value;
            else if ((e[i].type & ~JS_EVENT_INIT) == JS_EVENT_AXIS && e[i].number < ABS_CNT) s->axis[e[i].number] = e[i].value;
        }
    }
}

T(joydev_reads_the_pads)
{
    if (!have_pads()) return;
    int hid = -1, xbox = -1;
    for (int i = 0; i < 8; i++) {
        char p[32], name[80] = "";
        snprintf(p, sizeof p, "/dev/input/js%d", i);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        ioctl(fd, JSIOCGNAME(sizeof name), name);
        if (!strcmp(name, "Ditto Test Pad")) hid = fd;
        else if (!strcmp(name, "Ditto Xbox Pad")) xbox = fd;
        else close(fd);
    }
    CHECK(hid >= 0 && xbox >= 0);
    if (hid < 0 || xbox < 0) return;
    unsigned version = 0;
    unsigned char axes = 0, buttons = 0;
    CHECK(ioctl(hid, JSIOCGVERSION, &version) == 0 && version == JS_VERSION);
    CHECK(ioctl(hid, JSIOCGAXES, &axes) == 0 && ioctl(hid, JSIOCGBUTTONS, &buttons) == 0);
    CHECK_EQ(axes, 6);
    CHECK_EQ(buttons, 12);
    uint8_t axmap[ABS_CNT];
    CHECK(ioctl(hid, JSIOCGAXMAP(sizeof axmap), axmap) == 0 && axmap[3] == ABS_RZ && axmap[4] == ABS_HAT0X);
    /* the state first, as init events */
    struct js_event e[32];
    ssize_t n = read(hid, e, sizeof e);
    int inits = 0;
    for (ssize_t i = 0; i < n / (ssize_t)sizeof *e; i++) inits += (e[i].type & JS_EVENT_INIT) != 0;
    CHECK_EQ(inits, 18);
    CHECK(ioctl(xbox, JSIOCGAXES, &axes) == 0 && axes == 8);
    CHECK(ioctl(xbox, JSIOCGBUTTONS, &buttons) == 0 && buttons == 11);
    while (read(xbox, e, sizeof e) > 0)
        ;
    phase(3);
    static struct jstate hs, xs;
    CHECK(js_wait(hid, &hs, JS_EVENT_BUTTON, 2, 1));                    /* button 3: BTN_C, the third */
    CHECK(js_wait(xbox, &xs, JS_EVENT_BUTTON, 1, 1));                   /* B */
    CHECK(js_wait(xbox, &xs, JS_EVENT_AXIS, 3, -32767));                /* the right stick (ABS_RX, the fourth) left */
    close(hid);
    close(xbox);
}

/* Windows programs read them through XInput and DirectInput (padcheck.exe
 * and padcheck32.exe, user/w64/test/padcheck.c), asking for states 4-6 */
T(windows_programs_read_the_pads)
{
    if (!have_pads()) return;
    const char *exes[2] = { "/bin/padcheck.exe", "/bin/padcheck32.exe" };
    for (int i = 0; i < 2; i++) {
        if (access(exes[i], F_OK) != 0) continue;
        char cmd[96];
        snprintf(cmd, sizeof cmd, "winrun %s", exes[i]);
        fflush(stdout);
        int st = system(cmd);
        printf("    %s: %s\n", exes[i] + 5, st == 0 ? "XInput, DirectInput 통과" : "실패");
        CHECK_EQ(st, 0);
    }
}

T_MAIN("gamepad",
       TCASE(evdev_describes_the_pads),
       TCASE(pads_report_their_changes),
       TCASE(joydev_reads_the_pads),
       TCASE(windows_programs_read_the_pads))
