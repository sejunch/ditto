/*
 * appimage.c: AppImages, the "one file is the app" format of Linux desktops.
 *
 *   appimage info 파일            what it is (type 1 or 2), its name, version, update info
 *   appimage run 파일 [인자...]   run it; without FUSE, through --appimage-extract-and-run
 *   appimage integrate [-y] [--run] 파일
 *                                 copy it to ~/Applications and put it in the launcher
 *   appimage remove 이름|파일     take it out of the launcher (and ~/Applications)
 *   appimage list                 the integrated ones
 *   appimage update 이름|파일     a new version through AppImageUpdate, when it is there
 *
 * An AppImage is an ELF program (its runtime) with a file system after it:
 * type 2 has "AI\2" at byte 8 and a SquashFS image right after the ELF's
 * section headers; type 1 is an ISO 9660 image whose first 32 KiB hold the
 * runtime ("AI\1").  Running it is the runtime's work: it mounts the image
 * with FUSE (fusermount3, or libfuse2 for the old runtime and type 1) and
 * starts the AppRun inside.
 *
 * Integration does what AppImageLauncher does, without running the
 * AppImage: the file goes to ~/Applications (a copy; the download stays),
 * its .desktop entry and icon are read out of the image (SquashFS with
 * unsquashfs -o, ISO 9660 here) and written as
 * ~/.local/share/applications/appimagekit_<md5>-<name>.desktop and
 * ~/.local/share/icons/hicolor/<size>/apps/appimagekit_<md5>_<icon>.png,
 * md5 being that of the file's URI (libappimage's naming, which other
 * AppImage tools recognise).  Exec goes through `appimage run`, so the
 * launcher's tile works even where FUSE does not.  An entry that says
 * X-AppImage-Integrate=false is not integrated.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmd.h"

/* Paths and names are cut at their buffers on purpose (none comes near). */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#define DITTO_BIN "/usr/lib/ditto/bin"

/* ---- MD5 (RFC 1321), for libappimage's names ---- */

struct md5 { uint32_t h[4]; uint64_t n; uint8_t buf[64]; };

static void md5_block(struct md5 *m, const uint8_t *p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const uint8_t S[64] = { 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                   5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                                   4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                   6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21 };
    uint32_t w[16];
    for (int i = 0; i < 16; i++) w[i] = p[4 * i] | p[4 * i + 1] << 8 | p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;
    uint32_t a = m->h[0], b = m->h[1], c = m->h[2], d = m->h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        uint32_t t = d;
        d = c;
        c = b;
        uint32_t x = a + f + K[i] + w[g];
        b = b + (x << S[i] | x >> (32 - S[i]));
        a = t;
    }
    m->h[0] += a, m->h[1] += b, m->h[2] += c, m->h[3] += d;
}

static void md5_hex(const void *data, size_t len, char out[33])
{
    struct md5 m = { { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 }, 0, { 0 } };
    const uint8_t *p = data;
    size_t i = 0;
    for (; i + 64 <= len; i += 64) md5_block(&m, p + i);
    uint8_t last[128] = { 0 };
    size_t r = len - i;
    memcpy(last, p + i, r);
    last[r] = 0x80;
    size_t tot = r + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++) last[tot - 8 + k] = (uint8_t)(bits >> (8 * k));
    md5_block(&m, last);
    if (tot == 128) md5_block(&m, last + 64);
    for (int k = 0; k < 16; k++) snprintf(out + 2 * k, 3, "%02x", (m.h[k / 4] >> (8 * (k % 4))) & 0xff);
}

/* ---- what the file is ---- */

struct ai {
    int type;               /* 1 or 2; 0 not an AppImage */
    uint64_t offset;        /* type 2: where the SquashFS image starts */
    bool dynamic;           /* the runtime loads libraries (the old one: libfuse.so.2) */
};

static bool pread_all(int fd, void *buf, size_t n, uint64_t off)
{
    return pread(fd, buf, n, (off_t)off) == (ssize_t)n;
}

