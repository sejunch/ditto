/*
 * fileops.c: what the file manager does to files (see fileops.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "fileops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void fo_join(const char *a, const char *b, char *out, size_t outlen)
{
    size_t n = strlen(a);
    if (n && a[n - 1] == '/') snprintf(out, outlen, "%s%s", a, b);
    else snprintf(out, outlen, "%s/%s", a, b);
}

void fo_parent(const char *path, char *out, size_t outlen)
{
    snprintf(out, outlen, "%s", path);
    size_t n = strlen(out);
    while (n > 1 && out[n - 1] == '/') out[--n] = 0;
    char *s = strrchr(out, '/');
    if (!s) snprintf(out, outlen, ".");
    else if (s == out) out[1] = 0;
    else *s = 0;
}

static const char *base_of(const char *path)
{
    static char b[FO_NAME_MAX];
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    size_t i = n;
    while (i > 0 && path[i - 1] != '/') i--;
    snprintf(b, sizeof b, "%.*s", (int)(n - i), path + i);
    return b;
}

/* ---- listing ---- */

/* Names in the order people expect: Latin letters without case, and
 * numbers by value ("파일 2" before "파일 10"). */
static int name_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0') a++;
            while (*b == '0') b++;
            size_t la = 0, lb = 0;
            while (a[la] >= '0' && a[la] <= '9') la++;
            while (b[lb] >= '0' && b[lb] <= '9') lb++;
            if (la != lb) return la < lb ? -1 : 1;
            int c = strncmp(a, b, la);
            if (c) return c;
            a += la;
            b += lb;
            continue;
        }
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return x < y ? -1 : 1;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int entry_cmp(const void *pa, const void *pb)
{
    const struct fentry *a = pa, *b = pb;
    if (a->dir != b->dir) return a->dir ? -1 : 1;
    int c = name_cmp(a->name, b->name);
    return c ? c : strcmp(a->name, b->name);
}

int fo_list(const char *dir, bool hidden, struct fentry **out)
{
    *out = NULL;
    DIR *d = opendir(dir);
    if (!d) return -errno;
    int n = 0, cap = 0;
    struct fentry *v = NULL;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (de->d_name[0] == '.' && !hidden) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            struct fentry *nv = realloc(v, (size_t)cap * sizeof *v);
            if (!nv) { free(v); closedir(d); return -ENOMEM; }
            v = nv;
        }
        struct fentry *e = &v[n];
        memset(e, 0, sizeof *e);
        snprintf(e->name, sizeof e->name, "%s", de->d_name);
        char p[FO_PATH_MAX];
        fo_join(dir, de->d_name, p, sizeof p);
        struct stat st;
        if (lstat(p, &st) == 0) {
            e->link = S_ISLNK(st.st_mode);
            if (e->link) {
                struct stat t;
                if (stat(p, &t) == 0) st = t;      /* show what it points to */
            }
            e->dir = S_ISDIR(st.st_mode);
            e->exec = !e->dir && (st.st_mode & 0111);
            e->size = st.st_size;
            e->mtime = st.st_mtime;
            e->mode = st.st_mode;
        }
        n++;
    }
    closedir(d);
    if (n) qsort(v, (size_t)n, sizeof *v, entry_cmp);
    *out = v;
    return n;
}

void fo_unique(const char *dir, const char *name, char *out, size_t outlen)
{
    char p[FO_PATH_MAX];
    struct stat st;
    fo_join(dir, name, p, sizeof p);
    if (lstat(p, &st) != 0) { snprintf(out, outlen, "%s", name); return; }
    /* "이름 (2).txt": the number goes before the extension, but not for
     * names like ".bashrc" or folders' dots in the middle */
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || strlen(dot) > 8) dot = name + strlen(name);
    int stem = (int)(dot - name);
    for (int k = 2; k < 10000; k++) {
        snprintf(out, outlen, "%.*s (%d)%s", stem, name, k, dot);
        fo_join(dir, out, p, sizeof p);
        if (lstat(p, &st) != 0) return;
    }
}

/* ---- copying and moving ---- */

static bool inside(const char *path, const char *dir)
{
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    return !strncmp(path, dir, n) && (dir[n] == '/' || dir[n] == 0);
}

