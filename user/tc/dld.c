/*
 * dld: the Ditto linker.
 *
 * Links x86-64 ELF relocatable objects and ar archives into a static
 * executable, so that programs can be built inside Ditto (das turns
 * assembly into objects, dld links them with the C library).
 *
 *     dld [-o out] [-e entry] [-L dir] [-lname] [--no-symbols] file.o lib.a ...
 *
 * What it does:
 *   - takes objects in order and pulls archive members in as long as they
 *     define a symbol something still needs (archives are searched as one
 *     group, so their order does not matter); weak references do not pull
 *     members in and resolve to 0 when nothing defines them;
 *   - lays out .init, .text and .fini; .rodata; then .tdata/.tbss (the
 *     thread-local template), .init_array, .fini_array, .data, the GOT
 *     and .bss in three page-aligned segments at 0x400000 (or -Ttext-segment=);
 *   - applies the relocations compilers and assemblers produce for
 *     non-PIC code, including GOT-relative ones (the GOT is filled at link
 *     time, so the program needs no dynamic loader) and the local- and
 *     initial-exec TLS models;
 *   - defines the symbols the C library expects of a linker:
 *     __init_array_start, _end, _GLOBAL_OFFSET_TABLE_ and so on;
 *   - writes a symbol table, so that ditto-rr and other tools can name
 *     functions in the result.
 *
 * SPDX-License-Identifier: MIT
 */
#include <elf.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef R_X86_64_GOTPCRELX
#define R_X86_64_GOTPCRELX 41
#endif
#ifndef R_X86_64_REX_GOTPCRELX
#define R_X86_64_REX_GOTPCRELX 42
#endif

static int nerrors;
static int keep_debug = 1;

static void fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "dld: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static void error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "dld: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    if (++nerrors > 50) fatal("오류가 너무 많아 멈춤");
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) fatal("메모리 부족");
    return p;
}

static void *xcalloc(size_t n, size_t m)
{
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) fatal("메모리 부족");
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) fatal("메모리 부족");
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

#define GROW(arr, n, cap) do { \
    if ((n) >= (cap)) { (cap) = (cap) ? (cap) * 2 : 16; (arr) = xrealloc((arr), (cap) * sizeof *(arr)); } \
} while (0)

static uint64_t align_up(uint64_t v, uint64_t a)
{
    if (a <= 1) return v;
    return (v + a - 1) & ~(a - 1);
}

/* ---------------------------------------------------------------- */
/* reading files                                                     */

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) fatal("%s: 열 수 없음: %s", path, strerror(errno));
    struct stat st;
    if (fstat(fileno(f), &st)) fatal("%s: %s", path, strerror(errno));
    uint8_t *b = xmalloc((size_t)st.st_size + 1);
    if (st.st_size && fread(b, 1, (size_t)st.st_size, f) != (size_t)st.st_size)
        fatal("%s: 읽을 수 없음", path);
    fclose(f);
    *size = (size_t)st.st_size;
    return b;
}

/* ---------------------------------------------------------------- */
/* output sections                                                   */

enum {
    OS_INIT, OS_TEXT, OS_FINI, OS_RODATA, OS_TDATA, OS_TBSS, OS_INITARR, OS_FINIARR,
    OS_DATA, OS_GOT, OS_BSS, NOS
};

#define MAXOS (NOS + 32)      /* the rest: debugging sections, kept unloaded */

static const char *os_names[MAXOS] = {
    ".init", ".text", ".fini", ".rodata", ".tdata", ".tbss", ".init_array", ".fini_array",
    ".data", ".got", ".bss",
};

typedef struct Obj Obj;

typedef struct {
    Obj *obj;
    int shndx;
    uint64_t off;       /* offset in the output section */
    uint64_t size, align;
} Isec;

typedef struct {
    Isec **in;
    int nin, capin;
    uint64_t size, align;
    uint64_t addr, offset;
    int elf_index;
} Osec;

static Osec osec[MAXOS];
static int nosec = NOS;

/* DWARF sections (.debug_info, .debug_line ...) of all objects are joined
 * one after another, so the debugger can still find lines and variables. */
static int debug_osec(const char *name)
{
    for (int s = NOS; s < nosec; s++)
        if (!strcmp(os_names[s], name)) return s;
    if (nosec == MAXOS) fatal("디버깅 구역 종류가 너무 많음");
    os_names[nosec] = xstrdup(name);
    return nosec++;
}

/* ---------------------------------------------------------------- */
/* objects and symbols                                               */

struct Obj {
    char *name;
    uint8_t *data;
    size_t size;
    Elf64_Shdr *sh;
    int nsh;
    const char *shstr;
    Elf64_Sym *syms;
    int nsyms;
    const char *strtab;
    int *gsym;          /* per symbol: global symbol index, or -1 */
    Isec **isec;        /* per section: placement, or NULL if discarded */
    int order;          /* position on the command line, for layout */
    int seq;
};

static Obj **objs;
static int nobjs, capobjs;

enum { D_UNDEF, D_DEF, D_COMMON, D_LINKER };

typedef struct {
    char *name;
    int def;            /* D_* */
    int weak_def;       /* defined weak */
    int strong_ref;     /* referenced by a non-weak undefined symbol */
    Obj *obj;           /* defining object */
    int sym;            /* index in it */
    uint64_t common_size, common_align;
    uint64_t addr;
    uint64_t size;
    int type;
    int got, got_tp;    /* GOT slots (address / TLS offset), or -1 */
    unsigned next;
} Gsym;

static Gsym *gsyms;
static int ngsyms, capgsyms;
#define GHASH 16384
static int ghash[GHASH];

static unsigned hash_str(const char *s)
{
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h;
}

static int gsym_find(const char *name)
{
    for (int i = ghash[hash_str(name) % GHASH]; i; i = (int)gsyms[i].next)
        if (!strcmp(gsyms[i].name, name)) return i;
    return 0;
}

static int gsym_get(const char *name)
{
    int i = gsym_find(name);
    if (i) return i;
    GROW(gsyms, ngsyms, capgsyms);
    i = ngsyms++;
    memset(&gsyms[i], 0, sizeof gsyms[i]);
    gsyms[i].name = xstrdup(name);
    gsyms[i].got = gsyms[i].got_tp = -1;
    unsigned h = hash_str(name) % GHASH;
    gsyms[i].next = (unsigned)ghash[h];
    ghash[h] = i;
    return i;
}

static const char *sym_name(Obj *o, int i)
{
    return o->strtab + o->syms[i].st_name;
}

