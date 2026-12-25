/*
 * input.c: /dev/input/event* and /dev/input/js*, Linux's evdev and
 * joydev, for the input devices drivers register (kernel/input.h).
 *
 * Each open file is a client with a queue of its own.  evdev queues
 * struct input_event as the driver reports them (only changes), with a
 * SYN_REPORT at the end of each report, stamped by the client's clock
 * (CLOCK_REALTIME unless EVIOCSCLOCKID says otherwise); a grab
 * (EVIOCGRAB) gives one client the events alone.  joydev numbers the
 * axes and buttons in order of their codes, scales axes to -32767..32767,
 * and starts every client with the state as JS_EVENT_INIT events, as
 * Linux does.  The ioctls are those SDL, Steam's runtime, Wine and evtest
 * ask: the version, id, name, phys, the capability bits, the key state,
 * axis ranges, the joystick's maps.  Force feedback is not supported (no
 * effects), and EV_FF writes are taken and dropped.
 *
 * Major 13 is shared with /dev/input/mice (ps2mouse.c): open picks the
 * file operations by the minor.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/deck.h>
#include <kernel/errno.h>
#include <kernel/input.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>
#include <uapi/linux/joystick.h>

#define MICE_MINOR 63
#define MAX_DEVS 32
#define QLEN 512                        /* events a client may have waiting */

static spinlock_t input_lock = SPINLOCK_INIT("input");
static struct wait_queue input_wq = WAIT_QUEUE_INIT(input_wq);
static struct input_dev *devs[MAX_DEVS];
static int njs;
static struct deck clients = DECK_INIT(clients);

struct input_client {
    struct deck_node node;
    struct input_dev *d;
    bool js;
    int clock;                          /* CLOCK_REALTIME 0, CLOCK_MONOTONIC 1 */
    unsigned head, tail;                /* the queue: evdev's or joydev's events */
    union {
        struct input_event ev[QLEN];
        struct js_event je[QLEN];
    } q;
};

static bool test_bit(const uint64_t *b, unsigned n) { return (b[n / 64] >> (n % 64)) & 1; }
static void set_bit(uint64_t *b, unsigned n) { b[n / 64] |= 1ull << (n % 64); }
static void clear_bit(uint64_t *b, unsigned n) { b[n / 64] &= ~(1ull << (n % 64)); }

struct input_dev *input_new(const char *name, uint16_t bus, uint16_t vendor, uint16_t product, uint16_t version)
{
    struct input_dev *d = kzalloc(sizeof *d);
    if (!d) return NULL;
    strlcpy(d->name, name, sizeof d->name);
    d->id = (struct input_id){ bus, vendor, product, version };
    d->js = -1;
    set_bit(d->evbit, EV_SYN);
    return d;
}

void input_set_key(struct input_dev *d, unsigned code)
{
    if (code >= KEY_CNT) return;
    set_bit(d->evbit, EV_KEY);
    set_bit(d->keybit, code);
}

void input_set_abs(struct input_dev *d, unsigned code, int min, int max, int fuzz, int flat)
{
    if (code >= ABS_CNT) return;
    set_bit(d->evbit, EV_ABS);
    set_bit(d->absbit, code);
    d->abs[code] = (struct input_absinfo){ min + (max - min) / 2, min, max, fuzz, flat, 0 };
    if (code >= ABS_HAT0X && code <= ABS_HAT0X + 7) d->abs[code].value = 0;
}

