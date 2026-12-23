/*
 * mkcabundle: certs/ca-certificates.crt from Mozilla's root list.
 *
 *   mkcabundle [DIR] [OUT]
 *
 * DIR holds one PEM file per root, as Debian's and Ubuntu's
 * ca-certificates package installs Mozilla's list
 * (/usr/share/ca-certificates/mozilla, the default).  Each root is written
 * with its name above it, sorted by name, so a new list shows as a
 * readable diff.  Run it again (make build/host/mkcabundle, then
 * build/host/mkcabundle) to bring Ditto's roots up to date.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t count(const char *s, const char *sub)
{
    size_t n = 0;
    for (const char *p = s; (p = strstr(p, sub)); p += strlen(sub)) n++;
    return n;
}

static bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

int main(int argc, char **argv)
{
    tool_name = "mkcabundle";
    const char *src = argc > 1 ? argv[1] : "/usr/share/ca-certificates/mozilla";
    const char *out = argc > 2 ? argv[2] : "certs/ca-certificates.crt";
    DIR *d = opendir(src);
    if (!d) die_errno("%s", src);
    char **names = NULL;
    size_t n = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!ends_with(e->d_name, ".crt")) continue;
        names = xrealloc(names, (n + 1) * sizeof *names);
        names[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(names, n, sizeof *names, cmp_strp);
    if (n < 100) die("only %zu roots in %s", n, src);
    struct buf b = {0};
    buf_adds(&b, "# The root certificates Ditto trusts for TLS: Mozilla's list\n"
                 "# (certs/README.md).  Made by tools/mkcabundle.c; do not edit.\n\n");
    for (size_t i = 0; i < n; i++) {
        char *path = xasprintf("%s/%s", src, names[i]);
        size_t len;
        char *pem = (char *)read_file(path, &len);
        char *s = pem;
        while (*s && space(*s)) s++;
        size_t m = strlen(s);
        while (m && space(s[m - 1])) m--;
        s[m] = 0;
        if (count(s, "-----BEGIN CERTIFICATE-----") != 1 || strstr(s, "PRIVATE")) die("%s: not one certificate", names[i]);
        /* the name: the file's without .crt, _ as spaces */
        char *name = xstrndup(names[i], strlen(names[i]) - 4);
        for (char *p = name; *p; p++)
            if (*p == '_') *p = ' ';
        buf_printf(&b, "%s# %s\n%s\n", i ? "\n" : "", name, s);
        free(name), free(pem), free(path);
    }
    char *tmp = xasprintf("%s.tmp", out);
    write_file(tmp, b.data, b.len);
    if (rename(tmp, out)) die_errno("%s", out);
    printf("%s: %zu roots\n", out, n);
    return 0;
}
