/*
 * dastest: check das against GNU as.
 *
 *   dastest DAS [--cflags FLAGS] [file.s | file.c ...]
 *
 * Assembles each file with GNU as and with das and compares, section by
 * section, the bytes and the relocations (offset, type, the symbol or
 * section they name, addend), and the defined global symbols.  A .c file
 * is first compiled to assembly by gcc at -O0, -O2 and -Os (with FLAGS),
 * so real compiler output of every shape gets checked.  Prints the files
 * that differ and a total, and exits non-zero if any file differs.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>

struct rel {
    uint64_t off;
    uint32_t type;
    char *sym;
    int64_t add;
};

struct sec {
    char *name;
    uint32_t type;
    uint64_t flags, size, align;
    const uint8_t *data;
    size_t dlen;
    struct rel *rel;
    size_t nrel;
};

struct sym {
    char *name;
    int bind, type, other;
    char *sec;                  /* 'name', or the number for a special index */
    uint64_t value, size;
};

struct elf {
    uint8_t *data;
    size_t len;
    struct sec *secs;
    size_t nsecs;
    struct sym *def;            /* the defined global symbols, by name */
    size_t ndef;
};

static const char *strat(const struct elf *e, uint64_t tab, uint64_t off)
{
    return tab + off < e->len ? (const char *)e->data + tab + off : "";
}

static void parse_elf(const char *path, struct elf *e)
{
    memset(e, 0, sizeof *e);
    e->data = read_file(path, &e->len);
    const uint8_t *d = e->data;
    if (e->len < 64 || memcmp(d, "\x7f" "ELF", 4)) die("%s: not ELF", path);
    uint64_t shoff = get64(d + 0x28);
    unsigned shentsize = get16(d + 0x3A), shnum = get16(d + 0x3C), shstrndx = get16(d + 0x3E);
#define SH(i, o) (d + shoff + (uint64_t)(i) * shentsize + (o))
    uint64_t shstr = get64(SH(shstrndx, 24));
    char **names = xcalloc(shnum + 1, sizeof *names);
    for (unsigned i = 0; i < shnum; i++) names[i] = (char *)strat(e, shstr, get32(SH(i, 0)));
    struct {
        char *name;
        int bind, type, other;
        unsigned shndx;
        uint64_t value, size;
    } *syms = NULL;
    size_t nsyms = 0;
    for (unsigned i = 0; i < shnum; i++) {
        if (get32(SH(i, 4)) != 2) continue;
        uint64_t off = get64(SH(i, 24)), size = get64(SH(i, 32));
        uint64_t strtab = get64(SH(get32(SH(i, 40)), 24));
        nsyms = size / 24;
        syms = xcalloc(nsyms + 1, sizeof *syms);
        for (size_t k = 0; k < nsyms; k++) {
            const uint8_t *s = d + off + k * 24;
            int typ = s[4] & 15;
            unsigned shndx = get16(s + 6);
            syms[k].name = typ == 3 ? xasprintf("SECTION:%s", shndx < shnum ? names[shndx] : "")
                                    : xstrdup(strat(e, strtab, get32(s)));
            syms[k].bind = s[4] >> 4, syms[k].type = typ, syms[k].other = s[5], syms[k].shndx = shndx;
            syms[k].value = get64(s + 8), syms[k].size = get64(s + 16);
        }
    }
    e->secs = xcalloc(shnum + 1, sizeof *e->secs);
    int *index = xcalloc(shnum + 1, sizeof *index);
    for (unsigned i = 0; i < shnum; i++) {
        uint32_t typ = get32(SH(i, 4));
        index[i] = -1;
        if (typ == 2 || typ == 3 || typ == 4 || i == 0 || starts_with(names[i], ".note.gnu.property")) continue;
        /* a later section of the same name replaces an earlier one */
        size_t k;
        for (k = 0; k < e->nsecs && strcmp(e->secs[k].name, names[i]); k++)
            ;
        if (k == e->nsecs) e->nsecs++;
        uint64_t off = get64(SH(i, 24)), size = get64(SH(i, 32));
        e->secs[k] = (struct sec){names[i], typ, get64(SH(i, 8)), size, get64(SH(i, 48)), typ == 8 ? NULL : d + off,
                                  typ == 8 ? 0 : size, NULL, 0};
        index[i] = k;
    }
    for (unsigned i = 0; i < shnum; i++) {
        if (get32(SH(i, 4)) != 4) continue;
        unsigned target = get32(SH(i, 44));
        size_t k;
        for (k = 0; k < e->nsecs && (target >= shnum || strcmp(e->secs[k].name, names[target])); k++)
            ;
        if (k == e->nsecs) continue;
        struct sec *s = &e->secs[k];
        uint64_t off = get64(SH(i, 24)), size = get64(SH(i, 32));
        for (size_t r = 0; r < size / 24; r++) {
            const uint8_t *p = d + off + r * 24;
            uint64_t info = get64(p + 8);
            size_t si = info >> 32;
            s->rel = xrealloc(s->rel, (s->nrel + 1) * sizeof *s->rel);
            s->rel[s->nrel++] = (struct rel){get64(p), (uint32_t)info, si < nsyms ? syms[si].name : "?", (int64_t)get64(p + 16)};
        }
    }
    for (size_t k = 0; k < nsyms; k++) {
        if (!syms[k].bind || !*syms[k].name) continue;
        char *sec = 0 < syms[k].shndx && syms[k].shndx < shnum ? xasprintf("'%s'", names[syms[k].shndx])
                                                               : xasprintf("%u", syms[k].shndx);
        size_t j;
        for (j = 0; j < e->ndef && strcmp(e->def[j].name, syms[k].name); j++)
            ;
        if (j == e->ndef) {
            e->def = xrealloc(e->def, (e->ndef + 1) * sizeof *e->def);
            e->ndef++;
        }
        e->def[j] = (struct sym){syms[k].name, syms[k].bind, syms[k].type, syms[k].other, sec, syms[k].value, syms[k].size};
    }
#undef SH
}

