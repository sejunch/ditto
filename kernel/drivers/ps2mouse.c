/*
 * ps2mouse.c: the PS/2 mouse, as Linux's /dev/input/mice.
 *
 * The mouse sits on the i8042's second port and interrupts on IRQ 12.  It
 * sends a packet per movement: three bytes (buttons and the signs, then
 * x and y movement), four when it has a wheel, which it admits to after
 * the "IntelliMouse knock" (sample rates 200, 100, 80, then ask its id).
 *
 * /dev/input/mice speaks the same protocol back, the way Linux's mousedev
 * does: every reader gets its own copy of the movement, summed until it
 * reads, in 3-byte packets; a reader that writes the knock itself gets
 * 4-byte packets with the wheel.  So X servers, gpm and our own display
 * server all read it the same way.  A reader that asks for 2:1 scaling
 * (0xE7, as a PS/2 mouse does it in hardware) gets faster movements
 * doubled.  An absolute pointer (a USB tablet, a touch screen) gives
 * positions; each reader gets them as movements from where its pointer
 * was, after one push to the top left corner the first time, so the
 * reader's pointer lands where the tablet points.  Those are never scaled.
 *
 * Boot option: mouse=off leaves the port alone.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/deck.h>
#include <kernel/errno.h>
#include <kernel/fbcon.h>
#include <kernel/irq.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <arch/io.h>
#include <lib/string.h>

#define I8042_DATA   0x60
#define I8042_STATUS 0x64
#define ST_OUT_FULL  0x01
#define ST_IN_FULL   0x02
#define ST_AUX       0x20

#define INPUT_MAJOR 13
#define MICE_MINOR  63

static bool wait_write(void)
{
    for (int i = 0; i < 100000; i++)
        if (!(inb(I8042_STATUS) & ST_IN_FULL)) return true;
    return false;
}

static int read_aux(void)
{
    for (int i = 0; i < 200000; i++) {
        uint8_t st = inb(I8042_STATUS);
        if ((st & (ST_OUT_FULL | ST_AUX)) == (ST_OUT_FULL | ST_AUX)) return inb(I8042_DATA);
    }
    return -1;
}

static void ctl(uint8_t c)
{
    wait_write();
    outb(I8042_STATUS, c);
}

/* A byte to the mouse; true when it answered ACK. */
static bool to_mouse(uint8_t b)
{
    ctl(0xD4);
    wait_write();
    outb(I8042_DATA, b);
    return read_aux() == 0xFA;
}

/* ---- readers ---- */

struct mice_client {
    struct deck_node node;
    int dx, dy, dz;
    uint8_t buttons, sent_buttons;
    bool imps;                  /* 4-byte packets with the wheel */
    bool scale21;               /* 2:1 scaling (0xE7): pointer acceleration */
    int home_dx, home_dy;       /* the push to the corner, sent before dx/dy */
    bool abs_known;             /* abs_x/abs_y: where the tablet put the pointer */
    int abs_x, abs_y;
    uint8_t reply[16];          /* answers to commands written to us */
    int nreply;
    uint8_t knock[6];           /* the last bytes written, for the knock */
};

static struct deck clients = DECK_INIT(clients);
static spinlock_t mice_lock = SPINLOCK_INIT("mice");
static struct wait_queue mice_wq = WAIT_QUEUE_INIT(mice_wq);
static bool has_wheel;
static uint64_t packets;        /* packets from the mouse, for the log */

static bool client_ready(struct mice_client *c)
{
    return c->nreply || c->home_dx || c->home_dy || c->dx || c->dy || c->dz || c->buttons != c->sent_buttons;
}

/* ---- packets from the mouse (interrupt context) ---- */

static uint8_t pkt[4];
static int pkt_len;

/* PS/2 2:1 scaling: 0 1 1 3 6 9, then twice the movement */
static int scale21(int v)
{
    static const int small[6] = { 0, 1, 1, 3, 6, 9 };
    int a = v < 0 ? -v : v;
    a = a < 6 ? small[a] : 2 * a;
    return v < 0 ? -a : a;
}

void mice_input(int dx, int dy, int dz, uint8_t buttons)
{
    uint64_t fl = spin_lock_irqsave(&mice_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &clients) {
        struct mice_client *c = deck_entry(pos, struct mice_client, node);
        c->dx += c->scale21 ? scale21(dx) : dx;
        c->dy += c->scale21 ? scale21(dy) : dy;
        c->dz += dz;
        c->buttons = buttons;
    }
    spin_unlock_irqrestore(&mice_lock, fl);
    wake_up(&mice_wq);
}

