/*
 * drm.c: /dev/dri/card0, the screen as a Linux DRM device (mode setting
 * and dumb buffers).
 *
 * Programs made for Linux that draw on the screen without a window system
 * (Xorg's modesetting driver, Weston, wlroots compositors, kmscube with
 * software rendering, Mesa's kms_swrast, SDL's KMSDRM, modetest) open
 * /dev/dri/card0, not /dev/fb0.  This is the same screen as /dev/fb0
 * offered that way, like Linux's simpledrm: one CRTC, one encoder, one
 * connector with one mode (the screen's own size, 60 Hz) and one primary
 * plane taking XRGB8888 or ARGB8888.
 *
 * A program makes buffers in ordinary memory (CREATE_DUMB), maps them
 * (MAP_DUMB, mmap), draws, wraps one in a framebuffer (ADDFB, ADDFB2) and
 * shows it (SETCRTC, PAGE_FLIP).  Showing copies the buffer onto the
 * screen; DIRTYFB copies just the rectangles that changed.  A page flip
 * is done when the ioctl returns, and its event (DRM_EVENT_FLIP_COMPLETE)
 * is ready to read() at once.  While a framebuffer is shown the text
 * console stands aside, and it comes back when the program lets go of the
 * screen or ends, even by crashing.
 *
 * The device is the layer the GPU drivers plug into next: with a GPU that
 * scans out of memory (virtio-gpu, later the RTX's display engine) the
 * copy becomes a switch of what the GPU shows.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/fbcon.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/virtio_gpu.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>
#include <uapi/ditto/drm.h>
#include <uapi/linux/kd.h>

#define DRM_MAJOR 226

/* Object ids (one of each, as on simpledrm) */
#define ID_CRTC       1
#define ID_ENCODER    2
#define ID_CONNECTOR  3
#define ID_PLANE      4
#define PROP_TYPE     5       /* plane "type": Primary */
#define PROP_DPMS     6       /* connector "DPMS" */
#define FB_FIRST      16

#define MAX_HANDLES 64
#define MAX_FBS     128
#define MAX_EVENTS  16

/* A dumb buffer: pages of ordinary memory, shared by handles,
 * framebuffers and user mappings (each mapping holds page references). */
struct dbuf {
    int refs;
    uint32_t npages;
    struct page **pages;
    uint32_t width, height, pitch, bpp;
    uint64_t size;
    uint32_t vres;                      /* its virtio-gpu resource, once shown that way */
};

struct dfb {
    uint32_t id;
    struct file *owner;
    struct dbuf *buf;
    uint32_t width, height, pitch, offset, format;
};

struct dfile {
    struct dbuf *handles[MAX_HANDLES + 1];     /* index = handle, 0 unused */
    bool universal_planes;
    struct drm_event_vblank ev[MAX_EVENTS];
    int ev_head, ev_count;
    struct wait_queue wq;
};

static struct fbcon_info fbi;
static bool have_drm;
static struct mutex lock = MUTEX_INIT(lock);
/* The handle tables, also read from page faults (drm_map_page), which must
 * not wait for the mutex: an ioctl holding it may be the one faulting. */
static spinlock_t hlock = SPINLOCK_INIT("drm handles");
static struct dfb *fbs[MAX_FBS];
static uint32_t next_fb_id = FB_FIRST;
static struct file *master;
static uint32_t magic_next = 1;

/* the CRTC */
static struct dfb *scanout;             /* shown, or NULL */
static bool direct;                     /* shown by the GPU from its own pages, no copy */
static uint32_t scan_x, scan_y;
static uint32_t sequence;               /* frames shown */
static uint64_t dpms;

static struct drm_mode_modeinfo the_mode(void)
{
    struct drm_mode_modeinfo m;
    memset(&m, 0, sizeof m);
    uint32_t w = fbi.width, h = fbi.height;
    m.hdisplay = (uint16_t)w;
    m.hsync_start = (uint16_t)(w + 48);
    m.hsync_end = (uint16_t)(w + 80);
    m.htotal = (uint16_t)(w + 160);
    m.vdisplay = (uint16_t)h;
    m.vsync_start = (uint16_t)(h + 3);
    m.vsync_end = (uint16_t)(h + 9);
    m.vtotal = (uint16_t)(h + 30);
    m.vrefresh = 60;
    m.clock = (uint32_t)((uint64_t)m.htotal * m.vtotal * 60 / 1000);
    m.flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC;
    m.type = DRM_MODE_TYPE_PREFERRED | DRM_MODE_TYPE_DRIVER;
    snprintf(m.name, sizeof m.name, "%ux%u", w, h);
    return m;
}

/* ---- buffers ---- */

