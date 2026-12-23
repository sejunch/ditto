/*
 * fbcon.c: the screen as pixels, with a font that has Hangul.
 *
 * The VGA text screen knows 256 glyphs and no Hangul.  As soon as the
 * root file system is up, the kernel looks for a linear framebuffer and
 * the console font (/usr/share/fonts/ditto-16.font, see
 * <uapi/ditto/font.h>), and moves the console onto it: same terminal,
 * same contents (the kernel log is drawn again), but every character
 * Korean text needs, at 8x16 pixels a cell and 16x16 for a syllable.
 *
 * Where the framebuffer comes from:
 *   - the boot loader: Ditto's own, which sets a VESA mode (boot/loader.S),
 *     or GRUB when asked for a graphics mode; 24 or 32 bits a pixel, or
 *   - the Bochs/QEMU "std" VGA (PCI 1234:1111, also VirtualBox's 80ee:beef),
 *     which the kernel switches into a mode itself through its VBE
 *     registers (ports 0x1CE/0x1CF).  This is what QEMU gives by default.
 *
 * Drawing goes to a copy of the picture in memory first and then to the
 * framebuffer, because reading video memory back (to scroll) is slow on
 * real hardware.  The cursor is drawn on the framebuffer only.
 *
 * Boot options:  fb=off   stay in text mode
 *                fb=WxH   mode to ask the std VGA for (default 1024x768)
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/fbcon.h>
#include <kernel/errno.h>
#include <kernel/virtio_gpu.h>
#include <kernel/multiboot.h>
#include <kernel/pci.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/term.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>
#include <arch/io.h>
#include <lib/string.h>
#include <uapi/ditto/font.h>

#define FONT_PATH "/usr/share/fonts/ditto-16.font"
#define CELL_W 8
#define CELL_H 16

struct fb {
    uint8_t *vram;              /* the framebuffer, write-combining */
    uint32_t *shadow;           /* the same picture, 32 bits a pixel */
    uint32_t width, height, pitch, bpp;
    uint8_t rpos, gpos, bpos;
    uint32_t xoff, yoff;        /* where the text area starts */
    uint64_t phys;              /* physical address of vram */
    bool ram;                   /* vram is ordinary memory (virtio-gpu) */
};

static struct fb fb;
static bool fb_ready;
/* A program owns the picture (KD_GRAPHICS): the console keeps drawing
 * into the shadow copy only, and shows it again when the mode goes back
 * to text.  Changed with the console lock held. */
static volatile bool gfx;

/* ---- the font ---- */

static struct {
    const struct dfont_header *h;
    const struct dfont_range *ranges;
    const uint8_t *data;
    uint32_t nranges;
    int ascii_range;            /* the range holding ' '..'~', or -1 */
} font;

static bool font_load(void)
{
    struct file *f;
    int r = vfs_open(FONT_PATH, O_RDONLY, 0, &f);
    if (r < 0) return false;
    uint64_t size = f->inode->size;
    uint8_t *buf = size >= sizeof(struct dfont_header) && size < (16u << 20) ? vmalloc(size) : NULL;
    bool ok = buf && vfs_pread(f, buf, size, 0, false) == (int64_t)size;
    file_put(f);
    const struct dfont_header *h = (const void *)buf;
    if (ok) {
        uint64_t need = sizeof *h + (uint64_t)h->nranges * sizeof(struct dfont_range);
        ok = !memcmp(h->magic, DFONT_MAGIC, 8) && h->version == DFONT_VERSION &&
             h->height == CELL_H && h->nranges > 0 && need <= size &&
             need + h->data_size <= size;
    }
    if (ok) {
        const struct dfont_range *rg = (const void *)(h + 1);
        for (uint32_t i = 0; i < h->nranges && ok; i++) {
            uint32_t gb = CELL_H * (rg[i].width / 8);
            ok = (rg[i].width == 8 || rg[i].width == 16) &&
                 (uint64_t)rg[i].offset + (uint64_t)rg[i].count * gb <= h->data_size &&
                 (i == 0 || rg[i].first >= rg[i - 1].first + rg[i - 1].count);
        }
    }
    if (!ok) {
        printk("fbcon: %s를 읽을 수 없거나 형식이 맞지 않습니다\n", FONT_PATH);
        if (buf) vfree(buf);
        return false;
    }
    font.h = h;
    font.ranges = (const void *)(h + 1);
    font.nranges = h->nranges;
    font.data = (const uint8_t *)(font.ranges + h->nranges);
    font.ascii_range = -1;
    for (uint32_t i = 0; i < font.nranges; i++)
        if (font.ranges[i].first <= ' ' && font.ranges[i].first + font.ranges[i].count > '~')
            font.ascii_range = (int)i;
    return true;
}

