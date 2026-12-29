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
 * kernel's half of the address space (device memory uncached and not
 * executable), and each call switches to it and to a 128 KiB stack of the
 * firmware's own with interrupts off, the FPU state kept aside and reset
 * (the firmware may use SSE), one call at a time (efi_call.S).
 *
 * A firmware that faults in a call (a page fault, #GP, #UD, even a double
 * fault off the end of its stack) does not take the kernel down: the
 * exception handler (efi_fault, asked first by idt.c) abandons the call,
 * which returns EFI_ABORTED, and turns runtime services off for the rest
 * of the boot, with a line in the kernel log; efivarfs answers EIO from
 * then on and does not mount again, and ditto install prints how to add
 * the boot entry by hand.  efi=test-fault-set makes the first SetVariable
 * fault that way on purpose (make check-install).
 *
 * Without efi_rt= (BIOS boot, GRUB, QEMU's -kernel) there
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
#include <arch/cpu.h>
#include <arch/fpu.h>
#include <arch/paging.h>
#include <arch/percpu.h>
#include <arch/trap.h>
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
#define EFI_MEMORY_UC (1ULL << 0)
#define EFI_MEMORY_WC (1ULL << 1)
#define EFI_MEMORY_WB (1ULL << 3)
#define EFI_MEMORY_XP (1ULL << 14)
#define EFI_RT_CODE 5
#define EFI_RT_DATA 6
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
#define EFI_ABORTED EFI_ERR(21)
#define EFI_SECURITY_VIOLATION EFI_ERR(26)

#define VAR_APPEND 0x40
#define NAME_MAX_CHARS 256              /* UCS-2 characters of a variable's name */
#define VAR_MAX (64 * 1024)             /* the largest value read or written here */
#define EFI_STACK_SIZE (128 * 1024)     /* what UEFI asks of a caller (spec 2.3.4) */
/* An address of the lower half no firmware region is mapped at: the
 * fault injected for tests (efi=test-fault-set) reads it. */
#define EFI_HOLE 0x00007FFFFFFFF000ULL

struct efi_desc { uint32_t type, pad; uint64_t phys, virt, pages, attr; };

/* Where efi_call_stub (efi_call.S) left the kernel: rbx rbp r12-r15, the
 * stack pointer at its return address, CR3. */
struct efi_jmp { uint64_t rbx, rbp, r12, r13, r14, r15, rsp, cr3; };
uint64_t efi_call_stub(uint64_t fn, const uint64_t *args, void *stack_top, uint64_t root, struct efi_jmp *jb);
extern const char efi_call_recover[];

/* efi_ok is the runtime services' on switch (Linux's EFI_RUNTIME_SERVICES
 * flag): off for good once the firmware faults in a call.  It changes
 * under efi_lock only. */
static volatile bool efi_ok;
static paddr_t efi_root;                /* the page table the firmware runs on */
static uint8_t *efi_stack;              /* EFI_STACK_SIZE, guard pages either side (vmalloc) */
static uint64_t fn_get, fn_next, fn_set;
static spinlock_t efi_lock = SPINLOCK_INIT("efi");
static struct efi_jmp efi_jb;
static volatile int efi_cpu = -1;       /* the CPU inside a call, or -1 */
static uint64_t efi_faults;             /* calls a CPU exception ended */
static bool efi_inject_set;             /* efi=test-fault-set: the first SetVariable faults */
static uint8_t efi_fpu[4096] __attribute__((aligned(64)));

/* ---- calls ---- */

static uint64_t __attribute__((ms_abi, noinline)) efi_fault_hole(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                                                                 uint64_t e)
{
    (void)a, (void)b, (void)c, (void)d, (void)e;
    return *(volatile uint64_t *)EFI_HOLE;
}

/*
 * One runtime service call, one at a time on the whole machine, with
 * interrupts off: the firmware's page table and a stack of its own, the
 * task's FPU state kept aside and a clean one for the firmware (UEFI
 * wants x87 and SSE in their reset state: FNINIT, MXCSR 0x1F80).
 * EFI_ABORTED when runtime services are off, or went off in this call.
 */
static uint64_t efi_call(uint64_t fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    uint64_t flags = spin_lock_irqsave(&efi_lock);
    if (!efi_ok || !efi_root || !efi_stack) {
        spin_unlock_irqrestore(&efi_lock, flags);
        return EFI_ABORTED;
    }
    if (efi_inject_set && fn == fn_set && fn_set) {
        efi_inject_set = false;
        printk("efi: efi=test-fault-set: this SetVariable call faults on purpose\n");
        fn = (uint64_t)efi_fault_hole;
    }
    const uint64_t args[5] = { a, b, c, d, e };
    fpu_save(efi_fpu);
    __asm__ volatile("fninit");
    uint32_t mxcsr = 0x1F80;
    __asm__ volatile("ldmxcsr %0" :: "m"(mxcsr));
    efi_cpu = (int)this_cpu()->id;
    uint64_t r = efi_call_stub(fn, args, efi_stack + EFI_STACK_SIZE, efi_root, &efi_jb);
    efi_cpu = -1;
    if (irqs_enabled()) {
        static bool told;
        cli();
        if (!told) {
            told = true;
            pr_warn("efi: the firmware turned interrupts on in a runtime call; turned off again");
        }
    }
    fpu_restore(efi_fpu);
    spin_unlock_irqrestore(&efi_lock, flags);
    return r;
}

/*
 * A CPU exception on the CPU inside a runtime call, on the firmware's
 * page table (idt.c asks first, before anything else): the firmware
 * faulted.  Like Linux's efi_crash_gracefully_on_page_fault, the call is
 * abandoned rather than the kernel: CR3 back to the kernel's, the
 * exception returns to efi_call_recover on the kernel's stack with
 * EFI_ABORTED, and runtime services are off for the rest of this boot
 * (efivarfs then answers EIO, and does not mount again).  The firmware's
 * state is unknown afterwards, so it is not called again.
 */
bool efi_fault(struct trap_frame *f)
{
    if (efi_cpu < 0 || efi_cpu != (int)this_cpu()->id || PTE_ADDR(read_cr3()) != efi_root) return false;
    uint64_t cr2 = read_cr2();
    write_cr3(efi_jb.cr3);
    efi_ok = false;                     /* efi_lock is this CPU's: the call holds it */
    efi_faults++;
    printk("efi: 펌웨어가 런타임 서비스 호출 중에 CPU 예외(%s)를 냈습니다. 이번 부팅에서는 UEFI 변수를 쓰지 않습니다 "
           "(부팅 항목은 펌웨어 설정에서 넣으세요)\n", exception_name((int)f->vector));
    char where[48] = "";
    if (f->vector == VEC_PF) snprintf(where, sizeof where, ", at %#lx", cr2);
    printk("efi: the firmware faulted in a runtime service call (%s, vector %lu, error %#lx, rip %#lx%s): "
           "runtime services are disabled for the rest of this boot\n",
           exception_name((int)f->vector), f->vector, f->error, f->rip, where);
    f->rip = (uint64_t)efi_call_recover;
    f->cs = SEL_KCODE;
    f->ss = SEL_KDATA;
    f->rsp = efi_jb.rsp;
    f->rflags = 0x2;                    /* interrupts off, as in the call */
    f->r15 = (uint64_t)&efi_jb;
    f->rax = EFI_ABORTED;
    return true;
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
    default: return -EIO;               /* EFI_ABORTED (off, or the firmware faulted), EFI_DEVICE_ERROR */
    }
}

