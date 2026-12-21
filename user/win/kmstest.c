/*
 * kmstest: try the screen through /dev/dri/card0, the way Linux programs
 * that draw without a window system do (Xorg's modesetting, Weston,
 * wlroots, kmscube): find the connector and its mode, make two dumb
 * buffers, draw in them, show one (SETCRTC) and page-flip between them,
 * waiting for each flip's event.  Then it gives the screen back.
 *
 *   kmstest [-n flips] [-s seconds]
 *
 * It prints what it found and finds out, a line per step, and ends with
 * status 0 when every step worked.  The first buffer shows four coloured
 * quarters (red, green, blue, white) and the second the same turned
 * around, so a look at the screen tells which one is up.  Run it on the
 * text console (outside the window system), which it takes over while
 * it runs.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "../../kernel/include/uapi/ditto/drm.h"

static int fd;
static int fails;

static void step(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static int io(uint32_t cmd, void *arg)
{
    int r;
    do r = ioctl(fd, cmd, arg); while (r < 0 && errno == EINTR);
    return r;
}

struct buffer { uint32_t handle, pitch, fb; uint64_t size; uint32_t *px; };

static int make_buffer(struct buffer *b, uint32_t w, uint32_t h)
{
    struct drm_mode_create_dumb c = { .height = h, .width = w, .bpp = 32 };
    if (io(DRM_IOWR(DRM_NR_MODE_CREATE_DUMB, struct drm_mode_create_dumb), &c)) return -1;
    struct drm_mode_map_dumb m = { .handle = c.handle };
    if (io(DRM_IOWR(DRM_NR_MODE_MAP_DUMB, struct drm_mode_map_dumb), &m)) return -1;
    void *p = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)m.offset);
    if (p == MAP_FAILED) return -1;
    struct drm_mode_fb_cmd2 f = { .width = w, .height = h, .pixel_format = DRM_FORMAT_XRGB8888 };
    f.handles[0] = c.handle;
    f.pitches[0] = c.pitch;
    if (io(DRM_IOWR(DRM_NR_MODE_ADDFB2, struct drm_mode_fb_cmd2), &f)) return -1;
    *b = (struct buffer){ c.handle, c.pitch, f.fb_id, c.size, p };
    return 0;
}

/* four quarters, turned by half a turn when flip is set */
static void draw(struct buffer *b, uint32_t w, uint32_t h, int flip)
{
    static const uint32_t q[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
    for (uint32_t y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)b->px + (size_t)y * b->pitch);
        for (uint32_t x = 0; x < w; x++) {
            int k = (y >= h / 2) * 2 + (x >= w / 2);
            row[x] = q[flip ? 3 - k : k];
        }
    }
}

