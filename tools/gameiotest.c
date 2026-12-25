/*
 * gameiotest: game controllers on Ditto, played from outside.
 *
 *   gameiotest KERNEL TEST_INITRD [IMAGE]   (QEMU and QEMU_FLAGS from the environment)
 *
 * QEMU gets an xHCI controller with two USB devices that are this
 * program: usb-redir passes everything a device would see (its control
 * requests, the polling of its interrupt endpoint) over a socket, and the
 * usbredir protocol's device side is answered here.  One device is a HID
 * game pad (12 buttons, X, Y, Z and Rz, a hat switch), the other an Xbox
 * 360 pad (its vendor-specific interface and 20-byte reports).
 *
 * Ditto boots the test image and runs /test/gamepad (user/tests/gamepad.c),
 * which checks /dev/input/event* and /dev/input/js*, and then the Windows
 * programs padcheck.exe and padcheck32.exe (user/w64/test/padcheck.c),
 * which check XInput and DirectInput.  Each says "pad: 단계 N" when it is
 * ready for the pads' state N, and this program sets it.
 *
 * With IMAGE (the full image) it boots again, with the window system,
 * and runs kbcheck.exe and kbcheck32.exe (user/w64/test/kbcheck.c) in a
 * window: DirectInput's keyboard and exclusive mouse, raw input and the
 * pointer kept, hidden and moved.  When they say "kb: 단계 N" this program
 * presses keys and moves the mouse through QEMU's monitor.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int passed, failed;

static void check(const char *name, bool ok, const char *detail)
{
    if (ok) {
        passed++;
        printf("  ok   %s\n", name);
    } else {
        failed++;
        printf("  FAIL %s%s%s\n", name, detail && *detail ? ": " : "", detail && *detail ? detail : "");
    }
}

/* ---- the devices ---- */

static const uint8_t hid_device[18] = { 18, 1, 0x00, 0x02, 0, 0, 0, 64, 0x09, 0x12, 0x70, 0xd1, 0x00, 0x01, 1, 2, 0, 1 };
static const uint8_t hid_report_desc[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,                     /* Generic Desktop, Game Pad, Application */
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0c, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0c, 0x81, 0x02,   /* 12 buttons */
    0x75, 0x04, 0x95, 0x01, 0x81, 0x03,                     /* 4 bits of padding */
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x04,
    0x81, 0x02,                                             /* X, Y, Z, Rz: -127..127 */
    0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x65, 0x14, 0x75, 0x04, 0x95, 0x01, 0x81,
    0x42,                                                   /* the hat: 0..7, null outside */
    0x65, 0x00, 0x75, 0x04, 0x95, 0x01, 0x81, 0x03, 0xc0,
};
static const uint8_t hid_config[34] = {
    9, 2, 34, 0, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 1, 3, 0, 0, 0,
    9, 0x21, 0x11, 0x01, 0, 1, 0x22, sizeof hid_report_desc, 0,
    7, 5, 0x81, 3, 8, 0, 4,
};

static const uint8_t xbox_device[18] = { 18, 1, 0x00, 0x02, 0xff, 0xff, 0xff, 8, 0x5e, 0x04, 0x8e, 0x02, 0x14, 0x01, 1, 2, 3, 1 };
static const uint8_t xbox_config[32] = {
    9, 2, 32, 0, 1, 1, 0, 0xa0, 250,
    9, 4, 0, 0, 2, 0xff, 0x5d, 0x01, 0,
    7, 5, 0x81, 3, 32, 0, 4,
    7, 5, 0x02, 3, 32, 0, 8,
};

struct pad {
    const char *what, *product;
    const uint8_t *device, *config, *report_desc;
    int config_len, report_desc_len;
    uint8_t in_ep, out_ep, cls, subcls, proto;
    char sock[256];
    int lfd, fd;
    pthread_t th;
    pthread_mutex_t lock;
    uint8_t report[32];
    int report_len, dirty, receiving, stop;
    uint32_t next_id;
};

static struct pad pads[2] = {
    { "HID", "Ditto Test Pad", hid_device, hid_config, hid_report_desc, sizeof hid_config, sizeof hid_report_desc,
      0x81, 0, 3, 0, 0, "", -1, -1, 0, PTHREAD_MUTEX_INITIALIZER, { 0 }, 0, 0, 0, 0, 0 },
    { "Xbox 360", "Ditto Xbox Pad", xbox_device, xbox_config, NULL, sizeof xbox_config, 0, 0x81, 0x02, 0xff, 0x5d,
      0x01, "", -1, -1, 0, PTHREAD_MUTEX_INITIALIZER, { 0 }, 0, 0, 0, 0, 0 },
};

