/*
 * pe32test: 32-bit Windows programs on Ditto (make check-pe32).
 *
 *   pe32test build/ditto.bin build/ditto-initramfs.cpio build/pe/pe32/t32api.exe \
 *       [build/pe/pe32/glcheck32.exe build/pe/glcheck.exe]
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
 * With glcheck32.exe (user/w64/test/glcheck.c built for 32-bit Windows)
 * and the x64 glcheck.exe: OpenGL through the 32-bit opengl32 and glu32
 * (user/w64/gl32.c), all of glcheck's checks, and its scene of 960
 * triangles on 1 and 4 threads drawn to the very same picture as the x64
 * program draws; and what an OpenGL call costs through the call layer
 * (glcheck32.exe bench, with its calls kept for later and without); and
 * a lit scene set up through the vector calls whose array's size their
 * pname gives (glcheck32.exe vhash) drawn alike kept, crossing and x64.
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

/* "glcheck: N개 통과, M개 실패" */
static bool gl_passed(const char *out, int *n)
{
    const char *p = strstr(out, "glcheck: ");
    int f = -1;
    *n = 0;
    while (p && strstr(p + 1, "glcheck: ")) p = strstr(p + 1, "glcheck: ");
    return p && sscanf(p, "glcheck: %d개 통과, %d", n, &f) == 2 && f == 0 && *n >= 158;
}

/* the scene's hash from "그림 해시 XXXXXXXX", or "" */
static char *gl_hash(const char *out)
{
    const char *p = strstr(out, "그림 해시 ");
    char h[9] = "";
    if (p) sscanf(p + strlen("그림 해시 "), "%8[0-9A-F]", h);
    return xstrdup(h);
}

int main(int argc, char **argv)
{
    tool_name = "pe32test";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 4 && argc != 6) die("usage: pe32test KERNEL INITRD T32API.EXE [GLCHECK32.EXE GLCHECK.EXE]");
    const char *kernel = argv[1], *initrd = argv[2], *exe = argv[3];
    const char *gl32 = argc == 6 ? argv[4] : NULL, *gl64 = argc == 6 ? argv[5] : NULL;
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
    if (gl32) {
        char *g = xasprintf("%s/glcheck32.exe", root), *g64 = xasprintf("%s/glcheck.exe", root);
        copy_file(gl32, g);
        copy_file(gl64, g64);
        free(g), free(g64);
    }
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

    if (gl32) {
        out = ditto_run(&vm, "/mnt/glcheck32.exe", 300, &st);
        ok = st == 0 && gl_passed(out, &n);
        if (!ok) print_last_lines("    | ", out, 30);
        name = xasprintf("glcheck32.exe: OpenGL through the 32-bit opengl32 and glu32, %d checks pass", n);
        vm_check(name, ok, NULL);
        free(name);
        free(out);
        /* the scene on 1 and 4 threads, and the x64 program's: one picture */
        static const char *const runs[] = { "DITTO_GL_THREADS=1 /mnt/glcheck32.exe hash",
                                            "DITTO_GL_THREADS=4 /mnt/glcheck32.exe hash", "/mnt/glcheck.exe hash" };
        char *h[3];
        for (int i = 0; i < 3; i++) {
            out = ditto_run(&vm, runs[i], 300, &st);
            h[i] = st == 0 ? gl_hash(out) : xstrdup("");
            free(out);
        }
        char *d = xasprintf("%s %s %s", h[0], h[1], h[2]);
        vm_check("glcheck32.exe's scene on 1 and 4 threads is the x64 glcheck.exe's picture, bit for bit",
                 *h[0] && !strcmp(h[0], h[1]) && !strcmp(h[0], h[2]), d);
        printf("    scene hash %s\n", h[0]);
        free(d), free(h[0]), free(h[1]), free(h[2]);
        /* the vector calls whose array's size their pname gives (glLightfv,
         * glTexGendv...): kept for later, each crossing, and the x64 build */
        static const char *const vruns[] = { "/mnt/glcheck32.exe vhash", "WINRUN_GL32_NOBATCH=1 /mnt/glcheck32.exe vhash",
                                             "/mnt/glcheck.exe vhash" };
        for (int i = 0; i < 3; i++) {
            out = ditto_run(&vm, vruns[i], 300, &st);
            h[i] = st == 0 ? gl_hash(out) : xstrdup("");
            free(out);
        }
        d = xasprintf("%s %s %s", h[0], h[1], h[2]);
        vm_check("glcheck32.exe's lit scene through glLightfv, glMaterialfv, glTexGendv...: the same kept, crossing and x64",
                 *h[0] && !strcmp(h[0], h[1]) && !strcmp(h[0], h[2]), d);
        free(d), free(h[0]), free(h[1]), free(h[2]);
        /* what a call costs: the 32-bit build with its calls kept for later
         * (pe32.c's ring), with each one crossing, and the x64 build */
        static const char *const bench[] = { "/mnt/glcheck32.exe bench", "WINRUN_GL32_NOBATCH=1 /mnt/glcheck32.exe bench",
                                             "/mnt/glcheck.exe bench" };
        int benched = 1;
        for (int i = 0; i < 3; i++) {
            out = ditto_run(&vm, bench[i], 300, &st);
            const char *l = strstr(out, "glcheck bench: ");
            benched = benched && st == 0 && l;
            if (l) printf("    %s: %.*s\n", i == 0 ? "32-bit" : i == 1 ? "32-bit, each call crossing" : "x64", (int)strcspn(l, "\r\n"), l);
            free(out);
        }
        vm_check("glcheck32.exe bench: immediate mode through the 32-bit call layer, timed", benched, NULL);
    }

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
