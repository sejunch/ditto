/*
 * usb_hid.c: USB keyboards, mice and tablets.
 *
 * A keyboard is put in the boot protocol, whose 8-byte report every USB
 * keyboard knows: the modifier keys as bits, then up to six keys held
 * down.  Comparing each report with the last one gives presses and
 * releases, which become PS/2 scancode set 1 bytes and go through the
 * same decoder as the PS/2 keyboard (drivers/ps2kbd.c): the console's
 * keymap, 한/영 switching and the display server's raw mode all work the
 * same.  USB keyboards do not repeat a held key, so a thread does it:
 * after the delay and at the rate the PS/2 keyboard was given (KDKBDREP;
 * 500 ms and 30 a second at first).  The same thread lights Caps Lock and
 * Num Lock.
 *
 * A mouse or a tablet is read in the report protocol, with the fields
 * found in its report descriptor (X, Y, the wheel, buttons), so a wheel
 * works and an absolute pointer (QEMU's and VirtualBox's USB tablet, a
 * touch screen) works too: its positions become movements, and the first
 * report after /dev/input/mice is opened moves the cursor to the corner
 * first so both agree where it is.  A boot mouse whose descriptor cannot
 * be read falls back to the boot protocol's three bytes.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/fbcon.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/usb.h>
#include <kernel/wait.h>
#include <lib/string.h>

#define HID_GET_REPORT_DESC 0x06
#define HID_SET_REPORT   0x09
#define HID_SET_IDLE     0x0A
#define HID_SET_PROTOCOL 0x0B

#define MAX_KBDS 8
#define MAX_PTRS 8

/* ---- keyboards ---- */

/* HID usage (keyboard page) to set 1: 0x100 marks an 0xE0 prefix. */
static const uint16_t usage_to_set1[0x66] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19,
    0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    [0x1E] = 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    [0x28] = 0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35,
    0x3A,
    [0x3A] = 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,
    [0x46] = 0x137, 0x46, 0, 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151, 0x14D, 0x14B, 0x150, 0x148,
    [0x53] = 0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,
    [0x64] = 0x56, 0x15D,
};

