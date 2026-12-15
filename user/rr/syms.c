/*
 * syms.c: ELF symbols and the DWARF line table, for the debugger.
 *
 * The line table is a small byte-code program per compilation unit
 * (DWARF 5, section 6.2) whose rows map addresses to file and line.  We run
 * it once and keep the rows sorted by address.
 *
 * SPDX-License-Identifier: MIT
 */
#include "syms.h"

#include <elf.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint8_t *read_file(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    uint8_t *buf = NULL;
    if (fstat(fd, &st) == 0 && st.st_size > 0 && (buf = malloc((size_t)st.st_size))) {
        size_t got = 0;
        while (got < (size_t)st.st_size) {
            ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got != (size_t)st.st_size) { free(buf); buf = NULL; }
        else *len = got;
    }
    close(fd);
    return buf;
}

/* ---- a cursor over a section ---- */

struct cur {
    const uint8_t *p, *end;
    bool bad;
};

static bool need(struct cur *c, size_t n)
{
    if (c->bad || (size_t)(c->end - c->p) < n) { c->bad = true; return false; }
    return true;
}

static uint64_t u(struct cur *c, int n)
{
    if (!need(c, (size_t)n)) return 0;
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint64_t)c->p[i] << (8 * i);
    c->p += n;
    return v;
}

static uint64_t uleb(struct cur *c)
{
    uint64_t v = 0;
    for (int shift = 0; need(c, 1); shift += 7) {
        uint8_t b = *c->p++;
        if (shift < 64) v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return v;
    }
    return 0;
}

static int64_t sleb(struct cur *c)
{
    int64_t v = 0;
    int shift = 0;
    uint8_t b = 0;
    do {
        if (!need(c, 1)) return 0;
        b = *c->p++;
        if (shift < 64) v |= (int64_t)(b & 0x7f) << shift;
        shift += 7;
    } while (b & 0x80);
    if (shift < 64 && (b & 0x40)) v |= -((int64_t)1 << shift);
    return v;
}

static const char *cstr(struct cur *c)
{
    const char *s = (const char *)c->p;
    const uint8_t *z = memchr(c->p, 0, (size_t)(c->end - c->p));
    if (!z) { c->bad = true; return ""; }
    c->p = z + 1;
    return s;
}

/* ---- building the tables ---- */

struct builder {
    struct program *p;
    size_t cap_rows, cap_files;
    const uint8_t *line_str, *str;
    size_t line_str_len, str_len;
};

/* A file's full name: relative directories are relative to the unit's own
 * (comp, directory 0 in DWARF 5). */
static uint32_t add_file(struct builder *b, const char *comp, const char *dir, const char *name)
{
    char path[1024];
    if (name[0] == '/' || !dir || !dir[0]) snprintf(path, sizeof path, "%s", name);
    else snprintf(path, sizeof path, "%s/%s", dir, name);
    if (path[0] != '/' && comp && comp[0] == '/') {
        char full[1100];
        snprintf(full, sizeof full, "%s/%s", comp, path);
        if (strlen(full) < sizeof path) memcpy(path, full, strlen(full) + 1);
    }
    struct program *p = b->p;
    for (size_t i = 0; i < p->nfiles; i++)
        if (!strcmp(p->files[i], path)) return (uint32_t)i;
    if (p->nfiles == b->cap_files) {
        b->cap_files = b->cap_files ? b->cap_files * 2 : 32;
        char **n = realloc(p->files, b->cap_files * sizeof *n);
        if (!n) return 0;
        p->files = n;
    }
    p->files[p->nfiles] = strdup(path);
    return (uint32_t)p->nfiles++;
}

static void add_row(struct builder *b, uint64_t addr, uint32_t file, uint32_t line, bool stmt)
{
    struct program *p = b->p;
    if (p->nrows == b->cap_rows) {
        b->cap_rows = b->cap_rows ? b->cap_rows * 2 : 1024;
        struct line_row *n = realloc(p->rows, b->cap_rows * sizeof *n);
        if (!n) return;
        p->rows = n;
    }
    p->rows[p->nrows++] = (struct line_row){ addr + p->base, file, line, stmt };
}

