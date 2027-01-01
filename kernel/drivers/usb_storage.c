/*
 * usb_storage.c: USB memory sticks, card readers and external disks.
 *
 * Nearly all of them speak the bulk-only transport: a 31-byte command
 * block wrapper (CBW) holding a SCSI command goes out on the bulk OUT
 * endpoint, the data follows on bulk IN or OUT, and a 13-byte status
 * wrapper (CSW) comes back.  The SCSI commands are the ones every disk
 * knows: INQUIRY, TEST UNIT READY, READ CAPACITY, READ(10)/(16),
 * WRITE(10)/(16), SYNCHRONIZE CACHE, and REQUEST SENSE after a failure.
 *
 * Each logical unit with a medium becomes a disk named like a SATA disk,
 * /dev/sdb, with its partitions.  Units of 512 or 4096-byte blocks work
 * (a 4K unit is read and written in whole blocks, partial ones read
 * first, as for NVMe).  A unit that is unplugged keeps its name; reads
 * and writes then fail with ENODEV.  The transport's reset recovery (a
 * class reset and clearing both endpoints) follows any phase error.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <kernel/block.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/pmm.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/usb.h>
#include <kernel/wait.h>
#include <lib/format.h>
#include <lib/string.h>

#define CBW_SIG 0x43425355
#define CSW_SIG 0x53425355
/* One command moves up to 1 MiB on a SuperSpeed unit and 120 KiB (240
 * sectors) on a slower one, as Linux's usb-storage does: a memory stick
 * spends most of a small read on the command and status around it, so
 * 64 KiB commands held a fast stick to a fraction of its speed.  The
 * data stage goes out as several bulk transfers of at most 64 KiB each
 * (one TRB each), which the device cannot tell from one. */
#define BUF_ORDER 8
#define BUF_SIZE (4096u << BUF_ORDER)   /* 1 MiB, physically contiguous */
#define SMALL_ORDER 4                   /* 64 KiB, when 1 MiB cannot be had */
#define SLOW_MAX_BYTES (240u * 512)
#define XFER_MAX 65536u
#define MAX_LUNS 4
#define IO_TIMEOUT_MS 20000

struct cbw {
    uint32_t sig, tag, len;
    uint8_t flags, lun, cblen;
    uint8_t cb[16];
} __attribute__((packed));

struct csw {
    uint32_t sig, tag, residue;
    uint8_t status;
} __attribute__((packed));

struct msd;

struct lun {
    struct blkdev bd;
    struct msd *m;
    uint8_t lun;
    uint32_t block;                 /* 512 or 4096 */
    uint32_t shift;                 /* log2(block / 512) */
    bool big;                       /* more than 2^32 blocks: the 16-byte commands */
};

struct msd {
    struct usb_dev *d;
    uint8_t iface, ep_in, ep_out;
    uint32_t tag;
    struct mutex lock;
    uint8_t *buf;                   /* BUF_SIZE, physically contiguous */
    paddr_t buf_pa;
    uint8_t *cmd;                   /* one page: CBW and CSW */
    paddr_t cmd_pa;
    uint32_t max_bytes;
    int buf_order;
    int nluns;
    struct lun *luns[MAX_LUNS];
    bool gone;
    uint64_t errors;
};

#define MAX_MSD 8
static struct msd *msds[MAX_MSD];

static void reset_recovery(struct msd *m)
{
    usb_control(m->d, USB_TYPE_CLASS | USB_RECIP_IFACE, 0xFF, 0, m->iface, NULL, 0);
    usb_control(m->d, USB_RECIP_EP, USB_REQ_CLEAR_FEATURE, 0, m->ep_in, NULL, 0);
    usb_control(m->d, USB_RECIP_EP, USB_REQ_CLEAR_FEATURE, 0, m->ep_out, NULL, 0);
}

