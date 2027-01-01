/*
 * installtest: `ditto install` on an emulated NVMe disk that looks like a
 * laptop's with Windows and Linux on it (make check-install).
 *
 *   installtest KERNEL INITRD MBR LOADER EFI MKDISK MKFS_DITTOFS FATCHECK MKUPDATE
 *
 * The NVMe disk (12 GiB, sparse) is built here: a GPT with
 *
 *   p1  EFI system partition, FAT32, 100 MiB: \EFI\BOOT\BOOTX64.EFI (a
 *       stand-in for Windows' copy) and, put there by Ditto's own FAT
 *       driver in a first boot since they need long names,
 *       \EFI\Microsoft\Boot\bootmgfw.efi and BCD, \EFI\arch-grub\grubx64.efi
 *       and grub.cfg
 *   p2  Microsoft reserved, 16 MiB
 *   p3  "Basic data partition", NTFS (a boot sector and random bytes), 3 GiB
 *   p4  Linux file system, ext4 (a superblock and random bytes), 2 GiB
 *   p5  Linux swap, 512 MiB
 *       then about 6.4 GiB of free space
 *
 * and a USB stick image like make disk's (mkdisk, with an EFI partition),
 * whose partition 2 is a Ditto root (DittoFS) with a few files to see
 * copied: one of the desktop user's, a symbolic link, a hard link.
 * Ditto runs from the stick (QEMU's xHCI and usb-storage: /dev/sda), the
 * NVMe disk is /dev/nvme0n1.
 *
 *   1. the listing: models, transports, types, file systems, the
 *      "윈도우로 보임" and EFI marks, the stick marked and not offered
 *   2. --dry-run in each mode, and the refusals (the ESP, ext4, swap, the
 *      stick, a wrong name typed, a wrong second confirmation): afterwards
 *      the disk image is byte for byte what it was.  Also the records the
 *      installer app reads (--list and --dry-run with --porcelain: disks,
 *      rows, flags, why a partition is refused, the confirmations to type),
 *      --windows-boot-only, and settings install passing the typed
 *      confirmation through after the password line; (a) runs that way
 *   3. mode (a) into the free space, (b) in place of the NTFS partition,
 *      (c) the whole disk, each on its own copy of the disk.  After each,
 *      on the host: both GPT headers and arrays valid with their CRCs,
 *      every entry the plan did not name unchanged, every untouched
 *      partition's bytes unchanged, the ESP checked (fatcheck) with every
 *      file of the other systems identical and \EFI\Ditto\ added; then the
 *      NVMe disk alone boots through OVMF and Ditto comes up with the root
 *      on the NVMe disk and the stick's files in it.  (a) and (c) run from
 *      a stick booted with -kernel, so without UEFI variables: the NVMe
 *      disk is then started through the ESP path, from the UEFI shell.
 *      (b) runs from the stick booted through OVMF, with
 *      --remove-windows-boot and a planted "Windows Boot Manager" entry:
 *      the Boot#### entry ditto install writes (efivarfs) is what the
 *      firmware starts next, \EFI\Microsoft and the Windows entry are gone.
 *      (d) into the free space again, from the stick booted through OVMF
 *      with efi=test-fault-set typed in the UEFI loader's editor: the
 *      first SetVariable faults as a broken firmware would.  The kernel
 *      lives on with runtime services off (its log says so), efivarfs
 *      answers EIO and does not mount again, ditto install finishes with
 *      the manual steps, and the disk boots through the ESP path.
 *
 *   4. on the disk installed in (b), ditto update from the installed system
 *      with a newer kernel (uname -r 6.6.0-dv3x0, made as tools/updatetest.c
 *      makes it) and a UEFI loader that differs from the installed one,
 *      the update file attached as a virtio disk.  First cut off (QEMU
 *      killed) after the kernel is written (the ESP still byte for byte
 *      as it was), then after the new menu is written and before the
 *      switch: each time the disk boots the kernel before with the menu
 *      unchanged.  Then whole, and on the host: the GPT, sector 0 and
 *      every partition other than Ditto's two and the ESP byte for byte
 *      as before, the ESP checked with every file outside \EFI\Ditto\ the
 *      same, dittox64.efi the new loader, dittox64.old.efi the one before,
 *      DITTO.CFG unchanged.  The firmware's entry then boots the new kernel
 *      (entry 1, running), and 2 in the UEFI loader's menu the kernel
 *      before.  The firmware entry "Ditto (이전)" for dittox64.old.efi is
 *      there once the new loader is (the cut after it), right after
 *      "Ditto" in BootOrder, and left alone by the update run again;
 *      booted once by BootNext, OVMF starts dittox64.old.efi; with that
 *      file removed by hand, ditto update removes the entry and only its
 *      number from BootOrder.
 *
 * OVMF_CODE and OVMF_VARS name the firmware; without them the boots of
 * steps 3 and 4 are skipped.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"
#include "fat32.h"
#include "../user/sbin/gpt.h"

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

static struct vm vm;
static const char *kernel, *initrd, *mbr_bin, *loader_bin, *efi_bin, *mkdisk, *mkfs, *fatcheck, *mkupdate;
static const char *ovmf_code, *ovmf_vars;
static char *tmp;
static const char *const APPEND = "console=ttyS0 ditto.shell=/usr/lib/ditto/bin/dsh ditto.root=/dev/sda2";

#define MIB 2048ull         /* sectors */
#define DISK_SECTORS (12ull << 21)

struct slot { uint64_t first, last; const char *type, *name; };
static const struct slot layout[5] = {
    { 1 * MIB, 101 * MIB - 1, GPT_TYPE_ESP, "EFI system partition" },
    { 101 * MIB, 117 * MIB - 1, "E3C9E316-0B5C-4DB8-817D-F92DF00215AE", "Microsoft reserved partition" },
    { 117 * MIB, 3189 * MIB - 1, GPT_TYPE_MSDATA, "Basic data partition" },
    { 3189 * MIB, 5237 * MIB - 1, GPT_TYPE_LINUX, "" },
    { 5237 * MIB, 5749 * MIB - 1, "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F", "" },
};

static void rnd(uint8_t *p, size_t n, uint32_t seed)
{
    uint64_t x = 0x9E3779B97F4A7C15ull ^ seed;
    for (size_t i = 0; i < n; i++) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        p[i] = (uint8_t)x;
    }
}

static void pwrite_at(int fd, const void *p, size_t n, uint64_t lba)
{
    if (!gpt_pwrite(fd, p, n, lba)) die_errno("write");
}

/* ---- the NVMe disk ---- */

/* For check-dinstall: a 4 GiB disk with 20 small partitions (8 MiB, Linux
   data, no file system) and free space after them: the app's disk list
   has to scroll, and mode (c) is tried on it (a dry run). */
static void make_many(const char *path)
{
    const uint64_t sectors = 4ull << 21;
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)(sectors * 512)) < 0) die_errno("%s", path);
    struct gpt g = {0};
    if (!gpt_fresh(&g, sectors)) die("gpt_fresh");
    for (int i = 0; i < 20; i++) {
        char name[32];
        snprintf(name, sizeof name, "part %d", i + 1);
        uint64_t first = MIB + (uint64_t)i * 8 * MIB;
        if (!gpt_add(&g, i + 1, GPT_TYPE_LINUX, first, first + 8 * MIB - 1, name, NULL)) die("gpt_add");
    }
    uint8_t pm[512];
    gpt_protective_mbr(pm, sectors);
    if (!gpt_write(fd, &g, pm)) die_errno("gpt_write");
    close(fd);
}

