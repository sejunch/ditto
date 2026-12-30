/*
 * install.h: `ditto install`, included by ditto.c (it shares the disk and
 * boot menu code with ditto update).
 *
 *   ditto install                    list the disks, ask, show the plan, ask again
 *   ditto install --list             the disks and their partitions only
 *   ditto install --disk DEV         the disk to install on (asked when there are several)
 *     --free [N]                     (a) into free space: the largest range, or the Nth listed
 *     --replace PART[,PART...]       (b) in place of these partitions
 *     --whole                        (c) the whole disk, everything on it gone
 *     --dry-run                      print the plan and stop
 *     --remove-windows-boot          also remove \EFI\Microsoft and the Windows
 *                                    Boot Manager entry (asked separately)
 *     --from SOURCE                  the Ditto to install: an update file or a
 *                                    build folder (as ditto update takes); by
 *                                    default the one this USB boots
 *     --porcelain                    --list and --dry-run as tab-separated
 *                                    records for the installer app
 *                                    (user/win/dinstall.c; see list_porcelain,
 *                                    print_rows, show_plan, plan_confirms)
 *   ditto install --disk DEV --windows-boot-only
 *                                    only the Windows Boot Manager step, on
 *                                    its own (the app's separate step)
 *
 * The disk Ditto runs from (the USB stick: the disk of the root, or the
 * Ditto disk the kernel was loaded from) is never offered, nor a disk with
 * a mounted partition.  Only GPT disks with 512-byte sectors are written.
 *
 * What goes on the disk (boot/bootfmt.h, "a GPT disk"):
 *
 *   Ditto boot   (GPT type D1770B00-...-DA01, 512 MiB) the boot menu as on
 *                the USB stick, but at the partition's start: its sector 0
 *                names the loader copy in use, two copies of the loader and
 *                menu follow, the kernel and the initramfs from 1 MiB in
 *   Ditto root   (type ...-DA02, the rest) DittoFS, with the USB stick's
 *                root copied file by file (owners, modes, times, links), or
 *                empty when the stick runs from memory (the first boot fills it)
 *   the ESP      \EFI\Ditto\dittox64.efi and \EFI\Ditto\DITTO.CFG, which
 *                names the boot partition; nothing else on it is touched
 *   firmware     a Boot#### entry for \EFI\Ditto\dittox64.efi, first in
 *                BootOrder, through /sys/firmware/efi/efivars
 *
 * Nothing is written before the plan has been shown and the device name
 * typed back exactly; the whole disk also asks for "지웁니다".  The table
 * is read again just before writing and must not have changed.  Every
 * partition the plan does not name keeps its entry byte for byte, and its
 * bytes are never written.
 *
 * SPDX-License-Identifier: MIT
 */
#include "gpt.h"

#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>

#ifndef BLKRRPART
#define BLKRRPART 0x125F
#endif

#define INST_BOOT_SECTORS ((uint64_t)512 << 11)     /* 512 MiB: four kernels and initramfs images, and more */
#define INST_ROOT_MIN ((uint64_t)2 << 21)           /* 2 GiB */
#define INST_ESP_SECTORS ((uint64_t)512 << 11)      /* a new ESP (mode c): 512 MiB */
#define INST_MIN (INST_BOOT_SECTORS + INST_ROOT_MIN)
#define INST_ESP_DIR "/run/ditto/install-esp"
#define INST_ROOT_DIR "/run/ditto/install-root"
#define EFI_GLOBAL "8be4df61-93ca-11d2-aa0d-00e098032b8c"
#define EFIVARS "/sys/firmware/efi/efivars"

/* ---- the disks ---- */

struct idisk {
    char name[32];              /* nvme0n1 */
    char dev[48];               /* /dev/nvme0n1 */
    char model[64], transport[16];
    uint64_t sectors;
    uint32_t block;
    bool readonly;
    bool boot;                  /* Ditto runs from it */
    bool mounted;               /* one of its partitions is mounted */
    char mounted_what[800];
    int gpt_state;              /* gpt_read: 0 good, 1 none, -1 bad */
    char gpt_why[200];
    struct gpt g;
};

static struct idisk idisks[16];
static int n_idisks;

static const char *human(uint64_t sectors)
{
    static char buf[4][16];
    static int k;
    char *b = buf[k++ % 4];
    double v = (double)sectors * 512;
    if (v >= 1e12) snprintf(b, 16, "%.1f TB", v / 1e12);
    else if (v >= 1e9) snprintf(b, 16, "%.1f GB", v / 1e9);
    else snprintf(b, 16, "%.0f MB", v / 1e6);
    return b;
}

static const char *pname(const char *disk, int no)
{
    static char buf[4][48];
    static int k;
    char *b = buf[k++ % 4];
    size_t n = strlen(disk);
    bool digit = n && disk[n - 1] >= '0' && disk[n - 1] <= '9';
    snprintf(b, 48, "%s%s%d", disk, digit ? "p" : "", no);
    return b;
}

/* The disk of a partition device: nvme0n1p2 -> nvme0n1, sda2 -> sda. */
static void disk_of(const char *part, char *out, size_t len)
{
    const char *p = strncmp(part, "/dev/", 5) ? part : part + 5;
    snprintf(out, len, "%s", p);
    size_t n = strlen(out);
    while (n && out[n - 1] >= '0' && out[n - 1] <= '9') n--;
    if (!strncmp(out, "nvme", 4) || !strncmp(out, "mmcblk", 6)) {
        if (n && out[n - 1] == 'p') n--;
        else n = strlen(out);   /* a whole NVMe namespace: nvme0n1 */
    }
    out[n] = 0;
}

/* Every mounted block device's disk, from /proc/mounts. */
static bool disk_mounted(const char *disk, char *what, size_t wlen)
{
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return false;
    char line[1024];
    bool hit = false;
    while (!hit && fgets(line, sizeof line, f)) {
        char src[256], dir[512];
        if (sscanf(line, "%255s %511s", src, dir) != 2 || strncmp(src, "/dev/", 5)) continue;
        char d[64];
        disk_of(src, d, sizeof d);
        if (!strcmp(d, disk)) {
            snprintf(what, wlen, "%s → %s", src, dir);
            hit = true;
        }
    }
    fclose(f);
    return hit;
}

/* The disk Ditto was started from: the root's, else the one Ditto disk
 * (MBR partition 1 of type 0xDA) there is. */
static void boot_disks(void)
{
    char dev[64] = "";
    FILE *f = fopen("/run/ditto/root", "r");
    if (f) {
        if (!fgets(dev, sizeof dev, f)) dev[0] = 0;
        fclose(f);
    }
    dev[strcspn(dev, "\n")] = 0;
    char rootdisk[64] = "";
    if (dev[0]) disk_of(dev, rootdisk, sizeof rootdisk);
    for (int i = 0; i < n_idisks; i++) {
        struct idisk *d = &idisks[i];
        if (rootdisk[0] && !strcmp(d->name, rootdisk)) d->boot = true;
        /* a disk with Ditto's own MBR layout is a Ditto USB stick: never a target */
        const uint8_t *m = d->g.mbr;
        if (m[510] == 0x55 && m[511] == 0xAA && m[DITTO_PART_TABLE + 4] == DITTO_PART_BOOT &&
            !memcmp(m + DITTO_MBR_MAGIC, "DTMB", 4))
            d->boot = true;
    }
}

static void scan_disks(void)
{
    n_idisks = 0;
    FILE *f = fopen("/proc/ditto/disks", "r");
    if (!f) fail("/proc/ditto/disks: %s", ko_strerror(errno));
    char line[256];
    while (n_idisks < 16 && fgets(line, sizeof line, f)) {
        struct idisk *d = &idisks[n_idisks];
        memset(d, 0, sizeof *d);
        unsigned long long sectors;
        unsigned block;
        int used = 0;
        if (sscanf(line, "%31s %llu %u %15s %n", d->name, &sectors, &block, d->transport, &used) < 4) continue;
        if (!strncmp(d->name, "sr", 2)) continue;      /* CD drives */
        char *model = line + used;
        model[strcspn(model, "\n")] = 0;
        char *ro = strstr(model, " (ro)");
        if (ro && !ro[5]) {
            d->readonly = true;
            *ro = 0;
        }
        if (strcmp(model, "-")) {
            size_t ml = strlen(model) < sizeof d->model - 1 ? strlen(model) : sizeof d->model - 1;
            memcpy(d->model, model, ml);
            d->model[ml] = 0;
        }
        d->sectors = sectors;
        d->block = block;
        memcpy(d->dev, "/dev/", 5);
        memcpy(d->dev + 5, d->name, strlen(d->name) + 1);
        int fd = open(d->dev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            d->gpt_state = -1;
            snprintf(d->gpt_why, sizeof d->gpt_why, "%s", ko_strerror(errno));
        } else {
            if (block != 512) {
                d->gpt_state = -1;
                snprintf(d->gpt_why, sizeof d->gpt_why, "%u바이트 섹터 디스크는 아직 설치하지 못합니다", block);
                gpt_pread(fd, d->g.mbr, GPT_SECTOR, 0);
            } else {
                d->gpt_state = gpt_read(fd, sectors, &d->g, d->gpt_why, sizeof d->gpt_why);
                if (d->gpt_state == 1) gpt_pread(fd, d->g.mbr, GPT_SECTOR, 0);
            }
            close(fd);
        }
        d->mounted = disk_mounted(d->name, d->mounted_what, sizeof d->mounted_what);
        n_idisks++;
    }
    fclose(f);
    boot_disks();
}

/* ---- one partition, described ---- */

struct pinfo {
    const char *type;           /* the type's name, or its GUID */
    char guid[37];
    struct gpt_fsinfo fs;
    bool esp, windows, linux_, ditto;
    const char *why_not;        /* NULL when mode (b) may take it */
};

static void describe(const struct idisk *d, const struct gpt_part *p, struct pinfo *pi)
{
    memset(pi, 0, sizeof *pi);
    gpt_guid_format(p->type, pi->guid);
    const struct gpt_type_name *t = gpt_type_of(p->type);
    pi->type = t ? t->name : pi->guid;
    int fd = open(d->dev, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        gpt_probe(fd, p->first, p->last - p->first + 1, &pi->fs);
        close(fd);
    } else {
        gpt_probe_buf(NULL, 0, &pi->fs);
    }
    enum gpt_kind k = t ? t->kind : GK_OTHER;
    pi->esp = k == GK_ESP;
    pi->linux_ = k == GK_LINUX || k == GK_BIOS_BOOT || pi->fs.linuxish;
    pi->ditto = k == GK_DITTO_BOOT || k == GK_DITTO_ROOT;
    pi->windows = k == GK_WINDOWS || (k == GK_MSDATA && (pi->fs.fs == FS_NTFS || pi->fs.fs == FS_NTFS_LOCKED)) ||
                  (!t && (pi->fs.fs == FS_NTFS || pi->fs.fs == FS_NTFS_LOCKED));
    if (pi->esp) pi->why_not = "EFI 시스템 파티션은 지우지 않습니다 (모든 운영 체제가 여기서 켜집니다)";
    else if (pi->linux_) pi->why_not = "리눅스 파티션은 지우지 않습니다";
    else if (d->boot) pi->why_not = "Ditto가 켜진 디스크입니다";
}

