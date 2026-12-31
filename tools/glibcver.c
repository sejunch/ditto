/*
 * glibcver: keep what the build host's glibc puts into Ditto's image within
 * what Ditto's root disk has.
 *
 *   glibcver pins MAX LIB...         a header of .symver pins (stdout)
 *   glibcver check MAX FILE...       every glibc version FILE needs <= MAX
 *   glibcver check-cpio MAX CPIO     the same for every ELF file in an image
 *
 * winrun-linux is built with the build machine's compiler against its C
 * library, to run on Ditto's root disk with the glibc there (an Ubuntu's,
 * which mkrootfs took from wherever the root was made).  A newer glibc on
 * the build machine binds each call to the newest version of the function
 * (fmod@GLIBC_2.38, and later ones), which an older glibc refuses to load
 * ("version `GLIBC_2.44' not found").  glibc keeps the older versions of a
 * function it gives a new one, so the program can ask for those instead:
 *
 * pins reads the version tables of the given libraries (the host's
 * libc.so.6 and libm.so.6) and prints, for every function whose current
 * version is newer than MAX but that also has a version at or below MAX,
 * a ".symver NAME,NAME@VERSION" pin to the newest of those.  The header is
 * included into every file of winrun-linux.
 *
 * check reads the versions an ELF program or library needs (its
 * .gnu.version_r) and fails, naming the functions, when one is newer than
 * MAX: a function that only newer glibcs have, or a header that renamed
 * one (C23's __isoc23_strtol), must not be used.  GLIBC_PRIVATE is never
 * allowed and GLIBC_ABI_DT_RELR counts as 2.36.  check-cpio looks at every
 * ELF file in a newc cpio image the same way (musl's programs need no
 * glibc version and pass).
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* "2.2.5" as a comparable number: up to four parts of 0..255 */
static unsigned long ver_num(const char *s)
{
    unsigned long v = 0;
    int parts = 0;
    while (parts < 4) {
        char *e;
        unsigned long p = strtoul(s, &e, 10);
        if (e == s) break;
        v = v << 8 | (p > 255 ? 255 : p);
        parts++;
        if (*e != '.') break;
        s = e + 1;
    }
    while (parts++ < 4) v <<= 8;
    return v;
}

/* The glibc version a version name stands for; 0 for names that are not
 * glibc's, ~0 for GLIBC_PRIVATE (never allowed). */
static unsigned long glibc_ver(const char *name)
{
    if (!strcmp(name, "GLIBC_PRIVATE")) return ~0ul;
    if (!strcmp(name, "GLIBC_ABI_DT_RELR")) return ver_num("2.36");
    if (strncmp(name, "GLIBC_", 6) || name[6] < '0' || name[6] > '9') return 0;
    return ver_num(name + 6);
}

/* ---- an ELF file in memory ---- */

struct elf {
    const uint8_t *b;
    size_t n;
    const Elf64_Shdr *sh;
    int nsh;
};

static bool elf_open(struct elf *e, const uint8_t *b, size_t n)
{
    const Elf64_Ehdr *h = (const Elf64_Ehdr *)b;
    if (n < sizeof *h || memcmp(h->e_ident, ELFMAG, SELFMAG)) return false;
    if (h->e_ident[EI_CLASS] != ELFCLASS64 || h->e_ident[EI_DATA] != ELFDATA2LSB) return false;
    if (!h->e_shoff || h->e_shentsize != sizeof(Elf64_Shdr) ||
        h->e_shoff + (uint64_t)h->e_shnum * sizeof(Elf64_Shdr) > n)
        return false;
    e->b = b;
    e->n = n;
    e->sh = (const Elf64_Shdr *)(b + h->e_shoff);
    e->nsh = h->e_shnum;
    return true;
}

static const Elf64_Shdr *elf_section(const struct elf *e, uint32_t type)
{
    for (int i = 0; i < e->nsh; i++)
        if (e->sh[i].sh_type == type && e->sh[i].sh_offset + e->sh[i].sh_size <= e->n) return &e->sh[i];
    return NULL;
}

static const void *elf_at(const struct elf *e, const Elf64_Shdr *s, uint64_t off, size_t len)
{
    if (!s || off + len > s->sh_size) return NULL;
    return e->b + s->sh_offset + off;
}

/* A string of the string table that section s links to. */
static const char *elf_str(const struct elf *e, const Elf64_Shdr *s, uint32_t off)
{
    if (!s || s->sh_link >= (uint32_t)e->nsh) return "";
    const Elf64_Shdr *t = &e->sh[s->sh_link];
    if (off >= t->sh_size || t->sh_offset + t->sh_size > e->n) return "";
    const char *p = (const char *)e->b + t->sh_offset + off;
    if (!memchr(p, 0, t->sh_size - off)) return "";
    return p;
}

/* ---- pins ---- */

#define MAXV 64

struct fn {
    char *name;
    int def;                        /* the default version (index into vers), -1 none */
    int nv, v[MAXV / 4];            /* every version it has */
};

