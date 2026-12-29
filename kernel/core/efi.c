/*
 * efi.c: UEFI runtime services, for the firmware's variables (the boot
 * entries, Boot#### and BootOrder), and efivarfs, which shows them at
 * /sys/firmware/efi/efivars as Linux does.
 *
 * Ditto's UEFI loader (boot/efi.c) leaves boot services and hands over a
 * page of the firmware's own runtime memory, named by efi_rt= on the
 * command line:
 *
 *   0   "DTEFIRT1"
 *   8   u64 the EFI system table (physical)
 *   16  u32 the size of a memory descriptor, u32 how many follow
 *   24  the descriptors of every region marked EFI_MEMORY_RUNTIME
 *
 * The firmware is never told about a new address map
 * (SetVirtualAddressMap), so its runtime code runs where it was loaded:
 * a page table of its own maps those regions one to one, beside the
 * kernel's half of the address space, and each call switches to it with
 * interrupts off, the FPU state kept aside (the firmware may use SSE), one
 * call at a time.  Without efi_rt= (BIOS boot, GRUB, QEMU's -kernel) there
 * are no runtime services and efivarfs does not mount (ENODEV), which is
 * how Linux programs (efibootmgr) and ditto install tell.
 * efi=noruntime on the command line leaves them alone, as on Linux, for a
 * firmware whose runtime code misbehaves when called this way.
 *
 * efivarfs: one file a variable, named Name-guid (the GUID in lower case),
 * holding four bytes of attributes and then the value.  Writing a file
 * sets the variable in one write (attributes first; with
 * EFI_VARIABLE_APPEND_WRITE it appends), removing it deletes the variable,
 * reading gives attributes and value.
 *
 * SPDX-License-Identifier: MIT
 */
#include <arch/paging.h>
#include <kernel/efi.h>
#include <kernel/errno.h>
#include <kernel/mm.h>
#include <kernel/multiboot.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/spinlock.h>
#include <kernel/userns.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>
#include <lib/format.h>
#include <lib/string.h>

#define EFI_MEMORY_RUNTIME (1ULL << 63)
#define EFI_MEMORY_WB (1ULL << 3)
#define EFI_MMIO 11
#define EFI_MMIO_PORT 12

#define EFI_SUCCESS 0
#define EFI_ERR(n) ((1ULL << 63) | (n))
#define EFI_INVALID_PARAMETER EFI_ERR(2)
#define EFI_UNSUPPORTED EFI_ERR(3)
#define EFI_BUFFER_TOO_SMALL EFI_ERR(5)
#define EFI_DEVICE_ERROR EFI_ERR(7)
#define EFI_WRITE_PROTECTED EFI_ERR(8)
#define EFI_OUT_OF_RESOURCES EFI_ERR(9)
#define EFI_NOT_FOUND EFI_ERR(14)
#define EFI_ACCESS_DENIED EFI_ERR(15)
#define EFI_SECURITY_VIOLATION EFI_ERR(26)

#define VAR_APPEND 0x40
#define NAME_MAX_CHARS 256              /* UCS-2 characters of a variable's name */
#define VAR_MAX (64 * 1024)             /* the largest value read or written here */

struct efi_desc { uint32_t type, pad; uint64_t phys, virt, pages, attr; };

static bool efi_ok;
static paddr_t efi_root;                /* the page table the firmware runs on */
static uint64_t fn_get, fn_next, fn_set;
static spinlock_t efi_lock = SPINLOCK_INIT("efi");

typedef uint64_t (__attribute__((ms_abi)) *efi_fn5)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static uint64_t efi_call(uint64_t fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    static uint8_t fpu[512] __attribute__((aligned(16)));
    uint64_t flags = spin_lock_irqsave(&efi_lock);
    uint64_t old;
    __asm__ volatile("mov %%cr3, %0" : "=r"(old));
    __asm__ volatile("fxsave64 %0" : "=m"(fpu));
    __asm__ volatile("mov %0, %%cr3" :: "r"(efi_root) : "memory");
    uint64_t r = ((efi_fn5)fn)(a, b, c, d, e);
    __asm__ volatile("mov %0, %%cr3" :: "r"(old) : "memory");
    __asm__ volatile("fxrstor64 %0" :: "m"(fpu));
    spin_unlock_irqrestore(&efi_lock, flags);
    return r;
}

static int efi_errno(uint64_t st)
{
    switch (st) {
    case EFI_SUCCESS: return 0;
    case EFI_NOT_FOUND: return -ENOENT;
    case EFI_BUFFER_TOO_SMALL: return -ENOSPC;
    case EFI_INVALID_PARAMETER: return -EINVAL;
    case EFI_UNSUPPORTED: return -EOPNOTSUPP;
    case EFI_WRITE_PROTECTED: return -EROFS;
    case EFI_OUT_OF_RESOURCES: return -ENOSPC;
    case EFI_ACCESS_DENIED: case EFI_SECURITY_VIOLATION: return -EACCES;
    default: return -EIO;
    }
}

