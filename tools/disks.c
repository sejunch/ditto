/*
 * disks.c: what the disk controller tests share (see disks.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "disks.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int disk_passed, disk_failed;

void disk_check(const char *name, bool ok, const char *detail)
{
    if (ok) {
        disk_passed++;
        printf("  ok   %s\n", name);
        return;
    }
    disk_failed++;
    printf("  FAIL %s\n", name);
    if (!detail || !*detail) return;
    while (*detail == ' ' || *detail == '\n' || *detail == '\t' || *detail == '\r') detail++;
    char *c = xstrdup(detail);
    rstrip(c);
    struct buf b = {0};
    for (char *p = c; *p; p++) {
        buf_addc(&b, *p);
        if (*p == '\n') buf_adds(&b, "       ");
    }
    if (b.len > 1500) b.len = 1500, b.data[1500] = 0;
    printf("       %s\n", b.data ? (char *)b.data : "");
    buf_free(&b);
    free(c);
}

static char *two_fields(const char *s)
{
    char a[64] = "", b[64] = "";
    sscanf(s, "%63s %63s", a, b);
    return xasprintf("%s %s", a, b);
}

char *host_cksum_bytes(const void *data, size_t len)
{
    char *tmp = make_temp_dir("cksum-"), *f = xasprintf("%s/data", tmp);
    write_file(f, data, len);
    char *cmd = xasprintf("cksum < '%s'", f);
    struct buf out = {0};
    if (run_sh(cmd, &out)) die("cksum failed");
    char *r = two_fields((char *)out.data);
    buf_free(&out);
    remove_tree(tmp);
    free(f), free(tmp), free(cmd);
    return r;
}

char *host_cksum(const char *path, uint64_t start, int64_t len)
{
    char *cmd = len < 0 ? xasprintf("tail -c +%llu '%s' | cksum", (unsigned long long)start + 1, path)
                        : xasprintf("tail -c +%llu '%s' | head -c %lld | cksum", (unsigned long long)start + 1, path,
                                    (long long)len);
    struct buf out = {0};
    if (run_sh(cmd, &out)) die("cksum failed");
    char *r = two_fields((char *)out.data);
    buf_free(&out);
    free(cmd);
    return r;
}

char *ditto_cksum(struct vm *vm, const char *dev, bool any_line)
{
    char *cmd = xasprintf("cksum %s", dev);
    int st;
    char *out = ditto_run(vm, cmd, 300, &st);
    free(cmd);
    if (!any_line) {
        char *r = st == 0 ? two_fields(out) : xasprintf("error %s", out);
        free(out);
        return r;
    }
    /* kernel messages (a device that came up late) can land in the middle */
    regmatch_t m[3];
    char *copy = xstrdup(out);
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (st == 0 && re_find("^([0-9]+) ([0-9]+)", line, m, 3)) {
            char *r = xasprintf("%.*s %.*s", (int)(m[1].rm_eo - m[1].rm_so), line + m[1].rm_so,
                                (int)(m[2].rm_eo - m[2].rm_so), line + m[2].rm_so);
            free(copy), free(out);
            return r;
        }
    }
    char *r = xasprintf("error %s", out);
    free(copy), free(out);
    return r;
}

uint8_t *random_bytes(uint64_t seed, size_t n)
{
    uint8_t *p = xmalloc(n);
    uint64_t x = seed * 0x9E3779B97F4A7C15ull + 0x2545F4914F6CDD1Dull;
    for (size_t i = 0; i < n; i += 8) {
        /* splitmix64 */
        uint64_t z = (x += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z ^= z >> 31;
        for (int k = 0; k < 8 && i + k < n; k++) p[i + k] = z >> (8 * k);
    }
    return p;
}

void make_partitioned(const char *path, int mib, uint64_t seed, uint64_t *start, uint64_t *len)
{
    size_t size = (size_t)mib << 20;
    uint8_t *d = random_bytes(seed, size);
    uint64_t nsec = size / 512 - 2048;
    memset(d, 0, 512);
    d[446 + 4] = 0x83;
    put32(d + 446 + 8, 2048);
    put32(d + 446 + 12, nsec);
    d[510] = 0x55, d[511] = 0xAA;
    write_file(path, d, size);
    free(d);
    *start = 2048 * 512;
    *len = nsec * 512;
}

char *poweroff_log(struct vm *vm)
{
    vm_puts(vm, "poweroff\n");
    if (vm_wait_exit(vm, 60) < 0) {
        vm_close(vm);
        return xstrdup("");
    }
    while (vm_pump(vm, 1))
        ;
    return xstrndup((char *)vm->seen.data + vm->pos, vm->seen.len - vm->pos);
}

bool has_word(const char *text, const char *word)
{
    size_t n = strlen(word);
    for (const char *p = text; (p = strstr(p, word)); p++) {
        bool start = p == text || strchr(" \t\r\n", p[-1]);
        bool end = !p[n] || strchr(" \t\r\n", p[n]);
        if (start && end) return true;
    }
    return false;
}
