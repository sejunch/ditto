/*
 * usb_pad.c: USB game controllers, as input devices (input.c):
 * /dev/input/eventN and /dev/input/jsN.
 *
 * Two kinds:
 *   - HID joysticks and game pads (an application collection of Joystick,
 *     Game Pad or Multi-axis Controller): their report descriptor says
 *     where each button, axis and hat switch is in a report, and they get
 *     the codes Linux's hid-input gives them (buttons from BTN_GAMEPAD or
 *     BTN_JOYSTICK, then BTN_TRIGGER_HAPPY; X..Wheel to ABS_X..ABS_WHEEL;
 *     a hat to ABS_HAT0X and ABS_HAT0Y; the simulation page's throttle,
 *     rudder, accelerator and brake).
 *   - Xbox 360 controllers and the pads that copy them (a vendor-specific
 *     interface, subclass 0x5d, protocol 1): a 20-byte report of buttons,
 *     triggers and sticks, with Linux's xpad codes (BTN_A..BTN_THUMBR,
 *     sticks on ABS_X/Y/RX/RY with Y up negative, triggers on ABS_Z and
 *     ABS_RZ, the pad on the hat).
 *
 * Only changes are reported (input.c compares).  There is no rumble, and
 * Xbox One pads (which want a start packet on their OUT endpoint) are not
 * taken.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/input.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/usb.h>
#include <lib/format.h>
#include <lib/string.h>

#define MAX_PADS 16
#define MAX_FIELDS 96

enum { F_KEY, F_ABS, F_HAT };

struct pfield {
    uint8_t id, kind;
    uint16_t bit, size, code;
    int32_t lmin, lmax;
};

struct pad {
    struct usb_dev *d;
    struct input_dev *in;
    bool xpad, ids;
    int nf;
    struct pfield f[MAX_FIELDS];
};

static struct pad *pads[MAX_PADS];
static spinlock_t pad_lock = SPINLOCK_INIT("usbpad");

/* ---- HID report descriptors ---- */

static uint32_t item_u(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)p[i] << (8 * i);
    return v;
}

static int32_t item_s(const uint8_t *p, int n)
{
    uint32_t v = item_u(p, n);
    if (n == 1) return (int8_t)v;
    if (n == 2) return (int16_t)v;
    return (int32_t)v;
}

/* the input code of a usage (page << 16 | id) in an application; -1 for none */
static int usage_code(uint32_t u, uint32_t app, int *kind)
{
    uint16_t page = (uint16_t)(u >> 16), id = (uint16_t)u;
    *kind = F_ABS;
    if (page == 9 && id >= 1) {
        *kind = F_KEY;
        if (id > 16) return id - 17 < 40 ? BTN_TRIGGER_HAPPY + id - 17 : -1;
        return (app == 0x10005 ? BTN_GAMEPAD : BTN_JOYSTICK) + id - 1;
    }
    if (page == 1) {
        if (id >= 0x30 && id <= 0x38) return id - 0x30;            /* X .. Wheel */
        if (id == 0x39) {
            *kind = F_HAT;
            return ABS_HAT0X;
        }
        if (id >= 0x90 && id <= 0x93) {                             /* D-pad up, down, right, left */
            static const uint16_t dpad[4] = { BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_RIGHT, BTN_DPAD_LEFT };
            *kind = F_KEY;
            return dpad[id - 0x90];
        }
    }
    if (page == 2) {
        switch (id) {
        case 0xba: return ABS_RUDDER;
        case 0xbb: return ABS_THROTTLE;
        case 0xc4: return ABS_GAS;
        case 0xc5: return ABS_BRAKE;
        case 0xc8: return ABS_WHEEL;
        }
    }
    return -1;
}

