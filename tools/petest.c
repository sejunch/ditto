/*
 * petest: Windows programs on Ditto.
 *
 *   petest build/ditto.bin build/ditto-initramfs.cpio build/pe/pecheck.exe [rg.exe] [name=path ...]
 *
 * Puts the programs on an ext4 disk, boots Ditto with it and, from Ditto's
 * own shell:
 *
 *   - runs pecheck.exe (user/w64/test/pecheck.c), which checks files,
 *     memory, threads, TLS, structured exceptions, processes and pipes
 *     through kernel32, ntdll and shell32, and must report no failures;
 *   - runs `pecheck.exe crash` and checks the report of the unhandled
 *     exception and the exit status;
 *   - checks that a file which only starts with "MZ" is not taken for a
 *     Windows program;
 *   - with rg.exe (the unmodified Windows build of ripgrep), searches a
 *     copy of Ditto's own sources and compares the counts with ones
 *     computed here.
 *
 * With cxxcheck=build/pe/cxxcheck.exe (user/w64/test/cxxcheck.cpp, built
 * by the Makefile with clang++ for the MSVC ABI) it also checks C++
 * exceptions and RTTI through vcruntime140: its own checks must all pass,
 * a throw out of a noexcept function must reach the set_terminate handler,
 * and an exception nothing catches must be reported with its type and
 * what() and exit with abort()'s status, 3.  With cxxcheck4= (the same
 * program after tools/fh4conv.c) the same is checked with the exception
 * tables in FH4 form, read by __CxxFrameHandler4.
 *
 * With dlltest=build/pe/dll/dlltest.exe (user/w64/test/dll), the program
 * and the DLLs beside it are put in a folder of their own and run from
 * elsewhere: the loader must find them, bind them to each other, run their
 * DllMain and TLS, and all of dlltest's checks must pass; then, with one
 * DLL taken away, the program must not start and the message must name it.
 *
 * With glcheck=build/pe/glcheck.exe (user/w64/test/glcheck.c), an OpenGL
 * program (opengl32, glu32: Ditto's CPU renderer) must pass all its checks,
 * each read back from the frame with glReadPixels; and a scene of 960
 * triangles drawn on 1, 3 and 4 threads must hash the same.
 *
 * With netcheck=build/pe/netcheck.exe (user/w64/test/netcheck.c), a program
 * checks Windows Sockets over Ditto's loopback (UDP and TCP, select,
 * non-blocking sockets, names, overlapped sockets: AcceptEx, ConnectEx and
 * WSARecv through a completion port, events and completion routines),
 * WinHTTP against a server of its own (chunks, redirects, POST, async),
 * winmm's timers and wave output, and console input records; all its
 * checks must pass.
 *
 * With xproccheck=build/pe/xproccheck.exe (user/w64/test/xproccheck.c), a
 * program starts copies of itself and passes them objects: inherited
 * handles (all, or a PROC_THREAD_ATTRIBUTE_HANDLE_LIST), named events,
 * mutexes, semaphores and file mappings, DuplicateHandle into and out of
 * another process, a named pipe server on a completion port with a client
 * in another process; all its checks must pass.
 *
 * With rescheck=build/pe/res/rescheck.exe (user/w64/test/rescheck.c), a
 * program lists and finds its own resources: EnumResourceTypes, -Names and
 * -Languages (W, A, Ex), FindResourceEx by language, "#N" names, LoadString.
 *
 * With guicheck=build/pe/guicheck.exe (user/w64/test/guicheck.c), a GUI
 * program checks user32 and gdi32 with no window system running: classes,
 * windows and child buttons, messages and timers, keys and clicks made with
 * SendInput, painting and text, read back pixel by pixel, and the standard
 * controls (EDIT, LISTBOX, COMBOBOX, BUTTON's kinds, list and tree views)
 * and GDI+ (drawing on a bitmap and a DC, PNG and BMP files); all its checks
 * must pass.
 *
 * Other unmodified Windows programs, each optional (name=path), are run
 * too when they are given (the Makefile looks for copies that come with
 * tools on the build machine; none is shipped with Ditto):
 *
 *   - clipboard=  clipboardy's clipboard_x86_64.exe (Rust, MinGW, no
 *                 relocations, so it must load at 0x400000): copies text
 *                 and pastes it back through Ditto's clipboard file;
 *   - fastlist=   pnpm's fastlist-x64.exe (C++, MSVC): lists the running
 *                 processes through the toolhelp API, itself among them;
 *   - cli=        setuptools' cli.exe launcher: runs the NAME-script file
 *                 beside it with the interpreter its #! line names, here
 *                 Ditto's sh;
 *   - t64=        distlib's t64.exe launcher: runs the #! command stored
 *                 after it in the same file, here sh.exe, which it finds as
 *                 Ditto's sh;
 *   - w64=        the same launcher without a console (a GUI-subsystem
 *                 program): its child writes a file, the status comes back.
 *
 * The .exe files are run by name, as any program; the kernel hands them to
 * /bin/winrun.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *KERNEL, *INITRD, *PECHECK, *RG;
static int failures;
static struct vm vm;

/* the name=path arguments that name files */
static struct extra {
    char *name, *path;
} extras[32];
static int n_extras;

static const char *extra(const char *name)
{
    for (int i = 0; i < n_extras; i++)
        if (!strcmp(extras[i].name, name)) return extras[i].path;
    return NULL;
}

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("petest: FAIL: %s\n", what);
    if (detail && *detail) print_last_lines("    ", detail, 30);
}

static void ok(const char *what) { printf("petest: ok    %s\n", what); }

static char *run(const char *cmd, double t, int *st) { return ditto_run(&vm, cmd, t, st); }

/* the text without white space at either end, as a new string */
static char *strip(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    return rstrip(xstrdup(s));
}

static int count(const char *s, const char *sub)
{
    int n = 0;
    size_t l = strlen(sub);
    for (const char *p = s; (p = strstr(p, sub)); p += l) n++;
    return n;
}

static bool is_digits(const char *s)
{
    if (!*s) return false;
    for (; *s; s++)
        if (*s < '0' || *s > '9') return false;
    return true;
}

/* the first match of an extended regex in s, its group i as a new string */
static char *re_group(const char *ere, const char *s, int i)
{
    regmatch_t m[10];
    if (!re_find(ere, s, m, 10) || m[i].rm_so < 0) return NULL;
    return xstrndup(s + m[i].rm_so, m[i].rm_eo - m[i].rm_so);
}

/* ---- the files ---- */

static void install(const char *src, const char *dst)
{
    copy_file(src, dst);
    chmod(dst, 0755);
}

static void copy_tree(const char *src, const char *dst)
{
    char *argv[] = {"cp", "-RL", (char *)src, (char *)dst, NULL};
    struct buf o = {0};
    if (run_prog(argv, &o, ERR_MERGE)) die("cp %s: %s", src, o.data);
    buf_free(&o);
}

/* a zip archive with one stored file, as distlib's launchers expect after
   the #! line (they look for its end record) */
static void add_zip(struct buf *b, const char *name, const char *text)
{
    size_t nl = strlen(name), tl = strlen(text);
    uint32_t crc = crc32_ieee(text, tl);
    size_t start = b->len;
    uint8_t h[46];
    /* the local header */
    memset(h, 0, sizeof h);
    put32(h, 0x04034b50);
    put16(h + 4, 20);               /* version needed */
    put16(h + 10, 0);               /* time */
    put16(h + 12, 0x21);            /* date: 1980-01-01 */
    put32(h + 14, crc);
    put32(h + 18, tl);
    put32(h + 22, tl);
    put16(h + 26, nl);
    buf_add(b, h, 30);
    buf_add(b, name, nl);
    buf_add(b, text, tl);
    /* the central directory */
    size_t cd = b->len;
    memset(h, 0, sizeof h);
    put32(h, 0x02014b50);
    put16(h + 4, 20);               /* made by */
    put16(h + 6, 20);               /* needed */
    put16(h + 14, 0x21);
    put32(h + 16, crc);
    put32(h + 20, tl);
    put32(h + 24, tl);
    put16(h + 28, nl);
    put32(h + 38, 0644u << 16);     /* external attributes: a Unix file */
    put32(h + 42, 0);               /* the local header's offset */
    buf_add(b, h, 46);
    buf_add(b, name, nl);
    size_t cd_len = b->len - cd;
    /* the end record */
    uint8_t e[22] = {0};
    put32(e, 0x06054b50);
    put16(e + 8, 1);
    put16(e + 10, 1);
    put32(e + 12, cd_len);
    put32(e + 16, cd - start);
    buf_add(b, e, 22);
}

