/*
 * dxview: an X11 screen in a dwin window.
 *
 *     dxview [-d SOCKET] [FRAMEBUFFER]
 *
 * Linux programs that draw with X11 (Firefox, GTK and Qt programs) need
 * an X server.  Ubuntu's own Xvfb runs unmodified on Ditto: started with
 * `-fbdir /tmp` it keeps its screen in a file, /tmp/Xvfb_screen0, in the
 * XWD image format.  dxview maps that file, copies the rows that changed
 * into its window about 30 times a second, and sends the window's keys and
 * mouse back to the server as XTEST input over the server's Unix socket.
 *
 * The defaults fit Xvfb display :1 started inside the Ubuntu image
 * mounted at /mnt:
 *
 *     chroot /mnt Xvfb :1 -screen 0 1024x768x24 -fbdir /tmp -nolisten tcp &
 *     dxview /mnt/tmp/Xvfb_screen0            (socket /mnt/tmp/.X11-unix/X1)
 *
 * Keys: dwin hands over Linux key codes, and the X server's keyboard map
 * (XKB, "evdev" rules) numbers keys as the Linux code plus 8, so each key
 * goes across as it is and the X server applies its own layout.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* ---- the XWD file Xvfb keeps its screen in ---- */

struct fb {
    int fd;
    const uint8_t *map;
    size_t len;
    int w, h, bpl;          /* pixels, bytes per line */
    const uint8_t *px;      /* first pixel */
    int shift_r, shift_g, shift_b;
    bool swap;              /* MSB first */
};

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int mask_shift(uint32_t m)
{
    int s = 0;
    if (!m) return 0;
    while (!(m & 1)) { m >>= 1; s++; }
    return s;
}

/* Map the file and read its header; -1 with a message when it is not a
 * 24- or 32-bit XWD picture. */
static int fb_open(struct fb *f, const char *path)
{
    f->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (f->fd < 0) { fprintf(stderr, "dxview: %s: %s\n", path, strerror(errno)); return -1; }
    struct stat st;
    if (fstat(f->fd, &st) < 0 || st.st_size < 100) {
        fprintf(stderr, "dxview: %s: XWD 파일이 아닙니다\n", path);
        return -1;
    }
    f->len = (size_t)st.st_size;
    f->map = mmap(NULL, f->len, PROT_READ, MAP_SHARED, f->fd, 0);
    if (f->map == MAP_FAILED) { fprintf(stderr, "dxview: mmap: %s\n", strerror(errno)); return -1; }
    const uint8_t *h = f->map;
    uint32_t hsize = be32(h), version = be32(h + 4), format = be32(h + 8);
    uint32_t bpp = be32(h + 44), bpl = be32(h + 48), ncolors = be32(h + 76);
    f->w = (int)be32(h + 16);
    f->h = (int)be32(h + 20);
    f->bpl = (int)bpl;
    f->swap = be32(h + 28) != 0;
    f->shift_r = mask_shift(be32(h + 56));
    f->shift_g = mask_shift(be32(h + 60));
    f->shift_b = mask_shift(be32(h + 64));
    size_t off = (size_t)hsize + (size_t)ncolors * 12;
    if (version != 7 || format != 2 || bpp != 32 || f->w <= 0 || f->h <= 0 ||
        bpl < (uint32_t)f->w * 4 || off + (size_t)bpl * (size_t)f->h > f->len) {
        fprintf(stderr, "dxview: %s: 32비트 화면의 XWD가 아닙니다 (Xvfb를 깊이 24로 켜세요)\n", path);
        return -1;
    }
    f->px = f->map + off;
    return 0;
}

static inline uint32_t fb_pixel(const struct fb *f, uint32_t v)
{
    if (f->swap) v = __builtin_bswap32(v);
    return ((v >> f->shift_r) & 0xff) << 16 | ((v >> f->shift_g) & 0xff) << 8 | ((v >> f->shift_b) & 0xff);
}

/* ---- the X server's socket: just enough of the protocol for XTEST ---- */

static int xs = -1;
static int xtest_op;

