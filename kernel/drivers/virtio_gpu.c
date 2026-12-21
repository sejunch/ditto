/*
 * virtio_gpu.c: the screen on a virtio GPU (QEMU's -device virtio-gpu-pci,
 * a virtual machine's display with no VGA behind it), 2D for now.
 *
 * A virtio GPU has no framebuffer of its own to map.  Ditto gives it one:
 * a contiguous block of ordinary memory, attached as the backing of a 2D
 * resource the size of the first display (or fb=WxH), which is set as that
 * display's scanout.  The console and /dev/fb0 draw into the memory like
 * into any framebuffer; a kernel thread then copies it to the host
 * (TRANSFER_TO_HOST_2D) and shows it (RESOURCE_FLUSH) 60 times a second.
 *
 * The device speaks virtio 1.0 only ("modern"): its registers are found
 * through PCI capabilities (common, notify, ISR, device configuration) in
 * memory BARs, not in the legacy I/O BAR of virtio-blk and virtio-net.
 * Commands go down the control queue one at a time; Ditto waits for the
 * answer by watching the used ring, so no interrupt is needed.
 *
 * The 3D side (virgl, Venus for Vulkan) comes later: this is the start of
 * the graphics driver, and the screen for virtual machines without VGA.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/spinlock.h>
#include <kernel/time.h>
#include <kernel/virtio_gpu.h>
#include <kernel/vmm.h>
#include <lib/string.h>

/* PCI capability for virtio (vendor specific, 0x09) */
#define CAP_COMMON 1
#define CAP_NOTIFY 2
#define CAP_ISR    3
#define CAP_DEVICE 4

/* common configuration */
#define C_DFSELECT 0x00
#define C_DF       0x04
#define C_GFSELECT 0x08
#define C_GF       0x0C
#define C_STATUS   0x14
#define C_QSELECT  0x16
#define C_QSIZE    0x18
#define C_QENABLE  0x1C
#define C_QNOTIFY  0x1E
#define C_QDESC    0x20
#define C_QDRIVER  0x28
#define C_QDEVICE  0x30

#define ST_ACK         1
#define ST_DRIVER      2
#define ST_DRIVER_OK   4
#define ST_FEATURES_OK 8

#define QSIZE 16

/* commands and answers */
#define CMD_GET_DISPLAY_INFO   0x0100
#define CMD_RESOURCE_CREATE_2D 0x0101
#define CMD_SET_SCANOUT        0x0103
#define CMD_RESOURCE_FLUSH     0x0104
#define CMD_TRANSFER_TO_HOST   0x0105
#define CMD_ATTACH_BACKING     0x0106
#define RESP_OK_NODATA         0x1100
#define RESP_OK_DISPLAY_INFO   0x1101

#define FORMAT_B8G8R8X8 2           /* bytes B, G, R, X: 0x00RRGGBB in a little-endian word */

struct hdr {
    uint32_t type, flags;
    uint64_t fence;
    uint32_t ctx;
    uint8_t ring, pad[3];
} __attribute__((packed));

struct rect { uint32_t x, y, w, h; } __attribute__((packed));

struct vdesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
} __attribute__((packed));

#define DESC_NEXT  1
#define DESC_WRITE 2

static struct pci_dev *dev;
static volatile uint8_t *common, *notify, *devcfg;
static uint32_t notify_mult;
static uint16_t notify_off;
static struct vdesc *desc;
static volatile uint16_t *avail, *used;
static uint16_t used_seen;
static uint8_t *cmdbuf;              /* one page: the request at 0, the answer at 2048 */
static paddr_t cmdbuf_pa;
static spinlock_t lock = SPINLOCK_INIT("virtio-gpu");

static struct virtio_gpu_fb fb;
static bool ready;

static int probe(struct pci_dev *d)
{
    if (!dev) dev = d;
    return 0;
}

static struct pci_driver driver = { .name = "virtio-gpu", .vendor = 0x1af4, .device = 0x1050, .probe = probe };

void virtio_gpu_init(void)
{
    pci_register_driver(&driver);
}

static volatile uint8_t *map_cap(uint8_t bar, uint32_t off, uint32_t len)
{
    uint32_t raw = dev->bar[bar];
    if (raw & 1) return NULL;                       /* an I/O BAR: not for modern virtio */
    paddr_t base = raw & ~(paddr_t)0xF;
    if (((raw >> 1) & 3) == 2 && bar < 5) base |= (paddr_t)dev->bar[bar + 1] << 32;
    if (!base) return NULL;
    return ioremap(base + off, len < 4096 ? 4096 : len, PTE_CACHE_UC);
}