static void make_nvme(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)(DISK_SECTORS * 512)) < 0) die_errno("%s", path);
    struct gpt g = {0};
    if (!gpt_fresh(&g, DISK_SECTORS)) die("gpt_fresh");
    for (int i = 0; i < 5; i++)
        if (!gpt_add(&g, i + 1, layout[i].type, layout[i].first, layout[i].last, layout[i].name, NULL)) die("gpt_add");
    uint8_t pm[512];
    gpt_protective_mbr(pm, DISK_SECTORS);
    if (!gpt_write(fd, &g, pm)) die_errno("gpt_write");
    /* p1: the ESP */
    uint8_t bootx[65536];
    rnd(bootx, sizeof bootx, 3);
    memcpy(bootx, "MZ", 2);
    struct fat32_file files[] = {
        { "EFI/BOOT/BOOTX64.EFI", bootx, sizeof bootx },
    };
    size_t esp_bytes = (layout[0].last - layout[0].first + 1) * 512;
    uint8_t *esp = make_fat32(esp_bytes, files, 1, "SYSTEM", (uint32_t)layout[0].first, 0x1234ABCD);
    pwrite_at(fd, esp, esp_bytes, layout[0].first);
    free(esp);
    /* p2: Microsoft reserved, a little noise */
    uint8_t b[1 << 20];
    rnd(b, sizeof b, 4);
    pwrite_at(fd, b, sizeof b, layout[1].first);
    /* p3: NTFS's boot sector, data at both ends */
    rnd(b, sizeof b, 5);
    memcpy(b, "\xEB\x52\x90NTFS    ", 11);
    b[510] = 0x55, b[511] = 0xAA;
    pwrite_at(fd, b, sizeof b, layout[2].first);
    rnd(b, sizeof b, 6);
    pwrite_at(fd, b, sizeof b, layout[2].last + 1 - MIB);
    /* p4: an ext4 superblock (magic, the extents feature, a label) */
    rnd(b, sizeof b, 7);
    memset(b + 1024, 0, 1024);
    b[1080] = 0x53, b[1081] = 0xEF;
    gpt_put32(b + 1024 + 96, 0x2C2);
    memcpy(b + 1024 + 120, "arch", 4);
    pwrite_at(fd, b, sizeof b, layout[3].first);
    rnd(b, sizeof b, 8);
    pwrite_at(fd, b, sizeof b, layout[3].first + 1000 * MIB);
    /* p5: swap */
    memset(b, 0, 4096);
    memcpy(b + 4086, "SWAPSPACE2", 10);
    pwrite_at(fd, b, 4096, layout[4].first);
    free(g.raw);
    close(fd);
}

/* A hash of the bytes in [first, last] sectors (holes read as zeros, so a
 * written-out run of zeros hashes the same). */
static uint64_t hash_range(int fd, uint64_t first, uint64_t last)
{
    uint64_t h = 1469598103934665603ull;
    static uint8_t b[1 << 20];
    off_t pos = (off_t)(first * 512), end = (off_t)((last + 1) * 512);
    while (pos < end) {
        off_t data = lseek(fd, pos, SEEK_DATA);
        if (data < 0 || data >= end) break;
        off_t hole = lseek(fd, data, SEEK_HOLE);
        if (hole > end) hole = end;
        for (off_t p = data; p < hole;) {
            size_t n = (size_t)(hole - p < (off_t)sizeof b ? hole - p : (off_t)sizeof b);
            if (pread(fd, b, n, p) != (ssize_t)n) die_errno("read");
            bool zero = true;
            for (size_t i = 0; i < n && zero; i++) zero = !b[i];
            if (!zero) {
                uint64_t at = (uint64_t)p;
                for (int i = 0; i < 8; i++) h = (h ^ (uint8_t)(at >> (8 * i))) * 1099511628211ull;
                for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
            }
            p += (off_t)n;
        }
        pos = hole;
    }
    return h;
}

struct snap {
    struct gpt g;
    uint64_t part_hash[GPT_MAX_ENTRIES];    /* by entry number - 1 */
    uint64_t whole;
};

static void snapshot(const char *path, struct snap *s)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) die_errno("%s", path);
    char why[200];
    if (gpt_read(fd, DISK_SECTORS, &s->g, why, sizeof why)) die("%s: %s", path, why);
    for (int i = 0; i < s->g.n; i++)
        s->part_hash[s->g.part[i].no - 1] = hash_range(fd, s->g.part[i].first, s->g.part[i].last);
    s->whole = hash_range(fd, 0, DISK_SECTORS - 1);
    close(fd);
}

/* The ESP's files, extracted by fatcheck into dir. */
static bool esp_extract(const char *disk, uint64_t first, uint64_t last, const char *dir, struct buf *check)
{
    char *vol = xasprintf("%s/esp.vol", tmp);
    int in = open(disk, O_RDONLY), out = open(vol, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (in < 0 || out < 0) die_errno("esp");
    static uint8_t b[1 << 20];
    for (uint64_t s = first; s <= last; s += MIB) {
        size_t n = (size_t)((last + 1 - s < MIB ? last + 1 - s : MIB) * 512);
        if (pread(in, b, n, (off_t)(s * 512)) != (ssize_t)n || write(out, b, n) != (ssize_t)n) die_errno("esp copy");
    }
    close(in), close(out);
    remove_tree(dir);
    char *ck[] = { (char *)fatcheck, "check", vol, NULL };
    int st = run_prog(ck, check, ERR_MERGE);
    char *ex[] = { (char *)fatcheck, "extract", vol, (char *)dir, NULL };
    int st2 = run_prog(ex, NULL, ERR_KEEP);
    unlink(vol);
    free(vol);
    return st == 0 && st2 == 0;
}

static bool same_file(const char *a, const char *b)
{
    size_t na, nb;
    struct stat s1, s2;
    if (stat(a, &s1) || stat(b, &s2)) return false;
    uint8_t *x = read_file(a, &na), *y = read_file(b, &nb);
    bool same = na == nb && !memcmp(x, y, na);
    free(x), free(y);
    return same;
}

/* Every file under before (relative paths) is in after with the same bytes. */
static const char *tree_skip;       /* a folder (relative path) left out of tree_kept */

static bool tree_kept(const char *before, const char *after, const char *rel, char *bad, size_t blen)
{
    char *d = xasprintf("%s/%s", before, rel);
    char **names;
    int n = dir_list(d, &names);
    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
        char *r = rel[0] ? xasprintf("%s/%s", rel, names[i]) : xstrdup(names[i]);
        if (tree_skip && !strcmp(r, tree_skip)) {
            free(r);
            continue;
        }
        char *pb = xasprintf("%s/%s", before, r), *pa = xasprintf("%s/%s", after, r);
        struct stat st;
        if (stat(pb, &st) == 0 && S_ISDIR(st.st_mode)) ok = tree_kept(before, after, r, bad, blen);
        else if (!same_file(pb, pa)) ok = false, snprintf(bad, blen, "%s", r);
        free(r), free(pb), free(pa);
    }
    dir_list_free(names, n);
    free(d);
    return ok;
}

/* ---- the stick ---- */

static char *make_usb(void)
{
    char *root = xasprintf("%s/usbroot.dfs", tmp);
    int fd = open(root, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, 256 << 20) < 0) die_errno("%s", root);
    close(fd);
    /* /root/winboot.efivar: a "Windows Boot Manager" load option as efivarfs
       takes it (attributes, then the value), for the test to plant */
    char *stage = xasprintf("%s/usbstage", tmp);
    dirs_make(xasprintf("%s/root", stage));
    uint8_t v[256] = {0};
    size_t k = 4;
    gpt_put32(v, 7);
    gpt_put32(v + k, 1), k += 6;
    for (const char *c = "Windows Boot Manager"; *c; c++) v[k++] = (uint8_t)*c, v[k++] = 0;
    v[k++] = 0, v[k++] = 0;
    size_t path = k;
    const char *file = "\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
    size_t fl = 4 + 2 * (strlen(file) + 1);
    v[k] = 4, v[k + 1] = 4, v[k + 2] = (uint8_t)fl, v[k + 3] = 0;
    for (size_t i = 0; file[i]; i++) v[k + 4 + 2 * i] = (uint8_t)file[i];
    k += fl;
    v[k++] = 0x7F, v[k++] = 0xFF, v[k++] = 4, v[k++] = 0;
    v[8] = (uint8_t)(k - path), v[9] = (uint8_t)((k - path) >> 8);
    write_file(xasprintf("%s/root/winboot.efivar", stage), v, k);
    char *mk[] = { (char *)mkfs, "-q", "-d", stage, root, NULL };
    if (run_prog(mk, NULL, ERR_KEEP)) die("mkfs.dittofs failed");
    char *usb = xasprintf("%s/usb.img", tmp);
    char *md[] = { (char *)mkdisk, "--mbr", (char *)mbr_bin, "--loader", (char *)loader_bin, "--kernel", (char *)kernel,
                   "--initrd", (char *)initrd, "--efi", (char *)efi_bin, "--cmdline",
                   "console=ttyS0 ditto.shell=/usr/lib/ditto/bin/dsh", "--timeout", "1", "--data", root, "-o", usb, NULL };
    if (run_prog(md, NULL, ERR_NULL)) die("mkdisk failed");
    unlink(root);
    return usb;
}