/* --porcelain: what the installer app (user/win/dinstall.c) reads instead
 * of the tables: one record a line, its fields split by tabs (a tab or a
 * newline inside a field becomes a space).  table_tag names the table a
 * "row" belongs to (before, after). */
static bool porcelain;
static const char *table_tag = "list";

static const char *pf(const char *s)
{
    static char buf[8][400];
    static int k;
    char *b = buf[k++ % 8];
    size_t n = 0;
    for (; s && *s && n + 1 < sizeof buf[0]; s++) b[n++] = *s == '\t' || *s == '\n' ? ' ' : *s;
    b[n] = 0;
    return b;
}

/* The table as records: "row TAG DEV SECTORS SIZE TYPE FS NAME FLAGS WHY",
 * in disk order, a free range as DEV "-" and TYPE "free".  FLAGS: esp,
 * windows, linux, ditto, new (made by the plan); WHY: why mode (b) may
 * not take the partition, empty when it may. */
static void print_rows(const struct idisk *d, const struct gpt *g, int mark_from, int mark_to)
{
    struct gpt_range fr[GPT_MAX_ENTRIES + 1];
    int nf = gpt_free_ranges(g, fr, GPT_MAX_ENTRIES + 1, GPT_ALIGN);
    int order[GPT_MAX_ENTRIES];
    for (int i = 0; i < g->n; i++) order[i] = i;
    for (int i = 1; i < g->n; i++)
        for (int k = i; k > 0 && g->part[order[k]].first < g->part[order[k - 1]].first; k--) {
            int t = order[k];
            order[k] = order[k - 1];
            order[k - 1] = t;
        }
    int f = 0;
    for (int oi = 0; oi <= g->n; oi++) {
        uint64_t lim = oi < g->n ? g->part[order[oi]].first : UINT64_MAX;
        for (; f < nf && fr[f].first < lim; f++) {
            uint64_t n = fr[f].last - fr[f].first + 1;
            say("row\t%s\t-\t%llu\t%s\tfree\t\t\tfree\t\n", table_tag, (unsigned long long)n, human(n));
        }
        if (oi == g->n) break;
        const struct gpt_part *p = &g->part[order[oi]];
        struct pinfo pi;
        describe(d, p, &pi);
        char name[160] = "", flags[64] = "";
        snprintf(name, sizeof name, "%s%s%s%s%s", p->name, p->name[0] && pi.fs.label[0] ? " " : "",
                 pi.fs.label[0] ? "[" : "", pi.fs.label, pi.fs.label[0] ? "]" : "");
        snprintf(flags, sizeof flags, "%s%s%s%s%s", pi.esp ? "esp," : "", pi.windows ? "windows," : "",
                 pi.linux_ ? "linux," : "", pi.ditto ? "ditto," : "",
                 mark_from && p->no >= mark_from && p->no <= mark_to ? "new," : "");
        if (flags[0]) flags[strlen(flags) - 1] = 0;
        uint64_t n = p->last - p->first + 1;
        say("row\t%s\t%s\t%llu\t%s\t%s\t%s\t%s\t%s\t%s\n", table_tag, pname(d->name, p->no), (unsigned long long)n,
            human(n), pf(pi.type), pf(pi.fs.name[0] ? pi.fs.name : "-"), pf(name), flags, pf(pi.why_not));
    }
}

static void print_table(const struct idisk *d, const struct gpt *g, int mark_from, int mark_to)
{
    if (porcelain) {
        print_rows(d, g, mark_from, mark_to);
        return;
    }
    say("    %-14s %10s  %-26s %-14s %s\n", "장치", "크기", "종류", "파일 시스템", "이름 / 표시");
    struct gpt_range fr[GPT_MAX_ENTRIES + 1];
    int nf = gpt_free_ranges(g, fr, GPT_MAX_ENTRIES + 1, GPT_ALIGN);
    /* partitions and free ranges in disk order */
    int order[GPT_MAX_ENTRIES];
    for (int i = 0; i < g->n; i++) order[i] = i;
    for (int i = 1; i < g->n; i++)
        for (int k = i; k > 0 && g->part[order[k]].first < g->part[order[k - 1]].first; k--) {
            int t = order[k];
            order[k] = order[k - 1];
            order[k - 1] = t;
        }
    int f = 0;
    for (int oi = 0; oi <= g->n; oi++) {
        uint64_t lim = oi < g->n ? g->part[order[oi]].first : UINT64_MAX;
        for (; f < nf && fr[f].first < lim; f++)
            say("    %-14s %10s  %s\n", "(빈 공간)", human(fr[f].last - fr[f].first + 1), "");
        if (oi == g->n) break;
        const struct gpt_part *p = &g->part[order[oi]];
        struct pinfo pi;
        describe(d, p, &pi);
        char marks[256] = "";
        if (p->name[0]) snprintf(marks, sizeof marks, "%s", p->name);
        if (pi.fs.label[0]) snprintf(marks + strlen(marks), sizeof marks - strlen(marks), "%s[%s]", marks[0] ? " " : "", pi.fs.label);
        if (pi.esp) snprintf(marks + strlen(marks), sizeof marks - strlen(marks), "  ← EFI 시스템 파티션");
        if (pi.windows) snprintf(marks + strlen(marks), sizeof marks - strlen(marks), "  ← 윈도우로 보임");
        if (pi.linux_) snprintf(marks + strlen(marks), sizeof marks - strlen(marks), "  ← 리눅스");
        if (mark_from && p->no >= mark_from && p->no <= mark_to)
            snprintf(marks + strlen(marks), sizeof marks - strlen(marks), "  ← 새로 만듦");
        say("    %-14s %10s  %-26s %-14s %s\n", pname(d->name, p->no), human(p->last - p->first + 1), pi.type,
            pi.fs.name[0] ? pi.fs.name : "-", marks);
    }
}

/* Running from a Ditto USB stick: a disk with Ditto's own MBR layout is
 * the one Ditto started from. */
static bool on_stick(void)
{
    for (int i = 0; i < n_idisks; i++)
        if (idisks[i].boot && !memcmp(idisks[i].g.mbr + DITTO_MBR_MAGIC, "DTMB", 4)) return true;
    return false;
}

/* --list --porcelain: "live 0|1", then for each disk
 * "disk NAME SECTORS SIZE TRANSPORT MODEL STATE WHY" (STATE ok, nogpt
 * (only the whole disk can be used), bad, boot, readonly, mounted; WHY in
 * words) and its rows (print_rows). */
static void list_porcelain(void)
{
    say("live\t%d\n", on_stick() ? 1 : 0);
    for (int i = 0; i < n_idisks; i++) {
        const struct idisk *d = &idisks[i];
        const char *state = "ok", *why = "";
        if (d->boot) state = "boot", why = "Ditto가 켜진 디스크입니다 (설치 대상 아님)";
        else if (d->readonly) state = "readonly", why = "쓰기 금지입니다";
        else if (d->mounted) state = "mounted", why = d->mounted_what;
        else if (d->block != 512 || d->gpt_state < 0) state = "bad", why = d->gpt_why;
        else if (d->gpt_state > 0) state = "nogpt", why = d->gpt_why;
        say("disk\t%s\t%llu\t%s\t%s\t%s\t%s\t%s\n", d->name, (unsigned long long)d->sectors, human(d->sectors),
            pf(d->transport), pf(d->model[0] ? d->model : "(모델 모름)"), state, pf(why));
        if (!d->gpt_state) print_rows(d, &d->g, 0, 0);
    }
}

static void list_disks(void)
{
    if (porcelain) {
        list_porcelain();
        return;
    }
    say("디스크:\n");
    for (int i = 0; i < n_idisks; i++) {
        const struct idisk *d = &idisks[i];
        say("\n  %s  %s  %s  %s%s%s\n", d->dev, human(d->sectors), d->transport, d->model[0] ? d->model : "(모델 모름)",
            d->boot ? "   ← Ditto가 켜진 디스크 (설치 대상 아님)" : "", d->readonly ? "   (쓰기 금지)" : "");
        if (d->mounted) say("    붙어 있는 파티션이 있습니다: %s\n", d->mounted_what);
        if (d->gpt_state) {
            say("    %s\n", d->gpt_why);
            continue;
        }
        print_table(d, &d->g, 0, 0);
    }
}

/* ---- the plan ---- */

enum imode { MODE_NONE, MODE_FREE, MODE_REPLACE, MODE_WHOLE };

struct plan {
    enum imode mode;
    struct idisk *d;
    struct gpt after;
    uint64_t first, last;           /* the range Ditto takes (boot, root) */
    int boot_no, root_no, esp_no;
    bool new_esp;
    uint64_t esp_first, esp_last;
    int removed[GPT_MAX_ENTRIES], nremoved;
    uint8_t boot_uuid[16], root_uuid[16], esp_uuid[16];
};

static bool gpt_copy(struct gpt *dst, const struct gpt *src)
{
    *dst = *src;
    size_t n = (size_t)src->count * src->esize;
    dst->raw = malloc(n);
    if (!dst->raw) return false;
    memcpy(dst->raw, src->raw, n);
    return true;
}

static void refuse(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void refuse(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "ditto install: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n아무것도 쓰지 않았습니다.\n");
    va_end(ap);
    exit(1);
}

/* Ditto's two partitions in [first, last] of p->after. */
static void place_ditto(struct plan *p, uint64_t first, uint64_t last)
{
    if (last < first || last - first + 1 < INST_MIN)
        refuse("자리가 모자랍니다: %s가 있어야 하는데 %s뿐입니다", human(INST_MIN), human(last >= first ? last - first + 1 : 0));
    p->first = first;
    p->last = last;
    p->boot_no = gpt_free_slot(&p->after, 15);
    if (!p->boot_no || !gpt_add(&p->after, p->boot_no, GPT_TYPE_DITTO_BOOT, first, first + INST_BOOT_SECTORS - 1,
                                "Ditto boot", p->boot_uuid))
        refuse("GPT에 빈 항목이 없습니다 (Ditto는 1~15번만 씁니다)");
    p->root_no = gpt_free_slot(&p->after, 15);
    if (!p->root_no || !gpt_add(&p->after, p->root_no, GPT_TYPE_DITTO_ROOT, first + INST_BOOT_SECTORS, last, "Ditto root",
                                p->root_uuid))
        refuse("GPT에 빈 항목이 없습니다 (Ditto는 1~15번만 씁니다)");
}