enum { DW_FORM_block = 0x09, DW_FORM_block1 = 0x0a, DW_FORM_block2 = 0x03, DW_FORM_block4 = 0x04,
       DW_FORM_data1 = 0x0b, DW_FORM_data2 = 0x05, DW_FORM_data4 = 0x06, DW_FORM_data8 = 0x07,
       DW_FORM_data16 = 0x1e, DW_FORM_string = 0x08, DW_FORM_strp = 0x0e, DW_FORM_line_strp = 0x1f,
       DW_FORM_udata = 0x0f, DW_FORM_sdata = 0x0d, DW_FORM_strx = 0x1a, DW_FORM_strx1 = 0x25,
       DW_FORM_strx2 = 0x26, DW_FORM_strx3 = 0x27, DW_FORM_strx4 = 0x28 };
enum { DW_LNCT_path = 1, DW_LNCT_directory_index = 2 };

/* One attribute of a v5 directory or file entry: a string, a number, or
 * skipped.  Returns the string (or NULL) and sets *num. */
static const char *form_value(struct builder *b, struct cur *c, uint64_t form, int offsz,
                              uint64_t *num)
{
    *num = 0;
    uint64_t off;
    switch (form) {
    case DW_FORM_string: return cstr(c);
    case DW_FORM_line_strp:
        off = u(c, offsz);
        return b->line_str && off < b->line_str_len ? (const char *)b->line_str + off : "";
    case DW_FORM_strp:
        off = u(c, offsz);
        return b->str && off < b->str_len ? (const char *)b->str + off : "";
    case DW_FORM_udata: *num = uleb(c); return NULL;
    case DW_FORM_sdata: *num = (uint64_t)sleb(c); return NULL;
    case DW_FORM_data1: *num = u(c, 1); return NULL;
    case DW_FORM_data2: *num = u(c, 2); return NULL;
    case DW_FORM_data4: *num = u(c, 4); return NULL;
    case DW_FORM_data8: *num = u(c, 8); return NULL;
    case DW_FORM_data16: u(c, 8); u(c, 8); return NULL;
    case DW_FORM_block: { uint64_t n = uleb(c); if (need(c, n)) c->p += n; return NULL; }
    case DW_FORM_block1: { uint64_t n = u(c, 1); if (need(c, n)) c->p += n; return NULL; }
    case DW_FORM_block2: { uint64_t n = u(c, 2); if (need(c, n)) c->p += n; return NULL; }
    case DW_FORM_block4: { uint64_t n = u(c, 4); if (need(c, n)) c->p += n; return NULL; }
    case DW_FORM_strx: case DW_FORM_strx1: case DW_FORM_strx2: case DW_FORM_strx3:
    case DW_FORM_strx4:
        /* Needs .debug_str_offsets and the unit's base: not used by the
         * compilers we know for line tables.  Give up on this unit. */
    default:
        c->bad = true;
        return NULL;
    }
}

/* Directory and file entries of a v5 header. */
static bool v5_entries(struct builder *b, struct cur *c, int offsz, const char **dirs, size_t ndirs_max,
                       size_t *ndirs, uint32_t *files, size_t nfiles_max, size_t *nfiles, bool is_dir)
{
    uint8_t nfmt = (uint8_t)u(c, 1);
    uint64_t fmt[16][2];
    if (nfmt > 16) return false;
    for (int i = 0; i < nfmt; i++) { fmt[i][0] = uleb(c); fmt[i][1] = uleb(c); }
    uint64_t count = uleb(c);
    for (uint64_t k = 0; k < count && !c->bad; k++) {
        const char *path = "";
        uint64_t dir = 0, num;
        for (int i = 0; i < nfmt; i++) {
            const char *s = form_value(b, c, fmt[i][1], offsz, &num);
            if (fmt[i][0] == DW_LNCT_path && s) path = s;
            else if (fmt[i][0] == DW_LNCT_directory_index) dir = num;
        }
        if (is_dir) {
            if (*ndirs < ndirs_max) dirs[(*ndirs)++] = path;
        } else if (*nfiles < nfiles_max) {
            files[(*nfiles)++] = add_file(b, *ndirs ? dirs[0] : NULL, dir < *ndirs ? dirs[dir] : NULL, path);
        }
    }
    return !c->bad;
}

#define MAX_DIRS 256
#define MAX_FILES 1024