/* ---- Ditto ---- */

static bool boot_usb(const char *usb, const char *nvme)
{
    char *u = xasprintf("file=%s,if=none,id=stick,format=raw", usb);
    char *n = xasprintf("file=%s,if=none,id=nv,format=raw", nvme);
    const char *drives[] = { u, n, NULL };
    const char *extra[] = { "-device", "qemu-xhci,id=xhci", "-device", "usb-storage,bus=xhci.0,drive=stick",
                            "-device", "nvme,drive=nv,serial=DITTO0001", "-net", "none", NULL };
    struct ditto_opts o = { .kernel = kernel, .initrd = initrd, .append = APPEND, .drives = drives, .extra = extra,
                            .mem = "1536M" };
    bool ok = ditto_boot(&vm, &o);
    if (ok && getenv("INSTALLTEST_DUMP")) vm.log = stdout;
    free(u), free(n);
    return ok;
}

static char *run(const char *cmd, int *st)
{
    int s;
    char *o = ditto_run(&vm, cmd, 900, &s);
    if (st) *st = s;
    return o;
}

static void off(void)
{
    if (!ditto_poweroff(&vm, 120)) vm_close(&vm);
}

/* QEMU with OVMF: vars is the firmware's variable store, kept between
   boots; the disks given as -drive/-device pairs. */
static void spawn_uefi(const char *vars, const char *const *devs)
{
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    const char *args[] = { "-machine", "q35", "-m", "1536M", "-display", "none", "-serial", "stdio", "-monitor", "none",
                           "-no-reboot", "-net", "none", NULL };
    argv_add(&a, "-drive");
    argv_addf(&a, "if=pflash,format=raw,readonly=on,file=%s", ovmf_code);
    argv_add(&a, "-drive");
    argv_addf(&a, "if=pflash,format=raw,file=%s", vars);
    for (int i = 0; args[i]; i++) argv_add(&a, args[i]);
    for (int i = 0; devs[i]; i++) argv_add(&a, devs[i]);
    vm_spawn(&vm, argv_get(&a));
    if (getenv("INSTALLTEST_DUMP")) vm.log = stdout;
}

/* The stick through OVMF (it boots first), the NVMe disk beside it: Ditto
   with UEFI's runtime services, so ditto install can add the boot entry.
   With extra, that is typed at the end of the command line in the UEFI
   loader's editor. */
static bool boot_usb_uefi(const char *usb, const char *nvme, const char *vars, const char *extra)
{
    char *u = xasprintf("file=%s,if=none,id=stick,format=raw", usb);
    char *n = xasprintf("file=%s,if=none,id=nv,format=raw", nvme);
    const char *devs[] = { "-drive", u, "-drive", n, "-device", "qemu-xhci,id=xhci", "-device",
                           "usb-storage,bus=xhci.0,drive=stick,bootindex=0", "-device", "nvme,drive=nv,serial=DITTO0001", NULL };
    spawn_uefi(vars, devs);
    free(u), free(n);
    if (extra) {
        if (!vm_wait_str(&vm, "Press E to edit the command line", 120)) return false;
        vm_puts(&vm, "e");
        if (!vm_wait_str(&vm, "Command line (Enter boots", 10)) return false;
        for (const char *c = extra; *c; c++) {
            vm_write(&vm, c, 1);
            sleep_s(0.03);
        }
        vm_write(&vm, "\r", 1);
    }
    char *out = ditto_wait(&vm, "# ", 240);
    if (!out) return false;
    free(out);
    return true;
}

/* The NVMe disk alone through OVMF.  With the variable store the install
   wrote (vars), the firmware's own boot entry must start Ditto; without it
   (a fresh store), Ditto's loader is started from the UEFI shell, the path
   to use when the entry could not be written. */
static bool boot_nvme_uefi(const char *nvme, const char *vars)
{
    char *fresh = NULL;
    if (!vars) {
        fresh = xasprintf("%s/vars.fd", tmp);
        copy_file(ovmf_vars, fresh);
    }
    char *n = xasprintf("file=%s,if=none,id=nv,format=raw", nvme);
    const char *devs[] = { "-drive", n, "-device", "nvme,drive=nv,serial=DITTO0001", NULL };
    spawn_uefi(vars ? vars : fresh, devs);
    free(n);
    if (!vars) {
        if (!vm_wait_str(&vm, "Shell>", 120)) return false;
        sleep_s(0.5);
        vm_type(&vm, "fs0:\\EFI\\Ditto\\dittox64.efi");
    } else if (!vm_wait_re(&vm, "BdsDxe: starting Boot[0-9A-F]{4} \"Ditto\"", 120, NULL)) {
        return false;
    }
    char *out = ditto_wait(&vm, "# ", 180);
    if (!out) return false;
    free(out);
    return true;
}

/* ---- the checks after an install ---- */

static void check_after(const char *name, const char *nvme, const struct snap *before, const int *changed, int nchanged,
                        bool whole, const char *esp_before)
{
    struct snap s;
    int fd = open(nvme, O_RDONLY);
    char why[200];
    int st = gpt_read(fd, DISK_SECTORS, &s.g, why, sizeof why);
    vm_check(xasprintf("%s.gpt-valid", name), st == 0, why);
    if (st) {
        close(fd);
        return;
    }
    /* every entry not named is the same bytes; its data too */
    bool entries = true, data = true;
    char bad[64] = "";
    for (uint32_t i = 0; !whole && i < before->g.count; i++) {
        bool named = false;
        for (int k = 0; k < nchanged; k++) named |= changed[k] == (int)i + 1;
        if (named) continue;
        if (memcmp(s.g.raw + i * s.g.esize, before->g.raw + i * before->g.esize, s.g.esize)) {
            entries = false;
            snprintf(bad, sizeof bad, "entry %u", i + 1);
        }
    }
    vm_check(xasprintf("%s.other-entries-same", name), entries, bad);
    for (int i = 0; !whole && i < before->g.n; i++) {
        const struct gpt_part *p = &before->g.part[i];
        bool named = false;
        for (int k = 0; k < nchanged; k++) named |= changed[k] == p->no;
        if (named || p->no == 1) continue;          /* the ESP is checked by its files */
        if (hash_range(fd, p->first, p->last) != before->part_hash[p->no - 1]) {
            data = false;
            snprintf(bad, sizeof bad, "partition %d", p->no);
        }
    }
    vm_check(xasprintf("%s.other-partitions-same", name), data, bad);
    /* Ditto's two, and the ESP */
    const struct gpt_part *bootp = NULL, *rootp = NULL, *esp = NULL;
    for (int i = 0; i < s.g.n; i++) {
        const struct gpt_type_name *t = gpt_type_of(s.g.part[i].type);
        if (t && t->kind == GK_DITTO_BOOT) bootp = &s.g.part[i];
        if (t && t->kind == GK_DITTO_ROOT) rootp = &s.g.part[i];
        if (t && t->kind == GK_ESP) esp = &s.g.part[i];
    }
    bool parts = bootp && rootp && esp && bootp->first % MIB == 0 && rootp->first % MIB == 0 && rootp->first == bootp->last + 1;
    vm_check(xasprintf("%s.ditto-partitions", name), parts, "");
    if (bootp) {
        uint8_t s0[512];
        bool rd = pread(fd, s0, 512, (off_t)(bootp->first * 512)) == 512;
        vm_check(xasprintf("%s.boot-menu", name), rd && !memcmp(s0 + 432, "DTMB", 4), "");
    }
    uint8_t s0[512];
    bool pmbr = pread(fd, s0, 512, 0) == 512 && s0[446 + 4] == 0xEE && s0[510] == 0x55 && s0[511] == 0xAA;
    if (!whole) pmbr = pmbr && !memcmp(s0, before->g.mbr, 512);
    vm_check(xasprintf("%s.protective-mbr", name), pmbr, "");
    close(fd);
    if (esp) {
        char *dir = xasprintf("%s/esp-%s", tmp, name);
        struct buf ck = {0};
        bool ok = esp_extract(nvme, esp->first, esp->last, dir, &ck);
        if (!ok && ck.data) print_last_lines("      ", (const char *)ck.data, 20);
        vm_check(xasprintf("%s.esp-fatcheck", name), ok, "");
        if (esp_before) {
            bool kept = tree_kept(esp_before, dir, "", bad, sizeof bad);
            vm_check(xasprintf("%s.esp-files-same", name), kept, bad);
        }
        char *ours = xasprintf("%s/EFI/Ditto/dittox64.efi", dir);
        vm_check(xasprintf("%s.esp-ditto-loader", name), same_file(ours, efi_bin), "");
        free(ours);
        free(dir);
    }
}