static void dbuf_put(struct dbuf *b)
{
    if (!b || --b->refs > 0) return;
    if (b->vres) virtio_gpu_resource_destroy(b->vres);
    for (uint32_t i = 0; i < b->npages; i++)
        if (b->pages[i]) page_put(b->pages[i]);
    kfree(b->pages);
    kfree(b);
}

static struct dbuf *dbuf_new(uint32_t w, uint32_t h, uint32_t bpp)
{
    if (!w || !h || w > 8192 || h > 8192) return NULL;
    if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return NULL;
    uint32_t pitch = ALIGN_UP(w * ((bpp + 7) / 8), 64);
    uint64_t size = ALIGN_UP((uint64_t)pitch * h, PAGE_SIZE);
    if (size > (256u << 20)) return NULL;
    struct dbuf *b = kzalloc(sizeof *b);
    if (!b) return NULL;
    b->npages = (uint32_t)(size / PAGE_SIZE);
    b->pages = kzalloc(sizeof(struct page *) * b->npages);
    b->refs = 1;
    b->width = w;
    b->height = h;
    b->pitch = pitch;
    b->bpp = bpp;
    b->size = size;
    if (!b->pages) { kfree(b); return NULL; }
    for (uint32_t i = 0; i < b->npages; i++) {
        b->pages[i] = alloc_pages(0, GFP_ZERO);
        if (!b->pages[i]) { dbuf_put(b); return NULL; }
    }
    return b;
}

/* Copy n bytes from offset off of the buffer (pages need not be contiguous). */
static void dbuf_read(const struct dbuf *b, uint64_t off, void *dst, uint64_t n)
{
    uint8_t *d = dst;
    while (n) {
        uint64_t pi = off / PAGE_SIZE, po = off % PAGE_SIZE;
        if (pi >= b->npages) { memset(d, 0, n); return; }
        uint64_t k = PAGE_SIZE - po;
        if (k > n) k = n;
        memcpy(d, (uint8_t *)page_address(b->pages[pi]) + po, k);
        d += k;
        off += k;
        n -= k;
    }
}

static struct dfile *df_of(struct file *f) { return f->priv; }

static struct dbuf *handle_get(struct file *f, uint32_t h)
{
    if (h == 0 || h > MAX_HANDLES) return NULL;
    return df_of(f)->handles[h];
}

static struct dfb *fb_get(uint32_t id)
{
    for (int i = 0; i < MAX_FBS; i++)
        if (fbs[i] && fbs[i]->id == id) return fbs[i];
    return NULL;
}

/* ---- showing ---- */

/* Copy a rectangle of the shown framebuffer (screen coordinates) to the screen. */
static void present_rect(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2)
{
    struct dfb *fb = scanout;
    if (!fb || dpms) return;
    if (x2 > fbi.width) x2 = fbi.width;
    if (y2 > fbi.height) y2 = fbi.height;
    if (x1 >= x2 || y1 >= y2) return;
    uint32_t n = x2 - x1;
    static uint32_t row[8192];
    bool same = fbi.rpos == 16 && fbi.gpos == 8 && fbi.bpos == 0;    /* the screen is XRGB too */
    for (uint32_t y = y1; y < y2; y++) {
        uint64_t off = fb->offset + (uint64_t)(y + scan_y) * fb->pitch + (uint64_t)(x1 + scan_x) * 4;
        uint32_t *dst = (uint32_t *)(fbi.vram + (uint64_t)y * fbi.pitch) + x1;
        if (same) {
            dbuf_read(fb->buf, off, row, (uint64_t)n * 4);
            memcpy(dst, row, (size_t)n * 4);
            continue;
        }
        dbuf_read(fb->buf, off, row, (uint64_t)n * 4);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t p = row[i];
            dst[i] = ((p >> 16 & 0xff) << fbi.rpos) | ((p >> 8 & 0xff) << fbi.gpos) | ((p & 0xff) << fbi.bpos);
        }
    }
}

/* A virtio GPU shows a dumb buffer straight from its pages: the buffer
 * becomes a GPU resource (once) and the scanout switches to it. */
static bool can_direct(struct dfb *fb)
{
    if (!virtio_gpu_ready() || !fbi.ram || fb->offset || fb->buf->bpp != 32) return false;
    if (!fb->buf->vres)
        fb->buf->vres = virtio_gpu_resource_create(fb->buf->pitch / 4, fb->buf->height, fb->buf->pages,
                                                   fb->buf->npages);
    return fb->buf->vres != 0;
}

/* Show the scanout framebuffer, all of it. */
static void present_all(void)
{
    if (!scanout) return;
    if (can_direct(scanout)) {
        static bool said;
        if (!said) {
            said = true;
            printk("drm: virtio-gpu가 버퍼를 복사 없이 바로 띄웁니다\n");
        }
        direct = true;
        virtio_gpu_show(scanout->buf->vres, scan_x, scan_y, scanout->buf->pitch);
        return;
    }
    if (direct) {                       /* from a direct buffer to a copied one */
        direct = false;
        virtio_gpu_show(0, 0, 0, 0);
    }
    present_rect(0, 0, fbi.width, fbi.height);
}