static const char *sec_name(Obj *o, int i)
{
    return o->shstr + o->sh[i].sh_name;
}

static int load_seq;

static Obj *parse_object(const char *name, uint8_t *data, size_t size, int order)
{
    Elf64_Ehdr *eh = (Elf64_Ehdr *)data;
    if (size < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64)
        fatal("%s: ELF64 목적 파일이 아님", name);
    if (eh->e_type != ET_REL) fatal("%s: 재배치 가능한 목적 파일(.o)이 아님", name);
    if (eh->e_machine != EM_X86_64) fatal("%s: x86-64 파일이 아님", name);
    if (eh->e_shoff + (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr) > size) fatal("%s: 잘린 파일", name);
    Obj *o = xcalloc(1, sizeof *o);
    o->name = xstrdup(name);
    o->data = data;
    o->size = size;
    o->sh = (Elf64_Shdr *)(data + eh->e_shoff);
    o->nsh = eh->e_shnum;
    o->shstr = (const char *)data + o->sh[eh->e_shstrndx].sh_offset;
    o->order = order;
    o->seq = load_seq++;
    o->isec = xcalloc((size_t)o->nsh, sizeof *o->isec);
    for (int i = 0; i < o->nsh; i++) {
        if (o->sh[i].sh_type != SHT_SYMTAB) continue;
        o->syms = (Elf64_Sym *)(data + o->sh[i].sh_offset);
        o->nsyms = (int)(o->sh[i].sh_size / sizeof(Elf64_Sym));
        o->strtab = (const char *)data + o->sh[o->sh[i].sh_link].sh_offset;
    }
    o->gsym = xmalloc(sizeof(int) * (size_t)(o->nsyms ? o->nsyms : 1));
    return o;
}

/* Which output section an input section goes to, or -1 to drop it. */
static int classify(Obj *o, int i)
{
    Elf64_Shdr *s = &o->sh[i];
    const char *n = sec_name(o, i);
    if (!(s->sh_flags & SHF_ALLOC)) {
        if (keep_debug && !strncmp(n, ".debug_", 7) && s->sh_type == SHT_PROGBITS) return debug_osec(n);
        return -1;
    }
    if (s->sh_type == 0x70000001 /* SHT_X86_64_UNWIND */ || !strcmp(n, ".eh_frame") || !strncmp(n, ".note", 5)) return -1;
    if (s->sh_type == SHT_GROUP) return -1;
    if (s->sh_type == SHT_INIT_ARRAY || !strncmp(n, ".init_array", 11) || !strncmp(n, ".ctors", 6))
        return OS_INITARR;
    if (s->sh_type == SHT_FINI_ARRAY || !strncmp(n, ".fini_array", 11) || !strncmp(n, ".dtors", 6))
        return OS_FINIARR;
    if (s->sh_type == SHT_PREINIT_ARRAY) return OS_INITARR;
    if (!strcmp(n, ".init")) return OS_INIT;
    if (!strcmp(n, ".fini")) return OS_FINI;
    if (s->sh_flags & SHF_TLS) return s->sh_type == SHT_NOBITS ? OS_TBSS : OS_TDATA;
    if (s->sh_flags & SHF_EXECINSTR) return OS_TEXT;
    if (s->sh_type == SHT_NOBITS) return OS_BSS;
    if (s->sh_flags & SHF_WRITE) return OS_DATA;
    return OS_RODATA;
}

static void add_symbols(Obj *o)
{
    for (int i = 0; i < o->nsyms; i++) {
        Elf64_Sym *s = &o->syms[i];
        int bind = ELF64_ST_BIND(s->st_info);
        o->gsym[i] = -1;
        if (i == 0 || bind == STB_LOCAL) continue;
        const char *name = sym_name(o, i);
        int g = gsym_get(name);
        o->gsym[i] = g;
        Gsym *G = &gsyms[g];
        if (s->st_shndx == SHN_UNDEF) {
            if (bind != STB_WEAK) G->strong_ref = 1;
            continue;
        }
        if (s->st_shndx == SHN_COMMON) {
            if (G->def == D_DEF) continue;
            G->def = D_COMMON;
            if (s->st_size > G->common_size) G->common_size = s->st_size;
            if (s->st_value > G->common_align) G->common_align = s->st_value;
            G->obj = o;
            G->sym = i;
            G->type = STT_OBJECT;
            continue;
        }
        int weak = bind == STB_WEAK;
        if (G->def == D_DEF) {
            if (weak || G->weak_def == 0) {
                if (!weak && !G->weak_def)
                    error("'%s' 가 두 번 정의됨: %s, %s", name, G->obj->name, o->name);
                continue;
            }
        }
        G->def = D_DEF;
        G->weak_def = weak;
        G->obj = o;
        G->sym = i;
        G->size = s->st_size;
        G->type = ELF64_ST_TYPE(s->st_info);
    }
}

static void add_object(Obj *o)
{
    GROW(objs, nobjs, capobjs);
    objs[nobjs++] = o;
    add_symbols(o);
}

/* ---------------------------------------------------------------- */
/* archives                                                          */

typedef struct {
    char *name;
    uint8_t *data;
    size_t size;
    int order;
    int nsyms;
    char **symnames;
    uint32_t *symoff;   /* member header offsets */
    uint32_t *loaded;   /* member offsets already loaded */
    int nloaded, caploaded;
    const char *longnames;
    size_t longnames_size;
} Archive;

static Archive *archives;
static int narchives, caparchives;

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* An archive without a symbol index (no ranlib, or an empty one):
 * make the index from the members' own symbol tables. */
