/*
 * mkiso: build an ISO 9660 image from a directory, written from ECMA-119,
 * the Joliet specification and RRIP/SUSP 1.12, independently of Ditto's
 * kernel driver.  It is a test producer, not a replacement for xorriso.
 *
 *   mkiso [options] SRCDIR OUT.iso
 *
 *   --joliet        add a Joliet tree (UCS-2 names, up to 64 characters)
 *   --rock          add Rock Ridge: names, modes, owners, link counts,
 *                   symlinks, device nodes, times (ER goes in a
 *                   continuation area, so CE is exercised too)
 *   --relocate      with --rock: move directories deeper than 8 levels to
 *                   /rr_moved as ECMA-119 asks (CL, PL and RE entries)
 *   --split BYTES   store files in extents of at most BYTES (a multiple of
 *                   2048), as multi-extent files
 *   --label NAME    volume label
 *
 * Plain ISO names are 8.3, upper case and unique within their directory
 * (clashes get ~1, ~2, ...).  --map prints "path<TAB>ISO name" for each
 * entry.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define BS 2048

/* bytes with a length (names may hold NUL in UTF-16) */
struct bytes {
    uint8_t *p;
    size_t n;
};

struct node {
    char *name, *path;
    struct node *parent;
    struct stat st;
    bool is_dir;
    struct node **kids;
    size_t nkids;
    struct bytes iso, jname, reloc_iso;
    uint64_t (*ext)[2];         /* file data: (lba, length) */
    size_t next;
    uint64_t dir_lba[2], dir_size[2];   /* the primary tree (0) and Joliet (1) */
    char *link;
    struct node *moved_to;
    struct node **reloc;        /* rr_moved: the directories moved there */
    size_t nreloc;
};

static bool opt_joliet, opt_rock, opt_relocate;
static uint64_t opt_split;
static const char *opt_label = "";

static struct node *root, *moved;

/* ---- bytes ---- */

static void add(struct buf *b, const void *p, size_t n) { buf_add(b, p, n); }

static void both16(struct buf *b, uint16_t v)
{
    uint8_t t[4] = {v, v >> 8, v >> 8, v};
    add(b, t, 4);
}

static void both32(struct buf *b, uint32_t v)
{
    uint8_t t[8] = {v, v >> 8, v >> 16, v >> 24, v >> 24, v >> 16, v >> 8, v};
    add(b, t, 8);
}

static void dtime7(struct buf *b, time_t t)
{
    struct tm g;
    gmtime_r(&t, &g);
    uint8_t d[7] = {g.tm_year, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec, 0};
    add(b, d, 7);
}

static int bytes_cmp(struct bytes a, struct bytes b)
{
    size_t n = a.n < b.n ? a.n : b.n;
    int c = memcmp(a.p, b.p, n);
    return c ? c : (a.n > b.n) - (a.n < b.n);
}

static struct bytes bdup(const void *p, size_t n)
{
    struct bytes b = {xmalloc(n + 1), n};
    memcpy(b.p, p, n);
    b.p[n] = 0;
    return b;
}

/* the next code point of UTF-8 text (bad bytes stand for themselves) */
static uint32_t next_cp(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = p[0];
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (c >= 0x80 && n) {
        c &= 0x3F >> n;
        for (int i = 1; i <= n; i++) {
            if ((p[i] & 0xC0) != 0x80) {
                *s += 1;
                return p[0];
            }
            c = c << 6 | (p[i] & 0x3F);
        }
    } else {
        n = 0;
    }
    *s += n + 1;
    return c;
}

static void put_utf16be(struct buf *b, uint32_t c)
{
    if (c >= 0x10000) {
        c -= 0x10000;
        uint16_t hi = 0xD800 | (c >> 10), lo = 0xDC00 | (c & 0x3FF);
        uint8_t t[4] = {hi >> 8, hi, lo >> 8, lo};
        add(b, t, 4);
    } else {
        uint8_t t[2] = {c >> 8, c};
        add(b, t, 2);
    }
}

/* ---- the source tree ---- */

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static struct node *build(const char *path, const char *name, struct node *parent)
{
    struct node *n = xcalloc(1, sizeof *n);
    n->name = xstrdup(name);
    n->path = xstrdup(path);
    n->parent = parent;
    if (lstat(path, &n->st)) die_errno("%s", path);
    n->is_dir = S_ISDIR(n->st.st_mode);
    if (S_ISLNK(n->st.st_mode)) {
        char t[4096];
        ssize_t l = readlink(path, t, sizeof t - 1);
        if (l < 0) die_errno("%s", path);
        t[l] = 0;
        n->link = xstrdup(t);
    }
    if (n->is_dir) {
        DIR *d = opendir(path);
        if (!d) die_errno("%s", path);
        char **names = NULL;
        size_t k = 0;
        for (struct dirent *e; (e = readdir(d));) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            names = xrealloc(names, (k + 1) * sizeof *names);
            names[k++] = xstrdup(e->d_name);
        }
        closedir(d);
        qsort(names, k, sizeof *names, by_name);
        n->kids = xcalloc(k ? k : 1, sizeof *n->kids);
        for (size_t i = 0; i < k; i++) {
            char *p = xasprintf("%s/%s", path, names[i]);
            n->kids[n->nkids++] = build(p, names[i], n);
            free(p);
        }
    }
    return n;
}

