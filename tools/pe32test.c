/*
 * pe32test: 32-bit Windows programs on Ditto (make check-pe32).
 *
 *   pe32test build/ditto.bin build/ditto-initramfs.cpio build/pe/pe32/t32api.exe \
 *       [build/pe/pe32/glcheck32.exe build/pe/glcheck.exe] [dlgcheck=EXE] [rescheck=EXE] [nsis=SETUP.EXE]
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
 * With dlgcheck=dlgcheck32.exe (user/w64/test/pe32/dlgcheck.c): a dialog
 * from the program's resources, laid out as an installer's page, painted
 * and read back (group box, edit, transparent static text, DS_SETFONT
 * dialog units, SS_BITMAP, LoadImage).
 *
 * With rescheck=rescheck32.exe (user/w64/test/rescheck.c): the program's
 * resources listed through the 32-bit EnumResource* functions, whose
 * callbacks run in 32-bit code, and found by FindResourceEx and LoadString.
 *
 * With nsis=SETUP.EXE (an NSIS installer made with the Modern UI; none is
 * shipped, so make check-pe32 passes NSIS_SETUP=): the installer runs
 * with winrun dumping its window (WINRUN_SHOT, user/w64/gui.c), each page
 * seen is checked (the header band white, no text cut off or on a white
 * box, the folder page's edit and Browse button), then that the install
 * finished: status 0, files under Program Files, the Uninstall registry key.
 * The dumps go to build/pe32test-nsis-pages.txt.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define MIN_CHECKS 70

static const char *kernel_path;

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


/* ---- an NSIS installer's pages, from winrun's window dumps (WINRUN_SHOT) ---- */

/* one control line of a window<n>.txt: "<depth> <class> id=<id> style=<hex> x y w h white= face= dark= other= [need=] ..." */
struct ctl {
    int depth, id, x, y, w, h, white, face, dark, need;
    char cls[48];
    const char *text;
};

static bool parse_ctl(const char *line, struct ctl *c)
{
    static char buf[200][600];                          /* the line, cut at its end (one for each control) */
    static int next;
    char *l = buf[next++ % 200];
    snprintf(l, 600, "%.*s", (int)strcspn(line, "\n"), line);
    memset(c, 0, sizeof *c);
    c->need = -1;
    unsigned style;
    int other;
    if (sscanf(l, "%d %47s id=%d style=%x %d %d %d %d white=%d face=%d dark=%d other=%d", &c->depth, c->cls, &c->id,
               &style, &c->x, &c->y, &c->w, &c->h, &c->white, &c->face, &c->dark, &other) != 12)
        return false;
    const char *n = strstr(l, " need=");
    if (n) c->need = atoi(n + 6);
    c->text = strchr(l, '"');
    return true;
}