static void index_archive(Archive *a)
{
    int cap = 0;
    size_t pos = 8;
    while (pos + 60 <= a->size) {
        const char *h = (const char *)a->data + pos;
        size_t msize = (size_t)strtoul(h + 48, NULL, 10);
        const uint8_t *body = a->data + pos + 60;
        if (h[0] == '/' && h[1] == '/') {
            a->longnames = (const char *)body;
            a->longnames_size = msize;
        } else if (h[0] != '/' && msize >= sizeof(Elf64_Ehdr) && !memcmp(body, ELFMAG, SELFMAG)) {
            const Elf64_Ehdr *eh = (const Elf64_Ehdr *)body;
            const Elf64_Shdr *sh = (const Elf64_Shdr *)(body + eh->e_shoff);
            for (int i = 0; i < eh->e_shnum; i++) {
                if (sh[i].sh_type != SHT_SYMTAB) continue;
                const Elf64_Sym *sy = (const Elf64_Sym *)(body + sh[i].sh_offset);
                const char *str = (const char *)body + sh[sh[i].sh_link].sh_offset;
                int n = (int)(sh[i].sh_size / sizeof *sy);
                for (int k = 1; k < n; k++) {
                    if (ELF64_ST_BIND(sy[k].st_info) == STB_LOCAL || sy[k].st_shndx == SHN_UNDEF) continue;
                    if (a->nsyms >= cap) {
                        cap = cap ? cap * 2 : 64;
                        a->symnames = xrealloc(a->symnames, sizeof(char *) * (size_t)cap);
                        a->symoff = xrealloc(a->symoff, sizeof(uint32_t) * (size_t)cap);
                    }
                    a->symnames[a->nsyms] = (char *)str + sy[k].st_name;
                    a->symoff[a->nsyms++] = (uint32_t)pos;
                }
            }
        }
        pos += 60 + msize + (msize & 1);
    }
}

static void open_archive(const char *path, int order)
{
    GROW(archives, narchives, caparchives);
    Archive *a = &archives[narchives++];
    memset(a, 0, sizeof *a);
    a->name = xstrdup(path);
    a->data = read_file(path, &a->size);
    a->order = order;
    size_t pos = 8;
    while (pos + 60 <= a->size) {
        const char *h = (const char *)a->data + pos;
        size_t msize = (size_t)strtoul(h + 48, NULL, 10);
        const uint8_t *body = a->data + pos + 60;
        if (h[0] == '/' && h[1] == ' ') {           /* symbol index */
            uint32_t n = be32(body);
            a->nsyms = (int)n;
            a->symnames = xmalloc(sizeof(char *) * n);
            a->symoff = xmalloc(sizeof(uint32_t) * n);
            const char *names = (const char *)body + 4 + 4 * n;
            for (uint32_t k = 0; k < n; k++) {
                a->symoff[k] = be32(body + 4 + 4 * k);
                a->symnames[k] = (char *)names;
                names += strlen(names) + 1;
            }
        } else if (h[0] == '/' && h[1] == '/') {    /* long member names */
            a->longnames = (const char *)body;
            a->longnames_size = msize;
        }
        pos += 60 + msize + (msize & 1);
    }
    if (!a->symnames) index_archive(a);
}

static void member_name(Archive *a, const char *h, char *out, size_t n)
{
    size_t k = 0;
    if (h[0] == '/' && a->longnames) {
        size_t off = (size_t)strtoul(h + 1, NULL, 10);
        const char *s = a->longnames + off;
        while (off + k < a->longnames_size && s[k] != '/' && s[k] != '\n' && k + 1 < n) { out[k] = s[k]; k++; }
    } else {
        while (k < 16 && h[k] != '/' && h[k] != ' ' && k + 1 < n) { out[k] = h[k]; k++; }
    }
    out[k] = 0;
}

static int load_member(Archive *a, uint32_t off)
{
    for (int i = 0; i < a->nloaded; i++)
        if (a->loaded[i] == off) return 0;
    GROW(a->loaded, a->nloaded, a->caploaded);
    a->loaded[a->nloaded++] = off;
    const char *h = (const char *)a->data + off;
    size_t msize = (size_t)strtoul(h + 48, NULL, 10);
    char mname[256], full[600];
    member_name(a, h, mname, sizeof mname);
    snprintf(full, sizeof full, "%s(%s)", a->name, mname);
    add_object(parse_object(full, a->data + off + 60, msize, a->order));
    return 1;
}

/* Pull in members until nothing more is needed. */
static void resolve_archives(void)
{
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int ai = 0; ai < narchives; ai++) {
            Archive *a = &archives[ai];
            for (int k = 0; k < a->nsyms; k++) {
                int g = gsym_find(a->symnames[k]);
                if (!g) continue;
                Gsym *G = &gsyms[g];
                if (G->def != D_UNDEF || !G->strong_ref) continue;
                if (load_member(a, a->symoff[k])) changed = 1;
            }
        }
    }
}

/* ---------------------------------------------------------------- */
/* layout                                                            */

static void place(int os, Obj *o, int shndx, uint64_t size, uint64_t align)
{
    Osec *s = &osec[os];
    Isec *in = xcalloc(1, sizeof *in);
    in->obj = o;
    in->shndx = shndx;
    in->size = size;
    in->align = align ? align : 1;
    GROW(s->in, s->nin, s->capin);
    s->in[s->nin++] = in;
    if (o) o->isec[shndx] = in;
}

static int obj_cmp(const void *a, const void *b)
{
    const Obj *x = *(Obj *const *)a, *y = *(Obj *const *)b;
    if (x->order != y->order) return x->order - y->order;
    return x->seq - y->seq;
}

typedef struct { int kind; int gsym; Obj *obj; int sym; } GotEnt;   /* kind 0: address, 1: TLS offset */
static GotEnt *got;
static int ngot, capgot;

static int got_slot(int kind, Obj *o, int sym)
{
    int g = o->gsym[sym];
    if (g >= 0) {
        int *slot = kind ? &gsyms[g].got_tp : &gsyms[g].got;
        if (*slot < 0) {
            GROW(got, ngot, capgot);
            got[ngot] = (GotEnt){ kind, g, NULL, 0 };
            *slot = ngot++;
        }
        return *slot;
    }
    for (int i = 0; i < ngot; i++)
        if (got[i].kind == kind && got[i].obj == o && got[i].sym == sym) return i;
    GROW(got, ngot, capgot);
    got[ngot] = (GotEnt){ kind, -1, o, sym };
    return ngot++;
}

static int needs_got(uint32_t type, int *kind)
{
    switch (type) {
    case R_X86_64_GOTPCREL: case R_X86_64_GOTPCRELX: case R_X86_64_REX_GOTPCRELX:
    case R_X86_64_GOT32: case R_X86_64_GOT64: case R_X86_64_GOTPCREL64:
        *kind = 0;
        return 1;
    case R_X86_64_GOTTPOFF:
        *kind = 1;
        return 1;
    }
    return 0;
}

/* where the program goes: 0x400000 unless -Ttext-segment says otherwise
 * (winrun moves itself up there, to leave 0x400000 to the Windows
 * programs that must load at it) */
static uint64_t BASE = 0x400000ULL;
#define PAGE 0x1000ULL

static uint64_t tls_start, tls_memsz, tls_align, tls_end;
static uint64_t seg_off[3], seg_addr[3], seg_filesz[3], seg_memsz[3];
static uint64_t hdr_size, file_end;
static int nphdr;