int input_register(struct input_dev *d)
{
    /* a joystick or pad: it has axes, or the buttons of one */
    bool joy = test_bit(d->evbit, EV_ABS);
    for (unsigned c = BTN_JOYSTICK; c < BTN_JOYSTICK + 0x20 && !joy; c++) joy = test_bit(d->keybit, c);
    if (joy) {
        for (unsigned c = 0; c < ABS_CNT; c++)
            if (test_bit(d->absbit, c)) d->axmap[d->naxes++] = (uint8_t)c;
        for (unsigned c = BTN_MISC; c < KEY_CNT; c++)
            if (test_bit(d->keybit, c)) d->btnmap[d->nbuttons++] = (uint16_t)c;
    }
    uint64_t fl = spin_lock_irqsave(&input_lock);
    int n = 0;
    while (n < MAX_DEVS && devs[n]) n++;
    if (n == MAX_DEVS) {
        spin_unlock_irqrestore(&input_lock, fl);
        return -ENOSPC;
    }
    d->num = n;
    if (joy) d->js = njs++;
    devs[n] = d;
    spin_unlock_irqrestore(&input_lock, fl);
    input_core_init();
    char path[32];
    snprintf(path, sizeof path, "input/event%d", n);
    devfs_add(path, S_IFCHR | 0660, MKDEV(INPUT_MAJOR, EVDEV_MINOR_BASE + n));
    devfs_set_owner(path, 0660, GID_INPUT);
    if (d->js >= 0 && d->js < 32) {
        snprintf(path, sizeof path, "input/js%d", d->js);
        devfs_add(path, S_IFCHR | 0660, MKDEV(INPUT_MAJOR, JOYDEV_MINOR_BASE + d->js));
        devfs_set_owner(path, 0660, GID_INPUT);
    }
    return 0;
}

/* ---- the queues ---- */

static bool full(const struct input_client *c) { return c->head - c->tail >= QLEN; }

static void push_ev(struct input_client *c, unsigned type, unsigned code, int value)
{
    if (full(c)) return;
    struct input_event *e = &c->q.ev[c->head++ % QLEN];
    struct timespec_k ts;
    if (c->clock == 1) {
        uint64_t ns = clock_monotonic_ns();
        ts.sec = (int64_t)(ns / 1000000000u);
        ts.nsec = (int64_t)(ns % 1000000000u);
    } else clock_realtime(&ts);
    e->tv_sec = (long)ts.sec;
    e->tv_usec = (long)(ts.nsec / 1000);
    e->type = (unsigned short)type;
    e->code = (unsigned short)code;
    e->value = value;
}

static short js_value(const struct input_dev *d, unsigned code, int v)
{
    const struct input_absinfo *a = &d->abs[code];
    int64_t range = (int64_t)a->maximum - a->minimum;
    if (range <= 0) return 0;
    int64_t s = ((int64_t)v - a->minimum) * 65534 / range - 32767;
    return (short)(s > 32767 ? 32767 : s < -32767 ? -32767 : s);
}

static void push_js(struct input_client *c, unsigned type, unsigned number, short value)
{
    if (full(c)) return;
    struct js_event *e = &c->q.je[c->head++ % QLEN];
    e->time = (unsigned)(clock_monotonic_ns() / 1000000u);
    e->value = value;
    e->type = (unsigned char)type;
    e->number = (unsigned char)number;
}

static void to_js(struct input_client *c, unsigned type, unsigned code, int value, unsigned init)
{
    struct input_dev *d = c->d;
    if (type == EV_KEY && code >= BTN_MISC) {
        for (int i = 0; i < d->nbuttons; i++)
            if (d->btnmap[i] == code) push_js(c, JS_EVENT_BUTTON | init, (unsigned)i, (short)(value != 0));
    } else if (type == EV_ABS) {
        for (int i = 0; i < d->naxes; i++)
            if (d->axmap[i] == code) push_js(c, JS_EVENT_AXIS | init, (unsigned)i, js_value(d, code, value));
    }
}

/* to every client of d (lock held) */
static void deliver(struct input_dev *d, unsigned type, unsigned code, int value)
{
    struct deck_node *n, *tmp;
    deck_for_each(n, tmp, &clients) {
        struct input_client *c = deck_entry(n, struct input_client, node);
        if (c->d != d) continue;
        if (c->js) {
            if (type != EV_SYN) to_js(c, type, code, value, 0);
        } else if (!d->grab || d->grab == c) push_ev(c, type, code, value);
    }
}