/* ---- what rg -c should print: the lines that hold the needle, by file ---- */

struct count {
    char *path;
    long n;                         /* -1: not a number */
};

struct counts {
    struct count *v;
    size_t n;
};

static void counts_add(struct counts *c, const char *path, long n)
{
    c->v = xrealloc(c->v, (c->n + 1) * sizeof *c->v);
    c->v[c->n].path = xstrdup(path);
    c->v[c->n++].n = n;
}

static long counts_get(const struct counts *c, const char *path, bool *found)
{
    for (size_t i = 0; i < c->n; i++)
        if (!strcmp(c->v[i].path, path)) {
            *found = true;
            return c->v[i].n;
        }
    *found = false;
    return 0;
}

static void walk_counts(const char *dir, const char *rel, const char *needle, struct counts *want)
{
    DIR *d = opendir(dir);
    if (!d) die_errno("%s", dir);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *p = xasprintf("%s/%s", dir, e->d_name), *r = xasprintf("%s/%s", rel, e->d_name);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            walk_counts(p, r, needle, want);
        } else {
            size_t len;
            char *data = (char *)read_file(p, &len);
            long n = 0;
            size_t nl = strlen(needle);
            for (char *line = data, *end = data + len;;) {
                char *next = memchr(line, '\n', end - line);
                char *le = next ? next : end;
                if (memmem(line, le - line, needle, nl)) n++;
                if (!next) break;
                line = next + 1;
            }
            if (n) counts_add(want, r, n);
            free(data);
        }
        free(p), free(r);
    }
    closedir(d);
}

/* rg's counts against the ones computed here; the differences, or NULL */
static char *compare_counts(const struct counts *want, const char *out)
{
    struct counts got = {0};
    char *copy = xstrdup(out);
    for (char *line = copy, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *colon = strrchr(line, ':');
        char *n = colon ? colon + 1 : line;
        if (colon) *colon = 0;
        else line = "";
        for (char *c = line; *c; c++)
            if (*c == '\\') *c = '/';
        counts_add(&got, line, is_digits(n) ? atol(n) : -1);
    }
    free(copy);
    struct buf diff = {0};
    for (int pass = 0; pass < 2; pass++) {
        const struct counts *a = pass ? want : &got, *b = pass ? &got : want;
        for (size_t i = 0; i < a->n; i++) {
            bool found;
            long n = counts_get(b, a->v[i].path, &found);
            if (found && n == a->v[i].n) continue;
            if (pass && found) continue;        /* already said */
            char *f = found ? xasprintf("%ld", n) : xstrdup("None");
            if (pass) buf_printf(&diff, "%s: got None, want %ld\n", a->v[i].path, a->v[i].n);
            else buf_printf(&diff, "%s: got %ld, want %s\n", a->v[i].path, a->v[i].n, f);
            free(f);
        }
    }
    for (size_t i = 0; i < got.n; i++) free(got.v[i].path);
    free(got.v);
    return diff.len ? (char *)diff.data : NULL;
}

/* the UTF-16LE of UTF-8 text with a NUL after it, in hex, as Ditto's
   registry file keeps strings */
static char *utf16_hex(const char *s)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    const uint8_t *p = (const uint8_t *)s;
    for (;;) {
        uint32_t c = *p;
        if (c < 0x80) p++;
        else if (c < 0xE0) c = (c & 0x1F) << 6 | (p[1] & 0x3F), p += 2;
        else if (c < 0xF0) c = (c & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F), p += 3;
        else c = (c & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F), p += 4;
        if (c >= 0x10000) {
            c -= 0x10000;
            uint32_t hi = 0xD800 + (c >> 10), lo = 0xDC00 + (c & 0x3FF);
            buf_printf(&b, "%02x%02x%02x%02x", hi & 0xFF, hi >> 8, lo & 0xFF, lo >> 8);
        } else {
            buf_printf(&b, "%02x%02x", c & 0xFF, c >> 8);
        }
        if (!c) break;
    }
    return (char *)b.data;
}

/* ---- the 32-bit programs (user/w64/test/pe32), built here when clang can ---- */