static uint64_t get(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/* The end of the ELF's section headers: where the runtime ends. */
static uint64_t elf_end(const uint8_t *h)
{
    if (h[4] == 2) return get(h + 0x28, 8) + get(h + 0x3A, 2) * get(h + 0x3C, 2);
    return get(h + 0x20, 4) + get(h + 0x2E, 2) * get(h + 0x30, 2);
}

static struct ai probe(const char *path)
{
    struct ai a = { 0, 0, false };
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return a;
    uint8_t h[64], m[8];
    if (pread_all(fd, h, sizeof h, 0) && !memcmp(h, "\177ELF", 4)) {
        /* a PT_INTERP program header: the old runtime */
        bool e64 = h[4] == 2;
        uint64_t phoff = e64 ? get(h + 0x20, 8) : get(h + 0x1C, 4);
        uint64_t phent = get(h + (e64 ? 0x36 : 0x2A), 2), phnum = get(h + (e64 ? 0x38 : 0x2C), 2);
        for (uint64_t i = 0; i < phnum && i < 64; i++) {
            uint8_t ph[4];
            if (pread_all(fd, ph, 4, phoff + i * phent) && get(ph, 4) == 3) a.dynamic = true;
        }
        bool magic = h[8] == 'A' && h[9] == 'I';
        uint8_t iso[5];
        if ((magic && h[10] == 1) || (pread_all(fd, iso, 5, 32769) && !memcmp(iso, "CD001", 5) && (!magic || h[10] == 1))) {
            a.type = 1;
        } else {
            uint64_t off = elf_end(h);
            if (pread_all(fd, m, 4, off) && !memcmp(m, "hsqs", 4) && (!magic || h[10] == 2)) {
                a.type = 2;
                a.offset = off;
            }
        }
    }
    close(fd);
    return a;
}

/* A section of the runtime by name (".upd_info"): its text, NULL when none. */
static char *elf_section_text(const char *path, const char *want)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    uint8_t h[64];
    char *res = NULL;
    if (!pread_all(fd, h, sizeof h, 0) || h[4] != 2) goto out;
    uint64_t shoff = get(h + 0x28, 8), shent = get(h + 0x3A, 2), shnum = get(h + 0x3C, 2), shstr = get(h + 0x3E, 2);
    if (shent < 64 || shnum > 1024 || shstr >= shnum) goto out;
    uint8_t s[64];
    if (!pread_all(fd, s, 64, shoff + shstr * shent)) goto out;
    uint64_t stroff = get(s + 0x18, 8), strsize = get(s + 0x20, 8);
    if (strsize > 1 << 20) goto out;
    char *names = calloc(1, strsize + 1);
    if (!names || !pread_all(fd, names, strsize, stroff)) { free(names); goto out; }
    for (uint64_t i = 0; i < shnum; i++) {
        if (!pread_all(fd, s, 64, shoff + i * shent)) break;
        uint64_t nm = get(s, 4);
        if (nm >= strsize || strcmp(names + nm, want)) continue;
        uint64_t off = get(s + 0x18, 8), size = get(s + 0x20, 8);
        if (size > 1 << 16) break;
        res = calloc(1, size + 1);
        if (res && !pread_all(fd, res, size, off)) { free(res); res = NULL; }
        break;
    }
    free(names);
out:
    close(fd);
    if (res && !res[0]) { free(res); res = NULL; }
    return res;
}

/* ---- small things ---- */

static const char *home(void)
{
    const char *h = getenv("HOME");
    if (h && *h) return h;
    struct passwd *pw = getpwuid(getuid());
    return pw ? pw->pw_dir : "/";
}

static void mkdirs(const char *path)
{
    char p[4096];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

static void rm_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *de;
        while (d && (de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char sub[4096];
            snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
            rm_tree(sub);
        }
        if (d) closedir(d);
        rmdir(path);
    } else {
        unlink(path);
    }
}

static int run_quiet(char *const argv[], const char *dir)
{
    pid_t p = fork();
    if (p < 0) return -1;
    if (p == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        if (dir && chdir(dir)) _exit(126);
        execvp(argv[0], argv);
        _exit(127);
    }
    int st;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool on_path(const char *name, char *out, size_t len)
{
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *save = NULL, *d = strtok_r(buf, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", d, name);
        if (access(p, X_OK) == 0) { if (out) snprintf(out, len, "%s", p); return true; }
    }
    return false;
}

static bool copy_file(const char *src, const char *dst, mode_t mode)
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.part", dst);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (out < 0) { close(in); return false; }
    static char buf[1 << 16];
    ssize_t n;
    bool ok = true;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)n) != n) { ok = false; break; }
    if (n < 0) ok = false;
    close(in);
    if (close(out) || !ok || chmod(tmp, mode) || rename(tmp, dst)) { unlink(tmp); return false; }
    return true;
}

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap + 1);
    size_t r;
    while (b && (r = fread(b + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap) b = realloc(b, (cap *= 2) + 1);
    }
    fclose(f);
    if (b) b[n] = 0;
    return b;
}

/* The value of key in the [Desktop Entry] group ("" when none). */
static void desktop_get(const char *text, const char *key, char *out, size_t len)
{
    out[0] = 0;
    bool in = false;
    size_t kl = strlen(key);
    for (const char *l = text; l && *l;) {
        const char *e = strchr(l, '\n');
        size_t n = e ? (size_t)(e - l) : strlen(l);
        if (*l == '[') in = n >= 15 && !strncmp(l, "[Desktop Entry]", 15);
        else if (in && n > kl && !strncmp(l, key, kl) && (l[kl] == '=' || l[kl] == ' ')) {
            const char *v = l + kl;
            while (*v == ' ') v++;
            if (*v == '=') v++;
            while (*v == ' ') v++;
            size_t vl = (size_t)(l + n - v);
            while (vl && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) vl--;
            snprintf(out, len, "%.*s", (int)vl, v);
            return;
        }
        l = e ? e + 1 : NULL;
    }
}