/* Show a rectangle (screen coordinates) that the program drew in again. */
static void present_part(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2)
{
    if (!scanout) return;
    if (!direct) { present_rect(x1, y1, x2, y2); return; }
    if (x2 > fbi.width) x2 = fbi.width;
    if (y2 > fbi.height) y2 = fbi.height;
    if (x1 >= x2 || y1 >= y2) return;
    virtio_gpu_flush(scanout->buf->vres, x1 + scan_x, y1 + scan_y, x2 - x1, y2 - y1, scanout->buf->pitch);
}

static void crtc_off(void)
{
    if (!scanout) return;
    scanout = NULL;
    if (direct) {
        direct = false;
        virtio_gpu_show(0, 0, 0, 0);    /* the console's memory again */
    }
    vt_reset_console();
}

static bool fb_fits(const struct dfb *fb, uint32_t x, uint32_t y)
{
    return (uint64_t)x + fbi.width <= fb->width && (uint64_t)y + fbi.height <= fb->height;
}

static void queue_event(struct file *f, uint32_t type, uint64_t user_data)
{
    struct dfile *d = df_of(f);
    if (d->ev_count == MAX_EVENTS) return;      /* a program that never reads loses the oldest news */
    uint64_t ns = clock_monotonic_ns();
    struct drm_event_vblank *e = &d->ev[(d->ev_head + d->ev_count) % MAX_EVENTS];
    e->base.type = type;
    e->base.length = sizeof *e;
    e->user_data = user_data;
    e->tv_sec = (uint32_t)(ns / 1000000000u);
    e->tv_usec = (uint32_t)(ns % 1000000000u / 1000);
    e->sequence = sequence;
    e->crtc_id = ID_CRTC;
    d->ev_count++;
    wake_up(&d->wq);
}

/* ---- ioctls ---- */

static int put_string(uint64_t *len, uint64_t ptr, const char *s)
{
    uint64_t n = strlen(s);
    if (ptr && *len) {
        uint64_t k = n < *len ? n : *len;
        if (copy_to_user((void *)ptr, s, k)) return -EFAULT;
    }
    *len = n;
    return 0;
}

static int put_ids(uint64_t ptr, uint32_t have, const uint32_t *ids, uint32_t n)
{
    if (ptr && have >= n && n && copy_to_user((void *)ptr, ids, n * sizeof *ids)) return -EFAULT;
    return 0;
}

static bool may_set(struct file *f) { return master == f || master == NULL; }

static int add_fb(struct file *f, uint32_t w, uint32_t h, uint32_t handle, uint32_t pitch, uint32_t offset,
                  uint32_t format, uint32_t *id_out)
{
    if (format != DRM_FORMAT_XRGB8888 && format != DRM_FORMAT_ARGB8888) return -EINVAL;
    struct dbuf *b = handle_get(f, handle);
    if (!b) return -ENOENT;
    if (!w || !h || pitch < w * 4 || (uint64_t)offset + (uint64_t)pitch * (h - 1) + (uint64_t)w * 4 > b->size)
        return -EINVAL;
    int slot = -1;
    for (int i = 0; i < MAX_FBS && slot < 0; i++)
        if (!fbs[i]) slot = i;
    if (slot < 0) return -ENOSPC;
    struct dfb *fb = kzalloc(sizeof *fb);
    if (!fb) return -ENOMEM;
    *fb = (struct dfb){ next_fb_id++, f, b, w, h, pitch, offset, format };
    b->refs++;
    fbs[slot] = fb;
    *id_out = fb->id;
    return 0;
}

static void rm_fb(struct dfb *fb)
{
    if (scanout == fb) crtc_off();
    for (int i = 0; i < MAX_FBS; i++)
        if (fbs[i] == fb) fbs[i] = NULL;
    dbuf_put(fb->buf);
    kfree(fb);
}

static int get_props(uint32_t obj, uint32_t *ids, uint64_t *vals)
{
    if (obj == ID_PLANE) { ids[0] = PROP_TYPE; vals[0] = 1; return 1; }          /* Primary */
    if (obj == ID_CONNECTOR) { ids[0] = PROP_DPMS; vals[0] = dpms; return 1; }
    return 0;
}