/* the name upper-cased, with each character an ISO name cannot hold
   ("d-characters": A-Z, 0-9, _) made "_", cut to max characters */
static char *d_chars(const char *s, size_t len, size_t max)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    const char *end = s + len;
    size_t n = 0;
    while (s < end && n < max) {
        uint32_t c = next_cp(&s);
        if (c >= 'a' && c <= 'z') c -= 32;
        buf_addc(&b, (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ? (int)c : '_');
        n++;
    }
    return (char *)b.data;
}

static void iso_names(struct node *d)
{
    char **used = NULL;
    size_t nused = 0;
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *c = d->kids[i];
        const char *dot = c->is_dir ? NULL : strrchr(c->name, '.');
        char *base = d_chars(c->name, dot ? (size_t)(dot - c->name) : strlen(c->name), 8);
        char *ext = dot ? d_chars(dot + 1, strlen(dot + 1), 3) : xstrdup("");
        if (!*base) {
            free(base);
            base = xstrdup("_");
        }
        char *cand = xstrdup(base), *full;
        for (int k = 0;;) {
            full = *ext ? xasprintf("%s.%s", cand, ext) : xstrdup(cand);
            bool clash = false;
            for (size_t u = 0; u < nused && !clash; u++) clash = !strcmp(used[u], full);
            if (!clash) break;
            free(full);
            k++;
            char tail[16];
            snprintf(tail, sizeof tail, "~%d", k);
            size_t keep = 8 - strlen(tail);
            free(cand);
            cand = xasprintf("%.*s%s", (int)(strlen(base) < keep ? strlen(base) : keep), base, tail);
        }
        used = xrealloc(used, (nused + 1) * sizeof *used);
        used[nused++] = full;
        if (c->is_dir) {
            c->iso = bdup(full, strlen(full));
        } else {
            char *f = xasprintf("%s%s;1", full, *ext ? "" : ".");
            c->iso = bdup(f, strlen(f));
            free(f);
        }
        if (c->is_dir) iso_names(c);
        free(base), free(ext), free(cand);
    }
}

static void joliet_names(struct node *d)
{
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *c = d->kids[i];
        struct buf b = {0};
        buf_reserve(&b, 0);
        const char *s = c->name;
        for (int n = 0; *s && n < 64; n++) put_utf16be(&b, next_cp(&s));
        if (!c->is_dir) {
            put_utf16be(&b, ';');
            put_utf16be(&b, '1');
        }
        c->jname = (struct bytes){b.data, b.len};
        if (c->is_dir) joliet_names(c);
    }
}

/* ---- the image ---- */

static uint8_t **blocks;
static size_t nblocks_cap;
static uint64_t next_lba;

static uint64_t alloc_blocks(uint64_t nbytes)
{
    uint64_t lba = next_lba, n = (nbytes + BS - 1) / BS;
    next_lba += n ? n : 1;
    return lba;
}

static void put(uint64_t lba, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < (len ? len : 1); i += BS) {
        uint64_t b = lba + i / BS;
        if (b >= nblocks_cap) {
            size_t cap = nblocks_cap ? nblocks_cap : 1024;
            while (cap <= b) cap *= 2;
            blocks = xrealloc(blocks, cap * sizeof *blocks);
            memset(blocks + nblocks_cap, 0, (cap - nblocks_cap) * sizeof *blocks);
            nblocks_cap = cap;
        }
        if (!blocks[b]) blocks[b] = xmalloc(BS);
        memset(blocks[b], 0, BS);
        if (i < len) memcpy(blocks[b], data + i, len - i < BS ? len - i : BS);
    }
}

/* ---- System Use entries ---- */

static void su_entry(struct buf *b, const char *sig, int ver, const void *payload, size_t n)
{
    uint8_t h[4] = {sig[0], sig[1], 4 + n, ver};
    add(b, h, 4);
    add(b, payload, n);
}

static void px(struct buf *b, const struct stat *st, uint32_t nlink)
{
    struct buf p = {0};
    both32(&p, st->st_mode), both32(&p, nlink), both32(&p, st->st_uid), both32(&p, st->st_gid);
    su_entry(b, "PX", 1, p.data, p.len);
    buf_free(&p);
}