static bool sh_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static bool sh_ok(const char *fmt, ...)
{
    va_list ap;
    char *cmd;
    va_start(ap, fmt);
    if (vasprintf(&cmd, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    struct buf o = {0};
    int r = run_sh(cmd, &o);
    buf_free(&o);
    free(cmd);
    return r == 0;
}

static bool build_pe32(const char *tmp, const char *root)
{
    if (!have_prog("clang") || !have_prog("clang++") || !have_prog("lld-link") || !have_prog("llvm-dlltool")) return false;
    char *d32 = xasprintf("%s/user/w64/test/pe32", src_dir()), *b32 = xasprintf("%s/b32", tmp);
    mkdir(b32, 0755);
    const char *link = "lld-link /nologo /entry:start@0 /subsystem:console /nodefaultlib /dynamicbase";
    bool ok = sh_ok("llvm-dlltool -m i386 -k -d '%s/k32.def' -l '%s/k32.lib'", d32, b32);
    static const char *const progs[][2] = {{"t32", ""}, {"t32miss", "-DMISS"}, {"t32ret", "-DRET"}};
    for (int i = 0; ok && i < 3; i++)
        ok = sh_ok("clang --target=i686-pc-windows-msvc -O1 %s -c '%s/t32.c' -o '%s/%s.o'", progs[i][1], d32, b32,
                   progs[i][0]) &&
             sh_ok("%s '/out:%s/%s.exe' '%s/%s.o' '%s/k32.lib'", link, root, progs[i][0], b32, progs[i][0], b32);
    ok = ok && sh_ok("llvm-dlltool -m i386 -d '%s/crt.def' -l '%s/crt.lib'", d32, b32) &&
         sh_ok("clang --target=i686-pc-windows-msvc -O1 -c '%s/t32crt.c' -o '%s/t32crt.o'", d32, b32) &&
         sh_ok("%s '/out:%s/t32crt.exe' '%s/t32crt.o' '%s/k32.lib' '%s/crt.lib'", link, root, b32, b32, b32) &&
         sh_ok("llvm-dlltool -m i386 -k -d '%s/adv.def' -l '%s/adv.lib'", d32, b32) &&
         sh_ok("clang --target=i686-pc-windows-msvc -O1 -c '%s/t32reg.c' -o '%s/t32reg.o'", d32, b32) &&
         sh_ok("%s '/out:%s/t32reg.exe' '%s/t32reg.o' '%s/k32.lib' '%s/adv.lib'", link, root, b32, b32, b32) &&
         /* structured exceptions: at -O0, for clang counts only calls it can't prove nounwind
            as able to raise inside __try, and a fault must come from inside it */
         sh_ok("clang --target=i686-pc-windows-msvc -O0 -fms-extensions -c '%s/t32seh.c' -o '%s/t32seh.o'", d32, b32) &&
         sh_ok("%s '/out:%s/t32seh.exe' '%s/t32seh.o' '%s/k32.lib' '%s/crt.lib'", link, root, b32, b32, b32) &&
         sh_ok("llvm-dlltool -m i386 -k -d '%s/cxx.def' -l '%s/cxx.lib'", d32, b32) &&
         sh_ok("clang++ --target=i686-pc-windows-msvc -O1 -fms-extensions -fexceptions -fcxx-exceptions "
               "-c '%s/t32cxx.cpp' -o '%s/t32cxx.o'", d32, b32) &&
         sh_ok("%s '/out:%s/t32cxx.exe' '%s/t32cxx.o' '%s/k32.lib' '%s/cxx.lib'", link, root, b32, b32, b32) &&
         /* the C++ runtime: msvcp140, vcruntime140's RTTI, type_info from msvcrt */
         sh_ok("llvm-dlltool -m i386 -d '%s/mpcp.def' -l '%s/mpcp.lib'", d32, b32) &&
         sh_ok("llvm-dlltool -m i386 -d '%s/mpvcr.def' -l '%s/mpvcr.lib'", d32, b32) &&
         sh_ok("llvm-dlltool -m i386 -d '%s/mpcrt.def' -l '%s/mpcrt.lib'", d32, b32) &&
         sh_ok("llvm-dlltool -m i386 -d '%s/glnt.def' -l '%s/glnt.lib'", d32, b32) &&
         sh_ok("clang++ --target=i686-pc-windows-msvc -O1 -fms-extensions -fexceptions -fcxx-exceptions "
               "-c '%s/t32msvcp.cpp' -o '%s/t32msvcp.o'", d32, b32) &&
         sh_ok("lld-link /nologo /entry:start /subsystem:console /nodefaultlib /dynamicbase '/out:%s/t32msvcp.exe' "
               "'%s/t32msvcp.o' '%s/k32.lib' '%s/mpcp.lib' '%s/mpvcr.lib' '%s/mpcrt.lib' '%s/glnt.lib'", root, b32, b32,
               b32, b32, b32, b32) &&
         sh_ok("clang --target=i686-pc-windows-msvc -O1 -c '%s/t32tp.c' -o '%s/t32tp.o'", d32, b32) &&
         sh_ok("%s '/out:%s/t32tp.exe' '%s/t32tp.o' '%s/k32.lib'", link, root, b32, b32);
    /* the UCRT: through the api-ms-win-crt-* DLLs and vcruntime140, a def file each */
    static const char *const ucrt[] = {"runtime", "stdio", "heap", "convert", "string", "environment", "vcruntime140"};
    char libs[1024] = "";
    for (size_t i = 0; ok && i < sizeof ucrt / sizeof *ucrt; i++) {
        ok = sh_ok("llvm-dlltool -m i386 -d '%s/ucrt/%s.def' -l '%s/u_%s.lib'", d32, ucrt[i], b32, ucrt[i]);
        size_t l = strlen(libs);
        snprintf(libs + l, sizeof libs - l, " '%s/u_%s.lib'", b32, ucrt[i]);
    }
    ok = ok && sh_ok("clang --target=i686-pc-windows-msvc -O1 -c '%s/t32ucrt.c' -o '%s/t32ucrt.o'", d32, b32) &&
         sh_ok("lld-link /nologo /entry:start /subsystem:console /nodefaultlib /dynamicbase '/out:%s/t32ucrt.exe' "
               "'%s/t32ucrt.o'%s", root, b32, libs);
    /* the C runtime where 32 bits differ: msvcrt, and the UCRT's math DLL */
    ok = ok && sh_ok("llvm-dlltool -m i386 -d '%s/clib.def' -l '%s/clib.lib'", d32, b32) &&
         sh_ok("llvm-dlltool -m i386 -d '%s/ucrt/math.def' -l '%s/u_math.lib'", d32, b32) &&
         sh_ok("clang --target=i686-pc-windows-msvc -O1 -fno-builtin -c '%s/t32clib.c' -o '%s/t32clib.o'", d32, b32) &&
         sh_ok("lld-link /nologo /entry:start /subsystem:console /nodefaultlib /dynamicbase '/out:%s/t32clib.exe' "
               "'%s/t32clib.o' '%s/k32.lib' '%s/clib.lib' '%s/u_math.lib'", root, b32, b32, b32, b32);
    /* iostreams and the locale: one program for x86 and x64; its def file for msvcp140 is
       the names it imports, as clang mangles Visual C++'s classes */
    static const struct {
        const char *name, *ver, *target, *machine, *libs, *flags, *crt;
    } io[] = {
        {"t32cppio", "140", "i686", "i386", "'%s/k32.lib' '%s/mpvcr.lib'", "-fexceptions -fcxx-exceptions", NULL},
        {"t64cppio", "140", "x86_64", "i386:x86-64", "'%s/k64.lib' '%s/mpvcr64.lib'", "-fexceptions -fcxx-exceptions",
         NULL},
        /* the same against msvcp100, in Visual C++ 2010's layouts (-DMSVCP=100) */
        {"t32io100", "100", "i686", "i386", "'%s/k32.lib' '%s/mpvcr.lib'", "-fexceptions -fcxx-exceptions", NULL},
        {"t64io100", "100", "x86_64", "i386:x86-64", "'%s/k64.lib' '%s/mpvcr64.lib'", "-fexceptions -fcxx-exceptions",
         NULL},
        /* and against msvcp90, msvcp80 and msvcp71 in their x86 layouts (streamsize an int), on the UCRT */
        {"t32io90", "90", "i686", "i386", "'%s/k32.lib' '%s/mpvcr.lib'", "-fexceptions -fcxx-exceptions", NULL},
        {"t64io90", "90", "x86_64", "i386:x86-64", "'%s/k64.lib' '%s/mpvcr64.lib'", "-fexceptions -fcxx-exceptions",
         NULL},
        {"t32io80", "80", "i686", "i386", "'%s/k32.lib' '%s/mpvcr.lib'", "-fexceptions -fcxx-exceptions", NULL},
        {"t32io71", "71", "i686", "i386", "'%s/k32.lib' '%s/mpvcr.lib'", "-fexceptions -fcxx-exceptions", NULL},
        /* and against msvcp60 in Visual C++ 6's, on msvcrt (its frame handler there) */
        {"t32io60", "60", "i686", "i386", "'%s/k32.lib'", "-fexceptions -fcxx-exceptions", "msvcrt"},
    };
    ok = ok && sh_ok("llvm-dlltool -m i386:x86-64 -d '%s/../kernel32.def' -l '%s/k64.lib'", d32, b32) &&
         sh_ok("llvm-dlltool -m i386:x86-64 -d '%s/mpvcr.def' -l '%s/mpvcr64.lib'", d32, b32);
    for (size_t i = 0; ok && i < sizeof io / sizeof *io; i++) {
        char k[512];
        snprintf(k, sizeof k, io[i].libs, b32, b32);
        ok = sh_ok("clang++ --target=%s-pc-windows-msvc -O1 -fms-extensions -fno-rtti %s -DMSVCP=%s -c '%s/tcppio.cpp' "
                   "-o '%s/%s.o'", io[i].target, io[i].flags, io[i].ver, d32, b32, io[i].name) &&
             sh_ok("{ echo 'LIBRARY msvcp%s.dll'; echo EXPORTS; llvm-nm -u '%s/%s.o' | awk '{print $2}' | "
                   "sed 's/^__imp_//' | grep '@std@@' | sort -u; } > '%s/%s.def'", io[i].ver, b32, io[i].name, b32,
                   io[i].name) &&
             sh_ok("llvm-dlltool -m %s -d '%s/%s.def' -l '%s/%s_cp.lib'", io[i].machine, b32, io[i].name, b32,
                   io[i].name) &&
             (io[i].crt ? sh_ok("{ sed 's/^LIBRARY .*/LIBRARY %s.dll/' '%s/cppiocrt.def'; echo __CxxFrameHandler3; } > "
                                "'%s/%s_crt.def'", io[i].crt, d32, b32, io[i].name) &&
                              sh_ok("llvm-dlltool -m %s -d '%s/%s_crt.def' -l '%s/%s_crt.lib'", io[i].machine, b32,
                                    io[i].name, b32, io[i].name)
                        : sh_ok("llvm-dlltool -m %s -d '%s/cppiocrt.def' -l '%s/%s_crt.lib'", io[i].machine, d32,
                                b32, io[i].name)) &&
             sh_ok("lld-link /nologo /entry:start /subsystem:console /nodefaultlib /dynamicbase '/out:%s/%s.exe' "
                   "'%s/%s.o' %s '%s/%s_cp.lib' '%s/%s_crt.lib'", root, io[i].name, b32, io[i].name, k, b32, io[i].name,
                   b32, io[i].name);
    }
    /* the old runtimes' basic_string: one program for msvcp60, msvcp71, msvcp80 and msvcp90; each def
       file the names it imports, the C runtime the one of its Visual C++ */
    static const struct {
        const char *name, *ver, *crt, *target, *machine, *k32, *flags;
    } st[] = {
        {"t32str71", "71", "msvcr71", "i686", "i386", "k32", "-fexceptions -fcxx-exceptions"},
        {"t32str80", "80", "msvcr80", "i686", "i386", "k32", "-fexceptions -fcxx-exceptions"},
        {"t32str90", "90", "msvcr90", "i686", "i386", "k32", "-fexceptions -fcxx-exceptions"},
        {"t64str90", "90", "msvcr90", "x86_64", "i386:x86-64", "k64", "-fexceptions -fcxx-exceptions"},
        /* Visual C++ 6's copy-on-write string (msvcp60, on msvcrt) */
        {"t32str60", "60", "msvcrt", "i686", "i386", "k32", "-fexceptions -fcxx-exceptions"},
    };
    for (size_t i = 0; ok && i < sizeof st / sizeof *st; i++)
        ok = sh_ok("clang++ --target=%s-pc-windows-msvc -O1 -fms-extensions -fno-rtti %s -DMSVCP=%s "
                   "-c '%s/tstrold.cpp' -o '%s/%s.o'", st[i].target, st[i].flags, st[i].ver, d32, b32, st[i].name) &&
             sh_ok("{ echo 'LIBRARY msvcp%s.dll'; echo EXPORTS; llvm-nm -u '%s/%s.o' | awk '{print $2}' | "
                   "sed 's/^__imp_//' | grep '@std@@' | sort -u; } > '%s/%s.def'", st[i].ver, b32, st[i].name, b32,
                   st[i].name) &&
             sh_ok("printf 'LIBRARY %s.dll\\nEXPORTS\\nmalloc\\nfree\\n__CxxFrameHandler3\\n' > '%s/%s_crt.def'", st[i].crt,
                   b32, st[i].name) &&
             sh_ok("llvm-dlltool -m %s -d '%s/%s.def' -l '%s/%s_cp.lib'", st[i].machine, b32, st[i].name, b32,
                   st[i].name) &&
             sh_ok("llvm-dlltool -m %s -d '%s/%s_crt.def' -l '%s/%s_crt.lib'", st[i].machine, b32, st[i].name, b32,
                   st[i].name) &&
             sh_ok("lld-link /nologo /entry:start /subsystem:console /nodefaultlib /dynamicbase '/out:%s/%s.exe' "
                   "'%s/%s.o' '%s/%s.lib' '%s/%s_cp.lib' '%s/%s_crt.lib'", root, st[i].name, b32, st[i].name, b32,
                   st[i].k32, b32, st[i].name, b32, st[i].name);
    /* tcppio again with the buffers and streams msvcp90, 80, 71 and 60 export from the DLL (-DDLLBUF),
       and the C runtime of its Visual C++ (msvcr90 ... msvcrt) */
    static const char *const bv[] = { "90", "80", "71", "60" };
    static const char *const bcrt[] = { "msvcr90", "msvcr80", "msvcr71", "msvcrt" };
    for (size_t i = 0; ok && i < sizeof bv / sizeof *bv; i++)
        ok = sh_ok("clang++ --target=i686-pc-windows-msvc -O1 -fms-extensions -fno-rtti -fexceptions -fcxx-exceptions "
                   "-DMSVCP=%s -DDLLBUF -c '%s/tcppio.cpp' -o '%s/t32buf%s.o'", bv[i], d32, b32, bv[i]) &&
             sh_ok("{ echo 'LIBRARY msvcp%s.dll'; echo EXPORTS; llvm-nm -u '%s/t32buf%s.o' | awk '{print $2}' | "
                   "sed 's/^__imp_//' | grep '@std@@' | sort -u; } > '%s/t32buf%s.def'", bv[i], b32, bv[i], b32, bv[i]) &&
             sh_ok("printf 'LIBRARY %s.dll\\nEXPORTS\\nmalloc\\nfree\\nfopen\\nfclose\\n__CxxFrameHandler3\\n' > "
                   "'%s/t32buf%s_crt.def'", bcrt[i], b32, bv[i]) &&
             sh_ok("llvm-dlltool -m i386 -d '%s/t32buf%s.def' -l '%s/t32buf%s_cp.lib'", b32, bv[i], b32, bv[i]) &&
             sh_ok("llvm-dlltool -m i386 -d '%s/t32buf%s_crt.def' -l '%s/t32buf%s_crt.lib'", b32, bv[i], b32, bv[i]) &&
             sh_ok("lld-link /nologo /entry:start /subsystem:console /nodefaultlib /dynamicbase '/out:%s/t32buf%s.exe' "
                   "'%s/t32buf%s.o' '%s/k32.lib' '%s/t32buf%s_cp.lib' '%s/t32buf%s_crt.lib'", root, bv[i], b32, bv[i], b32,
                   b32, bv[i], b32, bv[i]);
    free(d32), free(b32);
    return ok;
}

/* ---- the checks ---- */

/* a program that counts its checks: "통과:" lines and "실패 0개" last */
static void counted(const char *name, const char *cmd, int at_least, const char *what)
{
    int st;
    char *out = run(cmd, 300, &st), *last = last_line(out);
    int passed = count(out, "통과:");
    if (st == 0 && has(last, "실패 0개") && passed >= at_least) {
        char *m = xasprintf("%s%s: %d checks passed", name, what, passed);
        ok(m);
        free(m);
    } else {
        char *m = xasprintf("%s (status %d)", name, st);
        fail(m, out);
        free(m);
    }
    free(out), free(last);
}

static void check_pe32(void)
{
    int st;
    char *out = run("winrun --info32 /mnt/t32.exe", 300, &st);
    char *r1 = re_group("재배치 ([0-9]+)개[^\n]*가리키는 것 ([0-9]+)개", out, 1);
    char *r2 = re_group("재배치 ([0-9]+)개[^\n]*가리키는 것 ([0-9]+)개", out, 2);
    if (st == 0 && has(out, "함수  11개, winrun에 있음  10개  없음: DittoNotThere") && r1 && atoi(r1) > 0 &&
        !strcmp(r1, r2) && has(out, "부를 수 있는 함수 10개"))
        ok("winrun --info32: a 32-bit program's imports, what winrun lacks, its relocations");
    else
        fail("winrun --info32 t32.exe", out);
    free(out), free(r1), free(r2);

    out = run("WINRUN_PE32_MOVE=1 winrun --info32 /mnt/t32.exe", 300, &st);
    static const char moved[] = "재배치 ([0-9]+)개 \\(옮겨서 적용\\), 그중 이미지 안을 가리키는 것 ([0-9]+)개";
    r1 = re_group(moved, out, 1);
    r2 = re_group(moved, out, 2);
    if (st == 0 && r1 && atoi(r1) > 0 && !strcmp(r1, r2)) ok("a 32-bit program mapped away from its base, relocated");
    else fail("winrun --info32, moved", out);
    free(out), free(r1), free(r2);

    static const struct {
        const char *cmd, *want, *ok, *what;
    } runs[] = {
        {"winrun /mnt/t32.exe", "bcdef",
         "a 32-bit program runs: calls into winrun, LoadLibraryA, GetProcAddress, VirtualAlloc, fs:", "winrun t32.exe"},
        {"WINRUN_PE32_MOVE=1 winrun /mnt/t32.exe", "bcdef", "a 32-bit program runs relocated", "winrun t32.exe moved"},
    };
    for (size_t i = 0; i < 2; i++) {
        out = run(runs[i].cmd, 300, &st);
        char *s = strip(out);
        if (st == 0 && !strcmp(s, runs[i].want)) {
            ok(runs[i].ok);
        } else {
            char *m = xasprintf("%s (status %d)", runs[i].what, st);
            fail(m, out);
            free(m);
        }
        free(out), free(s);
    }

    out = run("winrun /mnt/t32miss.exe", 300, &st);
    if (st == 127 && has(out, "DittoNotThere") && has(out, "winrun에 없는 함수")) {
        ok("a 32-bit call to a function winrun lacks stops the program and names it");
    } else {
        char *m = xasprintf("winrun t32miss.exe (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out);

    static const struct {
        const char *cmd, *want, *ok, *what;
    } runs2[] = {
        {"winrun /mnt/t32crt.exe 하늘", "crt 하늘 mhicstq",
         "32-bit C runtime: arguments, malloc below 4 GiB, heaps, _initterm, critical sections, threads, a callback (qsort)",
         "winrun t32crt.exe"},
        {"DITTO_REGISTRY=/tmp/t32reg winrun /mnt/t32reg.exe", "rwlgdf",
         "32-bit registry (make, write, read, list, delete a tree) and folder listing (. and .. first)",
         "winrun t32reg.exe"},
    };
    for (size_t i = 0; i < 2; i++) {
        out = run(runs2[i].cmd, 300, &st);
        char *s = strip(out);
        if (st == 0 && !strcmp(s, runs2[i].want)) {
            ok(runs2[i].ok);
        } else {
            char *m = xasprintf("%s (status %d)", runs2[i].what, st);
            fail(m, out);
            free(m);
        }
        free(out), free(s);
    }

    /* exceptions: structured, and C++ */
    static const struct {
        const char *cmd, *last, *ok;
    } runs3[] = {
        {"winrun /mnt/t32seh.exe", "t32seh: 13 passed, 0 failed",
         "32-bit structured exceptions: faults, RaiseException, __except filters, __finally, vectored handlers"},
        {"winrun /mnt/t32cxx.exe", "t32cxx: 12 passed, 0 failed",
         "32-bit C++ exceptions: catch by type and by base, copies, destructors while unwinding, rethrow"},
        {"WINRUN_PE32_MOVE=1 winrun /mnt/t32cxx.exe", "t32cxx: 12 passed, 0 failed",
         "32-bit C++ exceptions in a program loaded away from its base"},
        {"winrun /mnt/t32msvcp.exe", "t32msvcp: 30 passed, 0 failed",
         "32-bit C++ runtime: msvcp140's mutexes, condition variables, clocks, _Lockit and throwers; typeid, "
         "dynamic_cast, type_info"},
        {"cd /tmp && echo 21 | winrun /mnt/t32cppio.exe; cd /", "t32cppio: 39 passed, 0 failed",
         "32-bit iostreams: cout, cin, a file buffer on FILE, string streams, the locale's facets, ios_base::failure"},
        {"cd /tmp && echo 21 | winrun /mnt/t64cppio.exe; cd /", "t64cppio: 39 passed, 0 failed",
         "64-bit iostreams: cout, cin, a file buffer on FILE, string streams, the locale's facets, ios_base::failure, "
         "_Xlength_error"},
        {"cd /tmp && echo 21 | winrun /mnt/t32io100.exe; cd /", "t32io100: 42 passed, 0 failed",
         "32-bit msvcp100 iostreams: the same in Visual C++ 2010's layouts (the stream buffer's lock, _Xsgetn_s, "
         "facets without virtual _Incref)"},
        {"cd /tmp && echo 21 | winrun /mnt/t64io100.exe; cd /", "t64io100: 42 passed, 0 failed",
         "64-bit msvcp100 iostreams: the same in Visual C++ 2010's layouts"},
        {"cd /tmp && echo 21 | winrun /mnt/t32io90.exe; cd /", "t32io90: 40 passed, 0 failed",
         "32-bit msvcp90 iostreams: Visual C++ 2008's x86 layouts (streamsize an int, no 8-byte alignment) and "
         "names (H and J for streamsize and streamoff)"},
        {"cd /tmp && echo 21 | winrun /mnt/t64io90.exe; cd /", "t64io90: 40 passed, 0 failed",
         "64-bit msvcp90 iostreams: Visual C++ 2008's x64 layouts and names, ios_base::failure thrown"},
        {"cd /tmp && echo 21 | winrun /mnt/t32io80.exe; cd /", "t32io80: 40 passed, 0 failed",
         "32-bit msvcp80 iostreams: Visual C++ 2005's x86 layouts and names"},
        {"cd /tmp && echo 21 | winrun /mnt/t32io71.exe; cd /", "t32io71: 39 passed, 0 failed",
         "32-bit msvcp71 iostreams: Visual C++ 2003's x86 layouts (no _Xsgetn_s; mbstate_t an int)"},
        {"cd /tmp && echo 21 | winrun /mnt/t32io60.exe; cd /", "t32io60: 41 passed, 0 failed",
         "32-bit msvcp60 iostreams: Visual C++ 6's layouts (no stream buffer lock or _Lock, _Stdstr last, fewer facet "
         "virtuals) and names (the seekdir enum, three-argument stream constructors), on msvcrt"},
        {"cd /tmp && echo 21 | winrun /mnt/t32buf90.exe; cd /", "t32buf90: 62 passed, 0 failed",
         "32-bit msvcp90: basic_stringbuf, basic_filebuf and the string and file streams from the DLL, on msvcr90"},
        {"cd /tmp && echo 21 | winrun /mnt/t32buf80.exe; cd /", "t32buf80: 62 passed, 0 failed",
         "32-bit msvcp80: the DLL's buffers and streams, on msvcr80"},
        {"cd /tmp && echo 21 | winrun /mnt/t32buf71.exe; cd /", "t32buf71: 61 passed, 0 failed",
         "32-bit msvcp71: the DLL's buffers and streams (mbstate_t an int), on msvcr71"},
        {"cd /tmp && echo 21 | winrun /mnt/t32buf60.exe; cd /", "t32buf60: 66 passed, 0 failed",
         "32-bit msvcp60: the DLL's buffers and streams, str() with the copy-on-write string, on msvcrt"},
        {"winrun /mnt/t32str71.exe", "t32str71: 48 passed, 0 failed",
         "32-bit msvcp71: std::string and its wide string (unsigned short) from the DLL, in its layout"},
        {"winrun /mnt/t32str80.exe", "t32str80: 48 passed, 0 failed",
         "32-bit msvcp80: std::string and std::wstring from the DLL, in its layout"},
        {"winrun /mnt/t32str90.exe", "t32str90: 48 passed, 0 failed",
         "32-bit msvcp90: std::string and std::wstring from the DLL, their throwers"},
        {"winrun /mnt/t64str90.exe", "t64str90: 48 passed, 0 failed",
         "64-bit msvcp90: std::string and std::wstring from the DLL, in its layout, their throwers"},
        {"winrun /mnt/t32str60.exe", "t32str60: 72 passed, 0 failed",
         "32-bit msvcp60: Visual C++ 6's copy-on-write std::string and its wide string, pointer iterators, on msvcrt"},
        {"cd /tmp && winrun /mnt/t32tp.exe; cd /", "t32tp: 12 passed, 0 failed",
         "32-bit callbacks: APCs between threads, timer and ReadFileEx routines, thread pool work, timers, waits"},
        {"cd /tmp && winrun /mnt/t32clib.exe; cd /", "t32clib: 35 passed, 0 failed",
         "32-bit C runtime: x87 results and control word, kept strings and structures, FILE, scanf, errno, "
         "setjmp and longjmp"},
        {"cd /tmp && WINRUN_PE32_MOVE=1 winrun /mnt/t32clib.exe; cd /", "t32clib: 35 passed, 0 failed",
         "32-bit C runtime in a program loaded away from its base"},
    };
    for (size_t i = 0; i < sizeof runs3 / sizeof *runs3; i++) {
        out = run(runs3[i].cmd, 300, &st);
        char *l = last_line(out);
        if (st == 0 && !strcmp(l, runs3[i].last)) {
            ok(runs3[i].ok);
        } else {
            char *m = xasprintf("%s (status %d)", runs3[i].cmd, st);
            fail(m, out);
            free(m);
        }
        free(out), free(l);
    }
    out = run("cd /tmp && T32UCRT=값 winrun /mnt/t32ucrt.exe 하나; cd /", 300, &st);
    {
        char *l = last_line(out);
        if (st == 0 && has(out, "t32ucrt: 18 passed, 0 failed") && !strcmp(l, "t32ucrt: atexit ran"))
            ok("32-bit UCRT: startup, onexit tables, printf through __stdio_common_*, files, strtol, errno, atexit");
        else {
            char *m = xasprintf("winrun t32ucrt.exe (status %d)", st);
            fail(m, out);
            free(m);
        }
        free(out), free(l);
    }
    out = run("winrun /mnt/t32seh.exe crash", 300, &st);
    if (st == 5 && has(out, "처리되지 않은 예외 0xC0000005") && has(out, "t32seh.exe+0x"))
        ok("an unhandled 32-bit fault is reported with where it happened, status 5");
    else {
        char *m = xasprintf("winrun t32seh.exe crash (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out);

    /* a program an installer registered (an uninstall entry) is a tile in the start menu */
    char *name = utf16_hex("윈도우 시험 앱"), *icon = utf16_hex("\"C:\\mnt\\t32.exe\",0");
    char *cmd = xasprintf("mkdir -p /Windows/System32/config && printf '"
                          "DITTO-REGISTRY 1\\n"
                          "K SOFTWARE\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall\\\\Ditto%%%%20Test\\n"
                          "V DisplayName 1 %s\\n"
                          "V DisplayIcon 1 %s\\n"
                          "' > /Windows/System32/config/ditto.reg && dwin --apps | grep t32",
                          name, icon);
    out = run(cmd, 300, &st);
    if (st == 0 && has(out, "윈도우 시험 앱") && has(out, "/mnt/t32.exe")) {
        ok("a Windows program an installer registered shows in the start menu");
    } else {
        char *m = xasprintf("dwin --apps with an uninstall entry (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out), free(cmd), free(name), free(icon);
    free(run("rm -f /Windows/System32/config/ditto.reg", 300, &st));

    out = run("winrun /mnt/t32ret.exe", 300, &st);
    if (st == 7) {
        ok("a 32-bit program's entry returning ends it with that status");
    } else {
        char *m = xasprintf("winrun t32ret.exe (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out);
}

static void check_rg(const char *src)
{
    int st;
    char *out = run("/mnt/rg.exe --version", 300, &st);
    if (st == 0 && starts_with(out, "ripgrep ")) {
        char *nl = strchr(out, '\n');
        char *m = xasprintf("rg.exe --version: %.*s", nl ? (int)(nl - out) : (int)strlen(out), out);
        ok(m);
        free(m);
    } else {
        fail("rg.exe --version", out);
    }
    free(out);

    static const char *const needles[] = {"WINAPI", "static", "한글"};
    for (int i = 0; i < 3; i++) {
        struct counts want = {0};
        walk_counts(src, "/mnt/src", needles[i], &want);
        char *cmd = xasprintf("/mnt/rg.exe -c -F '%s' /mnt/src", needles[i]);
        out = run(cmd, 300, &st);
        char *diff = compare_counts(&want, out);
        if (st == (want.n ? 0 : 1) && !diff) {
            long lines = 0;
            for (size_t k = 0; k < want.n; k++) lines += want.v[k].n;
            char *m = xasprintf("rg.exe -c %s: %zu files, %ld lines, as expected", needles[i], want.n, lines);
            ok(m);
            free(m);
        } else {
            char *m = xasprintf("rg.exe -c %s (status %d)", needles[i], st);
            fail(m, diff ? diff : out);
            free(m);
        }
        for (size_t k = 0; k < want.n; k++) free(want.v[k].path);
        free(want.v), free(diff), free(out), free(cmd);
    }

    out = run("printf 'abc\\n한글 줄\\n' | /mnt/rg.exe -n 한글", 300, &st);
    char *s = strip(out);
    if (st == 0 && !strcmp(s, "2:한글 줄")) {
        ok("rg.exe reads a pipe");
    } else {
        char *m = xasprintf("rg.exe on a pipe (status %d)", st), *r = py_repr(out);
        fail(m, r);
        free(m), free(r);
    }
    free(out), free(s);

    out = run("/mnt/rg.exe x /mnt/없는곳", 300, &st);
    if (st == 2 && has(out, "지정된 파일을 찾을 수 없습니다")) ok("rg.exe's error for a missing path is in Korean");
    else fail("rg.exe on a missing path", out);
    free(out);
}

static void check_cxx(const char *name, const char *form)
{
    int st;
    char *cmd = xasprintf("/mnt/%s.exe", name), *what = xasprintf(" (C++ exceptions with %s tables, RTTI)", form);
    char *exe = xasprintf("%s.exe", name);
    counted(exe, cmd, 39, what);
    free(cmd), free(what), free(exe);

    cmd = xasprintf("/mnt/%s.exe terminate", name);
    char *out = run(cmd, 300, &st);
    if (st == 9 && has(out, "terminate 호출됨")) {
        char *m = xasprintf("%s.exe: a throw out of a noexcept function calls the set_terminate handler", name);
        ok(m);
        free(m);
    } else {
        char *m = xasprintf("%s.exe terminate (status %d)", name, st);
        fail(m, out);
        free(m);
    }
    free(out), free(cmd);

    cmd = xasprintf("/mnt/%s.exe unhandled", name);
    out = run(cmd, 300, &st);
    char *where = xasprintf("%s.exe+0x", name);
    if (st == 3 && has(out, "처리되지 않은 C++ 예외 (class std::runtime_error: \"디스크가 꽉 찼어요\")") && has(out, where)) {
        char *m = xasprintf("%s.exe: an uncaught C++ exception is reported with its type and what()", name);
        ok(m);
        free(m);
    } else {
        char *m = xasprintf("%s.exe unhandled (status %d)", name, st);
        fail(m, out);
        free(m);
    }
    free(out), free(cmd), free(where);
}

static void check_dlltest(void)
{
    int st;
    char *out = run("/mnt/dll/dlltest.exe", 300, &st), *s = strip(out);
    int passed = count(out, "통과:");
    char *tail = xasprintf("통과 %d개, 실패 0개\ndlla: DLL_PROCESS_DETACH\ndllb: DLL_PROCESS_DETACH", passed);
    size_t sl = strlen(s), tl = strlen(tail);
    bool tail_ok = sl >= tl && !strcmp(s + sl - tl, tail) && (sl == tl || s[sl - tl - 1] == '\n');
    if (st == 0 && passed >= 30 && tail_ok) {
        char *m = xasprintf("dlltest.exe and its DLLs: %d checks passed, DLL_PROCESS_DETACH in order", passed);
        ok(m);
        free(m);
    } else {
        char *m = xasprintf("dlltest.exe (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out), free(s), free(tail);

    out = run("/mnt/dll-missing/dlltest.exe", 300, &st);
    if (st == 127 && has(out, "dllb.dll") && has(out, "찾지 못했습니다")) {
        ok("a program whose DLL is missing doesn't start, and the message names the DLL");
    } else {
        char *m = xasprintf("dlltest.exe without dllb.dll (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out);
}

/* "NAME: N개 통과, M개 실패" with M 0 and N at least at_least */
static void summed(const char *name, int at_least, const char *what)
{
    int st;
    char *cmd = xasprintf("/mnt/%s.exe", name), *out = run(cmd, 300, &st);
    char *re = xasprintf("%s: ([0-9]+)개 통과, ([0-9]+)개 실패", name);
    char *n = re_group(re, out, 1), *f = re_group(re, out, 2);
    int passed = n ? atoi(n) : 0;
    if (st == 0 && n && !strcmp(f, "0") && passed >= at_least) {
        char *m = xasprintf("%s.exe (%s): %d checks passed", name, what, passed);
        ok(m);
        free(m);
    } else {
        char *m = xasprintf("%s.exe (status %d)", name, st);
        fail(m, out);
        free(m);
    }
    free(cmd), free(out), free(re), free(n), free(f);
}

/* rescheck.exe (user/w64/test/rescheck.c): its own resources listed and
 * found through kernel32 */
static void check_rescheck(void)
{
    int st;
    char *out = run("/mnt/rescheck.exe", 300, &st);
    char *n = re_group("rescheck: ([0-9]+) passed, ([0-9]+) failed", out, 1);
    char *f = re_group("rescheck: ([0-9]+) passed, ([0-9]+) failed", out, 2);
    if (st == 0 && n && f && !strcmp(f, "0") && atoi(n) >= 21) {
        char *m = xasprintf("rescheck.exe: EnumResourceTypes/Names/Languages (W, A, Ex), FindResourceEx, LoadString: "
                            "%s checks passed", n);
        ok(m);
        free(m);
    } else {
        char *m = xasprintf("rescheck.exe (status %d)", st);
        fail(m, out);
        free(m);
    }
    free(out), free(n), free(f);
}

/* The path winrun printed for its crash report ("오류 보고서를 PATH에
 * 저장했습니다"), or NULL */
static char *crash_path(const char *out)
{
    static const char before[] = "오류 보고서를 ", after[] = "에 저장했습니다";
    const char *p = strstr(out, before);
    if (!p) return NULL;
    p += strlen(before);
    const char *e = strstr(p, after);
    return e ? xstrndup(p, (size_t)(e - p)) : NULL;
}

/* rescheck.exe crash: an access violation two calls deep; winrun's crash
 * report names the place, the registers, the stack's return addresses,
 * the last calls and the missing import.  rescheck.exe missing: a call to
 * a function winrun lacks fails with ERROR_CALL_NOT_IMPLEMENTED. */
static void check_crash_report(void)
{
    int st;
    free(run("rm -rf /root/ditto-crash", 60, &st));
    char *out = run("/mnt/rescheck.exe crash", 300, &st);
    char *path = crash_path(out);
    char *cmd = path ? xasprintf("cat %s", path) : NULL;
    char *rep = cmd ? run(cmd, 60, &st) : xstrdup("");
    bool good = path && has(out, "0x480") && has(out, "rescheck.exe+0x") && !strncmp(path, "/root/ditto-crash/winrun-rescheck.exe-", 38) &&
              has(rep, "winrun crash report") && has(rep, "exception 0xC0000005 at rescheck.exe+0x") && has(rep, "rip=") &&
              has(rep, "return addresses on the stack") && count(rep, ": rescheck.exe+0x") >= 2 && has(rep, "GetModuleHandleW") &&
              has(rep, "SetLastError") && has(rep, "rescheck.exe\n") && has(rep, "kernel32!DittoNotThere");
    if (good) ok("an unhandled access violation writes ~/ditto-crash/winrun-rescheck.exe-*.txt: place, registers, stack, last calls, modules");
    else fail("rescheck.exe crash: the crash report", rep && *rep ? rep : out);
    free(out), free(path), free(cmd), free(rep);
    out = run("/mnt/rescheck.exe missing", 300, &st);
    if (st == 0 && has(out, "DittoNotThere returned 0, error 120") && has(out, "kernel32.dll!DittoNotThere"))
        ok("a call to a function winrun lacks fails (0, ERROR_CALL_NOT_IMPLEMENTED) and is named once");
    else fail("rescheck.exe missing", out);
    free(out);
}

/* winrun --missing: what a program needs that winrun lacks, its own DLLs
 * followed (user/w64/missing.c) */
static void check_missing_list(void)
{
    int st;
    char *out = run("winrun --missing /mnt/rescheck.exe", 120, &st);
    if (st == 1 && has(out, "kernel32.dll: 함수 ") && has(out, "없는 것 1개: DittoNotThere") && has(out, "요약: 없는 함수 1개"))
        ok("winrun --missing rescheck.exe names the one function winrun lacks");
    else fail("winrun --missing rescheck.exe", out);
    free(out);
    if (extra("dlltest")) {
        out = run("winrun --missing /mnt/dll/dlltest.exe", 120, &st);
        if (st == 0 && has(out, "[dlla.dll]") && has(out, "[dllb.dll]") && has(out, "요약: 없는 함수 0개, 없는 DLL 0개"))
            ok("winrun --missing follows the program's own DLLs (and its delay-loaded one)");
        else fail("winrun --missing dlltest.exe", out);
        free(out);
        out = run("winrun --missing /mnt/dll-missing/dlltest.exe", 120, &st);
        if (st == 1 && has(out, "dllb.dll") && has(out, "DLL이 없습니다") && has(out, "없는 DLL 1개"))
            ok("winrun --missing names a DLL that is neither in Ditto nor beside the program");
        else fail("winrun --missing dll-missing/dlltest.exe", out);
        free(out);
    }
}

static void check_gl(void)
{
    summed("glcheck", 158, "OpenGL 1.1 to 1.5 through opengl32 and glu32, read back with glReadPixels");
    /* the triangles drawn on 1, 3 and 4 threads: the same picture, bit for bit */
    static const int threads[] = {1, 3, 4};
    char *hashes[3];
    for (int i = 0; i < 3; i++) {
        int st;
        char *cmd = xasprintf("DITTO_GL_THREADS=%d /mnt/glcheck.exe hash", threads[i]), *h = run(cmd, 300, &st);
        char *hm = re_group("그림 해시 ([0-9A-F]{8})", h, 1);
        hashes[i] = st == 0 && hm ? xstrdup(hm) : xasprintf("(status %d)", st);
        free(cmd), free(h), free(hm);
    }
    if (!strcmp(hashes[0], hashes[1]) && !strcmp(hashes[0], hashes[2]) && hashes[0][0] != '(') {
        char *m = xasprintf("OpenGL on 1, 3 and 4 threads draws the same picture (hash %s)", hashes[0]);
        ok(m);
        free(m);
    } else {
        char *d = xasprintf("%s %s %s", hashes[0], hashes[1], hashes[2]);
        fail("OpenGL on 1, 3 and 4 threads", d);
        free(d);
    }
    for (int i = 0; i < 3; i++) free(hashes[i]);
}

/* the output, stripped, must be exactly these lines */
static void lines_are(const char *cmd, const char *want, const char *okmsg, const char *what)
{
    int st;
    char *out = run(cmd, 300, &st), *s = strip(out);
    if (!strcmp(s, want)) ok(okmsg);
    else fail(what, out);
    free(out), free(s);
}

static void check_others(void)
{
    static const char *const names[] = {"clipboard", "fastlist", "cli", "t64", "w64"};
    for (int i = 0; i < 5; i++)
        if (!extra(names[i])) printf("petest: %s.exe not found; skipped\n", names[i]);
    int st;
    if (extra("clipboard")) {
        char *out = run("echo '클립보드 한글 abc' | /mnt/clipboard.exe --copy && /mnt/clipboard.exe --paste", 300, &st);
        char *s = strip(out);
        if (st == 0 && !strcmp(s, "클립보드 한글 abc")) {
            ok("clipboard.exe (Rust, loads at 0x400000) copies and pastes");
        } else {
            char *m = xasprintf("clipboard.exe (status %d)", st), *r = py_repr(out);
            fail(m, r);
            free(m), free(r);
        }
        free(out), free(s);
    }
    if (extra("fastlist")) {
        char *out = run("/mnt/fastlist.exe", 300, &st);
        /* each line: pid, parent pid and name, with tabs between */
        int rows = 0;
        bool me = false;
        char *copy = xstrdup(out);
        for (char *line = copy, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            rows++;
            char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            if (!t2 || strchr(t2 + 1, '\t')) continue;
            *t1 = *t2 = 0;
            if (!strcmp(t2 + 1, "fastlist.exe") && is_digits(line) && is_digits(t1 + 1)) me = true;
        }
        free(copy);
        if (st == 0 && me && rows >= 3) {
            char *m = xasprintf("fastlist.exe (C++, toolhelp) lists %d processes, itself among them", rows);
            ok(m);
            free(m);
        } else {
            char *m = xasprintf("fastlist.exe (status %d)", st);
            fail(m, out);
            free(m);
        }
        free(out);
    }
    if (extra("cli"))
        lines_are("cd /mnt && ./cli.exe 하나 'b c'; echo \"status $?\"; cd /", "cli: 하나 b c\nstatus 4",
                  "cli.exe runs cli-script.py with the #! interpreter, and passes on its status", "cli.exe");
    if (extra("w64"))
        lines_are("rm -f /tmp/w64.out; /mnt/w64.exe 둘 'd e'; echo \"status $?\"; cat /tmp/w64.out",
                  "status 9\nw64: 둘 d e",
                  "w64.exe (windowless launcher, a GUI-subsystem program) runs the #! command after it", "w64.exe");
    if (extra("t64"))
        lines_are("/mnt/t64.exe 하나 'b c'; echo \"status $?\"", "t64: 하나 b c\nstatus 6",
                  "t64.exe runs the #! command stored after it (sh.exe is Ditto's sh)", "t64.exe");
}

static int test(const char *tmp)
{
    char *root = xasprintf("%s/root", tmp);
    mkdir(root, 0755);
    char *p = xasprintf("%s/pecheck.exe", root);
    install(PECHECK, p);
    free(p);
    p = xasprintf("%s/notpe.exe", root);
    {
        struct buf b = {0};
        buf_adds(&b, "MZ");
        buf_zero(&b, 200);
        buf_adds(&b, "not a Windows program\n");
        write_file(p, b.data, b.len);
        chmod(p, 0755);
        buf_free(&b);
    }
    free(p);
    bool t32 = build_pe32(tmp, root);
    char *src = xasprintf("%s/src", root);
    mkdir(src, 0755);
    char *s1 = xasprintf("%s/user/w64", src_dir()), *s2 = xasprintf("%s/kernel/proc", src_dir());
    char *d1 = xasprintf("%s/w64", src), *d2 = xasprintf("%s/proc", src);
    copy_tree(s1, d1);
    copy_tree(s2, d2);
    free(s1), free(s2), free(d1), free(d2);
    if (RG) {
        p = xasprintf("%s/rg.exe", root);
        install(RG, p);
        free(p);
    }
    for (int i = 0; i < n_extras; i++) {
        const char *name = extras[i].name;
        if (!strcmp(name, "dlltest")) continue;     /* copied with its DLLs below */
        char *exe = xasprintf("%s/%s.exe", root, name);
        size_t n;
        uint8_t *data = read_file(extras[i].path, &n);
        struct buf b = {0};
        buf_add(&b, data, n);
        free(data);
        /* t64 runs the #! line stored after it; a zip follows, as distlib
           writes it (the launcher looks for its end record) */
        if (!strcmp(name, "t64")) {
            buf_adds(&b, "#!sh.exe -c \"echo t64: $2 $3; exit 6\" x\n");
            add_zip(&b, "__main__", "echo t64\n");
        } else if (!strcmp(name, "w64")) {
            /* the windowless launcher: its child writes a file */
            buf_adds(&b, "#!sh.exe -c \"echo w64: $2 $3 > /tmp/w64.out; exit 9\" x\n");
            add_zip(&b, "__main__", "echo w64\n");
        }
        write_file(exe, b.data, b.len);
        chmod(exe, 0755);
        buf_free(&b);
        free(exe);
    }
    if (extra("dlltest")) {
        char *d = dir_of(extra("dlltest"));
        static const char *const all[] = {"dlltest.exe", "dlla.dll", "dllb.dll", "dllc.dll", NULL};
        static const char *const some[] = {"dlltest.exe", "dlla.dll", NULL};
        const char *subs[] = {"dll", "dll-missing"};
        const char *const *lists[] = {all, some};
        for (int k = 0; k < 2; k++) {
            char *sd = xasprintf("%s/%s", root, subs[k]);
            mkdir(sd, 0755);
            for (const char *const *f = lists[k]; *f; f++) {
                char *a = xasprintf("%s/%s", d, *f), *b = xasprintf("%s/%s", sd, *f);
                copy_file(a, b);
                free(a), free(b);
            }
            char *e = xasprintf("%s/dlltest.exe", sd);
            chmod(e, 0755);
            free(e), free(sd);
        }
        free(d);
    }
    if (extra("cli")) {
        /* the launcher runs NAME-script.py beside it; that name is its rule */
        p = xasprintf("%s/cli-script.py", root);
        static const char script[] = "#!/bin/sh\necho \"cli: $1 $2\"\nexit 4\n";
        write_file(p, script, strlen(script));
        free(p);
    }
    char *img = xasprintf("%s/pe.img", tmp);
    {
        char *argv[] = {"mkfs.ext4", "-q", "-F", "-d", root, img, "64M", NULL};
        struct buf o = {0};
        if (run_prog(argv, &o, ERR_MERGE)) die("mkfs.ext4 failed: %s", o.data);
        buf_free(&o);
    }

    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .disks = disks};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    int st;
    char *out = run("mount /dev/vda /mnt", 300, &st);
    if (st) {
        fail("mount", out);
        free(out);
        vm_close(&vm);
        return 1;
    }
    free(out);

    counted("pecheck.exe", "/mnt/pecheck.exe", 60, "");

    out = run("cd /mnt && ./pecheck.exe crash; cd /", 300, &st);
    if (has(out, "처리되지 않은 예외 0xC0000005") && has(out, "pecheck.exe+0x"))
        ok("an unhandled exception is reported, with where it happened");
    else
        fail("the report of an unhandled exception", out);
    free(out);
    out = run("/mnt/pecheck.exe crash >/dev/null 2>&1", 300, &st);
    if (st == 5) {
        ok("and the program ends with status 5");
    } else {
        char *m = xasprintf("the status after an unhandled exception: %d", st);
        fail(m, NULL);
        free(m);
    }
    free(out);

    out = run("/mnt/notpe.exe", 300, &st);
    if (st != 0 && !has(out, "Windows") && !has(out, "윈도우") && !has(out, "winrun"))
        ok("a file that only starts with MZ is not run");
    else
        fail("a file that only starts with MZ", out);
    free(out);

    if (t32) check_pe32();
    if (!RG) printf("petest: rg.exe not found; the ripgrep part is skipped\n");
    else check_rg(src);
    if (extra("cxxcheck")) check_cxx("cxxcheck", "FH3");
    if (extra("cxxcheck4")) check_cxx("cxxcheck4", "FH4");
    if (extra("dlltest")) check_dlltest();
    if (extra("guicheck"))
        counted("guicheck.exe", "/mnt/guicheck.exe", 115,
                " (windows, messages, SendInput, timers, GDI drawing read back, MessageBox, standard controls, GDI+)");
    if (extra("glcheck")) check_gl();
    if (extra("netcheck"))
        summed("netcheck", 68, "Windows Sockets on the loopback, overlapped sockets, WinHTTP, winmm timers and wave output, console input");
    if (extra("xproccheck"))
        summed("xproccheck", 34, "inheritance, names, DuplicateHandle and named pipes between processes");
    if (extra("rescheck")) check_rescheck(), check_crash_report(), check_missing_list();
    check_others();
    free(run("umount /mnt", 300, &st));
    ditto_poweroff(&vm, 60);
    vm_close(&vm);
    free(root), free(src), free(img);
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "petest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: petest KERNEL INITRD pecheck.exe [rg.exe] [name=path ...]");
    KERNEL = argv[1];
    INITRD = argv[2];
    PECHECK = argv[3];
    struct stat st;
    if (argc > 4 && stat(argv[4], &st) == 0 && S_ISREG(st.st_mode)) RG = argv[4];
    for (int i = 5; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq || !eq[1] || stat(eq + 1, &st) || !S_ISREG(st.st_mode)) continue;
        char *name = xstrndup(argv[i], eq - argv[i]);
        int k;
        for (k = 0; k < n_extras && strcmp(extras[k].name, name); k++)
            ;
        if (k == n_extras) {
            if (n_extras == 32) die("too many name=path arguments");
            n_extras++;
        } else {
            free(extras[k].name);
        }
        extras[k].name = name;
        extras[k].path = eq + 1;
    }
    char *tmp = make_temp_dir("petest-");
    int r = test(tmp);
    remove_tree(tmp);
    free(tmp);
    if (r) return r;
    if (failures) printf("petest: %d failed\n", failures);
    else printf("petest: all passed\n");
    return failures ? 1 : 0;
}