static int64_t drm_ioctl_locked(struct file *f, uint32_t nr, void *a)
{
    switch (nr) {
    case DRM_NR_VERSION: {
        struct drm_version *v = a;
        v->version_major = 1;
        v->version_minor = 0;
        v->version_patchlevel = 0;
        int r = put_string(&v->name_len, v->name, "ditto");
        if (!r) r = put_string(&v->date_len, v->date, "20261222");
        if (!r) r = put_string(&v->desc_len, v->desc, "Ditto KMS");
        return r;
    }
    case DRM_NR_GET_UNIQUE: {
        struct drm_unique *u = a;
        return put_string(&u->unique_len, u->unique, "ditto");
    }
    case DRM_NR_GET_MAGIC:
        ((struct drm_auth *)a)->magic = magic_next++;
        return 0;
    case DRM_NR_AUTH_MAGIC:
        return 0;
    case DRM_NR_SET_MASTER:
        if (master && master != f) return -EBUSY;
        master = f;
        return 0;
    case DRM_NR_DROP_MASTER:
        if (master != f) return -EINVAL;
        master = NULL;
        return 0;
    case DRM_NR_GET_CAP: {
        struct drm_get_cap *c = a;
        switch (c->capability) {
        case DRM_CAP_DUMB_BUFFER: c->value = 1; return 0;
        case DRM_CAP_DUMB_PREFERRED_DEPTH: c->value = 24; return 0;
        case DRM_CAP_DUMB_PREFER_SHADOW: c->value = 0; return 0;
        case DRM_CAP_TIMESTAMP_MONOTONIC: c->value = 1; return 0;
        case DRM_CAP_CRTC_IN_VBLANK_EVENT: c->value = 1; return 0;
        case DRM_CAP_CURSOR_WIDTH: case DRM_CAP_CURSOR_HEIGHT: c->value = 64; return 0;
        case DRM_CAP_VBLANK_HIGH_CRTC: case DRM_CAP_PRIME: case DRM_CAP_ASYNC_PAGE_FLIP:
        case DRM_CAP_ADDFB2_MODIFIERS: case DRM_CAP_PAGE_FLIP_TARGET: case DRM_CAP_SYNCOBJ:
            c->value = 0;
            return 0;
        }
        return -EINVAL;
    }
    case DRM_NR_SET_CLIENT_CAP: {
        struct drm_set_client_cap *c = a;
        switch (c->capability) {
        case DRM_CLIENT_CAP_UNIVERSAL_PLANES:
            if (c->value > 1) return -EINVAL;
            df_of(f)->universal_planes = c->value;
            return 0;
        case DRM_CLIENT_CAP_STEREO_3D: case DRM_CLIENT_CAP_ASPECT_RATIO:
            return c->value > 1 ? -EINVAL : 0;
        case DRM_CLIENT_CAP_ATOMIC:
            return -EOPNOTSUPP;         /* legacy mode setting only, for now */
        }
        return -EINVAL;
    }
    case DRM_NR_MODE_GETRESOURCES: {
        struct drm_mode_card_res *r = a;
        uint32_t ids[MAX_FBS], n = 0;
        for (int i = 0; i < MAX_FBS; i++)
            if (fbs[i] && fbs[i]->owner == f) ids[n++] = fbs[i]->id;
        static const uint32_t crtc = ID_CRTC, conn = ID_CONNECTOR, enc = ID_ENCODER;
        if (put_ids(r->fb_id_ptr, r->count_fbs, ids, n) || put_ids(r->crtc_id_ptr, r->count_crtcs, &crtc, 1) ||
            put_ids(r->connector_id_ptr, r->count_connectors, &conn, 1) ||
            put_ids(r->encoder_id_ptr, r->count_encoders, &enc, 1))
            return -EFAULT;
        r->count_fbs = n;
        r->count_crtcs = r->count_connectors = r->count_encoders = 1;
        r->min_width = r->min_height = 1;
        r->max_width = r->max_height = 8192;
        return 0;
    }
    case DRM_NR_MODE_GETCRTC: {
        struct drm_mode_crtc *c = a;
        if (c->crtc_id != ID_CRTC) return -ENOENT;
        c->count_connectors = 0;
        c->fb_id = scanout ? scanout->id : 0;
        c->x = scanout ? scan_x : 0;
        c->y = scanout ? scan_y : 0;
        c->gamma_size = 0;
        c->mode_valid = scanout != NULL;
        if (scanout) c->mode = the_mode();
        else memset(&c->mode, 0, sizeof c->mode);
        return 0;
    }
    case DRM_NR_MODE_SETCRTC: {
        struct drm_mode_crtc *c = a;
        if (c->crtc_id != ID_CRTC) return -ENOENT;
        if (!may_set(f)) return -EACCES;
        if (!c->mode_valid || c->fb_id == 0) {
            crtc_off();
            return 0;
        }
        struct drm_mode_modeinfo m = the_mode();
        if (c->mode.hdisplay != m.hdisplay || c->mode.vdisplay != m.vdisplay) return -EINVAL;
        if (c->count_connectors > 1) return -EINVAL;
        if (c->count_connectors == 1) {
            uint32_t id;
            if (copy_from_user(&id, (void *)c->set_connectors_ptr, 4)) return -EFAULT;
            if (id != ID_CONNECTOR) return -ENOENT;
        }
        struct dfb *fb = c->fb_id == 0xffffffffu ? scanout : fb_get(c->fb_id);
        if (!fb) return -ENOENT;
        if (!fb_fits(fb, c->x, c->y)) return -ENOSPC;
        if (!scanout) vt_set_mode(KD_GRAPHICS);
        scanout = fb;
        scan_x = c->x;
        scan_y = c->y;
        sequence++;
        present_all();
        return 0;
    }
    case DRM_NR_MODE_CURSOR:
    case 0xbb:                          /* CURSOR2: no cursor plane, programs draw their own */
        return -ENXIO;
    case DRM_NR_MODE_GETGAMMA:
    case DRM_NR_MODE_SETGAMMA:
        return ((struct drm_mode_crtc_lut *)a)->crtc_id == ID_CRTC ? -EINVAL : -ENOENT;
    case DRM_NR_MODE_GETENCODER: {
        struct drm_mode_get_encoder *e = a;
        if (e->encoder_id != ID_ENCODER) return -ENOENT;
        e->encoder_type = DRM_MODE_ENCODER_VIRTUAL;
        e->crtc_id = ID_CRTC;
        e->possible_crtcs = 1;
        e->possible_clones = 0;
        return 0;
    }
    case DRM_NR_MODE_GETCONNECTOR: {
        struct drm_mode_get_connector *c = a;
        if (c->connector_id != ID_CONNECTOR) return -ENOENT;
        struct drm_mode_modeinfo m = the_mode();
        static const uint32_t enc = ID_ENCODER;
        uint32_t pid[1];
        uint64_t pv[1];
        uint32_t np = (uint32_t)get_props(ID_CONNECTOR, pid, pv);
        if (c->modes_ptr && c->count_modes >= 1 && copy_to_user((void *)c->modes_ptr, &m, sizeof m)) return -EFAULT;
        if (put_ids(c->encoders_ptr, c->count_encoders, &enc, 1) || put_ids(c->props_ptr, c->count_props, pid, np))
            return -EFAULT;
        if (c->prop_values_ptr && c->count_props >= np && copy_to_user((void *)c->prop_values_ptr, pv, np * 8))
            return -EFAULT;
        c->count_modes = 1;
        c->count_encoders = 1;
        c->count_props = np;
        c->encoder_id = ID_ENCODER;
        c->connector_type = DRM_MODE_CONNECTOR_VIRTUAL;
        c->connector_type_id = 1;
        c->connection = DRM_MODE_CONNECTED;
        c->mm_width = fbi.width * 254 / 960;       /* 96 dots per inch */
        c->mm_height = fbi.height * 254 / 960;
        c->subpixel = DRM_MODE_SUBPIXEL_UNKNOWN;
        return 0;
    }
    case DRM_NR_MODE_GETPROPERTY: {
        struct drm_mode_get_property *p = a;
        static const struct drm_mode_property_enum types[] = { { 0, "Overlay" }, { 1, "Primary" }, { 2, "Cursor" } };
        static const struct drm_mode_property_enum dpms_e[] = { { 0, "On" }, { 1, "Standby" }, { 2, "Suspend" },
                                                                { 3, "Off" } };
        const struct drm_mode_property_enum *e;
        uint32_t n;
        if (p->prop_id == PROP_TYPE) { e = types; n = 3; strlcpy(p->name, "type", sizeof p->name); p->flags = DRM_MODE_PROP_ENUM | DRM_MODE_PROP_IMMUTABLE; }
        else if (p->prop_id == PROP_DPMS) { e = dpms_e; n = 4; strlcpy(p->name, "DPMS", sizeof p->name); p->flags = DRM_MODE_PROP_ENUM; }
        else return -ENOENT;
        if (p->enum_blob_ptr && p->count_enum_blobs >= n && copy_to_user((void *)p->enum_blob_ptr, e, n * sizeof *e))
            return -EFAULT;
        if (p->values_ptr && p->count_values >= n)
            for (uint32_t i = 0; i < n; i++)
                if (copy_to_user((uint64_t *)p->values_ptr + i, &e[i].value, 8)) return -EFAULT;
        p->count_enum_blobs = p->count_values = n;
        return 0;
    }
    case DRM_NR_MODE_SETPROPERTY: {
        struct drm_mode_connector_set_property *s = a;
        if (s->connector_id != ID_CONNECTOR || s->prop_id != PROP_DPMS) return -EINVAL;
        if (s->value > 3) return -EINVAL;
        dpms = s->value;
        if (!dpms) present_all();
        return 0;
    }
    case DRM_NR_MODE_OBJ_SETPROPERTY: {
        struct drm_mode_obj_set_property *s = a;
        if (s->obj_id != ID_CONNECTOR || s->prop_id != PROP_DPMS || s->value > 3) return -EINVAL;
        dpms = s->value;
        if (!dpms) present_all();
        return 0;
    }
    case DRM_NR_MODE_OBJ_GETPROPERTIES: {
        struct drm_mode_obj_get_properties *o = a;
        if (o->obj_id != ID_CRTC && o->obj_id != ID_CONNECTOR && o->obj_id != ID_ENCODER && o->obj_id != ID_PLANE)
            return -ENOENT;
        uint32_t ids[1];
        uint64_t vals[1];
        uint32_t n = (uint32_t)get_props(o->obj_id, ids, vals);
        if (o->count_props >= n && n) {
            if (o->props_ptr && copy_to_user((void *)o->props_ptr, ids, n * 4)) return -EFAULT;
            if (o->prop_values_ptr && copy_to_user((void *)o->prop_values_ptr, vals, n * 8)) return -EFAULT;
        }
        o->count_props = n;
        return 0;
    }
    case DRM_NR_MODE_GETPROPBLOB:
        return -ENOENT;
    case DRM_NR_MODE_GETFB: {
        struct drm_mode_fb_cmd *c = a;
        struct dfb *fb = fb_get(c->fb_id);
        if (!fb) return -ENOENT;
        c->width = fb->width;
        c->height = fb->height;
        c->pitch = fb->pitch;
        c->bpp = 32;
        c->depth = fb->format == DRM_FORMAT_ARGB8888 ? 32 : 24;
        c->handle = 0;
        return 0;
    }
    case DRM_NR_MODE_ADDFB: {
        struct drm_mode_fb_cmd *c = a;
        if (c->bpp != 32 || (c->depth != 24 && c->depth != 32)) return -EINVAL;
        return add_fb(f, c->width, c->height, c->handle, c->pitch, 0,
                      c->depth == 32 ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888, &c->fb_id);
    }
    case DRM_NR_MODE_ADDFB2: {
        struct drm_mode_fb_cmd2 *c = a;
        if (c->flags) return -EINVAL;               /* no modifiers, no interlace */
        return add_fb(f, c->width, c->height, c->handles[0], c->pitches[0], c->offsets[0], c->pixel_format,
                      &c->fb_id);
    }
    case DRM_NR_MODE_RMFB: {
        struct dfb *fb = fb_get(*(uint32_t *)a);
        if (!fb) return -ENOENT;
        if (fb->owner != f) return -EPERM;
        rm_fb(fb);
        return 0;
    }
    case DRM_NR_MODE_PAGE_FLIP: {
        struct drm_mode_crtc_page_flip *p = a;
        if (p->crtc_id != ID_CRTC) return -ENOENT;
        if (p->flags & ~(uint32_t)(DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_PAGE_FLIP_ASYNC)) return -EINVAL;
        if (!may_set(f)) return -EACCES;
        if (!scanout) return -EINVAL;               /* the CRTC is off */
        struct dfb *fb = fb_get(p->fb_id);
        if (!fb) return -ENOENT;
        if (!fb_fits(fb, scan_x, scan_y)) return -EINVAL;
        scanout = fb;
        sequence++;
        present_all();
        if (p->flags & DRM_MODE_PAGE_FLIP_EVENT) queue_event(f, DRM_EVENT_FLIP_COMPLETE, p->user_data);
        return 0;
    }
    case DRM_NR_MODE_DIRTYFB: {
        struct drm_mode_fb_dirty_cmd *d = a;
        struct dfb *fb = fb_get(d->fb_id);
        if (!fb) return -ENOENT;
        if (fb != scanout) return 0;
        if (!d->num_clips || !d->clips_ptr) { present_all(); return 0; }
        if (d->num_clips > 256) d->num_clips = 256;
        for (uint32_t i = 0; i < d->num_clips; i++) {
            struct drm_clip_rect r;
            if (copy_from_user(&r, (struct drm_clip_rect *)d->clips_ptr + i, sizeof r)) return -EFAULT;
            uint32_t x1 = r.x1 > scan_x ? r.x1 - scan_x : 0, y1 = r.y1 > scan_y ? r.y1 - scan_y : 0;
            uint32_t x2 = r.x2 > scan_x ? r.x2 - scan_x : 0, y2 = r.y2 > scan_y ? r.y2 - scan_y : 0;
            present_part(x1, y1, x2, y2);
        }
        return 0;
    }
    case DRM_NR_MODE_CREATE_DUMB: {
        struct drm_mode_create_dumb *c = a;
        if (c->flags) return -EINVAL;
        struct dfile *d = df_of(f);
        uint32_t h = 0;
        for (uint32_t i = 1; i <= MAX_HANDLES && !h; i++)
            if (!d->handles[i]) h = i;
        if (!h) return -ENOSPC;
        struct dbuf *b = dbuf_new(c->width, c->height, c->bpp);
        if (!b) return c->width && c->height ? -ENOMEM : -EINVAL;
        uint64_t fl = spin_lock_irqsave(&hlock);
        d->handles[h] = b;
        spin_unlock_irqrestore(&hlock, fl);
        c->handle = h;
        c->pitch = b->pitch;
        c->size = b->size;
        return 0;
    }
    case DRM_NR_MODE_MAP_DUMB: {
        struct drm_mode_map_dumb *m = a;
        if (!handle_get(f, m->handle)) return -ENOENT;
        m->offset = (uint64_t)m->handle << 32;      /* mmap(fd, offset) reaches handle's pages */
        return 0;
    }
    case DRM_NR_MODE_DESTROY_DUMB:
    case DRM_NR_GEM_CLOSE: {
        uint32_t h = *(uint32_t *)a;
        struct dbuf *b = handle_get(f, h);
        if (!b) return -ENOENT;
        uint64_t fl = spin_lock_irqsave(&hlock);
        df_of(f)->handles[h] = NULL;
        dbuf_put(b);
        spin_unlock_irqrestore(&hlock, fl);
        return 0;
    }
    case DRM_NR_MODE_GETPLANERESOURCES: {
        struct drm_mode_get_plane_res *p = a;
        static const uint32_t plane = ID_PLANE;
        if (put_ids(p->plane_id_ptr, p->count_planes, &plane, 1)) return -EFAULT;
        p->count_planes = 1;
        return 0;
    }
    case DRM_NR_MODE_GETPLANE: {
        struct drm_mode_get_plane *p = a;
        if (p->plane_id != ID_PLANE) return -ENOENT;
        static const uint32_t fmts[] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888 };
        if (put_ids(p->format_type_ptr, p->count_format_types, fmts, 2)) return -EFAULT;
        p->count_format_types = 2;
        p->crtc_id = scanout ? ID_CRTC : 0;
        p->fb_id = scanout ? scanout->id : 0;
        p->possible_crtcs = 1;
        p->gamma_size = 0;
        return 0;
    }
    case DRM_NR_MODE_SETPLANE: {
        /* The primary plane covering the whole screen is a page flip. */
        struct drm_mode_set_plane *s = a;
        if (s->plane_id != ID_PLANE) return -ENOENT;
        if (!may_set(f)) return -EACCES;
        if (s->fb_id == 0) { crtc_off(); return 0; }
        struct dfb *fb = fb_get(s->fb_id);
        if (!fb) return -ENOENT;
        if (s->crtc_id != ID_CRTC || s->crtc_x || s->crtc_y || s->crtc_w != fbi.width || s->crtc_h != fbi.height ||
            s->src_w >> 16 != fbi.width || s->src_h >> 16 != fbi.height)
            return -EINVAL;
        uint32_t x = s->src_x >> 16, y = s->src_y >> 16;
        if (!fb_fits(fb, x, y)) return -ENOSPC;
        if (!scanout) vt_set_mode(KD_GRAPHICS);
        scanout = fb;
        scan_x = x;
        scan_y = y;
        sequence++;
        present_all();
        return 0;
    }
    case DRM_NR_WAIT_VBLANK: {
        union drm_wait_vblank *w = a;
        uint32_t type = w->request.type;
        uint64_t signal = w->request.signal;
        if (type & DRM_VBLANK_EVENT) {
            queue_event(f, DRM_EVENT_VBLANK, signal);
        }
        uint64_t ns = clock_monotonic_ns();
        w->reply.sequence = sequence;
        w->reply.tval_sec = (int64_t)(ns / 1000000000u);
        w->reply.tval_usec = (int64_t)(ns % 1000000000u / 1000);
        return 0;
    }
    case DRM_NR_PRIME_HANDLE_TO_FD:
    case DRM_NR_PRIME_FD_TO_HANDLE:
    case DRM_NR_MODE_ATOMIC:
        return -EOPNOTSUPP;
    }
    return -EINVAL;
}