static void tf(struct buf *b, const struct stat *st)
{
    struct buf p = {0};
    buf_addc(&p, 0x0E);
    dtime7(&p, st->st_mtim.tv_sec), dtime7(&p, st->st_atim.tv_sec), dtime7(&p, st->st_ctim.tv_sec);
    su_entry(b, "TF", 1, p.data, p.len);
    buf_free(&p);
}

static void nm(struct buf *b, const char *name)
{
    /* split long names over several NM entries (each holds up to 250 bytes) */
    size_t n = strlen(name);
    uint8_t t[201];
    while (n > 200) {
        t[0] = 1;
        memcpy(t + 1, name, 200);
        su_entry(b, "NM", 1, t, 201);
        name += 200, n -= 200;
    }
    t[0] = 0;
    memcpy(t + 1, name, n);
    su_entry(b, "NM", 1, t, n + 1);
}

static void sl(struct buf *b, const char *target)
{
    struct buf comps = {0};
    buf_reserve(&comps, 0);
    const char *p = target;
    if (*p == '/') {
        add(&comps, "\x08\x00", 2);
        p++;
    }
    for (;;) {
        const char *e = strchr(p, '/');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == 1 && p[0] == '.') {
            add(&comps, "\x02\x00", 2);
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            add(&comps, "\x04\x00", 2);
        } else if (len) {
            const char *q = p;
            size_t left = len;
            while (left > 200) {           /* a long component continues */
                uint8_t h[2] = {1, 200};
                add(&comps, h, 2);
                add(&comps, q, 200);
                q += 200, left -= 200;
            }
            uint8_t h[2] = {0, left};
            add(&comps, h, 2);
            add(&comps, q, left);
        }
        if (!e) break;
        p = e + 1;
    }
    /* one SL entry per <= 240 bytes of components, continued */
    size_t at = 0;
    while (comps.len - at > 240) {
        size_t cut = 0, i = 0;
        while (at + i < comps.len && i + 2 + comps.data[at + i + 1] <= 240) {
            i += 2 + comps.data[at + i + 1];
            cut = i;
        }
        struct buf e = {0};
        buf_addc(&e, 1);
        add(&e, comps.data + at, cut);
        su_entry(b, "SL", 1, e.data, e.len);
        buf_free(&e);
        at += cut;
    }
    struct buf e = {0};
    buf_addc(&e, 0);
    add(&e, comps.data + at, comps.len - at);
    su_entry(b, "SL", 1, e.data, e.len);
    buf_free(&e);
    buf_free(&comps);
}

static void er(struct buf *b)
{
    struct buf p = {0};
    uint8_t h[4] = {10, 84, 135, 1};
    add(&p, h, 4);
    buf_adds(&p, "RRIP_1991A");
    buf_adds(&p, "THE ROCK RIDGE INTERCHANGE PROTOCOL PROVIDES SUPPORT FOR POSIX FILE SYSTEM SEMANTICS");
    buf_adds(&p, "PLEASE CONTACT DISC PUBLISHER FOR SPECIFICATION SOURCE.  SEE PUBLISHER IDENTIFIER IN PRIMARY "
                 "VOLUME DESCRIPTOR FOR CONTACT INFORMATION.");
    su_entry(b, "ER", 1, p.data, p.len);
    buf_free(&p);
}

/* one directory record */
static void record(struct buf *out, struct bytes name, uint32_t lba, uint32_t size, int flags, time_t t,
                   const uint8_t *su, size_t sulen)
{
    size_t n = name.n, base = 33 + n + (n % 2 == 0 ? 1 : 0), total = base + sulen;
    bool pad = total % 2;
    if (pad) total++;
    if (total > 255) die("a directory record of %zu bytes", total);
    size_t start = out->len;
    uint8_t h[2] = {total, 0};
    add(out, h, 2);
    both32(out, lba), both32(out, size), dtime7(out, t);
    uint8_t f[3] = {flags, 0, 0};
    add(out, f, 3);
    both16(out, 1);
    buf_addc(out, n);
    add(out, name.p, n);
    buf_zero(out, base - (out->len - start));
    add(out, su, sulen);
    if (pad) buf_addc(out, 0);
}

/* ---- the trees ---- */

static void primary_children(struct node *d, struct node ***kids, size_t *n)
{
    if (d == moved) {
        *kids = d->reloc, *n = d->nreloc;
        return;
    }
    if (d == root && moved) {
        struct node **k = xcalloc(d->nkids + 1, sizeof *k);
        memcpy(k, d->kids, d->nkids * sizeof *k);
        k[d->nkids] = moved;
        *kids = k, *n = d->nkids + 1;
        return;
    }
    *kids = d->kids, *n = d->nkids;
}