static int copy_file(const char *src, const char *dst, mode_t mode)
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return -errno;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode & 07777);
    if (out < 0) { int e = -errno; close(in); return e; }
    static char buf[1 << 16];
    int err = 0;
    for (;;) {
        ssize_t n = read(in, buf, sizeof buf);
        if (n < 0) { if (errno == EINTR) continue; err = -errno; break; }
        if (n == 0) break;
        for (ssize_t o = 0; o < n;) {
            ssize_t w = write(out, buf + o, (size_t)(n - o));
            if (w < 0) { if (errno == EINTR) continue; err = -errno; break; }
            o += w;
        }
        if (err) break;
    }
    close(in);
    if (close(out) < 0 && !err) err = -errno;
    if (err) unlink(dst);
    return err;
}

static int copy_tree(const char *src, const char *dst)
{
    struct stat st;
    if (lstat(src, &st) < 0) return -errno;
    if (S_ISLNK(st.st_mode)) {
        char t[FO_PATH_MAX];
        ssize_t n = readlink(src, t, sizeof t - 1);
        if (n < 0) return -errno;
        t[n] = 0;
        return symlink(t, dst) < 0 ? -errno : 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (!S_ISREG(st.st_mode)) return -ENOTSUP;     /* devices, pipes */
        return copy_file(src, dst, st.st_mode);
    }
    if (mkdir(dst, (st.st_mode & 07777) | 0700) < 0) return -errno;
    struct fentry *v;
    int n = fo_list(src, true, &v);
    if (n < 0) return n;
    int err = 0;
    for (int i = 0; i < n && !err; i++) {
        char a[FO_PATH_MAX], b[FO_PATH_MAX];
        fo_join(src, v[i].name, a, sizeof a);
        fo_join(dst, v[i].name, b, sizeof b);
        err = copy_tree(a, b);
    }
    free(v);
    chmod(dst, st.st_mode & 07777);
    return err;
}

int fo_remove_all(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return -errno;
    if (!S_ISDIR(st.st_mode)) return unlink(path) < 0 ? -errno : 0;
    struct fentry *v;
    int n = fo_list(path, true, &v);
    if (n < 0) return n;
    int err = 0;
    for (int i = 0; i < n && !err; i++) {
        char p[FO_PATH_MAX];
        fo_join(path, v[i].name, p, sizeof p);
        err = fo_remove_all(p);
    }
    free(v);
    if (!err && rmdir(path) < 0) err = -errno;
    return err;
}

static int target(const char *src, const char *dstdir, char *path, size_t len)
{
    struct stat st;
    if (lstat(src, &st) < 0) return -errno;
    if (stat(dstdir, &st) < 0) return -errno;
    if (!S_ISDIR(st.st_mode)) return -ENOTDIR;
    if (inside(src, dstdir)) return -EINVAL;
    char name[FO_NAME_MAX];
    fo_unique(dstdir, base_of(src), name, sizeof name);
    fo_join(dstdir, name, path, len);
    return 0;
}

int fo_copy(const char *src, const char *dstdir, char *made, size_t madelen)
{
    char dst[FO_PATH_MAX];
    int err = target(src, dstdir, dst, sizeof dst);
    if (err) return err;
    err = copy_tree(src, dst);
    if (err) fo_remove_all(dst);
    else if (made) snprintf(made, madelen, "%s", dst);
    return err;
}

int fo_move(const char *src, const char *dstdir, char *made, size_t madelen)
{
    char parent[FO_PATH_MAX];
    fo_parent(src, parent, sizeof parent);
    if (!strcmp(parent, dstdir)) {              /* already there */
        if (made) snprintf(made, madelen, "%s", src);
        return 0;
    }
    char dst[FO_PATH_MAX];
    int err = target(src, dstdir, dst, sizeof dst);
    if (err) return err;
    if (rename(src, dst) == 0) {
        if (made) snprintf(made, madelen, "%s", dst);
        return 0;
    }
    if (errno != EXDEV) return -errno;
    err = copy_tree(src, dst);
    if (err) { fo_remove_all(dst); return err; }
    err = fo_remove_all(src);
    if (made) snprintf(made, madelen, "%s", dst);
    return err;
}

int fo_rename(const char *path, const char *newname)
{
    if (!newname[0] || strchr(newname, '/') || !strcmp(newname, ".") || !strcmp(newname, ".."))
        return -EINVAL;
    char parent[FO_PATH_MAX], to[FO_PATH_MAX];
    fo_parent(path, parent, sizeof parent);
    fo_join(parent, newname, to, sizeof to);
    if (!strcmp(to, path)) return 0;
    struct stat st;
    if (lstat(to, &st) == 0) return -EEXIST;
    return rename(path, to) < 0 ? -errno : 0;
}