/* The argument structs, at most this big; copied in and out by the size
 * the command carries (a program built against older or newer headers
 * sends a shorter or longer one, as on Linux). */
#define ARG_MAX 128

static int64_t drm_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    if ((cmd >> 8 & 0xff) != DRM_IOCTL_TYPE) return -ENOTTY;
    uint32_t nr = cmd & 0xff, size = cmd >> 16 & 0x3fff, dir = cmd >> 30;
    uint8_t buf[ARG_MAX];
    memset(buf, 0, sizeof buf);
    uint32_t n = size < ARG_MAX ? size : ARG_MAX;
    if ((dir & 1) && n && copy_from_user(buf, (void *)arg, n)) return -EFAULT;
    /* nr 0x3a: wait for the next frame, outside the lock */
    if (nr == DRM_NR_WAIT_VBLANK && !(((union drm_wait_vblank *)buf)->request.type & DRM_VBLANK_EVENT))
        msleep(16);
    mutex_lock(&lock);
    int64_t r = drm_ioctl_locked(f, nr, buf);
    mutex_unlock(&lock);
    if (r == 0 && (dir & 2) && n && copy_to_user((void *)arg, buf, n)) return -EFAULT;
    return r;
}

/* ---- the file ---- */

static int drm_open(struct inode *ino, struct file *f)
{
    if (!have_drm || MINOR(ino->rdev) != 0) return -ENODEV;
    struct dfile *d = kzalloc(sizeof *d);
    if (!d) return -ENOMEM;
    wait_queue_init(&d->wq);
    f->priv = d;
    mutex_lock(&lock);
    if (!master) master = f;            /* the first opener is the master, as on Linux */
    mutex_unlock(&lock);
    return 0;
}