/* Boot the installed disk; the root must be the NVMe one, with the files. */
static void check_boot(const char *name, const char *nvme, const char *vars)
{
    if (!ovmf_code || !ovmf_vars) {
        printf("    skip %s.boot (no OVMF)\n", name);
        return;
    }
    bool up = boot_nvme_uefi(nvme, vars);
    vm_check(xasprintf(vars ? "%s.boots-from-nvme-by-entry" : "%s.boots-from-nvme-by-esp-path", name), up, "");
    if (!up) {
        print_last_lines("      ", (const char *)vm.seen.data, 30);
        vm_close(&vm);
        return;
    }
    char *r = run("cat /run/ditto/root", NULL);
    vm_check(xasprintf("%s.root-on-nvme", name), has(r, "/dev/nvme0n1p"), r);
    r = run("test -e /run/ditto/live-usb && echo live || echo installed", NULL);
    vm_check(xasprintf("%s.not-marked-live", name), has(r, "installed"), r);
    char *m = run("cat /root/marker.txt; stat -c '%U %a' /home/user/mine.txt; cat /root/link.txt; stat -c %h /root/marker.txt", NULL);
    vm_check(xasprintf("%s.root-copied", name), has(m, "Ditto 설치 시험") && has(m, "user 640") && has(m, "\n2"), m);
    off();
}

/* ---- ditto update on the installed disk ---- */

/* A copy of the kernel whose uname -r says 6.6.0-VER (VER as long as
   "ditto"), as tools/updatetest.c makes them. */
static char *kernel_variant(const char *ver)
{
    size_t n;
    uint8_t *k = read_file(kernel, &n);
    int hits = 0;
    for (size_t i = 0; i + 11 <= n; i++)
        if (!memcmp(k + i, "6.6.0-ditto", 11)) {
            memcpy(k + i + 6, ver, 5);
            hits++;
        }
    if (!hits) die("no version string in %s", kernel);
    char *out = xasprintf("%s/ditto-%s.bin", tmp, ver);
    write_file(out, k, n);
    free(k);
    return out;
}

/* The installed NVMe disk through OVMF and the firmware's entry (vars);
   upd, when not NULL, is attached as a virtio disk for ditto update to
   find; key, when not 0, is pressed in the UEFI loader's menu. */
static const char *bds_want = "BdsDxe: starting Boot[0-9A-F]{4} \"Ditto\"";   /* the entry boot_installed waits for */

static bool boot_installed(const char *nvme, const char *vars, const char *upd, char key)
{
    char *n = xasprintf("file=%s,if=none,id=nv,format=raw", nvme);
    char *u = upd ? xasprintf("file=%s,if=none,id=up,format=raw,readonly=on", upd) : NULL;
    const char *devs[] = { "-drive", n, "-device", "nvme,drive=nv,serial=DITTO0001", u ? "-drive" : NULL, u,
                           "-device", "virtio-blk-pci,drive=up", NULL };
    spawn_uefi(vars, devs);
    free(n), free(u);
    if (!vm_wait_re(&vm, bds_want, 120, NULL)) return false;
    if (key) {
        if (!vm_wait_str(&vm, "to choose, E to edit the command line", 60)) return false;
        char k[2] = { key, 0 };
        vm_puts(&vm, k);
    }
    char *out = ditto_wait(&vm, "# ", 180);
    if (!out) return false;
    free(out);
    return true;
}

static char *uname_r(void)
{
    char *r = run("uname -r", NULL);
    char *nl = strchr(r, '\n');
    if (nl) *nl = 0;
    return r;
}

static void boot_failed(const char *what)
{
    vm_check(what, false, "");
    print_last_lines("      ", (const char *)vm.seen.data, 30);
    vm_close(&vm);
}

/* A firmware variable's value as Ditto's efivarfs gives it (od in the
   VM), the attributes left out; its length, -1 when it cannot be read. */
static int efivar_in_vm(const char *name, uint8_t *out, int max)
{
    int st;
    char *cmd = xasprintf("od -An -tx1 -v /sys/firmware/efi/efivars/%s-8be4df61-93ca-11d2-aa0d-00e098032b8c", name);
    char *r = run(cmd, &st);
    free(cmd);
    if (st) return -1;
    int n = 0;
    unsigned v;
    int used;
    for (const char *p = r; n < max + 4 && sscanf(p, " %2x%n", &v, &used) == 1; p += used) {
        if (n >= 4) out[n - 4] = (uint8_t)v;
        n++;
    }
    return n >= 4 ? n - 4 : -1;
}

/* s (ASCII or UTF-8 of the BMP) as UCS-2 in b[0..n). */
static bool has_ucs2(const uint8_t *b, int n, const char *s)
{
    uint8_t u[256];
    int k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && k < 250;) {
        unsigned c = *p++;
        if (c >= 0xE0) c = (c & 0x0F) << 12 | (unsigned)(p[0] & 0x3F) << 6 | (p[1] & 0x3F), p += 2;
        else if (c >= 0xC0) c = (c & 0x1F) << 6 | (p[0] & 0x3F), p += 1;
        u[k++] = (uint8_t)c, u[k++] = (uint8_t)(c >> 8);
    }
    for (int i = 0; i + k <= n; i++)
        if (!memcmp(b + i, u, (size_t)k)) return true;
    return false;
}

/* After the install (b): ditto update from the installed system with a
   newer kernel and UEFI loader, cut off once between writing the new menu
   and switching to it; then the host checks that only Ditto's boot
   partition and \EFI\Ditto\ changed, and the disk boots the new kernel,
   and the one before when 2 is pressed. */