/* A position from an absolute pointer, on a screen of w x h. */
void mice_absolute(int x, int y, int w, int h, int dz, uint8_t buttons)
{
    uint64_t fl = spin_lock_irqsave(&mice_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &clients) {
        struct mice_client *c = deck_entry(pos, struct mice_client, node);
        if (!c->abs_known) {
            /* from wherever its pointer is, to the corner: then both agree */
            c->home_dx = -2 * w;
            c->home_dy = 2 * h;
            c->abs_x = c->abs_y = 0;
            c->abs_known = true;
        }
        c->dx += x - c->abs_x;
        c->dy -= y - c->abs_y;
        c->abs_x = x;
        c->abs_y = y;
        c->dz += dz;
        c->buttons = buttons;
    }
    spin_unlock_irqrestore(&mice_lock, fl);
    wake_up(&mice_wq);
}

static void packet_done(void)
{
    uint8_t b0 = pkt[0];
    if (b0 & 0xC0) return;                      /* overflow: no usable numbers */
    int dx = pkt[1] - ((b0 << 4) & 0x100);
    int dy = pkt[2] - ((b0 << 3) & 0x100);
    int dz = has_wheel ? (int8_t)(pkt[3] << 4) >> 4 : 0;
    packets++;
    mice_input(dx, dy, dz, b0 & 7);
}

static void mouse_byte(uint8_t b)
{
    if (pkt_len == 0 && !(b & 0x08)) return;    /* out of step: wait for a first byte */
    pkt[pkt_len++] = b;
    if (pkt_len == (has_wheel ? 4 : 3)) {
        pkt_len = 0;
        packet_done();
    }
}

static void mouse_irq(void *ctx)
{
    (void)ctx;
    while ((inb(I8042_STATUS) & (ST_OUT_FULL | ST_AUX)) == (ST_OUT_FULL | ST_AUX))
        mouse_byte(inb(I8042_DATA));
}

/* ---- /dev/input/mice ---- */

static int mice_open(struct inode *ino, struct file *f)
{
    struct mice_client *c = kzalloc(sizeof *c);
    if (!c) return -ENOMEM;
    deck_node_init(&c->node);
    f->priv = c;
    uint64_t fl = spin_lock_irqsave(&mice_lock);
    deck_push_back(&clients, &c->node);
    spin_unlock_irqrestore(&mice_lock, fl);
    return 0;
}

static int mice_release(struct inode *ino, struct file *f)
{
    struct mice_client *c = f->priv;
    uint64_t fl = spin_lock_irqsave(&mice_lock);
    deck_remove(&clients, &c->node);
    spin_unlock_irqrestore(&mice_lock, fl);
    kfree(c);
    return 0;
}

static int clamp127(int v) { return v > 127 ? 127 : v < -127 ? -127 : v; }

/* One packet (or pending answers) into out; mice_lock held. */
static int take(struct mice_client *c, uint8_t *out)
{
    if (c->nreply) {
        int n = c->nreply;
        memcpy(out, c->reply, (size_t)n);
        c->nreply = 0;
        return n;
    }
    int dx, dy, dz;
    if (c->home_dx || c->home_dy) {             /* the push to the corner comes first, alone */
        dx = clamp127(c->home_dx);
        dy = clamp127(c->home_dy);
        dz = 0;
        c->home_dx -= dx;
        c->home_dy -= dy;
    } else {
        dx = clamp127(c->dx);
        dy = clamp127(c->dy);
        dz = c->dz > 7 ? 7 : c->dz < -8 ? -8 : c->dz;
        c->dx -= dx;
        c->dy -= dy;
        c->dz -= dz;
    }
    out[0] = (uint8_t)(0x08 | (c->buttons & 7) | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0));
    out[1] = (uint8_t)dx;
    out[2] = (uint8_t)dy;
    c->sent_buttons = c->buttons;
    if (!c->imps) return 3;
    out[3] = (uint8_t)(dz & 0x0F);
    return 4;
}

static int64_t mice_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct mice_client *c = f->priv;
    uint8_t tmp[16];
    if (len == 0) return 0;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&mice_lock);
        if (client_ready(c)) {
            int n = take(c, tmp);
            spin_unlock_irqrestore(&mice_lock, fl);
            if ((uint64_t)n > len) n = (int)len;      /* as Linux: the rest is lost */
            if (user ? copy_to_user(buf, tmp, (size_t)n) != 0 : (memcpy(buf, tmp, (size_t)n), 0))
                return -EFAULT;
            return n;
        }
        spin_unlock_irqrestore(&mice_lock, fl);
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        int r = wait_event_interruptible(&mice_wq, client_ready(c));
        if (r) return r;
    }
}

static void reply(struct mice_client *c, const uint8_t *b, int n)
{
    for (int i = 0; i < n && c->nreply < (int)sizeof c->reply; i++) c->reply[c->nreply++] = b[i];
}