void efi_init(void)
{
    const char *v = boot_cmdline_get("efi_rt"), *opt = boot_cmdline_get("efi");
    if (!v) return;
    if (opt && !strcmp(opt, "noruntime")) {
        printk("efi: efi=noruntime: the firmware's runtime services are not used\n");
        return;
    }
    paddr_t pa = strtoul(v, NULL, 16);
    if (!pa || pa & 0xFFF) return;
    const uint8_t *info = ioremap(pa, 4096, PTE_CACHE_WB);
    if (memcmp(info, "DTEFIRT1", 8)) {
        pr_warn("efi: efi_rt=%s is not the loader's page; no runtime services\n", v);
        return;
    }
    uint64_t systab = *(const uint64_t *)(info + 8);
    uint32_t dsz = *(const uint32_t *)(info + 16), n = *(const uint32_t *)(info + 20);
    if (dsz < sizeof(struct efi_desc) || 24 + (uint64_t)n * dsz > 4096) return;

    /* the kernel's half as it is, the firmware's regions one to one */
    efi_root = pt_alloc_page();
    if (!efi_root) return;
    pte_t *mine = phys_to_virt(efi_root), *kern = phys_to_virt(kernel_root);
    for (int i = 256; i < 512; i++) mine[i] = kern[i];
    uint64_t pages = 0;
    for (uint32_t i = 0; i < n; i++) {
        const struct efi_desc *d = (const struct efi_desc *)(info + 24 + (uint64_t)i * dsz);
        if (!(d->attr & EFI_MEMORY_RUNTIME) || !d->pages || d->phys >= 0x0000800000000000ULL) continue;
        pte_t cache = d->type == EFI_MMIO || d->type == EFI_MMIO_PORT || !(d->attr & EFI_MEMORY_WB) ? PTE_CACHE_UC
                                                                                                  : PTE_CACHE_WB;
        if (pt_map_range(efi_root, d->phys, d->phys, d->pages * 4096, PTE_P | PTE_W | cache, false, pt_alloc_page) < 0) {
            pr_warn("efi: out of memory mapping the firmware\n");
            return;
        }
        pages += d->pages;
    }
    /* the system table, then the runtime services table (both runtime data) */
    const uint8_t *st = ioremap(systab, 128, PTE_CACHE_WB);
    if (*(const uint64_t *)st != 0x5453595320494249ULL) {            /* "IBI SYST" */
        pr_warn("efi: no EFI system table at %#lx\n", (unsigned long)systab);
        return;
    }
    uint64_t rtp = *(const uint64_t *)(st + 88);
    const uint8_t *rt = ioremap(rtp, 136, PTE_CACHE_WB);
    if (*(const uint64_t *)rt != 0x56524553544E5552ULL) {            /* "RUNTSERV" */
        pr_warn("efi: no runtime services table at %#lx\n", (unsigned long)rtp);
        return;
    }
    fn_get = *(const uint64_t *)(rt + 72);
    fn_next = *(const uint64_t *)(rt + 80);
    fn_set = *(const uint64_t *)(rt + 88);
    efi_ok = fn_get && fn_next && fn_set;
    printk("efi: runtime services, %u regions (%lu KiB) mapped one to one%s\n", n, (unsigned long)(pages * 4),
           efi_ok ? "" : ", but the variable services are missing");
}

bool efi_runtime(void) { return efi_ok; }

/* ---- variables ---- */

struct efi_guid_b { uint8_t b[16]; };

/* "Name-8be4df61-93ca-11d2-aa0d-00e098032b8c" -> UCS-2 name and GUID bytes */
static bool parse_varname(const char *s, uint16_t *name, struct efi_guid_b *g)
{
    size_t n = strlen(s);
    if (n < 38 || s[n - 37] != '-' || n - 37 >= NAME_MAX_CHARS) return false;
    const char *gs = s + n - 36;
    static const uint8_t order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    int k = 0;
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (gs[i] != '-') return false;
            continue;
        }
        int hv[2];
        for (int j = 0; j < 2; j++) {
            char c = gs[i + j];
            hv[j] = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (hv[j] < 0) return false;
        }
        g->b[order[k++]] = (uint8_t)(hv[0] << 4 | hv[1]);
        i++;
    }
    size_t len = n - 37;
    for (size_t i = 0; i < len; i++) {
        if ((uint8_t)s[i] >= 0x80 || s[i] == '/') return false;
        name[i] = (uint8_t)s[i];
    }
    name[len] = 0;
    return len > 0;
}