static bool find_caps(void)
{
    if (!(pci_read16(dev, 0x06) & (1u << 4))) return false;     /* no capability list */
    uint8_t p = pci_read8(dev, 0x34) & 0xFC;
    for (int n = 0; p && n < 48; n++, p = pci_read8(dev, (uint8_t)(p + 1)) & 0xFC) {
        if (pci_read8(dev, p) != 0x09) continue;
        uint8_t type = pci_read8(dev, (uint8_t)(p + 3)), bar = pci_read8(dev, (uint8_t)(p + 4));
        uint32_t off = pci_read32(dev, (uint8_t)(p + 8)), len = pci_read32(dev, (uint8_t)(p + 12));
        if (bar > 5) continue;
        if (type == CAP_COMMON && !common) common = map_cap(bar, off, len);
        else if (type == CAP_NOTIFY && !notify) {
            notify = map_cap(bar, off, len);
            notify_mult = pci_read32(dev, (uint8_t)(p + 16));
        } else if (type == CAP_DEVICE && !devcfg) devcfg = map_cap(bar, off, len);
    }
    return common && notify;
}

static inline void w8(uint32_t r, uint8_t v) { *(volatile uint8_t *)(common + r) = v; }
static inline void w16(uint32_t r, uint16_t v) { *(volatile uint16_t *)(common + r) = v; }
static inline void w32(uint32_t r, uint32_t v) { *(volatile uint32_t *)(common + r) = v; }
static inline void w64(uint32_t r, uint64_t v) { w32(r, (uint32_t)v); w32(r + 4, (uint32_t)(v >> 32)); }
static inline uint8_t r8(uint32_t r) { return *(volatile uint8_t *)(common + r); }
static inline uint16_t r16(uint32_t r) { return *(volatile uint16_t *)(common + r); }
static inline uint32_t r32(uint32_t r) { return *(volatile uint32_t *)(common + r); }

static bool setup_device(void)
{
    w8(C_STATUS, 0);                                    /* reset */
    for (int i = 0; i < 1000 && r8(C_STATUS); i++) udelay(10);
    w8(C_STATUS, ST_ACK);
    w8(C_STATUS, ST_ACK | ST_DRIVER);
    w32(C_DFSELECT, 1);
    if (!(r32(C_DF) & 1)) return false;                 /* VIRTIO_F_VERSION_1 */
    w32(C_GFSELECT, 0);
    w32(C_GF, 0);                                       /* no virgl, no EDID yet */
    w32(C_GFSELECT, 1);
    w32(C_GF, 1);
    w8(C_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK);
    if (!(r8(C_STATUS) & ST_FEATURES_OK)) return false;

    /* the control queue, 0: descriptors, then the driver ring, then the device ring, in one page */
    w16(C_QSELECT, 0);
    uint16_t qs = r16(C_QSIZE);
    if (!qs) return false;
    if (qs > QSIZE) w16(C_QSIZE, QSIZE);
    struct page *pg = alloc_pages(0, GFP_ZERO | GFP_DMA32), *cb = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!pg || !cb) return false;
    uint8_t *q = page_address(pg);
    paddr_t qpa = page_to_phys(pg);
    desc = (struct vdesc *)q;
    avail = (volatile uint16_t *)(q + 16 * QSIZE);
    used = (volatile uint16_t *)(q + 2048);
    w64(C_QDESC, qpa);
    w64(C_QDRIVER, qpa + 16 * QSIZE);
    w64(C_QDEVICE, qpa + 2048);
    notify_off = r16(C_QNOTIFY);
    w16(C_QENABLE, 1);
    cmdbuf = page_address(cb);
    cmdbuf_pa = page_to_phys(cb);
    w8(C_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK);
    return true;
}

/* Send the request in cmdbuf (len bytes) and wait for the answer at cmdbuf + 2048. */
static uint32_t command(uint32_t len, uint32_t resp_len)
{
    uint16_t qs = r16(C_QSIZE);
    desc[0] = (struct vdesc){ cmdbuf_pa, len, DESC_NEXT, 1 };
    desc[1] = (struct vdesc){ cmdbuf_pa + 2048, resp_len, DESC_WRITE, 0 };
    uint16_t idx = avail[1];
    avail[2 + idx % qs] = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    avail[1] = (uint16_t)(idx + 1);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *(volatile uint16_t *)(notify + (uint32_t)notify_off * notify_mult) = 0;
    for (int i = 0; i < 2000000; i++) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (used[1] != used_seen) break;
        if (i > 1000) udelay(1);
    }
    if (used[1] == used_seen) return 0;
    used_seen = used[1];
    return ((struct hdr *)(cmdbuf + 2048))->type;
}