static void layout(void)
{
    qsort(objs, (size_t)nobjs, sizeof *objs, obj_cmp);
    for (int k = 0; k < nobjs; k++) {
        Obj *o = objs[k];
        for (int i = 1; i < o->nsh; i++) {
            int os = classify(o, i);
            if (os < 0) continue;
            place(os, o, i, o->sh[i].sh_size, o->sh[i].sh_addralign);
        }
    }
    /* Commons go to .bss. */
    for (int g = 1; g < ngsyms; g++) {
        Gsym *G = &gsyms[g];
        if (G->def != D_COMMON) continue;
        place(OS_BSS, NULL, 0, G->common_size, G->common_align);
        Osec *b = &osec[OS_BSS];
        G->obj = NULL;
        G->sym = b->nin - 1;        /* index of its Isec in .bss */
    }
    /* GOT slots. */
    for (int k = 0; k < nobjs; k++) {
        Obj *o = objs[k];
        for (int i = 1; i < o->nsh; i++) {
            if (o->sh[i].sh_type != SHT_RELA || !o->isec[o->sh[i].sh_info]) continue;
            Elf64_Rela *r = (Elf64_Rela *)(o->data + o->sh[i].sh_offset);
            int n = (int)(o->sh[i].sh_size / sizeof *r);
            for (int j = 0; j < n; j++) {
                int kind;
                if (needs_got((uint32_t)ELF64_R_TYPE(r[j].r_info), &kind))
                    got_slot(kind, o, (int)ELF64_R_SYM(r[j].r_info));
            }
        }
    }
    place(OS_GOT, NULL, 0, (uint64_t)ngot * 8, 8);

    /* Sizes and offsets within each output section. */
    for (int s = 0; s < nosec; s++) {
        Osec *O = &osec[s];
        uint64_t off = 0;
        O->align = 1;
        for (int i = 0; i < O->nin; i++) {
            Isec *in = O->in[i];
            off = align_up(off, in->align);
            in->off = off;
            off += in->size;
            if (in->align > O->align) O->align = in->align;
        }
        O->size = off;
    }

    /* Segments: R (headers, .rodata), RX (.init .text .fini), RW (the rest). */
    nphdr = 3 + 1 + (osec[OS_TDATA].size || osec[OS_TBSS].size ? 1 : 0);
    hdr_size = sizeof(Elf64_Ehdr) + (uint64_t)nphdr * sizeof(Elf64_Phdr);
    uint64_t off = hdr_size;
    seg_off[0] = 0;
    off = align_up(off, osec[OS_RODATA].align);
    osec[OS_RODATA].offset = off;
    off += osec[OS_RODATA].size;
    seg_filesz[0] = seg_memsz[0] = off;

    off = align_up(off, PAGE);
    seg_off[1] = off;
    static const int text_order[] = { OS_INIT, OS_TEXT, OS_FINI };
    for (int i = 0; i < 3; i++) {
        Osec *O = &osec[text_order[i]];
        off = align_up(off, O->align);
        O->offset = off;
        off += O->size;
    }
    seg_filesz[1] = seg_memsz[1] = off - seg_off[1];

    off = align_up(off, PAGE);
    seg_off[2] = off;
    Osec *td = &osec[OS_TDATA], *tb = &osec[OS_TBSS];
    tls_align = td->align > tb->align ? td->align : tb->align;
    off = align_up(off, tls_align);
    td->offset = off;
    off += td->size;
    uint64_t tbss_off = align_up(off, tb->align);
    tb->offset = tbss_off;                      /* addresses only: no file bytes, no memory */
    tls_start = BASE + td->offset;
    tls_memsz = tbss_off + tb->size - td->offset;
    tls_end = align_up(tls_start + tls_memsz, tls_align);
    static const int data_order[] = { OS_INITARR, OS_FINIARR, OS_DATA, OS_GOT };
    for (int i = 0; i < 4; i++) {
        Osec *O = &osec[data_order[i]];
        off = align_up(off, O->align);
        O->offset = off;
        off += O->size;
    }
    seg_filesz[2] = off - seg_off[2];
    off = align_up(off, osec[OS_BSS].align);
    osec[OS_BSS].offset = off;
    seg_memsz[2] = off + osec[OS_BSS].size - seg_off[2];
    for (int s = 0; s < NOS; s++) osec[s].addr = BASE + osec[s].offset;
    /* Debugging sections follow the loaded part of the file, at address 0. */
    off = seg_off[2] + seg_filesz[2];
    for (int s = NOS; s < nosec; s++) {
        off = align_up(off, osec[s].align);
        osec[s].offset = off;
        osec[s].addr = 0;
        off += osec[s].size;
    }
    file_end = off;
    for (int i = 0; i < 3; i++) seg_addr[i] = BASE + seg_off[i];
}

/* ---------------------------------------------------------------- */
/* symbol values                                                     */

static uint64_t isec_addr(Isec *in, int os)
{
    return osec[os].addr + in->off;
}

static int isec_os(Obj *o, int shndx)
{
    Isec *in = o->isec[shndx];
    if (!in) return -1;
    for (int s = 0; s < nosec; s++)
        for (int i = 0; i < osec[s].nin; i++)
            if (osec[s].in[i] == in) return s;
    return -1;
}

/* Output section of each Isec, cached. */
static int *isec_os_cache;

static void define_linker_symbols(void)
{
    struct { const char *name; uint64_t addr; } defs[] = {
        { "_GLOBAL_OFFSET_TABLE_", osec[OS_GOT].addr },
        { "__init_array_start", osec[OS_INITARR].addr },
        { "__init_array_end", osec[OS_INITARR].addr + osec[OS_INITARR].size },
        { "__fini_array_start", osec[OS_FINIARR].addr },
        { "__fini_array_end", osec[OS_FINIARR].addr + osec[OS_FINIARR].size },
        { "__preinit_array_start", osec[OS_INITARR].addr },
        { "__preinit_array_end", osec[OS_INITARR].addr },
        { "__bss_start", osec[OS_BSS].addr },
        { "_edata", seg_addr[2] + seg_filesz[2] },
        { "edata", seg_addr[2] + seg_filesz[2] },
        { "_end", seg_addr[2] + seg_memsz[2] },
        { "end", seg_addr[2] + seg_memsz[2] },
        { "_etext", seg_addr[1] + seg_filesz[1] },
        { "etext", seg_addr[1] + seg_filesz[1] },
        { "__etext", seg_addr[1] + seg_filesz[1] },
        { "__ehdr_start", BASE },
        { "__executable_start", BASE },
    };
    for (size_t i = 0; i < sizeof defs / sizeof defs[0]; i++) {
        int g = gsym_find(defs[i].name);
        if (!g || gsyms[g].def == D_DEF) continue;
        gsyms[g].def = D_LINKER;
        gsyms[g].addr = defs[i].addr;
    }
}

