/*
 * ahcitest: SATA disks and an optical drive behind AHCI, end to end.
 *
 *   ahcitest build/ditto.bin build/ditto-initramfs.cpio build/host
 *
 * QEMU's ICH9 AHCI controller is the one a real PC from the last fifteen
 * years has, so this is the test for Ditto on a PC's own disks.
 *
 * 1. An "pc" machine with an AHCI card and three drives on it:
 *    - port 0: a disk with an MBR partition of random bytes: /dev/sda and
 *      /dev/sda1 appear, and Ditto's cksum of both equals the host's;
 *    - port 1: a CD drive with an ISO 9660 disc: /dev/sr0 is read-only,
 *      its cksum equals the image's, the disc mounts and a file on it
 *      reads back whole;
 *    - port 3: a blank disk: Ditto makes a DittoFS on /dev/sdb, writes
 *      files, unmounts and powers off; on the host fsck.dittofs finds it
 *      clean and tools/dfs.c reads the same bytes.
 * 2. The disk Ditto wrote, again, on four CPUs: the files are still there,
 *    and a write and an unmount finish (an unmount used to wait for the
 *    file system's commit thread on another CPU while holding the kernel
 *    lock, and never returned).
 * 3. A q35 machine, whose AHCI controller is built into the chipset, with
 *    the first disk and an empty CD drive: the disk reads right and the
 *    empty drive is reported, not hung on.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"
#include "disks.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *KERNEL, *INITRD, *HOST;

struct drive {
    int port;
    const char *kind;       /* "hd" or "cd" */
    const char *path;       /* NULL: an empty drive */
};

/* QEMU options for drives on the AHCI controller */
static void ahci_drives(struct argv *a, const char *machine, const struct drive *d, size_t n)
{
    bool q35 = !strcmp(machine, "q35");
    const char *bus = q35 ? "ide" : "ahci";
    if (!q35) {
        argv_add(a, "-device");
        argv_add(a, "ahci,id=ahci");
    }
    for (size_t i = 0; i < n; i++) {
        if (d[i].path) {
            argv_add(a, "-drive");
            argv_addf(a, "if=none,id=d%d,file=%s,format=raw%s", d[i].port, d[i].path,
                      !strcmp(d[i].kind, "cd") ? ",readonly=on" : "");
            argv_add(a, "-device");
            argv_addf(a, "ide-%s,drive=d%d,bus=%s.%d", d[i].kind, d[i].port, bus, d[i].port);
        } else {
            argv_add(a, "-device");
            argv_addf(a, "ide-%s,bus=%s.%d", d[i].kind, bus, d[i].port);
        }
    }
}

static char *sum_of(const char *out, const char *file)
{
    char *c = xstrdup(out);
    for (char *line = c, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char a[64], b[64], f[512], extra[8];
        if (sscanf(line, "%63s %63s %511s %7s", a, b, f, extra) == 3 && !strcmp(f, file)) {
            char *r = xasprintf("%s %s", a, b);
            free(c);
            return r;
        }
    }
    free(c);
    return xstrdup("?");
}

static void boot(struct vm *vm, struct argv *extra, int cpus)
{
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .mem = "512M", .cpus = cpus,
                           .extra = (const char *const *)argv_get(extra)};
    if (!ditto_boot(vm, &o)) die("Ditto did not boot to a shell");
}