static int drm_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct dfile *d = df_of(f);
    mutex_lock(&lock);
    for (int i = 0; i < MAX_FBS; i++)
        if (fbs[i] && fbs[i]->owner == f) rm_fb(fbs[i]);       /* the screen comes back to the console */
    uint64_t fl = spin_lock_irqsave(&hlock);
    for (int h = 1; h <= MAX_HANDLES; h++)
        if (d->handles[h]) dbuf_put(d->handles[h]);
    spin_unlock_irqrestore(&hlock, fl);
    if (master == f) master = NULL;
    mutex_unlock(&lock);
    kfree(d);
    return 0;
}

static int64_t drm_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct dfile *d = df_of(f);
    if (len < sizeof(struct drm_event_vblank)) return -EINVAL;
    for (;;) {
        mutex_lock(&lock);
        if (d->ev_count) break;
        mutex_unlock(&lock);
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        int r = wait_event_interruptible(&d->wq, d->ev_count != 0);
        if (r) return r;
    }
    uint64_t done = 0;
    while (d->ev_count && len - done >= sizeof(struct drm_event_vblank)) {
        struct drm_event_vblank *e = &d->ev[d->ev_head];
        int bad = user ? (copy_to_user((uint8_t *)buf + done, e, sizeof *e) != 0)
                       : (memcpy((uint8_t *)buf + done, e, sizeof *e), 0);
        if (bad) {
            mutex_unlock(&lock);
            return done ? (int64_t)done : -EFAULT;
        }
        done += sizeof *e;
        d->ev_head = (d->ev_head + 1) % MAX_EVENTS;
        d->ev_count--;
    }
    mutex_unlock(&lock);
    return (int64_t)done;
}