/*
 * One SCSI command.  Data goes to or from m->buf.  Returns 0, -EIO for a
 * failed command (CHECK CONDITION: the caller may ask REQUEST SENSE), or
 * another negative errno for a transport failure.
 */
static int scsi(struct msd *m, uint8_t lun, const uint8_t *cb, int cblen, uint32_t len, bool in, uint32_t *got)
{
    if (m->gone || usb_gone(m->d)) return -ENODEV;
    struct cbw *w = (struct cbw *)m->cmd;
    memset(w, 0, sizeof *w);
    w->sig = CBW_SIG;
    w->tag = ++m->tag;
    w->len = len;
    w->flags = in ? 0x80 : 0;
    w->lun = lun;
    w->cblen = (uint8_t)cblen;
    memcpy(w->cb, cb, (size_t)cblen);
    uint32_t n;
    int r = usb_bulk(m->d, m->ep_out, m->cmd_pa, 31, &n, IO_TIMEOUT_MS);
    if (r) {
        if (r != -ENODEV) reset_recovery(m);
        return r;
    }
    uint32_t moved = 0;
    if (len) {
        /* A short transfer ends the stage: the device had no more. */
        for (uint32_t off = 0; off < len && !r;) {
            uint32_t k = len - off < XFER_MAX ? len - off : XFER_MAX, got1 = 0;
            r = usb_bulk(m->d, in ? m->ep_in : m->ep_out, m->buf_pa + off, k, &got1, IO_TIMEOUT_MS);
            moved += got1;
            off += k;
            if (got1 < k) break;
        }
        if (r == -ENODEV) return r;
        if (r && r != -EPIPE) {
            reset_recovery(m);
            return r;
        }
        /* a stalled data stage: the endpoint is cleared; the CSW follows */
    }
    if (got) *got = moved;
    struct csw *s = (struct csw *)(m->cmd + 64);
    paddr_t spa = m->cmd_pa + 64;
    r = usb_bulk(m->d, m->ep_in, spa, 13, &n, IO_TIMEOUT_MS);
    if (r == -EPIPE) r = usb_bulk(m->d, m->ep_in, spa, 13, &n, IO_TIMEOUT_MS);
    if (r) {
        if (r != -ENODEV) reset_recovery(m);
        return r;
    }
    if (n != 13 || s->sig != CSW_SIG || s->tag != w->tag || s->status == 2) {
        reset_recovery(m);
        return -EIO;
    }
    return s->status ? -EIO : 0;
}

/* The sense key of the last failure (0 none). */
static int sense(struct msd *m, uint8_t lun, uint8_t *asc)
{
    uint8_t cb[6] = { 0x03, 0, 0, 0, 18, 0 };
    uint32_t got = 0;
    if (scsi(m, lun, cb, 6, 18, true, &got) || got < 14) return -1;
    if (asc) *asc = m->buf[12];
    return m->buf[2] & 0x0F;
}

/* Whole blocks between m->buf and the unit. */
static int lun_blocks(struct lun *l, uint64_t lba, uint32_t blocks, bool write)
{
    struct msd *m = l->m;
    uint8_t cb[16];
    int len;
    memset(cb, 0, sizeof cb);
    if (l->big || lba + blocks > 0xFFFFFFFFull) {
        cb[0] = write ? 0x8A : 0x88;
        for (int i = 0; i < 8; i++) cb[2 + i] = (uint8_t)(lba >> (56 - 8 * i));
        cb[10] = (uint8_t)(blocks >> 24);
        cb[11] = (uint8_t)(blocks >> 16);
        cb[12] = (uint8_t)(blocks >> 8);
        cb[13] = (uint8_t)blocks;
        len = 16;
    } else {
        cb[0] = write ? 0x2A : 0x28;
        cb[2] = (uint8_t)(lba >> 24);
        cb[3] = (uint8_t)(lba >> 16);
        cb[4] = (uint8_t)(lba >> 8);
        cb[5] = (uint8_t)lba;
        cb[7] = (uint8_t)(blocks >> 8);
        cb[8] = (uint8_t)blocks;
        len = 10;
    }
    uint32_t bytes = blocks * l->block, got = 0;
    for (int tries = 0; tries < 3; tries++) {
        int r = scsi(m, l->lun, cb, len, bytes, !write, &got);
        if (r == 0 && got == bytes) return 0;
        if (r == -ENODEV) return r;
        if (r == -EIO) {
            uint8_t asc = 0;
            int key = sense(m, l->lun, &asc);
            if (key == 6) continue;             /* unit attention: try again */
            if (key == 7) return -EROFS;        /* write protected */
        }
        m->errors++;
    }
    return -EIO;
}