/* The glyph for cp and its width (8 or 16), or NULL. */
static const uint8_t *glyph(uint32_t cp, int *width)
{
    const struct dfont_range *r = NULL;
    if (font.ascii_range >= 0 && cp >= ' ' && cp <= '~') {
        r = &font.ranges[font.ascii_range];
    } else {
        uint32_t lo = 0, hi = font.nranges;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const struct dfont_range *m = &font.ranges[mid];
            if (cp < m->first) hi = mid;
            else if (cp >= m->first + m->count) lo = mid + 1;
            else { r = m; break; }
        }
        if (!r) return NULL;
    }
    *width = (int)r->width;
    return font.data + r->offset + (cp - r->first) * (CELL_H * (r->width / 8));
}

/* ---- pixels ---- */

/* The 16 colours, as 0xRRGGBB: a calm palette that reads well on black. */
static const uint32_t palette[16] = {
    0x101418, 0xd2504b, 0x5fae5f, 0xd7a84a, 0x4a86c8, 0xa86cc4, 0x44a8b0, 0xc8ccd0,
    0x5c6670, 0xff7a70, 0x8fd88a, 0xffd36e, 0x7cb4ff, 0xd29af0, 0x7ad8de, 0xffffff,
};

static uint32_t native(uint32_t rgb)
{
    return ((rgb >> 16) & 0xff) << fb.rpos | ((rgb >> 8) & 0xff) << fb.gpos | (rgb & 0xff) << fb.bpos;
}

/* Copy rows [y0, y1) of the picture, columns [x0, x1), to the framebuffer. */
static void flush(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    if (gfx) return;
    for (uint32_t y = y0; y < y1; y++) {
        const uint32_t *src = fb.shadow + (uint64_t)y * fb.width;
        uint8_t *dst = fb.vram + (uint64_t)y * fb.pitch;
        if (fb.bpp == 32) {
            memcpy(dst + x0 * 4, src + x0, (x1 - x0) * 4);
        } else {
            for (uint32_t x = x0; x < x1; x++) {
                uint32_t v = src[x];
                dst[x * 3] = (uint8_t)v;
                dst[x * 3 + 1] = (uint8_t)(v >> 8);
                dst[x * 3 + 2] = (uint8_t)(v >> 16);
            }
        }
    }
}

static void fb_put(struct screen *s, int cx, int cy, uint32_t ch, struct cell_attr a, int width)
{
    (void)s;
    uint32_t fg = native(palette[a.fg & 15]), bg = native(palette[a.bg & 15]);
    uint32_t px = fb.xoff + (uint32_t)cx * CELL_W, py = fb.yoff + (uint32_t)cy * CELL_H;
    uint32_t pw = (uint32_t)width * CELL_W;
    int gw = 0;
    const uint8_t *g = ch == ' ' ? NULL : glyph(ch, &gw);
    if (!g && ch != ' ') g = glyph(0xFFFD, &gw);
    /* A narrow glyph in a wide cell is centred; a wide glyph in a narrow
     * cell shows its left half. */
    uint32_t gx = gw && (uint32_t)gw < pw ? (pw - (uint32_t)gw) / 2 : 0;
    for (uint32_t y = 0; y < CELL_H; y++) {
        uint32_t *row = fb.shadow + (uint64_t)(py + y) * fb.width + px;
        uint32_t bits = 0;
        if (g) bits = gw == 16 ? (uint32_t)g[y * 2] << 8 | g[y * 2 + 1] : g[y];
        for (uint32_t x = 0; x < pw; x++) {
            bool on = false;
            if (g && x >= gx && x - gx < (uint32_t)gw) on = (bits >> (gw - 1 - (x - gx))) & 1;
            row[x] = on ? fg : bg;
        }
    }
    flush(px, py, px + pw, py + CELL_H);
}

static void fb_move_rows(struct screen *s, int dst, int src, int n)
{
    (void)s;
    uint32_t w = fb.width;
    uint32_t *d = fb.shadow + (uint64_t)(fb.yoff + (uint32_t)dst * CELL_H) * w;
    uint32_t *sp = fb.shadow + (uint64_t)(fb.yoff + (uint32_t)src * CELL_H) * w;
    memmove(d, sp, (uint64_t)n * CELL_H * w * 4);
    uint32_t y0 = fb.yoff + (uint32_t)dst * CELL_H;
    flush(0, y0, fb.width, y0 + (uint32_t)n * CELL_H);
}