static int find_esp(const struct idisk *d, const struct gpt *g)
{
    for (int i = 0; i < g->n; i++) {
        struct pinfo pi;
        describe(d, &g->part[i], &pi);
        if (pi.esp) {
            if (pi.fs.fs != FS_FAT) refuse("%s는 EFI 시스템 파티션인데 FAT이 아닙니다 (%s)", pname(d->name, g->part[i].no), pi.fs.name[0] ? pi.fs.name : "알 수 없음");
            return g->part[i].no;
        }
    }
    return 0;
}

static void make_plan(struct plan *p, enum imode mode, struct idisk *d, int free_pick, char **parts, int nparts)
{
    memset(p, 0, sizeof *p);
    p->mode = mode;
    p->d = d;
    if (mode == MODE_WHOLE) {
        if (!gpt_fresh(&p->after, d->sectors)) refuse("메모리나 난수가 없습니다");
        p->new_esp = true;
        p->esp_no = 1;
        p->esp_first = GPT_ALIGN;
        p->esp_last = GPT_ALIGN + INST_ESP_SECTORS - 1;
        if (!gpt_add(&p->after, 1, GPT_TYPE_ESP, p->esp_first, p->esp_last, "EFI system partition", p->esp_uuid))
            refuse("메모리나 난수가 없습니다");
        place_ditto(p, p->esp_last + 1, p->after.last_usable / GPT_ALIGN * GPT_ALIGN - 1);
        return;
    }
    if (d->gpt_state) refuse("%s: %s", d->dev, d->gpt_why);
    if (!gpt_copy(&p->after, &d->g)) refuse("메모리가 모자랍니다");
    p->esp_no = find_esp(d, &d->g);
    if (!p->esp_no)
        refuse("%s에 EFI 시스템 파티션이 없습니다. 디스크 전체(--whole)로 설치하거나, 다른 운영 체제의 EFI 파티션이 있는 디스크를 고르세요", d->dev);
    if (mode == MODE_FREE) {
        struct gpt_range fr[GPT_MAX_ENTRIES + 1];
        int nf = gpt_free_ranges(&d->g, fr, GPT_MAX_ENTRIES + 1, GPT_ALIGN);
        if (!nf) refuse("%s에 빈 공간이 없습니다. 리눅스의 GParted 등으로 파티션을 줄여 빈 공간을 만들거나, --replace / --whole을 쓰세요", d->dev);
        int pick = 0;
        if (free_pick > 0) {
            if (free_pick > nf) refuse("빈 공간은 %d곳뿐입니다", nf);
            pick = free_pick - 1;
        } else {
            for (int i = 1; i < nf; i++)
                if (fr[i].last - fr[i].first > fr[pick].last - fr[pick].first) pick = i;
        }
        place_ditto(p, fr[pick].first, fr[pick].last);
        return;
    }
    /* MODE_REPLACE */
    uint64_t lo = UINT64_MAX, hi = 0;
    for (int i = 0; i < nparts; i++) {
        const char *name = parts[i];
        if (!strncmp(name, "/dev/", 5)) name += 5;
        const struct gpt_part *gp = NULL;
        for (int k = 0; k < d->g.n; k++)
            if (!strcmp(pname(d->name, d->g.part[k].no), name)) gp = &d->g.part[k];
        if (!gp) refuse("%s: %s에 그런 파티션이 없습니다", parts[i], d->dev);
        struct pinfo pi;
        describe(d, gp, &pi);
        if (pi.why_not) refuse("%s는 고를 수 없습니다: %s", name, pi.why_not);
        for (int k = 0; k < p->nremoved; k++)
            if (p->removed[k] == gp->no) refuse("%s를 두 번 적었습니다", name);
        p->removed[p->nremoved++] = gp->no;
        if (gp->first < lo) lo = gp->first;
        if (gp->last > hi) hi = gp->last;
    }
    if (!p->nremoved) refuse("바꿀 파티션을 적어 주세요: --replace nvme0n1p3");
    for (int i = 0; i < p->nremoved; i++) gpt_remove(&p->after, p->removed[i]);
    /* the freed room, with the free space on either side: one free range must hold them all */
    struct gpt_range fr[GPT_MAX_ENTRIES + 1];
    int nf = gpt_free_ranges(&p->after, fr, GPT_MAX_ENTRIES + 1, GPT_ALIGN);
    int hit = -1;
    for (int i = 0; i < nf; i++)
        if (fr[i].first <= (lo + GPT_ALIGN - 1) / GPT_ALIGN * GPT_ALIGN && hi / GPT_ALIGN * GPT_ALIGN - 1 <= fr[i].last) hit = i;
    if (hit < 0) refuse("고른 파티션들이 붙어 있지 않습니다 (사이에 다른 파티션이 있음). 하나씩, 또는 붙어 있는 것끼리 고르세요");
    place_ditto(p, fr[hit].first, fr[hit].last);
}

/* One line of what the plan does: "    - ..." or, --porcelain, "do ...". */
static void plan_do(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void plan_do(const char *fmt, ...)
{
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (porcelain) say("do\t%s\n", pf(line));
    else say("    - %s\n", line);
}

static void show_plan(const struct plan *p)
{
    const struct idisk *d = p->d;
    if (porcelain) say("plan\t%s\t%s\t%s\t%s\n", d->name, human(d->sectors), pf(d->transport), pf(d->model));
    else say("\n%s (%s, %s %s)\n", d->dev, human(d->sectors), d->transport, d->model);
    if (!porcelain) say("\n  지금:\n");
    table_tag = "before";
    if (p->mode == MODE_WHOLE && d->gpt_state) {
        if (porcelain) say("row\tbefore\t-\t%llu\t%s\tnone\t\t%s\t\t\n", (unsigned long long)d->sectors, human(d->sectors), pf(d->gpt_why));
        else say("    (%s)\n", d->gpt_why);
    } else {
        print_table(d, &d->g, 0, 0);
    }
    if (!porcelain) say("\n  설치한 뒤:\n");
    table_tag = "after";
    int lo = p->boot_no < p->root_no ? p->boot_no : p->root_no, hi = p->boot_no > p->root_no ? p->boot_no : p->root_no;
    print_table(d, &p->after, p->mode == MODE_WHOLE ? 1 : lo, hi);
    table_tag = "list";
    if (!porcelain) say("\n  하는 일:\n");
    switch (p->mode) {
    case MODE_FREE:
        plan_do("빈 공간 %s에 Ditto 파티션 둘을 만듭니다. 다른 파티션은 그대로입니다.", human(p->last - p->first + 1));
        break;
    case MODE_REPLACE:
        for (int i = 0; i < p->nremoved; i++) {
            const struct gpt_part *gp = NULL;
            for (int k = 0; k < d->g.n; k++)
                if (d->g.part[k].no == p->removed[i]) gp = &d->g.part[k];
            struct pinfo pi;
            describe(d, gp, &pi);
            plan_do("%s (%s, %s%s)를 지웁니다. 안의 파일은 모두 사라집니다.", pname(d->name, gp->no),
                    human(gp->last - gp->first + 1), pi.fs.name[0] ? pi.fs.name : pi.type, pi.windows ? ", 윈도우로 보임" : "");
        }
        plan_do("그 자리(옆의 빈 공간 포함 %s)에 Ditto 파티션 둘을 만듭니다. 다른 파티션은 그대로입니다.",
                human(p->last - p->first + 1));
        break;
    case MODE_WHOLE:
        plan_do("디스크 전체를 새 GPT로 덮어씁니다. 지금 디스크에 있는 것은 모두 사라집니다.");
        plan_do("새 EFI 시스템 파티션(%s)을 만듭니다.", human(INST_ESP_SECTORS));
        break;
    default: break;
    }
    plan_do("%s: Ditto 부트 (부트 메뉴와 커널, %s)", pname(d->name, p->boot_no), human(INST_BOOT_SECTORS));
    plan_do("%s: Ditto 루트 (DittoFS, %s)", pname(d->name, p->root_no), human(p->last - p->first + 1 - INST_BOOT_SECTORS));
    plan_do("%s (EFI 시스템 파티션)의 \\EFI\\Ditto\\ 에 Ditto의 UEFI 로더를 넣습니다. 다른 폴더는 건드리지 않습니다.",
            pname(d->name, p->esp_no));
    plan_do("펌웨어 부팅 순서 맨 앞에 \"Ditto\"를 넣습니다 (할 수 있으면).");
}

/* The typed confirmations a plan asks for, in order: what is said, and
 * what must be typed back.  The command asks them (confirm_typed), and
 * --dry-run --porcelain lists them ("confirm WHAT EXPECT"), so the app
 * asks the same. */
struct confirm { char what[200]; char expect[48]; };

static int plan_confirms(const struct plan *p, struct confirm *c, int max)
{
    const struct idisk *d = p->d;
    int n = 0;
    switch (p->mode) {
    case MODE_FREE:
        snprintf(c[n].what, sizeof c[n].what, "위 계획대로 빈 공간에 Ditto를 설치합니다.");
        snprintf(c[n++].expect, sizeof c[0].expect, "%s", d->name);
        break;
    case MODE_REPLACE:
        for (int i = 0; i < p->nremoved && n < max; i++) {
            snprintf(c[n].what, sizeof c[n].what, "%s를 지우고 그 자리에 Ditto를 설치합니다. 되돌릴 수 없습니다.",
                     pname(d->name, p->removed[i]));
            snprintf(c[n++].expect, sizeof c[0].expect, "%s", pname(d->name, p->removed[i]));
        }
        break;
    case MODE_WHOLE:
        snprintf(c[n].what, sizeof c[n].what, "디스크 전체를 지우고 Ditto만 설치합니다. 다른 운영 체제와 파일이 모두 사라집니다.");
        snprintf(c[n++].expect, sizeof c[0].expect, "%s", d->name);
        snprintf(c[n].what, sizeof c[n].what, "정말로 지웁니까? 되돌릴 수 없습니다.");
        snprintf(c[n++].expect, sizeof c[0].expect, "지웁니다");
        break;
    default: break;
    }
    return n;
}

/* A line from the console, without its newline; false at the end of input. */
static bool ask_line(const char *prompt, char *buf, size_t len)
{
    say("%s", prompt);
    if (!fgets(buf, (int)len, stdin)) {
        say("\n");
        return false;
    }
    buf[strcspn(buf, "\r\n")] = 0;
    return true;
}

static void confirm_typed(const char *what, const char *expect)
{
    char buf[128];
    say("\n%s\n", what);
    char prompt[160];
    snprintf(prompt, sizeof prompt, "  계속하려면 %s 를 그대로 적으세요 (그만두려면 Enter): ", expect);
    if (!ask_line(prompt, buf, sizeof buf) || strcmp(buf, expect)) refuse("적은 것이 '%s'와 다릅니다. 그만둡니다", expect);
}

/* ---- writing ---- */

static void run_or_fail(char *const argv[], const char *what)
{
    pid_t pid = fork();
    if (pid == 0) {
        execv(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st))
        fail("%s에 실패했습니다 (%s)", what, argv[0]);
}

static const char *find_tool(const char *name)
{
    static char p[128];
    static const char *const dirs[] = { "/usr/lib/ditto/sbin", "/usr/lib/ditto/bin", "/run/ditto/system/sbin",
                                        "/sbin", "/bin", NULL };
    for (int i = 0; dirs[i]; i++) {
        snprintf(p, sizeof p, "%s/%s", dirs[i], name);
        if (access(p, X_OK) == 0) return p;
    }
    fail("%s를 찾지 못했습니다", name);
}

static void wait_dev(const char *dev, uint64_t sectors)
{
    for (int i = 0; i < 50; i++) {
        int fd = open(dev, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            uint64_t bytes = 0;
            bool ok = ioctl(fd, BLKGETSIZE64, &bytes) == 0 && bytes == sectors * SECTOR;
            close(fd);
            if (ok) return;
        }
        usleep(100000);
    }
    fail("%s가 새 크기(%s)로 보이지 않습니다", dev, human(sectors));
}

/* FAT32 on a new ESP (mode c): the boot sector and its copy, FSInfo,
 * two FATs and an empty root directory; files go in through the kernel's
 * FAT driver afterwards. */
static void format_esp(int fd, uint64_t lba, uint64_t sectors)
{
    const uint32_t spc = 8, reserved = 32, nfats = 2;   /* 4 KiB clusters */
    /* the FAT sized for every cluster the partition could hold, a little more than it does */
    uint64_t fatsz = ((sectors / spc + 2) * 4 + SECTOR - 1) / SECTOR;
    uint64_t clusters = (sectors - reserved - nfats * fatsz) / spc;
    if (clusters < 65525) fail("EFI 파티션이 FAT32에 너무 작습니다");
    uint8_t bs[SECTOR] = {0};
    memcpy(bs, "\xEB\x58\x90" "MSWIN4.1", 11);
    bs[11] = 0x00, bs[12] = 0x02;               /* 512 bytes a sector */
    bs[13] = (uint8_t)spc;
    bs[14] = reserved & 0xFF, bs[15] = reserved >> 8;
    bs[16] = nfats;
    bs[21] = 0xF8;
    bs[24] = 63, bs[26] = 255;
    put32(bs + 28, (uint32_t)lba);
    put32(bs + 32, (uint32_t)sectors);
    put32(bs + 36, (uint32_t)fatsz);
    put32(bs + 44, 2);                          /* the root's cluster */
    bs[48] = 1, bs[50] = 6;                     /* FSInfo, backup boot sector */
    bs[64] = 0x80, bs[66] = 0x29;
    uint8_t rnd[4] = {0};
    int ufd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd >= 0) {
        if (read(ufd, rnd, 4) != 4) {}
        close(ufd);
    }
    memcpy(bs + 67, rnd, 4);
    memcpy(bs + 71, "EFI        ", 11);
    memcpy(bs + 82, "FAT32   ", 8);
    bs[510] = 0x55, bs[511] = 0xAA;
    uint8_t fsinfo[SECTOR] = {0};
    put32(fsinfo, 0x41615252);
    put32(fsinfo + 484, 0x61417272);
    put32(fsinfo + 488, 0xFFFFFFFF);           /* free count and next free: unknown, to be counted */
    put32(fsinfo + 492, 0xFFFFFFFF);
    fsinfo[510] = 0x55, fsinfo[511] = 0xAA;
    /* the reserved sectors and both FATs, zeroed, then the root cluster */
    uint64_t meta = reserved + nfats * fatsz + spc;
    uint8_t *z = xmalloc(1 << 20);
    memset(z, 0, 1 << 20);
    for (uint64_t s = 0; s < meta; s += 2048) {
        uint64_t n = meta - s < 2048 ? meta - s : 2048;
        pwrite_all(fd, z, n * SECTOR, (lba + s) * SECTOR, "EFI 파티션");
    }
    free(z);
    pwrite_all(fd, bs, SECTOR, lba * SECTOR, "EFI 파티션");
    pwrite_all(fd, fsinfo, SECTOR, (lba + 1) * SECTOR, "EFI 파티션");
    pwrite_all(fd, bs, SECTOR, (lba + 6) * SECTOR, "EFI 파티션");
    pwrite_all(fd, fsinfo, SECTOR, (lba + 7) * SECTOR, "EFI 파티션");
    uint8_t fat[12];
    put32(fat, 0x0FFFFFF8), put32(fat + 4, 0x0FFFFFFF), put32(fat + 8, 0x0FFFFFFF);
    for (uint32_t i = 0; i < nfats; i++) pwrite_all(fd, fat, sizeof fat, (lba + reserved + i * fatsz) * SECTOR, "EFI 파티션");
    if (fsync(fd) < 0) fail("fsync: %s", ko_strerror(errno));
}

