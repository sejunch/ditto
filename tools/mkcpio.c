/*
 * mkcpio: build a cpio "newc" archive (the initramfs format) without the
 * cpio tool.
 *
 *   mkcpio OUT SPEC...
 *
 * SPEC is  dest=src       a file (its mode from src)
 *          dest/=srcdir/  a directory and the files directly in srcdir
 *          dest/          a directory
 *          dest@target    a symbolic link
 *          +archive       every entry of another archive (the later of two
 *                         entries with one name is what unpacking leaves)
 *
 * Every entry is owned by root with time 0, so the archive depends only
 * on the files' contents and modes.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static struct buf out;
static uint32_t ino = 1;

static void pad4(size_t n)
{
    static const uint8_t zero[4];
    buf_add(&out, zero, (4 - n % 4) % 4);
}

static void add(const char *name, uint32_t mode, const void *body, size_t size)
{
    uint32_t fields[13] = {ino, mode, 0, 0, 1, 0, (uint32_t)size, 0, 0, 0, 0, (uint32_t)strlen(name) + 1, 0};
    char h[6 + 13 * 8 + 1];
    memcpy(h, "070701", 6);
    for (int i = 0; i < 13; i++) snprintf(h + 6 + 8 * i, 9, "%08X", fields[i]);
    buf_add(&out, h, 6 + 13 * 8);
    buf_add(&out, name, strlen(name) + 1);
    pad4(6 + 13 * 8 + strlen(name) + 1);
    buf_add(&out, body, size);
    pad4(size);
    ino++;
}

/* dest without leading slashes, and (strip_end) without trailing ones */
static char *clean(const char *s, bool strip_end)
{
    while (*s == '/') s++;
    size_t n = strlen(s);
    if (strip_end)
        while (n && s[n - 1] == '/') n--;
    return xstrndup(s, n);
}

/* The entries of another newc archive, all but its trailer. */
static void add_archive(const char *path)
{
    size_t len, p = 0;
    uint8_t *a = read_file(path, &len);
    while (p + 110 <= len && !memcmp(a + p, "070701", 6)) {
        char f[9] = { 0 };
        uint32_t v[13];
        for (int i = 0; i < 13; i++) {
            memcpy(f, a + p + 6 + 8 * i, 8);
            v[i] = (uint32_t)strtoul(f, NULL, 16);
        }
        size_t name = p + 110, body = (name + v[11] + 3) & ~(size_t)3, end = (body + v[6] + 3) & ~(size_t)3;
        if (end > len) die("%s: cut short", path);
        if (!strcmp((const char *)a + name, "TRAILER!!!")) break;
        buf_add(&out, a + p, end - p);
        if (v[0] >= ino) ino = v[0] + 1;
        p = end;
    }
    free(a);
}

static void add_file(const char *dest, const char *src, bool strip_end)
{
    struct stat st;
    if (stat(src, &st)) die_errno("%s", src);
    size_t len;
    uint8_t *data = read_file(src, &len);
    char *name = clean(dest, strip_end);
    add(name, S_IFREG | (st.st_mode & 07777), data, len);
    free(name);
    free(data);
}

int main(int argc, char **argv)
{
    tool_name = "mkcpio";
    if (argc < 2) die("usage: mkcpio OUT SPEC...");
    for (int i = 2; i < argc; i++) {
        char *s = argv[i], *eq = strchr(s, '='), *at = strchr(s, '@');
        if (eq && eq > s && eq[-1] == '/') {
            char *dest = clean(xstrndup(s, eq - s), true);
            const char *src = eq + 1;
            add(dest, S_IFDIR | 0755, NULL, 0);
            DIR *d = opendir(src);
            if (!d) die_errno("%s", src);
            char **names = NULL;
            size_t n = 0;
            for (struct dirent *e; (e = readdir(d));) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                names = xrealloc(names, (n + 1) * sizeof *names);
                names[n++] = xstrdup(e->d_name);
            }
            closedir(d);
            qsort(names, n, sizeof *names, cmp_strp);
            for (size_t j = 0; j < n; j++) {
                char *path = xasprintf("%s%s%s", src, ends_with(src, "/") ? "" : "/", names[j]);
                struct stat st;
                if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                    char *full = xasprintf("%s/%s", dest, names[j]);
                    add_file(full, path, true);
                    free(full);
                }
                free(path);
                free(names[j]);
            }
            free(names);
            free(dest);
        } else if (eq) {
            char *dest = xstrndup(s, eq - s);
            add_file(dest, eq + 1, false);
            free(dest);
        } else if (s[0] == '+') {
            add_archive(s + 1);
        } else if (at) {
            char *dest = clean(xstrndup(s, at - s), false);
            add(dest, S_IFLNK | 0777, at + 1, strlen(at + 1));
            free(dest);
        } else if (ends_with(s, "/")) {
            char *dest = clean(s, true);
            add(dest, S_IFDIR | 0755, NULL, 0);
            free(dest);
        } else {
            die("bad spec %s", s);
        }
    }
    add("TRAILER!!!", 0, NULL, 0);
    buf_zero(&out, (512 - out.len % 512) % 512);
    write_file(argv[1], out.data, out.len);
    return 0;
}