/* The kernel's half as it is (its top-level entries never change), the
 * lower half empty for the firmware's regions. */
static paddr_t efi_pt_new(void)
{
    paddr_t root = pt_alloc_page();
    if (!root) return 0;
    pte_t *mine = phys_to_virt(root), *kern = phys_to_virt(kernel_root);
    for (int i = 256; i < 512; i++) mine[i] = kern[i];
    return root;
}

/* How the firmware's region is mapped: by the memory map's type and
 * attributes, as Linux does without a memory attributes table.  Device
 * memory uncached and never executable; RAM write-back where the map
 * allows it.  Runtime code and data stay writable and executable: some
 * firmware runs code from its data (Linux only tightens that when the
 * firmware says it may). */
static pte_t efi_prot(const struct efi_desc *d)
{
    pte_t nx = cpu_features.nx ? PTE_NX : 0;
    if (d->type == EFI_MMIO || d->type == EFI_MMIO_PORT) return PTE_P | PTE_W | PTE_CACHE_UC | nx;
    pte_t cache = d->attr & EFI_MEMORY_WB ? PTE_CACHE_WB : d->attr & EFI_MEMORY_WC ? PTE_CACHE_WC : PTE_CACHE_UC;
    pte_t x = d->type != EFI_RT_CODE && d->type != EFI_RT_DATA && (d->attr & EFI_MEMORY_XP) ? nx : 0;
    return PTE_P | PTE_W | cache | x;
}