/* ---- usbredir: 12-byte headers (type, length, id), then the message ---- */

enum {
    UR_HELLO = 0, UR_CONNECT = 1, UR_RESET = 3, UR_IFACE_INFO = 4, UR_EP_INFO = 5, UR_SET_CONFIG = 6, UR_GET_CONFIG = 7,
    UR_CONFIG_STATUS = 8, UR_SET_ALT = 9, UR_GET_ALT = 10, UR_ALT_STATUS = 11, UR_START_INTR = 15, UR_STOP_INTR = 16,
    UR_INTR_STATUS = 17, UR_CANCEL = 21, UR_CONTROL = 100, UR_BULK = 101, UR_INTERRUPT = 103,
};

static int ids64[2];                                         /* after the hellos: 64-bit ids (both have the cap) */
#define HDR(p) (ids64[(p) - pads] ? 16 : 12)

static bool send_msg(struct pad *p, uint32_t type, uint64_t id, const void *hdr, uint32_t hlen, const void *data,
                     uint32_t dlen)
{
    uint8_t b[4096];
    uint32_t len = hlen + dlen;
    size_t hs = (size_t)HDR(p);
    if (hs + len > sizeof b) return false;
    memcpy(b, &type, 4);
    memcpy(b + 4, &len, 4);
    memcpy(b + 8, &id, hs - 8);
    if (hlen) memcpy(b + hs, hdr, hlen);
    if (dlen) memcpy(b + hs + hlen, data, dlen);
    size_t n = hs + len;
    for (size_t off = 0; off < n;) {
        ssize_t w = write(p->fd, b + off, n - off);
        if (w <= 0) return false;
        off += (size_t)w;
    }
    return true;
}

static bool read_full(int fd, void *buf, size_t n)
{
    for (size_t off = 0; off < n;) {
        ssize_t r = read(fd, (char *)buf + off, n - off);
        if (r <= 0) return false;
        off += (size_t)r;
    }
    return true;
}

/* a string descriptor: 0 the languages, 2 the product, else the maker */
static int string_desc(const struct pad *p, int i, uint8_t *out)
{
    if (i == 0) {
        static const uint8_t lang[4] = { 4, 3, 0x09, 0x04 };
        memcpy(out, lang, 4);
        return 4;
    }
    const char *s = i == 2 ? p->product : i == 3 ? "0001" : "Ditto";
    int n = (int)strlen(s);
    out[0] = (uint8_t)(2 + 2 * n);
    out[1] = 3;
    for (int k = 0; k < n; k++) out[2 + 2 * k] = (uint8_t)s[k], out[3 + 2 * k] = 0;
    return 2 + 2 * n;
}

static void control(struct pad *p, uint64_t id, const uint8_t *h, const uint8_t *data, uint32_t dlen)
{
    uint8_t ep = h[0], req = h[1], type = h[2];
    uint16_t value = (uint16_t)(h[4] | h[5] << 8), length = (uint16_t)(h[8] | h[9] << 8);
    if (getenv("GAMEIO_TRACE")) fprintf(stderr, "[pad%d] control ep %x req %x type %x value %x len %u\n", (int)(p - pads), ep, req, type, value, length);
    uint8_t out[512];
    int n = -1;                                              /* -1: stall */
    if (type == 0x80 && req == 6) {                          /* GET_DESCRIPTOR */
        int dt = value >> 8, di = value & 0xff;
        if (dt == 1) memcpy(out, p->device, n = 18);
        else if (dt == 2) memcpy(out, p->config, (size_t)(n = p->config_len));
        else if (dt == 3) n = string_desc(p, di, out);
    } else if (type == 0x81 && req == 6 && (value >> 8) == 0x22 && p->report_desc) {
        memcpy(out, p->report_desc, (size_t)(n = p->report_desc_len));
    } else if (type == 0x80 && req == 0) {                   /* GET_STATUS */
        out[0] = out[1] = 0;
        n = 2;
    } else if ((type & 0x80) == 0) n = 0;                    /* SET_IDLE, SET_PROTOCOL, the rest: done */
    uint8_t rh[10];
    memcpy(rh, h, 10);
    if (n < 0) {
        rh[3] = 4;                                           /* stall */
        rh[8] = rh[9] = 0;
        send_msg(p, UR_CONTROL, id, rh, 10, NULL, 0);
        return;
    }
    if (type & 0x80) {
        if (n > length) n = length;
        rh[3] = 0;
        rh[8] = (uint8_t)n;
        rh[9] = (uint8_t)(n >> 8);
        send_msg(p, UR_CONTROL, id, rh, 10, out, (uint32_t)n);
    } else {
        rh[3] = 0;
        send_msg(p, UR_CONTROL, id, rh, 10, NULL, 0);
    }
    (void)ep;
    (void)data;
    (void)dlen;
}