/* the fields of a joystick's or pad's reports; false when it is neither */
static bool parse(struct pad *p, const uint8_t *desc, int len)
{
    uint32_t page = 0, rsize = 0, rcount = 0, app = 0;
    int32_t lmin = 0, lmax = 0;
    int lmax_n = 1;
    uint8_t id = 0;
    uint32_t usages[64], umin = 0, umax = 0;
    int nu = 0, depth = 0;
    bool range = false;
    static uint16_t offset[256];
    memset(offset, 0, sizeof offset);
    for (int i = 0; i < len;) {
        uint8_t b = desc[i];
        if (b == 0xFE) {                                            /* a long item */
            if (i + 1 >= len) break;
            i += 3 + desc[i + 1];
            continue;
        }
        int n = (b & 3) == 3 ? 4 : b & 3, type = (b >> 2) & 3, tag = b >> 4;
        if (i + 1 + n > len) break;
        const uint8_t *d = desc + i + 1;
        i += 1 + n;
        if (type == 1) {                                            /* global */
            switch (tag) {
            case 0: page = item_u(d, n); break;
            case 1: lmin = item_s(d, n); break;
            case 2:
                lmax = item_s(d, n);
                lmax_n = n;
                break;
            case 7: rsize = item_u(d, n); break;
            case 8:
                id = (uint8_t)item_u(d, n);
                p->ids = true;
                break;
            case 9: rcount = item_u(d, n); break;
            }
        } else if (type == 2) {                                     /* local */
            uint32_t v = item_u(d, n);
            if (n < 4) v |= page << 16;
            if (tag == 0 && nu < 64) usages[nu++] = v;
            else if (tag == 1) umin = v, range = true;
            else if (tag == 2) umax = v, range = true;
        } else if (type == 0) {                                     /* main */
            if (tag == 10) {                                        /* collection */
                if (depth == 0 && item_u(d, n) == 1 && nu) app = usages[0];
                depth++;
            } else if (tag == 12) {
                if (depth) depth--;
            } else if (tag == 8 && (app == 0x10004 || app == 0x10005 || app == 0x10008)) {   /* an input */
                uint32_t flags = item_u(d, n);
                /* a maximum that reads negative above a minimum of 0 or more is unsigned */
                int32_t hi = lmax < lmin && lmax_n < 4 ? (int32_t)((uint32_t)lmax & ((1u << (8 * lmax_n)) - 1)) : lmax;
                for (uint32_t k = 0; k < rcount && (flags & 3) == 2 && rsize && rsize <= 32; k++) {
                    uint32_t u = k < (uint32_t)nu ? usages[k] : range ? umin + k : nu ? usages[nu - 1] : 0;
                    if (range && u > umax) continue;
                    int kind, code = usage_code(u, app, &kind);
                    if (code < 0 || p->nf >= MAX_FIELDS) continue;
                    bool dup = false;
                    for (int j = 0; j < p->nf; j++) dup |= p->f[j].code == code && p->f[j].kind == kind;
                    if (dup) continue;
                    p->f[p->nf++] = (struct pfield){ id, (uint8_t)kind, (uint16_t)(offset[id] + k * rsize),
                                                     (uint16_t)rsize, (uint16_t)code, lmin, hi };
                }
                offset[id] = (uint16_t)(offset[id] + rsize * rcount);
            } else if (tag == 8) offset[id] = (uint16_t)(offset[id] + rsize * rcount);
            nu = 0;
            range = false;
        }
    }
    return p->nf > 0;
}

static int32_t field_value(const struct pfield *f, const uint8_t *r, int len)
{
    uint32_t v = 0;
    for (int b = 0; b < f->size; b++) {
        int at = f->bit + b;
        if (at / 8 >= len) return f->lmin < 0 ? 0 : f->lmin;
        v |= (uint32_t)((r[at / 8] >> (at % 8)) & 1) << b;
    }
    if (f->lmin < 0 && f->size < 32 && (v & (1u << (f->size - 1)))) v |= ~0u << f->size;
    return (int32_t)v;
}

static void hid_report(struct usb_dev *d, void *ctx, const uint8_t *data, int len)
{
    struct pad *p = ctx;
    if (p->in->gone || len < 1) return;
    uint8_t id = 0;
    if (p->ids) {
        id = data[0];
        data++;
        len--;
    }
    for (int i = 0; i < p->nf; i++) {
        const struct pfield *f = &p->f[i];
        if (f->id != id) continue;
        int32_t v = field_value(f, data, len);
        if (f->kind == F_KEY) input_report(p->in, EV_KEY, f->code, v != 0);
        else if (f->kind == F_ABS) input_report(p->in, EV_ABS, f->code, v);
        else {                                                      /* the hat: 8 directions from up, or none */
            static const int8_t hx[8] = { 0, 1, 1, 1, 0, -1, -1, -1 }, hy[8] = { -1, -1, 0, 1, 1, 1, 0, -1 };
            int x = 0, y = 0;
            if (v >= f->lmin && v <= f->lmax && f->lmax > f->lmin) {
                int dir = (int)((int64_t)(v - f->lmin) * 8 / ((int64_t)f->lmax - f->lmin + 1));
                x = hx[dir & 7];
                y = hy[dir & 7];
            }
            input_report(p->in, EV_ABS, ABS_HAT0X, x);
            input_report(p->in, EV_ABS, ABS_HAT0Y, y);
        }
    }
    input_sync(p->in);
}