int main(int argc, char **argv)
{
    int flips = 60, hold = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) flips = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) hold = atoi(argv[++i]);
        else {
            fprintf(stderr, "쓰는 법: kmstest [-n 넘기기횟수] [-s 보여줄초]\n");
            return 2;
        }
    }
    fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("kmstest: /dev/dri/card0");
        return 1;
    }

    char name[32] = { 0 }, desc[64] = { 0 };
    struct drm_version v = { .name_len = sizeof name - 1, .name = (uintptr_t)name,
                             .desc_len = sizeof desc - 1, .desc = (uintptr_t)desc };
    step(io(DRM_IOWR(DRM_NR_VERSION, struct drm_version), &v) == 0, "DRM_IOCTL_VERSION");
    printf("     driver %s (%s) %d.%d\n", name, desc, v.version_major, v.version_minor);
    struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
    step(io(DRM_IOWR(DRM_NR_GET_CAP, struct drm_get_cap), &cap) == 0 && cap.value == 1, "dumb buffers");
    struct drm_set_client_cap cc = { DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1 };
    step(io(DRM_IOW(DRM_NR_SET_CLIENT_CAP, struct drm_set_client_cap), &cc) == 0, "universal planes");

    /* resources: ask for the counts, then the ids (as libdrm does) */
    struct drm_mode_card_res res = { 0 };
    io(DRM_IOWR(DRM_NR_MODE_GETRESOURCES, struct drm_mode_card_res), &res);
    uint32_t crtcs[8], conns[8], encs[8];
    res.count_fbs = 0;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)conns;
    res.encoder_id_ptr = (uintptr_t)encs;
    if (res.count_crtcs > 8 || res.count_connectors > 8 || res.count_encoders > 8) return 1;
    step(io(DRM_IOWR(DRM_NR_MODE_GETRESOURCES, struct drm_mode_card_res), &res) == 0 && res.count_crtcs &&
         res.count_connectors, "MODE_GETRESOURCES");
    printf("     %u crtc, %u connector, %u encoder\n", res.count_crtcs, res.count_connectors, res.count_encoders);

    struct drm_mode_get_connector con = { .connector_id = conns[0] };
    io(DRM_IOWR(DRM_NR_MODE_GETCONNECTOR, struct drm_mode_get_connector), &con);
    struct drm_mode_modeinfo modes[8];
    uint32_t cenc[8];
    if (con.count_modes > 8) con.count_modes = 8;
    if (con.count_encoders > 8) con.count_encoders = 8;
    con.modes_ptr = (uintptr_t)modes;
    con.encoders_ptr = (uintptr_t)cenc;
    con.count_props = 0;
    step(io(DRM_IOWR(DRM_NR_MODE_GETCONNECTOR, struct drm_mode_get_connector), &con) == 0 &&
         con.connection == DRM_MODE_CONNECTED && con.count_modes >= 1, "connector connected, with a mode");
    struct drm_mode_modeinfo mode = modes[0];
    uint32_t w = mode.hdisplay, h = mode.vdisplay;
    printf("     mode %s, %u Hz\n", mode.name, mode.vrefresh);
    struct drm_mode_get_encoder enc = { .encoder_id = con.encoder_id };
    step(io(DRM_IOWR(DRM_NR_MODE_GETENCODER, struct drm_mode_get_encoder), &enc) == 0 && enc.possible_crtcs & 1,
         "encoder drives the crtc");

    uint32_t plane_ids[4];
    struct drm_mode_get_plane_res pr = { .plane_id_ptr = (uintptr_t)plane_ids, .count_planes = 4 };
    step(io(DRM_IOWR(DRM_NR_MODE_GETPLANERESOURCES, struct drm_mode_get_plane_res), &pr) == 0 && pr.count_planes >= 1,
         "a plane");
    uint32_t pid[4];
    uint64_t pval[4];
    struct drm_mode_obj_get_properties op = { (uintptr_t)pid, (uintptr_t)pval, 4, plane_ids[0], DRM_MODE_OBJECT_PLANE };
    step(io(DRM_IOWR(DRM_NR_MODE_OBJ_GETPROPERTIES, struct drm_mode_obj_get_properties), &op) == 0 &&
         op.count_props >= 1 && pval[0] == 1, "the plane is the primary one");

    struct buffer a, b;
    step(make_buffer(&a, w, h) == 0 && make_buffer(&b, w, h) == 0, "two dumb buffers, mapped, as framebuffers");
    if (fails) return 1;
    draw(&a, w, h, 0);
    draw(&b, w, h, 1);

    struct drm_mode_crtc set = { .set_connectors_ptr = (uintptr_t)&conns[0], .count_connectors = 1,
                                 .crtc_id = crtcs[0], .fb_id = a.fb, .mode_valid = 1, .mode = mode };
    step(io(DRM_IOWR(DRM_NR_MODE_SETCRTC, struct drm_mode_crtc), &set) == 0, "SETCRTC shows the first buffer");
    struct drm_mode_crtc get = { .crtc_id = crtcs[0] };
    step(io(DRM_IOWR(DRM_NR_MODE_GETCRTC, struct drm_mode_crtc), &get) == 0 && get.fb_id == a.fb && get.mode_valid,
         "GETCRTC says so");
    printf("SHOWN first\n");
    fflush(stdout);
    if (hold) sleep((unsigned)hold);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int got = 0;
    for (int i = 0; i < flips; i++) {
        struct drm_mode_crtc_page_flip pf = { crtcs[0], (i & 1) ? a.fb : b.fb, DRM_MODE_PAGE_FLIP_EVENT, 0,
                                             0x1000u + (uint64_t)i };
        if (io(DRM_IOWR(DRM_NR_MODE_PAGE_FLIP, struct drm_mode_crtc_page_flip), &pf)) break;
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 1000) != 1) break;
        struct drm_event_vblank ev;
        if (read(fd, &ev, sizeof ev) != (ssize_t)sizeof ev || ev.base.type != DRM_EVENT_FLIP_COMPLETE ||
            ev.user_data != 0x1000u + (uint64_t)i)
            break;
        got++;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    char line[96];
    snprintf(line, sizeof line, "%d page flips, each with its event", flips);
    step(got == flips, line);
    if (s > 0) printf("     %.1f flips a second (%dx%d, copied)\n", got / s, w, h);
    /* end on the second buffer, turned around, for whoever looks */
    if (flips % 2 == 0) {
        struct drm_mode_crtc_page_flip pf = { crtcs[0], b.fb, 0, 0, 0 };
        io(DRM_IOWR(DRM_NR_MODE_PAGE_FLIP, struct drm_mode_crtc_page_flip), &pf);
    }
    printf("SHOWN second\n");
    fflush(stdout);
    if (hold) sleep((unsigned)hold);

    /* draw a corner and tell only that part */
    for (uint32_t y = 0; y < 32 && y < h; y++)
        for (uint32_t x = 0; x < 32 && x < w; x++)
            b.px[(size_t)y * (b.pitch / 4) + x] = 0xff00ff;
    struct drm_clip_rect clip = { 0, 0, 32, 32 };
    struct drm_mode_fb_dirty_cmd dirty = { .fb_id = b.fb, .num_clips = 1, .clips_ptr = (uintptr_t)&clip };
    step(io(DRM_IOWR(DRM_NR_MODE_DIRTYFB, struct drm_mode_fb_dirty_cmd), &dirty) == 0, "DIRTYFB of one corner");
    printf("SHOWN corner\n");
    fflush(stdout);
    if (hold) sleep((unsigned)hold);

    uint32_t id = a.fb;
    step(io(DRM_IOWR(DRM_NR_MODE_RMFB, uint32_t), &id) == 0, "RMFB of a buffer not shown");
    struct drm_mode_destroy_dumb dd = { a.handle };
    munmap(a.px, a.size);
    step(io(DRM_IOWR(DRM_NR_MODE_DESTROY_DUMB, struct drm_mode_destroy_dumb), &dd) == 0, "DESTROY_DUMB");
    close(fd);                          /* the console comes back */
    printf("kmstest: %s\n", fails ? "실패가 있습니다" : "모두 됨");
    return fails ? 1 : 0;
}