/* The name to show: the Korean one when there is one (Ditto speaks Korean
   first, as its launcher does, user/win/desktop.h), else Name. */
static void desktop_name(const char *text, char *out, size_t len)
{
    desktop_get(text, "Name[ko]", out, len);
    if (!out[0]) desktop_get(text, "Name[ko_KR]", out, len);
    if (!out[0]) desktop_get(text, "Name", out, len);
}

/* ---- reading top-level files out of the image ---- */

/* ISO 9660 (type 1): the root directory's files, Rock Ridge names (NM) and
   symbolic links (SL) honoured, written into dir. */
static void iso_su(int fd, const uint8_t *su, int len, char *name, size_t nlen, char *link, size_t llen, int depth)
{
    for (int i = 0; i + 4 <= len;) {
        int el = su[i + 2];
        if (el < 4 || i + el > len) break;
        const uint8_t *e = su + i;
        if (e[0] == 'N' && e[1] == 'M' && el >= 5) {
            size_t have = strlen(name);
            snprintf(name + have, nlen - have, "%.*s", el - 5, (const char *)e + 5);
        } else if (e[0] == 'S' && e[1] == 'L' && el >= 5) {
            for (int c = 5; c + 2 <= el;) {
                int cf = e[c], cl = e[c + 1];
                size_t have = strlen(link);
                if (have && link[have - 1] != '/' && have + 1 < llen) { link[have++] = '/'; link[have] = 0; }
                if (cf & 2) snprintf(link + have, llen - have, ".");
                else if (cf & 4) snprintf(link + have, llen - have, "..");
                else if (cf & 8) snprintf(link + have, llen - have, "/");
                else snprintf(link + have, llen - have, "%.*s", cl, (const char *)e + c + 2);
                c += 2 + cl;
            }
        } else if (e[0] == 'C' && e[1] == 'E' && el >= 28 && depth < 4) {
            uint64_t blk = get(e + 4, 4), off = get(e + 12, 4), cl = get(e + 20, 4);
            if (cl <= 4096) {
                uint8_t *ce = malloc(cl);
                if (ce && pread_all(fd, ce, cl, blk * 2048 + off)) iso_su(fd, ce, (int)cl, name, nlen, link, llen, depth + 1);
                free(ce);
            }
        } else if (e[0] == 'S' && e[1] == 'T') {
            break;
        }
        i += el;
    }
}

static bool iso_extract_root(const char *path, const char *dir)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t pvd[2048];
    bool ok = pread_all(fd, pvd, sizeof pvd, 16 * 2048) && pvd[0] == 1 && !memcmp(pvd + 1, "CD001", 5);
    uint64_t ext = ok ? get(pvd + 156 + 2, 4) : 0, size = ok ? get(pvd + 156 + 10, 4) : 0;
    if (!ok || size > 16 << 20) { close(fd); return false; }
    uint8_t *d = malloc(size);
    if (!d || !pread_all(fd, d, size, ext * 2048)) { free(d); close(fd); return false; }
    for (uint64_t i = 0; i < size;) {
        int len = d[i];
        if (!len) { i = (i / 2048 + 1) * 2048; continue; }
        if (i + (uint64_t)len > size || len < 34) break;
        const uint8_t *r = d + i;
        int nl = r[32];
        bool isdir = r[25] & 2;
        if (!(nl == 1 && (r[33] == 0 || r[33] == 1)) && 33 + nl <= len) {
            char name[512] = "", link[1024] = "";
            int su = 33 + nl + (nl % 2 == 0);
            if (su < len) iso_su(fd, r + su, len - su, name, sizeof name, link, sizeof link, 0);
            if (!name[0]) {
                /* plain ISO name: FILE.EXT;1, in lower case */
                int k = 0;
                for (; k < nl && r[33 + k] != ';'; k++) name[k] = (char)(r[33 + k] >= 'A' && r[33 + k] <= 'Z' ? r[33 + k] + 32 : r[33 + k]);
                name[k] = 0;
                if (k && name[k - 1] == '.') name[k - 1] = 0;
            }
            char out[4096];
            snprintf(out, sizeof out, "%s/%s", dir, name);
            if (strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
                /* not a name to write */
            } else if (link[0]) {
                if (symlink(link, out)) {}
            } else if (!isdir) {
                uint64_t fe = get(r + 2, 4), fs = get(r + 10, 4);
                size_t l = strlen(name);
                bool wanted = (l > 8 && !strcmp(name + l - 8, ".desktop")) || !strcmp(name, ".DirIcon") ||
                              (l > 4 && (!strcmp(name + l - 4, ".png") || !strcmp(name + l - 4, ".svg") ||
                                         !strcmp(name + l - 4, ".xpm")));
                if (wanted && fs <= 8 << 20) {
                    uint8_t *b = malloc(fs ? fs : 1);
                    if (b && pread_all(fd, b, fs, fe * 2048)) {
                        int o = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
                        if (o >= 0) { if (write(o, b, fs) != (ssize_t)fs) {} close(o); }
                    }
                    free(b);
                }
            }
        }
        i += (uint64_t)len;
    }
    free(d);
    close(fd);
    return true;
}