static void walk_movers(struct node *d, int depth, struct node ***out, size_t *n)
{
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *c = d->kids[i];
        if (!c->is_dir) continue;
        if (depth + 1 > 8) {
            *out = xrealloc(*out, (*n + 1) * sizeof **out);
            (*out)[(*n)++] = c;
            walk_movers(c, 2, out, n);      /* it now hangs off rr_moved */
        } else {
            walk_movers(c, depth + 1, out, n);
        }
    }
}

static void relocate(void)
{
    if (!(opt_rock && opt_relocate)) return;
    struct node **movers = NULL;
    size_t n = 0;
    walk_movers(root, 1, &movers, &n);
    if (!n) return;
    struct node *rr = xcalloc(1, sizeof *rr);
    rr->name = "rr_moved", rr->path = root->path, rr->parent = root, rr->st = root->st;
    rr->is_dir = true, rr->iso = bdup("RR_MOVED", 8);
    rr->reloc = movers, rr->nreloc = n;
    moved = rr;
    struct bytes *used = xcalloc(n, sizeof *used);
    for (size_t i = 0; i < n; i++) {
        struct node *m = movers[i];
        m->moved_to = rr;
        struct bytes name = m->iso;
        int k = 0;
        for (;;) {
            bool clash = false;
            for (size_t u = 0; u < i && !clash; u++) clash = !bytes_cmp(used[u], name);
            if (!clash) break;
            k++;
            char *s = xasprintf("%.*s~%d", (int)(m->iso.n < 6 ? m->iso.n : 6), m->iso.p, k);
            name = bdup(s, strlen(s));
            free(s);
        }
        used[i] = name;
        m->reloc_iso = name;
    }
}

static size_t subdirs(struct node *d, int tree, struct node ***out)
{
    struct node **kids;
    size_t n, k = 0;
    if (tree == 0) primary_children(d, &kids, &n);
    else kids = d->kids, n = d->nkids;
    *out = xcalloc(n ? n : 1, sizeof **out);
    for (size_t i = 0; i < n; i++)
        if (kids[i]->is_dir && (tree == 1 || !kids[i]->moved_to || d == moved)) (*out)[k++] = kids[i];
    return k;
}

enum kind { K_DIR, K_FILE, K_CL };

struct entry {
    struct node *c;
    struct bytes name;
    enum kind kind;
};

static int by_entry(const void *a, const void *b)
{
    return bytes_cmp(((const struct entry *)a)->name, ((const struct entry *)b)->name);
}

static size_t entries(struct node *d, int tree, struct entry **out)
{
    struct node **kids;
    size_t n;
    if (tree == 0) primary_children(d, &kids, &n);
    else kids = d->kids, n = d->nkids;
    struct entry *e = xcalloc(n ? n : 1, sizeof *e);
    for (size_t i = 0; i < n; i++) {
        struct node *c = kids[i];
        if (tree == 1) e[i] = (struct entry){c, c->jname, c->is_dir ? K_DIR : K_FILE};
        else if (d == moved) e[i] = (struct entry){c, c->reloc_iso, K_DIR};
        else if (c->is_dir && c->moved_to) e[i] = (struct entry){c, c->iso, K_CL};
        else e[i] = (struct entry){c, c->iso, c->is_dir ? K_DIR : K_FILE};
    }
    /* a stable sort by name (equal names keep their order) */
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && by_entry(&e[j - 1], &e[j]) > 0; j--) {
            struct entry t = e[j];
            e[j] = e[j - 1], e[j - 1] = t;
        }
    *out = e;
    return n;
}

static uint32_t nlink_of(struct node *d)
{
    uint32_t n = 2;
    for (size_t i = 0; i < d->nkids; i++) n += d->kids[i]->is_dir;
    if (d == root && moved) n++;
    return n;
}

static void rr_su(struct buf *su, struct node *c, enum kind kind, const char *name)
{
    uint32_t mode_nlink = c->is_dir ? nlink_of(c) : (uint32_t)c->st.st_nlink;
    if (kind == K_CL) {
        /* placeholder: a file entry whose CL points at the moved directory */
        struct stat st;
        if (stat(c->path, &st)) die_errno("%s", c->path);
        px(su, &st, mode_nlink);
        struct buf p = {0};
        both32(&p, c->dir_lba[0]);
        su_entry(su, "CL", 1, p.data, p.len);
        buf_free(&p);
    } else {
        px(su, &c->st, mode_nlink);
    }
    if (S_ISCHR(c->st.st_mode) || S_ISBLK(c->st.st_mode)) {
        struct buf p = {0};
        both32(&p, major(c->st.st_rdev)), both32(&p, minor(c->st.st_rdev));
        su_entry(su, "PN", 1, p.data, p.len);
        buf_free(&p);
    }
    if (c->link) sl(su, c->link);
    tf(su, &c->st);
    nm(su, name);
}

