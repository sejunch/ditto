/*
 * wltest: a small Wayland program, written against the wire protocol
 * directly (no libwayland), to try dwl.
 *
 *     WAYLAND_DISPLAY=/tmp/wayland-0 wltest [-c 0xRRGGBB] [-copy TEXT | -paste]
 *
 * Opens a 320x200 xdg_toplevel titled "wltest" and fills it with one
 * colour (blue unless -c), animates a white bar across the top with
 * frame callbacks, turns orange while the left button is held, reports
 * the keymap and the keys it gets ("wltest: key 30 down") and the text
 * input method's strings ("wltest: commit \"한\""), asks for the text
 * cursor over its window (wp_cursor_shape_v1), with -copy puts TEXT on
 * the clipboard when it gets the keyboard and with -paste prints what is
 * there ("wltest: pasted \"TEXT\""), follows
 * the size the compositor configures, and ends when the window is
 * closed.  What happens is written to standard error, one line each:
 * "wltest: configured WxH", "wltest: frame N", "wltest: button down".
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int sock = -1;
static uint32_t next_id = 2;
static uint32_t registry, compositor, shm, wm_base, seat, pointer, keyboard, tim, ti, csm, csd, ddm, ddev, src, surface, xdg, toplevel, pool, buffer, frame_cb;
static int width = 320, height = 200, want_w, want_h;
static uint32_t colour = 0x2563EB;
static bool pressed, configured, waiting_frame, closed;
static int frames_done;
static uint32_t *pixels;
static size_t pool_size;
static int pool_fd = -1;
static uint32_t sync_cb;
static const char *copy_text;      /* -copy: put this on the clipboard */
static bool paste;                 /* -paste: print what is on the clipboard */
static int fds_in[8], nfds_in;
static bool synced;

static void sendmsg_fd(const uint32_t *w, int n, int fd)
{
    struct iovec iov = { (void *)w, (size_t)n * 4 };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (fd >= 0) {
        m.msg_control = u.b;
        m.msg_controllen = sizeof u.b;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &fd, sizeof fd);
    }
    if (sendmsg(sock, &m, MSG_NOSIGNAL) < 0) {
        perror("wltest: send");
        exit(1);
    }
}

/* A request: object, opcode, then up to 8 words of arguments. */
static void req(uint32_t obj, uint16_t op, int n, const uint32_t *args, int fd)
{
    uint32_t w[16];
    w[0] = obj;
    w[1] = (uint32_t)(8 + 4 * n) << 16 | op;
    memcpy(w + 2, args, (size_t)n * 4);
    sendmsg_fd(w, 2 + n, fd);
}

static void req0(uint32_t obj, uint16_t op) { req(obj, op, 0, NULL, -1); }
static void req1(uint32_t obj, uint16_t op, uint32_t a) { req(obj, op, 1, &a, -1); }

static void wl_bind(uint32_t name, const char *iface, uint32_t version, uint32_t id)
{
    uint32_t w[16] = { 0 };
    size_t len = strlen(iface) + 1, words = (len + 3) / 4;
    int n = 0;
    w[n++] = name;
    w[n++] = (uint32_t)len;
    memcpy(&w[n], iface, len);
    n += (int)words;
    w[n++] = version;
    w[n++] = id;
    req(registry, 0, n, w, -1);
}

static void make_buffer(int w, int h)
{
    size_t need = (size_t)w * (size_t)h * 4;
    if (buffer) { req0(buffer, 0); buffer = 0; }
    if (pool) { req0(pool, 1); pool = 0; }
    if (pixels) munmap(pixels, pool_size);
    if (pool_fd >= 0) close(pool_fd);
    pool_fd = memfd_create("wltest", MFD_CLOEXEC);
    if (pool_fd < 0 || ftruncate(pool_fd, (off_t)need) < 0) { perror("wltest: memfd"); exit(1); }
    pixels = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, pool_fd, 0);
    if (pixels == MAP_FAILED) { perror("wltest: mmap"); exit(1); }
    pool_size = need;
    pool = next_id++;
    uint32_t a[2] = { pool, (uint32_t)need };
    req(shm, 0, 2, a, pool_fd);             /* create_pool(id, fd, size): the fd goes alongside */
    buffer = next_id++;
    uint32_t b[6] = { buffer, 0, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4, 1 /* XRGB8888 */ };
    req(pool, 0, 6, b, -1);
    width = w;
    height = h;
}