/* One unit of .debug_line; returns false if it could not be read. */
static bool line_unit(struct builder *b, struct cur *all)
{
    int offsz = 4;
    uint64_t len = u(all, 4);
    if (len == 0xffffffff) { offsz = 8; len = u(all, 8); }
    if (!need(all, len)) return false;
    struct cur c = { all->p, all->p + len, false };
    all->p += len;

    uint16_t version = (uint16_t)u(&c, 2);
    if (version < 2 || version > 5) return true;        /* skip what we don't know */
    if (version >= 5) {
        if (u(&c, 1) != 8) return true;                 /* address size */
        u(&c, 1);                                       /* segment selector size */
    }
    uint64_t hlen = u(&c, offsz);
    if (!need(&c, hlen)) return false;
    const uint8_t *prog = c.p + hlen;
    uint8_t min_insn = (uint8_t)u(&c, 1);
    if (version >= 4) u(&c, 1);                         /* max ops per instruction (VLIW) */
    bool default_stmt = u(&c, 1) != 0;
    int8_t line_base = (int8_t)u(&c, 1);
    uint8_t line_range = (uint8_t)u(&c, 1);
    uint8_t opcode_base = (uint8_t)u(&c, 1);
    uint8_t std_len[256] = { 0 };
    for (int i = 1; i < opcode_base; i++) std_len[i] = (uint8_t)u(&c, 1);
    if (c.bad || !line_range) return false;

    static const char *dirs[MAX_DIRS];
    static uint32_t files[MAX_FILES];
    size_t ndirs = 0, nfiles = 0;
    uint32_t file_base;                 /* file number of files[0] */
    if (version >= 5) {
        if (!v5_entries(b, &c, offsz, dirs, MAX_DIRS, &ndirs, NULL, 0, NULL, true)) return true;
        if (!v5_entries(b, &c, offsz, dirs, MAX_DIRS, &ndirs, files, MAX_FILES, &nfiles, false))
            return true;
        file_base = 0;
    } else {
        dirs[ndirs++] = NULL;           /* 0: the unit's own directory, not given here */
        for (;;) {
            const char *d = cstr(&c);
            if (c.bad || !d[0]) break;
            if (ndirs < MAX_DIRS) dirs[ndirs++] = d;
        }
        for (;;) {
            const char *f = cstr(&c);
            if (c.bad || !f[0]) break;
            uint64_t dir = uleb(&c);
            uleb(&c);
            uleb(&c);
            if (nfiles < MAX_FILES) files[nfiles++] = add_file(b, NULL, dir < ndirs ? dirs[dir] : NULL, f);
        }
        file_base = 1;
    }
    if (c.bad) return true;

    /* The line program. */
    c.p = prog;
    uint64_t addr = 0;
    uint64_t file = 1;
    int64_t line = 1;
    bool stmt = default_stmt;
#define FILE_IDX() (file >= file_base && file - file_base < nfiles ? files[file - file_base] : 0)
    while (c.p < c.end && !c.bad) {
        uint8_t op = (uint8_t)u(&c, 1);
        if (op >= opcode_base) {
            uint8_t adj = (uint8_t)(op - opcode_base);
            addr += (uint64_t)(adj / line_range) * min_insn;
            line += line_base + adj % line_range;
            add_row(b, addr, FILE_IDX(), (uint32_t)line, stmt);
            continue;
        }
        switch (op) {
        case 0: {                                       /* extended */
            uint64_t n = uleb(&c);
            if (!need(&c, n) || !n) { c.bad = true; break; }
            const uint8_t *next = c.p + n;
            uint8_t ext = (uint8_t)u(&c, 1);
            if (ext == 1) {                             /* end_sequence */
                add_row(b, addr, FILE_IDX(), 0, false);
                addr = 0; file = 1; line = 1; stmt = default_stmt;
            } else if (ext == 2) {                      /* set_address */
                addr = u(&c, (int)(n - 1));
            } else if (ext == 3 && version < 5) {       /* define_file */
                const char *f = cstr(&c);
                uint64_t dir = uleb(&c);
                if (nfiles < MAX_FILES) files[nfiles++] = add_file(b, NULL, dir < ndirs ? dirs[dir] : NULL, f);
            }
            c.p = next;
            break;
        }
        case 1: add_row(b, addr, FILE_IDX(), (uint32_t)line, stmt); break;     /* copy */
        case 2: addr += uleb(&c) * min_insn; break;                             /* advance_pc */
        case 3: line += sleb(&c); break;                                        /* advance_line */
        case 4: file = uleb(&c); break;                                         /* set_file */
        case 5: uleb(&c); break;                                                /* set_column */
        case 6: stmt = !stmt; break;                                            /* negate_stmt */
        case 7: break;                                                          /* basic_block */
        case 8: addr += (uint64_t)((255 - opcode_base) / line_range) * min_insn; break;
        case 9: addr += u(&c, 2); break;                                        /* fixed_advance_pc */
        default:
            for (int i = 0; i < std_len[op]; i++) uleb(&c);
            break;
        }
    }
#undef FILE_IDX
    return true;
}