/* What goes in the boot partition, from the stick's menu or --from. */
struct payload {
    struct entry e;                 /* the kernel's fields; its LBAs are set at the target */
    uint8_t *kernel, *initrd, *mbr, *loader, *efi;
    size_t kernel_size, initrd_size, mbr_size, loader_size, efi_size;
    char from[128];
};

static bool read_esp_file(const char *dev, const char *path, uint8_t **data, size_t *size)
{
    mkdir(INST_ESP_DIR, 0700);
    if (mount(dev, INST_ESP_DIR, "vfat", MS_RDONLY, NULL) < 0) return false;
    char p[256];
    snprintf(p, sizeof p, "%s/%s", INST_ESP_DIR, path);
    *data = read_path(p, size);
    umount(INST_ESP_DIR);
    return *data != NULL;
}

static void payload_from_disk(struct payload *pl, const char *dev)
{
    struct disk d;
    open_disk(&d, dev, false);
    if (!d.v2 || !d.n) fail("%s: 부트 메뉴가 없는 옛 Ditto 디스크입니다. --from 으로 업데이트 파일을 주세요", dev);
    uint32_t running = booted_serial();
    int pick = (int)d.def;
    for (uint32_t i = 0; i < d.n; i++)
        if (running && d.e[i].serial == running) pick = (int)i;
    pl->e = d.e[pick];
    pl->kernel = xmalloc(pl->e.kernel_bytes);
    pl->kernel_size = pl->e.kernel_bytes;
    pread_all(d.fd, pl->kernel, pl->kernel_size, pl->e.kernel_lba * SECTOR, dev);
    if (crc32(pl->kernel, pl->kernel_size) != pl->e.kernel_crc) fail("%s: 메뉴의 커널이 망가졌습니다 (CRC)", dev);
    pl->initrd_size = pl->e.initrd_bytes;
    pl->initrd = xmalloc(pl->initrd_size ? pl->initrd_size : 1);
    if (pl->initrd_size) pread_all(d.fd, pl->initrd, pl->initrd_size, pl->e.initrd_lba * SECTOR, dev);
    if (pl->initrd_size && crc32(pl->initrd, pl->initrd_size) != pl->e.initrd_crc) fail("%s: 메뉴의 initramfs가 망가졌습니다 (CRC)", dev);
    pl->mbr = xmalloc(SECTOR);
    memcpy(pl->mbr, d.mbr, SECTOR);
    pl->mbr_size = DITTO_MBR_DAP;
    pl->loader = xmalloc(sizeof d.loader);
    memcpy(pl->loader, d.loader, sizeof d.loader);
    pl->loader_size = sizeof d.loader;
    int esp = 0;
    for (int i = 0; i < 4; i++)
        if (d.part[i].type == DITTO_PART_ESP) esp = i + 1;
    /* a disk Ditto was installed on: its \EFI\Ditto\ */
    bool got = false;
    for (int i = 0; d.gpt && i < d.n_esp && !got; i++)
        got = read_esp_file(part_dev(&d, d.esp_no[i]), "EFI/Ditto/dittox64.efi", &pl->efi, &pl->efi_size);
    if (!got && (!esp || !read_esp_file(part_dev(&d, esp), "EFI/BOOT/BOOTX64.EFI", &pl->efi, &pl->efi_size)))
        fail("%s: EFI 파티션에서 BOOTX64.EFI를 읽지 못했습니다", dev);
    snprintf(pl->from, sizeof pl->from, "%s (%s)", dev, pl->e.name);
    close(d.fd);
}

static void payload_from_source(struct payload *pl, const char *src)
{
    struct source s;
    load_source(src, NULL, &s);
    const struct item *k = &s.it[IT_KERNEL], *ird = &s.it[IT_INITRD];
    struct kernel_info ki;
    if (!multiboot(k->data, k->size, &ki)) fail("%s: 커널에 Multiboot 머리가 없습니다", src);
    if (!s.it[IT_LOADER].data || !s.it[IT_EFI].data || !s.it[IT_MBR].data)
        fail("%s: 부트로더(mbr.bin, loader.bin, BOOTX64.EFI)가 다 있어야 합니다", src);
    memset(&pl->e, 0, sizeof pl->e);
    pl->kernel = k->data + ki.start;
    pl->kernel_size = ki.size;
    pl->e.kernel_bytes = (uint32_t)ki.size;
    pl->e.load_addr = ki.load_addr;
    pl->e.bss_end = ki.bss_end;
    pl->e.entry = ki.entry;
    pl->e.kernel_crc = crc32(pl->kernel, ki.size);
    pl->initrd = ird->data;
    pl->initrd_size = ird->size;
    pl->e.initrd_bytes = (uint32_t)ird->size;
    pl->e.initrd_crc = crc32(ird->data, ird->size);
    pl->e.serial = 1;
    snprintf(pl->e.name, sizeof pl->e.name, "%s", s.label[0] ? s.label : "Ditto");
    pl->mbr = s.it[IT_MBR].data, pl->mbr_size = s.it[IT_MBR].size;
    pl->loader = s.it[IT_LOADER].data, pl->loader_size = s.it[IT_LOADER].size;
    pl->efi = s.it[IT_EFI].data, pl->efi_size = s.it[IT_EFI].size;
    if (pl->mbr_size > DITTO_MBR_DAP || pl->loader_size > DITTO_LOADER_SECTORS * SECTOR) fail("%s: 부트로더가 너무 큽니다", src);
    snprintf(pl->from, sizeof pl->from, "%s (%s)", src, pl->e.name);
}

/* The command line for the installed Ditto: the stick's, without what
 * names a disk or a boot (the loaders add ditto.boot=), with the root. */
static void install_cmdline(char *out, size_t len, const char *from, const uint8_t root_uuid[16])
{
    char guid[37];
    gpt_guid_format(root_uuid, guid);
    size_t k = 0;
    out[0] = 0;
    for (const char *p = from; *p;) {
        while (*p == ' ') p++;
        size_t wl = strcspn(p, " ");
        if (wl && strncmp(p, "ditto.root=", 11) && strncmp(p, "ditto.boot=", 11) && strncmp(p, "ditto.update", 12) &&
            k + wl + 2 < len) {
            if (k) out[k++] = ' ';
            memcpy(out + k, p, wl);
            k += wl;
            out[k] = 0;
        }
        p += wl;
    }
    snprintf(out + k, len - k, "%sditto.root=PARTUUID=%s", k ? " " : "", guid);
}