struct item {
    int dot;                /* 1 ".", 2 "..", 0 a named record */
    struct bytes name;
    struct buf su;
    uint64_t lba, size;
    int flags;
    time_t t;
};

static size_t dir_records(struct node *d, int tree, uint64_t lba_of_parent, struct node *parent, struct item **out)
{
    struct item *it = NULL;
    size_t n = 0;
#define NEW() (it = xrealloc(it, (n + 1) * sizeof *it), memset(&it[n], 0, sizeof *it), &it[n++])
    time_t t = d->st.st_mtim.tv_sec;
    struct item *dot = NEW();
    dot->dot = 1, dot->lba = d->dir_lba[tree], dot->size = d->dir_size[tree], dot->t = t;
    if (tree == 0 && opt_rock) {
        if (d == root) su_entry(&dot->su, "SP", 1, "\xbe\xef\x00", 3);
        px(&dot->su, &d->st, nlink_of(d));
        tf(&dot->su, &d->st);
        if (d == root) er(&dot->su);        /* long: it goes to a continuation area */
    }
    struct item *dd = NEW();
    dd->dot = 2, dd->t = t;
    if (tree == 0 && opt_rock) {
        px(&dd->su, &parent->st, nlink_of(parent));
        tf(&dd->su, &parent->st);
        if (d->moved_to && d->parent) {
            struct buf p = {0};
            both32(&p, d->parent->dir_lba[0]);
            su_entry(&dd->su, "PL", 1, p.data, p.len);
            buf_free(&p);
        }
    }
    dd->lba = lba_of_parent, dd->size = parent->dir_size[tree];
    if (tree == 0 && d->moved_to) dd->lba = moved->dir_lba[0], dd->size = moved->dir_size[0];
    struct entry *e;
    size_t ne = entries(d, tree, &e);
    for (size_t i = 0; i < ne; i++) {
        struct node *c = e[i].c;
        if (e[i].kind == K_DIR) {
            if (tree == 0 && d != moved && c->moved_to) continue;
            struct item *r = NEW();
            if (tree == 0 && opt_rock) rr_su(&r->su, c, K_DIR, c->name);
            if (tree == 0 && opt_rock && d == moved) su_entry(&r->su, "RE", 1, "", 0);
            r->name = e[i].name, r->lba = c->dir_lba[tree], r->size = c->dir_size[tree], r->flags = 0x02;
            r->t = c->st.st_mtim.tv_sec;
        } else if (e[i].kind == K_CL) {
            struct item *r = NEW();
            rr_su(&r->su, c, K_CL, c->name);
            r->name = e[i].name, r->t = c->st.st_mtim.tv_sec;
        } else {
            struct buf su = {0};
            if (tree == 0 && opt_rock) rr_su(&su, c, K_FILE, c->name);
            uint64_t zero[1][2] = {{0, 0}};
            uint64_t (*ext)[2] = c->next ? c->ext : zero;
            size_t next = c->next ? c->next : 1;
            for (size_t k = 0; k < next; k++) {
                struct item *r = NEW();
                buf_add(&r->su, su.data, su.len);
                r->name = e[i].name, r->lba = ext[k][0], r->size = ext[k][1];
                r->flags = k < next - 1 ? 0x80 : 0, r->t = c->st.st_mtim.tv_sec;
            }
            buf_free(&su);
        }
    }
#undef NEW
    *out = it;
    return n;
}

/* ---- continuation areas ---- */

static int ce_n;
static uint64_t ce_sim[2], ce_pos[2], ce_base;
static uint8_t **ce_blocks;
static uint64_t *ce_block_lba;
static size_t nce_blocks;

static void pack_pos(uint64_t pos[2], size_t n, uint64_t at[2])
{
    if (pos[1] + n > BS) pos[0]++, pos[1] = 0;
    at[0] = pos[0], at[1] = pos[1];
    pos[1] += n;
}

typedef void (*ce_fn)(const uint8_t *data, size_t n, uint64_t at[2]);

static void ce_count(const uint8_t *data, size_t n, uint64_t at[2])
{
    uint64_t a[2];
    ce_n++;
    pack_pos(ce_sim, n, a);
    at[0] = at[1] = 0;
}

static void ce_put(const uint8_t *data, size_t n, uint64_t at[2])
{
    pack_pos(ce_pos, n, at);
    size_t i;
    for (i = 0; i < nce_blocks && ce_block_lba[i] != at[0]; i++)
        ;
    if (i == nce_blocks) {
        ce_blocks = xrealloc(ce_blocks, (nce_blocks + 1) * sizeof *ce_blocks);
        ce_block_lba = xrealloc(ce_block_lba, (nce_blocks + 1) * sizeof *ce_block_lba);
        ce_blocks[i] = xcalloc(BS, 1);
        ce_block_lba[i] = at[0];
        nce_blocks++;
    }
    memcpy(ce_blocks[i] + at[1], data, n);
}