static struct hdr *req(uint32_t type, size_t size)
{
    memset(cmdbuf, 0, 4096);
    struct hdr *h = (struct hdr *)cmdbuf;
    h->type = type;
    (void)size;
    return h;
}

static bool cmd_simple(uint32_t type, const void *body, size_t len)
{
    req(type, sizeof(struct hdr) + len);
    memcpy(cmdbuf + sizeof(struct hdr), body, len);
    return command((uint32_t)(sizeof(struct hdr) + len), sizeof(struct hdr)) == RESP_OK_NODATA;
}

static void present_all(void)
{
    struct { struct rect r; uint64_t off; uint32_t res, pad; } __attribute__((packed)) t =
        { { 0, 0, fb.width, fb.height }, 0, 1, 0 };
    struct { struct rect r; uint32_t res, pad; } __attribute__((packed)) f = { { 0, 0, fb.width, fb.height }, 1, 0 };
    uint64_t fl = spin_lock_irqsave(&lock);
    cmd_simple(CMD_TRANSFER_TO_HOST, &t, sizeof t);
    cmd_simple(CMD_RESOURCE_FLUSH, &f, sizeof f);
    spin_unlock_irqrestore(&lock, fl);
}

/* What is in the memory goes to the host screen 60 times a second. */
static void flusher(void *arg)
{
    (void)arg;
    for (;;) {
        present_all();
        msleep(16);
    }
}

bool virtio_gpu_framebuffer(struct virtio_gpu_fb *out)
{
    if (ready) { *out = fb; return true; }
    if (!dev) return false;
    pci_enable(dev);
    if (!find_caps() || !setup_device()) {
        printk("virtio-gpu: 장치를 켜지 못했습니다\n");
        return false;
    }
    /* the first display's size, unless fb=WxH says otherwise */
    req(CMD_GET_DISPLAY_INFO, sizeof(struct hdr));
    uint32_t w = 1024, h = 768;
    if (command(sizeof(struct hdr), sizeof(struct hdr) + 16 * 24) == RESP_OK_DISPLAY_INFO) {
        const uint32_t *pm = (const uint32_t *)(cmdbuf + 2048 + sizeof(struct hdr));
        if (pm[4] && pm[2] >= 320 && pm[3] >= 200) { w = pm[2]; h = pm[3]; }   /* rect x,y,w,h, enabled */
    }
    const char *m = boot_cmdline_get("fb");
    if (m && m[0] >= '0' && m[0] <= '9') {
        uint32_t a = 0, b = 0;
        while (*m >= '0' && *m <= '9') a = a * 10 + (uint32_t)(*m++ - '0');
        if (*m++ == 'x') {
            while (*m >= '0' && *m <= '9') b = b * 10 + (uint32_t)(*m++ - '0');
            if (a >= 320 && a <= 4096 && b >= 200 && b <= 4096) { w = a; h = b; }
        }
    }
    if (w > 2560) w = 2560;
    if (h > 1600) h = 1600;
    uint64_t size = (uint64_t)w * h * 4;
    unsigned order = 0;
    while ((4096ull << order) < size) order++;
    struct page *pg = alloc_pages(order, GFP_ZERO);
    if (!pg) {
        printk("virtio-gpu: 화면 메모리 %llu KiB를 한 덩어리로 얻지 못했습니다\n", (unsigned long long)(size / 1024));
        return false;
    }
    fb.width = w;
    fb.height = h;
    fb.pitch = w * 4;
    fb.phys = page_to_phys(pg);
    fb.vram = page_address(pg);

    struct { uint32_t res, format, w, h; } __attribute__((packed)) c = { 1, FORMAT_B8G8R8X8, w, h };
    struct { uint32_t res, n; uint64_t addr; uint32_t len, pad; } __attribute__((packed)) a =
        { 1, 1, fb.phys, (uint32_t)size, 0 };
    struct { struct rect r; uint32_t scanout, res; } __attribute__((packed)) s = { { 0, 0, w, h }, 0, 1 };
    if (!cmd_simple(CMD_RESOURCE_CREATE_2D, &c, sizeof c) || !cmd_simple(CMD_ATTACH_BACKING, &a, sizeof a) ||
        !cmd_simple(CMD_SET_SCANOUT, &s, sizeof s)) {
        printk("virtio-gpu: 화면을 설정하지 못했습니다\n");
        return false;
    }
    ready = true;
    present_all();
    kthread_run(flusher, NULL, "virtio-gpu");
    printk("virtio-gpu: %04x:%04x, 화면 %ux%u (2D, 메모리에서 초당 60번 보냄)\n", dev->vendor, dev->device, w, h);
    *out = fb;
    return true;
}