static void write_boot_partition(int fd, const struct plan *p, struct payload *pl)
{
    uint64_t base = p->first;
    uint64_t klba = base + DITTO_FIRST_PART_LBA;
    uint64_t ilba = klba + up(sectors_of(pl->kernel_size), ALIGN);
    if (ilba + sectors_of(pl->initrd_size) > base + INST_BOOT_SECTORS) fail("커널과 initramfs가 부트 파티션보다 큽니다");
    struct entry e = pl->e;
    e.kernel_lba = klba;
    e.initrd_lba = pl->initrd_size ? ilba : 0;
    e.serial = 1;
    install_cmdline(e.cmdline, sizeof e.cmdline, pl->e.cmdline, p->root_uuid);
    uint8_t loader[DITTO_LOADER_SECTORS * SECTOR];
    memset(loader, 0, sizeof loader);
    memcpy(loader, pl->loader, pl->loader_size);
    memset(loader + DITTO_HDR_TIMEOUT, 0, DITTO_HDR_ENTRIES + DITTO_ENTRY_SIZE * DITTO_MAX_ENTRIES - DITTO_HDR_TIMEOUT);
    put32(loader + DITTO_HDR_TIMEOUT, 3);
    put32(loader + DITTO_HDR_COUNT, 1);
    put32(loader + DITTO_HDR_DEFAULT, 0);
    entry_to(&e, loader + DITTO_HDR_ENTRIES);
    uint8_t s0[SECTOR];
    memset(s0, 0, SECTOR);
    memcpy(s0, pl->mbr, pl->mbr_size < DITTO_MBR_DAP ? pl->mbr_size : DITTO_MBR_DAP);
    uint8_t *dap = s0 + DITTO_MBR_DAP;
    dap[0] = 16;
    dap[2] = DITTO_LOADER_SECTORS;
    dap[4] = 0x00, dap[5] = 0x80;
    put64(s0 + DITTO_MBR_LOADER_LBA, base + DITTO_LOADER_A);
    memcpy(s0 + DITTO_MBR_MAGIC, "DTMB", 4);
    s0[510] = 0x55, s0[511] = 0xAA;
    struct disk dd = { .fd = fd };
    snprintf(dd.dev, sizeof dd.dev, "%s", p->d->dev);
    write_verified(&dd, pl->kernel, pl->kernel_size, klba, "커널");
    if (pl->initrd_size) write_verified(&dd, pl->initrd, pl->initrd_size, ilba, "initramfs");
    write_verified(&dd, loader, sizeof loader, base + DITTO_LOADER_A, "부트 메뉴 (A)");
    write_verified(&dd, loader, sizeof loader, base + DITTO_LOADER_B, "부트 메뉴 (B)");
    write_verified(&dd, s0, SECTOR, base, "부트 파티션의 첫 섹터");
    say("  커널 %zu KiB, initramfs %zu KiB, 명령줄: %s\n", pl->kernel_size / 1024, pl->initrd_size / 1024, e.cmdline);
}

/* ---- the root, copied ---- */

struct hlink { dev_t dev; ino_t ino; char *path; };
static struct hlink *hlinks;
static size_t n_hlinks, cap_hlinks;
static unsigned long long copied_files, copied_bytes, copy_errors;
static dev_t copy_dev;

static void copy_note(const char *path, const char *what)
{
    copy_errors++;
    if (copy_errors <= 20) fprintf(stderr, "  %s: %s: %s\n", path, what, ko_strerror(errno));
}

static void copy_attrs(const char *dst, const struct stat *st)
{
    if (lchown(dst, st->st_uid, st->st_gid) < 0 && errno != EPERM) copy_note(dst, "chown");
    if (!S_ISLNK(st->st_mode) && chmod(dst, st->st_mode & 07777) < 0) copy_note(dst, "chmod");
    struct timespec ts[2] = { st->st_atim, st->st_mtim };
    utimensat(AT_FDCWD, dst, ts, AT_SYMLINK_NOFOLLOW);
}

static bool copy_data(const char *src, const char *dst, const struct stat *st)
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return copy_note(src, "open"), false;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0) {
        close(in);
        if (errno == ENOSPC) fail("Ditto 루트에 자리가 없습니다");
        return copy_note(dst, "create"), false;
    }
    static uint8_t buf[1 << 20];
    off_t pos = 0;
    bool ok = true;
    for (;;) {
        ssize_t n = read(in, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { copy_note(src, "read"); ok = false; break; }
        if (n == 0) break;
        bool zero = true;
        for (ssize_t i = 0; i < n && zero; i++) zero = !buf[i];
        if (zero && n == (ssize_t)sizeof buf) {
            pos += n;                       /* a hole */
            continue;
        }
        for (ssize_t done = 0; done < n;) {
            ssize_t w = pwrite(out, buf + done, (size_t)(n - done), pos + done);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) {
                if (errno == ENOSPC) fail("Ditto 루트에 자리가 없습니다");
                copy_note(dst, "write");
                ok = false;
                break;
            }
            done += w;
        }
        if (!ok) break;
        pos += n;
    }
    if (ok && ftruncate(out, st->st_size) < 0) copy_note(dst, "truncate");
    close(in);
    close(out);
    copied_bytes += (unsigned long long)st->st_size;
    return ok;
}

static void copy_tree(const char *src, const char *dst, int depth)
{
    DIR *dir = opendir(src);
    if (!dir) return copy_note(src, "opendir");
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char s[4096], t[4096];
        snprintf(s, sizeof s, "%s/%s", strcmp(src, "/") ? src : "", de->d_name);
        snprintf(t, sizeof t, "%s/%s", dst, de->d_name);
        struct stat st;
        if (lstat(s, &st) < 0) {
            copy_note(s, "stat");
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (mkdir(t, 0700) < 0 && errno != EEXIST) {
                copy_note(t, "mkdir");
                continue;
            }
            /* another file system (/proc, /dev, /run, a mount): the folder only */
            if (st.st_dev == copy_dev && depth < 64) copy_tree(s, t, depth + 1);
            copy_attrs(t, &st);
            continue;
        }
        if (st.st_dev != copy_dev) continue;
        if (st.st_nlink > 1) {
            size_t i;
            for (i = 0; i < n_hlinks; i++)
                if (hlinks[i].dev == st.st_dev && hlinks[i].ino == st.st_ino) break;
            if (i < n_hlinks) {
                if (link(hlinks[i].path, t) < 0) copy_note(t, "link");
                continue;
            }
            if (n_hlinks == cap_hlinks) {
                cap_hlinks = cap_hlinks ? cap_hlinks * 2 : 256;
                hlinks = realloc(hlinks, cap_hlinks * sizeof *hlinks);
                if (!hlinks) fail("메모리가 모자랍니다");
            }
            hlinks[n_hlinks++] = (struct hlink){ st.st_dev, st.st_ino, strdup(t) };
        }
        if (S_ISREG(st.st_mode)) {
            copy_data(s, t, &st);
        } else if (S_ISLNK(st.st_mode)) {
            char target[4096];
            ssize_t n = readlink(s, target, sizeof target - 1);
            if (n < 0) {
                copy_note(s, "readlink");
                continue;
            }
            target[n] = 0;
            if (symlink(target, t) < 0) {
                copy_note(t, "symlink");
                continue;
            }
        } else if (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode) || S_ISFIFO(st.st_mode)) {
            if (mknod(t, st.st_mode, st.st_rdev) < 0) {
                copy_note(t, "mknod");
                continue;
            }
        } else {
            continue;                       /* sockets */
        }
        copy_attrs(t, &st);
        if (++copied_files % 5000 == 0) say("    파일 %llu개, %llu MiB\n", copied_files, copied_bytes >> 20);
    }
    closedir(dir);
}

static void make_root(const struct plan *p, bool copy)
{
    const char *dev = pname(p->d->dev, p->root_no);
    char *mk[] = { (char *)find_tool("mkfs.dittofs"), "-f", "-q", "-L", "Ditto", (char *)dev, NULL };
    say("  %s에 DittoFS를 만듭니다\n", dev);
    run_or_fail(mk, "mkfs.dittofs");
    if (!copy) {
        say("  Ditto가 메모리로 켜져 있어 옮길 루트가 없습니다. 처음 켤 때 새 루트를 만듭니다\n");
        return;
    }
    mkdir(INST_ROOT_DIR, 0700);
    if (mount(dev, INST_ROOT_DIR, "dittofs", 0, NULL) < 0) fail("%s를 붙이지 못했습니다: %s", dev, ko_strerror(errno));
    struct stat st;
    if (stat("/", &st) < 0) fail("/: %s", ko_strerror(errno));
    copy_dev = st.st_dev;
    say("  지금의 루트(/)를 파일 하나하나 옮깁니다 (소유자, 권한, 시간, 링크 그대로)\n");
    copy_tree("/", INST_ROOT_DIR, 0);
    copy_attrs(INST_ROOT_DIR, &st);
    sync();
    say("  파일 %llu개, %llu MiB를 옮겼습니다%s\n", copied_files, copied_bytes >> 20, copy_errors ? "" : "");
    if (copy_errors) say("  옮기지 못한 것이 %llu개 있습니다 (위에 처음 20개)\n", copy_errors);
    if (umount(INST_ROOT_DIR) < 0) fail("umount %s: %s", INST_ROOT_DIR, ko_strerror(errno));
}

/* ---- the ESP ---- */

static void write_file_verified(const char *path, const uint8_t *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0) fail("%s: %s", path, ko_strerror(errno));
    pwrite_all(fd, data, n, 0, path);
    if (fsync(fd) < 0 || close(fd) < 0) fail("%s: %s", path, ko_strerror(errno));
    size_t m;
    uint8_t *back = read_path(path, &m);
    if (!back || m != n || memcmp(back, data, n)) fail("%s: 다시 읽은 것이 다릅니다", path);
    free(back);
}