/* Keep what fits in the record; move the rest to a continuation area. */
static void spill(struct bytes name, const struct buf *su, ce_fn ce, struct buf *out)
{
    size_t n = name.n, room = 255 - (33 + n + (n % 2 == 0 ? 1 : 0)) - 1;
    if (su->len <= room) {
        buf_add(out, su->data, su->len);
        return;
    }
    size_t keep = 0;
    while (keep < su->len && keep + su->data[keep + 2] + 28 <= room) keep += su->data[keep + 2];
    buf_add(out, su->data, keep);
    uint64_t at[2];
    ce(su->data + keep, su->len - keep, at);
    struct buf p = {0};
    both32(&p, at[0]), both32(&p, at[1]), both32(&p, su->len - keep);
    su_entry(out, "CE", 1, p.data, p.len);
    buf_free(&p);
}

static struct buf encode_dir(struct item *items, size_t n, ce_fn ce)
{
    struct buf data = {0};
    buf_reserve(&data, 0);
    for (size_t i = 0; i < n; i++) {
        struct bytes name = items[i].dot == 1 ? (struct bytes){(uint8_t *)"\0", 1}
                            : items[i].dot == 2 ? (struct bytes){(uint8_t *)"\1", 1}
                                                : items[i].name;
        struct buf su = {0}, r = {0};
        spill(name, &items[i].su, ce, &su);
        record(&r, name, items[i].lba, items[i].size, items[i].dot ? 0x02 : items[i].flags, items[i].t, su.data, su.len);
        size_t room = BS - data.len % BS;
        if (r.len > room) buf_zero(&data, room);
        buf_add(&data, r.data, r.len);
        buf_free(&su), buf_free(&r);
    }
    return data;
}

static size_t all_dirs(int tree, struct node ***out)
{
    struct node **all = NULL, **level = xcalloc(1, sizeof *level);
    size_t n = 0, nl = 1;
    level[0] = root;
    while (nl) {
        struct node **nxt = NULL;
        size_t nn = 0;
        for (size_t i = 0; i < nl; i++) {
            all = xrealloc(all, (n + 1) * sizeof *all);
            all[n++] = level[i];
            struct node **s;
            size_t ns = subdirs(level[i], tree, &s);
            nxt = xrealloc(nxt, (nn + ns + 1) * sizeof *nxt);
            memcpy(nxt + nn, s, ns * sizeof *s);
            nn += ns;
        }
        level = nxt, nl = nn;
    }
    *out = all;
    return n;
}

static struct node *parent_in(struct node *d, int tree)
{
    if (d == root) return root;
    if (tree == 0 && d->moved_to) return moved;
    if (tree == 0 && d == moved) return root;
    return d->parent;
}

static void files_walk(struct node *d, struct node ***out, size_t *n)
{
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *c = d->kids[i];
        if (c->is_dir) {
            files_walk(c, out, n);
        } else if (S_ISREG(c->st.st_mode)) {
            *out = xrealloc(*out, (*n + 1) * sizeof **out);
            (*out)[(*n)++] = c;
        }
    }
}

static struct bytes pt_name(struct node *d, int tree)
{
    if (d == root) return (struct bytes){(uint8_t *)"\0", 1};
    if (tree == 1) return d->jname;
    if (d->moved_to) return d->reloc_iso;
    return d->iso;
}

static struct buf path_table(struct node **dirs, size_t n, int tree, bool big)
{
    struct buf out = {0};
    buf_reserve(&out, 0);
    for (size_t i = 0; i < n; i++) {
        struct bytes name = pt_name(dirs[i], tree);
        struct node *parent = parent_in(dirs[i], tree);
        size_t num = 0;
        for (size_t k = 0; k < n; k++)
            if (dirs[k] == parent) {
                num = k + 1;
                break;
            }
        uint8_t h[8];
        uint32_t lba = dirs[i]->dir_lba[tree];
        h[0] = name.n, h[1] = 0;
        if (big) h[2] = lba >> 24, h[3] = lba >> 16, h[4] = lba >> 8, h[5] = lba, h[6] = num >> 8, h[7] = num;
        else put32(h + 2, lba), put16(h + 6, num);
        add(&out, h, 8);
        add(&out, name.p, name.n);
        if (name.n % 2) buf_addc(&out, 0);
    }
    return out;
}

static void set(uint8_t *v, size_t off, const void *p, size_t n) { memcpy(v + off, p, n); }

