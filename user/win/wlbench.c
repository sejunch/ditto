/*
 * wlbench: a Wayland program for measuring dwl and dwin (tools/ffbench.c).
 *
 *     WAYLAND_DISPLAY=/tmp/wayland-0 wlbench --anim | --wheel [-s WxH] [--step N]
 *
 * Its window is laid out as Firefox lays out its own on Wayland: a
 * toplevel surface with an ARGB8888 buffer of its own (GTK's), and the
 * page in a subsurface over all of it, ARGB8888 with an opaque region,
 * two buffers that take turns (each used again only once released).
 *
 * --anim scrolls the page by --step rows (8) on every frame callback, as a
 * smooth scroll or a video does, and damages all of it; --wheel scrolls
 * 40 rows for each wheel click and is still otherwise.  Every 2 s it
 * prints the frames it drew and the median time between them; at the end
 * (SIGTERM, or the window closed) the totals.
 *
 * Written against the wire protocol directly, as wltest is.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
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
static uint32_t registry, compositor, shm, wm_base, seat, pointer, subcomp, sync_cb;
static uint32_t top_surf, xdg, toplevel, page_surf, subsurf, frame_cb;
static bool synced, configured, closed, anim, frame_pending, dirty;
static int width = 984, height = 652, want_w, want_h, step = 8;
static long offset;                 /* rows scrolled */

/* the page's buffers, and the toplevel's */
struct buf {
    uint32_t id, pool;
    uint32_t *px;
    size_t size;
    int fd;
    bool busy;                      /* the compositor has it */
};
static struct buf page[2], topb;

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void send_words(const uint32_t *w, int n, int fd)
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
        perror("wlbench: send");
        exit(1);
    }
}

static void req(uint32_t obj, uint16_t op, int n, const uint32_t *args, int fd)
{
    uint32_t w[24];
    w[0] = obj;
    w[1] = (uint32_t)(8 + 4 * n) << 16 | op;
    memcpy(w + 2, args, (size_t)n * 4);
    send_words(w, 2 + n, fd);
}

static void req0(uint32_t obj, uint16_t op) { req(obj, op, 0, NULL, -1); }
static void req1(uint32_t obj, uint16_t op, uint32_t a) { req(obj, op, 1, &a, -1); }

static void wl_bind(uint32_t name, const char *iface, uint32_t version, uint32_t id)
{
    uint32_t w[20] = { 0 };
    size_t len = strlen(iface) + 1;
    int n = 0;
    w[n++] = name;
    w[n++] = (uint32_t)len;
    memcpy(&w[n], iface, len);
    n += (int)((len + 3) / 4);
    w[n++] = version;
    w[n++] = id;
    req(registry, 0, n, w, -1);
}

static void make_buf(struct buf *b, int w, int h)
{
    if (b->id) { req0(b->id, 0); req0(b->pool, 1); munmap(b->px, b->size); close(b->fd); }
    b->size = (size_t)w * (size_t)h * 4;
    b->fd = memfd_create("wlbench", MFD_CLOEXEC);
    if (b->fd < 0 || ftruncate(b->fd, (off_t)b->size) < 0) { perror("wlbench: memfd"); exit(1); }
    b->px = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (b->px == MAP_FAILED) { perror("wlbench: mmap"); exit(1); }
    b->pool = next_id++;
    uint32_t p[2] = { b->pool, (uint32_t)b->size };
    req(shm, 0, 2, p, b->fd);
    b->id = next_id++;
    uint32_t c[6] = { b->id, 0, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4, 0 /* ARGB8888 */ };
    req(b->pool, 0, 6, c, -1);
    b->busy = false;
}

/* The page: bands of colour 16 rows high, a lighter column every 64
 * pixels, so a scroll changes every pixel as a real page's text does. */
static void draw_page(struct buf *b)
{
    static uint32_t row[2][4096];
    static int made_w;
    if (made_w != width) {
        for (int k = 0; k < 2; k++)
            for (int x = 0; x < width && x < 4096; x++)
                row[k][x] = 0xFF000000u | (x % 64 < 4 ? 0xD0D0D0u : k ? 0xFFFFFFu : 0xE8EEF8u);
        made_w = width;
    }
    for (int y = 0; y < height; y++) {
        long v = y + offset;
        uint32_t *d = b->px + (size_t)y * (size_t)width;
        memcpy(d, row[(v >> 4) & 1], (size_t)width * 4);
        /* a "line of text": a dark run whose length changes from band to band */
        if ((v & 15) >= 5 && (v & 15) < 11) {
            int len = 80 + (int)((v >> 4) * 37 % (width > 200 ? width - 160 : 40));
            for (int x = 40; x < 40 + len && x < width; x++) d[x] = 0xFF202830u;
        }
    }
}

