/*
 * fbdev.c: /dev/fb0, the screen as a Linux framebuffer device.
 *
 * A program opens /dev/fb0, asks its shape (FBIOGET_VSCREENINFO,
 * FBIOGET_FSCREENINFO), maps it with mmap(MAP_SHARED) and draws by
 * writing pixels; read() and write() at a file position work too.  The
 * mapping points straight at video memory, write-combining, so drawing
 * costs what it costs on Linux.
 *
 * The text console draws on the same pixels.  A graphics program tells it
 * to stop with ioctl(tty, KDSETMODE, KD_GRAPHICS); when the last
 * /dev/fb0 is closed (also when the program dies) the console comes back
 * by itself, so a crashed program never leaves the screen dead.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/fbcon.h>
#include <kernel/printk.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <arch/paging.h>
#include <lib/string.h>
#include <uapi/linux/fb.h>
#include <uapi/linux/kd.h>

#define FB_MAJOR 29

static struct fbcon_info fbi;
static bool have_fb;
static int opens;               /* open files of /dev/fb0 */
static spinlock_t open_lock = SPINLOCK_INIT("fb0 opens");

static uint64_t fb_size(void) { return (uint64_t)fbi.pitch * fbi.height; }

static int fb_open(struct inode *ino, struct file *f)
{
    if (!have_fb || MINOR(ino->rdev) != 0) return -ENODEV;
    uint64_t fl = spin_lock_irqsave(&open_lock);
    opens++;
    spin_unlock_irqrestore(&open_lock, fl);
    return 0;
}

static int fb_release(struct inode *ino, struct file *f)
{
    uint64_t fl = spin_lock_irqsave(&open_lock);
    bool last = --opens == 0;
    spin_unlock_irqrestore(&open_lock, fl);
    if (last && (vt_get_mode() == KD_GRAPHICS || vt_keyboard_raw())) vt_reset_console();
    return 0;
}

static int64_t fb_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    uint64_t size = fb_size();
    if (*pos >= size) return 0;
    if (len > size - *pos) len = size - *pos;
    if (user) {
        if (copy_to_user(buf, fbi.vram + *pos, len)) return -EFAULT;
    } else {
        memcpy(buf, fbi.vram + *pos, len);
    }
    *pos += len;
    return (int64_t)len;
}

static int64_t fb_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    uint64_t size = fb_size();
    if (*pos >= size) return len ? -ENOSPC : 0;
    if (len > size - *pos) len = size - *pos;
    if (user) {
        if (copy_from_user(fbi.vram + *pos, buf, len)) return -EFAULT;
    } else {
        memcpy(fbi.vram + *pos, buf, len);
    }
    *pos += len;
    return (int64_t)len;
}

static int64_t fb_lseek(struct file *f, int64_t off, int whence)
{
    int64_t base;
    switch (whence) {
    case 0: base = 0; break;
    case 1: base = (int64_t)f->pos; break;
    case 2: base = (int64_t)fb_size(); break;
    default: return -EINVAL;
    }
    if (base + off < 0) return -EINVAL;
    f->pos = (uint64_t)(base + off);
    return (int64_t)f->pos;
}

static void fill_var(struct fb_var_screeninfo *v)
{
    memset(v, 0, sizeof *v);
    v->xres = v->xres_virtual = fbi.width;
    v->yres = v->yres_virtual = fbi.height;
    v->bits_per_pixel = fbi.bpp;
    v->red = (struct fb_bitfield){ fbi.rpos, 8, 0 };
    v->green = (struct fb_bitfield){ fbi.gpos, 8, 0 };
    v->blue = (struct fb_bitfield){ fbi.bpos, 8, 0 };
    v->height = v->width = (uint32_t)-1;
    /* A 60 Hz mode's timings, which some programs divide by. */
    v->pixclock = 1000000000u / (fbi.width * fbi.height / 1000 * 60 + 1);
    v->vmode = 0;
}

static int64_t fb_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    void *u = (void *)arg;
    switch (cmd) {
    case FBIOGET_VSCREENINFO: {
        struct fb_var_screeninfo v;
        fill_var(&v);
        return copy_to_user(u, &v, sizeof v) ? -EFAULT : 0;
    }
    case FBIOPUT_VSCREENINFO: {
        /* Another size is a mode switch, where the screen can (fbcon.c: the
         * std VGA, the sizes in /proc/ditto/fb_modes); anything else is
         * answered with the mode there is (as drivers that cannot switch do).
         * A program that has the screen mapped maps it again after. */
        struct fb_var_screeninfo want, v;
        if (copy_from_user(&want, u, sizeof want)) return -EFAULT;
        fill_var(&v);
        if ((want.xres != v.xres || want.yres != v.yres) && want.bits_per_pixel == v.bits_per_pixel &&
            fbcon_set_mode(want.xres, want.yres) == 0) {
            fbcon_get_info(&fbi);
            drm_screen_changed();
            fill_var(&v);
        }
        if (want.xres != v.xres || want.yres != v.yres || want.bits_per_pixel != v.bits_per_pixel) {
            if (copy_to_user(u, &v, sizeof v)) return -EFAULT;
            return -EINVAL;
        }
        return copy_to_user(u, &v, sizeof v) ? -EFAULT : 0;
    }
    case FBIOGET_FSCREENINFO: {
        struct fb_fix_screeninfo x;
        memset(&x, 0, sizeof x);
        memcpy(x.id, "ditto-fb", 9);
        x.smem_start = fbi.phys;
        x.smem_len = (uint32_t)fb_size();
        x.type = FB_TYPE_PACKED_PIXELS;
        x.visual = FB_VISUAL_TRUECOLOR;
        x.line_length = fbi.pitch;
        return copy_to_user(u, &x, sizeof x) ? -EFAULT : 0;
    }
    case FBIOPAN_DISPLAY: {
        struct fb_var_screeninfo v;
        if (copy_from_user(&v, u, sizeof v)) return -EFAULT;
        return v.xoffset == 0 && v.yoffset == 0 ? 0 : -EINVAL;
    }
    case FBIOBLANK:
        return arg <= FB_BLANK_POWERDOWN ? 0 : -EINVAL;
    case FBIO_WAITFORVSYNC:
        return 0;
    }
    return -ENOTTY;
}

static int fb_map_page(struct file *f, uint64_t off, bool write, struct map_frame *out)
{
    if (off >= ALIGN_UP(fb_size(), PAGE_SIZE)) return -EFAULT;
    out->page = NULL;
    out->phys = fbi.phys + off;
    out->cache = fbi.ram ? PTE_CACHE_WB : PTE_CACHE_WC;
    return 0;
}

static const struct file_ops fb_fops = {
    .open = fb_open,
    .release = fb_release,
    .read = fb_read,
    .write = fb_write,
    .lseek = fb_lseek,
    .ioctl = fb_ioctl,
    .map_page = fb_map_page,
};

void fbdev_init(void)
{
    if (!fbcon_get_info(&fbi)) return;
    if (fbi.phys & (PAGE_SIZE - 1)) return;     /* cannot map it page by page */
    have_fb = true;
    chrdev_register(FB_MAJOR, "fb", &fb_fops);
    devfs_add("fb0", S_IFCHR | 0660, MKDEV(FB_MAJOR, 0));
    devfs_set_owner("fb0", 0660, GID_VIDEO);
    printk("fbdev: /dev/fb0 %ux%u, %u비트, 한 줄 %u바이트\n", fbi.width, fbi.height, fbi.bpp, fbi.pitch);
}