static void vd(uint8_t *v, int kind, uint64_t total, const uint64_t pt[3], int tree)
{
    memset(v, 0, BS);
    v[0] = kind;
    memcpy(v + 1, "CD001", 5);
    v[6] = 1;
    const char *label = *opt_label ? opt_label : "DITTO_ISO";
    struct buf b = {0};
    if (tree == 1) {
        for (const char *s = "Ditto mkiso"; *s; s++) put_utf16be(&b, *s);
        set(v, 8, b.data, b.len);
        b.len = 0;
        const char *s = label;
        for (int n = 0; *s && n < 16; n++) put_utf16be(&b, next_cp(&s));
        set(v, 40, b.data, b.len < 32 ? b.len : 32);
        memcpy(v + 88, "%/E", 3);
    } else {
        memset(v + 8, ' ', 32);
        memcpy(v + 8, "DITTO MKISO", 11);
        memset(v + 40, ' ', 32);
        const char *s = label;
        for (int n = 0; *s && n < 32; n++) {
            const char *start = s;
            uint32_t c = next_cp(&s);
            if (c >= 'a' && c <= 'z') buf_addc(&b, c - 32);
            else buf_add(&b, start, s - start);
        }
        set(v, 40, b.data, b.len < 32 ? b.len : 32);
    }
    buf_free(&b);
    struct buf f = {0};
    both32(&f, total);
    set(v, 80, f.data, 8);
    f.len = 0, both16(&f, 1), set(v, 120, f.data, 4);
    f.len = 0, both16(&f, 1), set(v, 124, f.data, 4);
    f.len = 0, both16(&f, BS), set(v, 128, f.data, 4);
    f.len = 0, both32(&f, pt[2]), set(v, 132, f.data, 8);
    put32(v + 140, pt[0]);
    v[148] = pt[1] >> 24, v[149] = pt[1] >> 16, v[150] = pt[1] >> 8, v[151] = pt[1];
    f.len = 0;
    record(&f, (struct bytes){(uint8_t *)"\0", 1}, root->dir_lba[tree], root->dir_size[tree], 0x02, root->st.st_mtim.tv_sec,
           NULL, 0);
    set(v, 156, f.data, 34);
    buf_free(&f);
    static const size_t big[] = {190, 318, 446, 574}, small[] = {702, 739, 776};
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 128; k++) v[big[i] + k] = tree == 0 ? ' ' : k % 2 ? ' ' : 0;
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 37; k++) v[small[i] + k] = tree == 0 ? ' ' : k % 2 ? ' ' : 0;
    char now[18];
    struct tm g;
    time_t t = root->st.st_mtim.tv_sec;
    gmtime_r(&t, &g);
    strftime(now, sizeof now, "%Y%m%d%H%M%S", &g);
    memcpy(now + 14, "00", 2);
    now[16] = 0;
    set(v, 813, now, 17);
    set(v, 830, now, 17);
    memset(v + 847, '0', 16), v[863] = 0;
    memset(v + 864, '0', 16), v[880] = 0;
    v[881] = 1;
}

static void print_map(struct node *d, const char *prefix)
{
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *c = d->kids[i];
        printf("%s/%s\t%.*s\n", prefix, c->name, (int)c->iso.n, c->iso.p);
        if (c->is_dir) {
            char *p = xasprintf("%s/%s", prefix, c->name);
            print_map(c, p);
            free(p);
        }
    }
}