static int is_tls_sym(Obj *o, int sym)
{
    int g = o->gsym[sym];
    if (g >= 0) {
        Gsym *G = &gsyms[g];
        return G->def == D_DEF && G->type == STT_TLS;
    }
    return ELF64_ST_TYPE(o->syms[sym].st_info) == STT_TLS;
}

static void compute_global_addrs(void)
{
    for (int g = 1; g < ngsyms; g++) {
        Gsym *G = &gsyms[g];
        if (G->def == D_COMMON) {
            G->addr = osec[OS_BSS].addr + osec[OS_BSS].in[G->sym]->off;
        } else if (G->def == D_DEF) {
            Elf64_Sym *s = &G->obj->syms[G->sym];
            if (s->st_shndx == SHN_ABS) {
                G->addr = s->st_value;
            } else {
                Isec *in = G->obj->isec[s->st_shndx];
                int os = in ? isec_os(G->obj, s->st_shndx) : -1;
                G->addr = in ? isec_addr(in, os) + s->st_value : 0;
            }
        }
    }
}

static uint64_t sym_value(Obj *o, int sym, int *undef_weak)
{
    *undef_weak = 0;
    int g = o->gsym[sym];
    if (g >= 0) {
        Gsym *G = &gsyms[g];
        if (G->def == D_UNDEF) {
            *undef_weak = 1;
            return 0;
        }
        return G->addr;
    }
    Elf64_Sym *s = &o->syms[sym];
    if (s->st_shndx == SHN_ABS) return s->st_value;
    if (s->st_shndx == SHN_UNDEF || s->st_shndx >= o->nsh) return 0;
    Isec *in = o->isec[s->st_shndx];
    if (!in) return 0;
    return isec_addr(in, isec_os(o, s->st_shndx)) + s->st_value;
}

/* ---------------------------------------------------------------- */
/* relocation                                                        */

static uint8_t *image;
static size_t image_size;

static const char *rel_name(uint32_t t)
{
    static char buf[32];
    switch (t) {
    case R_X86_64_TLSGD: return "TLSGD";
    case R_X86_64_TLSLD: return "TLSLD";
    case R_X86_64_GOTPC32_TLSDESC: return "GOTPC32_TLSDESC";
    }
    snprintf(buf, sizeof buf, "%u", t);
    return buf;
}