static void draw(void)
{
    uint32_t c = pressed ? 0xF97316 : colour;
    for (int i = 0; i < width * height; i++) pixels[i] = c;
    int bar = width / 8, x0 = (frames_done * 4) % (width - bar > 0 ? width - bar : 1);
    for (int y = 0; y < 8 && y < height; y++)
        for (int x = x0; x < x0 + bar && x < width; x++) pixels[y * width + x] = 0xFFFFFF;
    uint32_t att[3] = { buffer, 0, 0 };
    req(surface, 1, 3, att, -1);            /* attach */
    uint32_t dmg[4] = { 0, 0, (uint32_t)width, (uint32_t)height };
    req(surface, 2, 4, dmg, -1);            /* damage */
    frame_cb = next_id++;
    req1(surface, 3, frame_cb);             /* frame */
    req0(surface, 6);                       /* commit */
    waiting_frame = true;
}

/* ---- events ---- */

static void event(uint32_t obj, uint16_t op, const uint32_t *a, int n)
{
    if (obj == 1 && op == 0) {
        fprintf(stderr, "wltest: 오류 (객체 %u, 코드 %u): %s\n", a[0], a[1], (const char *)&a[3]);
        exit(1);
    }
    if (obj == sync_cb && op == 0) { synced = true; return; }
    if (obj == registry && op == 0 && n >= 3) {
        const char *iface = (const char *)&a[2];
        uint32_t name = a[0], version = a[2 + (a[1] + 3) / 4];
        if (!strcmp(iface, "wl_compositor")) wl_bind(name, iface, 4, compositor = next_id++);
        else if (!strcmp(iface, "wl_shm")) wl_bind(name, iface, 1, shm = next_id++);
        else if (!strcmp(iface, "xdg_wm_base")) wl_bind(name, iface, 1, wm_base = next_id++);
        else if (!strcmp(iface, "wl_seat")) wl_bind(name, iface, version < 5 ? version : 5, seat = next_id++);
        else if (!strcmp(iface, "zwp_text_input_manager_v3")) wl_bind(name, iface, 1, tim = next_id++);
        else if (!strcmp(iface, "wp_cursor_shape_manager_v1")) wl_bind(name, iface, 1, csm = next_id++);
        else if (!strcmp(iface, "wl_data_device_manager")) wl_bind(name, iface, 3, ddm = next_id++);
        return;
    }
    if (obj == wm_base && op == 0) { req1(wm_base, 3, a[0]); return; }    /* ping -> pong */
    if (obj == seat && op == 0) {
        if ((a[0] & 1) && !pointer) req1(seat, 0, pointer = next_id++);
        if ((a[0] & 2) && !keyboard) req1(seat, 1, keyboard = next_id++);
        return;
    }
    if (obj == keyboard && op == 0) {       /* keymap(format, fd, size): the fd came alongside */
        fprintf(stderr, "wltest: keymap %u bytes\n", a[1]);
        return;
    }
    if (obj == keyboard && op == 1) {
        fprintf(stderr, "wltest: keyboard enter\n");
        if (copy_text && ddev && !src) {    /* copy: a source with one type, then set_selection */
            src = next_id++;
            req1(ddm, 0, src);
            uint32_t w[8] = { 0 };
            const char *mt = "text/plain;charset=utf-8";
            w[0] = (uint32_t)strlen(mt) + 1;
            memcpy(&w[1], mt, strlen(mt) + 1);
            req(src, 0, 1 + (int)(w[0] + 3) / 4, w, -1);
            uint32_t sel[2] = { src, a[0] };
            req(ddev, 1, 2, sel, -1);
            fprintf(stderr, "wltest: copied\n");
        }
        return;
    }
    if (src && obj == src && op == 1) {     /* send(mime, fd): write the text into the pipe */
        if (nfds_in) {
            int fd = fds_in[--nfds_in];
            if (write(fd, copy_text, strlen(copy_text)) < 0) perror("wltest: write");
            close(fd);
        }
        return;
    }
    if (ddev && obj == ddev && op == 0) {   /* data_offer(new id): a server id */
        /* libwayland-client drops the connection unless server ids start
         * at 0xFF000000 and each new one is the next unused number. */
        static uint32_t next_server = 0xFF000000u;
        if (a[0] == next_server) {
            next_server++;
            fprintf(stderr, "wltest: server id 0x%x in order\n", a[0]);
        } else {
            fprintf(stderr, "wltest: bad server id 0x%x, wanted 0x%x\n", a[0], next_server);
        }
        return;
    }
    if (ddev && obj == ddev && op == 5 && a[0] && paste) {     /* selection(offer) */
        int p[2];
        if (pipe(p) < 0) return;
        uint32_t w[8] = { 0 };
        const char *mt = "text/plain;charset=utf-8";
        w[0] = (uint32_t)strlen(mt) + 1;
        memcpy(&w[1], mt, strlen(mt) + 1);
        req(a[0], 1, 1 + (int)(w[0] + 3) / 4, w, p[1]);   /* receive(mime, fd) */
        close(p[1]);
        char buf[256];
        ssize_t n, got = 0;
        while (got < (ssize_t)sizeof buf - 1 && (n = read(p[0], buf + got, sizeof buf - 1 - (size_t)got)) > 0) got += n;
        close(p[0]);
        buf[got > 0 ? got : 0] = 0;
        fprintf(stderr, "wltest: pasted \"%s\"\n", buf);
        paste = false;
        return;
    }
    if (ti && obj == ti && op == 0) {       /* enter: turn text input on */
        req0(ti, 1);
        req0(ti, 7);
        return;
    }
    if (ti && obj == ti && (op == 2 || op == 3)) {  /* preedit_string, commit_string */
        const char *t = a[0] ? (const char *)&a[1] : "";
        fprintf(stderr, "wltest: %s \"%s\"\n", op == 2 ? "preedit" : "commit", t);
        return;
    }
    if (obj == keyboard && op == 3) {       /* key(serial, time, key, state) */
        fprintf(stderr, "wltest: key %u %s\n", a[2], a[3] ? "down" : "up");
        return;
    }
    if (obj == toplevel && op == 0) {       /* configure(w, h, states) */
        want_w = (int32_t)a[0];
        want_h = (int32_t)a[1];
        return;
    }
    if (obj == toplevel && op == 1) { closed = true; return; }
    if (obj == xdg && op == 0) {            /* configure(serial): ack, then draw at the size asked */
        req1(xdg, 4, a[0]);
        int w = want_w > 0 ? want_w : width, h = want_h > 0 ? want_h : height;
        fprintf(stderr, "wltest: configured %dx%d\n", w, h);
        if (!configured || w != width || h != height) make_buffer(w, h);
        configured = true;
        if (!waiting_frame) draw();
        return;
    }
    if (obj == frame_cb && op == 0) {
        frames_done++;
        waiting_frame = false;
        if (frames_done <= 3 || frames_done % 60 == 0) fprintf(stderr, "wltest: frame %d\n", frames_done);
        draw();
        return;
    }
    if (obj == pointer && op == 0 && csm) { /* enter: ask for the text cursor, by name */
        if (!csd) {
            csd = next_id++;
            uint32_t g[2] = { csd, pointer };
            req(csm, 1, 2, g, -1);
        }
        uint32_t sh[2] = { a[0], 9 };
        req(csd, 1, 2, sh, -1);
        return;
    }
    if (obj == pointer && op == 3) {        /* button(serial, time, button, state) */
        if (a[2] == 0x110) {
            pressed = a[3] == 1;
            fprintf(stderr, "wltest: button %s\n", pressed ? "down" : "up");
        }
        return;
    }
}