static void announce(struct pad *p)
{
    uint8_t ep[32 + 32 + 32 + 64];
    memset(ep, 255, 32);                                     /* types: none */
    memset(ep + 32, 0, sizeof ep - 32);
    ep[0] = ep[16] = 0;                                      /* control both ways */
    int in = 16 + (p->in_ep & 0xf);
    ep[in] = 3, ep[32 + in] = 4;
    uint16_t mps = 8;
    for (int i = 9; i + 7 <= p->config_len; i += p->config[i])
        if (p->config[i + 1] == 5 && p->config[i + 2] == p->in_ep) mps = p->config[i + 4];
    memcpy(ep + 96 + 2 * in, &mps, 2);
    uint16_t m0 = 64;
    memcpy(ep + 96, &m0, 2);
    memcpy(ep + 96 + 32, &m0, 2);
    if (p->out_ep) {
        int o = p->out_ep & 0xf;
        ep[o] = 3, ep[32 + o] = 8;
        memcpy(ep + 96 + 2 * o, &mps, 2);
    }
    send_msg(p, UR_EP_INFO, 0, ep, sizeof ep, NULL, 0);
    uint8_t ii[4 + 4 * 32];
    memset(ii, 0, sizeof ii);
    ii[0] = 1;
    ii[4 + 32] = p->cls, ii[4 + 64] = p->subcls, ii[4 + 96] = p->proto;
    send_msg(p, UR_IFACE_INFO, 0, ii, sizeof ii, NULL, 0);
}

static void *pad_thread(void *arg)
{
    struct pad *p = arg;
    p->fd = accept(p->lfd, NULL, NULL);
    if (p->fd < 0) return NULL;
    uint8_t hello[64 + 4];
    memset(hello, 0, sizeof hello);
    strcpy((char *)hello, "ditto gameiotest");
    /* connect_device_version, ep_info_max_packet_size, 64bits_ids, 32bits_bulk_length: xHCI needs the last three */
    uint32_t caps = 1u << 1 | 1u << 4 | 1u << 5 | 1u << 6;
    memcpy(hello + 64, &caps, 4);
    send_msg(p, UR_HELLO, 0, hello, sizeof hello, NULL, 0);
    bool connected = false;
    while (!p->stop) {
        struct pollfd pf = { p->fd, POLLIN, 0 };
        int r = poll(&pf, 1, 10);
        if (r < 0) break;
        if (r > 0) {
            uint8_t h[16];
            if (!read_full(p->fd, h, (size_t)HDR(p))) break;
            uint32_t type, len;
            uint64_t id = 0;
            memcpy(&type, h, 4);
            memcpy(&len, h + 4, 4);
            memcpy(&id, h + 8, (size_t)HDR(p) - 8);
            if (getenv("GAMEIO_TRACE")) fprintf(stderr, "[pad%d] type %u len %u id %llu\n", (int)(p - pads), type, len, (unsigned long long)id);
            uint8_t body[4096];
            if (len > sizeof body || !read_full(p->fd, body, len)) break;
            switch (type) {
            case UR_HELLO:
                if (len >= 68) {
                    uint32_t peer;
                    memcpy(&peer, body + 64, 4);
                    ids64[p - pads] = (peer >> 5) & 1;
                }
                if (!connected) {
                    announce(p);
                    uint8_t c[10] = { 1, p->device[4], p->device[5], p->device[6], p->device[8], p->device[9],
                                      p->device[10], p->device[11], p->device[12], p->device[13] };
                    send_msg(p, UR_CONNECT, 0, c, sizeof c, NULL, 0);
                    connected = true;
                }
                break;
            case UR_SET_CONFIG: {
                uint8_t s[2] = { 0, body[0] };
                send_msg(p, UR_CONFIG_STATUS, id, s, 2, NULL, 0);
                break;
            }
            case UR_GET_CONFIG: {
                uint8_t s[2] = { 0, 1 };
                send_msg(p, UR_CONFIG_STATUS, id, s, 2, NULL, 0);
                break;
            }
            case UR_SET_ALT: {
                uint8_t s[3] = { 0, body[0], body[1] };
                send_msg(p, UR_ALT_STATUS, id, s, 3, NULL, 0);
                break;
            }
            case UR_GET_ALT: {
                uint8_t s[3] = { 0, body[0], 0 };
                send_msg(p, UR_ALT_STATUS, id, s, 3, NULL, 0);
                break;
            }
            case UR_START_INTR:
            case UR_STOP_INTR: {
                uint8_t s[2] = { 0, body[0] };
                pthread_mutex_lock(&p->lock);
                if (body[0] == p->in_ep) {
                    p->receiving = type == UR_START_INTR;
                    p->dirty = 1;
                }
                pthread_mutex_unlock(&p->lock);
                send_msg(p, UR_INTR_STATUS, id, s, 2, NULL, 0);
                break;
            }
            case UR_CONTROL:
                if (len >= 10) control(p, id, body, body + 10, len - 10);
                break;
            case UR_INTERRUPT:                                /* to the OUT endpoint: taken */
                if (len >= 4) {
                    uint8_t s[4] = { body[0], 0, body[2], body[3] };
                    send_msg(p, UR_INTERRUPT, id, s, 4, NULL, 0);
                }
                break;
            default:
                break;
            }
        }
        pthread_mutex_lock(&p->lock);
        if (p->receiving && p->dirty) {
            uint8_t h[4] = { p->in_ep, 0, (uint8_t)p->report_len, 0 };
            p->dirty = 0;
            uint8_t rep[32];
            memcpy(rep, p->report, (size_t)p->report_len);
            int n = p->report_len;
            pthread_mutex_unlock(&p->lock);
            send_msg(p, UR_INTERRUPT, p->next_id++, h, 4, rep, (uint32_t)n);
        } else pthread_mutex_unlock(&p->lock);
    }
    return NULL;
}