/* the modifier bits: LCtrl LShift LAlt LGui RCtrl RShift RAlt RGui */
static const uint16_t mod_to_set1[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

struct kbd {
    struct usb_dev *d;
    uint8_t iface;
    uint8_t prev[8];
    uint16_t repeat;                /* set 1 code held down, 0 none */
    uint64_t repeat_at;             /* ms */
    uint8_t leds_sent;
    bool gone;
};

static struct kbd *kbds[MAX_KBDS];
static spinlock_t hid_lock = SPINLOCK_INIT("usbhid");
static struct wait_queue hid_wq = WAIT_QUEUE_INIT(hid_wq);
static bool thread_started;

static uint64_t now_ms(void) { return clock_monotonic_ns() / 1000000; }

static void send_code(uint16_t code, bool up)
{
    uint8_t b[2];
    int n = 0;
    if (code & 0x100) b[n++] = 0xE0;
    b[n++] = (uint8_t)((code & 0x7F) | (up ? 0x80 : 0));
    kbd_scancodes(b, n);
}

static uint16_t key_code(uint8_t usage)
{
    if (usage < sizeof usage_to_set1 / sizeof usage_to_set1[0]) return usage_to_set1[usage];
    switch (usage) {
    case 0x87: return 0x73;         /* International1 (Ro) */
    case 0x88: return 0x70;         /* Katakana/Hiragana */
    case 0x89: return 0x7D;         /* Yen */
    case 0x8A: return 0x79;         /* Henkan */
    case 0x8B: return 0x7B;         /* Muhenkan */
    }
    return 0;
}

static bool held(const uint8_t *r, uint8_t usage)
{
    for (int i = 2; i < 8; i++)
        if (r[i] == usage) return true;
    return false;
}

static void kbd_report(struct usb_dev *d, void *ctx, const uint8_t *data, int len)
{
    (void)d;
    struct kbd *k = ctx;
    if (len < 8) return;
    if (data[2] == 1) return;       /* too many keys at once: no change */
    uint64_t fl = spin_lock_irqsave(&hid_lock);
    uint8_t now_mod = data[0], was = k->prev[0];
    for (int i = 0; i < 8; i++)
        if ((now_mod ^ was) & (1u << i)) send_code(mod_to_set1[i], !(now_mod & (1u << i)));
    for (int i = 2; i < 8; i++) {
        uint8_t u = k->prev[i];
        if (u > 3 && !held(data, u)) {
            if (u == 0x90 || u == 0x91) continue;   /* 한/영, 한자: no release */
            uint16_t code = key_code(u);
            if (code) send_code(code, true);
            if (code == k->repeat) k->repeat = 0;
        }
    }
    for (int i = 2; i < 8; i++) {
        uint8_t u = data[i];
        if (u <= 3 || held(k->prev, u)) continue;
        if (u == 0x90 || u == 0x91) {
            /* a Korean PS/2 keyboard sends these alone, once */
            uint8_t b = u == 0x90 ? 0xF2 : 0xF1;
            kbd_scancodes(&b, 1);
            continue;
        }
        if (u == 0x48) {            /* Pause: E1 1D 45 E1 9D C5 */
            static const uint8_t pause[6] = { 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5 };
            kbd_scancodes(pause, 6);
            continue;
        }
        uint16_t code = key_code(u);
        if (!code) continue;
        send_code(code, false);
        k->repeat = code;
        int rd, rp;
        kbd_get_repeat(&rd, &rp);
        k->repeat_at = now_ms() + (uint64_t)rd;
    }
    memcpy(k->prev, data, 8);
    spin_unlock_irqrestore(&hid_lock, fl);
    wake_up(&hid_wq);
}

/* Key repeat and the lock LEDs, for every keyboard. */
static void hid_thread(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t now = now_ms(), next = now + 200;
        uint8_t leds = kbd_leds();
        for (int i = 0; i < MAX_KBDS; i++) {
            struct kbd *k = kbds[i];
            if (!k || k->gone) continue;
            uint64_t fl = spin_lock_irqsave(&hid_lock);
            if (k->repeat && now >= k->repeat_at) {
                send_code(k->repeat, false);
                int rd, rp;
                kbd_get_repeat(&rd, &rp);
                k->repeat_at = now + (uint64_t)rp;
            }
            if (k->repeat && k->repeat_at < next) next = k->repeat_at;
            spin_unlock_irqrestore(&hid_lock, fl);
            if (leds != k->leds_sent) {
                uint8_t l = leds;
                k->leds_sent = leds;
                usb_control(k->d, USB_TYPE_CLASS | USB_RECIP_IFACE, HID_SET_REPORT, 0x0200, k->iface, &l, 1);
            }
        }
        uint64_t wait = next > now ? next - now : 1;
        prepare_to_wait(&hid_wq, TASK_UNINTERRUPTIBLE);
        schedule_timeout(ms_to_ticks(wait) ? ms_to_ticks(wait) : 1);
        finish_wait(&hid_wq);
    }
}

/* ---- report descriptors, for pointers ---- */

struct field {
    uint16_t bit, size;             /* in the report, after the id byte */
    int32_t min, max;
    bool present, relative, is_signed;
};

struct ptr {
    struct usb_dev *d;
    bool boot;
    uint8_t report_id;              /* 0: the device uses no ids */
    struct field x, y, wheel;
    struct field button[5];
    bool gone;
};

static struct ptr *ptrs[MAX_PTRS];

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

/*
 * Find X, Y, the wheel and the first buttons of the first report that has
 * X and Y.  Only what a pointer needs: no collections, pushes or long items
 * beyond being skipped.
 */