static int lun_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write)
{
    struct lun *l = bd->priv;
    struct msd *m = l->m;
    uint32_t per = 1u << l->shift;
    mutex_lock(&m->lock);
    int r = 0;
    while (count) {
        uint32_t skip = (uint32_t)(sector & (per - 1));
        uint32_t room = m->max_bytes / SECTOR_SIZE - skip;
        uint32_t n = count < room ? count : room;
        uint32_t blocks = (skip + n + per - 1) >> l->shift;
        uint64_t lba = sector >> l->shift;
        uint32_t bytes = n * SECTOR_SIZE;
        if (write) {
            if (skip || ((skip + n) & (per - 1)))
                if ((r = lun_blocks(l, lba, blocks, false))) break;
            memcpy(m->buf + skip * SECTOR_SIZE, buf, bytes);
            if ((r = lun_blocks(l, lba, blocks, true))) break;
        } else {
            if ((r = lun_blocks(l, lba, blocks, false))) break;
            memcpy(buf, m->buf + skip * SECTOR_SIZE, bytes);
        }
        buf = (uint8_t *)buf + bytes;
        sector += n;
        count -= n;
    }
    mutex_unlock(&m->lock);
    return r;
}

static int lun_flush(struct blkdev *bd)
{
    struct lun *l = bd->priv;
    struct msd *m = l->m;
    uint8_t cb[10] = { 0x35 };
    mutex_lock(&m->lock);
    int r = scsi(m, l->lun, cb, 10, 0, false, NULL);
    if (r == -EIO) {
        sense(m, l->lun, NULL);
        r = 0;                      /* many sticks do not know the command; they have no cache to lose */
    }
    mutex_unlock(&m->lock);
    return r == -ENODEV ? -ENODEV : 0;
}

static const struct blkdev_ops lun_ops = { .rw = lun_rw, .flush = lun_flush };

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
    char *p = s;
    while (*p == ' ') p++;
    memmove(s, p, strlen(p) + 1);
}