static uint64_t last_frame, period_start;
static int period_frames, total_frames;
static uint32_t gaps[512];
static int ngaps;

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void count_frame(void)
{
    uint64_t t = now_ns();
    if (last_frame && ngaps < 512) gaps[ngaps++] = (uint32_t)((t - last_frame) / 1000);
    last_frame = t;
    period_frames++;
    total_frames++;
    if (!period_start) period_start = t;
    if (t - period_start >= 2000000000ull) {
        qsort(gaps, (size_t)ngaps, sizeof gaps[0], cmp_u32);
        fprintf(stderr, "wlbench: %d frames in %llu ms, %.1f a second, median %u us between\n", period_frames,
                (unsigned long long)((t - period_start) / 1000000), period_frames * 1e9 / (double)(t - period_start),
                ngaps ? gaps[ngaps / 2] : 0);
        period_frames = 0;
        ngaps = 0;
        period_start = t;
    }
}

/* Draw and commit the page if a buffer is free and there is reason to. */
static void frame(void)
{
    if (!configured || frame_pending || !(anim || dirty)) return;
    struct buf *b = !page[0].busy ? &page[0] : !page[1].busy ? &page[1] : NULL;
    if (!b) return;                         /* both with the compositor: wait for a release */
    if (anim) offset += step;
    dirty = false;
    draw_page(b);
    uint32_t att[3] = { b->id, 0, 0 };
    req(page_surf, 1, 3, att, -1);
    uint32_t dmg[4] = { 0, 0, (uint32_t)width, (uint32_t)height };
    req(page_surf, 9, 4, dmg, -1);          /* damage_buffer */
    frame_cb = next_id++;
    req1(page_surf, 3, frame_cb);
    req0(page_surf, 6);
    b->busy = true;
    frame_pending = true;
    count_frame();
}

static void resize(int w, int h)
{
    width = w;
    height = h;
    make_buf(&page[0], w, h);
    make_buf(&page[1], w, h);
    make_buf(&topb, w, h);
    /* the toplevel: GTK's window background, drawn once */
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) topb.px[i] = 0xFFF0F0F4u;
    uint32_t att[3] = { topb.id, 0, 0 };
    req(top_surf, 1, 3, att, -1);
    uint32_t dmg[4] = { 0, 0, (uint32_t)w, (uint32_t)h };
    req(top_surf, 9, 4, dmg, -1);
    /* the page's opaque region: all of it */
    uint32_t reg = next_id++;
    req1(compositor, 1, reg);
    uint32_t add[4] = { 0, 0, (uint32_t)w, (uint32_t)h };
    req(reg, 1, 4, add, -1);
    req1(page_surf, 4, reg);
    req1(top_surf, 4, reg);
    req0(reg, 0);
    dirty = true;
    frame_pending = false;
    frame();
    req0(top_surf, 6);                      /* the parent's commit puts the subsurface in place */
    topb.busy = true;
}

static void event(uint32_t obj, uint16_t op, const uint32_t *a, int n)
{
    if (obj == 1 && op == 0) {
        fprintf(stderr, "wlbench: 오류 (객체 %u, 코드 %u): %s\n", a[0], a[1], (const char *)&a[3]);
        exit(1);
    }
    if (obj == sync_cb && op == 0) { synced = true; return; }
    if (obj == registry && op == 0 && n >= 3) {
        const char *iface = (const char *)&a[2];
        uint32_t name = a[0], version = a[2 + (a[1] + 3) / 4];
        if (!strcmp(iface, "wl_compositor")) wl_bind(name, iface, 4, compositor = next_id++);
        else if (!strcmp(iface, "wl_shm")) wl_bind(name, iface, 1, shm = next_id++);
        else if (!strcmp(iface, "xdg_wm_base")) wl_bind(name, iface, 1, wm_base = next_id++);
        else if (!strcmp(iface, "wl_subcompositor")) wl_bind(name, iface, 1, subcomp = next_id++);
        else if (!strcmp(iface, "wl_seat")) wl_bind(name, iface, version < 5 ? version : 5, seat = next_id++);
        return;
    }
    if (obj == wm_base && op == 0) { req1(wm_base, 3, a[0]); return; }
    if (obj == seat && op == 0) {
        if ((a[0] & 1) && !pointer) req1(seat, 0, pointer = next_id++);
        return;
    }
    if (obj == pointer && op == 4 && !anim) {       /* axis: one wheel click, one scroll */
        offset += (int32_t)a[2] > 0 ? 40 : -40;
        dirty = true;
        frame();
        return;
    }
    if (obj == toplevel && op == 0) { want_w = (int32_t)a[0]; want_h = (int32_t)a[1]; return; }
    if (obj == toplevel && op == 1) { closed = true; return; }
    if (obj == xdg && op == 0) {
        req1(xdg, 4, a[0]);
        int w = want_w > 0 ? want_w : width, h = want_h > 0 ? want_h : height;
        if (!configured || w != width || h != height) {
            configured = true;
            resize(w, h);
            fprintf(stderr, "wlbench: %dx%d\n", w, h);
        }
        return;
    }
    if (obj == frame_cb && op == 0) {
        frame_pending = false;
        frame();
        return;
    }
    for (int i = 0; i < 2; i++)
        if (obj == page[i].id && op == 0) { page[i].busy = false; frame(); return; }
    if (obj == topb.id && op == 0) { topb.busy = false; return; }
}