/* The top of the image (its .desktop entries and icons) into dir/root. */
static bool extract_top(const char *file, const struct ai *a, const char *dir, const char *also)
{
    /* the tools run in dir: the file by its full path */
    char abs[4096];
    if (!realpath(file, abs)) snprintf(abs, sizeof abs, "%s", file);
    file = abs;
    char root[4096];
    snprintf(root, sizeof root, "%s/root", dir);
    if (a->type == 1) {
        mkdirs(root);
        return iso_extract_root(file, root);
    }
    char un[4096], off[32];
    snprintf(off, sizeof off, "%llu", (unsigned long long)a->offset);
    if (on_path("unsquashfs", un, sizeof un)) {
        char *argv[] = { un, "-n", "-f", "-o", off, "-d", root, (char *)file, "*.desktop", ".DirIcon",
                         "*.png", "*.svg", "*.svgz", "*.xpm", (char *)also, NULL };
        int r = run_quiet(argv, dir);
        struct stat st;
        if (stat(root, &st) == 0) return true;
        if (r != 0) warnx(TR("unsquashfs가 이 AppImage를 읽지 못했습니다", "unsquashfs could not read this AppImage"));
    }
    /* No unsquashfs: the AppImage's own runtime extracts (it runs, as the user). */
    static const char *const pats[] = { "*.desktop", ".DirIcon", "*.png", "*.svg" };
    for (int i = 0; i < 4; i++) {
        char *argv[] = { (char *)file, "--appimage-extract", (char *)pats[i], NULL };
        run_quiet(argv, dir);
    }
    char sq[4096];
    snprintf(sq, sizeof sq, "%s/squashfs-root", dir);
    return rename(sq, root) == 0;
}

/* ---- integration ---- */

struct entry {
    char desktop[4096];     /* the integrated .desktop file */
    char name[256], version[128], path[4096], id[33];
};

static void apps_dir(char *out, size_t len) { snprintf(out, len, "%s/Applications", home()); }
static void desktop_dir(char *out, size_t len) { snprintf(out, len, "%s/.local/share/applications", home()); }

/* Each integrated AppImage (appimagekit_*.desktop); fn returns true to stop. */
static void each_entry(bool (*fn)(const struct entry *e, void *arg), void *arg)
{
    char dd[4096];
    desktop_dir(dd, sizeof dd);
    DIR *d = opendir(dd);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "appimagekit_", 12) || !strstr(de->d_name, ".desktop")) continue;
        struct entry e;
        memset(&e, 0, sizeof e);
        snprintf(e.desktop, sizeof e.desktop, "%s/%s", dd, de->d_name);
        char *t = read_text(e.desktop);
        if (!t) continue;
        desktop_name(t, e.name, sizeof e.name);
        desktop_get(t, "X-AppImage-Version", e.version, sizeof e.version);
        desktop_get(t, "X-AppImage-Path", e.path, sizeof e.path);
        snprintf(e.id, sizeof e.id, "%.32s", de->d_name + 12);
        free(t);
        if (fn(&e, arg)) break;
    }
    closedir(d);
}

static void icon_dims(const char *path, int *w, int *h)
{
    *w = *h = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    uint8_t b[24];
    if (fd >= 0 && pread_all(fd, b, 24, 0) && !memcmp(b, "\211PNG", 4)) {
        *w = (int)(b[16] << 24 | b[17] << 16 | b[18] << 8 | b[19]);
        *h = (int)(b[20] << 24 | b[21] << 16 | b[22] << 8 | b[23]);
    }
    if (fd >= 0) close(fd);
}

/* Exec= of the entry, for the AppImage at path: `appimage run "path"` and
   the original's arguments (its program, AppRun or another, goes). */
static void new_exec(const char *old, const char *path, char *out, size_t len)
{
    const char *p = old;
    while (*p == ' ') p++;
    if (*p == '"') {
        for (p++; *p && *p != '"'; p++)
            if (*p == '\\' && p[1]) p++;
        if (*p) p++;
    } else {
        while (*p && *p != ' ') p++;
    }
    char q[4096];
    size_t n = 0;
    for (const char *s = path; *s && n + 2 < sizeof q; s++) {
        if (strchr("\"`$\\", *s)) q[n++] = '\\';
        q[n++] = *s;
    }
    q[n] = 0;
    snprintf(out, len, "%s/appimage run \"%s\"%s", DITTO_BIN, q, p);
}