static void write_esp(const struct plan *p, const struct payload *pl)
{
    const char *dev = pname(p->d->dev, p->esp_no);
    mkdir(INST_ESP_DIR, 0700);
    if (mount(dev, INST_ESP_DIR, "vfat", 0, NULL) < 0) fail("EFI 파티션 %s를 붙이지 못했습니다: %s", dev, ko_strerror(errno));
    struct statvfs sv;
    if (statvfs(INST_ESP_DIR, &sv) == 0 && (uint64_t)sv.f_bavail * sv.f_frsize < pl->efi_size + (256 << 10)) {
        umount(INST_ESP_DIR);
        fail("EFI 파티션 %s에 자리가 모자랍니다 (%zu KiB 필요)", dev, pl->efi_size / 1024 + 256);
    }
    char path[256];
    snprintf(path, sizeof path, "%s/EFI", INST_ESP_DIR);
    if (mkdir(path, 0755) < 0 && errno != EEXIST) fail("%s: %s", path, ko_strerror(errno));
    snprintf(path, sizeof path, "%s/EFI/Ditto", INST_ESP_DIR);
    if (mkdir(path, 0755) < 0 && errno != EEXIST) fail("%s: %s", path, ko_strerror(errno));
    snprintf(path, sizeof path, "%s/EFI/Ditto/dittox64.efi", INST_ESP_DIR);
    write_file_verified(path, pl->efi, pl->efi_size);
    char boot[37], cfg[512];
    gpt_guid_format(p->boot_uuid, boot);
    snprintf(cfg, sizeof cfg,
             "# Ditto's UEFI boot loader reads this (boot/efi.c): the boot menu is in the\n"
             "# GPT partition named here (ditto install)\nbootpart=%s\ntimeout=3\n", boot);
    snprintf(path, sizeof path, "%s/EFI/Ditto/DITTO.CFG", INST_ESP_DIR);
    write_file_verified(path, (const uint8_t *)cfg, strlen(cfg));
    sync();
    if (umount(INST_ESP_DIR) < 0) fail("umount %s: %s", INST_ESP_DIR, ko_strerror(errno));
    say("  %s: \\EFI\\Ditto\\dittox64.efi (%zu KiB), \\EFI\\Ditto\\DITTO.CFG\n", dev, pl->efi_size / 1024);
}

/* ---- the firmware's boot entries (efivarfs, as on Linux: a file per
 * variable, four bytes of attributes and then the value) ---- */

/* A variable's value (*len bytes, malloc'd) and attributes.  NULL with
 * errno ENOENT when there is no such variable; NULL with another errno is
 * an error, never to be taken for "not there" (EIO once the firmware
 * faulted in a call and the kernel turned runtime services off). */
static uint8_t *efivar_get(const char *name, size_t *len, uint32_t *attrs)
{
    char p[256];
    snprintf(p, sizeof p, "%s/%s-%s", EFIVARS, name, EFI_GLOBAL);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = (64 << 10) + 8, n = 0;
    uint8_t *b = xmalloc(cap);
    ssize_t r = 0;
    while (n < cap && ((r = read(fd, b + n, cap - n)) > 0 || (r < 0 && errno == EINTR)))
        if (r > 0) n += (size_t)r;
    int e = errno;
    close(fd);
    if (r < 0 || n < 4) {
        free(b);
        errno = r < 0 ? e : EIO;
        return NULL;
    }
    if (attrs) *attrs = get32(b);
    memmove(b, b + 4, n - 4);
    *len = n - 4;
    return b;
}

static bool efivar_set(const char *name, const uint8_t *data, size_t len)
{
    char p[256];
    snprintf(p, sizeof p, "%s/%s-%s", EFIVARS, name, EFI_GLOBAL);
    uint8_t *b = xmalloc(len + 4);
    put32(b, 0x7);                  /* non-volatile, boot service and runtime access */
    memcpy(b + 4, data, len);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = fd >= 0 && write(fd, b, len + 4) == (ssize_t)(len + 4);
    if (fd >= 0 && close(fd) < 0) ok = false;
    free(b);
    return ok;
}

static bool efivar_delete(const char *name)
{
    char p[256];
    snprintf(p, sizeof p, "%s/%s-%s", EFIVARS, name, EFI_GLOBAL);
    return unlink(p) == 0;
}

/* A load option's description (UCS-2 after the attributes and path
 * length), as UTF-8; a character outside the BMP's plain range reads '?'. */
static void load_option_desc(const uint8_t *o, size_t n, char *out, size_t len)
{
    size_t k = 0;
    for (size_t i = 6; i + 1 < n; i += 2) {
        uint16_t c = (uint16_t)(o[i] | o[i + 1] << 8);
        if (!c) break;
        if (c >= 0xD800 && c < 0xE000) c = '?';
        size_t need = c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
        if (k + need + 1 > len) break;
        if (need == 1) out[k++] = (char)c;
        else if (need == 2) out[k++] = (char)(0xC0 | c >> 6), out[k++] = (char)(0x80 | (c & 0x3F));
        else out[k++] = (char)(0xE0 | c >> 12), out[k++] = (char)(0x80 | ((c >> 6) & 0x3F)), out[k++] = (char)(0x80 | (c & 0x3F));
    }
    out[k] = 0;
}

/* UTF-8 to UCS-2 little-endian at o (no terminator); the bytes written.
   Only the BMP: a longer sequence becomes '?'. */
static size_t put_ucs2(uint8_t *o, const char *s)
{
    size_t k = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p++;
        if (c >= 0xE0 && c < 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
            c = (c & 0x0F) << 12 | (uint32_t)(p[0] & 0x3F) << 6 | (p[1] & 0x3F);
            p += 2;
        } else if (c >= 0xC0 && c < 0xE0 && (p[0] & 0xC0) == 0x80) {
            c = (c & 0x1F) << 6 | (p[0] & 0x3F);
            p += 1;
        } else if (c >= 0x80) {
            while ((*p & 0xC0) == 0x80) p++;
            c = '?';
        }
        o[k++] = (uint8_t)c, o[k++] = (uint8_t)(c >> 8);
    }
    return k;
}

/* EFI_LOAD_OPTION for \EFI\Ditto\dittox64.efi on the ESP: a hard drive
 * node (GPT, by the partition's GUID) and a file path, as efibootmgr makes. */
static size_t make_load_option(uint8_t *o, const struct gpt_part *esp, const char *desc, const char *file)
{
    size_t k = 6;
    k += put_ucs2(o + k, desc);
    o[k++] = 0, o[k++] = 0;
    size_t path = k;
    uint8_t *hd = o + k;
    hd[0] = 4, hd[1] = 1, hd[2] = 42, hd[3] = 0;
    put32(hd + 4, (uint32_t)esp->no);
    put64(hd + 8, esp->first);
    put64(hd + 16, esp->last - esp->first + 1);
    memcpy(hd + 24, esp->uuid, 16);
    hd[40] = 2, hd[41] = 2;          /* GPT, a GUID signature */
    k += 42;
    uint8_t *fp = o + k;
    size_t fl = 4 + 2 * (strlen(file) + 1);
    fp[0] = 4, fp[1] = 4, fp[2] = (uint8_t)fl, fp[3] = (uint8_t)(fl >> 8);
    size_t j = 4;
    for (const char *c = file; *c; c++) fp[j++] = (uint8_t)*c, fp[j++] = 0;
    fp[j++] = 0, fp[j++] = 0;
    k += fl;
    o[k++] = 0x7F, o[k++] = 0xFF, o[k++] = 4, o[k++] = 0;
    put32(o, 1);                    /* LOAD_OPTION_ACTIVE */
    uint16_t pl = (uint16_t)(k - path);
    o[4] = (uint8_t)pl, o[5] = (uint8_t)(pl >> 8);
    return k;
}

static void print_manual_entry(const struct plan *p)
{
    say("  펌웨어 부팅 항목은 직접 넣어 주세요. 둘 중 하나로:\n"
        "    - PC를 켤 때 F2/F12/Del 등으로 펌웨어 설정에 들어가 \"Boot\" → \"Add Boot Option\"(이름은 회사마다 조금 다름)에서\n"
        "      %s 의 \\EFI\\Ditto\\dittox64.efi 를 고르고, 맨 위로 올립니다.\n"
        "    - 리눅스에서: sudo efibootmgr --create --disk %s --part %d --label Ditto --loader '\\EFI\\Ditto\\dittox64.efi'\n",
        pname(p->d->dev, p->esp_no), p->d->dev, p->esp_no);
}

/* A firmware variable could not be read or written: say why when the
 * kernel knows (EIO: the firmware faulted, or failed, in a runtime call;
 * the kernel log says which), then how to add the entry by hand.  Every
 * disk write is done and synced before this step, so the disk boots
 * either way. */
static bool efivars_broken;          /* the firmware failed a call: leave its variables alone */

static void efivar_failed(const struct plan *p, const char *what)
{
    int e = errno;
    if (e == EIO) efivars_broken = true;
    say("  %s: %s\n", what, ko_strerror(e));
    if (e == EIO)
        say("  펌웨어가 UEFI 변수를 다루다 오류를 냈습니다. 펌웨어 변수는 더 건드리지 않습니다 (커널 로그: dmesg | grep efi).\n"
            "  설치한 것은 모두 디스크에 써 두었으니, 부팅 항목만 넣으면 됩니다.\n");
    print_manual_entry(p);
}

/* Which Boot#### variables there are, from the efivarfs folder: one
 * listing, not a firmware call for each of 65536 numbers. */
static uint8_t boot_have[0x10000];

static bool boot_numbers(void)
{
    memset(boot_have, 0, sizeof boot_have);
    DIR *d = opendir(EFIVARS);
    if (!d) return false;
    struct dirent *de;
    errno = 0;
    while ((de = readdir(d))) {
        const char *n = de->d_name;
        if (strncmp(n, "Boot", 4) || strlen(n) != 8 + 37 || strcmp(n + 8, "-" EFI_GLOBAL)) continue;
        char *end;
        char hexs[5] = { n[4], n[5], n[6], n[7], 0 };
        unsigned long v = strtoul(hexs, &end, 16);
        if (!*end) boot_have[v] = 1;
        errno = 0;
    }
    int e = errno;
    closedir(d);
    errno = e;
    return !e;
}

/* Boot#### for Ditto, first in BootOrder.  An entry of ours already there
 * (an earlier install) is reused. */