static struct fn *fns;
static size_t nfns, capfns;
static char *vers[1024];            /* version names seen, by index */
static int nvers;

static int ver_index(const char *name)
{
    for (int i = 0; i < nvers; i++)
        if (!strcmp(vers[i], name)) return i;
    if (nvers == (int)(sizeof vers / sizeof vers[0])) die("glibcver: too many versions");
    vers[nvers] = xstrdup(name);
    return nvers++;
}

static struct fn *fn_get(const char *name)
{
    for (size_t i = 0; i < nfns; i++)
        if (!strcmp(fns[i].name, name)) return &fns[i];
    if (nfns == capfns) {
        capfns = capfns ? capfns * 2 : 1024;
        fns = xrealloc(fns, capfns * sizeof *fns);
    }
    fns[nfns] = (struct fn){ xstrdup(name), -1, 0, {0} };
    return &fns[nfns++];
}

/* The functions a library defines, with their versions. */
static void read_library(const char *path)
{
    size_t n;
    uint8_t *b = try_read_file(path, &n);
    struct elf e;
    if (!b || !elf_open(&e, b, n)) {
        fprintf(stderr, "glibcver: %s: not a library that can be read; no pins from it\n", path);
        free(b);
        return;
    }
    const Elf64_Shdr *dynsym = elf_section(&e, SHT_DYNSYM), *versym = elf_section(&e, SHT_GNU_versym),
                     *verdef = elf_section(&e, SHT_GNU_verdef);
    if (!dynsym || !versym || !verdef) { free(b); return; }
    /* verdef: index -> name */
    const char *defname[1024] = {0};
    uint64_t off = 0;
    for (uint32_t k = 0; k < verdef->sh_info; k++) {
        const Elf64_Verdef *d = elf_at(&e, verdef, off, sizeof *d);
        if (!d) break;
        const Elf64_Verdaux *a = elf_at(&e, verdef, off + d->vd_aux, sizeof *a);
        if (a && d->vd_ndx < 1024) defname[d->vd_ndx] = elf_str(&e, verdef, a->vda_name);
        if (!d->vd_next) break;
        off += d->vd_next;
    }
    size_t nsym = dynsym->sh_size / sizeof(Elf64_Sym);
    for (size_t i = 1; i < nsym; i++) {
        const Elf64_Sym *s = elf_at(&e, dynsym, i * sizeof *s, sizeof *s);
        const Elf64_Half *vs = elf_at(&e, versym, i * sizeof *vs, sizeof *vs);
        if (!s || !vs || s->st_shndx == SHN_UNDEF) continue;
        int t = ELF64_ST_TYPE(s->st_info);
        if (t != STT_FUNC && t != STT_OBJECT && t != STT_GNU_IFUNC) continue;
        unsigned idx = *vs & 0x7fff;
        if (idx < 2 || idx >= 1024 || !defname[idx]) continue;
        const char *name = elf_str(&e, dynsym, s->st_name);
        if (!*name) continue;
        struct fn *f = fn_get(name);
        int vi = ver_index(defname[idx]);
        bool have = false;
        for (int j = 0; j < f->nv; j++) have |= f->v[j] == vi;
        if (!have && f->nv < (int)(sizeof f->v / sizeof f->v[0])) f->v[f->nv++] = vi;
        if (!(*vs & 0x8000)) f->def = vi;
    }
    free(b);
}

static int by_name(const void *a, const void *b)
{
    return strcmp(((const struct fn *)a)->name, ((const struct fn *)b)->name);
}

static int pins(const char *max, char **libs, int nlibs)
{
    unsigned long lim = ver_num(max);
    for (int i = 0; i < nlibs; i++) read_library(libs[i]);
    qsort(fns, nfns, sizeof *fns, by_name);
    printf("/* Made by glibcver pins %s: calls bound to glibc %s or older (see tools/glibcver.c). */\n",
           max, max);
    int n = 0;   /* pins made */
    for (size_t i = 0; i < nfns; i++) {
        struct fn *f = &fns[i];
        if (f->def < 0) continue;
        unsigned long d = glibc_ver(vers[f->def]);
        if (!d || d <= lim) continue;
        int best = -1;
        unsigned long bv = 0;
        for (int j = 0; j < f->nv; j++) {
            unsigned long v = glibc_ver(vers[f->v[j]]);
            if (v && v <= lim && v > bv) { bv = v; best = f->v[j]; }
        }
        if (best < 0) continue;     /* new in a later glibc: check will say if it is used */
        printf("__asm__(\".symver %s,%s@%s\");\n", f->name, f->name, vers[best]);
        n++;
    }
    return 0;
}

/* ---- check ---- */