static int integrate(const char *file, bool yes, bool run_after)
{
    struct ai a = probe(file);
    if (!a.type) diex(1, TR("%s: AppImage가 아닙니다", "%s: not an AppImage"), file);
    char real[4096], apps[4096];
    if (!realpath(file, real)) diee(1, "%s", file);
    apps_dir(apps, sizeof apps);
    mkdirs(apps);
    const char *base = strrchr(real, '/') ? strrchr(real, '/') + 1 : real;
    char dest[4096];
    snprintf(dest, sizeof dest, "%s/%s", apps, base);
    if (!yes && isatty(0)) {
        printf(TR("%s을(를) %s에 넣고 시작 메뉴에 올릴까요? [Y/n] ", "Copy %s to %s and add it to the launcher? [Y/n] "),
               base, apps);
        fflush(stdout);
        char ans[16] = "";
        if (!fgets(ans, sizeof ans, stdin) || (ans[0] == 'n' || ans[0] == 'N')) return 1;
    }
    struct stat ss, ds;
    bool same = stat(real, &ss) == 0 && stat(dest, &ds) == 0 && ss.st_dev == ds.st_dev && ss.st_ino == ds.st_ino;
    if (!same && !copy_file(real, dest, 0755)) diee(1, TR("%s에 복사하지 못했습니다", "cannot copy to %s"), dest);
    if (same) chmod(dest, 0755);
    char uri[4200], id[33];
    snprintf(uri, sizeof uri, "file://%s", dest);
    md5_hex(uri, strlen(uri), id);

    char tmp[] = "/tmp/appimage-XXXXXX";
    if (!mkdtemp(tmp)) diee(1, "mkdtemp");
    extract_top(dest, &a, tmp, NULL);
    char root[4200];
    snprintf(root, sizeof root, "%s/root", tmp);
    /* the entry: the one at the top of the image */
    char dpath[4400] = "", dname[256] = "";
    DIR *d = opendir(root);
    struct dirent *de;
    while (d && (de = readdir(d))) {
        size_t l = strlen(de->d_name);
        if (l > 8 && !strcmp(de->d_name + l - 8, ".desktop")) {
            snprintf(dpath, sizeof dpath, "%s/%s", root, de->d_name);
            snprintf(dname, sizeof dname, "%s", de->d_name);
            break;
        }
    }
    if (d) closedir(d);
    char *text = dpath[0] ? read_text(dpath) : NULL;
    if (!text) {
        /* no entry: a plain one, named after the file */
        char nm[256];
        snprintf(nm, sizeof nm, "%s", base);
        char *dot = strstr(nm, ".AppImage");
        if (!dot) dot = strstr(nm, ".appimage");
        if (dot) *dot = 0;
        text = malloc(512);
        snprintf(text, 512, "[Desktop Entry]\nType=Application\nName=%s\nExec=AppRun\nTerminal=false\n", nm);
        snprintf(dname, sizeof dname, "%s.desktop", nm);
    }
    char integ[16];
    desktop_get(text, "X-AppImage-Integrate", integ, sizeof integ);
    if (!strcmp(integ, "false")) {
        rm_tree(tmp);
        printf(TR("이 AppImage는 시작 메뉴에 올리지 말라고 합니다 (X-AppImage-Integrate=false). %s에만 두었습니다.\n",
                  "This AppImage asks not to be integrated (X-AppImage-Integrate=false); it is only in %s.\n"), apps);
        return 0;
    }
    /* the icon */
    char icon[256], iconfile[4400] = "", ext[8] = "png";
    desktop_get(text, "Icon", icon, sizeof icon);
    if (icon[0] && !strchr(icon, '/')) {
        static const char *const exts[] = { "png", "svg", "svgz", "xpm" };
        for (int i = 0; i < 4 && !iconfile[0]; i++) {
            char p[4400];
            snprintf(p, sizeof p, "%s/%s.%s", root, icon, exts[i]);
            if (access(p, R_OK) == 0) { snprintf(iconfile, sizeof iconfile, "%s", p); snprintf(ext, sizeof ext, "%s", exts[i]); }
        }
    }
    if (!iconfile[0]) {
        char p[4400];
        snprintf(p, sizeof p, "%s/.DirIcon", root);
        if (access(p, R_OK) == 0) snprintf(iconfile, sizeof iconfile, "%s", p);
        if (!icon[0]) snprintf(icon, sizeof icon, "%s", id);
    }
    char newicon[300] = "";
    if (iconfile[0]) {
        uint8_t sig[4] = { 0 };
        int fd = open(iconfile, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { if (read(fd, sig, 4) < 0) {} close(fd); }
        if (!memcmp(sig + 1, "PNG", 3)) snprintf(ext, sizeof ext, "png");
        else if (!memcmp(sig, "<", 1) || !memcmp(sig, "<?xm", 4)) snprintf(ext, sizeof ext, "svg");
        int w, h;
        icon_dims(iconfile, &w, &h);
        char size[32], idir[4400];
        if (!strcmp(ext, "png") && w > 0 && h > 0) snprintf(size, sizeof size, "%dx%d", w, h);
        else if (!strcmp(ext, "svg") || !strcmp(ext, "svgz")) snprintf(size, sizeof size, "scalable");
        else snprintf(size, sizeof size, "48x48");
        snprintf(idir, sizeof idir, "%s/.local/share/icons/hicolor/%s/apps", home(), size);
        mkdirs(idir);
        snprintf(newicon, sizeof newicon, "appimagekit_%s_%s", id, icon);
        char dst[4800];
        snprintf(dst, sizeof dst, "%s/%s.%s", idir, newicon, ext);
        if (!copy_file(iconfile, dst, 0644)) newicon[0] = 0;
    }
    /* the entry, rewritten */
    FILE *o;
    char dd[4096], dfile[4400];
    desktop_dir(dd, sizeof dd);
    mkdirs(dd);
    snprintf(dfile, sizeof dfile, "%s/appimagekit_%s-%s", dd, id, dname);
    o = fopen(dfile, "we");
    if (!o) diee(1, "%s", dfile);
    bool in_entry = false, wrote_path = false;
    for (char *l = text, *next; l && *l; l = next) {
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        size_t n = strlen(l);
        if (n && l[n - 1] == '\r') l[--n] = 0;
        if (l[0] == '[') {
            if (in_entry && !wrote_path) {
                fprintf(o, "X-AppImage-Path=%s\nTryExec=%s\n", dest, dest);
                wrote_path = true;
            }
            in_entry = !strcmp(l, "[Desktop Entry]");
            fprintf(o, "%s\n", l);
            continue;
        }
        bool action = !in_entry;
        if (!strncmp(l, "Exec=", 5)) {
            char ex[8192];
            new_exec(l + 5, dest, ex, sizeof ex);
            fprintf(o, "Exec=%s\n", ex);
            (void)action;
        } else if (!strncmp(l, "TryExec=", 8) || !strncmp(l, "X-AppImage-Path=", 16)) {
            /* written anew */
        } else if (in_entry && !strncmp(l, "Icon=", 5) && newicon[0]) {
            fprintf(o, "Icon=%s\n", newicon);
        } else {
            fprintf(o, "%s\n", l);
        }
    }
    if (in_entry && !wrote_path) fprintf(o, "X-AppImage-Path=%s\nTryExec=%s\n", dest, dest);
    if (fclose(o)) diee(1, "%s", dfile);
    free(text);
    rm_tree(tmp);
    char nm[256];
    char *t2 = read_text(dfile);
    desktop_name(t2 ? t2 : "", nm, sizeof nm);
    free(t2);
    printf(TR("시작 메뉴에 넣었습니다: %s (%s)\n", "Added to the launcher: %s (%s)\n"), nm, dest);
    if (run_after) {
        execl(DITTO_BIN "/appimage", "appimage", "run", dest, (char *)NULL);
        diee(1, "appimage run");
    }
    return 0;
}

struct find { const char *what; struct entry e; bool found; };

static bool match_entry(const struct entry *e, void *arg)
{
    struct find *f = arg;
    const char *b = strrchr(e->path, '/');
    char real[4096] = "";
    if (!realpath(f->what, real)) real[0] = 0;
    if (!strcasecmp(e->name, f->what) || (b && !strcmp(b + 1, f->what)) || !strcmp(e->path, f->what) ||
        (real[0] && !strcmp(e->path, real))) {
        f->e = *e;
        f->found = true;
        return true;
    }
    return false;
}

static void remove_icons(const char *dir, const char *prefix)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) remove_icons(p, prefix);
        else if (!strncmp(de->d_name, prefix, strlen(prefix))) unlink(p);
    }
    closedir(d);
}