static void set_report(struct pad *p, const uint8_t *r, int n)
{
    pthread_mutex_lock(&p->lock);
    memcpy(p->report, r, (size_t)n);
    p->report_len = n;
    p->dirty = 1;
    pthread_mutex_unlock(&p->lock);
}

/* the HID pad: buttons (bit 0 is button 1), X Y Z Rz, the hat (8: none) */
static void hid_state(unsigned buttons, int x, int y, int z, int rz, int hat)
{
    uint8_t r[7] = { (uint8_t)buttons, (uint8_t)(buttons >> 8 & 0x0f), (uint8_t)x, (uint8_t)y, (uint8_t)z, (uint8_t)rz,
                     (uint8_t)(hat & 0x0f) };
    set_report(&pads[0], r, 7);
}

/* the Xbox pad: byte 2 (d-pad up, down, left, right, start, back, thumbs), byte 3 (LB RB guide - A B X Y),
 * triggers, sticks (Y up positive) */
static void xbox_state(uint8_t b2, uint8_t b3, int lt, int rt, int lx, int ly, int rx, int ry)
{
    uint8_t r[20] = { 0x00, 0x14, b2, b3, (uint8_t)lt, (uint8_t)rt };
    int16_t s[4] = { (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry };
    memcpy(r + 6, s, 8);
    set_report(&pads[1], r, 20);
}

/* the pads' state for each phase the guest asks for */
static void set_phase(int n)
{
    switch (n) {
    case 1:
        hid_state(1u | 1u << 11, 127, -127, 0, 0, 2);
        xbox_state(0x01 | 0x10, 0x10, 255, 0, 32767, -32768, 0, 0);
        break;
    case 3:
        hid_state(1u << 2, 0, 0, 0, 0, 8);
        xbox_state(0, 0x20, 0, 0, 0, 0, -32768, 0);
        break;
    case 4:                                                  /* XInput: A, Y, LB, d-pad right, left stick up */
        xbox_state(0x08, 0x10 | 0x80 | 0x01, 0, 200, 0, 32767, 0, 0);
        hid_state(0, 0, 0, 0, 0, 8);
        break;
    case 5:                                                  /* DirectInput: the HID pad's buttons 2, 4, X left, hat down */
        hid_state(1u << 1 | 1u << 3, -127, 0, 0, 0, 4);
        xbox_state(0, 0, 0, 0, 0, 0, 0, 0);
        break;
    default:                                                 /* 2, 6...: everything let go */
        hid_state(0, 0, 0, 0, 0, 8);
        xbox_state(0, 0, 0, 0, 0, 0, 0, 0);
        break;
    }
}

static int listen_on(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    unlink(path);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 1)) die("%s: cannot listen", path);
    return fd;
}


