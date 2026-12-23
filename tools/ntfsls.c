/*
 * ntfsls: list or copy out the files of an NTFS volume (read-only).
 *
 *   ntfsls ls IMAGE
 *   ntfsls extract IMAGE DIR
 *
 * A small reader written for tests from the format's description
 * (tools/ntfs.c): it reads the boot sector, MFT records (with fixups and
 * attribute lists), run lists (sparse and LZNT1-compressed too), and
 * directory B-trees, and walks them from the root.  It is what Ditto's
 * driver is checked against, besides the host tree a volume was made from.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void mkdirs(const char *path)
{
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0755);
            *s = '/';
        }
    mkdir(p, 0755);
    free(p);
}

int main(int argc, char **argv)
{
    tool_name = "ntfsls";
    if (argc < 3 || (strcmp(argv[1], "ls") && strcmp(argv[1], "extract")) || (!strcmp(argv[1], "extract") && argc < 4)) {
        fprintf(stderr, "usage: ntfsls ls IMAGE\n       ntfsls extract IMAGE DIR\n");
        return 2;
    }
    struct ntfs v;
    if (!ntfs_open(&v, argv[2])) die("%s: %s", argv[2], v.error);
    size_t n;
    struct ntfs_item *items = ntfs_walk(&v, &n);
    for (size_t i = 0; i < n; i++) {
        struct ntfs_item *it = &items[i];
        if (!strcmp(argv[1], "ls")) {
            printf("%s %s %s\n", it->kind, it->path, !strcmp(it->kind, "link") ? it->target : "");
            continue;
        }
        char *p = xasprintf("%s%s", argv[3], it->path);
        if (!strcmp(it->kind, "dir")) {
            mkdirs(p);
        } else if (!strcmp(it->kind, "link")) {
            if (symlink(it->target, p)) die_errno("%s", p);
        } else {
            size_t len;
            uint8_t *d = ntfs_stream(&v, it->recno, 0x80, "", &len);
            write_file(p, d ? d : (uint8_t *)"", d ? len : 0);
            free(d);
        }
        free(p);
    }
    ntfs_close(&v);
    return 0;
}