static int remove_app(const char *what)
{
    struct find f;
    memset(&f, 0, sizeof f);
    f.what = what;
    each_entry(match_entry, &f);
    if (!f.found) diex(1, TR("%s: 시작 메뉴에 넣은 AppImage가 아닙니다", "%s: not an integrated AppImage"), what);
    unlink(f.e.desktop);
    char ic[4096], prefix[64];
    snprintf(ic, sizeof ic, "%s/.local/share/icons", home());
    snprintf(prefix, sizeof prefix, "appimagekit_%s_", f.e.id);
    remove_icons(ic, prefix);
    char apps[4096];
    apps_dir(apps, sizeof apps);
    size_t al = strlen(apps);
    bool ours = !strncmp(f.e.path, apps, al) && f.e.path[al] == '/';
    if (ours && unlink(f.e.path) == 0)
        printf(TR("지웠습니다: %s (%s)\n", "Removed: %s (%s)\n"), f.e.name, f.e.path);
    else
        printf(TR("시작 메뉴에서 뺐습니다: %s (파일은 %s에 그대로 있습니다)\n", "Taken out of the launcher: %s (the file stays at %s)\n"),
               f.e.name, f.e.path);
    return 0;
}

static bool print_entry(const struct entry *e, void *arg)
{
    (void)arg;
    printf("%s\t%s\t%s\n", e->name, e->version[0] ? e->version : "-", e->path);
    return false;
}