static void check_update(const char *nvme, const char *vars)
{
    char *k3 = kernel_variant("dv3x0");
    /* a UEFI loader that differs from the installed one: the same with
       bytes after its image, which the firmware's PE loader leaves alone */
    size_t en;
    uint8_t *e = read_file(efi_bin, &en);
    uint8_t *e2 = xmalloc(en + 4096);
    memcpy(e2, e, en);
    rnd(e2 + en, 4096, 9);
    char *efi2 = xasprintf("%s/BOOTX64-v3.EFI", tmp);
    write_file(efi2, e2, en + 4096);
    char *upd = xasprintf("%s/ditto-update-v3.img", tmp);
    char *mk[] = { (char *)mkupdate, "--kernel", k3, "--initrd", (char *)initrd, "--mbr", (char *)mbr_bin, "--loader",
                   (char *)loader_bin, "--efi", efi2, "--label", "Ditto v3", "-o", upd, NULL };
    struct buf o = {0};
    if (run_prog(mk, &o, ERR_MERGE)) die("mkupdate failed: %s", o.data);
    buf_free(&o);

    struct snap before;
    snapshot(nvme, &before);
    const struct gpt_part *bootp = NULL, *rootp = NULL, *esp = NULL;
    for (int i = 0; i < before.g.n; i++) {
        const struct gpt_type_name *t = gpt_type_of(before.g.part[i].type);
        if (t && t->kind == GK_DITTO_BOOT) bootp = &before.g.part[i];
        if (t && t->kind == GK_DITTO_ROOT) rootp = &before.g.part[i];
        if (t && t->kind == GK_ESP) esp = &before.g.part[i];
    }
    if (!bootp || !rootp || !esp) die("the installed disk has no Ditto boot, root or ESP");
    char *esp_pre = xasprintf("%s/esp-pre-update", tmp);
    struct buf ck = {0};
    if (!esp_extract(nvme, esp->first, esp->last, esp_pre, &ck)) die("the ESP does not check: %s", ck.data);
    int st;
    char *r;

    /* 1. cut off after the kernel is written (the ESP not yet touched), and
          after the new menu is written, before the switch */
    static const char *const steps[] = { "data", "loader" };
    int old_no = -1;
    for (int i = 0; i < 2; i++) {
        const char *sp = steps[i];
        if (!boot_installed(nvme, vars, upd, 0)) { boot_failed(xasprintf("update.%s.boots-installed", sp)); return; }
        if (!i) {
            r = run("ditto update --list", &st);
            vm_check("update.list-gpt", st == 0 && has(r, "GPT 디스크: Ditto 부트 파티션 /dev/nvme0n1p") && has(r, "1. ") &&
                                            !has(r, "2. "), r);
        }
        char *cmd = xasprintf("DITTO_UPDATE_STOP=%s ditto update --later\n", sp);
        vm_puts(&vm, cmd);
        char *pat = xasprintf("ditto-update: stopped after %s|ditto update: [^\r\n]*", sp);
        struct vm_match m;
        bool stopped = vm_wait_re(&vm, pat, 300, &m) && has(vm_group(&vm, &m, 0), "stopped after");
        vm_check(xasprintf("update.%s.cut", sp), stopped, (char *)vm.seen.data + (vm.seen.len > 3000 ? vm.seen.len - 3000 : 0));
        if (i == 1) {
            /* the new loader is in place by now, the one before kept: its firmware entry, right after "Ditto" */
            regmatch_t om[2];
            const char *seen = (const char *)vm.seen.data;
            if (re_find("펌웨어 부팅 항목 Boot([0-9A-F]{4}) \"Ditto \\(이전\\)\"\\(\\\\EFI\\\\Ditto\\\\dittox64\\.old\\.efi\\)를 넣고 부팅 순서에서 \"Ditto\" 다음에",
                        seen, om, 2))
                old_no = (int)strtol(seen + om[1].rm_so, NULL, 16);
            vm_check("update.loader.cut-old-entry-written", old_no >= 0, seen + (vm.seen.len > 3000 ? vm.seen.len - 3000 : 0));
        }
        kill(vm.pid, SIGKILL);
        vm_wait_exit(&vm, 30);
        if (!i) {
            char *esp_cut = xasprintf("%s/esp-cut", tmp);
            char bad0[200] = "";
            bool ok = esp_extract(nvme, esp->first, esp->last, esp_cut, &ck) && tree_kept(esp_pre, esp_cut, "", bad0, sizeof bad0) &&
                      tree_kept(esp_cut, esp_pre, "", bad0, sizeof bad0);
            vm_check("update.data.cut-esp-untouched", ok, bad0);
        }
        if (!boot_installed(nvme, vars, NULL, 0)) { boot_failed(xasprintf("update.%s.cut-still-boots", sp)); return; }
        vm_check(xasprintf("update.%s.cut-still-boots", sp), true, "");
        r = uname_r();
        vm_check(xasprintf("update.%s.cut-runs-the-kernel-before", sp), !strcmp(r, "6.6.0-ditto"), r);
        r = run("ditto update --list", &st);
        vm_check(xasprintf("update.%s.cut-menu-unchanged", sp), st == 0 && !has(r, "v3") && !has(r, "2. "), r);
        off();
    }

    /* 2. the update, whole */
    if (!boot_installed(nvme, vars, upd, 0)) { boot_failed("update.boots-installed-again"); return; }
    r = run("ditto update --later", &st);
    vm_check("update.runs", st == 0 && has(r, "Ditto v3") && has(r, "부트 파티션의 첫 섹터") &&
                                has(r, "dittox64.efi") && has(r, "끝났습니다"), r);
    /* the firmware entry for the loader before (written at the cut above): still there, right after "Ditto" */
    vm_check("update.runs-old-entry-unchanged", !has(r, "이전"), r);
    uint8_t ev[600], bo[256];
    char nm[16];
    snprintf(nm, sizeof nm, "Boot%04X", old_no & 0xFFFF);
    int evn = old_no >= 0 ? efivar_in_vm(nm, ev, sizeof ev) : -1;
    vm_check("update.old-entry-points-at-old-loader",
             evn > 6 && (ev[0] & 1) && has_ucs2(ev, evn, "Ditto (이전)") && has_ucs2(ev, evn, "\\EFI\\Ditto\\dittox64.old.efi"), nm);
    int bon = efivar_in_vm("BootOrder", bo, sizeof bo);
    bool after_main = false;
    if (bon >= 4 && (bo[2] | bo[3] << 8) == old_no) {
        snprintf(nm, sizeof nm, "Boot%04X", bo[0] | bo[1] << 8);
        int mn = efivar_in_vm(nm, ev, sizeof ev);
        after_main = mn > 6 && has_ucs2(ev, mn, "Ditto") && !has_ucs2(ev, mn, "Ditto (") && has_ucs2(ev, mn, "\\EFI\\Ditto\\dittox64.efi");
    }
    vm_check("update.old-entry-second-in-boot-order", after_main, "");
    r = run("ditto update --later", &st);
    vm_check("update.second-time-nothing-to-do", st == 0 && has(r, "바꿀 것이 없습니다") && has(r, "이미 새 것") && !has(r, "이전"), r);
    uint8_t bo2[256];
    int bon2 = efivar_in_vm("BootOrder", bo2, sizeof bo2);
    vm_check("update.second-time-boot-order-same", bon2 == bon && bon > 0 && !memcmp(bo, bo2, (size_t)bon), "");
    off();

    /* 3. on the host: the GPT, every other partition, the ESP's other files */
    struct snap after;
    snapshot(nvme, &after);
    bool same_gpt = after.g.count == before.g.count && after.g.esize == before.g.esize &&
                    !memcmp(after.g.raw, before.g.raw, (size_t)before.g.count * before.g.esize) &&
                    !memcmp(after.g.mbr, before.g.mbr, 512);
    vm_check("update.gpt-and-sector-0-same", same_gpt, "");
    bool data = true;
    char bad[200] = "";
    int fd = open(nvme, O_RDONLY);
    for (int i = 0; i < before.g.n; i++) {
        const struct gpt_part *p = &before.g.part[i];
        if (p->no == bootp->no || p->no == rootp->no || p->no == esp->no) continue;
        if (hash_range(fd, p->first, p->last) != before.part_hash[p->no - 1]) {
            data = false;
            snprintf(bad, sizeof bad, "partition %d", p->no);
        }
    }
    close(fd);
    vm_check("update.other-partitions-same", data, bad);
    char *esp_post = xasprintf("%s/esp-post-update", tmp);
    bool ok = esp_extract(nvme, esp->first, esp->last, esp_post, &ck);
    vm_check("update.esp-fatcheck", ok, ck.data ? (char *)ck.data : "");
    tree_skip = "EFI/Ditto";
    bool kept = tree_kept(esp_pre, esp_post, "", bad, sizeof bad);
    tree_skip = NULL;
    vm_check("update.esp-other-files-same", kept, bad);
    char *p_new = xasprintf("%s/EFI/Ditto/dittox64.efi", esp_post), *p_old = xasprintf("%s/EFI/Ditto/dittox64.old.efi", esp_post);
    char *cfg0 = xasprintf("%s/EFI/Ditto/DITTO.CFG", esp_pre), *cfg1 = xasprintf("%s/EFI/Ditto/DITTO.CFG", esp_post);
    char *p_tmp = xasprintf("%s/EFI/Ditto/dittox64.new", esp_post);
    struct stat tst;
    vm_check("update.esp-new-loader", same_file(p_new, efi2), "");
    vm_check("update.esp-old-loader-kept", same_file(p_old, efi_bin), "");
    vm_check("update.esp-cfg-same", same_file(cfg0, cfg1), "");
    vm_check("update.esp-no-temp-file", stat(p_tmp, &tst) < 0, "");

    /* 4. the new kernel by the firmware's entry, the one before with 2 */
    if (!boot_installed(nvme, vars, NULL, 0)) { boot_failed("update.boots-new"); return; }
    vm_check("update.boots-new", true, "");
    r = uname_r();
    vm_check("update.runs-new-kernel", !strcmp(r, "6.6.0-dv3x0"), r);
    r = run("cat /proc/cmdline; ditto update --list; cat /run/ditto/root; cat /root/marker.txt", &st);
    vm_check("update.menu-new-first-old-second",
             re_find("1\\. Ditto v3 +\\[기본\\] +\\[지금 켠 것\\]", r, NULL, 0) && has(r, "2. ") && has(r, "ditto.boot=2"), r);
    vm_check("update.root-kept", has(r, "/dev/nvme0n1p") && has(r, "Ditto 설치 시험"), r);
    off();
    if (!boot_installed(nvme, vars, NULL, '2')) { boot_failed("update.entry-2-boots"); return; }
    vm_check("update.entry-2-boots", true, "");
    r = uname_r();
    vm_check("update.entry-2-is-the-kernel-before", !strcmp(r, "6.6.0-ditto"), r);
    r = run("cat /proc/cmdline", NULL);
    vm_check("update.entry-2-serial", has(r, "ditto.boot=1"), r);
    /* 5. the firmware entry "Ditto (이전)" boots the loader before (BootNext
          for one boot), and goes when dittox64.old.efi does */
    if (old_no >= 0) {
        char *bn = xasprintf("printf '\\x07\\x00\\x00\\x00\\x%02x\\x%02x' > "
                             "/sys/firmware/efi/efivars/BootNext-8be4df61-93ca-11d2-aa0d-00e098032b8c", old_no & 0xFF, old_no >> 8);
        run(bn, &st);
        free(bn);
        vm_check("update.boot-next-set", st == 0, "");
        off();
        bds_want = xasprintf("BdsDxe: starting Boot%04X [^\r\n]*dittox64\\.old\\.efi", old_no);
        bool up = boot_installed(nvme, vars, upd, 0);
        bds_want = "BdsDxe: starting Boot[0-9A-F]{4} \"Ditto\"";
        if (!up) { boot_failed("update.old-entry-boots-the-old-loader"); return; }
        vm_check("update.old-entry-boots-the-old-loader", true, "");
        r = uname_r();
        vm_check("update.old-loader-runs-the-menu-default", !strcmp(r, "6.6.0-dv3x0"), r);
        run("mkdir -p /mnt/esp && mount -t vfat /dev/nvme0n1p1 /mnt/esp && rm /mnt/esp/EFI/Ditto/dittox64.old.efi && umount /mnt/esp", &st);
        vm_check("update.old-loader-removed-by-hand", st == 0, "");
        r = run("ditto update --later", &st);
        regmatch_t gm[2];
        bool gone_msg = re_find("dittox64.old.efi가 없어 펌웨어 항목 (Boot[0-9A-F]{4}) \"Ditto \\(이전\\)\"를 지웠습니다", r, gm, 2) &&
                        (int)strtol(r + gm[1].rm_so + 4, NULL, 16) == old_no;
        vm_check("update.old-entry-removed-with-the-file", st == 0 && gone_msg, r);
        snprintf(nm, sizeof nm, "Boot%04X", old_no);
        r = run(xasprintf("ls /sys/firmware/efi/efivars | grep -c ^%s; true", nm), NULL);
        vm_check("update.old-entry-gone", atoi(r) == 0, r);
        uint8_t bo3[256];
        int bon3 = efivar_in_vm("BootOrder", bo3, sizeof bo3);
        /* the order as before, without ours: the others untouched */
        uint8_t want[256];
        int wn = 0;
        for (int i = 0; i + 1 < bon; i += 2)
            if ((bo[i] | bo[i + 1] << 8) != old_no) want[wn++] = bo[i], want[wn++] = bo[i + 1];
        vm_check("update.boot-order-without-old-entry", bon3 == wn && !memcmp(bo3, want, (size_t)wn), "");
        off();
        if (!boot_installed(nvme, vars, NULL, 0)) { boot_failed("update.boots-after-old-entry-removed"); return; }
        vm_check("update.boots-after-old-entry-removed", true, "");
    }
    off();
    unlink(upd);
    unlink(k3);
}