/* ---- Xbox 360 ---- */

static void xpad_report(struct usb_dev *d, void *ctx, const uint8_t *r, int len)
{
    struct pad *p = ctx;
    struct input_dev *in = p->in;
    if (in->gone || len < 14 || r[0] != 0x00 || r[1] != 0x14) return;   /* not the input report */
    static const struct { uint8_t byte, bit; uint16_t code; } btn[] = {
        { 2, 4, BTN_START }, { 2, 5, BTN_SELECT }, { 2, 6, BTN_THUMBL }, { 2, 7, BTN_THUMBR }, { 3, 0, BTN_TL },
        { 3, 1, BTN_TR }, { 3, 2, BTN_MODE }, { 3, 4, BTN_A }, { 3, 5, BTN_B }, { 3, 6, BTN_X }, { 3, 7, BTN_Y },
    };
    for (unsigned i = 0; i < sizeof btn / sizeof *btn; i++)
        input_report(in, EV_KEY, btn[i].code, (r[btn[i].byte] >> btn[i].bit) & 1);
    input_report(in, EV_ABS, ABS_HAT0X, ((r[2] >> 3) & 1) - ((r[2] >> 2) & 1));
    input_report(in, EV_ABS, ABS_HAT0Y, ((r[2] >> 1) & 1) - (r[2] & 1));
    input_report(in, EV_ABS, ABS_Z, r[4]);
    input_report(in, EV_ABS, ABS_RZ, r[5]);
    input_report(in, EV_ABS, ABS_X, (int16_t)(r[6] | r[7] << 8));
    input_report(in, EV_ABS, ABS_Y, ~(int16_t)(r[8] | r[9] << 8));
    input_report(in, EV_ABS, ABS_RX, (int16_t)(r[10] | r[11] << 8));
    input_report(in, EV_ABS, ABS_RY, ~(int16_t)(r[12] | r[13] << 8));
    input_sync(in);
}

/* ---- probing ---- */

static const struct usb_endpoint_desc *in_ep(const struct usb_iface *intf)
{
    for (int i = 0; i + 2 <= intf->extra_len;) {
        const uint8_t *x = intf->extra + i;
        if (!x[0]) break;
        if (x[1] == USB_DT_ENDPOINT && x[0] >= 7) {
            const struct usb_endpoint_desc *ep = (const void *)x;
            if ((ep->bEndpointAddress & 0x80) && (ep->bmAttributes & 3) == 3) return ep;
        }
        i += x[0];
    }
    return NULL;
}

static uint16_t hid_desc_len(const struct usb_iface *intf)
{
    for (int i = 0; i + 9 <= intf->extra_len;) {
        const uint8_t *x = intf->extra + i;
        if (!x[0]) break;
        if (x[1] == USB_DT_HID && x[0] >= 9 && x[6] == 0x22) return (uint16_t)(x[7] | x[8] << 8);
        i += x[0];
    }
    return 0;
}

static bool add_pad(struct pad *p, const struct usb_endpoint_desc *ep, usb_intr_fn fn)
{
    uint64_t fl = spin_lock_irqsave(&pad_lock);
    int slot = -1;
    for (int i = 0; i < MAX_PADS && slot < 0; i++)
        if (!pads[i]) slot = i;
    if (slot >= 0) pads[slot] = p;
    spin_unlock_irqrestore(&pad_lock, fl);
    if (slot < 0) return false;
    uint16_t mps = ep->wMaxPacketSize & 0x7FF;
    if (input_register(p->in) || usb_open_endpoint(p->d, ep, NULL) ||
        usb_interrupt_start(p->d, ep->bEndpointAddress, mps ? mps : 8, fn, p)) {
        fl = spin_lock_irqsave(&pad_lock);
        pads[slot] = NULL;
        spin_unlock_irqrestore(&pad_lock, fl);
        if (p->in->num >= 0) input_gone(p->in);
        return false;
    }
    printk("usb %s: 게임 컨트롤러 준비됨 (%s, 축 %d개, 버튼 %d개, event%d%s)\n", usb_name(p->d), p->in->name,
           p->in->naxes, p->in->nbuttons, p->in->num, p->in->js >= 0 ? ", js" : "");
    return true;
}