/* ---- the keyboard and the mouse, for a Windows program in a window ---- */

static int hmp_fd = -1;

static void hmp(const char *cmd)
{
    char line[128];
    int n = snprintf(line, sizeof line, "%s\n", cmd);
    if (hmp_fd >= 0 && write(hmp_fd, line, (size_t)n) < 0) {}
    char junk[4096];
    while (hmp_fd >= 0) {                                    /* what it answers, so it never fills up */
        struct pollfd pf = { hmp_fd, POLLIN, 0 };
        if (poll(&pf, 1, 50) <= 0 || read(hmp_fd, junk, sizeof junk) <= 0) break;
    }
}

static void kb_phase(int n)
{
    switch (n) {
    case 1:
        hmp("sendkey a");
        sleep_s(0.3);
        hmp("mouse_move 40 30");
        break;
    case 2:
        hmp("mouse_button 1");
        sleep_s(0.2);
        hmp("mouse_button 0");
        break;
    case 3:
        hmp("mouse_move 150 150");
        break;
    case 4:
        hmp("mouse_move 8 8");
        break;
    }
}

/* kbcheck.exe and kbcheck32.exe under dwin, typed at and moved through the monitor */
static void keyboard_and_mouse(const char *kernel, const char *image, const char *tmp)
{
    char *sock = xasprintf("%s/hmp.sock", tmp);
    struct argv x = {0};
    argv_add(&x, "-chardev"), argv_addf(&x, "socket,id=hmp,path=%s,server=on,wait=off", sock);
    argv_add(&x, "-mon"), argv_add(&x, "chardev=hmp,mode=readline");
    struct ditto_opts o = {.kernel = kernel, .initrd = image, .mem = "1024M", .extra = (const char *const *)argv_get(&x)};
    struct vm vm;
    printf("gameiotest: 창 안의 윈도우 프로그램, 키보드와 마우스 (QEMU 모니터로)\n");
    if (!ditto_boot(&vm, &o)) {
        check("Ditto boots with its window system", false, NULL);
        return;
    }
    hmp_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", sock);
    if (connect(hmp_fd, (struct sockaddr *)&a, sizeof a)) die("%s: no monitor", sock);
    hmp("info status");
    static const char *const lines[] = {
        "#!/bin/sh",
        "for p in kbcheck kbcheck32; do [ -e /bin/$p.exe ] && { winrun /bin/$p.exe > /dev/ttyS0 2>&1; echo \"kb-exit $p $?\" > /dev/ttyS0; }; done",
        "echo kb-done > /dev/ttyS0",
    };
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        char *c = xasprintf("echo '%s' >> /tmp/k.sh", lines[i]);
        free(ditto_run(&vm, c, 30, NULL));
        free(c);
    }
    free(ditto_run(&vm, "chmod +x /tmp/k.sh", 30, NULL));
    free(ditto_run(&vm, "DWIN_USER=root dwin -e /tmp/k.sh > /dev/ttyS0 2>&1 & true", 30, NULL));
    struct vm_match m;
    size_t from = vm.pos;
    int phases = 0;
    while (vm_wait_re(&vm, "kb: 단계 ([0-9]+)|kb-exit ([a-z0-9]+) ([0-9]+)|kb-done", 180, &m)) {
        char *ph = vm_group(&vm, &m, 1), *prog = vm_group(&vm, &m, 2), *st = vm_group(&vm, &m, 3);
        if (*ph) {
            sleep_s(0.3);
            kb_phase(atoi(ph));
            phases++;
        } else if (*prog) {
            char *nm = xasprintf("%s.exe: DirectInput's keyboard and mouse, raw input, the pointer (%d states)", prog, phases);
            check(nm, atoi(st) == 0, NULL);
            phases = 0;
        } else {
            free(ph), free(prog), free(st);
            break;
        }
        free(ph), free(prog), free(st);
    }
    char *out = xstrndup((const char *)vm.seen.data + from, vm.seen.len - from);
    for (char *line = out, *next; line && *line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next)
            while (*next == '\r' || *next == '\n') *next++ = 0;
        if (starts_with(line, "통과") || starts_with(line, "실패") || starts_with(line, "kbcheck")) printf("    %s\n", line);
    }
    close(hmp_fd);
    hmp_fd = -1;
    vm_close(&vm);
}