static int write_all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t n)
{
    uint8_t *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

/* Connect, set up, and look XTEST up; -1 with a message on failure. */
static int x_connect(const char *path)
{
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        fprintf(stderr, "dxview: X 서버 %s: %s (입력 없이 화면만 보입니다)\n", path, strerror(errno));
        if (s >= 0) close(s);
        return -1;
    }
    /* Little-endian, protocol 11.0, no authorization. */
    uint8_t setup[12] = { 'l', 0, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t head[8];
    if (write_all(s, setup, sizeof setup) < 0 || read_all(s, head, sizeof head) < 0) goto bad;
    size_t more = (size_t)(head[6] | head[7] << 8) * 4;
    char *rest = malloc(more + 1);
    if (!rest || read_all(s, rest, more) < 0) { free(rest); goto bad; }
    if (head[0] != 1) {
        size_t n = head[1] < more ? head[1] : more;
        rest[n] = 0;
        fprintf(stderr, "dxview: X 서버가 연결을 거절했습니다: %s\n", head[0] == 0 ? rest : "인증 필요");
        free(rest);
        close(s);
        return -1;
    }
    free(rest);
    /* QueryExtension "XTEST" */
    uint8_t q[16] = { 98, 0, 4, 0, 5, 0, 0, 0, 'X', 'T', 'E', 'S', 'T', 0, 0, 0 };
    uint8_t rep[32];
    if (write_all(s, q, sizeof q) < 0) goto bad;
    for (;;) {                      /* skip any events before the reply */
        if (read_all(s, rep, 32) < 0) goto bad;
        if (rep[0] == 1) break;
        if (rep[0] == 0) goto bad;
    }
    if (!rep[8]) {
        fprintf(stderr, "dxview: X 서버에 XTEST가 없습니다 (입력 없이 화면만 보입니다)\n");
        close(s);
        return -1;
    }
    xtest_op = rep[9];
    xs = s;
    return 0;
bad:
    fprintf(stderr, "dxview: X 서버와 연결 설정에 실패했습니다\n");
    close(s);
    return -1;
}

enum { X_KEY_PRESS = 2, X_KEY_RELEASE, X_BUTTON_PRESS, X_BUTTON_RELEASE, X_MOTION = 6 };

static void x_fake(int type, int detail, int x, int y)
{
    if (xs < 0) return;
    uint8_t r[36] = { 0 };
    r[0] = (uint8_t)xtest_op;
    r[1] = 2;                       /* X_XTestFakeInput */
    r[2] = 9;                       /* length in 4-byte units */
    r[4] = (uint8_t)type;
    r[5] = (uint8_t)detail;
    r[24] = (uint8_t)x; r[25] = (uint8_t)(x >> 8);
    r[26] = (uint8_t)y; r[27] = (uint8_t)(y >> 8);
    if (write_all(xs, r, sizeof r) < 0) {
        fprintf(stderr, "dxview: X 서버와의 연결이 끊겼습니다\n");
        close(xs);
        xs = -1;
    }
}

/* Read and drop whatever the server sends (errors, events). */
static void x_drain(void)
{
    uint8_t buf[4096];
    for (;;) {
        ssize_t r = recv(xs, buf, sizeof buf, MSG_DONTWAIT);
        if (r > 0) continue;
        if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            close(xs);
            xs = -1;
        }
        return;
    }
}

static int x_button(uint32_t b)
{
    return b == DW_BUTTON_LEFT ? 1 : b == DW_BUTTON_MIDDLE ? 2 : b == DW_BUTTON_RIGHT ? 3 : 0;
}

/* ---- the window ---- */

/* Copy the rows that changed since the last look into the window and
 * show them.  `shadow` holds what was copied last time. */
static void refresh(dw_window *w, const struct fb *f, uint32_t *shadow, bool all)
{
    surface *s = &w->pic;
    int cw = f->w < s->w ? f->w : s->w, ch = f->h < s->h ? f->h : s->h;
    int y0 = -1, y1 = -1;
    for (int y = 0; y < ch; y++) {
        const uint32_t *src = (const uint32_t *)(f->px + (size_t)y * (size_t)f->bpl);
        uint32_t *sh = shadow + (size_t)y * (size_t)f->w;
        if (!all && !memcmp(src, sh, (size_t)cw * 4)) continue;
        memcpy(sh, src, (size_t)cw * 4);
        uint32_t *dst = s->px + (size_t)y * (size_t)s->stride;
        for (int x = 0; x < cw; x++) dst[x] = fb_pixel(f, src[x]);
        if (y0 < 0) y0 = y;
        y1 = y + 1;
    }
    if (all) {
        /* outside the X screen, when the window is bigger */
        if (s->w > cw) fill(s, (rect){ cw, 0, s->w - cw, s->h }, 0x202428);
        if (s->h > ch) fill(s, (rect){ 0, ch, cw, s->h - ch }, 0x202428);
        dw_damage(w, surface_rect(s));
    } else if (y0 >= 0) {
        dw_damage(w, (rect){ 0, y0, cw, y1 - y0 });
    }
}