static int cur_x = -1, cur_y, cur_w;
static struct screen fb_screen;

static void fb_cursor(struct screen *s, int x, int y, bool visible, int width)
{
    if (cur_x >= 0) {       /* take the old one away */
        uint32_t px = fb.xoff + (uint32_t)cur_x * CELL_W, py = fb.yoff + (uint32_t)cur_y * CELL_H;
        flush(px, py + CELL_H / 2, px + (uint32_t)cur_w * CELL_W, py + CELL_H);
        cur_x = -1;
    }
    if (!visible) return;
    cur_x = x;
    cur_y = y;
    cur_w = width;
    if (gfx) return;
    uint32_t px = fb.xoff + (uint32_t)x * CELL_W, py = fb.yoff + (uint32_t)y * CELL_H;
    uint32_t c = native(palette[7]);
    uint32_t h = s->cursor_tall ? CELL_H / 2 : 2;
    for (uint32_t yy = py + CELL_H - h; yy < py + CELL_H; yy++) {
        uint8_t *row = fb.vram + (uint64_t)yy * fb.pitch;
        for (uint32_t xx = px; xx < px + (uint32_t)width * CELL_W; xx++) {
            if (fb.bpp == 32) {
                ((uint32_t *)row)[xx] = c;
            } else {
                row[xx * 3] = (uint8_t)c;
                row[xx * 3 + 1] = (uint8_t)(c >> 8);
                row[xx * 3 + 2] = (uint8_t)(c >> 16);
            }
        }
    }
}

bool fbcon_get_info(struct fbcon_info *out)
{
    if (!fb_ready) return false;
    out->phys = fb.phys;
    out->vram = fb.vram;
    out->width = fb.width;
    out->height = fb.height;
    out->pitch = fb.pitch;
    out->bpp = fb.bpp;
    out->rpos = fb.rpos;
    out->gpos = fb.gpos;
    out->bpos = fb.bpos;
    out->ram = fb.ram;
    return true;
}

void fbcon_set_graphics(bool on)
{
    if (!fb_ready || gfx == on) return;
    if (on) {
        gfx = true;
        return;
    }
    gfx = false;
    flush(0, 0, fb.width, fb.height);
    if (cur_x >= 0) {
        int x = cur_x, y = cur_y, w = cur_w;
        cur_x = -1;
        fb_cursor(&fb_screen, x, y, true, w);
    }
}

static struct screen fb_screen = {
    .put = fb_put,
    .move_rows = fb_move_rows,
    .cursor = fb_cursor,
};

/* ---- finding a framebuffer ---- */

#define VBE_INDEX 0x01CE
#define VBE_DATA  0x01CF
enum { VBE_ID, VBE_XRES, VBE_YRES, VBE_BPP, VBE_ENABLE, VBE_BANK, VBE_VIRT_W, VBE_VIRT_H, VBE_X_OFF, VBE_Y_OFF, VBE_VRAM_64K };
#define VBE_ENABLED 0x01
#define VBE_LFB     0x40

static void vbe_write(uint16_t reg, uint16_t v)
{
    outw(VBE_INDEX, reg);
    outw(VBE_DATA, v);
}

static uint16_t vbe_read(uint16_t reg)
{
    outw(VBE_INDEX, reg);
    return inw(VBE_DATA);
}

static struct pci_dev *std_vga;
static bool fb_std;                 /* the mode is ours to change (std VGA) */
static uint64_t std_vram;           /* its video memory, bytes */

static int std_vga_probe(struct pci_dev *d)
{
    if (!std_vga) std_vga = d;
    return 0;
}

static struct pci_driver bochs_driver = { .name = "bochs-vga", .vendor = 0x1234, .device = 0x1111,
                                          .probe = std_vga_probe };
static struct pci_driver vbox_driver = { .name = "vbox-vga", .vendor = 0x80ee, .device = 0xbeef,
                                         .probe = std_vga_probe };

static void parse_mode(uint32_t *w, uint32_t *h)
{
    const char *m = boot_cmdline_get("fb");
    if (!m || m[0] < '0' || m[0] > '9') return;
    uint32_t a = 0, b = 0;
    while (*m >= '0' && *m <= '9') a = a * 10 + (uint32_t)(*m++ - '0');
    if (*m++ != 'x') return;
    while (*m >= '0' && *m <= '9') b = b * 10 + (uint32_t)(*m++ - '0');
    if (a >= 320 && a <= 4096 && b >= 200 && b <= 4096) { *w = a; *h = b; }
}

