/*
 * nvmetest: NVMe SSDs, end to end.
 *
 *   nvmetest build/ditto.bin build/ditto-initramfs.cpio build/host
 *
 * QEMU's NVMe controller (1b36:0010) speaks the same protocol as the M.2
 * SSD in a laptop: admin and I/O queues in memory, doorbells, PRP lists.
 *
 * 1. A "pc" machine with two NVMe controllers:
 *    - a disk with an MBR partition of random bytes, 512-byte blocks:
 *      /dev/nvme0n1 and /dev/nvme0n1p1 appear (the names Linux uses), and
 *      Ditto's cksum of both equals the host's;
 *    - a blank disk with 4096-byte blocks, as most SSDs have: Ditto makes a
 *      DittoFS on it, writes files, then writes a few bytes across block
 *      edges with dd (the driver reads the block, changes it, writes it
 *      back), and powers off; the controller reports a normal shutdown.
 *      On the host, fsck.dittofs finds the file system clean, tools/dfs.c
 *      reads the same bytes, and the dd bytes are where they were written.
 * 2. The 4K disk again on four CPUs, with two writers at once.
 * 3. A q35 machine (a newer PC's chipset) with the first disk.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"
#include "disks.h"

#include <stdlib.h>
#include <string.h>

static const char *KERNEL, *INITRD, *HOST;

static void nvme(struct argv *a, int n, const char *path, const char *serial, int block)
{
    argv_add(a, "-drive");
    argv_addf(a, "if=none,id=nv%d,file=%s,format=raw", n, path);
    argv_add(a, "-device");
    if (block != 512)
        argv_addf(a, "nvme,serial=%s,drive=nv%d,logical_block_size=%d,physical_block_size=%d", serial, n, block, block);
    else
        argv_addf(a, "nvme,serial=%s,drive=nv%d", serial, n);
}

static bool boot(struct vm *vm, struct argv *extra, int cpus)
{
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .mem = "512M", .cpus = cpus,
                           .extra = (const char *const *)argv_get(extra)};
    if (!ditto_boot(vm, &o)) die("Ditto did not boot to a shell");
    return true;
}

static int count_matches(const char *ere, const char *s)
{
    int n = 0;
    regmatch_t m[1];
    while (*s && re_find(ere, s, m, 1)) {
        n++;
        s += m[0].rm_eo > 0 ? m[0].rm_eo : 1;
    }
    return n;
}

static char *numbers(int from, int to)
{
    struct buf b = {0};
    for (int i = from; i <= to; i++) buf_printf(&b, "%d\n", i);
    return (char *)b.data;
}

/* the "FILE: CRC SIZE" lines cksum printed for two files */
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

static const char *fsck_detail(const char *blank, int *rc)
{
    char *prog = xasprintf("%s/fsck.dittofs", HOST);
    char *argv[] = {prog, (char *)blank, NULL};
    struct buf out = {0}, err = {0};
    *rc = run_prog2(argv, &out, &err);
    buf_add(&out, err.data, err.len);
    return (char *)out.data;
}

/* Bytes dd writes onto the 4K disk past the 100 MiB file system: each
   crosses or sits inside a 4096-byte block, so the driver must read the
   block, change part of it and write it back. */
static const struct {
    uint64_t off;
    const char *data;
} DD_WRITES[] = {
    {120 * 1024 * 1024 + 4090, "NVMe-RMW!"},          /* across two blocks */
    {120 * 1024 * 1024 + 9000, "한글 바이트"},
};