void input_report(struct input_dev *d, unsigned type, unsigned code, int value)
{
    uint64_t fl = spin_lock_irqsave(&input_lock);
    bool pass = false;
    if (type == EV_KEY && code < KEY_CNT && test_bit(d->keybit, code)) {
        bool down = value != 0;
        if (down != test_bit(d->key, code)) {
            if (down) set_bit(d->key, code);
            else clear_bit(d->key, code);
            pass = true;
            value = down;
        }
    } else if (type == EV_ABS && code < ABS_CNT && test_bit(d->absbit, code)) {
        struct input_absinfo *a = &d->abs[code];
        if (value < a->minimum) value = a->minimum;
        if (value > a->maximum) value = a->maximum;
        if (value != a->value) {
            a->value = value;
            pass = true;
        }
    }
    if (pass) {
        deliver(d, type, code, value);
        d->changed = true;
    }
    spin_unlock_irqrestore(&input_lock, fl);
}

void input_sync(struct input_dev *d)
{
    uint64_t fl = spin_lock_irqsave(&input_lock);
    bool any = d->changed;
    if (any) deliver(d, EV_SYN, SYN_REPORT, 0);
    d->changed = false;
    spin_unlock_irqrestore(&input_lock, fl);
    if (any) wake_up(&input_wq);
}

void input_gone(struct input_dev *d)
{
    uint64_t fl = spin_lock_irqsave(&input_lock);
    d->gone = true;
    spin_unlock_irqrestore(&input_lock, fl);
    wake_up(&input_wq);
}

/* ---- the files ---- */

static int ev_release(struct inode *ino, struct file *f)
{
    struct input_client *c = f->priv;
    uint64_t fl = spin_lock_irqsave(&input_lock);
    deck_remove(&clients, &c->node);
    if (c->d->grab == c) c->d->grab = NULL;
    spin_unlock_irqrestore(&input_lock, fl);
    kfree(c);
    return 0;
}

static bool ready(struct input_client *c) { return c->head != c->tail || c->d->gone; }

static int64_t ev_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct input_client *c = f->priv;
    size_t size = c->js ? sizeof(struct js_event) : sizeof(struct input_event);
    if (len < size) return -EINVAL;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&input_lock);
        if (c->d->gone && c->head == c->tail) {
            spin_unlock_irqrestore(&input_lock, fl);
            return -ENODEV;
        }
        if (c->head != c->tail) {
            uint8_t tmp[64 * sizeof(struct input_event)];
            size_t n = 0;
            while (c->head != c->tail && n + size <= len && n + size <= sizeof tmp) {
                const void *e = c->js ? (const void *)&c->q.je[c->tail % QLEN] : (const void *)&c->q.ev[c->tail % QLEN];
                memcpy(tmp + n, e, size);
                n += size;
                c->tail++;
            }
            spin_unlock_irqrestore(&input_lock, fl);
            if (user ? copy_to_user(buf, tmp, n) != 0 : (memcpy(buf, tmp, n), 0)) return -EFAULT;
            return (int64_t)n;
        }
        spin_unlock_irqrestore(&input_lock, fl);
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        int r = wait_event_interruptible(&input_wq, ready(c));
        if (r) return r;
    }
}

static int64_t ev_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct input_client *c = f->priv;
    if (c->d->gone) return -ENODEV;
    return (int64_t)len;                /* EV_FF and the like: taken, not acted on */
}

static uint32_t ev_poll(struct file *f, struct poll_table *pt)
{
    struct input_client *c = f->priv;
    poll_wait(pt, &input_wq);
    uint64_t fl = spin_lock_irqsave(&input_lock);
    bool r = c->head != c->tail;
    bool gone = c->d->gone;
    spin_unlock_irqrestore(&input_lock, fl);
    return (r ? POLLIN | POLLRDNORM : 0) | (gone ? POLLHUP | POLLERR : POLLOUT);
}