static int cmp_rel(const void *a, const void *b)
{
    const struct rel *x = a, *y = b;
    if (x->off != y->off) return x->off < y->off ? -1 : 1;
    if (x->type != y->type) return x->type < y->type ? -1 : 1;
    int c = strcmp(x->sym, y->sym);
    if (c) return c;
    return x->add < y->add ? -1 : x->add > y->add;
}

static struct sec *find_sec(struct elf *e, const char *name)
{
    for (size_t i = 0; i < e->nsecs; i++)
        if (!strcmp(e->secs[i].name, name)) return &e->secs[i];
    return NULL;
}

static struct sym *find_sym(struct elf *e, const char *name)
{
    for (size_t i = 0; i < e->ndef; i++)
        if (!strcmp(e->def[i].name, name)) return &e->def[i];
    return NULL;
}

static char *sym_repr(const struct sym *s)
{
    if (!s) return xstrdup("None");
    return xasprintf("(%d, %d, %d, %s, %llu, %llu)", s->bind, s->type, s->other, s->sec, (unsigned long long)s->value,
                     (unsigned long long)s->size);
}

static bool sym_same(const struct sym *a, const struct sym *b)
{
    if (!a || !b) return a == b;
    return a->bind == b->bind && a->type == b->type && a->other == b->other && !strcmp(a->sec, b->sec) &&
           a->value == b->value && a->size == b->size;
}

static bool rel_in(const struct rel *r, const struct sec *s)
{
    for (size_t i = 0; i < s->nrel; i++)
        if (!cmp_rel(r, &s->rel[i])) return true;
    return false;
}

/* up to 3 relocations of a that b lacks, as a list [..., ...] */
static char *rels_only(const struct sec *a, const struct sec *b)
{
    struct buf o = {0};
    buf_addc(&o, '[');
    int n = 0;
    for (size_t i = 0; i < a->nrel && n < 3; i++) {
        if (rel_in(&a->rel[i], b) || (i && !cmp_rel(&a->rel[i], &a->rel[i - 1]))) continue;
        buf_printf(&o, "%s(%llu, %u, '%s', %lld)", n ? ", " : "", (unsigned long long)a->rel[i].off, a->rel[i].type,
                   a->rel[i].sym, (long long)a->rel[i].add);
        n++;
    }
    buf_addc(&o, ']');
    return (char *)o.data;
}