static void put(uint8_t *p, uint64_t v, int n)
{
    for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void check_range(Obj *o, const char *what, int64_t v, int64_t lo, int64_t hi, int sym)
{
    if (v < lo || v > hi)
        error("%s: '%s' 로의 %s 재배치가 범위를 넘음 (값 0x%llx)", o->name,
              o->gsym[sym] >= 0 ? gsyms[o->gsym[sym]].name : sym_name(o, sym), what, (long long)v);
}

static void apply_relocs(Obj *o, int relsec)
{
    Elf64_Shdr *rs = &o->sh[relsec];
    int target = (int)rs->sh_info;
    Isec *in = o->isec[target];
    if (!in || o->sh[target].sh_type == SHT_NOBITS) return;
    int os = isec_os(o, target);
    uint64_t base = isec_addr(in, os);
    uint8_t *mem = image + osec[os].offset + in->off;
    Elf64_Rela *r = (Elf64_Rela *)(o->data + rs->sh_offset);
    int n = (int)(rs->sh_size / sizeof *r);
    uint64_t got_addr = osec[OS_GOT].addr;
    for (int j = 0; j < n; j++) {
        uint32_t type = (uint32_t)ELF64_R_TYPE(r[j].r_info);
        int sym = (int)ELF64_R_SYM(r[j].r_info);
        if (r[j].r_offset >= in->size) {
            error("%s: 재배치 위치가 구역 밖", o->name);
            continue;
        }
        uint8_t *p = mem + r[j].r_offset;
        uint64_t P = base + r[j].r_offset;
        int64_t A = r[j].r_addend;
        int uw;
        uint64_t S = sym_value(o, sym, &uw);
        int kind;
        uint64_t G = 0;
        if (needs_got(type, &kind)) G = got_addr + (uint64_t)got_slot(kind, o, sym) * 8;
        int64_t v;
        switch (type) {
        case R_X86_64_NONE:
            break;
        case R_X86_64_64:
            put(p, S + (uint64_t)A, 8);
            break;
        case R_X86_64_PC32:
        case R_X86_64_PLT32:
            v = (int64_t)(S + (uint64_t)A - P);
            if (!uw) check_range(o, "PC32", v, INT32_MIN, INT32_MAX, sym);
            put(p, (uint64_t)v, 4);
            break;
        case R_X86_64_PC64:
            put(p, S + (uint64_t)A - P, 8);
            break;
        case R_X86_64_32:
            v = (int64_t)(S + (uint64_t)A);
            check_range(o, "32", v, 0, UINT32_MAX, sym);
            put(p, (uint64_t)v, 4);
            break;
        case R_X86_64_32S:
            v = (int64_t)(S + (uint64_t)A);
            check_range(o, "32S", v, INT32_MIN, INT32_MAX, sym);
            put(p, (uint64_t)v, 4);
            break;
        case R_X86_64_16:
            put(p, S + (uint64_t)A, 2);
            break;
        case R_X86_64_PC16:
            put(p, S + (uint64_t)A - P, 2);
            break;
        case R_X86_64_8:
            put(p, S + (uint64_t)A, 1);
            break;
        case R_X86_64_PC8:
            put(p, S + (uint64_t)A - P, 1);
            break;
        case R_X86_64_GOTPCREL:
        case R_X86_64_GOTPCRELX:
        case R_X86_64_REX_GOTPCRELX:
        case R_X86_64_GOTTPOFF:
            v = (int64_t)(G + (uint64_t)A - P);
            check_range(o, "GOTPCREL", v, INT32_MIN, INT32_MAX, sym);
            put(p, (uint64_t)v, 4);
            break;
        case R_X86_64_GOTPCREL64:
            put(p, G + (uint64_t)A - P, 8);
            break;
        case R_X86_64_GOT32:
            put(p, G - got_addr + (uint64_t)A, 4);
            break;
        case R_X86_64_GOT64:
            put(p, G - got_addr + (uint64_t)A, 8);
            break;
        case R_X86_64_GOTOFF64:
            put(p, S + (uint64_t)A - got_addr, 8);
            break;
        case R_X86_64_GOTPC32:
            put(p, got_addr + (uint64_t)A - P, 4);
            break;
        case R_X86_64_GOTPC64:
            put(p, got_addr + (uint64_t)A - P, 8);
            break;
        case R_X86_64_TPOFF32:
            v = (int64_t)(S + (uint64_t)A - tls_end);
            check_range(o, "TPOFF32", v, INT32_MIN, INT32_MAX, sym);
            put(p, (uint64_t)v, 4);
            break;
        case R_X86_64_TPOFF64:
            put(p, S + (uint64_t)A - tls_end, 8);
            break;
        case R_X86_64_DTPOFF32:
            put(p, S + (uint64_t)A - tls_start, 4);
            break;
        case R_X86_64_DTPOFF64:
            put(p, S + (uint64_t)A - tls_start, 8);
            break;
        case R_X86_64_SIZE32:
        case R_X86_64_SIZE64: {
            int g = o->gsym[sym];
            uint64_t sz = g >= 0 ? (gsyms[g].def == D_COMMON ? gsyms[g].common_size : gsyms[g].size)
                                 : o->syms[sym].st_size;
            put(p, sz + (uint64_t)A, type == R_X86_64_SIZE32 ? 4 : 8);
            break;
        }
        default:
            error("%s: %s 재배치(%s)는 정적 실행 파일에서 지원하지 않음 (PIC 대신 일반 코드로 컴파일하세요)",
                  o->name, sec_name(o, target), rel_name(type));
        }
    }
}

/* ---------------------------------------------------------------- */
/* output                                                            */

typedef struct { char *b; size_t n, cap; } Buf;

static size_t buf_add(Buf *b, const void *p, size_t n)
{
    while (b->n + n > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 4096;
        b->b = xrealloc(b->b, b->cap);
    }
    size_t at = b->n;
    if (p) memcpy(b->b + at, p, n);
    else memset(b->b + at, 0, n);
    b->n += n;
    return at;
}

static uint32_t str_add(Buf *b, const char *s)
{
    return (uint32_t)buf_add(b, s, strlen(s) + 1);
}

static int keep_local_symbol(Obj *o, int i)
{
    Elf64_Sym *s = &o->syms[i];
    int t = ELF64_ST_TYPE(s->st_info);
    const char *n = sym_name(o, i);
    if (t != STT_FUNC && t != STT_OBJECT && t != STT_NOTYPE) return 0;
    if (!n[0] || (n[0] == '.' && n[1] == 'L')) return 0;
    if (s->st_shndx == SHN_UNDEF || s->st_shndx >= o->nsh) return 0;
    if (t == STT_NOTYPE && !(o->sh[s->st_shndx].sh_flags & SHF_EXECINSTR)) return 0;
    return o->isec[s->st_shndx] != NULL;
}

static void write_output(const char *path, const char *entry, int symbols)
{
    int g = gsym_find(entry);
    uint64_t entry_addr = 0;
    if (!g || gsyms[g].def == D_UNDEF) error("시작 기호 '%s' 가 없음", entry);
    else entry_addr = gsyms[g].addr;

    image_size = (size_t)file_end;
    image = xcalloc(1, image_size);

    /* Section contents. */
    for (int s = 0; s < nosec; s++) {
        if (s == OS_TBSS || s == OS_BSS || s == OS_GOT) continue;
        Osec *O = &osec[s];
        for (int i = 0; i < O->nin; i++) {
            Isec *in = O->in[i];
            if (!in->obj || in->obj->sh[in->shndx].sh_type == SHT_NOBITS) continue;
            memcpy(image + O->offset + in->off, in->obj->data + in->obj->sh[in->shndx].sh_offset, in->size);
        }
        /* Code gaps are filled with int3, so a jump into padding stops. */
        if (s == OS_TEXT || s == OS_INIT || s == OS_FINI) {
            uint64_t at = 0;
            for (int i = 0; i < O->nin; i++) {
                if (O->in[i]->off > at) memset(image + O->offset + at, 0xCC, O->in[i]->off - at);
                at = O->in[i]->off + O->in[i]->size;
            }
        }
    }
    /* The GOT. */
    for (int i = 0; i < ngot; i++) {
        uint64_t v;
        if (got[i].gsym >= 0) {
            Gsym *G = &gsyms[got[i].gsym];
            v = G->def == D_UNDEF ? 0 : G->addr;
            if (got[i].kind) v -= tls_end;
        } else {
            int uw;
            v = sym_value(got[i].obj, got[i].sym, &uw);
            if (got[i].kind) v -= tls_end;
        }
        put(image + osec[OS_GOT].offset + (uint64_t)i * 8, v, 8);
    }
    for (int k = 0; k < nobjs; k++) {
        Obj *o = objs[k];
        for (int i = 1; i < o->nsh; i++)
            if (o->sh[i].sh_type == SHT_RELA) apply_relocs(o, i);
            else if (o->sh[i].sh_type == SHT_REL && o->isec[o->sh[i].sh_info])
                error("%s: REL 재배치는 지원하지 않음", o->name);
    }
    if (nerrors) exit(1);

    /* Headers. */
    Elf64_Ehdr *eh = (Elf64_Ehdr *)image;
    memcpy(eh->e_ident, ELFMAG, SELFMAG);
    eh->e_ident[EI_CLASS] = ELFCLASS64;
    eh->e_ident[EI_DATA] = ELFDATA2LSB;
    eh->e_ident[EI_VERSION] = EV_CURRENT;
    eh->e_type = ET_EXEC;
    eh->e_machine = EM_X86_64;
    eh->e_version = EV_CURRENT;
    eh->e_entry = entry_addr;
    eh->e_phoff = sizeof *eh;
    eh->e_ehsize = sizeof *eh;
    eh->e_phentsize = sizeof(Elf64_Phdr);
    eh->e_phnum = (uint16_t)nphdr;
    eh->e_shentsize = sizeof(Elf64_Shdr);
    Elf64_Phdr *ph = (Elf64_Phdr *)(image + sizeof *eh);
    static const uint32_t flags[3] = { PF_R, PF_R | PF_X, PF_R | PF_W };
    int np = 0;
    for (int i = 0; i < 3; i++) {
        ph[np].p_type = PT_LOAD;
        ph[np].p_flags = flags[i];
        ph[np].p_offset = seg_off[i];
        ph[np].p_vaddr = ph[np].p_paddr = seg_addr[i];
        ph[np].p_filesz = seg_filesz[i];
        ph[np].p_memsz = seg_memsz[i];
        ph[np].p_align = PAGE;
        np++;
    }
    if (nphdr == 5) {
        ph[np].p_type = PT_TLS;
        ph[np].p_flags = PF_R;
        ph[np].p_offset = osec[OS_TDATA].offset;
        ph[np].p_vaddr = ph[np].p_paddr = tls_start;
        ph[np].p_filesz = osec[OS_TDATA].size;
        ph[np].p_memsz = tls_memsz;
        ph[np].p_align = tls_align;
        np++;
    }
    ph[np].p_type = PT_GNU_STACK;
    ph[np].p_flags = PF_R | PF_W;
    ph[np].p_align = 16;

    /* Section headers and the symbol table, after the loaded part. */
    Buf out = { 0 };
    buf_add(&out, image, image_size);
    Buf shstr = { 0 }, strtab = { 0 }, symtab = { 0 };
    buf_add(&shstr, "", 1);
    buf_add(&strtab, "", 1);
    Elf64_Shdr *sh = xcalloc((size_t)nosec + 5, sizeof *sh);
    int nsh = 1;
    for (int s = 0; s < nosec; s++) {
        Osec *O = &osec[s];
        if (!O->nin || (!O->size && s != OS_INITARR && s != OS_FINIARR)) continue;
        if (!O->size) continue;
        O->elf_index = nsh;
        Elf64_Shdr *h = &sh[nsh++];
        h->sh_name = str_add(&shstr, os_names[s]);
        h->sh_type = s == OS_BSS || s == OS_TBSS ? SHT_NOBITS : s == OS_INITARR ? SHT_INIT_ARRAY
                     : s == OS_FINIARR ? SHT_FINI_ARRAY : SHT_PROGBITS;
        h->sh_flags = s < NOS ? SHF_ALLOC : 0;
        if (s == OS_INIT || s == OS_TEXT || s == OS_FINI) h->sh_flags |= SHF_EXECINSTR;
        if (s >= OS_TDATA && s < NOS) h->sh_flags |= SHF_WRITE;
        if (s == OS_TDATA || s == OS_TBSS) h->sh_flags |= SHF_TLS;
        h->sh_addr = O->addr;
        h->sh_offset = O->offset;
        h->sh_size = O->size;
        h->sh_addralign = O->align;
        if (s == OS_INITARR || s == OS_FINIARR || s == OS_GOT) h->sh_entsize = 8;
    }
    if (symbols) {
        Elf64_Sym null;
        memset(&null, 0, sizeof null);
        buf_add(&symtab, &null, sizeof null);
        int nlocal = 1;
        for (int k = 0; k < nobjs; k++) {
            Obj *o = objs[k];
            for (int i = 1; i < o->nsyms; i++) {
                if (ELF64_ST_BIND(o->syms[i].st_info) != STB_LOCAL || !keep_local_symbol(o, i)) continue;
                int uw;
                Elf64_Sym es = o->syms[i];
                es.st_name = str_add(&strtab, sym_name(o, i));
                es.st_value = sym_value(o, i, &uw);
                int os = isec_os(o, es.st_shndx);
                es.st_shndx = (uint16_t)(os >= 0 && osec[os].elf_index ? osec[os].elf_index : SHN_ABS);
                if (ELF64_ST_TYPE(es.st_info) == STT_TLS) es.st_value -= tls_start;
                buf_add(&symtab, &es, sizeof es);
                nlocal++;
            }
        }
        for (int gi = 1; gi < ngsyms; gi++) {
            Gsym *G = &gsyms[gi];
            if (G->def == D_UNDEF && !G->strong_ref) {
                /* undefined weak: keep, for tools that look for it */
            }
            Elf64_Sym es;
            memset(&es, 0, sizeof es);
            es.st_name = str_add(&strtab, G->name);
            int bind = G->def == D_DEF && G->weak_def ? STB_WEAK : G->def == D_UNDEF ? STB_WEAK : STB_GLOBAL;
            es.st_info = ELF64_ST_INFO(bind, G->def == D_LINKER ? STT_NOTYPE : G->type);
            es.st_value = G->def == D_UNDEF ? 0 : G->addr;
            es.st_size = G->def == D_COMMON ? G->common_size : G->size;
            if (G->def == D_UNDEF) es.st_shndx = SHN_UNDEF;
            else if (G->def == D_LINKER) es.st_shndx = SHN_ABS;
            else if (G->def == D_COMMON) es.st_shndx = (uint16_t)osec[OS_BSS].elf_index;
            else {
                Elf64_Sym *s = &G->obj->syms[G->sym];
                int os = s->st_shndx == SHN_ABS ? -1 : isec_os(G->obj, s->st_shndx);
                es.st_shndx = (uint16_t)(os >= 0 && osec[os].elf_index ? osec[os].elf_index : SHN_ABS);
                if (G->type == STT_TLS) es.st_value -= tls_start;
            }
            buf_add(&symtab, &es, sizeof es);
        }
        while (out.n % 8) buf_add(&out, NULL, 1);
        Elf64_Shdr *h = &sh[nsh];
        h->sh_name = str_add(&shstr, ".symtab");
        h->sh_type = SHT_SYMTAB;
        h->sh_offset = buf_add(&out, symtab.b, symtab.n);
        h->sh_size = symtab.n;
        h->sh_link = (uint32_t)nsh + 1;
        h->sh_info = (uint32_t)nlocal;
        h->sh_addralign = 8;
        h->sh_entsize = sizeof(Elf64_Sym);
        nsh++;
        h = &sh[nsh++];
        h->sh_name = str_add(&shstr, ".strtab");
        h->sh_type = SHT_STRTAB;
        h->sh_offset = buf_add(&out, strtab.b, strtab.n);
        h->sh_size = strtab.n;
        h->sh_addralign = 1;
    }
    Elf64_Shdr *h = &sh[nsh];
    h->sh_name = str_add(&shstr, ".shstrtab");
    h->sh_type = SHT_STRTAB;
    h->sh_offset = buf_add(&out, shstr.b, shstr.n);
    h->sh_size = shstr.n;
    h->sh_addralign = 1;
    int shstrndx = nsh++;
    while (out.n % 8) buf_add(&out, NULL, 1);
    size_t shoff = buf_add(&out, sh, sizeof *sh * (size_t)nsh);
    eh = (Elf64_Ehdr *)out.b;
    eh->e_shoff = shoff;
    eh->e_shnum = (uint16_t)nsh;
    eh->e_shstrndx = (uint16_t)shstrndx;

    FILE *f = fopen(path, "wb");
    if (!f) fatal("%s: 만들 수 없음: %s", path, strerror(errno));
    if (fwrite(out.b, 1, out.n, f) != out.n || fclose(f)) fatal("%s: 쓸 수 없음", path);
    chmod(path, 0755);
}

/* ---------------------------------------------------------------- */

static char **libdirs;
static int nlibdirs, caplibdirs;

static int is_archive(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char magic[8];
    int r = fread(magic, 1, 8, f) == 8 && !memcmp(magic, "!<arch>\n", 8);
    fclose(f);
    return r;
}

static char *find_lib(const char *name)
{
    for (int i = 0; i < nlibdirs; i++) {
        char path[4096];
        snprintf(path, sizeof path, "%s/lib%s.a", libdirs[i], name);
        FILE *f = fopen(path, "rb");
        if (f) {
            fclose(f);
            return xstrdup(path);
        }
    }
    return NULL;
}

/* Options that GNU ld takes and that change nothing for a static
 * executable, so that gcc can use dld as its linker (gcc -B dir, with
 * dir/ld pointing at dld). */
static int ignored_option(const char *a)
{
    static const char *const exact[] = {
        "-static", "-no-pie", "-pie", "--start-group", "--end-group", "-(", "-)", "-nostdlib",
        "--eh-frame-hdr", "--no-eh-frame-hdr", "--as-needed", "--no-as-needed", "-Bstatic",
        "--gc-sections", "--no-gc-sections", "-export-dynamic", "--export-dynamic", "-g",
        "--no-relax", "--relax", "-O1", "-O2", "--warn-common", "--fatal-warnings", NULL,
    };
    static const char *const prefix[] = {
        "-plugin-opt=", "--build-id", "--hash-style=", "-z,", "--sort-common", "--sysroot=",
        "-O", "--push-state", "--pop-state", NULL,
    };
    for (int i = 0; exact[i]; i++)
        if (!strcmp(a, exact[i])) return 1;
    for (int i = 0; prefix[i]; i++)
        if (!strncmp(a, prefix[i], strlen(prefix[i]))) return 1;
    if (!strncmp(a, "-z", 2) && a[2]) return 1;     /* -zrelro, -znow ... */
    if (!strncmp(a, "-m", 2) && a[2]) return 1;     /* -melf_x86_64 */
    return 0;
}

static int ignored_option_with_arg(const char *a)
{
    static const char *const opts[] = {
        "-plugin", "-dynamic-linker", "--dynamic-linker", "-z", "-m", "--hash-style", "--sysroot", NULL,
    };
    for (int i = 0; opts[i]; i++)
        if (!strcmp(a, opts[i])) return 1;
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "사용법: dld [-o 출력] [-e 시작기호] [-L 디렉터리] [-l이름] 파일.o 라이브러리.a ...\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *out = "a.out", *entry = "_start";
    int symbols = 1;
    ngsyms = 1;
    capgsyms = 4096;
    gsyms = xcalloc((size_t)capgsyms, sizeof *gsyms);
    /* First pass: library directories, so -l can come before -L. */
    for (int i = 1; i < argc; i++) {
        const char *dir = NULL;
        if (!strcmp(argv[i], "-L") && i + 1 < argc) dir = argv[++i];
        else if (!strncmp(argv[i], "-L", 2)) dir = argv[i] + 2;
        if (dir) {
            GROW(libdirs, nlibdirs, caplibdirs);
            libdirs[nlibdirs++] = xstrdup(dir);
        }
    }
    int ninputs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-e") && i + 1 < argc) entry = argv[++i];
        else if (!strncmp(a, "-Ttext-segment=", 15) || !strncmp(a, "--image-base=", 13) ||
                 ((!strcmp(a, "-Ttext-segment") || !strcmp(a, "--image-base")) && i + 1 < argc)) {
            const char *v = strchr(a, '=') ? strchr(a, '=') + 1 : argv[++i];
            char *end;
            BASE = strtoull(v, &end, 0);
            if (*end || !BASE || BASE % PAGE || BASE >= 0x800000000000ULL)
                fatal("잘못된 시작 주소 '%s' (페이지 경계의 사용자 주소여야 함)", v);
        }
        else if (!strcmp(a, "-L")) i++;
        else if (!strncmp(a, "-L", 2)) continue;
        else if (!strcmp(a, "--no-symbols") || !strcmp(a, "-s")) symbols = 0, keep_debug = 0;
        else if (!strcmp(a, "-S") || !strcmp(a, "--strip-debug")) keep_debug = 0;
        else if (ignored_option(a)) continue;
        else if (ignored_option_with_arg(a)) i++;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            printf("사용법: dld [-o 출력] [-e 시작기호] [-L 디렉터리] [-l이름] 파일.o 라이브러리.a ...\n"
                   "x86-64 목적 파일과 라이브러리를 정적 실행 파일 하나로 잇습니다.\n");
            return 0;
        } else if (!strncmp(a, "-l", 2)) {
            char *p = find_lib(a + 2);
            if (!p) fatal("lib%s.a 를 찾을 수 없음 (-L 로 디렉터리를 알려 주세요)", a + 2);
            open_archive(p, i);
            ninputs++;
        } else if (a[0] == '-') {
            fprintf(stderr, "dld: 모르는 옵션 '%s'\n", a);
            usage();
        } else if (is_archive(a)) {
            open_archive(a, i);
            ninputs++;
        } else {
            size_t size;
            uint8_t *d = read_file(a, &size);
            add_object(parse_object(a, d, size, i));
            ninputs++;
        }
    }
    if (!ninputs) usage();
    if (nerrors) return 1;
    {
        int g = gsym_get(entry);
        gsyms[g].strong_ref = 1;
    }
    resolve_archives();
    if (nerrors) return 1;
    layout();
    define_linker_symbols();
    for (int gi = 1; gi < ngsyms; gi++)
        if (gsyms[gi].def == D_UNDEF && gsyms[gi].strong_ref)
            error("정의되지 않은 기호 '%s'", gsyms[gi].name);
    if (nerrors) return 1;
    compute_global_addrs();
    (void)isec_os_cache;
    (void)is_tls_sym;
    write_output(out, entry, symbols);
    return nerrors ? 1 : 0;
}