static bool add_boot_entry(const struct plan *p)
{
    struct stat st;
    if (stat(EFIVARS, &st) < 0) {
        say("  이 Ditto에서는 펌웨어 변수(%s)를 쓸 수 없습니다 (UEFI로 켜지지 않았거나 펌웨어가 런타임 서비스를 주지 않음).\n", EFIVARS);
        print_manual_entry(p);
        return false;
    }
    const struct gpt_part *esp = NULL;
    for (int i = 0; i < p->after.n; i++)
        if (p->after.part[i].no == p->esp_no) esp = &p->after.part[i];
    uint8_t opt[512];
    size_t olen = make_load_option(opt, esp, "Ditto", "\\EFI\\Ditto\\dittox64.efi");
    size_t order_len = 0;
    uint8_t *order = efivar_get("BootOrder", &order_len, NULL);
    if (!order && errno != ENOENT) {
        efivar_failed(p, "BootOrder를 읽지 못했습니다");
        return false;
    }
    int slot = -1;
    if (!boot_numbers()) {
        efivar_failed(p, "펌웨어 변수 목록을 읽지 못했습니다");
        free(order);
        return false;
    }
    for (int n = 0; n < 0x10000 && slot < 0; n++) {
        if (!boot_have[n]) continue;
        char name[16];
        snprintf(name, sizeof name, "Boot%04X", n);
        size_t len;
        uint8_t *v = efivar_get(name, &len, NULL);
        if (!v && errno != ENOENT) {
            efivar_failed(p, name);
            free(order);
            return false;
        }
        if (!v) continue;
        char desc[80];
        load_option_desc(v, len, desc, sizeof desc);
        if (!strcmp(desc, "Ditto")) slot = n;
        free(v);
    }
    for (int n = 0; n < 0x10000 && slot < 0; n++)
        if (!boot_have[n]) slot = n;
    char name[16];
    snprintf(name, sizeof name, "Boot%04X", slot);
    if (!efivar_set(name, opt, olen)) {
        char what[48];
        snprintf(what, sizeof what, "%s를 쓰지 못했습니다", name);
        efivar_failed(p, what);
        free(order);
        return false;
    }
    /* BootOrder: ours first, the rest as they were */
    uint8_t *no = xmalloc(order_len + 2);
    size_t k = 0;
    no[k++] = (uint8_t)slot, no[k++] = (uint8_t)(slot >> 8);
    for (size_t i = 0; i + 1 < order_len; i += 2)
        if ((order[i] | order[i + 1] << 8) != slot) no[k++] = order[i], no[k++] = order[i + 1];
    bool ok = efivar_set("BootOrder", no, k);
    free(no);
    free(order);
    if (!ok) {
        efivar_failed(p, "BootOrder를 쓰지 못했습니다");
        return false;
    }
    say("  펌웨어에 부팅 항목 %s \"Ditto\"를 넣고 부팅 순서 맨 앞에 두었습니다\n", name);
    return true;
}

#define WINBOOT_WHAT "윈도우 부트 관리자도 지웁니다: EFI 파티션의 \\EFI\\Microsoft 폴더와 펌웨어의 \"Windows Boot Manager\" 항목.\n" \
    "  윈도우 파티션이 남아 있어도 더는 켜지지 않습니다. 다른 폴더(리눅스의 GRUB 등)는 그대로입니다."
#define WINBOOT_EXPECT "윈도우부트지움"

/* The optional, separately confirmed step: \EFI\Microsoft and the Windows
 * Boot Manager entry. */
static void remove_windows_boot(const struct plan *p)
{
    const char *dev = pname(p->d->dev, p->esp_no);
    confirm_typed(WINBOOT_WHAT, WINBOOT_EXPECT);
    mkdir(INST_ESP_DIR, 0700);
    if (mount(dev, INST_ESP_DIR, "vfat", 0, NULL) < 0) fail("EFI 파티션 %s를 붙이지 못했습니다: %s", dev, ko_strerror(errno));
    char path[256];
    snprintf(path, sizeof path, "%s/EFI/Microsoft", INST_ESP_DIR);
    struct stat st;
    if (lstat(path, &st) == 0) {
        char *rm[] = { (char *)find_tool("rm"), "-rf", path, NULL };
        run_or_fail(rm, "rm -rf \\EFI\\Microsoft");
        say("  \\EFI\\Microsoft 를 지웠습니다\n");
    } else {
        say("  \\EFI\\Microsoft 가 없습니다\n");
    }
    sync();
    umount(INST_ESP_DIR);
    struct stat vs;
    if (stat(EFIVARS, &vs) < 0 || efivars_broken) {
        say("  펌웨어 변수를 쓸 수 없어 \"Windows Boot Manager\" 항목은 펌웨어 설정에서 지워 주세요\n");
        return;
    }
    size_t order_len = 0;
    uint8_t *order = efivar_get("BootOrder", &order_len, NULL);
    if ((!order && errno != ENOENT) || !boot_numbers()) {
        say("  펌웨어 변수를 읽지 못했습니다 (%s). \"Windows Boot Manager\" 항목은 펌웨어 설정에서 지워 주세요\n", ko_strerror(errno));
        free(order);
        return;
    }
    for (int n = 0; n < 0x10000; n++) {
        if (!boot_have[n]) continue;
        char name[16];
        snprintf(name, sizeof name, "Boot%04X", n);
        size_t len;
        uint8_t *v = efivar_get(name, &len, NULL);
        if (!v) continue;
        char desc[80];
        load_option_desc(v, len, desc, sizeof desc);
        free(v);
        if (strcmp(desc, "Windows Boot Manager")) continue;
        if (efivar_delete(name)) say("  펌웨어 항목 %s \"Windows Boot Manager\"를 지웠습니다\n", name);
        for (size_t i = 0; order && i + 1 < order_len;)
            if ((order[i] | order[i + 1] << 8) == n) {
                memmove(order + i, order + i + 2, order_len - i - 2);
                order_len -= 2;
            } else {
                i += 2;
            }
    }
    if (order) efivar_set("BootOrder", order, order_len);
    free(order);
}

/* ditto update (ditto.c), once \EFI\Ditto\ on esp is as it will stay: a
 * firmware entry "Ditto (이전)" for \EFI\Ditto\dittox64.old.efi while
 * that file is there (have_old), right after the "Ditto" entry in
 * BootOrder, and none when it is not.  Only that entry and its place in
 * BootOrder change.  A variable that cannot be read (BootOrder, or a
 * Boot#### other than "not there") stops the step with nothing written:
 * an unread BootOrder is never taken for an empty one. */
static void old_loader_entry(const struct gpt_part *esp, bool have_old)
{
    struct stat st;
    if (stat(EFIVARS, &st) < 0) {
        if (have_old)
            say("%s", TR("  펌웨어 변수를 쓸 수 없어 전 로더(dittox64.old.efi)의 부팅 항목은 넣지 않습니다 (펌웨어의 \"Boot from file\"로 켤 수 있습니다)\n",
                         "  no firmware variables here, so no boot entry for the loader before (dittox64.old.efi); the firmware's \"Boot from file\" starts it\n"));
        return;
    }
    size_t order_len = 0;
    uint8_t *order = efivar_get("BootOrder", &order_len, NULL);
    bool have_order = order != NULL;
    if (!order && errno != ENOENT) {
        say(TR("  BootOrder를 읽지 못해 \"" OLD_ENTRY_DESC "\" 항목은 그대로 둡니다: %s\n",
               "  cannot read BootOrder, so the \"" OLD_ENTRY_DESC "\" entry is left as it is: %s\n"), ko_strerror(errno));
        return;
    }
    if (!boot_numbers()) {
        say(TR("  펌웨어 변수 목록을 읽지 못해 \"" OLD_ENTRY_DESC "\" 항목은 그대로 둡니다: %s\n",
               "  cannot list the firmware variables, so the \"" OLD_ENTRY_DESC "\" entry is left as it is: %s\n"), ko_strerror(errno));
        free(order);
        return;
    }
    uint8_t opt[512];
    size_t olen = make_load_option(opt, esp, OLD_ENTRY_DESC, "\\EFI\\Ditto\\dittox64.old.efi");
    int mine = -1, main_no = -1;
    bool same = false;
    for (int n = 0; n < 0x10000; n++) {
        if (!boot_have[n]) continue;
        char name[16];
        snprintf(name, sizeof name, "Boot%04X", n);
        size_t len;
        uint8_t *v = efivar_get(name, &len, NULL);
        if (!v && errno != ENOENT) {
            say(TR("  %s를 읽지 못해 \"" OLD_ENTRY_DESC "\" 항목은 그대로 둡니다: %s\n",
                   "  cannot read %s, so the \"" OLD_ENTRY_DESC "\" entry is left as it is: %s\n"), name, ko_strerror(errno));
            free(order);
            return;
        }
        if (!v) continue;
        char desc[160];
        load_option_desc(v, len, desc, sizeof desc);
        if (!strcmp(desc, OLD_ENTRY_DESC) && mine < 0) {
            mine = n;
            same = len == olen && !memcmp(v, opt, olen);
        }
        if (!strcmp(desc, "Ditto") && main_no < 0) main_no = n;
        free(v);
    }
    char name[16];
    if (!have_old) {
        if (mine < 0) { free(order); return; }
        snprintf(name, sizeof name, "Boot%04X", mine);
        if (!efivar_delete(name)) {
            say(TR("  %s \"" OLD_ENTRY_DESC "\"를 지우지 못했습니다: %s\n", "  cannot remove %s \"" OLD_ENTRY_DESC "\": %s\n"),
                name, ko_strerror(errno));
            free(order);
            return;
        }
        size_t k = 0;
        for (size_t i = 0; i + 1 < order_len; i += 2)
            if ((order[i] | order[i + 1] << 8) != mine) order[k++] = order[i], order[k++] = order[i + 1];
        if (have_order && k != order_len && !efivar_set("BootOrder", order, k))
            say(TR("  BootOrder를 쓰지 못했습니다: %s\n", "  cannot write BootOrder: %s\n"), ko_strerror(errno));
        say(TR("  dittox64.old.efi가 없어 펌웨어 항목 %s \"" OLD_ENTRY_DESC "\"를 지웠습니다\n",
               "  no dittox64.old.efi, so the firmware entry %s \"" OLD_ENTRY_DESC "\" is removed\n"), name);
        free(order);
        return;
    }
    int slot = mine;
    for (int n = 0; n < 0x10000 && slot < 0; n++)
        if (!boot_have[n]) slot = n;
    snprintf(name, sizeof name, "Boot%04X", slot);
    if (!same && !efivar_set(name, opt, olen)) {
        say(TR("  %s \"" OLD_ENTRY_DESC "\"를 쓰지 못했습니다: %s\n", "  cannot write %s \"" OLD_ENTRY_DESC "\": %s\n"),
            name, ko_strerror(errno));
        free(order);
        return;
    }
    /* BootOrder: ours right after "Ditto" (at the end when "Ditto" is not
       in it), every other number as it was; none made when there is none */
    bool changed = false;
    if (have_order) {
        uint8_t *no = xmalloc(order_len + 2);
        size_t k = 0;
        bool placed = false;
        for (size_t i = 0; i + 1 < order_len; i += 2) {
            int v = order[i] | order[i + 1] << 8;
            if (v == slot) continue;
            no[k++] = order[i], no[k++] = order[i + 1];
            if (v == main_no && !placed) no[k++] = (uint8_t)slot, no[k++] = (uint8_t)(slot >> 8), placed = true;
        }
        if (!placed) no[k++] = (uint8_t)slot, no[k++] = (uint8_t)(slot >> 8);
        changed = k != order_len || memcmp(no, order, k);
        if (changed && !efivar_set("BootOrder", no, k)) {
            say(TR("  BootOrder를 쓰지 못했습니다: %s\n", "  cannot write BootOrder: %s\n"), ko_strerror(errno));
            changed = false;
        }
        free(no);
    }
    free(order);
    if (!same || changed)
        say(TR("  펌웨어 부팅 항목 %s \"" OLD_ENTRY_DESC "\"(\\EFI\\Ditto\\dittox64.old.efi)를 넣고 부팅 순서에서 %s 두었습니다\n",
               "  firmware boot entry %s \"" OLD_ENTRY_DESC "\" (\\EFI\\Ditto\\dittox64.old.efi) is in place, %s in the boot order\n"),
            name, main_no >= 0 ? TR("\"Ditto\" 다음에", "after \"Ditto\"") : TR("맨 끝에", "last"));
}