/* The first boot from the stick: the long-named folders on the ESP, files
   in the stick's root to see copied; init marks Ditto as running live. */
static void first_boot(const char *usb, const char *nvme)
{
    if (!boot_usb(usb, nvme)) die("Ditto did not boot from the stick");
    run("mkdir -p /mnt/esp && mount -t vfat /dev/nvme0n1p1 /mnt/esp && mkdir /mnt/esp/EFI/arch-grub && "
        "dd if=/dev/urandom of=/mnt/esp/EFI/arch-grub/grubx64.efi bs=4096 count=40 2>/dev/null && "
        "echo 'set timeout=5' > /mnt/esp/EFI/arch-grub/grub.cfg && mkdir -p /mnt/esp/EFI/Microsoft/Boot && "
        "dd if=/dev/urandom of=/mnt/esp/EFI/Microsoft/Boot/bootmgfw.efi bs=4096 count=64 2>/dev/null && "
        "dd if=/dev/urandom of=/mnt/esp/EFI/Microsoft/Boot/BCD bs=4096 count=4 2>/dev/null && umount /mnt/esp", NULL);
    run("echo 'Ditto 설치 시험' > /root/marker.txt && ln /root/marker.txt /root/hard.txt && "
        "ln -s /root/marker.txt /root/link.txt && echo mine > /home/user/mine.txt && "
        "chown user:user /home/user/mine.txt && chmod 640 /home/user/mine.txt && sync", NULL);
    char *r = run("cat /run/ditto/live-usb", NULL);
    vm_check("live.marked-on-the-stick", has(r, "/dev/sda2"), r);
    off();
}