static void format_varname(const uint16_t *name, const struct efi_guid_b *g, char *out, size_t size)
{
    size_t k = 0;
    for (; name[k] && k + 40 < size; k++) out[k] = name[k] < 0x80 && name[k] != '/' ? (char)name[k] : '?';
    const uint8_t *b = g->b;
    snprintf(out + k, size - k, "-%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[3], b[2], b[1],
             b[0], b[5], b[4], b[7], b[6], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

/* The variable's value into buf (at most *size bytes); its size comes back
 * in *size, its attributes in *attrs. */
static int var_get(const uint16_t *name, struct efi_guid_b *g, uint32_t *attrs, void *buf, uint64_t *size)
{
    uint32_t a = 0;
    uint64_t st = efi_call(fn_get, (uint64_t)name, (uint64_t)g, (uint64_t)&a, (uint64_t)size, (uint64_t)buf);
    if (attrs) *attrs = a;
    return efi_errno(st);
}

static int var_set(const uint16_t *name, struct efi_guid_b *g, uint32_t attrs, const void *buf, uint64_t size)
{
    return efi_errno(efi_call(fn_set, (uint64_t)name, (uint64_t)g, attrs, size, (uint64_t)buf));
}

/* ---- efivarfs ---- */

struct evar {
    bool root;
    uint16_t name[NAME_MAX_CHARS];
    struct efi_guid_b guid;
};

static struct super *ev_sb;
static const struct inode_ops ev_iops;
static const struct file_ops ev_dir_fops, ev_file_fops;
static uint64_t ev_next_ino = 2;

static struct inode *ev_inode(bool root, const uint16_t *name, const struct efi_guid_b *g)
{
    struct evar *e = kzalloc(sizeof *e);
    if (!e) return NULL;
    struct inode *ino = inode_new(ev_sb, root ? S_IFDIR | 0755 : S_IFREG | 0644);
    if (!ino) {
        kfree(e);
        return NULL;
    }
    e->root = root;
    if (!root) {
        memcpy(e->name, name, sizeof e->name);
        e->guid = *g;
        uint64_t size = 0;
        if (var_get(e->name, &e->guid, NULL, NULL, &size) == -ENOSPC) ino->size = size + 4;
    }
    ino->priv = e;
    ino->ino = root ? 1 : __atomic_fetch_add(&ev_next_ino, 1, __ATOMIC_RELAXED);
    ino->nlink = root ? 2 : 1;
    ino->iops = &ev_iops;
    ino->fops = root ? &ev_dir_fops : &ev_file_fops;
    return ino;
}

static struct inode *ev_lookup(struct inode *dir, const char *name, int *err)
{
    (void)dir;
    uint16_t *n = kmalloc(NAME_MAX_CHARS * 2);
    struct efi_guid_b g;
    if (!n) { *err = -ENOMEM; return NULL; }
    struct inode *ino = NULL;
    uint64_t size = 0;
    if (!parse_varname(name, n, &g)) *err = -ENOENT;
    else if (var_get(n, &g, NULL, NULL, &size) != -ENOSPC) *err = -ENOENT;
    else if (!(ino = ev_inode(false, n, &g))) *err = -ENOMEM;
    kfree(n);
    return ino;
}

static int ev_create(struct inode *dir, const char *name, uint32_t mode, uint64_t rdev, struct inode **out)
{
    (void)dir, (void)rdev;
    if (!S_ISREG(mode)) return -EINVAL;
    if (!capable_cap(CAP_SYS_ADMIN)) return -EACCES;
    uint16_t *n = kmalloc(NAME_MAX_CHARS * 2);
    struct efi_guid_b g;
    if (!n) return -ENOMEM;
    int r = 0;
    if (!parse_varname(name, n, &g)) r = -EINVAL;
    else if (!(*out = ev_inode(false, n, &g))) r = -ENOMEM;
    kfree(n);
    return r;       /* the variable itself comes with the first write */
}

static int ev_unlink(struct inode *dir, const char *name, struct inode *victim)
{
    (void)dir, (void)name;
    if (!capable_cap(CAP_SYS_ADMIN)) return -EACCES;
    struct evar *e = victim->priv;
    uint32_t attrs = 0;
    uint64_t size = 0;
    int r = var_get(e->name, &e->guid, &attrs, NULL, &size);
    if (r && r != -ENOSPC) return r;
    return var_set(e->name, &e->guid, attrs & ~VAR_APPEND, NULL, 0);
}

static int ev_truncate(struct inode *ino, uint64_t size)
{
    (void)ino, (void)size;
    return 0;       /* O_TRUNC on open: the next write replaces the value anyway */
}

static int ev_getattr(struct inode *ino)
{
    struct evar *e = ino->priv;
    if (e->root) return 0;
    uint64_t size = 0;
    ino->size = var_get(e->name, &e->guid, NULL, NULL, &size) == -ENOSPC ? size + 4 : 0;
    return 0;
}

static const struct inode_ops ev_iops = {
    .lookup = ev_lookup, .create = ev_create, .unlink = ev_unlink, .truncate = ev_truncate, .getattr = ev_getattr,
};

static int64_t ev_getdents(struct file *f, void *kbuf, uint64_t len)
{
    uint64_t used = 0;
    uint16_t *name = kmalloc(NAME_MAX_CHARS * 2);
    char *text = kmalloc(NAME_MAX_CHARS + 48);
    if (!name || !text) {
        kfree(name), kfree(text);
        return -ENOMEM;
    }
    for (;;) {
        uint64_t i = f->pos;
        uint8_t type = DT_DIR;
        uint64_t ino = 1;
        if (i == 0) strlcpy(text, ".", 8);
        else if (i == 1) strlcpy(text, "..", 8);
        else {
            /* the (i-2)th variable: the firmware's list from its start */
            struct efi_guid_b g = {0};
            name[0] = 0;
            bool found = true;
            for (uint64_t k = 0; k <= i - 2; k++) {
                uint64_t size = NAME_MAX_CHARS * 2;
                if (efi_call(fn_next, (uint64_t)&size, (uint64_t)name, (uint64_t)&g, 0, 0) != EFI_SUCCESS) {
                    found = false;
                    break;
                }
            }
            if (!found) break;
            format_varname(name, &g, text, NAME_MAX_CHARS + 48);
            type = DT_REG;
            ino = 2 + i;
        }
        size_t k = dirent_emit((uint8_t *)kbuf + used, len - used, ino, (int64_t)(i + 1), type, text);
        if (!k) break;
        used += k;
        f->pos = i + 1;
    }
    kfree(name), kfree(text);
    return used || f->pos ? (int64_t)used : -EINVAL;
}

static int64_t ev_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct evar *e = f->inode->priv;
    uint8_t *b = kmalloc(VAR_MAX + 4);
    if (!b) return -ENOMEM;
    uint64_t size = VAR_MAX;
    uint32_t attrs = 0;
    int r = var_get(e->name, &e->guid, &attrs, b + 4, &size);
    if (r) {
        kfree(b);
        return r == -ENOSPC ? -EFBIG : r;
    }
    memcpy(b, &attrs, 4);
    uint64_t total = size + 4;
    int64_t got = 0;
    if (*pos < total) {
        uint64_t k = MIN(len, total - *pos);
        if (vfs_copy_out(buf, b + *pos, k, user)) got = -EFAULT;
        else got = (int64_t)k, *pos += k;
    }
    kfree(b);
    return got;
}

static int64_t ev_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    struct evar *e = f->inode->priv;
    if (!capable_cap(CAP_SYS_ADMIN)) return -EACCES;
    if (len < 4 || len > VAR_MAX + 4) return -EINVAL;
    uint8_t *b = kmalloc(len);
    if (!b) return -ENOMEM;
    int r = vfs_copy_in(b, buf, len, user) ? -EFAULT : 0;
    uint32_t attrs;
    memcpy(&attrs, b, 4);
    if (!r && len == 4 && !(attrs & VAR_APPEND)) r = -EINVAL;      /* that would delete: unlink does */
    if (!r) r = var_set(e->name, &e->guid, attrs, b + 4, len - 4);
    kfree(b);
    if (r) return r;
    *pos += len;
    ev_getattr(f->inode);
    return (int64_t)len;
}

static const struct file_ops ev_dir_fops = { .getdents = ev_getdents };
static const struct file_ops ev_file_fops = { .read = ev_read, .write = ev_write };

static void ev_evict(struct inode *ino)
{
    kfree(ino->priv);
    ino->priv = NULL;
}

static const struct super_ops ev_sops = { .evict = ev_evict };

static int ev_mount(const char *source, const void *data, uint32_t flags, struct super **out)
{
    (void)source, (void)data, (void)flags;
    if (!efi_ok) return -ENODEV;
    if (!ev_sb) {
        struct super *sb = super_new("efivarfs");
        if (!sb) return -ENOMEM;
        sb->ops = &ev_sops;
        sb->no_dcache = true;
        sb->free_unused = true;
        ev_sb = sb;
        sb->root = ev_inode(true, NULL, NULL);
        if (!sb->root) {
            ev_sb = NULL;
            kfree(sb);
            return -ENOMEM;
        }
    }
    *out = ev_sb;
    return 0;
}

static struct fs_type ev_type = { .name = "efivarfs", .mount = ev_mount };

void efivarfs_register(void)
{
    fs_register(&ev_type);
}