/* ---- the command ---- */

static struct idisk *pick_disk(const char *want)
{
    if (want) {
        const char *w = strncmp(want, "/dev/", 5) ? want : want + 5;
        for (int i = 0; i < n_idisks; i++)
            if (!strcmp(idisks[i].name, w)) return &idisks[i];
        refuse("%s: 그런 디스크가 없습니다", want);
    }
    struct idisk *only = NULL;
    int n = 0;
    for (int i = 0; i < n_idisks; i++)
        if (!idisks[i].boot && !idisks[i].readonly) only = &idisks[i], n++;
    if (n == 1) {
        say("\n설치할 디스크: %s (다른 후보가 없습니다)\n", only->dev);
        return only;
    }
    if (!n) refuse("설치할 수 있는 디스크가 없습니다");
    char buf[64];
    if (!ask_line("\n설치할 디스크의 이름을 적으세요 (예: nvme0n1): ", buf, sizeof buf) || !buf[0]) refuse("디스크를 고르지 않았습니다");
    return pick_disk(buf);
}

static int install_main(int argc, char **argv)
{
    prog = "ditto install";
    const char *disk = NULL, *from = NULL;
    enum imode mode = MODE_NONE;
    int free_pick = 0;
    bool dry = false, only_list = false, rm_windows = false, winboot_only = false;
    char *parts[16];
    int nparts = 0;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--disk") && i + 1 < argc) disk = argv[++i];
        else if (!strcmp(a, "--from") && i + 1 < argc) from = argv[++i];
        else if (!strcmp(a, "--free")) {
            mode = MODE_FREE;
            if (i + 1 < argc && argv[i + 1][0] >= '1' && argv[i + 1][0] <= '9') free_pick = atoi(argv[++i]);
        } else if (!strcmp(a, "--replace") && i + 1 < argc) {
            mode = MODE_REPLACE;
            for (char *t = strtok(argv[++i], ","); t && nparts < 16; t = strtok(NULL, ",")) parts[nparts++] = t;
        } else if (!strcmp(a, "--whole")) mode = MODE_WHOLE;
        else if (!strcmp(a, "--dry-run")) dry = true;
        else if (!strcmp(a, "--list")) only_list = true;
        else if (!strcmp(a, "--remove-windows-boot")) rm_windows = true;
        else if (!strcmp(a, "--windows-boot-only")) winboot_only = true;
        else if (!strcmp(a, "--porcelain")) porcelain = true;
        else {
            fprintf(stderr, "쓰는 법: ditto install [--list] [--disk 장치] [--free [N] | --replace 파티션[,...] | --whole]\n"
                            "                     [--dry-run] [--remove-windows-boot] [--from 업데이트파일|폴더] [--porcelain]\n"
                            "       ditto install --disk 장치 --windows-boot-only [--dry-run]\n");
            return 2;
        }
    }
    if (!dry && !only_list && geteuid() != 0) fail("관리자만 할 수 있습니다: sudo ditto install");
    scan_disks();
    list_disks();
    if (only_list) return 0;
    struct idisk *d = pick_disk(disk);
    if (d->boot) refuse("%s는 Ditto가 켜진 디스크라 설치할 수 없습니다", d->dev);
    if (d->readonly) refuse("%s는 쓰기 금지입니다", d->dev);
    if (d->mounted) refuse("%s의 파티션이 붙어 있습니다 (%s). umount 한 뒤 다시 하세요", d->dev, d->mounted_what);
    if (d->block != 512) refuse("%s: %s", d->dev, d->gpt_why);
    if (winboot_only) {
        /* the Windows Boot Manager alone, after an install: the ESP of this disk */
        if (d->gpt_state) refuse("%s: %s", d->dev, d->gpt_why);
        struct plan wp;
        memset(&wp, 0, sizeof wp);
        wp.d = d;
        wp.esp_no = find_esp(d, &d->g);
        if (!wp.esp_no) refuse("%s에 EFI 시스템 파티션이 없습니다", d->dev);
        if (dry) {
            if (porcelain) say("confirm\t%s\t%s\n", pf(WINBOOT_WHAT), WINBOOT_EXPECT);
            else say("\n%s\n\n--dry-run: 아무것도 쓰지 않았습니다.\n", WINBOOT_WHAT);
            return 0;
        }
        remove_windows_boot(&wp);
        sync();
        say("\n끝났습니다.\n");
        return 0;
    }
    if (mode == MODE_NONE) {
        char buf[16];
        say("\n어떻게 설치할까요?\n"
            "  1. 빈 공간에 (다른 파티션은 그대로)\n"
            "  2. 고른 파티션 자리에 (예: 윈도우 파티션)\n"
            "  3. 디스크 전체 (모두 지움)\n");
        if (!ask_line("번호: ", buf, sizeof buf)) refuse("고르지 않았습니다");
        if (!strcmp(buf, "1")) mode = MODE_FREE;
        else if (!strcmp(buf, "2")) {
            static char line[256];
            if (!ask_line("바꿀 파티션 (예: nvme0n1p3, 여럿이면 쉼표로): ", line, sizeof line)) refuse("고르지 않았습니다");
            for (char *t = strtok(line, ", "); t && nparts < 16; t = strtok(NULL, ", ")) parts[nparts++] = t;
            mode = MODE_REPLACE;
        } else if (!strcmp(buf, "3")) mode = MODE_WHOLE;
        else refuse("1, 2, 3 가운데 하나를 고르세요");
    }
    struct plan p;
    make_plan(&p, mode, d, free_pick, parts, nparts);
    show_plan(&p);
    struct confirm cf[GPT_MAX_ENTRIES + 2];
    int ncf = plan_confirms(&p, cf, GPT_MAX_ENTRIES + 2);
    if (porcelain) {
        for (int i = 0; i < ncf; i++) say("confirm\t%s\t%s\n", pf(cf[i].what), cf[i].expect);
        if (rm_windows) say("confirm-later\t%s\t%s\n", pf(WINBOOT_WHAT), WINBOOT_EXPECT);
    } else if (rm_windows) say("    - (따로 묻고) \\EFI\\Microsoft 와 \"Windows Boot Manager\" 항목을 지웁니다.\n");
    if (dry) {
        say(porcelain ? "dry-run\t아무것도 쓰지 않았습니다\n" : "\n--dry-run: 계획만 보였습니다. 아무것도 쓰지 않았습니다.\n");
        return 0;
    }

    /* the Ditto to put there */
    struct payload pl;
    memset(&pl, 0, sizeof pl);
    if (from) {
        payload_from_source(&pl, from);
    } else {
        struct idisk *src = NULL;
        for (int i = 0; i < n_idisks; i++)
            if (idisks[i].boot && !memcmp(idisks[i].g.mbr + DITTO_MBR_MAGIC, "DTMB", 4)) src = &idisks[i];
        if (!src) refuse("Ditto가 켜진 USB 디스크를 찾지 못했습니다. --from 으로 업데이트 파일을 주세요");
        payload_from_disk(&pl, src->dev);
    }
    say("\n설치할 Ditto: %s\n", pl.from);

    /* the typed confirmations */
    for (int i = 0; i < ncf; i++) confirm_typed(cf[i].what, cf[i].expect);

    /* nothing may have changed since the plan was made */
    int fd = open(d->dev, O_RDWR | O_CLOEXEC);
    if (fd < 0) fail("%s: %s", d->dev, ko_strerror(errno));
    if (mode != MODE_WHOLE) {
        struct gpt now;
        char why[200];
        if (gpt_read(fd, d->sectors, &now, why, sizeof why) || now.count != d->g.count ||
            memcmp(now.raw, d->g.raw, (size_t)now.count * now.esize))
            refuse("계획을 세운 뒤에 %s의 파티션 표가 바뀌었습니다. 다시 하세요", d->dev);
        free(now.raw);
    }
    if (disk_mounted(d->name, d->mounted_what, sizeof d->mounted_what)) refuse("%s의 파티션이 붙어 있습니다 (%s)", d->dev, d->mounted_what);

    say("\n1. 파티션 표를 씁니다 (예비 GPT, 주 GPT%s)\n", mode == MODE_WHOLE ? ", 보호 MBR" : "");
    uint8_t mbr[SECTOR];
    if (mode == MODE_WHOLE) gpt_protective_mbr(mbr, d->sectors);
    if (!gpt_write(fd, &p.after, mode == MODE_WHOLE ? mbr : NULL)) fail("파티션 표를 쓰지 못했습니다: %s", ko_strerror(errno));
    {
        struct gpt back;
        char why[200];
        if (gpt_read(fd, d->sectors, &back, why, sizeof why) || memcmp(back.raw, p.after.raw, (size_t)back.count * back.esize))
            fail("쓴 파티션 표를 다시 읽으니 다릅니다: %s", why);
        free(back.raw);
    }
    if (ioctl(fd, BLKRRPART, 0) < 0) fail("커널이 파티션 표를 다시 읽지 못했습니다: %s", ko_strerror(errno));
    wait_dev(pname(d->dev, p.boot_no), INST_BOOT_SECTORS);
    wait_dev(pname(d->dev, p.root_no), p.last - p.first + 1 - INST_BOOT_SECTORS);
    if (p.new_esp) {
        wait_dev(pname(d->dev, p.esp_no), p.esp_last - p.esp_first + 1);
        say("   새 EFI 시스템 파티션을 FAT32로 만듭니다\n");
        format_esp(fd, p.esp_first, p.esp_last - p.esp_first + 1);
    }

    say("2. 부트 파티션 (%s)\n", pname(d->name, p.boot_no));
    write_boot_partition(fd, &p, &pl);
    close(fd);

    say("3. 루트 (%s)\n", pname(d->name, p.root_no));
    char rootdev[64] = "";
    FILE *rf = fopen("/run/ditto/root", "r");
    if (rf) {
        if (!fgets(rootdev, sizeof rootdev, rf)) rootdev[0] = 0;
        fclose(rf);
    }
    make_root(&p, rootdev[0] && rootdev[0] != '\n');

    say("4. EFI 시스템 파티션\n");
    write_esp(&p, &pl);

    say("5. 펌웨어 부팅 항목\n");
    add_boot_entry(&p);
    if (rm_windows) remove_windows_boot(&p);
    sync();
    say("\n끝났습니다. USB를 뽑고 다시 켜면 Ditto가 %s에서 켜집니다.\n"
        "펌웨어가 다른 것을 먼저 켜면, 켤 때 부팅 메뉴 키(F12, F11, Esc 등)를 눌러 \"Ditto\"를 고르세요.\n", d->dev);
    return 0;
}