static void read_events(void)
{
    static uint8_t in[8192];
    static size_t len;
    union { struct cmsghdr h; char b[CMSG_SPACE(8 * sizeof(int))]; } u;
    struct iovec iov = { in + len, sizeof in - len };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
    ssize_t n = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC);
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&mh); n > 0 && h; h = CMSG_NXTHDR(&mh, h))
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
            for (size_t k = 0; k < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); k++) {
                int f;
                memcpy(&f, CMSG_DATA(h) + k * sizeof(int), sizeof f);
                if (nfds_in < 8) fds_in[nfds_in++] = f;
                else close(f);
            }
    if (n <= 0) {
        fprintf(stderr, "wltest: 연결이 끊겼습니다\n");
        exit(1);
    }
    len += (size_t)n;
    size_t pos = 0;
    while (len - pos >= 8) {
        uint32_t h[2];
        memcpy(h, in + pos, 8);
        uint32_t size = h[1] >> 16;
        if (size < 8 || len - pos < size) break;
        uint32_t a[512];
        memcpy(a, in + pos + 8, size - 8);
        event(h[0], (uint16_t)(h[1] & 0xFFFF), a, (int)(size - 8) / 4);
        pos += size;
    }
    memmove(in, in + pos, len - pos);
    len -= pos;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-c") && i + 1 < argc) colour = (uint32_t)strtoul(argv[++i], NULL, 0) & 0xFFFFFF;
        else if (!strcmp(argv[i], "-copy") && i + 1 < argc) copy_text = argv[++i];
        else if (!strcmp(argv[i], "-paste")) paste = true;
    const char *disp = getenv("WAYLAND_DISPLAY");
    if (!disp) disp = "/tmp/wayland-0";
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (disp[0] == '/') snprintf(a.sun_path, sizeof a.sun_path, "%s", disp);
    else snprintf(a.sun_path, sizeof a.sun_path, "%s/%s", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp", disp);
    /* the compositor may be starting along with us */
    for (int tries = 0;; tries++) {
        sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sock >= 0 && connect(sock, (struct sockaddr *)&a, sizeof a) == 0) break;
        if (sock >= 0) close(sock);
        if (tries >= 100) { fprintf(stderr, "wltest: %s에 연결하지 못했습니다\n", a.sun_path); return 1; }
        usleep(100000);
    }
    registry = next_id++;
    req1(1, 1, registry);                   /* get_registry */
    sync_cb = next_id++;
    req1(1, 0, sync_cb);
    /* the globals come before sync's done: bind what is there, then go on */
    while (!synced) read_events();
    if (!compositor || !shm || !wm_base) {
        fprintf(stderr, "wltest: 필요한 전역 객체가 없습니다\n");
        return 1;
    }
    if (ddm && seat) {
        ddev = next_id++;
        uint32_t g[2] = { ddev, seat };
        req(ddm, 1, 2, g, -1);
    }
    if (tim && seat) {
        ti = next_id++;
        uint32_t g[2] = { ti, seat };
        req(tim, 1, 2, g, -1);
    }
    surface = next_id++;
    req1(compositor, 0, surface);
    xdg = next_id++;
    uint32_t gx[2] = { xdg, surface };
    req(wm_base, 2, 2, gx, -1);
    toplevel = next_id++;
    req1(xdg, 1, toplevel);
    uint32_t title[3] = { 7, 0, 0 };
    memcpy(&title[1], "wltest", 7);
    req(toplevel, 2, 3, title, -1);
    req0(surface, 6);                       /* the first commit: asks for a configure */
    while (!closed) {
        struct pollfd p = { sock, POLLIN, 0 };
        if (poll(&p, 1, -1) > 0) read_events();
    }
    fprintf(stderr, "wltest: closed after %d frames\n", frames_done);
    return 0;
}