static bool std_vga_mode(void)
{
    if (!std_vga) return false;
    uint16_t id = vbe_read(VBE_ID);
    if (id < 0xB0C2 || id > 0xB0CF) return false;       /* 32 bpp needs version 2 */
    uint32_t w = 1024, h = 768;
    parse_mode(&w, &h);
    pci_enable(std_vga);
    paddr_t lfb = std_vga->bar[0] & ~(paddr_t)0xF;
    if (!lfb) return false;
    vbe_write(VBE_ENABLE, 0);
    vbe_write(VBE_XRES, (uint16_t)w);
    vbe_write(VBE_YRES, (uint16_t)h);
    vbe_write(VBE_BPP, 32);
    vbe_write(VBE_VIRT_W, (uint16_t)w);
    vbe_write(VBE_ENABLE, VBE_ENABLED | VBE_LFB);
    if (vbe_read(VBE_XRES) != w || vbe_read(VBE_YRES) != h) return false;
    fb.width = w;
    fb.height = h;
    fb.pitch = w * 4;
    fb.bpp = 32;
    fb.rpos = 16;
    fb.gpos = 8;
    fb.bpos = 0;
    fb.phys = lfb;
    /* All of video memory is mapped, so a bigger mode needs no new mapping. */
    std_vram = (uint64_t)vbe_read(VBE_VRAM_64K) * 65536;
    if (std_vram < (uint64_t)fb.pitch * h) std_vram = (uint64_t)fb.pitch * h;
    fb.vram = ioremap(lfb, std_vram, PTE_CACHE_WC);
    fb_std = fb.vram != NULL;
    return fb.vram != NULL;
}

/* A virtio GPU (a virtual machine with no VGA): a framebuffer in memory it shows. */
static bool virtio_fb(void)
{
    struct virtio_gpu_fb v;
    if (!virtio_gpu_framebuffer(&v)) return false;
    fb.width = v.width;
    fb.height = v.height;
    fb.pitch = v.pitch;
    fb.bpp = 32;
    fb.rpos = 16;
    fb.gpos = 8;
    fb.bpos = 0;
    fb.phys = v.phys;
    fb.vram = v.vram;
    fb.ram = true;
    return true;
}

static bool boot_fb(void)
{
    if (!boot_info.has_fb) return false;
    fb.width = boot_info.fb_width;
    fb.height = boot_info.fb_height;
    fb.pitch = boot_info.fb_pitch;
    fb.bpp = boot_info.fb_bpp;
    fb.rpos = boot_info.fb_red_pos;
    fb.gpos = boot_info.fb_green_pos;
    fb.bpos = boot_info.fb_blue_pos;
    fb.phys = boot_info.fb_addr;
    fb.vram = ioremap(boot_info.fb_addr, (uint64_t)fb.pitch * fb.height, PTE_CACHE_WC);
    return fb.vram != NULL;
}

struct screen *fbcon_init(void)
{
    const char *opt = boot_cmdline_get("fb");
    if (opt && !strncmp(opt, "off", 3)) return NULL;
    pci_register_driver(&bochs_driver);
    pci_register_driver(&vbox_driver);
    if (!font_load()) return NULL;
    const char *from = strcmp(boot_info.loader, "Ditto UEFI") ? "부트 로더 VESA" : "UEFI GOP";
    if (!boot_fb()) {
        from = "표준 VGA";
        if (!std_vga_mode() && (from = "virtio-gpu", !virtio_fb())) {
            printk("fbcon: 그래픽 화면을 찾지 못해 글자 화면을 그대로 씁니다\n");
            return NULL;
        }
    }
    int cols = (int)(fb.width / CELL_W), rows = (int)(fb.height / CELL_H);
    if (cols > FBCON_MAX_COLS) cols = FBCON_MAX_COLS;
    if (rows > FBCON_MAX_ROWS) rows = FBCON_MAX_ROWS;
    fb.xoff = (fb.width - (uint32_t)cols * CELL_W) / 2;
    fb.yoff = (fb.height - (uint32_t)rows * CELL_H) / 2;
    fb.shadow = vmalloc((uint64_t)fb.width * fb.height * 4);
    if (!fb.shadow) return NULL;
    uint32_t bg = native(palette[0]);
    for (uint64_t i = 0; i < (uint64_t)fb.width * fb.height; i++) fb.shadow[i] = bg;
    flush(0, 0, fb.width, fb.height);
    fb_screen.cols = cols;
    fb_screen.rows = rows;
    fb_ready = true;
    printk("fbcon: %ux%u, %u비트 (%s), 글자 %dx%d칸, 글꼴 %u구간\n", fb.width, fb.height, fb.bpp,
           from, cols, rows, font.nranges);
    return &fb_screen;
}