static void read_events(void)
{
    static uint8_t in[16384];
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
                close(f);                   /* the keymap: not needed */
            }
    if (n < 0 && errno == EINTR) return;
    if (n <= 0) { closed = true; return; }
    len += (size_t)n;
    size_t pos = 0;
    while (len - pos >= 8) {
        uint32_t h[2];
        memcpy(h, in + pos, 8);
        uint32_t size = h[1] >> 16;
        if (size < 8 || len - pos < size) break;
        uint32_t a[1024];
        memcpy(a, in + pos + 8, size - 8);
        event(h[0], (uint16_t)(h[1] & 0xFFFF), a, (int)(size - 8) / 4);
        pos += size;
    }
    memmove(in, in + pos, len - pos);
    len -= pos;
}

static volatile sig_atomic_t stop;
static void on_term(int sig) { (void)sig; stop = 1; }

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--anim")) anim = true;
        else if (!strcmp(argv[i], "--wheel")) anim = false;
        else if (!strcmp(argv[i], "--step") && i + 1 < argc) step = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &width, &height);
        else {
            fprintf(stderr, "사용법: wlbench --anim | --wheel [-s WxH] [--step N]\n");
            return 2;
        }
    }
    const char *disp = getenv("WAYLAND_DISPLAY");
    if (!disp) disp = "/tmp/wayland-0";
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (disp[0] == '/') snprintf(sa.sun_path, sizeof sa.sun_path, "%s", disp);
    else snprintf(sa.sun_path, sizeof sa.sun_path, "%s/%s", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp", disp);
    for (int tries = 0;; tries++) {
        sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sock >= 0 && connect(sock, (struct sockaddr *)&sa, sizeof sa) == 0) break;
        if (sock >= 0) close(sock);
        if (tries >= 100) { fprintf(stderr, "wlbench: %s에 연결하지 못했습니다\n", sa.sun_path); return 1; }
        usleep(100000);
    }
    struct sigaction act = { .sa_handler = on_term };
    sigaction(SIGTERM, &act, NULL);
    sigaction(SIGINT, &act, NULL);
    registry = next_id++;
    req1(1, 1, registry);
    sync_cb = next_id++;
    req1(1, 0, sync_cb);
    while (!synced && !closed) read_events();
    if (!compositor || !shm || !wm_base || !subcomp) {
        fprintf(stderr, "wlbench: 필요한 전역 객체가 없습니다\n");
        return 1;
    }
    top_surf = next_id++;
    req1(compositor, 0, top_surf);
    page_surf = next_id++;
    req1(compositor, 0, page_surf);
    subsurf = next_id++;
    uint32_t g[3] = { subsurf, page_surf, top_surf };
    req(subcomp, 1, 3, g, -1);
    req0(subsurf, 5);                       /* set_desync: the page commits on its own */
    xdg = next_id++;
    uint32_t gx[2] = { xdg, top_surf };
    req(wm_base, 2, 2, gx, -1);
    toplevel = next_id++;
    req1(xdg, 1, toplevel);
    uint32_t title[3] = { 8, 0, 0 };
    memcpy(&title[1], "wlbench", 8);
    req(toplevel, 2, 3, title, -1);
    req0(top_surf, 6);
    uint64_t t0 = now_ns();
    while (!closed && !stop) {
        struct pollfd p = { sock, POLLIN, 0 };
        if (poll(&p, 1, -1) > 0) read_events();
    }
    double s = (double)(now_ns() - t0) / 1e9;
    fprintf(stderr, "wlbench: %d frames in %.1f s\n", total_frames, s);
    return 0;
}