static bool parse_pointer(struct ptr *p, const uint8_t *desc, int len)
{
    uint32_t page = 0, rsize = 0, rcount = 0, rid = 0;
    int32_t lmin = 0, lmax = 0;
    uint32_t usages[16], nusage = 0, umin = 0, umax = 0;
    bool have_range = false;
    uint32_t bitpos[256];
    memset(bitpos, 0, sizeof bitpos);
    uint32_t xy_id = 0xFFFF;
    struct ptr tmp;
    memset(&tmp, 0, sizeof tmp);

    for (int i = 0; i < len;) {
        uint8_t pre = desc[i];
        if (pre == 0xFE) {                      /* long item */
            if (i + 1 >= len) break;
            i += 3 + desc[i + 1];
            continue;
        }
        int n = (pre & 3) == 3 ? 4 : pre & 3;
        if (i + 1 + n > len) break;
        const uint8_t *d = desc + i + 1;
        uint8_t type = (pre >> 2) & 3, tag = pre >> 4;
        uint32_t u = item_u(d, n);
        if (type == 1) {                        /* global */
            switch (tag) {
            case 0: page = u; break;
            case 1: lmin = item_s(d, n); break;
            case 2: lmax = n == 4 || lmin < 0 ? item_s(d, n) : (int32_t)u; break;
            case 7: rsize = u; break;
            case 8: rid = u & 0xFF; break;
            case 9: rcount = u; break;
            }
        } else if (type == 2) {                 /* local */
            uint32_t full = n == 4 ? u : (page << 16 | u);
            switch (tag) {
            case 0: if (nusage < 16) usages[nusage++] = full; break;
            case 1: umin = full; have_range = true; break;
            case 2: umax = full; have_range = true; break;
            }
        } else if (type == 0) {                 /* main */
            if (tag == 8) {                     /* input */
                bool constant = u & 1, rel = u & 4, array = !(u & 2);
                for (uint32_t k = 0; k < rcount && rsize; k++) {
                    uint32_t usage = 0;
                    if (nusage) usage = usages[k < nusage ? k : nusage - 1];
                    else if (have_range && umin + k <= umax) usage = umin + k;
                    uint32_t at = bitpos[rid];
                    bitpos[rid] += rsize;
                    if (constant || array || rsize > 32) continue;
                    if (xy_id != 0xFFFF && rid != xy_id) continue;
                    struct field *f = NULL;
                    if (usage == 0x10030) f = &tmp.x;
                    else if (usage == 0x10031) f = &tmp.y;
                    else if (usage == 0x10038) f = &tmp.wheel;
                    else if ((usage >> 16) == 9 && (usage & 0xFFFF) >= 1 && (usage & 0xFFFF) <= 5)
                        f = &tmp.button[(usage & 0xFFFF) - 1];
                    if (!f || f->present) continue;
                    f->present = true;
                    f->bit = (uint16_t)at;
                    f->size = (uint16_t)rsize;
                    f->min = lmin;
                    f->max = lmax;
                    f->relative = rel;
                    f->is_signed = lmin < 0;
                    if ((f == &tmp.x || f == &tmp.y) && xy_id == 0xFFFF) xy_id = rid;
                }
            }
            nusage = 0;
            have_range = false;
            umin = umax = 0;
        }
        i += 1 + n;
    }
    if (!tmp.x.present || !tmp.y.present) return false;
    tmp.report_id = (uint8_t)xy_id;
    /* buttons and wheel only count in the same report */
    memcpy(&p->x, &tmp.x, sizeof tmp.x);
    memcpy(&p->y, &tmp.y, sizeof tmp.y);
    memcpy(&p->wheel, &tmp.wheel, sizeof tmp.wheel);
    memcpy(p->button, tmp.button, sizeof tmp.button);
    p->report_id = tmp.report_id;
    return true;
}

static int32_t get_field(const struct field *f, const uint8_t *r, int len)
{
    if (!f->present) return 0;
    uint32_t v = 0;
    for (uint32_t b = 0; b < f->size; b++) {
        uint32_t bit = f->bit + b;
        if ((int)(bit / 8) >= len) break;
        if (r[bit / 8] & (1u << (bit % 8))) v |= 1u << b;
    }
    if (f->is_signed && f->size < 32 && (v & (1u << (f->size - 1)))) v |= ~0u << f->size;
    return (int32_t)v;
}