static int64_t mice_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct mice_client *c = f->priv;
    static const uint8_t knock[6] = { 0xF3, 200, 0xF3, 100, 0xF3, 80 };
    for (uint64_t i = 0; i < len; i++) {
        uint8_t b;
        if (user ? copy_from_user(&b, (const uint8_t *)buf + i, 1) != 0 : (b = ((const uint8_t *)buf)[i], 0))
            return i ? (int64_t)i : -EFAULT;
        uint64_t fl = spin_lock_irqsave(&mice_lock);
        memmove(c->knock, c->knock + 1, 5);
        c->knock[5] = b;
        if (!memcmp(c->knock, knock, 6)) c->imps = true;
        static const uint8_t ack = 0xFA;
        switch (b) {
        case 0xFF: {                            /* reset */
            static const uint8_t r[3] = { 0xFA, 0xAA, 0x00 };
            c->imps = false;
            c->scale21 = false;
            c->dx = c->dy = c->dz = 0;          /* a reset mouse has moved nowhere */
            c->home_dx = c->home_dy = 0;
            c->abs_known = false;               /* the next tablet position homes again */
            reply(c, r, 3);
            break;
        }
        case 0xF2: {                            /* get id */
            uint8_t r[2] = { 0xFA, c->imps ? 3 : 0 };
            reply(c, r, 2);
            break;
        }
        case 0xE9: {                            /* status: stream mode, 100/s */
            static const uint8_t r[4] = { 0xFA, 0x00, 0x02, 0x64 };
            reply(c, r, 4);
            break;
        }
        case 0xE7:                              /* scaling 2:1 */
        case 0xE6:                              /* scaling 1:1 */
        case 0xF6:                              /* defaults */
            c->scale21 = b == 0xE7;
            reply(c, &ack, 1);
            break;
        default:
            reply(c, &ack, 1);
        }
        spin_unlock_irqrestore(&mice_lock, fl);
    }
    wake_up(&mice_wq);
    return (int64_t)len;
}

static uint32_t mice_poll(struct file *f, struct poll_table *pt)
{
    struct mice_client *c = f->priv;
    poll_wait(pt, &mice_wq);
    uint64_t fl = spin_lock_irqsave(&mice_lock);
    bool r = client_ready(c);
    spin_unlock_irqrestore(&mice_lock, fl);
    return POLLOUT | (r ? POLLIN | POLLRDNORM : 0);
}

static const struct file_ops mice_fops = {
    .open = mice_open,
    .release = mice_release,
    .read = mice_read,
    .write = mice_write,
    .poll = mice_poll,
};

/* /dev/input/mice, once, for whichever mouse comes first. */
void mice_register(void)
{
    static bool done;
    if (done) return;
    done = true;
    chrdev_register(INPUT_MAJOR, "input", &mice_fops);
    vfs_mkdir_at(vfs_root(), "/dev/input", 0755);
    devfs_add("input/mice", S_IFCHR | 0660, MKDEV(INPUT_MAJOR, MICE_MINOR));
    devfs_set_owner("input/mice", 0660, GID_INPUT);
}

void ps2mouse_init(void)
{
    const char *opt = boot_cmdline_get("mouse");
    if (opt && !strncmp(opt, "off", 3)) return;
    if (inb(I8042_STATUS) == 0xFF) return;      /* no controller */

    /* Called by the keyboard driver before either interrupt is on, so the
     * controller's answers here are ours to read. */
    ctl(0xA8);                                  /* enable the second port */
    ctl(0x20);
    int cfg = -1;
    for (int i = 0; i < 100000; i++)
        if (inb(I8042_STATUS) & ST_OUT_FULL) { cfg = inb(I8042_DATA); break; }
    if (cfg < 0) return;
    cfg |= 0x02;                                /* IRQ 12 */
    cfg &= ~0x20;                               /* port 2 clock on */
    ctl(0x60);
    wait_write();
    outb(I8042_DATA, (uint8_t)cfg);

    if (!to_mouse(0xF6)) {                      /* defaults */
        printk("ps2mouse: 마우스 없음\n");
        return;
    }
    /* The IntelliMouse knock: a wheel mouse then reports id 3. */
    to_mouse(0xF3); to_mouse(200);
    to_mouse(0xF3); to_mouse(100);
    to_mouse(0xF3); to_mouse(80);
    if (to_mouse(0xF2)) has_wheel = read_aux() == 3;

    mice_register();
    to_mouse(0xF4);                             /* start reporting */
    if (irq_request_isa(12, mouse_irq, NULL, "mouse") < 0) {
        printk("ps2mouse: 인터럽트를 받지 못함\n");
        return;
    }
    printk("ps2mouse: 마우스 준비됨%s\n", has_wheel ? " (휠 있음)" : "");
}