/* ---- running ---- */

static bool have_libfuse2(void)
{
    static const char *const dirs[] = { "/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib", "/usr/lib64" };
    for (int i = 0; i < 4; i++) {
        char p[256];
        snprintf(p, sizeof p, "%s/libfuse.so.2", dirs[i]);
        if (access(p, R_OK) == 0) return true;
    }
    return false;
}

/* Can this AppImage mount itself here?  Why not, when not. */
static const char *fuse_missing(const struct ai *a)
{
    struct stat st;
    if (stat("/dev/fuse", &st) || !S_ISCHR(st.st_mode)) return "/dev/fuse";
    char fm[4096];
    bool have = on_path("fusermount3", fm, sizeof fm) || on_path("fusermount", fm, sizeof fm);
    if (!have) return "fusermount3";
    if (getuid() != 0 && (stat(fm, &st) || !(st.st_mode & S_ISUID) || st.st_uid != 0)) return "fusermount3";
    if ((a->dynamic || a->type == 1) && !have_libfuse2()) return "libfuse2";
    return NULL;
}

static int run_app(int argc, char **argv)
{
    const char *file = argv[0];
    struct ai a = probe(file);
    if (!a.type) diex(1, TR("%s: AppImage가 아닙니다", "%s: not an AppImage"), file);
    struct stat st;
    if (stat(file, &st) == 0 && !(st.st_mode & S_IXUSR)) {
        /* What a Linux user does by hand: give it its execute bit. */
        if (st.st_uid != getuid() || chmod(file, st.st_mode | S_IXUSR | (st.st_mode & S_IRGRP ? S_IXGRP : 0) |
                                                    (st.st_mode & S_IROTH ? S_IXOTH : 0)))
            diex(1, TR("%s: 실행 권한이 없습니다 (chmod +x로 주세요)", "%s: not executable (chmod +x it)"), file);
    }
    const char *why = fuse_missing(&a);
    if (why) {
        if (a.type == 1)
            diex(1, TR("이 AppImage(1형)는 FUSE가 있어야 돕니다: %s이(가) 없습니다 (pkg install fuse3 libfuse2t64)",
                       "This type 1 AppImage needs FUSE: %s is missing (pkg install fuse3 libfuse2t64)"), why);
        /* Without FUSE the runtime unpacks itself into /tmp and runs from there. */
        fprintf(stderr, TR("appimage: FUSE를 쓸 수 없어(%s 없음) 풀어서 실행합니다\n",
                           "appimage: FUSE is not usable (no %s); extracting to run\n"), why);
        setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
    }
    execv(file, argv);
    diee(1, "%s", file);
}

/* ---- the command ---- */

static int info(const char *file)
{
    struct ai a = probe(file);
    if (!a.type) { printf(TR("%s: AppImage가 아닙니다\n", "%s: not an AppImage\n"), file); return 1; }
    printf(TR("종류: %d형 (%s)\n", "type: %d (%s)\n"), a.type, a.type == 1 ? "ISO 9660" : "SquashFS");
    if (a.type == 2) printf(TR("이미지 시작: %llu바이트\n", "image at: byte %llu\n"), (unsigned long long)a.offset);
    printf(TR("런타임: %s\n", "runtime: %s\n"), a.dynamic ? TR("예전 것 (libfuse2를 씀)", "the old one (uses libfuse2)")
                                                          : TR("정적 (fusermount3를 씀)", "static (uses fusermount3)"));
    char tmp[] = "/tmp/appimage-XXXXXX";
    if (mkdtemp(tmp)) {
        extract_top(file, &a, tmp, NULL);
        char root[4200];
        snprintf(root, sizeof root, "%s/root", tmp);
        DIR *d = opendir(root);
        struct dirent *de;
        while (d && (de = readdir(d))) {
            size_t l = strlen(de->d_name);
            if (l <= 8 || strcmp(de->d_name + l - 8, ".desktop")) continue;
            char p[4400], v[256];
            snprintf(p, sizeof p, "%s/%s", root, de->d_name);
            char *t = read_text(p);
            if (!t) continue;
            desktop_name(t, v, sizeof v);
            printf(TR("이름: %s\n", "name: %s\n"), v);
            desktop_get(t, "X-AppImage-Version", v, sizeof v);
            if (v[0]) printf(TR("판: %s\n", "version: %s\n"), v);
            free(t);
            break;
        }
        if (d) closedir(d);
        rm_tree(tmp);
    }
    char *u = elf_section_text(file, ".upd_info");
    if (u) { printf(TR("업데이트 정보: %s\n", "update info: %s\n"), u); free(u); }
    const char *why = fuse_missing(&a);
    if (why) printf(TR("FUSE: 쓸 수 없음 (%s 없음): 풀어서 실행합니다\n", "FUSE: not usable (no %s): runs extracted\n"), why);
    return 0;
}