static void ptr_report(struct usb_dev *d, void *ctx, const uint8_t *data, int len)
{
    (void)d;
    struct ptr *p = ctx;
    if (p->boot) {
        if (len < 3) return;
        int dz = len >= 4 ? -(int8_t)data[3] : 0;
        mice_input((int8_t)data[1], -(int8_t)data[2], dz, data[0] & 7);
        return;
    }
    if (p->report_id) {
        if (len < 1 || data[0] != p->report_id) return;
        data++;
        len--;
    }
    uint8_t buttons = 0;
    if (get_field(&p->button[0], data, len)) buttons |= 1;
    if (get_field(&p->button[1], data, len)) buttons |= 2;
    if (get_field(&p->button[2], data, len)) buttons |= 4;
    int dz = p->wheel.present ? -get_field(&p->wheel, data, len) : 0;
    int32_t x = get_field(&p->x, data, len), y = get_field(&p->y, data, len);
    if (p->x.relative) {
        mice_input(x, -y, dz, buttons);
        return;
    }
    /* absolute: positions on the screen, sent as movements */
    struct fbcon_info fb;
    int w = 1024, h = 768;
    if (fbcon_get_info(&fb)) {
        w = (int)fb.width;
        h = (int)fb.height;
    }
    int64_t xr = p->x.max > p->x.min ? p->x.max - p->x.min : 1, yr = p->y.max > p->y.min ? p->y.max - p->y.min : 1;
    int sx = (int)((int64_t)(x - p->x.min) * (w - 1) / xr), sy = (int)((int64_t)(y - p->y.min) * (h - 1) / yr);
    mice_absolute(sx, sy, w, h, dz, buttons);
}

/* ---- binding ---- */

static const struct usb_endpoint_desc *find_in_ep(const struct usb_iface *intf, int attr)
{
    const uint8_t *p = intf->extra, *end = intf->extra + intf->extra_len;
    for (; p + 2 <= end && p[0] >= 2; p += p[0])
        if (p[1] == USB_DT_ENDPOINT && p[0] >= 7) {
            const struct usb_endpoint_desc *e = (const void *)p;
            if ((e->bEndpointAddress & USB_DIR_IN) && (e->bmAttributes & 3) == attr) return e;
        }
    return NULL;
}

static uint16_t report_desc_len(const struct usb_iface *intf)
{
    const uint8_t *p = intf->extra, *end = intf->extra + intf->extra_len;
    for (; p + 2 <= end && p[0] >= 2; p += p[0])
        if (p[1] == USB_DT_HID && p[0] >= 9 && p[6] == 0x22) return (uint16_t)(p[7] | p[8] << 8);
    return 0;
}

static void start_thread(void)
{
    if (thread_started) return;
    thread_started = true;
    kthread_run(hid_thread, NULL, "usbhid");
}

