/*
 * conf.c: "key = value" files (conf.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "conf.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *dup_n(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (!d) abort();
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static void add_line(struct conf *c, char *key, char *value)
{
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 16;
        c->v = realloc(c->v, (size_t)c->cap * sizeof *c->v);
        if (!c->v) abort();
    }
    c->v[c->n++] = (struct conf_line){ key, value };
}

char *file_get(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap);
    for (;;) {
        if (!b) { close(fd); return NULL; }
        ssize_t r = read(fd, b + n, cap - n - 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
        if (cap - n < 2) {
            char *nb = realloc(b, cap *= 2);
            if (!nb) { free(b); close(fd); return NULL; }
            b = nb;
        }
    }
    close(fd);
    b[n] = 0;
    if (len) *len = n;
    return b;
}

bool conf_load(struct conf *c, const char *path)
{
    memset(c, 0, sizeof *c);
    size_t len;
    char *text = file_get(path, &len);
    if (!text) return errno == ENOENT || errno == ENOTDIR;
    for (char *p = text; *p;) {
        char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char *line = dup_n(p, n);
        p += n + (e ? 1 : 0);
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        char *eq = strchr(s, '=');
        if (*s == '#' || !*s || !eq) {
            add_line(c, NULL, line);
            continue;
        }
        char *k = s, *ke = eq;
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') v++;
        char *ve = v + strlen(v);
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r')) ve--;
        add_line(c, dup_n(k, (size_t)(ke - k)), dup_n(v, (size_t)(ve - v)));
        free(line);
    }
    free(text);
    return true;
}

void conf_free(struct conf *c)
{
    for (int i = 0; i < c->n; i++) {
        free(c->v[i].key);
        free(c->v[i].value);
    }
    free(c->v);
    memset(c, 0, sizeof *c);
}

const char *conf_get(const struct conf *c, const char *key)
{
    for (int i = c->n - 1; i >= 0; i--)             /* the last one counts */
        if (c->v[i].key && !strcmp(c->v[i].key, key)) return c->v[i].value;
    return NULL;
}

void conf_set(struct conf *c, const char *key, const char *value)
{
    for (int i = c->n - 1; i >= 0; i--) {
        if (!c->v[i].key || strcmp(c->v[i].key, key)) continue;
        if (value) {
            free(c->v[i].value);
            c->v[i].value = dup_n(value, strlen(value));
            return;
        }
        free(c->v[i].key);
        free(c->v[i].value);
        memmove(c->v + i, c->v + i + 1, (size_t)(c->n - i - 1) * sizeof *c->v);
        c->n--;
    }
    if (value) add_line(c, dup_n(key, strlen(key)), dup_n(value, strlen(value)));
}

bool make_parent(const char *path)
{
    char d[512];
    snprintf(d, sizeof d, "%s", path);
    char *slash = strrchr(d, '/');
    if (!slash || slash == d) return true;
    *slash = 0;
    for (char *p = d + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(d, 0755);
        *p = '/';
    }
    return mkdir(d, 0755) == 0 || errno == EEXIST;
}

bool file_put(const char *path, const char *text, int mode)
{
    if (!make_parent(path)) return false;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.new%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t len = strlen(text), o = 0;
    bool ok = true;
    while (ok && o < len) {
        ssize_t w = write(fd, text + o, len - o);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) ok = false;
        else o += (size_t)w;
    }
    if (ok && fsync(fd) < 0 && errno != EINVAL && errno != ENOSYS) ok = false;
    if (close(fd) < 0) ok = false;
    /* Keep the old file's owner and mode where we may (a user's file
     * rewritten by root stays theirs). */
    struct stat st;
    if (ok && stat(path, &st) == 0) {
        if (chown(tmp, st.st_uid, st.st_gid) < 0) { }
        chmod(tmp, st.st_mode & 07777);
    }
    if (ok && rename(tmp, path) < 0) ok = false;
    if (!ok) {
        int e = errno;
        unlink(tmp);
        errno = e;
    }
    return ok;
}

bool conf_save(const struct conf *c, const char *path, int mode)
{
    size_t cap = 256, n = 0;
    char *out = malloc(cap);
    if (!out) return false;
    out[0] = 0;
    for (int i = 0; i < c->n; i++) {
        const struct conf_line *l = &c->v[i];
        size_t need = strlen(l->value) + (l->key ? strlen(l->key) + 4 : 0) + 2;
        while (n + need >= cap) {
            char *nb = realloc(out, cap *= 2);
            if (!nb) { free(out); return false; }
            out = nb;
        }
        n += (size_t)(l->key ? sprintf(out + n, "%s = %s\n", l->key, l->value) : sprintf(out + n, "%s\n", l->value));
    }
    bool ok = file_put(path, out, mode);
    free(out);
    return ok;
}