static size_t compare(struct elf *a, struct elf *b, char ***out)
{
    char **p = NULL;
    size_t n = 0;
#define PROBLEM(...) (p = xrealloc(p, (n + 1) * sizeof *p), p[n++] = xasprintf(__VA_ARGS__))
    char **names = NULL;
    size_t nn = 0;
    for (int w = 0; w < 2; w++) {
        struct elf *e = w ? b : a;
        for (size_t i = 0; i < e->nsecs; i++) {
            size_t k;
            for (k = 0; k < nn && strcmp(names[k], e->secs[i].name); k++)
                ;
            if (k == nn) names = xrealloc(names, (nn + 1) * sizeof *names), names[nn++] = e->secs[i].name;
        }
    }
    qsort(names, nn, sizeof *names, cmp_strp);
    for (size_t i = 0; i < nn; i++) {
        struct sec *x = find_sec(a, names[i]), *y = find_sec(b, names[i]);
        if (!x || !y) {
            struct sec *s = x ? x : y;
            if (s->size == 0 && !s->nrel) continue;
            PROBLEM("%s 구역이 한쪽에만 있음 (%s)", names[i], x ? "as" : "das");
            continue;
        }
        if (x->type != y->type) PROBLEM("%s type: as=%u das=%u", names[i], x->type, y->type);
        if (x->flags != y->flags)
            PROBLEM("%s flags: as=%llu das=%llu", names[i], (unsigned long long)x->flags, (unsigned long long)y->flags);
        if (x->size != y->size)
            PROBLEM("%s size: as=%llu das=%llu", names[i], (unsigned long long)x->size, (unsigned long long)y->size);
        if (x->align != y->align)
            PROBLEM("%s align: as=%llu das=%llu", names[i], (unsigned long long)x->align, (unsigned long long)y->align);
        if (x->dlen != y->dlen || (x->dlen && memcmp(x->data, y->data, x->dlen))) {
            size_t m = x->dlen < y->dlen ? x->dlen : y->dlen, k;
            for (k = 0; k < m && x->data[k] == y->data[k]; k++)
                ;
            if (k < m) {
                struct buf hx = {0}, hy = {0};
                buf_reserve(&hx, 0), buf_reserve(&hy, 0);
                for (size_t j = k; j < k + 12 && j < x->dlen; j++) buf_printf(&hx, "%02x", x->data[j]);
                for (size_t j = k; j < k + 12 && j < y->dlen; j++) buf_printf(&hy, "%02x", y->data[j]);
                PROBLEM("%s 바이트가 0x%zx 에서 다름: as=%s das=%s", names[i], k, hx.data, hy.data);
            } else {
                PROBLEM("%s 길이가 다름", names[i]);
            }
        }
        qsort(x->rel, x->nrel, sizeof *x->rel, cmp_rel);
        qsort(y->rel, y->nrel, sizeof *y->rel, cmp_rel);
        bool same = x->nrel == y->nrel;
        for (size_t k = 0; same && k < x->nrel; k++) same = !cmp_rel(&x->rel[k], &y->rel[k]);
        if (!same) {
            char *only = rels_only(x, y), *other = rels_only(y, x);
            PROBLEM("%s 재배치 다름: as만 %s, das만 %s", names[i], only, other);
        }
    }
    char **syms = NULL;
    size_t ns = 0;
    for (int w = 0; w < 2; w++) {
        struct elf *e = w ? b : a;
        for (size_t i = 0; i < e->ndef; i++) {
            size_t k;
            for (k = 0; k < ns && strcmp(syms[k], e->def[i].name); k++)
                ;
            if (k == ns) syms = xrealloc(syms, (ns + 1) * sizeof *syms), syms[ns++] = e->def[i].name;
        }
    }
    qsort(syms, ns, sizeof *syms, cmp_strp);
    for (size_t i = 0; i < ns; i++) {
        struct sym *x = find_sym(a, syms[i]), *y = find_sym(b, syms[i]);
        if (!sym_same(x, y)) {
            char *rx = sym_repr(x), *ry = sym_repr(y);
            PROBLEM("기호 %s: as=%s das=%s", syms[i], rx, ry);
            if (n > 12) break;
        }
    }
#undef PROBLEM
    *out = p;
    return n;
}