int main(int argc, char **argv)
{
    /* for check-dinstall: --make-images DIR writes the NVMe disk and the
       stick after the first boot (DIR/nvme.img, DIR/usb.img); --check-app
       DIR checks DIR/nvme-app.img, nvme.img installed by the app in mode
       (b) in place of nvme0n1p3, as the checks after (b) here do */
    const char *only = NULL, *dir = NULL;
    if (argc == 12 && (!strcmp(argv[1], "--make-images") || !strcmp(argv[1], "--check-app"))) {
        only = argv[1], dir = argv[2];
        argv += 2, argc -= 2;
    }
    if (argc != 10) {
        fprintf(stderr, "usage: installtest [--make-images|--check-app DIR] KERNEL INITRD MBR LOADER EFI MKDISK MKFS_DITTOFS FATCHECK MKUPDATE\n");
        return 2;
    }
    kernel = argv[1], initrd = argv[2], mbr_bin = argv[3], loader_bin = argv[4], efi_bin = argv[5];
    mkdisk = argv[6], mkfs = argv[7], fatcheck = argv[8], mkupdate = argv[9];
    ovmf_code = getenv("OVMF_CODE"), ovmf_vars = getenv("OVMF_VARS");
    if (ovmf_code && !*ovmf_code) ovmf_code = NULL;
    if (ovmf_vars && !*ovmf_vars) ovmf_vars = NULL;
    check_prefix = "install";
    if (only && !strcmp(only, "--make-images")) {
        tmp = xstrdup(dir);
        dirs_make(tmp);
        char *nv = xasprintf("%s/nvme.img", tmp);
        make_nvme(nv);
        make_many(xasprintf("%s/many.img", tmp));
        first_boot(make_usb(), nv);
        char *stage = xasprintf("%s/usbstage", tmp);
        remove_tree(stage);
        printf("install: %d passed, %d failed\n", checks_passed, checks_failed);
        return checks_failed ? 1 : 0;
    }
    if (only) {
        tmp = make_temp_dir("installtest");
        char *nv = xasprintf("%s/nvme.img", dir), *app = xasprintf("%s/nvme-app.img", dir);
        struct snap s0;
        snapshot(nv, &s0);
        char *esp0 = xasprintf("%s/esp-before", tmp);
        struct buf ck = {0};
        if (!esp_extract(nv, layout[0].first, layout[0].last, esp0, &ck)) die("the test ESP does not check: %s", ck.data);
        int ch[] = { 3, 6 };
        /* the app ran --windows-boot-only after the install: \EFI\Microsoft gone, the rest kept */
        tree_skip = "EFI/Microsoft";
        check_after("app", app, &s0, ch, 2, false, esp0);
        tree_skip = NULL;
        char *ms = xasprintf("%s/esp-app/EFI/Microsoft", tmp);
        struct stat mst;
        vm_check("app.esp-microsoft-gone", stat(ms, &mst) < 0, ms);
        check_boot("app", app, NULL);
        remove_tree(tmp);
        printf("install: %d passed, %d failed\n", checks_passed, checks_failed);
        return checks_failed ? 1 : 0;
    }
    tmp = make_temp_dir("installtest");
    char *nvme = xasprintf("%s/nvme.img", tmp);
    make_nvme(nvme);
    char *usb = make_usb();
    first_boot(usb, nvme);
    struct snap s0;
    snapshot(nvme, &s0);
    char *esp0 = xasprintf("%s/esp-before", tmp);
    struct buf ck = {0};
    if (!esp_extract(nvme, layout[0].first, layout[0].last, esp0, &ck)) die("the test ESP does not check: %s", ck.data);

    /* 1, 2: listing, dry runs, refusals */
    if (!boot_usb(usb, nvme)) die("Ditto did not boot from the stick");
    int st;
    char *l = run("ditto install --list", &st);
    vm_check("list.runs", st == 0, l);
    vm_check("list.nvme", has(l, "/dev/nvme0n1") && has(l, "nvme") && has(l, "QEMU NVMe Ctrl"), l);
    vm_check("list.usb-stick-marked", has(l, "/dev/sda") && has(l, "usb") && has(l, "Ditto가 켜진 디스크"), l);
    vm_check("list.esp", re_find("nvme0n1p1 [^\n]*EFI 시스템[^\n]*FAT32[^\n]*← EFI 시스템 파티션", l, NULL, 0), l);
    vm_check("list.msr-windows", re_find("nvme0n1p2 [^\n]*마이크로소프트 예약[^\n]*윈도우로 보임", l, NULL, 0), l);
    vm_check("list.ntfs-windows", re_find("nvme0n1p3 [^\n]*NTFS[^\n]*윈도우로 보임", l, NULL, 0), l);
    vm_check("list.ext4", re_find("nvme0n1p4 [^\n]*리눅스 파일 시스템[^\n]*ext4[^\n]*arch[^\n]*← 리눅스", l, NULL, 0), l);
    vm_check("list.swap", re_find("nvme0n1p5 [^\n]*swap", l, NULL, 0), l);
    vm_check("list.free", has(l, "(빈 공간)"), l);

    char *d = run("ditto install --disk nvme0n1 --free --dry-run", &st);
    vm_check("dry-free", st == 0 && has(d, "설치한 뒤") && has(d, "nvme0n1p6") && has(d, "nvme0n1p7") && has(d, "아무것도 쓰지 않았습니다"), d);
    d = run("ditto install --disk nvme0n1 --replace nvme0n1p3 --dry-run", &st);
    vm_check("dry-replace", st == 0 && re_find("nvme0n1p3 [^\n]*Ditto 부트", d, NULL, 0) && has(d, "nvme0n1p3 (3.2 GB, NTFS, 윈도우로 보임)를 지웁니다"), d);
    d = run("ditto install --disk nvme0n1 --whole --dry-run", &st);
    vm_check("dry-whole", st == 0 && has(d, "디스크 전체를 새 GPT로") && re_find("nvme0n1p1 [^\n]*EFI 시스템", d, NULL, 0), d);
    d = run("ditto install --disk nvme0n1 --replace nvme0n1p1 --dry-run", &st);
    vm_check("refuse-esp", st != 0 && has(d, "EFI 시스템 파티션은 지우지 않습니다"), d);
    d = run("ditto install --disk nvme0n1 --replace nvme0n1p4", &st);
    vm_check("refuse-ext4", st != 0 && has(d, "리눅스 파티션은 지우지 않습니다"), d);
    d = run("ditto install --disk nvme0n1 --replace nvme0n1p5", &st);
    vm_check("refuse-swap", st != 0 && has(d, "리눅스 파티션은 지우지 않습니다"), d);
    d = run("ditto install --disk sda --free", &st);
    vm_check("refuse-stick", st != 0 && has(d, "Ditto가 켜진 디스크"), d);
    d = run("echo nvme0n1p2 | ditto install --disk nvme0n1 --replace nvme0n1p3", &st);
    vm_check("refuse-wrong-name", st != 0 && has(d, "적은 것이 'nvme0n1p3'와 다릅니다"), d);
    d = run("printf 'nvme0n1\\nno\\n' | ditto install --disk nvme0n1 --whole", &st);
    vm_check("refuse-whole-second", st != 0 && has(d, "적은 것이 '지웁니다'와 다릅니다"), d);
    d = run("printf 'nvme0n2\\n' | ditto install --disk nvme0n1 --whole", &st);
    vm_check("refuse-whole-name", st != 0 && has(d, "적은 것이 'nvme0n1'와 다릅니다"), d);
    d = run("echo sda | ditto install --disk nvme0n1 --free", &st);
    vm_check("refuse-free-name", st != 0 && has(d, "아무것도 쓰지 않았습니다"), d);

    /* the records the installer app (user/win/dinstall.c) reads */
    l = run("ditto install --list --porcelain", &st);
    vm_check("porcelain.list-runs", st == 0 && has(l, "live\t1\n"), l);
    vm_check("porcelain.disks", re_find("disk\tnvme0n1\t[0-9]+\t[^\t]+\tnvme\tQEMU NVMe Ctrl[^\t]*\tok\t", l, NULL, 0) &&
             re_find("disk\tsda\t[0-9]+\t[^\t]+\tusb\t[^\t]*\tboot\tDitto가 켜진 디스크", l, NULL, 0), l);
    vm_check("porcelain.rows", re_find("row\tlist\tnvme0n1p1\t[0-9]+\t[^\t]+\tEFI 시스템[^\t]*\tFAT32\t[^\t]*\tesp\tEFI 시스템 파티션은 지우지 않습니다", l, NULL, 0) &&
             re_find("row\tlist\tnvme0n1p3\t[0-9]+\t[^\t]+\t[^\t]+\tNTFS\t[^\t]*\twindows\t\n", l, NULL, 0) &&
             re_find("row\tlist\tnvme0n1p4\t[^\n]*\tlinux\t리눅스 파티션은 지우지 않습니다", l, NULL, 0) &&
             re_find("row\tlist\t-\t[0-9]+\t[^\t]+\tfree\t", l, NULL, 0), l);
    d = run("ditto install --disk nvme0n1 --replace nvme0n1p3 --remove-windows-boot --dry-run --porcelain", &st);
    vm_check("porcelain.plan-replace", st == 0 && has(d, "plan\tnvme0n1\t") && has(d, "row\tbefore\tnvme0n1p3\t") &&
             re_find("row\tafter\tnvme0n1p3\t[^\n]*\tditto,new\t", d, NULL, 0) && has(d, "do\tnvme0n1p3 (3.2 GB, NTFS, 윈도우로 보임)를 지웁니다") &&
             re_find("\nconfirm\t[^\t\n]+\tnvme0n1p3\n", d, NULL, 0) && re_find("\nconfirm-later\t[^\t\n]+\t윈도우부트지움\n", d, NULL, 0) &&
             has(d, "dry-run\t"), d);
    d = run("ditto install --disk nvme0n1 --whole --dry-run --porcelain", &st);
    vm_check("porcelain.plan-whole", st == 0 && re_find("\nconfirm\t[^\t\n]+\tnvme0n1\nconfirm\t[^\t\n]+\t지웁니다\n", d, NULL, 0), d);
    d = run("ditto install --disk nvme0n1 --replace nvme0n1p4 --dry-run --porcelain", &st);
    vm_check("porcelain.refuse", st != 0 && has(d, "리눅스 파티션은 지우지 않습니다") && !has(d, "\nconfirm\t"), d);
    d = run("ditto install --disk nvme0n1 --windows-boot-only --dry-run --porcelain", &st);
    vm_check("porcelain.winboot-only-plan", st == 0 && re_find("\nconfirm\t[^\t\n]+\t윈도우부트지움$", d, NULL, 0), d);
    d = run("echo no | ditto install --disk nvme0n1 --windows-boot-only", &st);
    vm_check("refuse-winboot-only", st != 0 && has(d, "적은 것이 '윈도우부트지움'와 다릅니다"), d);
    /* the app's root path: settings install, the password line, then the
       typed confirmations passed through to ditto install unread */
    d = run("printf '\\nnvme0n2\\n' | settings --password-stdin install --disk nvme0n1 --free --porcelain", &st);
    vm_check("settings-install.wrong-name", st != 0 && has(d, "적은 것이 'nvme0n1'와 다릅니다"), d);
    off();
    struct snap s1;
    snapshot(nvme, &s1);
    vm_check("refusals-wrote-nothing", s1.whole == s0.whole, "");

    /* 3a: into the free space */
    char *img_a = xasprintf("%s/nvme-a.img", tmp);
    char *cp = xasprintf("cp --sparse=always %s %s", nvme, img_a);
    run_sh(cp, NULL);
    if (!boot_usb(usb, img_a)) die("Ditto did not boot from the stick");
    /* as the installer app does it: through settings install */
    d = run("printf '\\nnvme0n1\\n' | settings --password-stdin install --disk nvme0n1 --free --porcelain", &st);
    vm_check("free.runs", st == 0 && has(d, "끝났습니다"), d);
    off();
    int ch_a[] = { 6, 7 };
    check_after("free", img_a, &s0, ch_a, 2, false, esp0);
    check_boot("free", img_a, NULL);
    unlink(img_a);

    /* 3b: in place of the NTFS partition */
    char *img_b = xasprintf("%s/nvme-b.img", tmp);
    cp = xasprintf("cp --sparse=always %s %s", nvme, img_b);
    run_sh(cp, NULL);
    /* through UEFI when there is OVMF: the firmware entry, and the Windows Boot Manager removed */
    char *vars_b = NULL;
    if (ovmf_code && ovmf_vars) {
        vars_b = xasprintf("%s/vars-b.fd", tmp);
        copy_file(ovmf_vars, vars_b);
        if (!boot_usb_uefi(usb, img_b, vars_b, NULL)) die("Ditto did not boot from the stick through OVMF");
        char *e = run("ls /sys/firmware/efi/efivars | grep -c ^Boot", &st);
        vm_check("replace.efivars", st == 0 && atoi(e) > 0, e);
        run("cp /root/winboot.efivar /sys/firmware/efi/efivars/Boot0042-8be4df61-93ca-11d2-aa0d-00e098032b8c", &st);
        e = run("ls /sys/firmware/efi/efivars | grep -c ^Boot0042", NULL);
        vm_check("replace.fake-windows-entry", atoi(e) == 1, e);
        d = run("printf 'nvme0n1p3\\n윈도우부트지움\\n' | ditto install --disk nvme0n1 --replace nvme0n1p3 --remove-windows-boot", &st);
        vm_check("replace.runs", st == 0 && has(d, "끝났습니다"), d);
        vm_check("replace.boot-entry-written", re_find("부팅 항목 Boot[0-9A-F]{4} \"Ditto\"를 넣고 부팅 순서 맨 앞에", d, NULL, 0), d);
        vm_check("replace.windows-boot-removed", has(d, "\\EFI\\Microsoft 를 지웠습니다"), d);
        vm_check("replace.windows-entry-removed", has(d, "펌웨어 항목 Boot0042 \"Windows Boot Manager\"를 지웠습니다"), d);
        e = run("ls /sys/firmware/efi/efivars | grep -c ^Boot0042; true", NULL);
        vm_check("replace.windows-entry-gone", atoi(e) == 0, e);
    } else {
        if (!boot_usb(usb, img_b)) die("Ditto did not boot from the stick");
        d = run("echo nvme0n1p3 | ditto install --disk nvme0n1 --replace nvme0n1p3", &st);
        vm_check("replace.runs", st == 0 && has(d, "끝났습니다"), d);
        vm_check("replace.says-how-to-add-the-entry", has(d, "efibootmgr --create --disk /dev/nvme0n1 --part 1"), d);
    }
    off();
    int ch_b[] = { 3, 6 };
    tree_skip = vars_b ? "EFI/Microsoft" : NULL;
    check_after("replace", img_b, &s0, ch_b, 2, false, esp0);
    tree_skip = NULL;
    if (vars_b) {
        char *ms = xasprintf("%s/esp-replace/EFI/Microsoft", tmp);
        struct stat mst;
        vm_check("replace.esp-microsoft-gone", stat(ms, &mst) < 0, ms);
        free(ms);
    }
    check_boot("replace", img_b, vars_b);
    if (vars_b) check_update(img_b, vars_b);
    else printf("    skip update (no OVMF)\n");
    unlink(img_b);

    /* 3c: the whole disk */
    char *img_c = xasprintf("%s/nvme-c.img", tmp);
    cp = xasprintf("cp --sparse=always %s %s", nvme, img_c);
    run_sh(cp, NULL);
    if (!boot_usb(usb, img_c)) die("Ditto did not boot from the stick");
    d = run("printf 'nvme0n1\\n지웁니다\\n' | ditto install --disk nvme0n1 --whole", &st);
    vm_check("whole.runs", st == 0 && has(d, "끝났습니다"), d);
    off();
    check_after("whole", img_c, &s0, NULL, 0, true, NULL);
    check_boot("whole", img_c, NULL);
    unlink(img_c);

    /* 3d: a firmware that faults in a runtime call (efi=test-fault-set: the
       first SetVariable, after BootOrder and the entries were read) during
       an install into the free space: the kernel lives on with runtime
       services off, efivarfs answers EIO, the installer ends saying how to
       add the entry by hand, and the disk, written and synced before that
       step, boots through the ESP path */
    if (ovmf_code && ovmf_vars) {
        char *img_d = xasprintf("%s/nvme-d.img", tmp);
        cp = xasprintf("cp --sparse=always %s %s", nvme, img_d);
        run_sh(cp, NULL);
        char *vars_d = xasprintf("%s/vars-d.fd", tmp);
        copy_file(ovmf_vars, vars_d);
        if (!boot_usb_uefi(usb, img_d, vars_d, " efi=test-fault-set")) die("Ditto did not boot from the stick through OVMF");
        char *e = run("ls /sys/firmware/efi/efivars | grep -c ^Boot", &st);
        vm_check("fault.efivars-before", st == 0 && atoi(e) > 0, e);
        d = run("echo nvme0n1 | ditto install --disk nvme0n1 --free", &st);
        vm_check("fault.install-finishes", st == 0 && has(d, "끝났습니다"), d);
        vm_check("fault.says-firmware-failed", has(d, "Boot") && has(d, "를 쓰지 못했습니다") && has(d, "펌웨어가 UEFI 변수를 다루다 오류를 냈습니다"), d);
        vm_check("fault.says-how-to-add-the-entry", has(d, "efibootmgr --create --disk /dev/nvme0n1 --part 1"), d);
        vm_check("fault.no-entry-claimed", !has(d, "넣고 부팅 순서 맨 앞에 두었습니다"), d);
        e = run("dmesg | grep 'efi: '", &st);
        vm_check("fault.kernel-log", has(e, "runtime services are disabled for the rest of this boot") &&
                 has(e, "page fault") && has(e, "펌웨어가 런타임 서비스 호출 중에"), e);
        e = run("cat /sys/firmware/efi/efivars/BootOrder-8be4df61-93ca-11d2-aa0d-00e098032b8c > /dev/null || echo cat-failed", &st);
        vm_check("fault.efivarfs-eio", has(e, "cat-failed") && (has(e, "I/O") || has(e, "Input/output") || has(e, "입출력")), e);
        e = run("mount -t efivarfs none /mnt 2>&1 || echo mount-failed", &st);
        vm_check("fault.efivarfs-no-new-mount", has(e, "mount-failed") && has(e, "그런 장치가 없습니다"), e);
        e = run("echo alive; uname -s", &st);
        vm_check("fault.kernel-alive", st == 0 && has(e, "alive"), e);
        off();
        check_after("fault", img_d, &s0, ch_a, 2, false, esp0);
        check_boot("fault", img_d, NULL);
        unlink(img_d);
    } else {
        printf("    skip fault (no OVMF)\n");
    }

    unlink(nvme);
    unlink(usb);
    remove_tree(tmp);
    printf("install: %d passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}