int main(int argc, char **argv)
{
    tool_name = "ahcitest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: ahcitest KERNEL INITRD HOSTDIR");
    KERNEL = argv[1], INITRD = argv[2], HOST = argv[3];
    char *tmp = make_temp_dir("ahcitest-");
    char *disk = xasprintf("%s/data.img", tmp);
    uint64_t part_start, part_len;
    make_partitioned(disk, 48, 1, &part_start, &part_len);

    char *src = xasprintf("%s/cdsrc", tmp), *iso = xasprintf("%s/disc.iso", tmp), *p;
    char *cmd = xasprintf("mkdir -p '%s'", src);
    if (run_sh(cmd, NULL)) die("mkdir failed");
    size_t plen = 3 * 1024 * 1024 + 777;
    uint8_t *payload = random_bytes(2, plen);
    p = xasprintf("%s/big.bin", src);
    write_file(p, payload, plen);
    p = xasprintf("%s/hello.txt", src);
    write_file(p, "안녕, 광학 드라이브\n", strlen("안녕, 광학 드라이브\n"));
    {
        char *mkiso = xasprintf("%s/mkiso", env_or("DITTO_TOOLS", "build/host"));
        char *a[] = {mkiso, "--rock", "--joliet", src, iso, NULL};
        struct buf o = {0};
        if (run_prog(a, &o, ERR_MERGE)) die("mkiso failed: %s", o.data);
    }
    char *blank = xasprintf("%s/blank.img", tmp);
    {
        FILE *f = fopen(blank, "wb");
        if (!f || ftruncate(fileno(f), 128 << 20) || fclose(f)) die_errno("%s", blank);
    }

    struct vm vm;
    int st;
    char *out, *want, *got, *d;
    printf("1. pc + AHCI: disk, CD, blank disk\n");
    {
        struct argv x = {0};
        struct drive dr[] = {{0, "hd", disk}, {1, "cd", iso}, {3, "hd", blank}};
        ahci_drives(&x, "pc", dr, 3);
        boot(&vm, &x, 0);
    }
    char *dmesg = ditto_run(&vm, "dmesg | grep -E 'ahci|block:'", 300, &st);
    disk_check("controller_found", re_find("ahci: 8086:2922 AHCI 1\\.[0-9]+", dmesg, NULL, 0), dmesg);
    disk_check("three_drives", re_find("ahci: port 0: sda:", dmesg, NULL, 0) && re_find("ahci: port 1: sr0:", dmesg, NULL, 0) &&
                                   re_find("ahci: port 3: sdb:", dmesg, NULL, 0),
               dmesg);
    disk_check("sata_speed_shown", has(dmesg, "SATA "), dmesg);
    char *parts = ditto_run(&vm, "cat /proc/partitions", 300, &st);
    disk_check("partitions_listed",
               has_word(parts, "sda") && has_word(parts, "sda1") && has_word(parts, "sdb") && has_word(parts, "sr0"), parts);

    want = host_cksum(disk, 0, -1);
    got = ditto_cksum(&vm, "/dev/sda", false);
    char *got2 = ditto_cksum(&vm, "/dev/sda", false);
    d = xasprintf("(%s, %s)", want, got2);
    disk_check("whole_disk_reads_right", !strcmp(got, want), d);
    want = host_cksum(disk, part_start, part_len);
    got = ditto_cksum(&vm, "/dev/sda1", false);
    disk_check("partition_reads_right", !strcmp(got, want), NULL);

    want = host_cksum(iso, 0, -1);
    got = ditto_cksum(&vm, "/dev/sr0", false);
    d = xasprintf("(%s, %s)", want, got);
    disk_check("cd_reads_right", !strcmp(got, want), d);
    out = ditto_run(&vm, "mount /dev/sr0 /mnt && cat /mnt/hello.txt", 300, &st);
    disk_check("cd_mounts", st == 0 && has(out, "안녕, 광학 드라이브"), out);
    out = ditto_run(&vm, "cksum /mnt/big.bin", 300, &st);
    p = xasprintf("%s/big.bin", src);
    want = host_cksum(p, 0, -1);
    {
        char a[64] = "", b[64] = "";
        sscanf(out, "%63s %63s", a, b);
        char *two = xasprintf("%s %s", a, b);
        d = xasprintf("(%s, %s)", out, want);
        disk_check("cd_file_reads_right", st == 0 && !strcmp(two, want), d);
    }
    out = ditto_run(&vm, "echo x > /dev/sr0", 300, &st);
    disk_check("cd_is_read_only", st != 0, out);
    free(ditto_run(&vm, "umount /mnt", 300, &st));

    out = ditto_run(&vm, "mkfs.dittofs /dev/sdb", 120, &st);
    disk_check("mkfs_on_sata", st == 0, out);
    out = ditto_run(&vm, "mount -t dittofs /dev/sdb /mnt && mkdir /mnt/keep && "
                         "seq 1 300000 > /mnt/keep/numbers && cp /bin/ditto-cmd /mnt/keep/prog && "
                         "echo '디스크에 썼습니다' > /mnt/keep/한글.txt && sync && "
                         "cksum /mnt/keep/numbers /mnt/keep/prog",
                    300, &st);
    disk_check("files_written", st == 0, out);
    char *sums_numbers = sum_of(out, "/mnt/keep/numbers"), *sums_prog = sum_of(out, "/mnt/keep/prog");
    out = ditto_run(&vm, "umount /mnt", 300, &st);
    disk_check("unmounted", st == 0, out);
    ditto_poweroff(&vm, 60);

    {
        char *prog = xasprintf("%s/fsck.dittofs", HOST);
        char *a[] = {prog, blank, NULL};
        struct buf o = {0}, e = {0};
        st = run_prog2(a, &o, &e);
        buf_add(&o, e.data, e.len);
        disk_check("fsck_clean", st == 0, (char *)o.data);
    }
    struct dfs img;
    if (!dfs_open(&img, blank)) die_errno("%s", blank);
    size_t len;
    uint8_t *num = dfs_read(&img, "/keep/numbers", &len);
    struct buf wantn = {0};
    for (int i = 1; i <= 300000; i++) buf_printf(&wantn, "%d\n", i);
    d = xasprintf("%zu", num ? len : 0);
    disk_check("host_reads_numbers", num && len == wantn.len && !memcmp(num, wantn.data, len), d);
    uint8_t *prog = dfs_read(&img, "/keep/prog", &len);
    char *pc = host_cksum_bytes(prog ? prog : (uint8_t *)"", prog ? len : 0);
    disk_check("host_reads_program", !strcmp(pc, sums_prog), NULL);
    uint8_t *h = dfs_read(&img, "/keep/한글.txt", &len);
    static const char hw[] = "디스크에 썼습니다\n";
    disk_check("host_reads_hangul_name", h && len == strlen(hw) && !memcmp(h, hw, len), NULL);
    dfs_close(&img);

    printf("2. the written disk after a fresh boot, on four CPUs\n");
    {
        struct argv x = {0};
        struct drive dr[] = {{0, "hd", blank}};
        ahci_drives(&x, "pc", dr, 1);
        boot(&vm, &x, 4);
    }
    out = ditto_run(&vm, "mount -t dittofs /dev/sda /mnt && cksum /mnt/keep/numbers && cat /mnt/keep/한글.txt", 300, &st);
    {
        char first[64] = "?";
        sscanf(sums_numbers, "%63s", first);
        disk_check("files_survive_reboot", st == 0 && has(out, first) && has(out, "디스크에 썼습니다"), out);
    }
    out = ditto_run(&vm, "echo more >> /mnt/keep/한글.txt && umount /mnt", 60, &st);
    disk_check("umount_on_four_cpus", st == 0, out);
    ditto_poweroff(&vm, 60);

    printf("3. q35 (AHCI in the chipset), empty CD drive\n");
    {
        struct argv x = {0};
        argv_add(&x, "-machine");
        argv_add(&x, "q35");
        struct drive dr[] = {{0, "hd", disk}, {2, "cd", NULL}};
        ahci_drives(&x, "q35", dr, 2);
        boot(&vm, &x, 0);
    }
    dmesg = ditto_run(&vm, "dmesg | grep -E 'ahci'", 300, &st);
    disk_check("q35_controller_found", has(dmesg, "ahci: 8086:2922"), dmesg);
    disk_check("empty_cd_reported", re_find("port 2: .*디스크가 없습니다", dmesg, NULL, 0), dmesg);
    want = host_cksum(disk, 0, -1);
    got = ditto_cksum(&vm, "/dev/sda", false);
    disk_check("q35_disk_reads_right", !strcmp(got, want), NULL);
    ditto_poweroff(&vm, 60);
    remove_tree(tmp);
    printf("ahcitest: %d passed, %d failed\n", disk_passed, disk_failed);
    return disk_failed ? 1 : 0;
}