int fo_mkdir(const char *dir, const char *name, char *made, size_t madelen)
{
    if (!name[0] || strchr(name, '/')) return -EINVAL;
    char n[FO_NAME_MAX], p[FO_PATH_MAX];
    fo_unique(dir, name, n, sizeof n);
    fo_join(dir, n, p, sizeof p);
    if (mkdir(p, 0755) < 0) return -errno;
    if (made) snprintf(made, madelen, "%s", p);
    return 0;
}

/* ---- the trash ---- */

static void mkdirs(const char *path)
{
    char p[FO_PATH_MAX];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(p, 0700); *s = '/'; }
    mkdir(p, 0700);
}

static void trash_part(const char *home, const char *part, char *out, size_t outlen)
{
    if (snprintf(out, outlen, "%s/.local/share/Trash/%s", strcmp(home, "/") ? home : "", part) >= (int)outlen)
        out[outlen - 1] = 0;
}

void fo_trash_dir(const char *home, char *out, size_t outlen) { trash_part(home, "files", out, outlen); }

int fo_trash(const char *home, const char *path)
{
    char files[FO_PATH_MAX], info[FO_PATH_MAX];
    trash_part(home, "files", files, sizeof files);
    trash_part(home, "info", info, sizeof info);
    if (inside(files, path) || inside(path, files)) return -EINVAL;
    mkdirs(files);
    mkdirs(info);
    char name[FO_NAME_MAX], dst[FO_PATH_MAX], ip[FO_PATH_MAX + FO_NAME_MAX + 16];
    fo_unique(files, base_of(path), name, sizeof name);
    fo_join(files, name, dst, sizeof dst);
    snprintf(ip, sizeof ip, "%s/%s.trashinfo", info, name);
    /* The info file first, as the specification says: Path= in %XX for
     * everything but letters, digits and a few marks. */
    FILE *f = fopen(ip, "wex");
    if (!f) return -errno;
    fputs("[Trash Info]\nPath=", f);
    for (const unsigned char *s = (const unsigned char *)path; *s; s++) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') ||
            strchr("/-_.~", *s))
            fputc(*s, f);
        else fprintf(f, "%%%02X", *s);
    }
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    fprintf(f, "\nDeletionDate=%04d-%02d-%02dT%02d:%02d:%02d\n", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
            tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (fclose(f) != 0) { int e = -errno; unlink(ip); return e; }
    int err = 0;
    if (rename(path, dst) < 0) {
        if (errno != EXDEV) err = -errno;
        else if (!(err = copy_tree(path, dst))) err = fo_remove_all(path);
        else fo_remove_all(dst);
    }
    if (err) unlink(ip);
    return err;
}

void fo_trash_origin(const char *home, const char *name, char *out, size_t outlen)
{
    char ip[FO_PATH_MAX + FO_NAME_MAX + 16], info[FO_PATH_MAX];
    trash_part(home, "info", info, sizeof info);
    snprintf(ip, sizeof ip, "%s/%s.trashinfo", info, name);
    out[0] = 0;
    FILE *f = fopen(ip, "re");
    if (!f) return;
    char line[FO_PATH_MAX * 3];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "Path=", 5)) continue;
        size_t o = 0;
        for (const char *s = line + 5; *s && *s != '\n' && o + 1 < outlen; s++) {
            if (*s == '%' && s[1] && s[2]) {
                char h[3] = { s[1], s[2], 0 };
                out[o++] = (char)strtol(h, NULL, 16);
                s += 2;
            } else out[o++] = *s;
        }
        out[o] = 0;
        break;
    }
    fclose(f);
}