/* copy n bytes of src (of size have) out to a user buffer of len; the bytes copied */
static int64_t put(uint64_t arg, const void *src, size_t have, size_t len)
{
    size_t n = have < len ? have : len;
    if (copy_to_user((void *)arg, src, n)) return -EFAULT;
    return (int64_t)n;
}

static int64_t ev_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    struct input_client *c = f->priv;
    struct input_dev *d = c->d;
    unsigned nr = cmd & 0xff, type = (cmd >> 8) & 0xff, size = (cmd >> 16) & 0x3fff, dir = cmd >> 30;
    if (d->gone) return -ENODEV;
    if (type == 'j' && c->js) {
        uint8_t b;
        switch (nr) {
        case 0x01: {
            uint32_t v = JS_VERSION;
            return put(arg, &v, 4, 4) < 0 ? -EFAULT : 0;
        }
        case 0x11: b = (uint8_t)d->naxes; return put(arg, &b, 1, 1) < 0 ? -EFAULT : 0;
        case 0x12: b = (uint8_t)d->nbuttons; return put(arg, &b, 1, 1) < 0 ? -EFAULT : 0;
        case 0x13: return put(arg, d->name, strlen(d->name) + 1, size);
        case 0x32: return put(arg, d->axmap, sizeof d->axmap, size) < 0 ? -EFAULT : 0;
        case 0x34: return put(arg, d->btnmap, sizeof d->btnmap, size) < 0 ? -EFAULT : 0;
        case 0x21: case 0x31: case 0x33: return 0;     /* corrections and maps: kept as they are */
        case 0x22: {
            static const uint8_t none[36 * ABS_CNT];
            return put(arg, none, sizeof none, size) < 0 ? -EFAULT : 0;
        }
        }
        return -EINVAL;
    }
    if (type != 'E' || c->js) return -ENOTTY;
    static const uint8_t zeros[KEY_CNT / 8];
    if (dir == 2 && nr >= 0x20 && nr < 0x20 + EV_CNT) {
        unsigned ev = nr - 0x20;
        if (ev == 0) return put(arg, d->evbit, sizeof d->evbit, size);
        if (ev == EV_KEY) return put(arg, d->keybit, sizeof d->keybit, size);
        if (ev == EV_ABS) return put(arg, d->absbit, sizeof d->absbit, size);
        return put(arg, zeros, ev == EV_REL ? 2 : ev == EV_FF ? 16 : 8, size);
    }
    if (dir == 2 && nr >= 0x40 && nr < 0x40 + ABS_CNT) {
        uint64_t fl = spin_lock_irqsave(&input_lock);
        struct input_absinfo a = d->abs[nr - 0x40];
        spin_unlock_irqrestore(&input_lock, fl);
        return put(arg, &a, sizeof a, size) < 0 ? -EFAULT : 0;
    }
    if (dir == 1 && nr >= 0xc0 && nr < 0xc0 + ABS_CNT) {
        struct input_absinfo a;
        if (copy_from_user(&a, (const void *)arg, sizeof a)) return -EFAULT;
        uint64_t fl = spin_lock_irqsave(&input_lock);
        d->abs[nr - 0xc0].fuzz = a.fuzz;
        d->abs[nr - 0xc0].flat = a.flat;
        d->abs[nr - 0xc0].resolution = a.resolution;
        spin_unlock_irqrestore(&input_lock, fl);
        return 0;
    }
    switch (nr) {
    case 0x01: {
        int v = EV_VERSION;
        return put(arg, &v, sizeof v, sizeof v) < 0 ? -EFAULT : 0;
    }
    case 0x02: return put(arg, &d->id, sizeof d->id, sizeof d->id) < 0 ? -EFAULT : 0;
    case 0x03: return put(arg, zeros, 8, 8) < 0 ? -EFAULT : 0;
    case 0x06: return put(arg, d->name, strlen(d->name) + 1, size);
    case 0x07: return put(arg, d->phys, strlen(d->phys) + 1, size);
    case 0x08: return -ENOENT;
    case 0x09: return put(arg, zeros, 4, size);
    case 0x18: {
        uint64_t k[KEY_CNT / 64];
        uint64_t fl = spin_lock_irqsave(&input_lock);
        memcpy(k, d->key, sizeof k);
        spin_unlock_irqrestore(&input_lock, fl);
        return put(arg, k, sizeof k, size);
    }
    case 0x19: case 0x1a: case 0x1b: return put(arg, zeros, 8, size);
    case 0x84: {
        int v = 0;
        return put(arg, &v, sizeof v, sizeof v) < 0 ? -EFAULT : 0;
    }
    case 0x81: return -EINVAL;
    case 0x80: return -ENOSPC;          /* EVIOCSFF: no effects */
    case 0x90: {
        uint64_t fl = spin_lock_irqsave(&input_lock);
        int r = 0;
        if (arg) {
            if (d->grab && d->grab != c) r = -EBUSY;
            else d->grab = c;
        } else if (d->grab == c) d->grab = NULL;
        else r = -EINVAL;
        spin_unlock_irqrestore(&input_lock, fl);
        return r;
    }
    case 0xa0: {
        int id;
        if (copy_from_user(&id, (const void *)arg, sizeof id)) return -EFAULT;
        if (id != 0 && id != 1 && id != 7) return -EINVAL;
        c->clock = id == 1 ? 1 : 0;
        return 0;
    }
    }
    return -EINVAL;
}