int main(int argc, char **argv)
{
    tool_name = "mkiso";
    const char *pos[2] = {NULL, NULL};
    int npos = 0;
    bool map = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--joliet")) opt_joliet = true;
        else if (!strcmp(a, "--rock")) opt_rock = true;
        else if (!strcmp(a, "--relocate")) opt_relocate = true;
        else if (!strcmp(a, "--map")) map = true;
        else if (!strcmp(a, "--split") && i + 1 < argc) opt_split = strtoull(argv[++i], NULL, 10);
        else if (starts_with(a, "--split=")) opt_split = strtoull(a + 8, NULL, 10);
        else if (!strcmp(a, "--label") && i + 1 < argc) opt_label = argv[++i];
        else if (starts_with(a, "--label=")) opt_label = a + 8;
        else if (a[0] == '-' && a[1]) die("unknown option %s", a);
        else if (npos < 2) pos[npos++] = a;
        else die("usage: mkiso [--joliet] [--rock] [--relocate] [--split BYTES] [--label NAME] [--map] SRC OUT");
    }
    if (npos != 2) die("usage: mkiso [--joliet] [--rock] [--relocate] [--split BYTES] [--label NAME] [--map] SRC OUT");
    if (opt_split % BS) die("--split must be a multiple of 2048");

    root = build(pos[0], "", NULL);
    iso_names(root);
    if (opt_joliet) joliet_names(root);
    next_lba = 16;
    uint64_t pvd = alloc_blocks(BS), svd = opt_joliet ? alloc_blocks(BS) : 0, term = alloc_blocks(BS);
    relocate();
    int ntrees = opt_joliet ? 2 : 1;
    struct node **dirs[2];
    size_t ndirs[2];
    for (int t = 0; t < ntrees; t++) ndirs[t] = all_dirs(t, &dirs[t]);
    /* path tables: size first, then their blocks */
    uint64_t pt[2][3];
    for (int t = 0; t < ntrees; t++) {
        uint64_t size = 0;
        for (size_t i = 0; i < ndirs[t]; i++) {
            size_t l = pt_name(dirs[t][i], t).n;
            size += 8 + l + l % 2;
        }
        pt[t][0] = alloc_blocks(size), pt[t][1] = alloc_blocks(size), pt[t][2] = size;
    }
    /* directory sizes: two passes (the size of a record does not depend on lbas) */
    for (int t = 0; t < ntrees; t++)
        for (size_t i = 0; i < ndirs[t]; i++) dirs[t][i]->dir_lba[t] = 0, dirs[t][i]->dir_size[t] = BS;
    for (int t = 0; t < ntrees; t++)
        for (size_t i = 0; i < ndirs[t]; i++) {
            struct node *d = dirs[t][i];
            struct item *items;
            size_t n = dir_records(d, t, 0, parent_in(d, t), &items);
            struct buf data = encode_dir(items, n, ce_count);
            d->dir_size[t] = data.len + BS - 1;
            d->dir_size[t] -= d->dir_size[t] % BS;
            d->dir_lba[t] = alloc_blocks(d->dir_size[t]);
            buf_free(&data);
        }
    /* continuation areas, packed the same way in both passes */
    ce_base = ce_n ? alloc_blocks((ce_sim[0] + 1) * BS) : 0;
    ce_pos[0] = ce_base, ce_pos[1] = 0;
    /* file data */
    uint64_t split = opt_split ? opt_split : (1ull << 32) - BS;
    struct node **files = NULL;
    size_t nfiles = 0;
    files_walk(root, &files, &nfiles);
    for (size_t i = 0; i < nfiles; i++) {
        struct node *f = files[i];
        uint64_t size = f->st.st_size;
        f->ext = xcalloc(size / split + 2, sizeof *f->ext);
        f->next = 0;
        if (!size) {
            f->ext[f->next][0] = 0, f->ext[f->next++][1] = 0;
            continue;
        }
        for (uint64_t left = size; left;) {
            uint64_t e = left < split ? left : split;
            f->ext[f->next][0] = alloc_blocks(e), f->ext[f->next++][1] = e;
            left -= e;
        }
    }
    /* write directories */
    for (int t = 0; t < ntrees; t++)
        for (size_t i = 0; i < ndirs[t]; i++) {
            struct node *d = dirs[t][i], *parent = parent_in(d, t);
            struct item *items;
            size_t n = dir_records(d, t, parent->dir_lba[t], parent, &items);
            struct buf data = encode_dir(items, n, ce_put);
            if (data.len > d->dir_size[t]) die("a directory outgrew its size");
            put(d->dir_lba[t], data.data, data.len);
            buf_free(&data);
        }
    for (size_t i = 0; i < nce_blocks; i++) put(ce_block_lba[i], ce_blocks[i], BS);
    for (size_t i = 0; i < nfiles; i++) {
        struct node *f = files[i];
        size_t len;
        uint8_t *data = read_file(f->path, &len);
        size_t at = 0;
        for (size_t k = 0; k < f->next; k++) {
            uint64_t l = f->ext[k][1];
            if (!l) continue;
            if (at + l > len) l = at < len ? len - at : 0;
            put(f->ext[k][0], data + at, l);
            at += l;
        }
        free(data);
    }
    for (int t = 0; t < ntrees; t++) {
        struct buf l = path_table(dirs[t], ndirs[t], t, false), m = path_table(dirs[t], ndirs[t], t, true);
        put(pt[t][0], l.data, l.len);
        put(pt[t][1], m.data, m.len);
    }
    uint64_t total = next_lba;
    uint8_t v[BS];
    vd(v, 1, total, pt[0], 0);
    put(pvd, v, BS);
    if (opt_joliet) {
        vd(v, 2, total, pt[1], 1);
        put(svd, v, BS);
    }
    memset(v, 0, BS);
    memcpy(v, "\xff" "CD001\x01", 7);
    put(term, v, BS);

    int fd = open(pos[1], O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) die_errno("%s", pos[1]);
    if (ftruncate(fd, total * BS)) die_errno("%s", pos[1]);
    for (uint64_t b = 0; b < nblocks_cap && b < total; b++)
        if (blocks[b] && pwrite(fd, blocks[b], BS, b * BS) != BS) die_errno("%s", pos[1]);
    if (close(fd)) die_errno("%s", pos[1]);
    if (map) print_map(root, "");
    fprintf(stderr, "mkiso: %s: %llu blocks\n", pos[1], (unsigned long long)total);
    return 0;
}