static bool efi_opt(const char *opts, const char *want)
{
    size_t n = strlen(want);
    for (const char *p = opts; p && *p;) {
        if (!strncmp(p, want, n) && (p[n] == 0 || p[n] == ',')) return true;
        p = strchr(p, ',');
        if (p) p++;
    }
    return false;
}

void efi_init(void)
{
    /* boot_cmdline_get answers in one buffer of its own: copy each value */
    char v[32], opt[64];
    const char *s = boot_cmdline_get("efi_rt");
    if (!s) return;
    strlcpy(v, s, sizeof v);
    s = boot_cmdline_get("efi");
    strlcpy(opt, s ? s : "", sizeof opt);
    if (efi_opt(opt, "noruntime")) {
        printk("efi: efi=noruntime: the firmware's runtime services are not used\n");
        return;
    }
    efi_inject_set = efi_opt(opt, "test-fault-set");
    paddr_t pa = strtoul(v, NULL, 16);
    if (!pa || pa & 0xFFF) {
        pr_warn("efi: efi_rt=%s is not a page address; no runtime services", v);
        return;
    }
    const uint8_t *info = ioremap(pa, 4096, PTE_CACHE_WB);
    if (memcmp(info, "DTEFIRT1", 8)) {
        pr_warn("efi: efi_rt=%s is not the loader's page; no runtime services", v);
        return;
    }
    uint64_t systab = *(const uint64_t *)(info + 8);
    uint32_t dsz = *(const uint32_t *)(info + 16), n = *(const uint32_t *)(info + 20);
    if (dsz < sizeof(struct efi_desc) || 24 + (uint64_t)n * dsz > 4096) {
        pr_warn("efi: the loader's page is malformed (%u descriptors of %u bytes); no runtime services", n, dsz);
        return;
    }

    paddr_t root = efi_pt_new();
    efi_stack = vmalloc(EFI_STACK_SIZE);
    if (!root || !efi_stack) {
        pr_warn("efi: out of memory for the firmware's page table or stack; no runtime services");
        return;
    }
    uint64_t pages = 0, mmio = 0;
    for (uint32_t i = 0; i < n; i++) {
        const struct efi_desc *d = (const struct efi_desc *)(info + 24 + (uint64_t)i * dsz);
        if (!(d->attr & EFI_MEMORY_RUNTIME) || !d->pages || d->phys >= 0x0000800000000000ULL ||
            d->pages > (0x0000800000000000ULL - d->phys) / 4096)
            continue;
        if (pt_map_range(root, d->phys, d->phys, d->pages * 4096, efi_prot(d), false, pt_alloc_page) < 0) {
            pr_warn("efi: out of memory mapping the firmware");
            return;
        }
        pages += d->pages;
        if (d->type == EFI_MMIO || d->type == EFI_MMIO_PORT) mmio += d->pages;
    }
    if (pt_translate(root, EFI_HOLE) != (paddr_t)-1) efi_inject_set = false;
    /* the system table, then the runtime services table (both runtime data) */
    const uint8_t *st = ioremap(systab, 128, PTE_CACHE_WB);
    if (*(const uint64_t *)st != 0x5453595320494249ULL) {            /* "IBI SYST" */
        pr_warn("efi: no EFI system table at %#lx", (unsigned long)systab);
        return;
    }
    uint64_t rtp = *(const uint64_t *)(st + 88);
    const uint8_t *rt = ioremap(rtp, 136, PTE_CACHE_WB);
    if (*(const uint64_t *)rt != 0x56524553544E5552ULL) {            /* "RUNTSERV" */
        pr_warn("efi: no runtime services table at %#lx", (unsigned long)rtp);
        return;
    }
    fn_get = *(const uint64_t *)(rt + 72);
    fn_next = *(const uint64_t *)(rt + 80);
    fn_set = *(const uint64_t *)(rt + 88);
    efi_root = root;
    efi_ok = fn_get && fn_next && fn_set;
    printk("efi: runtime services, %u regions (%lu KiB, %lu KiB of it device memory) mapped one to one, "
           "a %u KiB stack%s\n", n, (unsigned long)(pages * 4), (unsigned long)(mmio * 4), EFI_STACK_SIZE / 1024,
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
    int r;
    if (!parse_varname(name, n, &g)) *err = -ENOENT;
    else if ((r = var_get(n, &g, NULL, NULL, &size)) != -ENOSPC && r != 0) *err = r == -EIO ? -EIO : -ENOENT;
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
    int err = 0;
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
            uint64_t st = EFI_SUCCESS;
            for (uint64_t k = 0; k <= i - 2 && st == EFI_SUCCESS; k++) {
                uint64_t size = NAME_MAX_CHARS * 2;
                st = efi_call(fn_next, (uint64_t)&size, (uint64_t)name, (uint64_t)&g, 0, 0);
            }
            if (st != EFI_SUCCESS) {
                /* the end of the list; anything else is an error (EIO once the
                 * firmware faulted), reported when nothing came before it */
                if (st != EFI_NOT_FOUND) err = efi_errno(st) ? efi_errno(st) : -EIO;
                break;
            }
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
    if (err && !used) return err;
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

/* ---- tests: a firmware that faults, played by functions of the kernel's
 * called the way runtime services are (make check) ---- */

#include <kernel/ktest.h>

static uint64_t fake_rsp, fake_cr3;

static uint64_t __attribute__((ms_abi, noinline)) fake_sum(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    uint64_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    fake_rsp = sp, fake_cr3 = read_cr3();
    return a + 2 * b + 3 * c + 4 * d + 5 * e;
}

static uint64_t __attribute__((ms_abi, noinline)) fake_gp(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    (void)b, (void)c, (void)d, (void)e;
    return *(volatile uint64_t *)(0x8000000000000000ULL + a);       /* not canonical: #GP */
}

static uint64_t __attribute__((ms_abi, noinline)) fake_ud(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    (void)a, (void)b, (void)c, (void)d, (void)e;
    __asm__ volatile("ud2");
    return 0;
}

/* Off the end of the firmware's stack, into the guard page below it:
 * a page fault, or a double fault when the CPU cannot push the frame. */
static uint64_t __attribute__((ms_abi, noinline)) fake_deep(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    volatile uint8_t pad[3000];
    pad[0] = (uint8_t)a, pad[sizeof pad - 1] = (uint8_t)b;
    if (a == ~0ULL) return 0;
    return fake_deep(a + 1, b, c, d, e) + pad[0] + pad[sizeof pad - 1];
}

/* GetVariable and GetNextVariableName of a firmware with one variable,
 * Test-00000000-0000-0000-0000-000000000000, holding "ok!\n". */
static uint64_t __attribute__((ms_abi)) fake_get(uint64_t name, uint64_t guid, uint64_t attrs, uint64_t size, uint64_t buf)
{
    (void)name, (void)guid;
    uint64_t *sz = (uint64_t *)size;
    if (*sz < 4) {
        *sz = 4;
        return EFI_BUFFER_TOO_SMALL;
    }
    memcpy((void *)buf, "ok!\n", 4);
    *sz = 4;
    *(uint32_t *)attrs = 7;
    return EFI_SUCCESS;
}

static uint64_t __attribute__((ms_abi)) fake_next(uint64_t size, uint64_t name, uint64_t guid, uint64_t d, uint64_t e)
{
    (void)size, (void)guid, (void)d, (void)e;
    uint16_t *n = (uint16_t *)name;
    if (n[0]) return EFI_NOT_FOUND;
    n[0] = 'T', n[1] = 'e', n[2] = 's', n[3] = 't', n[4] = 0;
    return EFI_SUCCESS;
}

static int count_dirents(struct file *f, int64_t *r)
{
    static uint8_t buf[1024];
    *r = f->fops->getdents(f, buf, sizeof buf);
    int n = 0;
    for (int64_t off = 0; *r > 0 && off < *r; n++) off += *(uint16_t *)(buf + off + 16);
    return n;
}

#define TEST_VAR "/tmp/efivars-test/Test-00000000-0000-0000-0000-000000000000"

KTEST(efi_runtime_fault_recovers)
{
    /* the state of this boot, put back at the end (no UEFI under make check) */
    bool was_ok = efi_ok;
    paddr_t was_root = efi_root;
    uint64_t was_get = fn_get, was_next = fn_next, was_set = fn_set;
    if (!efi_root) efi_root = efi_pt_new();
    if (!efi_stack) efi_stack = vmalloc(EFI_STACK_SIZE);
    KEXPECT(efi_root && efi_stack);
    if (!efi_root || !efi_stack) return;
    uint64_t cr3 = read_cr3(), rflags = read_rflags();

    /* a call that returns: five arguments, the firmware's stack and page table */
    efi_ok = true;
    KEXPECT_EQ(efi_call((uint64_t)fake_sum, 1, 10, 100, 1000, 10000), 1 + 20 + 300 + 4000 + 50000);
    KEXPECT(fake_rsp > (uint64_t)efi_stack && fake_rsp < (uint64_t)efi_stack + EFI_STACK_SIZE);
    KEXPECT_EQ(PTE_ADDR(fake_cr3), efi_root);
    KEXPECT_EQ(read_cr3(), cr3);

    /* efivarfs on the fake firmware, then GetVariable faults */
    fn_get = (uint64_t)fake_get, fn_next = (uint64_t)fake_next, fn_set = (uint64_t)fake_sum;
    KEXPECT_EQ(vfs_mkdir_at(vfs_root(), "/tmp/efivars-test", 0755), 0);
    KEXPECT_EQ(vfs_mount("efivarfs", "/tmp/efivars-test", "efivarfs", 0, NULL), 0);
    struct file *f = NULL, *dir = NULL;
    char buf[16];
    KEXPECT_EQ(vfs_open(TEST_VAR, O_RDWR, 0, &f), 0);
    KEXPECT_EQ(vfs_open("/tmp/efivars-test", O_RDONLY | O_DIRECTORY, 0, &dir), 0);
    int64_t r;
    if (f) KEXPECT_EQ(vfs_read(f, buf, sizeof buf, false), 8);
    if (dir) KEXPECT_EQ(count_dirents(dir, &r), 3);
    uint64_t faults = efi_faults;
    fn_get = (uint64_t)efi_fault_hole;
    if (f) {
        f->pos = 0;
        KEXPECT_EQ(vfs_read(f, buf, sizeof buf, false), -EIO);
    }
    KEXPECT(!efi_ok);
    KEXPECT_EQ(efi_faults, faults + 1);
    KEXPECT_EQ(read_cr3(), cr3);
    KEXPECT_EQ(read_rflags() & RFLAGS_IF, rflags & RFLAGS_IF);
    /* and it stays off: nothing reaches the firmware again */
    fn_get = (uint64_t)fake_get;
    fake_rsp = 0;
    KEXPECT_EQ(efi_call((uint64_t)fake_sum, 1, 2, 3, 4, 5), EFI_ABORTED);
    KEXPECT_EQ(fake_rsp, 0);
    if (f) {
        f->pos = 0;
        KEXPECT_EQ(vfs_read(f, buf, sizeof buf, false), -EIO);
        KEXPECT_EQ(vfs_write(f, "\7\0\0\0x", 5, false), -EIO);
    }
    struct file *g = NULL;
    KEXPECT_EQ(vfs_open("/tmp/efivars-test/Other-00000000-0000-0000-0000-000000000000", O_RDONLY, 0, &g), -EIO);
    if (dir) {
        dir->pos = 0;
        KEXPECT_EQ(count_dirents(dir, &r), 2);         /* . and .., then */
        KEXPECT_EQ(count_dirents(dir, &r), 0);
        KEXPECT_EQ(r, -EIO);
    }
    if (f) file_put(f);
    if (dir) file_put(dir);
    KEXPECT_EQ(vfs_umount("/tmp/efivars-test", 0), 0);
    KEXPECT_EQ(vfs_mount("efivarfs", "/tmp/efivars-test", "efivarfs", 0, NULL), -ENODEV);
    vfs_unlink_at(vfs_root(), "/tmp/efivars-test", true);

    /* the other ways a firmware goes wrong: #GP, #UD, off its stack */
    static const struct { const char *what; uint64_t (__attribute__((ms_abi)) *fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t); }
        cases[] = { { "#GP", fake_gp }, { "#UD", fake_ud }, { "stack overflow", fake_deep } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        printk("    %s in a runtime call:\n", cases[i].what);
        efi_ok = true;
        faults = efi_faults;
        KEXPECT_EQ(efi_call((uint64_t)cases[i].fn, 0, 0, 0, 0, 0), EFI_ABORTED);
        KEXPECT(!efi_ok);
        KEXPECT_EQ(efi_faults, faults + 1);
        KEXPECT_EQ(read_cr3(), cr3);
        KEXPECT_EQ(efi_cpu, -1);
    }
    /* still in working order afterwards: a call that returns, once turned on */
    efi_ok = true;
    KEXPECT_EQ(efi_call((uint64_t)fake_sum, 5, 4, 3, 2, 1), 5 + 8 + 9 + 8 + 5);

    efi_ok = was_ok, efi_root = was_root;
    fn_get = was_get, fn_next = was_next, fn_set = was_set;
}