/* What one ELF file needs beyond max; prints it and returns how many. */
static int check_elf(const char *what, const uint8_t *b, size_t n, unsigned long lim, const char *max)
{
    struct elf e;
    if (!elf_open(&e, b, n)) return 0;
    const Elf64_Shdr *verneed = elf_section(&e, SHT_GNU_verneed), *versym = elf_section(&e, SHT_GNU_versym),
                     *dynsym = elf_section(&e, SHT_DYNSYM);
    if (!verneed) return 0;
    int bad = 0;
    uint64_t off = 0;
    for (uint32_t k = 0; k < verneed->sh_info; k++) {
        const Elf64_Verneed *vn = elf_at(&e, verneed, off, sizeof *vn);
        if (!vn) break;
        uint64_t aoff = off + vn->vn_aux;
        for (uint32_t j = 0; j < vn->vn_cnt; j++) {
            const Elf64_Vernaux *a = elf_at(&e, verneed, aoff, sizeof *a);
            if (!a) break;
            const char *vname = elf_str(&e, verneed, a->vna_name);
            unsigned long v = glibc_ver(vname);
            if (v > lim) {
                bad++;
                fprintf(stderr, "glibcver: %s needs %s (from %s)", what, vname, elf_str(&e, verneed, vn->vn_file));
                const char *sep = ":";
                size_t nsym = dynsym && versym ? dynsym->sh_size / sizeof(Elf64_Sym) : 0;
                for (size_t i = 1; i < nsym; i++) {
                    const Elf64_Sym *s = elf_at(&e, dynsym, i * sizeof *s, sizeof *s);
                    const Elf64_Half *vs = elf_at(&e, versym, i * sizeof *vs, sizeof *vs);
                    if (s && vs && (*vs & 0x7fff) == a->vna_other) {
                        fprintf(stderr, "%s %s", sep, elf_str(&e, dynsym, s->st_name));
                        sep = ",";
                    }
                }
                fprintf(stderr, "\n");
            }
            if (!a->vna_next) break;
            aoff += a->vna_next;
        }
        if (!vn->vn_next) break;
        off += vn->vn_next;
    }
    if (bad)
        fprintf(stderr, "glibcver: %s would not start on a root with glibc %s (what Ditto's root may have)\n",
                what, max);
    return bad;
}

static unsigned long hex8(const uint8_t *p)
{
    unsigned long v = 0;
    for (int i = 0; i < 8; i++) {
        int c = p[i], d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return ~0ul;
        v = v << 4 | (unsigned long)d;
    }
    return v;
}

/* Every regular ELF file in a newc cpio. */
static int check_cpio(const char *path, unsigned long lim, const char *max)
{
    size_t n;
    uint8_t *b = read_file(path, &n);
    size_t off = 0;
    int bad = 0, elves = 0;
    while (off + 110 <= n) {
        const uint8_t *h = b + off;
        if (memcmp(h, "070701", 6) && memcmp(h, "070702", 6)) die("glibcver: %s: not a newc cpio at %zu", path, off);
        unsigned long mode = hex8(h + 14), size = hex8(h + 54), namesize = hex8(h + 94);
        if (mode == ~0ul || size == ~0ul || namesize == ~0ul) die("glibcver: %s: a bad header at %zu", path, off);
        size_t name = off + 110, data = (name + namesize + 3) & ~(size_t)3;
        if (data > n || data + size > n) die("glibcver: %s: cut short", path);
        char *fname = xstrndup((const char *)b + name, namesize ? namesize - 1 : 0);
        if (!strcmp(fname, "TRAILER!!!")) { free(fname); break; }
        if ((mode & 0170000) == 0100000 && size >= 4 && !memcmp(b + data, ELFMAG, SELFMAG)) {
            elves++;
            bad += check_elf(fname, b + data, size, lim, max);
        }
        free(fname);
        off = (data + size + 3) & ~(size_t)3;
    }
    free(b);
    if (!bad) printf("glibcver: %s: %d ELF files, none needs a glibc newer than %s\n", path, elves, max);
    return bad;
}

int main(int argc, char **argv)
{
    tool_name = "glibcver";
    bool known = argc >= 3 && (!strcmp(argv[1], "pins") || !strcmp(argv[1], "check") || !strcmp(argv[1], "check-cpio"));
    if (!known || (strcmp(argv[1], "pins") && argc < 4)) {
        fprintf(stderr, "usage: glibcver pins MAX LIB... | check MAX FILE... | check-cpio MAX CPIO\n");
        return 2;
    }
    const char *max = argv[2];
    if (!ver_num(max)) die("glibcver: %s: not a version", max);
    if (!strcmp(argv[1], "pins")) return pins(max, argv + 3, argc - 3);
    unsigned long lim = ver_num(max);
    int bad = 0;
    if (!strcmp(argv[1], "check-cpio")) bad = check_cpio(argv[3], lim, max);
    else
        for (int i = 3; i < argc; i++) {
            size_t n;
            uint8_t *b = read_file(argv[i], &n);
            bad += check_elf(argv[i], b, n, lim, max);
            free(b);
        }
    return bad ? 1 : 0;
}