static uint32_t drm_poll(struct file *f, struct poll_table *pt)
{
    struct dfile *d = df_of(f);
    poll_wait(pt, &d->wq);
    return d->ev_count ? POLLIN | POLLRDNORM : 0;
}

static int drm_map_page(struct file *f, uint64_t off, bool write, struct map_frame *out)
{
    (void)write;
    uint64_t fl = spin_lock_irqsave(&hlock);
    struct dbuf *b = handle_get(f, (uint32_t)(off >> 32));
    uint64_t pi = (off & 0xffffffffu) / PAGE_SIZE;
    if (!b || pi >= b->npages) {
        spin_unlock_irqrestore(&hlock, fl);
        return -EFAULT;
    }
    out->page = b->pages[pi];
    page_get(out->page);                /* the mapping keeps the page after the buffer goes */
    spin_unlock_irqrestore(&hlock, fl);
    return 0;
}

static const struct file_ops drm_fops = {
    .open = drm_open,
    .release = drm_release,
    .read = drm_read,
    .ioctl = drm_ioctl,
    .poll = drm_poll,
    .map_page = drm_map_page,
};

void drm_init(void)
{
    if (!fbcon_get_info(&fbi) || fbi.bpp != 32 || fbi.width > 8192) return;
    have_drm = true;
    chrdev_register(DRM_MAJOR, "drm", &drm_fops);
    int r = vfs_mkdir_at(vfs_root(), "/dev/dri", 0755);
    if (r && r != -EEXIST) return;
    devfs_add("dri/card0", S_IFCHR | 0666, MKDEV(DRM_MAJOR, 0));
    printk("drm: /dev/dri/card0 %ux%u (모드 설정, 덤 버퍼)\n", fbi.width, fbi.height);
}

/* The screen changed its mode (FBIOPUT_VSCREENINFO through /dev/fb0). */
void drm_screen_changed(void)
{
    if (have_drm) fbcon_get_info(&fbi);
}