static int row_cmp(const void *a, const void *b)
{
    const struct line_row *x = a, *y = b;
    if (x->addr != y->addr) return x->addr < y->addr ? -1 : 1;
    /* An end of sequence sorts before a row that starts at the same address. */
    return (x->line != 0) - (y->line != 0);
}

static int sym_cmp(const void *a, const void *b)
{
    const struct sym *x = a, *y = b;
    if (x->addr != y->addr) return x->addr < y->addr ? -1 : 1;
    return (int)y->func - (int)x->func;
}

int prog_load(struct program *p, const char *path, uint64_t base)
{
    memset(p, 0, sizeof *p);
    p->base = base;
    size_t len;
    uint8_t *buf = read_file(path, &len);
    if (!buf) return -1;
    Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
    if (len < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 ||
        eh->e_machine != EM_X86_64 || eh->e_shoff > len ||
        (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr) > len - eh->e_shoff || eh->e_shstrndx >= eh->e_shnum) {
        free(buf);
        return -1;
    }
    p->is_pie = eh->e_type == ET_DYN;
    Elf64_Shdr *sh = (Elf64_Shdr *)(buf + eh->e_shoff);
    Elf64_Shdr *shstr = &sh[eh->e_shstrndx];
    const Elf64_Shdr *symtab = NULL, *dline = NULL, *dline_str = NULL, *dstr = NULL;
    for (int i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_offset > len || sh[i].sh_size > len - sh[i].sh_offset) continue;
        if (sh[i].sh_name >= shstr->sh_size) continue;
        const char *name = (const char *)buf + shstr->sh_offset + sh[i].sh_name;
        if (sh[i].sh_type == SHT_SYMTAB) symtab = &sh[i];
        else if (!strcmp(name, ".debug_line")) dline = &sh[i];
        else if (!strcmp(name, ".debug_line_str")) dline_str = &sh[i];
        else if (!strcmp(name, ".debug_str")) dstr = &sh[i];
    }

    if (symtab && symtab->sh_link < eh->e_shnum) {
        const Elf64_Shdr *strs = &sh[symtab->sh_link];
        if (strs->sh_offset <= len && strs->sh_size <= len - strs->sh_offset) {
            p->strtab = malloc(strs->sh_size + 1);
            size_t n = symtab->sh_size / sizeof(Elf64_Sym);
            p->syms = calloc(n ? n : 1, sizeof *p->syms);
            if (p->strtab && p->syms) {
                memcpy(p->strtab, buf + strs->sh_offset, strs->sh_size);
                p->strtab[strs->sh_size] = 0;
                Elf64_Sym *s = (Elf64_Sym *)(buf + symtab->sh_offset);
                for (size_t i = 0; i < n; i++) {
                    int type = ELF64_ST_TYPE(s[i].st_info);
                    /* Assembly entry points like _start have no type. */
                    bool label = type == STT_NOTYPE && ELF64_ST_BIND(s[i].st_info) == STB_GLOBAL;
                    if ((type != STT_FUNC && type != STT_OBJECT && !label) || !s[i].st_value ||
                        s[i].st_name >= strs->sh_size || s[i].st_shndx == SHN_UNDEF)
                        continue;
                    p->syms[p->nsyms++] = (struct sym){ s[i].st_value + base, s[i].st_size,
                                                        p->strtab + s[i].st_name, type == STT_FUNC || label };
                }
                qsort(p->syms, p->nsyms, sizeof *p->syms, sym_cmp);
            }
        }
    }

    if (dline) {
        struct builder b = { .p = p };
        if (dline_str) { b.line_str = buf + dline_str->sh_offset; b.line_str_len = dline_str->sh_size; }
        if (dstr) { b.str = buf + dstr->sh_offset; b.str_len = dstr->sh_size; }
        struct cur c = { buf + dline->sh_offset, buf + dline->sh_offset + dline->sh_size, false };
        while (c.p < c.end && line_unit(&b, &c)) {}
        /* The file names point into buf: copied in add_file.  Rows sorted. */
        qsort(p->rows, p->nrows, sizeof *p->rows, row_cmp);
    }
    free(buf);
    return 0;
}

void prog_free(struct program *p)
{
    for (size_t i = 0; i < p->nfiles; i++) free(p->files[i]);
    free(p->files);
    free(p->rows);
    free(p->syms);
    free(p->strtab);
    memset(p, 0, sizeof *p);
}