static const struct file_ops ev_fops = {
    .release = ev_release,
    .read = ev_read,
    .write = ev_write,
    .poll = ev_poll,
    .ioctl = ev_ioctl,
};

/* by the minor: the mice, an event device or a joystick */
static int input_open(struct inode *ino, struct file *f)
{
    unsigned minor = MINOR(ino->rdev);
    if (minor == MICE_MINOR) {
        f->fops = &mice_fops;
        return mice_fops.open ? mice_fops.open(ino, f) : 0;
    }
    bool js = minor < 32;
    unsigned n = js ? minor - JOYDEV_MINOR_BASE : minor - EVDEV_MINOR_BASE;
    if (!js && (minor < EVDEV_MINOR_BASE || n >= MAX_DEVS)) return -ENODEV;
    struct input_client *c = kzalloc(sizeof *c);
    if (!c) return -ENOMEM;
    deck_node_init(&c->node);
    c->js = js;
    uint64_t fl = spin_lock_irqsave(&input_lock);
    struct input_dev *d = NULL;
    for (int i = 0; i < MAX_DEVS && !d; i++)
        if (devs[i] && (js ? devs[i]->js == (int)n : i == (int)n)) d = devs[i];
    if (!d || d->gone) {
        spin_unlock_irqrestore(&input_lock, fl);
        kfree(c);
        return -ENODEV;
    }
    c->d = d;
    if (js) {                           /* the state first, as JS_EVENT_INIT */
        for (int i = 0; i < d->nbuttons; i++) to_js(c, EV_KEY, d->btnmap[i], test_bit(d->key, d->btnmap[i]), JS_EVENT_INIT);
        for (int i = 0; i < d->naxes; i++) to_js(c, EV_ABS, d->axmap[i], d->abs[d->axmap[i]].value, JS_EVENT_INIT);
    }
    deck_push_back(&clients, &c->node);
    spin_unlock_irqrestore(&input_lock, fl);
    f->fops = &ev_fops;
    f->priv = c;
    return 0;
}

static const struct file_ops input_fops = { .open = input_open };

void input_core_init(void)
{
    static bool done;
    uint64_t fl = spin_lock_irqsave(&input_lock);
    bool first = !done;
    done = true;
    spin_unlock_irqrestore(&input_lock, fl);
    if (!first) return;
    chrdev_register(INPUT_MAJOR, "input", &input_fops);
    vfs_mkdir_at(vfs_root(), "/dev/input", 0755);
}