/* ---- changing the mode ---- */

/* The modes offered on the std VGA, those that fit its memory. */
static const uint16_t std_modes[][2] = {
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 720 }, { 1280, 800 },
    { 1280, 1024 }, { 1360, 768 }, { 1440, 900 }, { 1600, 900 }, { 1600, 1200 }, { 1680, 1050 },
    { 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 }, { 2560, 1600 },
};

int fbcon_modes(uint32_t (*out)[2], int max)
{
    int n = 0;
    if (!fb_ready) return 0;
    if (!fb_std) {                              /* the loader's or a virtio GPU's: just that one */
        if (max > 0) { out[0][0] = fb.width; out[0][1] = fb.height; n = 1; }
        return n;
    }
    for (unsigned i = 0; i < sizeof std_modes / sizeof std_modes[0] && n < max; i++) {
        if ((uint64_t)std_modes[i][0] * std_modes[i][1] * 4 > std_vram) continue;
        out[n][0] = std_modes[i][0];
        out[n][1] = std_modes[i][1];
        n++;
    }
    return n;
}

struct mode_arg { uint32_t w, h; uint32_t *shadow, *old; bool ok; };

static void set_mode_locked(void *p)
{
    struct mode_arg *a = p;
    vbe_write(VBE_ENABLE, 0);
    vbe_write(VBE_XRES, (uint16_t)a->w);
    vbe_write(VBE_YRES, (uint16_t)a->h);
    vbe_write(VBE_BPP, 32);
    vbe_write(VBE_VIRT_W, (uint16_t)a->w);
    vbe_write(VBE_ENABLE, VBE_ENABLED | VBE_LFB);
    a->ok = vbe_read(VBE_XRES) == a->w && vbe_read(VBE_YRES) == a->h;
    if (!a->ok) {                               /* the card said no: the old mode again */
        vbe_write(VBE_ENABLE, 0);
        vbe_write(VBE_XRES, (uint16_t)fb.width);
        vbe_write(VBE_YRES, (uint16_t)fb.height);
        vbe_write(VBE_BPP, 32);
        vbe_write(VBE_VIRT_W, (uint16_t)fb.width);
        vbe_write(VBE_ENABLE, VBE_ENABLED | VBE_LFB);
        a->old = a->shadow;
        return;
    }
    a->old = fb.shadow;
    fb.shadow = a->shadow;
    fb.width = a->w;
    fb.height = a->h;
    fb.pitch = a->w * 4;
    uint32_t bg = native(palette[0]);
    for (uint64_t i = 0; i < (uint64_t)fb.width * fb.height; i++) fb.shadow[i] = bg;
    int cols = (int)(fb.width / CELL_W), rows = (int)(fb.height / CELL_H);
    if (cols > FBCON_MAX_COLS) cols = FBCON_MAX_COLS;
    if (rows > FBCON_MAX_ROWS) rows = FBCON_MAX_ROWS;
    fb.xoff = (fb.width - (uint32_t)cols * CELL_W) / 2;
    fb.yoff = (fb.height - (uint32_t)rows * CELL_H) / 2;
    fb_screen.cols = cols;
    fb_screen.rows = rows;
    cur_x = -1;
}

int fbcon_set_mode(uint32_t w, uint32_t h)
{
    if (!fb_ready) return -ENODEV;
    if (w == fb.width && h == fb.height) return 0;
    if (!fb_std) return -EINVAL;
    bool offered = false;
    for (unsigned i = 0; i < sizeof std_modes / sizeof std_modes[0]; i++)
        offered |= std_modes[i][0] == w && std_modes[i][1] == h;
    if (!offered || (uint64_t)w * h * 4 > std_vram) return -EINVAL;
    struct mode_arg a = { w, h, vmalloc((uint64_t)w * h * 4), NULL, false };
    if (!a.shadow) return -ENOMEM;
    console_run_locked(set_mode_locked, &a);
    vfree(a.old);
    if (!a.ok) return -EINVAL;
    /* The text area is a new size: the console starts again on it, with
     * the kernel log drawn anew (it shows when the screen is text again). */
    vt_switch_screen(&fb_screen);
    printk("fbcon: 화면 %ux%u\n", w, h);
    return 0;
}
