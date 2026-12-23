/*
 * pe32test: 32-bit Windows programs on Ditto (make check-pe32).
 *
 *   pe32test build/ditto.bin build/ditto-initramfs.cpio build/pe/pe32/t32api.exe
 *
 * Puts t32api.exe (user/w64/test/pe32/t32api.c) on an ext4 disk without
 * an execute bit, as a downloaded program has none, boots Ditto with the
 * disk and, from its shell:
 *
 *   - runs it by its path ("./t32api.exe"): the kernel hands a Windows
 *     program to winrun without the bit, and every check it prints passes;
 *   - runs it again loaded away from its own base (WINRUN_PE32_MOVE);
 *   - checks that a script without the bit is still refused (status 126).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MIN_CHECKS 70

/* the run's own count: "t32api: N passed, M failed" as its last line */
static bool all_passed(const char *out, int *n)
{
    char *l = last_line(out);
    int p = -1, f = -1;
    bool ok = sscanf(l, "t32api: %d passed, %d failed", &p, &f) == 2 && f == 0 && p >= MIN_CHECKS;
    free(l);
    *n = p;
    return ok;
}

int main(int argc, char **argv)
{
    tool_name = "pe32test";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: pe32test KERNEL INITRD T32API.EXE");
    const char *kernel = argv[1], *initrd = argv[2], *exe = argv[3];
    if (!have_prog("mkfs.ext4")) {
        printf("pe32test: skipped (needs mkfs.ext4)\n");
        return 0;
    }
    check_prefix = "pe32";
    char *tmp = make_temp_dir("pe32test-");
    char *root = xasprintf("%s/root", tmp), *img = xasprintf("%s/pe32.img", tmp);
    if (mkdir(root, 0755)) die_errno("%s", root);
    char *dst = xasprintf("%s/t32api.exe", root);
    copy_file(exe, dst);
    if (chmod(dst, 0644)) die_errno("%s", dst);         /* no execute bit, as when downloaded */
    char *sh = xasprintf("%s/noexec.sh", root);
    write_file(sh, "#!/bin/sh\necho ran\n", 19);
    if (chmod(sh, 0644)) die_errno("%s", sh);
    char *mk[] = {"mkfs.ext4", "-q", "-F", "-d", root, img, "16M", NULL};
    struct buf o = {0};
    if (run_prog(mk, &o, ERR_MERGE)) die("mkfs.ext4 failed: %s", o.data);
    buf_free(&o);

    struct vm vm;
    const char *disks[] = {img, NULL};
    struct ditto_opts opts = {.kernel = kernel, .initrd = initrd, .disks = disks};
    if (!ditto_boot(&vm, &opts)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }
    int st = 0, n = 0;
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 60, &st);
    vm_check("mount", st == 0, out);
    free(out);

    out = ditto_run(&vm, "cd /mnt && ./t32api.exe", 300, &st);
    bool ok = st == 0 && all_passed(out, &n);
    if (!ok) print_last_lines("    | ", out, 30);
    char *name = xasprintf("t32api.exe without an execute bit: %d checks pass", n);
    vm_check(name, ok, NULL);
    free(name);
    free(out);
    free(ditto_run(&vm, "cd /", 60, &st));

    out = ditto_run(&vm, "WINRUN_PE32_MOVE=1 /mnt/t32api.exe", 300, &st);
    ok = st == 0 && all_passed(out, &n);
    if (!ok) print_last_lines("    | ", out, 30);
    vm_check("t32api.exe loaded away from its base", ok, NULL);
    free(out);

    out = ditto_run(&vm, "/mnt/noexec.sh", 60, &st);
    vm_check("a script without an execute bit is still refused", st == 126 && !has(out, "ran"), out);
    free(out);

    free(ditto_run(&vm, "umount /mnt", 60, &st));
    ditto_poweroff(&vm, 30);
    vm_close(&vm);
    remove_tree(tmp);
    printf("pe32test: %d passed, %d failed\n", checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}