bool usb_hid_probe(struct usb_dev *d, const struct usb_iface *intf)
{
    if (usb_pad_probe(d, intf)) return true;                /* joysticks and pads (usb_pad.c) */
    const struct usb_interface_desc *id = intf->desc;
    if (id->bInterfaceClass != 3) return false;
    const struct usb_endpoint_desc *ep = find_in_ep(intf, 3);
    if (!ep) return false;
    uint8_t ifn = id->bInterfaceNumber;
    uint16_t mps = ep->wMaxPacketSize & 0x7FF;

    if (id->bInterfaceSubClass == 1 && id->bInterfaceProtocol == 1) {
        int slot = -1;
        for (int i = 0; i < MAX_KBDS; i++)
            if (!kbds[i]) { slot = i; break; }
        if (slot < 0) return false;
        struct kbd *k = kzalloc(sizeof *k);
        if (!k) return false;
        k->d = d;
        k->iface = ifn;
        k->leds_sent = 0xFF;
        usb_control(d, USB_TYPE_CLASS | USB_RECIP_IFACE, HID_SET_PROTOCOL, 0, ifn, NULL, 0);
        usb_control(d, USB_TYPE_CLASS | USB_RECIP_IFACE, HID_SET_IDLE, 0, ifn, NULL, 0);
        if (usb_open_endpoint(d, ep, NULL) || usb_interrupt_start(d, ep->bEndpointAddress, mps < 8 ? 8 : mps,
                                                                   kbd_report, k)) {
            kfree(k);
            return false;
        }
        kbds[slot] = k;
        start_thread();
        wake_up(&hid_wq);
        printk("usb %s: 키보드 준비됨 (%s)\n", usb_name(d), usb_product(d)[0] ? usb_product(d) : "USB");
        return true;
    }

    /* a pointer: by its report descriptor */
    int slot = -1;
    for (int i = 0; i < MAX_PTRS; i++)
        if (!ptrs[i]) { slot = i; break; }
    if (slot < 0) return false;
    struct ptr *p = kzalloc(sizeof *p);
    if (!p) return false;
    p->d = d;
    bool parsed = false;
    uint16_t rlen = report_desc_len(intf);
    if (rlen && rlen <= 4096) {
        uint8_t *rd = kmalloc(rlen);
        if (rd) {
            int n = usb_control(d, USB_DIR_IN | USB_RECIP_IFACE, USB_REQ_GET_DESCRIPTOR, 0x2200, ifn, rd, rlen);
            if (n > 0) parsed = parse_pointer(p, rd, n);
            kfree(rd);
        }
    }
    if (!parsed) {
        if (!(id->bInterfaceSubClass == 1 && id->bInterfaceProtocol == 2)) {
            kfree(p);
            return false;
        }
        p->boot = true;
        usb_control(d, USB_TYPE_CLASS | USB_RECIP_IFACE, HID_SET_PROTOCOL, 0, ifn, NULL, 0);
    } else if (id->bInterfaceSubClass == 1) {
        usb_control(d, USB_TYPE_CLASS | USB_RECIP_IFACE, HID_SET_PROTOCOL, 1, ifn, NULL, 0);
    }
    usb_control(d, USB_TYPE_CLASS | USB_RECIP_IFACE, HID_SET_IDLE, 0, ifn, NULL, 0);
    mice_register();
    if (usb_open_endpoint(d, ep, NULL) || usb_interrupt_start(d, ep->bEndpointAddress, mps ? mps : 8, ptr_report, p)) {
        kfree(p);
        return false;
    }
    ptrs[slot] = p;
    const char *kind = p->boot ? "마우스 (부트 프로토콜)" : p->x.relative ? (p->wheel.present ? "마우스 (휠 있음)" : "마우스")
                                                       : "절대 좌표 포인터 (태블릿)";
    printk("usb %s: %s 준비됨\n", usb_name(d), kind);
    return true;
}

void usb_hid_gone(struct usb_dev *d)
{
    usb_pad_gone(d);
    uint64_t fl = spin_lock_irqsave(&hid_lock);
    for (int i = 0; i < MAX_KBDS; i++)
        if (kbds[i] && kbds[i]->d == d) {
            struct kbd *k = kbds[i];
            /* release whatever was held, so no key sticks */
            for (int b = 0; b < 8; b++)
                if (k->prev[0] & (1u << b)) send_code(mod_to_set1[b], true);
            for (int j = 2; j < 8; j++) {
                uint16_t code = k->prev[j] > 3 ? key_code(k->prev[j]) : 0;
                if (code) send_code(code, true);
            }
            k->gone = true;
            kbds[i] = NULL;         /* k itself stays: the thread may hold it */
        }
    for (int i = 0; i < MAX_PTRS; i++)
        if (ptrs[i] && ptrs[i]->d == d) {
            ptrs[i]->gone = true;
            ptrs[i] = NULL;
        }
    spin_unlock_irqrestore(&hid_lock, fl);
}