static int update(const char *what)
{
    struct find f;
    memset(&f, 0, sizeof f);
    f.what = what;
    each_entry(match_entry, &f);
    const char *file = f.found ? f.e.path : what;
    if (!probe(file).type) diex(1, TR("%s: AppImage가 아닙니다", "%s: not an AppImage"), file);
    char *u = elf_section_text(file, ".upd_info");
    if (!u) diex(1, TR("%s에는 업데이트 정보가 없습니다", "%s carries no update information"), file);
    char tool[4096];
    if (on_path("appimageupdatetool", tool, sizeof tool) || on_path("AppImageUpdate", tool, sizeof tool)) {
        printf(TR("업데이트 정보: %s\n%s로 새 판을 받습니다\n", "update info: %s\nupdating with %s\n"), u, tool);
        fflush(stdout);
        free(u);
        execl(tool, tool, file, (char *)NULL);
        diee(1, "%s", tool);
    }
    printf(TR("업데이트 정보: %s\n"
              "새 판을 받는 AppImageUpdate(appimageupdatetool)가 없습니다. 그 AppImage를 받아\n"
              "pkg install ./appimageupdatetool-x86_64.AppImage 로 넣으면 이 명령이 그것을 씁니다.\n",
              "update info: %s\nAppImageUpdate (appimageupdatetool) is not installed.\n"), u);
    free(u);
    return 1;
}

static int appimage_main(int argc, char **argv)
{
    if (argc < 2) usage();
    const char *c = argv[1];
    if (!strcmp(c, "info") && argc == 3) return info(argv[2]);
    if (!strcmp(c, "run") && argc >= 3) return run_app(argc - 2, argv + 2);
    if (!strcmp(c, "integrate") || !strcmp(c, "install")) {
        bool yes = false, run_after = false;
        int i = 2;
        for (; i < argc && argv[i][0] == '-'; i++) {
            if (!strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes")) yes = true;
            else if (!strcmp(argv[i], "--run")) run_after = true;
            else usage();
        }
        if (i != argc - 1) usage();
        return integrate(argv[i], yes, run_after);
    }
    if (!strcmp(c, "remove") && argc == 3) return remove_app(argv[2]);
    if (!strcmp(c, "list") && argc == 2) { each_entry(print_entry, NULL); return 0; }
    if (!strcmp(c, "update") && argc == 3) return update(argv[2]);
    if (!strcmp(c, "is") && argc == 3) return probe(argv[2]).type ? 0 : 1;
    if (!strcmp(c, "find") && argc == 3) {
        /* the integrated one by name or file: its path (pkg remove asks) */
        struct find f;
        memset(&f, 0, sizeof f);
        f.what = argv[2];
        each_entry(match_entry, &f);
        if (!f.found) return 1;
        printf("%s\n", f.e.path);
        return 0;
    }
    usage();
}

const struct command appimage_commands[] = {
    { "appimage", appimage_main, "info|run|integrate|remove|list|update ...",
      "AppImage 앱(파일 하나가 앱인 리눅스 프로그램)을 다룹니다.\n"
      "  info 파일                  1형·2형, 이름, 판, 업데이트 정보\n"
      "  run 파일 [인자...]         실행 (FUSE가 없으면 풀어서 실행)\n"
      "  integrate [-y] [--run] 파일  ~/Applications에 복사하고 시작 메뉴에 올리기\n"
      "  remove 이름|파일           시작 메뉴에서 빼고 ~/Applications의 파일 지우기\n"
      "  list                       시작 메뉴에 올린 AppImage\n"
      "  find 이름|파일             시작 메뉴에 올린 것이면 그 파일 경로\n"
      "  is 파일                    AppImage인지 (종료 상태로)\n"
      "  update 이름|파일           AppImageUpdate가 있으면 새 판 받기\n"
      "pkg install ./앱.AppImage 와 pkg remove 이름 도 이것을 씁니다.",
      "Handle AppImages (one-file Linux apps).\n"
      "  info FILE  run FILE [ARGS]  integrate [-y] [--run] FILE  remove NAME|FILE  list  update NAME|FILE" },
    { NULL, NULL, NULL, NULL, NULL },
};