const struct sym *sym_at(const struct program *p, uint64_t addr)
{
    /* The last symbol starting at or before addr that covers it.  Functions
     * have sizes; data without a size covers just its address. */
    size_t lo = 0, hi = p->nsyms;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (p->syms[mid].addr <= addr) lo = mid + 1;
        else hi = mid;
    }
    for (size_t i = lo; i-- > 0 && lo - i < 64;) {
        const struct sym *s = &p->syms[i];
        if (addr < s->addr + (s->size ? s->size : 1)) return s;
    }
    return NULL;
}

/* The name without a compiler clone's suffix (bump.isra.0 is bump). */
static size_t base_len(const char *name)
{
    const char *dot = strchr(name, '.');
    return dot && dot != name ? (size_t)(dot - name) : strlen(name);
}

const struct sym *sym_named(const struct program *p, const char *name)
{
    const struct sym *found = NULL, *clone = NULL;
    size_t len = strlen(name);
    for (size_t i = 0; i < p->nsyms; i++) {
        const struct sym *s = &p->syms[i];
        if (!strcmp(s->name, name)) {
            if (!found || (s->func && !found->func)) found = s;
        } else if (!strncmp(s->name, name, len) && s->name[len] == '.' && base_len(s->name) == len) {
            if (!clone || (s->func && !clone->func)) clone = s;
        }
    }
    return found ? found : clone;
}

static size_t row_index(const struct program *p, uint64_t addr)
{
    size_t lo = 0, hi = p->nrows;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (p->rows[mid].addr <= addr) lo = mid + 1;
        else hi = mid;
    }
    return lo;      /* rows[lo - 1] is the last row at or before addr */
}

const struct line_row *row_at(const struct program *p, uint64_t addr)
{
    size_t i = row_index(p, addr);
    if (!i) return NULL;
    const struct line_row *r = &p->rows[i - 1];
    /* Several rows may share the address: the last one is in effect. */
    return r->line ? r : NULL;
}

const struct line_row *stmt_at(const struct program *p, uint64_t addr)
{
    size_t i = row_index(p, addr);
    for (; i > 0 && p->rows[i - 1].addr == addr; i--)
        if (p->rows[i - 1].line && p->rows[i - 1].stmt) return &p->rows[i - 1];
    return NULL;
}

/* Does path end with the components of want? */
static bool file_matches(const char *path, const char *want)
{
    size_t lp = strlen(path), lw = strlen(want);
    if (lw > lp) return false;
    if (strcmp(path + lp - lw, want)) return false;
    return lw == lp || path[lp - lw - 1] == '/' || want[0] == '/';
}

int line_addrs(const struct program *p, const char *file, uint32_t line, uint64_t *out, int max,
               uint32_t *got_line)
{
    /* The smallest line >= the one asked for that has statement rows. */
    uint32_t best = 0;
    for (size_t i = 0; i < p->nrows; i++) {
        const struct line_row *r = &p->rows[i];
        if (r->line < line || !r->stmt || (best && r->line >= best)) continue;
        if (file_matches(p->files[r->file], file)) best = r->line;
    }
    if (!best) return 0;
    *got_line = best;
    int n = 0;
    for (size_t i = 0; i < p->nrows; i++) {
        const struct line_row *r = &p->rows[i];
        if (r->line != best || !r->stmt || !file_matches(p->files[r->file], file)) continue;
        /* One address per function: the lowest (rows are sorted). */
        const struct sym *fn = sym_at(p, r->addr);
        bool seen = false;
        for (int k = 0; k < n; k++)
            if (sym_at(p, out[k]) == fn && fn) seen = true;
        if (!seen && n < max) out[n++] = r->addr;
    }
    return n;
}

void describe_addr(const struct program *p, uint64_t addr, char *buf, size_t len)
{
    const struct sym *s = sym_at(p, addr);
    const struct line_row *r = row_at(p, addr);
    int n;
    if (s && addr != s->addr)
        n = snprintf(buf, len, "%.*s+%#lx", (int)base_len(s->name), s->name, (unsigned long)(addr - s->addr));
    else if (s) n = snprintf(buf, len, "%.*s", (int)base_len(s->name), s->name);
    else n = snprintf(buf, len, "%#lx", (unsigned long)addr);
    if (r && n >= 0 && (size_t)n < len) {
        const char *f = p->files[r->file];
        const char *slash = strrchr(f, '/');
        snprintf(buf + n, len - (size_t)n, " (%s:%u)", slash ? slash + 1 : f, r->line);
    }
}