static void add_lun(struct msd *m, uint8_t lun)
{
    uint8_t cb[16];
    uint32_t got = 0;
    /* who it is */
    memset(cb, 0, sizeof cb);
    cb[0] = 0x12;
    cb[4] = 36;
    if (scsi(m, lun, cb, 6, 36, true, &got) || got < 36) {
        printk("usb %s: lun %u: INQUIRY failed\n", usb_name(m->d), lun);
        return;
    }
    uint8_t type = m->buf[0] & 0x1F;
    bool removable = m->buf[1] & 0x80;
    char vendor[9], product[17];
    memcpy(vendor, m->buf + 8, 8);
    vendor[8] = 0;
    memcpy(product, m->buf + 16, 16);
    product[16] = 0;
    trim(vendor);
    trim(product);
    if (type != 0 && type != 0x0E) {
        printk("usb %s: lun %u: %s %s: SCSI 장치 종류 %u는 아직 모릅니다\n", usb_name(m->d), lun, vendor, product, type);
        return;
    }

    /* a card reader with no card says NOT READY for a while */
    bool ready = false;
    for (int i = 0; i < 20 && !ready; i++) {
        memset(cb, 0, sizeof cb);
        int r = scsi(m, lun, cb, 6, 0, false, NULL);
        if (r == 0) { ready = true; break; }
        if (r != -EIO) return;
        uint8_t asc = 0;
        int key = sense(m, lun, &asc);
        if (key == 2 && asc == 0x3A) {
            printk("usb %s: lun %u: %s %s: 매체가 없습니다\n", usb_name(m->d), lun, vendor, product);
            return;
        }
        msleep(100);
    }

    /* how big */
    uint64_t last;
    uint32_t block;
    bool big = false;
    memset(cb, 0, sizeof cb);
    cb[0] = 0x25;
    int r = scsi(m, lun, cb, 10, 8, true, &got);
    if (r == -EIO) {
        sense(m, lun, NULL);
        r = scsi(m, lun, cb, 10, 8, true, &got);
    }
    if (r || got < 8) {
        printk("usb %s: lun %u: 용량을 읽지 못했습니다\n", usb_name(m->d), lun);
        return;
    }
    last = (uint32_t)m->buf[0] << 24 | (uint32_t)m->buf[1] << 16 | (uint32_t)m->buf[2] << 8 | m->buf[3];
    block = (uint32_t)m->buf[4] << 24 | (uint32_t)m->buf[5] << 16 | (uint32_t)m->buf[6] << 8 | m->buf[7];
    if (last == 0xFFFFFFFF) {
        memset(cb, 0, sizeof cb);
        cb[0] = 0x9E;
        cb[1] = 0x10;
        cb[13] = 32;
        if (scsi(m, lun, cb, 16, 32, true, &got) || got < 12) return;
        last = 0;
        for (int i = 0; i < 8; i++) last = last << 8 | m->buf[i];
        block = (uint32_t)m->buf[8] << 24 | (uint32_t)m->buf[9] << 16 | (uint32_t)m->buf[10] << 8 | m->buf[11];
        big = true;
    }
    if (block != 512 && block != 4096) {
        printk("usb %s: lun %u: %u바이트 블록은 아직 모릅니다\n", usb_name(m->d), lun, block);
        return;
    }
    /* write protected? (MODE SENSE(6), the device-specific byte) */
    bool ro = false;
    memset(cb, 0, sizeof cb);
    cb[0] = 0x1A;
    cb[2] = 0x3F;
    cb[4] = 192;
    if (scsi(m, lun, cb, 6, 192, true, &got) == 0 && got >= 4) ro = m->buf[2] & 0x80;
    else sense(m, lun, NULL);

    struct lun *l = kzalloc(sizeof *l);
    if (!l) return;
    l->m = m;
    l->lun = lun;
    l->block = block;
    l->shift = block == 4096 ? 3 : 0;
    l->big = big;
    l->bd.nsectors = (last + 1) << l->shift;
    l->bd.ops = &lun_ops;
    l->bd.priv = l;
    l->bd.readonly = ro;
    snprintf(l->bd.model, sizeof l->bd.model, "%s%s%s", vendor, vendor[0] && product[0] ? " " : "", product);
    l->bd.transport = "usb";
    l->bd.block_size = block;
    blk_sd_name(l->bd.name, sizeof l->bd.name);
    uint64_t mib = (l->bd.nsectors * SECTOR_SIZE) >> 20;
    printk("usb %s: %s: %s %s, %lu MiB, %u바이트 블록%s%s\n", usb_name(m->d), l->bd.name, vendor, product,
           (unsigned long)mib, block, removable ? ", 뗄 수 있음" : "", ro ? ", 쓰기 금지" : "");
    m->luns[m->nluns++] = l;        /* registered once the lock is dropped: that reads the partition table */
}