static struct pad *new_pad(struct usb_dev *d, const struct usb_iface *intf, const char *fallback)
{
    struct pad *p = kzalloc(sizeof *p);
    if (!p) return NULL;
    p->d = d;
    const struct usb_device_desc *dd = usb_device_desc(d);
    const char *name = usb_product(d)[0] ? usb_product(d) : fallback;
    p->in = input_new(name, BUS_USB, dd->idVendor, dd->idProduct, dd->bcdDevice);
    if (!p->in) {
        kfree(p);
        return NULL;
    }
    snprintf(p->in->phys, sizeof p->in->phys, "usb-%s/input%d", usb_name(d), intf->desc->bInterfaceNumber);
    return p;
}

bool usb_pad_probe(struct usb_dev *d, const struct usb_iface *intf)
{
    const struct usb_interface_desc *id = intf->desc;
    const struct usb_endpoint_desc *ep = in_ep(intf);
    if (!ep) return false;
    if (id->bInterfaceClass == 0xFF && id->bInterfaceSubClass == 0x5D && id->bInterfaceProtocol == 0x01) {
        struct pad *p = new_pad(d, intf, "Microsoft X-Box 360 pad");
        if (!p) return false;
        p->xpad = true;
        static const uint16_t keys[] = { BTN_A, BTN_B, BTN_X, BTN_Y, BTN_TL, BTN_TR, BTN_SELECT, BTN_START,
                                         BTN_MODE, BTN_THUMBL, BTN_THUMBR };
        for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++) input_set_key(p->in, keys[i]);
        static const uint8_t sticks[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };
        for (unsigned i = 0; i < 4; i++) input_set_abs(p->in, sticks[i], -32768, 32767, 16, 128);
        input_set_abs(p->in, ABS_Z, 0, 255, 0, 0);
        input_set_abs(p->in, ABS_RZ, 0, 255, 0, 0);
        input_set_abs(p->in, ABS_HAT0X, -1, 1, 0, 0);
        input_set_abs(p->in, ABS_HAT0Y, -1, 1, 0, 0);
        if (add_pad(p, ep, xpad_report)) return true;
        kfree(p);
        return false;
    }
    if (id->bInterfaceClass != 3 || id->bInterfaceSubClass == 1) return false;     /* boot devices are keyboards and mice */
    uint16_t rlen = hid_desc_len(intf);
    if (!rlen || rlen > 4096) return false;
    uint8_t *rd = kmalloc(rlen);
    if (!rd) return false;
    int n = usb_control(d, USB_DIR_IN | USB_RECIP_IFACE, USB_REQ_GET_DESCRIPTOR, 0x2200, id->bInterfaceNumber, rd, rlen);
    struct pad *p = n > 0 ? new_pad(d, intf, "USB game controller") : NULL;
    bool ok = p && parse(p, rd, n);
    kfree(rd);
    if (!ok) {
        if (p) {
            kfree(p->in);
            kfree(p);
        }
        return false;
    }
    for (int i = 0; i < p->nf; i++) {
        struct pfield *f = &p->f[i];
        if (f->kind == F_KEY) input_set_key(p->in, f->code);
        else if (f->kind == F_HAT) {
            input_set_abs(p->in, ABS_HAT0X, -1, 1, 0, 0);
            input_set_abs(p->in, ABS_HAT0Y, -1, 1, 0, 0);
        } else {
            int32_t r = f->lmax - f->lmin;
            input_set_abs(p->in, f->code, f->lmin, f->lmax, r >> 8, r >> 4);
        }
    }
    usb_control(d, USB_TYPE_CLASS | USB_RECIP_IFACE, 0x0A, 0, id->bInterfaceNumber, NULL, 0);     /* SET_IDLE 0 */
    if (add_pad(p, ep, hid_report)) return true;
    kfree(p);
    return false;
}

void usb_pad_gone(struct usb_dev *d)
{
    uint64_t fl = spin_lock_irqsave(&pad_lock);
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && pads[i]->d == d) {
            input_gone(pads[i]->in);        /* the pad stays: a report may be on its way */
            pads[i] = NULL;
        }
    spin_unlock_irqrestore(&pad_lock, fl);
}