int main(int argc, char **argv)
{
    tool_name = "gameiotest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: gameiotest KERNEL TEST_INITRD [IMAGE]");
    char *tmp = make_temp_dir("gameiotest-");
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_split(&a, getenv("QEMU_FLAGS") ? getenv("QEMU_FLAGS") : "-m 1024M -no-reboot");
    argv_add(&a, "-kernel"), argv_add(&a, argv[1]);
    argv_add(&a, "-initrd"), argv_add(&a, argv[2]);
    argv_add(&a, "-append"), argv_add(&a, "panic=exit console=ttyS0 initarg=gamepad pads=2");
    argv_add(&a, "-display"), argv_add(&a, "none");
    argv_add(&a, "-serial"), argv_add(&a, "stdio");
    argv_add(&a, "-device"), argv_add(&a, "qemu-xhci,id=xhci");
    for (int i = 0; i < 2; i++) {
        struct pad *p = &pads[i];
        snprintf(p->sock, sizeof p->sock, "%s/pad%d.sock", tmp, i);
        p->lfd = listen_on(p->sock);
        p->fd = -1;
        pthread_mutex_init(&p->lock, NULL);
        argv_add(&a, "-chardev"), argv_addf(&a, "socket,id=pad%d,path=%s", i, p->sock);
        argv_add(&a, "-device"), argv_addf(&a, "usb-redir,chardev=pad%d,bus=xhci.0", i);
        pthread_create(&p->th, NULL, pad_thread, p);
    }
    set_phase(0);
    printf("gameiotest: USB 게임 컨트롤러 둘 (HID 게임패드, Xbox 360 패드)\n");
    struct vm vm;
    vm_spawn(&vm, argv_get(&a));
    /* /test/gamepad, and the Windows programs it runs, asking for the pads' states */
    int phases = 0;
    struct vm_match m;
    bool done = false;
    while (vm_wait_re(&vm, "pad: 단계 ([0-9]+)|utest: [^\r\n]*개 실패", 300, &m)) {
        char *ph = vm_group(&vm, &m, 1);
        if (*ph) {
            set_phase(atoi(ph));
            phases++;
            free(ph);
            continue;
        }
        free(ph);
        done = true;
        break;
    }
    char *summary = done ? vm_group(&vm, &m, 0) : xstrdup("(no end)");
    vm_wait_exit(&vm, 30);
    vm_close(&vm);
    char *out = xstrndup((const char *)vm.seen.data, vm.seen.len);
    for (char *line = out, *next; line && *line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) {
            while (*next == '\r' || *next == '\n') *next++ = 0;
        }
        if (strstr(line, "게임 컨트롤러") || starts_with(line, "  ok") || starts_with(line, "  FAIL") ||
            starts_with(line, "    "))
            printf("  %s\n", line);
    }
    char *log = xstrndup((const char *)vm.seen.data, vm.seen.len);
    char *log_path = xasprintf("%s/gameiotest.log", dir_of(argv[1]));
    write_file(log_path, log, strlen(log));
    check("the HID pad is found",
          re_find("게임 컨트롤러 준비됨 \\(Ditto Test Pad, 축 6개, 버튼 12개, event[0-9]+, js\\)", log, NULL, 0), NULL);
    check("the Xbox 360 pad is found",
          re_find("게임 컨트롤러 준비됨 \\(Ditto Xbox Pad, 축 8개, 버튼 11개, event[0-9]+, js\\)", log, NULL, 0), NULL);
    char *nm = xasprintf("/test/gamepad passed (%d states asked for)", phases);
    check(nm, done && has(summary, " 0개 실패") && !has(log, "  FAIL"), summary);
    if (argc > 3) keyboard_and_mouse(argv[1], argv[3], tmp);
    for (int i = 0; i < 2; i++) {
        pads[i].stop = 1;
        if (pads[i].fd > 0) shutdown(pads[i].fd, SHUT_RDWR);
        close(pads[i].lfd);
    }
    remove_tree(tmp);
    printf("check-gameio: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