bool usb_storage_probe(struct usb_dev *d, const struct usb_iface *intf)
{
    const struct usb_interface_desc *id = intf->desc;
    if (id->bInterfaceClass != 8 || id->bInterfaceProtocol != 0x50) return false;
    if (id->bInterfaceSubClass != 6 && id->bInterfaceSubClass != 5 && id->bInterfaceSubClass != 2) return false;
    const struct usb_endpoint_desc *in = NULL, *out = NULL;
    const uint8_t *in_comp = NULL, *out_comp = NULL;
    const uint8_t *p = intf->extra, *end = intf->extra + intf->extra_len;
    const struct usb_endpoint_desc *last = NULL;
    for (; p + 2 <= end && p[0] >= 2; p += p[0]) {
        if (p[1] == USB_DT_ENDPOINT && p[0] >= 7) {
            last = (const void *)p;
            if ((last->bmAttributes & 3) != 2) { last = NULL; continue; }
            if (last->bEndpointAddress & USB_DIR_IN) { if (!in) in = last; }
            else if (!out) out = last;
        } else if (p[1] == USB_DT_SS_EP_COMP && last) {
            if (last == in) in_comp = p;
            else if (last == out) out_comp = p;
        }
    }
    if (!in || !out) return false;
    int slot = -1;
    for (int i = 0; i < MAX_MSD; i++)
        if (!msds[i]) { slot = i; break; }
    if (slot < 0) return false;

    struct msd *m = kzalloc(sizeof *m);
    if (!m) return false;
    m->d = d;
    m->iface = id->bInterfaceNumber;
    m->ep_in = in->bEndpointAddress;
    m->ep_out = out->bEndpointAddress;
    mutex_init(&m->lock);
    int order = BUF_ORDER;
    struct page *b = alloc_pages(order, GFP_DMA32);
    if (!b) b = alloc_pages(order = SMALL_ORDER, GFP_DMA32);
    m->buf_order = order;
    m->max_bytes = 4096u << order;
    if (usb_speed(d) < USB_SPEED_SUPER && m->max_bytes > SLOW_MAX_BYTES) m->max_bytes = SLOW_MAX_BYTES;
    struct page *c = alloc_pages(0, GFP_ZERO | GFP_DMA32);
    if (!b || !c || usb_open_endpoint(d, in, in_comp) || usb_open_endpoint(d, out, out_comp)) {
        if (b) free_pages(b, order);
        if (c) free_pages(c, 0);
        kfree(m);
        return false;
    }
    m->buf = page_address(b);
    m->buf_pa = page_to_phys(b);
    m->cmd = page_address(c);
    m->cmd_pa = page_to_phys(c);
    msds[slot] = m;

    uint8_t maxlun = 0;
    if (usb_control(d, USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_IFACE, 0xFE, 0, m->iface, &maxlun, 1) != 1)
        maxlun = 0;                 /* a stall means one unit */
    if (maxlun >= MAX_LUNS) maxlun = MAX_LUNS - 1;
    mutex_lock(&m->lock);
    for (uint8_t lun = 0; lun <= maxlun; lun++) add_lun(m, lun);
    mutex_unlock(&m->lock);
    for (int i = 0; i < m->nluns; i++)
        if (blk_register_disk(&m->luns[i]->bd)) printk("usb %s: %s를 등록하지 못했습니다\n", usb_name(d), m->luns[i]->bd.name);
    if (!m->nluns) printk("usb %s: 저장 장치에 쓸 수 있는 디스크가 없습니다\n", usb_name(d));
    return true;
}

void usb_storage_gone(struct usb_dev *d)
{
    for (int i = 0; i < MAX_MSD; i++)
        if (msds[i] && msds[i]->d == d) {
            msds[i]->gone = true;   /* the disks stay registered and fail with ENODEV */
            for (int k = 0; k < msds[i]->nluns; k++)
                printk("usb %s: %s 빠짐: 마운트했다면 umount 하세요\n", usb_name(d), msds[i]->luns[k]->bd.name);
            msds[i] = NULL;
        }
}