int main(int argc, char **argv)
{
    tool_name = "nvmetest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: nvmetest KERNEL INITRD HOSTDIR");
    KERNEL = argv[1], INITRD = argv[2], HOST = argv[3];
    char *tmp = make_temp_dir("nvmetest-");
    char *disk = xasprintf("%s/data.img", tmp), *blank = xasprintf("%s/blank4k.img", tmp);
    uint64_t part_start, part_len;
    make_partitioned(disk, 48, 3, &part_start, &part_len);
    uint8_t *rnd = random_bytes(4, 128 << 20);
    write_file(blank, rnd, 128 << 20);

    struct vm vm;
    int st;
    char *out, *want, *got, *sums_numbers, *sums_prog;
    printf("1. pc: a 512-byte disk and a 4K-block disk on two controllers\n");
    {
        struct argv x = {0};
        nvme(&x, 0, disk, "DITTO0001", 512);
        nvme(&x, 1, blank, "DITTO0002", 4096);
        boot(&vm, &x, 0);
    }
    char *dmesg = ditto_run(&vm, "dmesg | grep -E 'nvme|block:'", 300, &st);
    disk_check("controllers_found", count_matches("nvme[0-9]: 1b36:0010 NVMe 1\\.[0-9]+", dmesg) == 2, dmesg);
    disk_check("interrupts_used", has(dmesg, "irq 있음"), dmesg);
    disk_check("namespaces_found", re_find("nvme0n1: [0-9]+ MiB, 512바이트 블록", dmesg, NULL, 0) &&
                                       re_find("nvme1n1: 128 MiB, 4096바이트 블록", dmesg, NULL, 0), dmesg);
    char *parts = ditto_run(&vm, "cat /proc/partitions", 300, &st);
    disk_check("partitions_listed",
               has_word(parts, "nvme0n1") && has_word(parts, "nvme0n1p1") && has_word(parts, "nvme1n1"), parts);
    want = host_cksum(disk, 0, -1);
    got = ditto_cksum(&vm, "/dev/nvme0n1", false);
    char *d = xasprintf("(%s, %s)", want, got);
    disk_check("whole_disk_reads_right", !strcmp(got, want), d);
    want = host_cksum(disk, part_start, part_len);
    got = ditto_cksum(&vm, "/dev/nvme0n1p1", false);
    d = xasprintf("(%s, %s)", want, got);
    disk_check("partition_reads_right", !strcmp(got, want), d);
    out = ditto_run(&vm, "dd if=/dev/nvme0n1 of=/dev/null bs=1M status=none", 300, &st);
    disk_check("big_reads", st == 0, out);

    /* A DittoFS that ends at 100 MiB: the rest of the disk is for dd. */
    out = ditto_run(&vm, "mkfs.dittofs /dev/nvme1n1 100M", 120, &st);
    disk_check("mkfs_on_4k_blocks", st == 0, out);
    out = ditto_run(&vm, "mount -t dittofs /dev/nvme1n1 /mnt && mkdir /mnt/keep && "
                         "seq 1 300000 > /mnt/keep/numbers && cp /bin/ditto-cmd /mnt/keep/prog && "
                         "echo 'SSD에 썼습니다' > /mnt/keep/한글.txt && sync && "
                         "cksum /mnt/keep/numbers /mnt/keep/prog",
                    300, &st);
    disk_check("files_written", st == 0, out);
    sums_numbers = sum_of(out, "/mnt/keep/numbers");
    sums_prog = sum_of(out, "/mnt/keep/prog");
    out = ditto_run(&vm, "umount /mnt", 300, &st);
    disk_check("unmounted", st == 0, out);
    for (size_t i = 0; i < 2; i++) {
        struct buf hexes = {0};
        for (const unsigned char *p = (const unsigned char *)DD_WRITES[i].data; *p; p++) buf_printf(&hexes, "\\%03o", *p);
        char *c = xasprintf("printf '%s' | dd of=/dev/nvme1n1 bs=1 seek=%llu conv=notrunc,fsync status=none",
                            hexes.data, (unsigned long long)DD_WRITES[i].off);
        out = ditto_run(&vm, c, 300, &st);
        if (st != 0) break;
    }
    disk_check("dd_partial_writes", st == 0, out);
    {
        char *c = xasprintf("dd if=/dev/nvme1n1 bs=1 skip=%llu count=%zu status=none",
                            (unsigned long long)DD_WRITES[0].off, strlen(DD_WRITES[0].data));
        out = ditto_run(&vm, c, 300, &st);
        char *s = xstrdup(out);
        rstrip(s);
        const char *t = s;
        while (*t == ' ' || *t == '\n') t++;
        disk_check("dd_reads_back", st == 0 && !strcmp(t, DD_WRITES[0].data), out);
    }
    char *log = poweroff_log(&vm);
    {
        size_t n = strlen(log);
        disk_check("ssd_shut_down_cleanly", has(log, "nvme1: 정상 종료했습니다") && has(log, "nvme0: 정상 종료했습니다"),
                   n > 800 ? log + n - 800 : log);
    }
    vm_close(&vm);

    const char *detail = fsck_detail(blank, &st);
    disk_check("fsck_clean", st == 0, detail);
    struct dfs img;
    if (!dfs_open(&img, blank)) die_errno("%s", blank);
    size_t len;
    uint8_t *num = dfs_read(&img, "/keep/numbers", &len);
    char *wantn = numbers(1, 300000);
    d = xasprintf("%zu", num ? len : 0);
    disk_check("host_reads_numbers", num && len == strlen(wantn) && !memcmp(num, wantn, len), d);
    uint8_t *prog = dfs_read(&img, "/keep/prog", &len);
    char *pc = host_cksum_bytes(prog ? prog : (uint8_t *)"", prog ? len : 0);
    disk_check("host_reads_program", !strcmp(pc, sums_prog), NULL);
    uint8_t *h = dfs_read(&img, "/keep/한글.txt", &len);
    disk_check("host_reads_hangul_name", h && len == strlen("SSD에 썼습니다\n") && !memcmp(h, "SSD에 썼습니다\n", len), NULL);
    dfs_close(&img);
    {
        size_t rl;
        uint8_t *raw = read_file(blank, &rl);
        bool ok = true;
        for (size_t i = 0; i < 2; i++) {
            uint64_t off = DD_WRITES[i].off;
            size_t n = strlen(DD_WRITES[i].data);
            ok &= !memcmp(raw + off, DD_WRITES[i].data, n);
            /* the bytes around the write are the disk's own, not zeros */
            ok &= !memcmp(raw + off - 16, rnd + off - 16, 16);
            ok &= !memcmp(raw + off + n, rnd + off + n, 16);
        }
        disk_check("host_sees_dd_bytes", ok, NULL);
        free(raw);
    }

    printf("2. the 4K disk again, on four CPUs, two writers at once\n");
    {
        struct argv x = {0};
        nvme(&x, 0, blank, "DITTO0002", 4096);
        boot(&vm, &x, 4);
    }
    out = ditto_run(&vm, "mount -t dittofs /dev/nvme0n1 /mnt && cksum /mnt/keep/numbers && cat /mnt/keep/한글.txt", 300,
                    &st);
    {
        char first[64] = "?";
        sscanf(sums_numbers, "%63s", first);
        disk_check("files_survive_reboot", st == 0 && has(out, first) && has(out, "SSD에 썼습니다"), out);
    }
    out = ditto_run(&vm, "(seq 1 200000 > /mnt/a &) ; seq 200001 400000 > /mnt/b; wait; sleep 1; "
                         "sync && cat /mnt/a /mnt/b | cksum",
                    300, &st);
    {
        char *all = numbers(1, 400000);
        want = host_cksum_bytes(all, strlen(all));
        char *g = xstrdup(out), a[64] = "", b[64] = "";
        sscanf(g, "%63s %63s", a, b);
        char *two = xasprintf("%s %s", a, b);
        d = xasprintf("(%s, %s)", out, want);
        disk_check("two_writers", st == 0 && !strcmp(two, want), d);
    }
    out = ditto_run(&vm, "umount /mnt", 60, &st);
    disk_check("umount_on_four_cpus", st == 0, out);
    ditto_poweroff(&vm, 60);
    detail = fsck_detail(blank, &st);
    disk_check("fsck_clean_after_smp", st == 0, detail);

    printf("3. q35\n");
    {
        struct argv x = {0};
        argv_add(&x, "-machine");
        argv_add(&x, "q35");
        nvme(&x, 0, disk, "DITTO0003", 512);
        boot(&vm, &x, 0);
    }
    dmesg = ditto_run(&vm, "dmesg | grep nvme", 300, &st);
    disk_check("q35_controller_found", has(dmesg, "nvme0: 1b36:0010"), dmesg);
    want = host_cksum(disk, part_start, part_len);
    got = ditto_cksum(&vm, "/dev/nvme0n1p1", false);
    disk_check("q35_partition_reads_right", !strcmp(got, want), NULL);
    ditto_poweroff(&vm, 60);
    remove_tree(tmp);
    printf("nvmetest: %d passed, %d failed\n", disk_passed, disk_failed);
    return disk_failed ? 1 : 0;
}