int fo_restore(const char *home, const char *name, char *made, size_t madelen)
{
    char origin[FO_PATH_MAX], files[FO_PATH_MAX], info[FO_PATH_MAX], src[FO_PATH_MAX];
    char ip[FO_PATH_MAX + FO_NAME_MAX + 16];
    fo_trash_origin(home, name, origin, sizeof origin);
    if (!origin[0]) return -ENOENT;
    trash_part(home, "files", files, sizeof files);
    trash_part(home, "info", info, sizeof info);
    fo_join(files, name, src, sizeof src);
    snprintf(ip, sizeof ip, "%s/%s.trashinfo", info, name);
    char dir[FO_PATH_MAX], newname[FO_NAME_MAX], dst[FO_PATH_MAX];
    fo_parent(origin, dir, sizeof dir);
    mkdirs(dir);
    fo_unique(dir, base_of(origin), newname, sizeof newname);
    fo_join(dir, newname, dst, sizeof dst);
    int err = 0;
    if (rename(src, dst) < 0) {
        if (errno != EXDEV) return -errno;
        if ((err = copy_tree(src, dst))) { fo_remove_all(dst); return err; }
        err = fo_remove_all(src);
    }
    unlink(ip);
    if (made) snprintf(made, madelen, "%s", dst);
    return err;
}

int fo_empty_trash(const char *home)
{
    char files[FO_PATH_MAX], info[FO_PATH_MAX];
    trash_part(home, "files", files, sizeof files);
    trash_part(home, "info", info, sizeof info);
    int err = 0;
    for (int k = 0; k < 2; k++) {
        const char *d = k ? info : files;
        struct fentry *v;
        int n = fo_list(d, true, &v);
        for (int i = 0; i < n; i++) {
            char p[FO_PATH_MAX];
            fo_join(d, v[i].name, p, sizeof p);
            int e = fo_remove_all(p);
            if (e && !err) err = e;
        }
        free(v);
    }
    return err;
}

/* ---- what a file is ---- */

static bool ends_with(const char *s, const char *tail)
{
    size_t a = strlen(s), b = strlen(tail);
    if (a < b) return false;
    for (size_t i = 0; i < b; i++) {
        char c = s[a - b + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != tail[i]) return false;
    }
    return true;
}

enum fo_kind fo_kind(const char *path, const struct fentry *e)
{
    if (e->dir) return FK_DIR;
    const char *name = base_of(path);
    if (ends_with(name, ".han")) return FK_HAN;
    if (ends_with(name, ".ppm")) return FK_IMAGE;
    unsigned char buf[4096];
    ssize_t n = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        n = read(fd, buf, sizeof buf);
        close(fd);
    }
    if (n < 0) n = 0;
    /* an AppImage by its magic ("AI" and its type at byte 8), with or without
     * its execute bit: a download has none */
    if (n >= 11 && !memcmp(buf, "\177ELF", 4) && buf[8] == 'A' && buf[9] == 'I' && (buf[10] == 1 || buf[10] == 2))
        return FK_APPIMAGE;
    if (e->exec && n >= 4 && !memcmp(buf, "\177ELF", 4)) return FK_EXEC;
    if (e->exec && n >= 2 && buf[0] == '#' && buf[1] == '!') return FK_EXEC;
    /* a Windows program by its header, whatever its name or mode: the kernel
     * starts one under winrun without an execute bit.  A DLL is not run. */
    if (n >= 64 && buf[0] == 'M' && buf[1] == 'Z') {
        uint32_t pe;
        memcpy(&pe, buf + 0x3c, 4);
        if (pe <= (uint32_t)n - 24 && !memcmp(buf + pe, "PE\0\0", 4)) {
            uint16_t ch;
            memcpy(&ch, buf + pe + 22, 2);       /* IMAGE_FILE_HEADER.Characteristics */
            return ch & 0x2000 ? FK_OTHER : FK_EXEC;
        }
    }
    /* Text: no NUL bytes, and UTF-8 (the end may cut a character). */
    for (ssize_t i = 0; i < n;) {
        unsigned char c = buf[i];
        if (!c) return FK_OTHER;
        int k = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (k < 0) return FK_OTHER;
        for (int j = 1; j <= k; j++)
            if (i + j < n && (buf[i + j] & 0xC0) != 0x80) return FK_OTHER;
        i += k + 1;
    }
    return FK_TEXT;
}

void fo_size_text(off_t n, char *out, size_t outlen)
{
    static const char *units[] = { "KB", "MB", "GB", "TB" };
    if (n < 1024) { snprintf(out, outlen, "%lld 바이트", (long long)n); return; }
    double v = (double)n / 1024;
    int u = 0;
    while (v >= 1024 && u < 3) { v /= 1024; u++; }
    if (v < 10) snprintf(out, outlen, "%.1f %s", v, units[u]);
    else snprintf(out, outlen, "%.0f %s", v, units[u]);
}