/* the first lines of text, each after "\n  " */
static void print_lines(const char *text, int max)
{
    char *c = xstrdup(text), *s = c;
    while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
    rstrip(s);
    int k = 0;
    for (char *line = s, *next; line && k < max; line = next, k++) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        printf("%s%s", k ? "\n  " : "  ", line);
    }
    printf("\n");
    free(c);
}

int main(int argc, char **argv)
{
    tool_name = "dastest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) die("usage: dastest DAS [--cflags FLAGS] [file.s | file.c ...]");
    const char *das = argv[1];
    int first = 2;
    struct argv cflags = {0};
    if (argc > 3 && !strcmp(argv[2], "--cflags")) {
        char *c = xstrdup(argv[3]), *save;
        for (char *t = strtok_r(c, " \t\n", &save); t; t = strtok_r(NULL, " \t\n", &save)) argv_add(&cflags, t);
        first = 4;
    }
    bool verbose = !strcmp(env_or("V", ""), "1");
    char *tmp = make_temp_dir("dastest-");
    struct argv files = {0};
    for (int i = first; i < argc; i++) {
        const char *f = argv[i];
        if (!ends_with(f, ".c")) {
            argv_add(&files, f);
            continue;
        }
        static const char *const opts[] = {"-O0", "-O2", "-Os"};
        for (int o = 0; o < 3; o++) {
            char *flat = xstrdup(f);
            for (char *p = flat; *p; p++)
                if (*p == '/') *p = '_';
            char *out = xasprintf("%s/%s%s.s", tmp, flat, opts[o]);
            struct argv a = {0};
            argv_add(&a, "gcc");
            argv_add(&a, opts[o]);
            argv_add(&a, "-w");
            argv_add(&a, "-S");
            argv_add(&a, "-o");
            argv_add(&a, out);
            argv_add(&a, f);
            for (size_t k = 0; k < cflags.n; k++) argv_add(&a, cflags.v[k]);
            struct buf discard = {0};
            if (run_prog(argv_get(&a), &discard, ERR_MERGE) == 0) argv_add(&files, out);
            buf_free(&discard);
            free(flat), free(out);
        }
    }
    char *oa = xasprintf("%s/a.o", tmp), *ob = xasprintf("%s/b.o", tmp);
    int bad = 0;
    for (size_t i = 0; i < files.n; i++) {
        const char *f = files.v[i];
        struct buf out = {0}, err = {0};
        char *as[] = {"as", "--64", "-o", oa, (char *)f, NULL};
        if (run_prog2(as, &out, &err)) {
            char *e = rstrip(xstrdup((char *)err.data));
            const char *s = e;
            while (*s == ' ' || *s == '\n') s++;
            printf("건너뜀  %s (GNU as 실패: %.*s)\n", f, (int)strcspn(s, "\n"), s);
            continue;
        }
        out.len = err.len = 0;
        char *dd[] = {(char *)das, "-o", ob, (char *)f, NULL};
        if (run_prog2(dd, &out, &err)) {
            bad++;
            printf("실패    %s\n", f);
            print_lines((char *)err.data, 5);
            continue;
        }
        struct elf ea, eb;
        parse_elf(oa, &ea);
        parse_elf(ob, &eb);
        char **probs;
        size_t np = compare(&ea, &eb, &probs);
        if (np) {
            bad++;
            printf("다름    %s\n", f);
            for (size_t k = 0; k < np && k < 8; k++) printf("  %s\n", probs[k]);
        } else if (verbose) {
            printf("같음    %s\n", f);
        }
        free(ea.data), free(eb.data);
    }
    remove_tree(tmp);
    printf("%zu개 중 %d개 다름\n", files.n, bad);
    return bad ? 1 : 0;
}