static void usage(void)
{
    printf("사용법: dxview [-d X소켓] [화면파일]\n"
           "X 서버 Xvfb의 화면(-fbdir로 만든 XWD 파일)을 창에 보여 주고, 키와 마우스를\n"
           "X 서버로 보냅니다. 기본값: /mnt/tmp/Xvfb_screen0, /mnt/tmp/.X11-unix/X1\n");
}

int main(int argc, char **argv)
{
    const char *fbpath = "/mnt/tmp/Xvfb_screen0", *sock = "/mnt/tmp/.X11-unix/X1";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        if (!strcmp(argv[i], "-d") && i + 1 < argc) sock = argv[++i];
        else if (argv[i][0] == '-') { usage(); return 2; }
        else fbpath = argv[i];
    }
    /* Started in the background from a script or a terminal, dxview stays
     * until its window is closed, not until that terminal goes. */
    signal(SIGHUP, SIG_IGN);
    struct fb f;
    if (fb_open(&f, fbpath) < 0) return 1;
    if (dw_connect() < 0) {
        fprintf(stderr, "dxview: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    x_connect(sock);
    uint32_t *shadow = calloc((size_t)f.w * (size_t)f.h, 4);
    char title[64];
    snprintf(title, sizeof title, "X 화면 %dx%d", f.w, f.h);
    dw_window *w = dw_create(f.w, f.h, title, 0);
    if (!shadow || !w) { perror("dxview"); return 1; }
    refresh(w, &f, shadow, true);
    uint32_t held = 0;
    for (;;) {
        dw_event ev;
        int r;
        while ((r = dw_next(&ev, 33)) > 0) {
            switch (ev.type) {
            case DW_EV_CLOSE:
                dw_destroy(w);
                return 0;
            case DW_EV_RESIZE:
                refresh(w, &f, shadow, true);
                break;
            case DW_EV_KEY:
                if (ev.u.key.code < 248)
                    x_fake(ev.u.key.down ? X_KEY_PRESS : X_KEY_RELEASE, (int)ev.u.key.code + 8, 0, 0);
                break;
            case DW_EV_FOCUS:
                /* let go of anything still held, or it sticks in the X server */
                if (!ev.u.focus.focused)
                    for (int b = 1; b <= 4; b <<= 1)
                        if (held & (uint32_t)b) x_fake(X_BUTTON_RELEASE, x_button((uint32_t)b), 0, 0);
                if (!ev.u.focus.focused) held = 0;
                break;
            case DW_EV_MOUSE: {
                struct dw_ev_mouse *m = &ev.u.mouse;
                int x = m->x < 0 ? 0 : m->x >= f.w ? f.w - 1 : m->x;
                int y = m->y < 0 ? 0 : m->y >= f.h ? f.h - 1 : m->y;
                if (m->kind == DW_MOUSE_LEAVE) break;
                x_fake(X_MOTION, 0, x, y);
                if (m->kind == DW_MOUSE_DOWN || m->kind == DW_MOUSE_UP) {
                    int b = x_button(m->button);
                    if (b) x_fake(m->kind == DW_MOUSE_DOWN ? X_BUTTON_PRESS : X_BUTTON_RELEASE, b, 0, 0);
                    held = m->buttons;
                } else if (m->kind == DW_MOUSE_WHEEL && m->wheel) {
                    int b = m->wheel > 0 ? 4 : 5, n = m->wheel > 0 ? m->wheel : -m->wheel;
                    for (int i = 0; i < n && i < 10; i++) {
                        x_fake(X_BUTTON_PRESS, b, 0, 0);
                        x_fake(X_BUTTON_RELEASE, b, 0, 0);
                    }
                }
                break;
            }
            }
        }
        if (r < 0) return 0;
        if (xs >= 0) x_drain();
        refresh(w, &f, shadow, false);
    }
}