/* the controls of one dump (lines after the "window" line) */
static int page_ctls(const char *dump, struct ctl *out, int max)
{
    int n = 0;
    for (const char *l = dump; l && *l && n < max; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
        if (parse_ctl(l, &out[n])) n++;
    return n;
}

static const struct ctl *find_ctl(const struct ctl *c, int n, const char *cls, int id)
{
    for (int i = 0; i < n; i++)
        if (c[i].id == id && !strcasecmp(c[i].cls, cls)) return &c[i];
    return NULL;
}

/* the header's title (control 1037), or "" */
static char *page_title(const struct ctl *c, int n)
{
    const struct ctl *t = find_ctl(c, n, "STATIC", 1037);
    if (!t || !t->text) return xstrdup("");
    const char *e = strchr(t->text + 1, '"');
    return xstrndup(t->text + 1, e ? (size_t)(e - t->text - 1) : 0);
}

/* What the pages of Modern UI (MUI2) look like on Windows: the header
 * band white, its title and subtitle within their controls, the text of
 * a grey page on grey, the folder page's edit (white) and Browse button
 * in their group box. */
static void check_page(const char *title, const struct ctl *c, int n)
{
    char *nm;
    const struct ctl *band = find_ctl(c, n, "STATIC", 1034);
    if (band) {
        nm = xasprintf("NSIS page \"%s\": the header band is white", title);
        vm_check(nm, band->white > band->w * band->h / 3 && band->face == 0, NULL);
        free(nm);
    }
    int clipped = 0, on_white = 0, grey_page = 0;
    char detail[400] = "";
    for (int i = 0; i < n; i++) {
        if (!strcasecmp(c[i].cls, "#32770") && c[i].depth == 1 && c[i].face > c[i].white) grey_page = 1;
        if (c[i].need > c[i].h) {
            clipped++;
            snprintf(detail + strlen(detail), sizeof detail - strlen(detail), "id %d: %d of %d pixels; ", c[i].id,
                     c[i].need, c[i].h);
        }
    }
    for (int i = 0; i < n && grey_page; i++)
        if (c[i].depth >= 2 && !strcasecmp(c[i].cls, "STATIC") && c[i].need > 0 && c[i].white > 0) {
            on_white++;
            snprintf(detail + strlen(detail), sizeof detail - strlen(detail), "id %d on white; ", c[i].id);
        }
    nm = xasprintf("NSIS page \"%s\": no text cut off, none on a white box on the grey", title);
    vm_check(nm, !clipped && !on_white, detail);
    free(nm);
    const struct ctl *edit = find_ctl(c, n, "EDIT", 1019);
    if (edit) {
        const struct ctl *browse = find_ctl(c, n, "BUTTON", 1001), *box = find_ctl(c, n, "BUTTON", 1020);
        nm = xasprintf("NSIS page \"%s\": the folder's edit and its Browse button are drawn in the group box", title);
        vm_check(nm, edit->white > edit->w * edit->h * 3 / 4 && browse && browse->dark > 0 && box &&
                          edit->x >= box->x && edit->x + edit->w <= box->x + box->w, NULL);
        free(nm);
    }
}

/* a page's dump: its controls checked under its title */
static char *pages_log;                 /* the dumps checked, for build/pe32test-nsis-pages.txt */

static void check_dump(const char *dump)
{
    static struct ctl cs[200];
    int n = page_ctls(dump, cs, 200);
    char *title = page_title(cs, n);
    char *t = xasprintf("%s---- %s\n%s\n", pages_log, title, dump);
    free(pages_log), pages_log = t;
    check_page(title, cs, n);
    free(title);
}

/* Run the installer with winrun dumping its window, as it goes; every
 * page seen is checked.  An installer that waits for a click on its
 * first page is checked there, then stopped and run again silently. */
static void nsis_test(struct vm *vm, const char *exe_name)
{
    int st = 0;
    char *c = xasprintf("printf '%%s\\n' '#!/bin/sh' 'cd /tmp' 'rm -rf /tmp/shot; mkdir -p /tmp/shot; touch /tmp/nsis.start' "
                        "'WINRUN_SHOT=/tmp/shot winrun /mnt/%s \"$@\" > /tmp/nsis.log 2>&1' "
                        "'echo nsis-exit $? >> /tmp/nsis.log' > /tmp/nsis.sh; chmod +x /tmp/nsis.sh", exe_name);
    free(ditto_run(vm, c, 60, &st));
    free(c);
    free(ditto_run(vm, "/tmp/nsis.sh & true", 60, &st));
    char *titles = xstrdup("");
    pages_log = xstrdup("");
    char *last_title = NULL, *last_dump = NULL;
    double t0 = now(), idle_since = now();
    bool ended = false;
    char *prev = NULL;
    while (now() - t0 < 600) {
        char *out = ditto_run(vm, "cat /tmp/shot/window*.txt 2>/dev/null; grep nsis-exit /tmp/nsis.log", 60, &st);
        ended = has(out, "nsis-exit");
        struct ctl cs[200];
        int n = page_ctls(out, cs, 200);
        char *title = page_title(cs, n);
        if (n && *title && (!last_title || strcmp(title, last_title))) {
            /* a new page: the one before is checked as it was last drawn */
            if (last_dump) check_dump(last_dump);
            char *t = xasprintf("%s%s\"%s\"", titles, *titles ? ", " : "", title);
            free(titles), titles = t;
            free(last_title), last_title = xstrdup(title);
        }
        if (n && *title) free(last_dump), last_dump = xstrdup(out);
        if (!prev || strcmp(prev, out)) idle_since = now();
        free(prev), prev = out;
        free(title);
        if (ended) break;
        if (now() - idle_since > 60) break;              /* a page that waits for the user */
        sleep_s(1);
    }
    if (last_dump) check_dump(last_dump);
    free(last_dump);
    char *log_path = xasprintf("%s/pe32test-nsis-pages.txt", dir_of(kernel_path));
    write_file(log_path, pages_log, strlen(pages_log));
    printf("    pages seen: %s (the dumps: %s)\n", *titles ? titles : "none", log_path);
    vm_check("an NSIS installer shows its pages (winrun's window dumps)", *titles != 0, NULL);
    if (!ended) {
        free(ditto_run(vm, "kill %1; sleep 1", 60, &st));
        free(ditto_run(vm, "/tmp/nsis.sh /S", 600, &st));
    }
    char *out = ditto_run(vm, "cat /tmp/nsis.log", 60, &st);
    vm_check("the NSIS installer ends with status 0", has(out, "nsis-exit 0"), out);
    free(out);
    out = ditto_run(vm, "find '/Program Files' '/Program Files (x86)' -newer /tmp/nsis.start -type f 2>/dev/null | wc -l", 60, &st);
    int files = atoi(out);
    free(out);
    out = ditto_run(vm, "find / -xdev -newer /tmp/nsis.start -iname '*.exe' 2>/dev/null | grep -v '^/tmp' | head -3", 60, &st);
    char *lnk = ditto_run(vm, "find / -xdev -newer /tmp/nsis.start -iname '*.lnk' 2>/dev/null | grep -c .", 60, &st);
    char *reg = ditto_run(vm, "grep -ic 'CurrentVersion.Uninstall.' /Windows/System32/config/ditto.reg", 60, &st);
    char *d = xasprintf("%d files under Program Files; programs written: %s; %d shortcuts; %d Uninstall registry lines",
                        files, out, atoi(lnk), atoi(reg));
    printf("    %s\n", d);
    vm_check("the install is there: its files under Program Files, its Uninstall key in the registry",
             files > 0 && atoi(reg) > 0, d);
    free(d), free(out), free(lnk), free(reg), free(prev), free(last_title), free(titles), free(pages_log), free(log_path);
}
/* rescheck32.exe (user/w64/test/rescheck.c): its own resources listed and
 * found through the 32-bit kernel32, the callbacks made into 32-bit code */
static void rescheck32(struct vm *vm)
{
    int st = 0;
    char *out = ditto_run(vm, "/mnt/rescheck32.exe", 300, &st);
    const char *l = strstr(out, "rescheck32: ");
    int p = 0, f = -1;
    bool ok = st == 0 && l && sscanf(l, "rescheck32: %d passed, %d failed", &p, &f) == 2 && f == 0 && p >= 21;
    if (!ok) print_last_lines("    | ", out, 40);
    char *name = xasprintf("rescheck32.exe: EnumResourceTypes/Names/Languages (W, A, Ex) calling back into 32-bit code, "
                           "FindResourceEx, LoadString: %d checks pass", p);
    vm_check(name, ok, NULL);
    free(name);
    free(out);
}

/* rescheck32.exe crash: winrun's crash report for a 32-bit program, with
 * its registers, the return addresses on its 32-bit stack and the last
 * calls through the call layer */
static void crash_report32(struct vm *vm)
{
    int st = 0;
    free(ditto_run(vm, "rm -rf /root/ditto-crash", 60, &st));
    char *out = ditto_run(vm, "/mnt/rescheck32.exe crash", 300, &st);
    static const char before[] = "오류 보고서를 ", after[] = "에 저장했습니다";
    const char *p = strstr(out, before), *e = p ? strstr(p, after) : NULL;
    char *path = e ? xstrndup(p + strlen(before), (size_t)(e - p - strlen(before))) : NULL;
    char *cmd = path ? xasprintf("cat %s", path) : NULL;
    char *rep = cmd ? ditto_run(vm, cmd, 60, &st) : xstrdup("");
    int n = 0;
    for (const char *q = rep; (q = strstr(q, ": rescheck32.exe+0x")); q++) n++;
    bool ok = path && has(out, "rescheck32.exe+0x") && !strncmp(path, "/root/ditto-crash/winrun-rescheck32.exe-", 40) &&
              has(rep, "exception 0xC0000005 at rescheck32.exe+0x") && has(rep, "eip=") && n >= 2 &&
              has(rep, "GetModuleHandleW") && has(rep, "32-bit modules");
    if (!ok) print_last_lines("    | ", *rep ? rep : out, 40);
    vm_check("rescheck32.exe crash: ~/ditto-crash/winrun-rescheck32.exe-*.txt with registers, stack, last calls, modules", ok, NULL);
    free(out), free(path), free(cmd), free(rep);
    out = ditto_run(vm, "winrun --missing /mnt/rescheck32.exe", 120, &st);
    ok = st == 0 && has(out, "[rescheck32.exe] 32비트") && has(out, "빠진 것 없음");
    if (!ok) print_last_lines("    | ", out, 20);
    vm_check("winrun --missing rescheck32.exe: a 32-bit program winrun can run whole", ok, NULL);
    free(out);
}

int main(int argc, char **argv)
{
    tool_name = "pe32test";
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* KERNEL INITRD T32API.EXE [GLCHECK32.EXE GLCHECK.EXE] [dlgcheck=EXE|none] [nsis=EXE|none] */
    const char *dlg = NULL, *res = NULL, *nsis = NULL, *pos[5] = { NULL };
    int npos = 0;
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "dlgcheck=", 9)) dlg = strcmp(argv[i] + 9, "none") ? argv[i] + 9 : NULL;
        else if (!strncmp(argv[i], "rescheck=", 9)) res = strcmp(argv[i] + 9, "none") ? argv[i] + 9 : NULL;
        else if (!strncmp(argv[i], "nsis=", 5)) nsis = strcmp(argv[i] + 5, "none") ? argv[i] + 5 : NULL;
        else if (npos < 5) pos[npos++] = argv[i];
    }
    if (npos != 3 && npos != 5)
        die("usage: pe32test KERNEL INITRD T32API.EXE [GLCHECK32.EXE GLCHECK.EXE] [dlgcheck=EXE] [nsis=SETUP.EXE]");
    const char *kernel = pos[0], *initrd = pos[1], *exe = pos[2];
    const char *gl32 = npos == 5 ? pos[3] : NULL, *gl64 = npos == 5 ? pos[4] : NULL;
    kernel_path = kernel;
    if (nsis && access(nsis, R_OK)) {
        printf("pe32test: %s is not there; the NSIS part is skipped\n", nsis);
        nsis = NULL;
    }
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
    if (dlg) {
        char *g = xasprintf("%s/dlgcheck32.exe", root);
        copy_file(dlg, g);
        free(g);
    }
    if (res) {
        char *g = xasprintf("%s/rescheck32.exe", root);
        copy_file(res, g);
        free(g);
    }
    if (nsis) {
        char *g = xasprintf("%s/nsis-setup.exe", root);
        copy_file(nsis, g);
        if (chmod(g, 0644)) die_errno("%s", g);
        free(g);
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

    if (dlg) {
        out = ditto_run(&vm, "/mnt/dlgcheck32.exe", 300, &st);
        const char *l = strstr(out, "dlgcheck32: ");
        int p = 0, f = -1;
        ok = st == 0 && l && sscanf(l, "dlgcheck32: %d passed, %d failed", &p, &f) == 2 && f == 0 && p >= 30;
        if (!ok) print_last_lines("    | ", out, 40);
        name = xasprintf("dlgcheck32.exe: a dialog from its resources, painted and read back, %d checks pass", p);
        vm_check(name, ok, NULL);
        free(name);
        free(out);
    }
    if (res) rescheck32(&vm), crash_report32(&vm);
    if (nsis) nsis_test(&vm, "nsis-setup.exe");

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
