/*
 * das: the Ditto assembler.
 *
 * Reads x86-64 assembly in GNU as (AT&T) syntax and writes an ELF64
 * relocatable object, so that programs can be built inside Ditto: the
 * hanlang compiler emits assembly, das turns it into an object, and dld
 * links it with the C library.
 *
 *     das [-o out.o] in.s
 *
 * It covers what compilers emit for ordinary integer and scalar
 * floating-point code: the integer instructions in every operand form,
 * SSE2 scalar arithmetic and conversions, the usual directives, numeric
 * local labels (1: ... 1f / 1b), and relocations for PC-relative,
 * absolute, GOT, PLT and TLS references.  Short and long branches are
 * chosen the way GNU as does it (relaxation), and the encodings are the
 * ones GNU as picks, so the output is byte for byte the same; the test
 * tools/dastest.py checks that against GNU as on real compiler output.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <elf.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------------------------------------------------------------- */
/* errors and memory                                                 */

static const char *src_name = "-";
static int src_line;
static int nerrors;

static void err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s:%d: ", src_name, src_line);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    if (++nerrors > 50) {
        fprintf(stderr, "das: 오류가 너무 많아 멈춤\n");
        exit(1);
    }
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) { fprintf(stderr, "das: 메모리 부족\n"); exit(1); }
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) { fprintf(stderr, "das: 메모리 부족\n"); exit(1); }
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

/* ---------------------------------------------------------------- */
/* symbols                                                           */

enum { SEC_UNDEF = -1, SEC_ABS = -2 };

typedef struct {
    char *name;
    int sec;            /* section index, SEC_UNDEF or SEC_ABS */
    int frag;           /* frag the symbol is in */
    int64_t off;        /* offset in that frag's fixed part */
    int bind;           /* STB_LOCAL / STB_GLOBAL / STB_WEAK */
    int type;           /* STT_* */
    int other;          /* visibility */
    int defined;
    int common;         /* .comm: size in size, alignment in common_align */
    int64_t common_align;
    int has_size;
    int size_expr;      /* index into exprs for .size, or -1 */
    int is_set;         /* defined by .set to an expression */
    int set_expr;
    int referenced;
    int in_reloc;       /* named by a relocation: must be in the symbol table */
    int elf_index;
    unsigned hash_next;
} Sym;

static Sym *syms;
static int nsyms, capsyms;
#define HASH_SIZE 8192
static int sym_hash[HASH_SIZE];

static unsigned hash_str(const char *s)
{
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h;
}

static int sym_find(const char *name)
{
    unsigned h = hash_str(name) % HASH_SIZE;
    for (int i = sym_hash[h]; i; i = (int)syms[i].hash_next)
        if (!strcmp(syms[i].name, name)) return i;
    return 0;
}

static int sym_get(const char *name)
{
    int i = sym_find(name);
    if (i) return i;
    GROW(syms, nsyms, capsyms);
    i = nsyms++;
    memset(&syms[i], 0, sizeof syms[i]);
    syms[i].name = xstrdup(name);
    syms[i].sec = SEC_UNDEF;
    syms[i].size_expr = -1;
    syms[i].set_expr = -1;
    unsigned h = hash_str(name) % HASH_SIZE;
    syms[i].hash_next = (unsigned)sym_hash[h];
    sym_hash[h] = i;
    return i;
}

/* ---------------------------------------------------------------- */
/* expressions: a constant plus at most one symbol minus another      */

typedef struct {
    int64_t c;
    int add, sub;       /* symbol indices, 0 = none */
    int reloc;          /* explicit relocation from @GOTPCREL etc., 0 = none */
} Expr;

static Expr *exprs;
static int nexprs, capexprs;

static int expr_save(Expr e)
{
    GROW(exprs, nexprs, capexprs);
    exprs[nexprs] = e;
    return nexprs++;
}

/* ---------------------------------------------------------------- */
/* sections and frags                                                */

typedef struct {
    int64_t off;        /* in the frag's fixed part */
    int size;           /* 1, 2, 4 or 8 */
    Expr e;
    int pcrel;
    int64_t pc_bias;    /* for PC-relative: value is taken from (fixup end + pc_bias) */
    int sign;           /* the field is sign-extended by the CPU: use R_X86_64_32S */
    int branch;         /* call/jmp target: PLT32 for symbols */
    int line;
} Fixup;

enum { V_NONE, V_ALIGN, V_BRANCH, V_SPACE };

typedef struct {
    uint8_t *buf;
    size_t len, cap;
    Fixup *fix;
    int nfix, capfix;
    int vkind;
    int align;          /* V_ALIGN: power of two; fill byte below */
    int fill;
    int max_skip;
    int bop;            /* V_BRANCH: -1 jmp, else jcc condition */
    Expr target;
    int is_long;
    int line;
    int64_t space;      /* V_SPACE: bytes (from an expression known after layout) */
    int space_expr;
    int64_t addr;
    int64_t vsize;
    int region;         /* frags between two alignments (for relaxation) */
} Frag;

typedef struct {
    char *name;
    uint32_t type;
    uint64_t flags;
    int64_t align;
    int64_t entsize;
    Frag *frags;
    int nfrags, capfrags;
    int64_t size;
    uint8_t *data;
    int sym;            /* section symbol */
    int elf_index;
    int nrel;
    int parent;         /* for a subsection: the section it is part of, else -1 */
} Section;

static Section *secs;
static int nsecs, capsecs;
static int cur;         /* current section */
static int prev_sec = -1;

static Frag *cur_frag(void)
{
    Section *s = &secs[cur];
    return &s->frags[s->nfrags - 1];
}

static void new_frag(Section *s)
{
    GROW(s->frags, s->nfrags, s->capfrags);
    Frag *f = &s->frags[s->nfrags++];
    memset(f, 0, sizeof *f);
}

static int section_get(const char *name, uint32_t type, uint64_t flags, int explicit_attrs)
{
    for (int i = 0; i < nsecs; i++)
        if (!strcmp(secs[i].name, name)) {
            (void)explicit_attrs;   /* GNU as keeps the first attributes too */
            return i;
        }
    GROW(secs, nsecs, capsecs);
    Section *s = &secs[nsecs];
    memset(s, 0, sizeof *s);
    s->name = xstrdup(name);
    s->type = type;
    s->flags = flags;
    s->align = 1;
    s->parent = -1;
    new_frag(s);
    /* The section symbol (local, unnamed in the output). */
    char buf[300];
    snprintf(buf, sizeof buf, "\001sec:%s", name);
    int si = sym_get(buf);
    syms[si].sec = nsecs;
    syms[si].frag = 0;
    syms[si].off = 0;
    syms[si].defined = 1;
    syms[si].type = STT_SECTION;
    s->sym = si;
    return nsecs++;
}

static int section_exists(const char *name)
{
    for (int i = 0; i < nsecs; i++)
        if (!strcmp(secs[i].name, name)) return 1;
    return 0;
}

static void default_attrs(const char *name, uint32_t *type, uint64_t *flags)
{
    *type = SHT_PROGBITS;
    *flags = 0;
    if (!strcmp(name, ".text") || !strncmp(name, ".text.", 6) || !strcmp(name, ".init") || !strcmp(name, ".fini"))
        *flags = SHF_ALLOC | SHF_EXECINSTR;
    else if (!strcmp(name, ".data") || !strncmp(name, ".data.", 6))
        *flags = SHF_ALLOC | SHF_WRITE;
    else if (!strcmp(name, ".bss") || !strncmp(name, ".bss.", 5)) {
        *type = SHT_NOBITS;
        *flags = SHF_ALLOC | SHF_WRITE;
    } else if (!strcmp(name, ".rodata") || !strncmp(name, ".rodata.", 8))
        *flags = SHF_ALLOC;
    else if (!strcmp(name, ".tdata") || !strncmp(name, ".tdata.", 7))
        *flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
    else if (!strcmp(name, ".tbss") || !strncmp(name, ".tbss.", 6)) {
        *type = SHT_NOBITS;
        *flags = SHF_ALLOC | SHF_WRITE | SHF_TLS;
    } else if (!strcmp(name, ".init_array") || !strncmp(name, ".init_array.", 12)) {
        *type = SHT_INIT_ARRAY;
        *flags = SHF_ALLOC | SHF_WRITE;
    } else if (!strcmp(name, ".fini_array") || !strncmp(name, ".fini_array.", 12)) {
        *type = SHT_FINI_ARRAY;
        *flags = SHF_ALLOC | SHF_WRITE;
    } else if (!strncmp(name, ".note", 5))
        *type = SHT_NOTE;
    if (!strcmp(name, ".note.GNU-stack")) *type = SHT_PROGBITS;
}

static void switch_section(const char *name)
{
    uint32_t type;
    uint64_t flags;
    default_attrs(name, &type, &flags);
    int s = section_get(name, type, flags, 0);
    if (s != cur) prev_sec = cur;
    cur = s;
}

static void emit_bytes(const void *p, size_t n)
{
    Frag *f = cur_frag();
    while (f->len + n > f->cap) {
        f->cap = f->cap ? f->cap * 2 : 256;
        f->buf = xrealloc(f->buf, f->cap);
    }
    memcpy(f->buf + f->len, p, n);
    f->len += n;
}

static void emit_byte(int b)
{
    uint8_t c = (uint8_t)b;
    emit_bytes(&c, 1);
}

static void emit_le(uint64_t v, int n)
{
    uint8_t b[8];
    for (int i = 0; i < n; i++) b[i] = (uint8_t)(v >> (8 * i));
    emit_bytes(b, (size_t)n);
}

static void add_fixup(int64_t off, int size, Expr e, int pcrel, int64_t pc_bias, int sign, int branch)
{
    Frag *f = cur_frag();
    GROW(f->fix, f->nfix, f->capfix);
    Fixup *x = &f->fix[f->nfix++];
    x->off = off;
    x->size = size;
    x->e = e;
    x->pcrel = pcrel;
    x->pc_bias = pc_bias;
    x->sign = sign;
    x->branch = branch;
    x->line = src_line;
    if (e.add) syms[e.add].referenced = 1;
    if (e.sub) syms[e.sub].referenced = 1;
}

/* Data with a value that may need a fixup. */
static void emit_value(Expr e, int size, int pcrel)
{
    if (!e.add && !e.sub && !e.reloc && !pcrel) {
        emit_le((uint64_t)e.c, size);
        return;
    }
    add_fixup((int64_t)cur_frag()->len, size, e, pcrel, 0, 0, 0);
    emit_le(0, size);
}

static void define_label(const char *name)
{
    int i = sym_get(name);
    if (syms[i].defined) {
        err("'%s' 이름이 이미 정의됨", name);
        return;
    }
    Section *s = &secs[cur];
    syms[i].defined = 1;
    syms[i].sec = cur;
    syms[i].frag = s->nfrags - 1;
    syms[i].off = (int64_t)cur_frag()->len;
}

/* ---------------------------------------------------------------- */
/* numeric local labels: 1: ... 1b / 1f                              */

static int numlab_count[100];

static void numlab_name(char *buf, size_t n, int num, int instance)
{
    snprintf(buf, n, ".L%d\002%d", num, instance);
}

/* ---------------------------------------------------------------- */
/* lexing helpers                                                    */

static const char *p;   /* the current position in the line */

static void skip_ws(void)
{
    while (*p == ' ' || *p == '\t') p++;
}

static int is_sym_start(int c)
{
    return isalpha(c) || c == '_' || c == '.' || c == '$' || (c & 0x80);
}

static int is_sym_char(int c)
{
    return isalnum(c) || c == '_' || c == '.' || c == '$' || (c & 0x80);
}

/* Reads a symbol name; returns 0 if there is none. */
static int read_name(char *buf, size_t n)
{
    size_t i = 0;
    if (*p == '"') {        /* quoted names */
        p++;
        while (*p && *p != '"') { if (i + 1 < n) buf[i++] = *p; p++; }
        if (*p == '"') p++;
        buf[i] = 0;
        return 1;
    }
    if (!is_sym_start((unsigned char)*p)) return 0;
    while (is_sym_char((unsigned char)*p)) {
        if (i + 1 < n) buf[i++] = *p;
        p++;
    }
    buf[i] = 0;
    return 1;
}

/* ---------------------------------------------------------------- */
/* expression parser                                                 */

static Expr parse_expr(void);

static Expr e_const(int64_t c)
{
    Expr e = { c, 0, 0, 0 };
    return e;
}

static int dot_sym(void)
{
    /* The location counter: a fresh symbol at the current position. */
    static int n;
    char buf[32];
    snprintf(buf, sizeof buf, ".L\003dot%d", n++);
    define_label(buf);
    return sym_find(buf);
}

static Expr parse_primary(void)
{
    skip_ws();
    if (*p == '(') {
        p++;
        Expr e = parse_expr();
        skip_ws();
        if (*p == ')') p++;
        else err("')' 가 필요함");
        return e;
    }
    if (*p == '-') {
        p++;
        Expr e = parse_primary();
        if (e.add || e.sub) err("기호에 - 를 붙일 수 없음");
        e.c = -e.c;
        return e;
    }
    if (*p == '+') { p++; return parse_primary(); }
    if (*p == '~') {
        p++;
        Expr e = parse_primary();
        e.c = ~e.c;
        return e;
    }
    if (*p == '\'') {           /* 'c */
        p++;
        int64_t c = (unsigned char)*p;
        if (*p == '\\') {
            p++;
            c = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == '0' ? 0 : (unsigned char)*p;
        }
        if (*p) p++;
        if (*p == '\'') p++;
        return e_const(c);
    }
    if (isdigit((unsigned char)*p)) {
        /* Numeric label reference: 1f / 1b. */
        if (isdigit((unsigned char)p[0]) && (p[1] == 'f' || p[1] == 'b') && !is_sym_char((unsigned char)p[2])) {
            int num = p[0] - '0';
            int fwd = p[1] == 'f';
            p += 2;
            char buf[64];
            numlab_name(buf, sizeof buf, num, fwd ? numlab_count[num] + 1 : numlab_count[num]);
            Expr e = { 0, sym_get(buf), 0, 0 };
            return e;
        }
        char *end;
        errno = 0;
        uint64_t v;
        if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) v = strtoull(p + 2, &end, 2);
        else v = strtoull(p, &end, 0);
        p = end;
        return e_const((int64_t)v);
    }
    if (*p == '.' && !is_sym_char((unsigned char)p[1])) {
        p++;
        Expr e = { 0, dot_sym(), 0, 0 };
        return e;
    }
    char name[512];
    if (read_name(name, sizeof name)) {
        if (*p == '@' && strncasecmp(p + 1, "PLT", 3) != 0)
            syms[sym_get("_GLOBAL_OFFSET_TABLE_")].referenced = 1;   /* as GNU as does */
        Expr e = { 0, sym_get(name), 0, 0 };
        if (*p == '@') {
            p++;
            char rel[32];
            read_name(rel, sizeof rel);
            for (char *q = rel; *q; q++) *q = (char)toupper((unsigned char)*q);
            if (!strcmp(rel, "GOTPCREL")) e.reloc = R_X86_64_GOTPCREL;
            else if (!strcmp(rel, "PLT")) e.reloc = R_X86_64_PLT32;
            else if (!strcmp(rel, "TPOFF")) e.reloc = R_X86_64_TPOFF32;
            else if (!strcmp(rel, "GOTTPOFF")) e.reloc = R_X86_64_GOTTPOFF;
            else if (!strcmp(rel, "TLSGD")) e.reloc = R_X86_64_TLSGD;
            else if (!strcmp(rel, "TLSLD")) e.reloc = R_X86_64_TLSLD;
            else if (!strcmp(rel, "DTPOFF")) e.reloc = R_X86_64_DTPOFF32;
            else if (!strcmp(rel, "GOTOFF")) e.reloc = R_X86_64_GOTOFF64;
            else if (!strcmp(rel, "GOT")) e.reloc = R_X86_64_GOT32;
            else err("모르는 재배치 '@%s'", rel);
        }
        return e;
    }
    err("식이 필요한 자리: '%s'", p);
    if (*p) p++;
    return e_const(0);
}

/* An expression that is already a number: an absolute symbol, or the
 * distance between two labels in the same fixed-size piece of a section. */
static Expr fold(Expr e)
{
    if (e.reloc) return e;
    if (e.add && syms[e.add].defined && syms[e.add].sec == SEC_ABS) {
        e.c += syms[e.add].off;
        e.add = 0;
    }
    if (e.sub && syms[e.sub].defined && syms[e.sub].sec == SEC_ABS) {
        e.c -= syms[e.sub].off;
        e.sub = 0;
    }
    if (e.add && e.sub) {
        Sym *a = &syms[e.add], *b = &syms[e.sub];
        if (a->defined && b->defined && a->sec >= 0 && a->sec == b->sec && a->frag == b->frag &&
            !a->is_set && !b->is_set) {
            e.c += a->off - b->off;
            e.add = e.sub = 0;
        }
    }
    return e;
}

static Expr combine(Expr a, Expr b, int op)
{
    if (op != '+' && op != '-') {
        a = fold(a);
        b = fold(b);
    }
    if (op == '+') {
        if (a.add && b.add) err("기호 두 개를 더할 수 없음");
        Expr r = { a.c + b.c, a.add ? a.add : b.add, a.sub ? a.sub : b.sub, a.reloc | b.reloc };
        if (a.sub && b.sub) err("식이 너무 복잡함");
        return r;
    }
    if (op == '-') {
        Expr r = a;
        r.c -= b.c;
        if (b.add) {
            if (r.sub) err("식이 너무 복잡함");
            r.sub = b.add;
        }
        if (b.sub) {
            if (r.add) err("식이 너무 복잡함");
            r.add = b.sub;
        }
        return r;
    }
    if (a.add || a.sub || b.add || b.sub) {
        err("기호로는 +, - 만 할 수 있음");
        return a;
    }
    int64_t x = a.c, y = b.c;
    switch (op) {
    case '*': return e_const(x * y);
    case '/': if (!y) { err("0으로 나눔"); return e_const(0); } return e_const(x / y);
    case '%': if (!y) { err("0으로 나눔"); return e_const(0); } return e_const(x % y);
    case '<': return e_const((int64_t)((uint64_t)x << y));
    case '>': return e_const(x >> y);
    case '&': return e_const(x & y);
    case '|': return e_const(x | y);
    case '^': return e_const(x ^ y);
    }
    return a;
}

static Expr parse_mul(void)
{
    Expr e = parse_primary();
    for (;;) {
        skip_ws();
        int op = *p;
        if (op == '*' || op == '/' || op == '%') {
            p++;
            e = combine(e, parse_primary(), op);
        } else if ((op == '<' && p[1] == '<') || (op == '>' && p[1] == '>')) {
            p += 2;
            e = combine(e, parse_primary(), op);
        } else {
            return e;
        }
    }
}

static Expr parse_add(void)
{
    Expr e = parse_mul();
    for (;;) {
        skip_ws();
        int op = *p;
        if (op != '+' && op != '-') return e;
        p++;
        e = combine(e, parse_mul(), op);
    }
}

static Expr parse_expr(void)
{
    Expr e = parse_add();
    for (;;) {
        skip_ws();
        int op = *p;
        if (op != '&' && op != '|' && op != '^') return e;
        p++;
        e = combine(e, parse_add(), op);
    }
}

/* ---------------------------------------------------------------- */
/* registers and operands                                            */

enum { R_GPR, R_XMM, R_RIP, R_SEG, R_CR, R_DR, R_ST };

typedef struct { const char *name; int num, size, cls; } RegName;

static const RegName regnames[] = {
    { "rax", 0, 8, R_GPR }, { "rcx", 1, 8, R_GPR }, { "rdx", 2, 8, R_GPR }, { "rbx", 3, 8, R_GPR },
    { "rsp", 4, 8, R_GPR }, { "rbp", 5, 8, R_GPR }, { "rsi", 6, 8, R_GPR }, { "rdi", 7, 8, R_GPR },
    { "eax", 0, 4, R_GPR }, { "ecx", 1, 4, R_GPR }, { "edx", 2, 4, R_GPR }, { "ebx", 3, 4, R_GPR },
    { "esp", 4, 4, R_GPR }, { "ebp", 5, 4, R_GPR }, { "esi", 6, 4, R_GPR }, { "edi", 7, 4, R_GPR },
    { "ax", 0, 2, R_GPR }, { "cx", 1, 2, R_GPR }, { "dx", 2, 2, R_GPR }, { "bx", 3, 2, R_GPR },
    { "sp", 4, 2, R_GPR }, { "bp", 5, 2, R_GPR }, { "si", 6, 2, R_GPR }, { "di", 7, 2, R_GPR },
    { "al", 0, 1, R_GPR }, { "cl", 1, 1, R_GPR }, { "dl", 2, 1, R_GPR }, { "bl", 3, 1, R_GPR },
    { "ah", 4, 1, R_GPR }, { "ch", 5, 1, R_GPR }, { "dh", 6, 1, R_GPR }, { "bh", 7, 1, R_GPR },
    { "spl", 4, 1, R_GPR }, { "bpl", 5, 1, R_GPR }, { "sil", 6, 1, R_GPR }, { "dil", 7, 1, R_GPR },
    { "rip", 0, 8, R_RIP }, { "fs", 4, 2, R_SEG }, { "gs", 5, 2, R_SEG },
    { "es", 0, 2, R_SEG }, { "cs", 1, 2, R_SEG }, { "ss", 2, 2, R_SEG }, { "ds", 3, 2, R_SEG },
};

static int parse_reg(const char *name, int *num, int *size, int *cls)
{
    for (size_t i = 0; i < sizeof regnames / sizeof regnames[0]; i++)
        if (!strcmp(regnames[i].name, name)) {
            *num = regnames[i].num;
            *size = regnames[i].size;
            *cls = regnames[i].cls;
            return 1;
        }
    if (name[0] == 'r' && isdigit((unsigned char)name[1])) {
        char *end;
        long n = strtol(name + 1, &end, 10);
        if (n < 8 || n > 15) return 0;
        *num = (int)n;
        *cls = R_GPR;
        if (!*end) *size = 8;
        else if (!strcmp(end, "d")) *size = 4;
        else if (!strcmp(end, "w")) *size = 2;
        else if (!strcmp(end, "b") || !strcmp(end, "l")) *size = 1;
        else return 0;
        return 1;
    }
    if ((!strncmp(name, "cr", 2) || !strncmp(name, "db", 2) || !strncmp(name, "dr", 2)) &&
        isdigit((unsigned char)name[2])) {
        char *end;
        long n = strtol(name + 2, &end, 10);
        if (*end || n < 0 || n > 15) return 0;
        *num = (int)n;
        *size = 8;
        *cls = name[0] == 'c' ? R_CR : R_DR;
        return 1;
    }
    if (!strncmp(name, "xmm", 3) && isdigit((unsigned char)name[3])) {
        char *end;
        long n = strtol(name + 3, &end, 10);
        if (*end || n < 0 || n > 15) return 0;
        *num = (int)n;
        *size = 16;
        *cls = R_XMM;
        return 1;
    }
    return 0;
}

enum { O_REG, O_IMM, O_MEM };

typedef struct {
    int kind;
    int reg, size, cls;         /* O_REG */
    Expr imm;                   /* O_IMM, or a bare symbol for branches */
    int base, index, scale;     /* O_MEM: -1 = none; base 100 = rip */
    Expr disp;
    int seg;                    /* segment override prefix byte or 0 */
    int high;                   /* %ah..%bh */
    int indirect;               /* '*' before the operand */
    int bare;                   /* a memory operand that is just an expression (no parens) */
} Op;

static int parse_operand(Op *o)
{
    memset(o, 0, sizeof *o);
    o->base = o->index = -1;
    skip_ws();
    if (*p == '*') { o->indirect = 1; p++; skip_ws(); }
    if (*p == '$') {
        p++;
        o->kind = O_IMM;
        o->imm = parse_expr();
        return 1;
    }
    if (*p == '%') {
        const char *save = p;
        p++;
        char name[16];
        size_t i = 0;
        while (isalnum((unsigned char)*p) && i + 1 < sizeof name) name[i++] = *p++;
        name[i] = 0;
        int num, size, cls;
        if (!strcmp(name, "st")) {         /* x87: %st is %st(0) */
            num = 0;
            if (*p == '(') {
                p++;
                skip_ws();
                if (*p < '0' || *p > '7') { err("x87 레지스터는 %%st(0)부터 %%st(7)까지"); return 0; }
                num = *p++ - '0';
                skip_ws();
                if (*p != ')') { err("')' 가 필요함"); return 0; }
                p++;
            }
            o->kind = O_REG;
            o->reg = num;
            o->size = 10;
            o->cls = R_ST;
            return 1;
        }
        if (!parse_reg(name, &num, &size, &cls)) {
            err("모르는 레지스터 '%%%s'", name);
            return 0;
        }
        skip_ws();
        if (cls == R_SEG && *p == ':') {
            p++;
            static const int segpfx[] = { 0x26, 0x2e, 0x36, 0x3e, 0x64, 0x65 };
            Op inner;
            if (!parse_operand(&inner)) return 0;
            if (inner.kind == O_IMM) {   /* %fs:sym is an absolute memory operand */
                err("세그먼트 뒤에 즉값을 쓸 수 없음");
                return 0;
            }
            if (inner.kind == O_REG) {
                err("세그먼트 뒤에 레지스터를 쓸 수 없음");
                return 0;
            }
            *o = inner;
            o->seg = segpfx[num];
            return 1;
        }
        (void)save;
        o->kind = O_REG;
        o->high = size == 1 && name[1] == 'h';
        o->reg = num;
        o->size = size;
        o->cls = cls;
        return 1;
    }
    /* Memory: [disp](base,index,scale) or a bare expression. */
    o->kind = O_MEM;
    if (*p != '(') o->disp = parse_expr();
    skip_ws();
    if (*p != '(') {
        o->bare = 1;
        return 1;
    }
    p++;
    skip_ws();
    if (*p == '%') {
        p++;
        char name[16];
        size_t i = 0;
        while (isalnum((unsigned char)*p) && i + 1 < sizeof name) name[i++] = *p++;
        name[i] = 0;
        int num, size, cls;
        if (!parse_reg(name, &num, &size, &cls)) { err("모르는 레지스터 '%%%s'", name); return 0; }
        if (cls == R_RIP) o->base = 100;
        else if (cls == R_GPR && size == 8) o->base = num;
        else if (cls == R_GPR && size == 2 && num == 2) o->base = 200;      /* (%dx) of in/out */
        else { err("주소에 쓸 수 없는 레지스터 '%%%s'", name); return 0; }
        skip_ws();
    }
    if (*p == ',') {
        p++;
        skip_ws();
        if (*p == '%') {
            p++;
            char name[16];
            size_t i = 0;
            while (isalnum((unsigned char)*p) && i + 1 < sizeof name) name[i++] = *p++;
            name[i] = 0;
            int num, size, cls;
            if (!parse_reg(name, &num, &size, &cls) || cls != R_GPR || size != 8 || num == 4) {
                err("색인으로 쓸 수 없는 레지스터 '%%%s'", name);
                return 0;
            }
            o->index = num;
            o->scale = 1;
            skip_ws();
        }
        if (*p == ',') {
            p++;
            Expr s = parse_expr();
            o->scale = (int)s.c;
            if (o->scale != 1 && o->scale != 2 && o->scale != 4 && o->scale != 8) err("배율은 1, 2, 4, 8 중 하나");
            if (o->index < 0) o->scale = 1;
        }
        skip_ws();
    }
    if (*p == ')') p++;
    else err("')' 가 필요함");
    return 1;
}

/* ---------------------------------------------------------------- */
/* encoding                                                          */

typedef struct {
    uint8_t b[32];
    int n;
    /* A fixup inside the instruction, relative to its start. */
    struct { int used, off, size, pcrel, sign, branch; Expr e; } fx[2];
    int nfx;
} Insn;

static void ib(Insn *in, int b) { in->b[in->n++] = (uint8_t)b; }

static void ile(Insn *in, uint64_t v, int n)
{
    for (int i = 0; i < n; i++) ib(in, (int)(uint8_t)(v >> (8 * i)));
}

static int fits8(int64_t v) { return v >= -128 && v <= 127; }
/* An immediate as the CPU sees it for an operand of `size` bytes. */
static int64_t sext(int64_t v, int size)
{
    if (size == 4) return (int32_t)v;
    if (size == 2) return (int16_t)v;
    return v;
}

static int fits32(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }
static int is_const(Expr e) { return !e.add && !e.sub && !e.reloc; }

/* Which symbols can be resolved without a relocation: locals in the
 * current section (decided after layout); here only "is it constant". */

static void imm_field(Insn *in, Expr e, int size, int sign)
{
    if (is_const(e)) {
        ile(in, (uint64_t)e.c, size);
        return;
    }
    int k = in->nfx++;
    in->fx[k].used = 1;
    in->fx[k].off = in->n;
    in->fx[k].size = size;
    in->fx[k].pcrel = 0;
    in->fx[k].sign = sign;
    in->fx[k].branch = 0;
    in->fx[k].e = e;
    ile(in, 0, size);
}

/*
 * Encode prefixes, REX, opcode, ModRM (+SIB, disp) for `reg` (the reg
 * field: a register number or an opcode extension) and `rm` (register or
 * memory operand).  `w` sets REX.W; `byteregs` says the operands are
 * 8-bit registers (spl..dil need a REX); `pfx` is a mandatory prefix
 * (0x66/0xF2/0xF3) or 0; `imm_after` is how many immediate bytes follow
 * (for RIP-relative addends).
 */
static void enc_modrm(Insn *in, int pfx, int opsize16, int w, const uint8_t *opc, int nopc,
                      int reg, int reg_is_byte, const Op *rm, int imm_after)
{
    int rex = 0x40 | (w ? 8 : 0);
    int need_rex = w;
    if (reg >= 8) { rex |= 4; need_rex = 1; }
    if (reg_is_byte && reg >= 4 && reg < 8) need_rex = 1;
    if (rm->kind == O_REG) {
        if (rm->reg >= 8) { rex |= 1; need_rex = 1; }
        if (rm->cls == R_GPR && rm->size == 1 && rm->reg >= 4 && rm->reg < 8 && !rm->high) need_rex = 1;
    } else {
        if (rm->base >= 8 && rm->base != 100) { rex |= 1; need_rex = 1; }
        if (rm->index >= 8) { rex |= 2; need_rex = 1; }
    }
    if (rm->kind == O_MEM && rm->seg) ib(in, rm->seg);
    if (opsize16) ib(in, 0x66);
    if (pfx) ib(in, pfx);
    if (need_rex) ib(in, rex);
    for (int i = 0; i < nopc; i++) ib(in, opc[i]);
    int r = reg & 7;
    if (rm->kind == O_REG) {
        ib(in, 0xC0 | (r << 3) | (rm->reg & 7));
        return;
    }
    Expr d = rm->disp;
    if (rm->base == 100) {          /* RIP-relative */
        ib(in, (r << 3) | 5);
        int k = in->nfx++;
        in->fx[k].used = 1;
        in->fx[k].off = in->n;
        in->fx[k].size = 4;
        in->fx[k].pcrel = 1;
        in->fx[k].sign = 0;
        in->fx[k].branch = 0;
        in->fx[k].e = d;
        in->fx[k].e.c -= imm_after;     /* the CPU adds the end of the instruction */
        ile(in, 0, 4);
        return;
    }
    if (rm->base < 0 && rm->index < 0) {    /* absolute: SIB with no base, no index */
        ib(in, (r << 3) | 4);
        ib(in, 0x25);
        imm_field(in, d, 4, 1);
        return;
    }
    int base = rm->base, index = rm->index;
    int mod;
    int dsize;
    if (!is_const(d)) { mod = 2; dsize = 4; }
    else if (d.c == 0 && base >= 0 && (base & 7) != 5) { mod = 0; dsize = 0; }
    else if (base >= 0 && fits8(d.c)) { mod = 1; dsize = 1; }
    else { mod = 2; dsize = 4; }
    int sib = index >= 0 || base < 0 || (base & 7) == 4;
    if (base < 0) { mod = 0; dsize = 4; }
    if (!sib) {
        ib(in, (mod << 6) | (r << 3) | (base & 7));
    } else {
        ib(in, (mod << 6) | (r << 3) | 4);
        int ss = rm->scale == 8 ? 3 : rm->scale == 4 ? 2 : rm->scale == 2 ? 1 : 0;
        ib(in, (ss << 6) | ((index >= 0 ? index : 4) & 7) << 3 | (base >= 0 ? base & 7 : 5));
    }
    if (dsize == 1) ib(in, (int)(int8_t)d.c);
    else if (dsize == 4) imm_field(in, d, 4, 1);
}

/* Condition codes. */
static int cond_code(const char *s)
{
    static const struct { const char *n; int c; } t[] = {
        { "o", 0 }, { "no", 1 }, { "b", 2 }, { "c", 2 }, { "nae", 2 }, { "ae", 3 }, { "nb", 3 }, { "nc", 3 },
        { "e", 4 }, { "z", 4 }, { "ne", 5 }, { "nz", 5 }, { "be", 6 }, { "na", 6 }, { "a", 7 }, { "nbe", 7 },
        { "s", 8 }, { "ns", 9 }, { "p", 10 }, { "pe", 10 }, { "np", 11 }, { "po", 11 },
        { "l", 12 }, { "nge", 12 }, { "ge", 13 }, { "nl", 13 }, { "le", 14 }, { "ng", 14 }, { "g", 15 }, { "nle", 15 },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, s)) return t[i].c;
    return -1;
}

static int suffix_size(char c)
{
    switch (c) {
    case 'b': return 1;
    case 'w': return 2;
    case 'l': return 4;
    case 'q': return 8;
    }
    return 0;
}

/* Operand size from a suffix or from register operands. */
static int infer_size(int sfx, Op *ops, int nops)
{
    if (sfx) return sfx;
    for (int i = nops - 1; i >= 0; i--)
        if (ops[i].kind == O_REG && ops[i].cls == R_GPR) return ops[i].size;
    return 0;
}

static void finish_insn(Insn *in)
{
    Frag *f = cur_frag();
    int64_t base = (int64_t)f->len;
    for (int k = 0; k < in->nfx; k++) {
        if (!in->fx[k].used) continue;
        int64_t end = in->n - (in->fx[k].off + in->fx[k].size);   /* bytes after the field */
        (void)end;
        add_fixup(base + in->fx[k].off, in->fx[k].size, in->fx[k].e, in->fx[k].pcrel, 0,
                  in->fx[k].sign, in->fx[k].branch);
    }
    emit_bytes(in->b, (size_t)in->n);
}

/* ---------------------------------------------------------------- */
/* x87 floating point (long double, and what C compilers use around it)  */

static int x87(Insn *in, const char *m, Op *ops, int nops)
{
    /* Memory forms: mnemonic, opcode, /digit. */
    static const struct { const char *n; uint8_t op, ext; } mem[] = {
        { "flds", 0xD9, 0 }, { "fldl", 0xDD, 0 }, { "fldt", 0xDB, 5 },
        { "filds", 0xDF, 0 }, { "fildl", 0xDB, 0 }, { "fildq", 0xDF, 5 }, { "fildll", 0xDF, 5 },
        { "fsts", 0xD9, 2 }, { "fstl", 0xDD, 2 }, { "fstps", 0xD9, 3 }, { "fstpl", 0xDD, 3 },
        { "fstpt", 0xDB, 7 }, { "fists", 0xDF, 2 }, { "fistl", 0xDB, 2 }, { "fistps", 0xDF, 3 },
        { "fistpl", 0xDB, 3 }, { "fistpq", 0xDF, 7 }, { "fistpll", 0xDF, 7 }, { "fisttps", 0xDF, 1 },
        { "fisttpl", 0xDB, 1 }, { "fisttpq", 0xDD, 1 }, { "fisttpll", 0xDD, 1 },
        { "fadds", 0xD8, 0 }, { "faddl", 0xDC, 0 }, { "fmuls", 0xD8, 1 }, { "fmull", 0xDC, 1 },
        { "fcoms", 0xD8, 2 }, { "fcoml", 0xDC, 2 }, { "fcomps", 0xD8, 3 }, { "fcompl", 0xDC, 3 },
        { "fsubs", 0xD8, 4 }, { "fsubl", 0xDC, 4 }, { "fsubrs", 0xD8, 5 }, { "fsubrl", 0xDC, 5 },
        { "fdivs", 0xD8, 6 }, { "fdivl", 0xDC, 6 }, { "fdivrs", 0xD8, 7 }, { "fdivrl", 0xDC, 7 },
        { "fiadds", 0xDE, 0 }, { "fiaddl", 0xDA, 0 }, { "fimuls", 0xDE, 1 }, { "fimull", 0xDA, 1 },
        { "ficoms", 0xDE, 2 }, { "ficoml", 0xDA, 2 }, { "ficomps", 0xDE, 3 }, { "ficompl", 0xDA, 3 },
        { "fisubs", 0xDE, 4 }, { "fisubl", 0xDA, 4 }, { "fisubrs", 0xDE, 5 }, { "fisubrl", 0xDA, 5 },
        { "fidivs", 0xDE, 6 }, { "fidivl", 0xDA, 6 }, { "fidivrs", 0xDE, 7 }, { "fidivrl", 0xDA, 7 },
        { "fnsave", 0xDD, 6 }, { "frstor", 0xDD, 4 }, { "fbld", 0xDF, 4 }, { "fbstp", 0xDF, 6 },
    };
    if (nops == 1 && ops[0].kind == O_MEM)
        for (size_t i = 0; i < sizeof mem / sizeof mem[0]; i++)
            if (!strcmp(mem[i].n, m)) {
                enc_modrm(in, 0, 0, 0, &mem[i].op, 1, mem[i].ext, 0, &ops[0], 0);
                finish_insn(in);
                return 1;
            }
    /* No operands. */
    static const struct { const char *n; uint8_t b[2]; } none[] = {
        { "fldz", { 0xD9, 0xEE } }, { "fld1", { 0xD9, 0xE8 } }, { "fldpi", { 0xD9, 0xEB } },
        { "fldl2e", { 0xD9, 0xEA } }, { "fldl2t", { 0xD9, 0xE9 } }, { "fldlg2", { 0xD9, 0xEC } },
        { "fldln2", { 0xD9, 0xED } }, { "fchs", { 0xD9, 0xE0 } }, { "fabs", { 0xD9, 0xE1 } },
        { "ftst", { 0xD9, 0xE4 } }, { "fxam", { 0xD9, 0xE5 } }, { "fsqrt", { 0xD9, 0xFA } },
        { "frndint", { 0xD9, 0xFC } }, { "fscale", { 0xD9, 0xFD } }, { "fprem", { 0xD9, 0xF8 } },
        { "fprem1", { 0xD9, 0xF5 } }, { "fsin", { 0xD9, 0xFE } }, { "fcos", { 0xD9, 0xFF } },
        { "fsincos", { 0xD9, 0xFB } }, { "fpatan", { 0xD9, 0xF3 } }, { "fptan", { 0xD9, 0xF2 } },
        { "fyl2x", { 0xD9, 0xF1 } }, { "fyl2xp1", { 0xD9, 0xF9 } }, { "f2xm1", { 0xD9, 0xF0 } },
        { "fxtract", { 0xD9, 0xF4 } }, { "fdecstp", { 0xD9, 0xF6 } }, { "fincstp", { 0xD9, 0xF7 } },
        { "fninit", { 0xDB, 0xE3 } }, { "fnclex", { 0xDB, 0xE2 } }, { "fucompp", { 0xDA, 0xE9 } },
        { "fcompp", { 0xDE, 0xD9 } }, { "fnop", { 0xD9, 0xD0 } },
        { "faddp", { 0xDE, 0xC1 } }, { "fmulp", { 0xDE, 0xC9 } }, { "fsubp", { 0xDE, 0xE1 } },
        { "fsubrp", { 0xDE, 0xE9 } }, { "fdivp", { 0xDE, 0xF1 } }, { "fdivrp", { 0xDE, 0xF9 } },
        { "fxch", { 0xD9, 0xC9 } }, { "fucom", { 0xDD, 0xE1 } }, { "fucomp", { 0xDD, 0xE9 } },
        { "fcom", { 0xD8, 0xD1 } }, { "fcomp", { 0xD8, 0xD9 } },
    };
    if (nops == 0)
        for (size_t i = 0; i < sizeof none / sizeof none[0]; i++)
            if (!strcmp(none[i].n, m)) {
                ib(in, none[i].b[0]);
                ib(in, none[i].b[1]);
                finish_insn(in);
                return 1;
            }
    if (!strcmp(m, "fwait") || !strcmp(m, "wait")) {
        ib(in, 0x9B);
        finish_insn(in);
        return 1;
    }
    for (int i = 0; i < nops; i++)
        if (ops[i].kind != O_REG || ops[i].cls != R_ST) return 0;
    if (nops == 0) return 0;
    /* One %st(i) operand, or %st(i) and %st. */
    static const struct { const char *n; uint8_t op, base; } one[] = {
        { "fld", 0xD9, 0xC0 }, { "fst", 0xDD, 0xD0 }, { "fstp", 0xDD, 0xD8 }, { "fxch", 0xD9, 0xC8 },
        { "fucom", 0xDD, 0xE0 }, { "fucomp", 0xDD, 0xE8 }, { "fcom", 0xD8, 0xD0 }, { "fcomp", 0xD8, 0xD8 },
        { "ffree", 0xDD, 0xC0 }, { "fucomi", 0xDB, 0xE8 }, { "fucomip", 0xDF, 0xE8 },
        { "fcomi", 0xDB, 0xF0 }, { "fcomip", 0xDF, 0xF0 }, { "fcmovb", 0xDA, 0xC0 }, { "fcmove", 0xDA, 0xC8 },
        { "fcmovbe", 0xDA, 0xD0 }, { "fcmovu", 0xDA, 0xD8 }, { "fcmovnb", 0xDB, 0xC0 },
        { "fcmovne", 0xDB, 0xC8 }, { "fcmovnbe", 0xDB, 0xD0 }, { "fcmovnu", 0xDB, 0xD8 },
    };
    for (size_t i = 0; i < sizeof one / sizeof one[0]; i++)
        if (!strcmp(one[i].n, m)) {
            if (nops == 2 && ops[1].reg != 0) return 0;
            ib(in, one[i].op);
            ib(in, one[i].base + ops[0].reg);
            finish_insn(in);
            return 1;
        }
    /* Arithmetic between %st and %st(i).  As in GNU as (and the System V
     * assembler before it), fsub/fdiv with %st(i) as the destination use
     * the same second-byte base as with %st as the destination. */
    static const struct { const char *n; uint8_t base; } ar[] = {
        { "fadd", 0xC0 }, { "fmul", 0xC8 }, { "fsub", 0xE0 }, { "fsubr", 0xE8 },
        { "fdiv", 0xF0 }, { "fdivr", 0xF8 },
    };
    size_t ml = strlen(m);
    int pop = ml > 2 && m[ml - 1] == 'p';
    for (size_t i = 0; i < sizeof ar / sizeof ar[0]; i++) {
        size_t al = strlen(ar[i].n);
        if (strncmp(ar[i].n, m, al) || ml != al + (size_t)pop) continue;
        int sti;
        uint8_t op;
        if (nops == 1) {                    /* fadd %st(i): %st(i) to %st */
            sti = ops[0].reg;
            op = pop ? 0xDE : 0xD8;
        } else if (ops[1].reg == 0 && !pop) {
            sti = ops[0].reg;               /* %st(i), %st */
            op = 0xD8;
        } else if (ops[0].reg == 0) {
            sti = ops[1].reg;               /* %st, %st(i) */
            op = pop ? 0xDE : 0xDC;
        } else {
            return 0;
        }
        ib(in, op);
        ib(in, ar[i].base + sti);
        finish_insn(in);
        return 1;
    }
    return 0;
}

/* ALU group: add or adc sbb and sub xor cmp. */
static int alu_index(const char *m)
{
    static const char *n[] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
    for (int i = 0; i < 8; i++)
        if (!strcmp(m, n[i])) return i;
    return -1;
}

static int shift_index(const char *m)
{
    static const struct { const char *n; int i; } t[] = {
        { "rol", 0 }, { "ror", 1 }, { "rcl", 2 }, { "rcr", 3 }, { "shl", 4 }, { "sal", 4 }, { "shr", 5 }, { "sar", 7 },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(m, t[i].n)) return t[i].i;
    return -1;
}

static int unary_index(const char *m, int *opbase)
{
    /* F6/F7 group 3, FE/FF group 4/5 */
    static const struct { const char *n; int ext, grp; } t[] = {
        { "not", 2, 3 }, { "neg", 3, 3 }, { "mul", 4, 3 }, { "div", 6, 3 }, { "idiv", 7, 3 },
        { "inc", 0, 4 }, { "dec", 1, 4 },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(m, t[i].n)) {
            *opbase = t[i].grp == 3 ? 0xF6 : 0xFE;
            return t[i].ext;
        }
    return -1;
}

typedef struct { const char *n; int pfx; uint8_t op[3]; int nop; int w; } SseOp;

/* SSE instructions of the form "op xmm/mem, xmm". */
static const SseOp sse_rr[] = {
    { "addsd", 0xF2, { 0x0F, 0x58 }, 2, 0 }, { "mulsd", 0xF2, { 0x0F, 0x59 }, 2, 0 },
    { "subsd", 0xF2, { 0x0F, 0x5C }, 2, 0 }, { "divsd", 0xF2, { 0x0F, 0x5E }, 2, 0 },
    { "minsd", 0xF2, { 0x0F, 0x5D }, 2, 0 }, { "maxsd", 0xF2, { 0x0F, 0x5F }, 2, 0 },
    { "sqrtsd", 0xF2, { 0x0F, 0x51 }, 2, 0 },
    { "addss", 0xF3, { 0x0F, 0x58 }, 2, 0 }, { "mulss", 0xF3, { 0x0F, 0x59 }, 2, 0 },
    { "subss", 0xF3, { 0x0F, 0x5C }, 2, 0 }, { "divss", 0xF3, { 0x0F, 0x5E }, 2, 0 },
    { "minss", 0xF3, { 0x0F, 0x5D }, 2, 0 }, { "maxss", 0xF3, { 0x0F, 0x5F }, 2, 0 },
    { "sqrtss", 0xF3, { 0x0F, 0x51 }, 2, 0 },
    { "ucomisd", 0x66, { 0x0F, 0x2E }, 2, 0 }, { "comisd", 0x66, { 0x0F, 0x2F }, 2, 0 },
    { "ucomiss", 0, { 0x0F, 0x2E }, 2, 0 }, { "comiss", 0, { 0x0F, 0x2F }, 2, 0 },
    { "cvtsd2ss", 0xF2, { 0x0F, 0x5A }, 2, 0 }, { "cvtss2sd", 0xF3, { 0x0F, 0x5A }, 2, 0 },
    { "pxor", 0x66, { 0x0F, 0xEF }, 2, 0 }, { "xorpd", 0x66, { 0x0F, 0x57 }, 2, 0 },
    { "xorps", 0, { 0x0F, 0x57 }, 2, 0 }, { "andpd", 0x66, { 0x0F, 0x54 }, 2, 0 },
    { "andps", 0, { 0x0F, 0x54 }, 2, 0 }, { "andnpd", 0x66, { 0x0F, 0x55 }, 2, 0 },
    { "andnps", 0, { 0x0F, 0x55 }, 2, 0 }, { "orpd", 0x66, { 0x0F, 0x56 }, 2, 0 },
    { "orps", 0, { 0x0F, 0x56 }, 2, 0 }, { "unpcklpd", 0x66, { 0x0F, 0x14 }, 2, 0 },
    { "unpcklps", 0, { 0x0F, 0x14 }, 2, 0 }, { "unpckhpd", 0x66, { 0x0F, 0x15 }, 2, 0 },
    { "addpd", 0x66, { 0x0F, 0x58 }, 2, 0 }, { "mulpd", 0x66, { 0x0F, 0x59 }, 2, 0 },
    { "subpd", 0x66, { 0x0F, 0x5C }, 2, 0 }, { "divpd", 0x66, { 0x0F, 0x5E }, 2, 0 },
    { "addps", 0, { 0x0F, 0x58 }, 2, 0 }, { "mulps", 0, { 0x0F, 0x59 }, 2, 0 },
    { "subps", 0, { 0x0F, 0x5C }, 2, 0 }, { "divps", 0, { 0x0F, 0x5E }, 2, 0 },
    { "paddq", 0x66, { 0x0F, 0xD4 }, 2, 0 }, { "psubq", 0x66, { 0x0F, 0xFB }, 2, 0 },
    { "paddd", 0x66, { 0x0F, 0xFE }, 2, 0 }, { "pand", 0x66, { 0x0F, 0xDB }, 2, 0 },
    { "por", 0x66, { 0x0F, 0xEB }, 2, 0 }, { "punpcklqdq", 0x66, { 0x0F, 0x6C }, 2, 0 },
    { "pcmpeqb", 0x66, { 0x0F, 0x74 }, 2, 0 }, { "pcmpeqd", 0x66, { 0x0F, 0x76 }, 2, 0 },
    { "punpckldq", 0x66, { 0x0F, 0x62 }, 2, 0 }, { "punpcklbw", 0x66, { 0x0F, 0x60 }, 2, 0 },
    { "punpcklwd", 0x66, { 0x0F, 0x61 }, 2, 0 }, { "cvtpd2dq", 0xF2, { 0x0F, 0xE6 }, 2, 0 },
    { "cvttpd2dq", 0x66, { 0x0F, 0xE6 }, 2, 0 }, { "cvtdq2ps", 0, { 0x0F, 0x5B }, 2, 0 },
    { "cvttps2dq", 0xF3, { 0x0F, 0x5B }, 2, 0 }, { "psubd", 0x66, { 0x0F, 0xFA }, 2, 0 },
    { "pcmpgtd", 0x66, { 0x0F, 0x66 }, 2, 0 }, { "pandn", 0x66, { 0x0F, 0xDF }, 2, 0 },
    { "punpckhwd", 0x66, { 0x0F, 0x69 }, 2, 0 }, { "punpckhqdq", 0x66, { 0x0F, 0x6D }, 2, 0 },
    { "punpckhbw", 0x66, { 0x0F, 0x68 }, 2, 0 }, { "punpckhdq", 0x66, { 0x0F, 0x6A }, 2, 0 },
    { "psadbw", 0x66, { 0x0F, 0xF6 }, 2, 0 }, { "paddb", 0x66, { 0x0F, 0xFC }, 2, 0 },
    { "paddw", 0x66, { 0x0F, 0xFD }, 2, 0 }, { "psubb", 0x66, { 0x0F, 0xF8 }, 2, 0 },
    { "psubw", 0x66, { 0x0F, 0xF9 }, 2, 0 }, { "pcmpeqw", 0x66, { 0x0F, 0x75 }, 2, 0 },
    { "pcmpgtb", 0x66, { 0x0F, 0x64 }, 2, 0 }, { "pminub", 0x66, { 0x0F, 0xDA }, 2, 0 },
    { "pmaxub", 0x66, { 0x0F, 0xDE }, 2, 0 }, { "pmullw", 0x66, { 0x0F, 0xD5 }, 2, 0 },
    { "pmuludq", 0x66, { 0x0F, 0xF4 }, 2, 0 },
    { "packuswb", 0x66, { 0x0F, 0x67 }, 2, 0 }, { "packsswb", 0x66, { 0x0F, 0x63 }, 2, 0 },
    { "pshufb", 0x66, { 0x0F, 0x38, 0x00 }, 3, 0 }, { "pminsd", 0x66, { 0x0F, 0x38, 0x39 }, 3, 0 },
    { "pmaxsd", 0x66, { 0x0F, 0x38, 0x3D }, 3, 0 }, { "pmulld", 0x66, { 0x0F, 0x38, 0x40 }, 3, 0 },
    { "pmovmskb", 0x66, { 0x0F, 0xD7 }, 2, 0 }, { "cvtdq2pd", 0xF3, { 0x0F, 0xE6 }, 2, 0 },
    { "cvtps2pd", 0, { 0x0F, 0x5A }, 2, 0 }, { "cvtpd2ps", 0x66, { 0x0F, 0x5A }, 2, 0 },
    { "movmskpd", 0x66, { 0x0F, 0x50 }, 2, 0 }, { "movmskps", 0, { 0x0F, 0x50 }, 2, 0 },
};

/* Moves: load form (mem/xmm -> xmm) and store form (xmm -> mem). */
static const struct { const char *n; int pfx; uint8_t ld, st; } sse_mov[] = {
    { "movsd", 0xF2, 0x10, 0x11 }, { "movss", 0xF3, 0x10, 0x11 },
    { "movapd", 0x66, 0x28, 0x29 }, { "movaps", 0, 0x28, 0x29 },
    { "movupd", 0x66, 0x10, 0x11 }, { "movups", 0, 0x10, 0x11 },
    { "movdqa", 0x66, 0x6F, 0x7F }, { "movdqu", 0xF3, 0x6F, 0x7F },
    { "movlpd", 0x66, 0x12, 0x13 }, { "movhpd", 0x66, 0x16, 0x17 },
    { "movlps", 0, 0x12, 0x13 }, { "movhps", 0, 0x16, 0x17 },
};

static void too_many(const char *m) { err("'%s' 의 피연산자가 맞지 않음", m); }

static void branch(int bop, Expr target)
{
    Frag *f = cur_frag();
    f->vkind = V_BRANCH;
    f->bop = bop;
    f->target = target;
    f->line = src_line;
    if (target.add) syms[target.add].referenced = 1;
    new_frag(&secs[cur]);
}

static void encode(const char *mn, Op *ops, int nops)
{
    Insn in;
    memset(&in, 0, sizeof in);
    char m[64];
    snprintf(m, sizeof m, "%s", mn);
    size_t ml = strlen(m);

    /* ---- no operands ---- */
    static const struct { const char *n; uint8_t b[4]; int nb; } simple[] = {
        { "ret", { 0xC3 }, 1 }, { "retq", { 0xC3 }, 1 }, { "leave", { 0xC9 }, 1 }, { "leaveq", { 0xC9 }, 1 },
        { "cqto", { 0x48, 0x99 }, 2 }, { "cqo", { 0x48, 0x99 }, 2 }, { "cltq", { 0x48, 0x98 }, 2 },
        { "cdqe", { 0x48, 0x98 }, 2 }, { "cltd", { 0x99 }, 1 }, { "cdq", { 0x99 }, 1 },
        { "cwtl", { 0x98 }, 1 }, { "cwde", { 0x98 }, 1 }, { "cbtw", { 0x66, 0x98 }, 2 },
        { "nop", { 0x90 }, 1 }, { "hlt", { 0xF4 }, 1 }, { "ud2", { 0x0F, 0x0B }, 2 },
        { "syscall", { 0x0F, 0x05 }, 2 }, { "int3", { 0xCC }, 1 }, { "pause", { 0xF3, 0x90 }, 2 },
        { "cld", { 0xFC }, 1 }, { "std", { 0xFD }, 1 }, { "cpuid", { 0x0F, 0xA2 }, 2 },
        { "rdtsc", { 0x0F, 0x31 }, 2 }, { "mfence", { 0x0F, 0xAE, 0xF0 }, 3 },
        { "lfence", { 0x0F, 0xAE, 0xE8 }, 3 }, { "sfence", { 0x0F, 0xAE, 0xF8 }, 3 },
        { "endbr64", { 0xF3, 0x0F, 0x1E, 0xFA }, 4 },
        { "movsb", { 0xA4 }, 1 }, { "movsw", { 0x66, 0xA5 }, 2 }, { "movsl", { 0xA5 }, 1 },
        { "movsq", { 0x48, 0xA5 }, 2 }, { "stosb", { 0xAA }, 1 }, { "stosw", { 0x66, 0xAB }, 2 },
        { "stosl", { 0xAB }, 1 }, { "stosq", { 0x48, 0xAB }, 2 }, { "lodsb", { 0xAC }, 1 },
        { "lodsq", { 0x48, 0xAD }, 2 }, { "cmpsb", { 0xA6 }, 1 }, { "cmpsw", { 0x66, 0xA7 }, 2 },
        { "cmpsl", { 0xA7 }, 1 }, { "cmpsq", { 0x48, 0xA7 }, 2 }, { "scasb", { 0xAE }, 1 },
        { "scasw", { 0x66, 0xAF }, 2 }, { "scasl", { 0xAF }, 1 }, { "scasq", { 0x48, 0xAF }, 2 },
        { "lodsw", { 0x66, 0xAD }, 2 }, { "lodsl", { 0xAD }, 1 },
        { "cli", { 0xFA }, 1 }, { "sti", { 0xFB }, 1 }, { "pushfq", { 0x9C }, 1 }, { "pushf", { 0x9C }, 1 },
        { "popfq", { 0x9D }, 1 }, { "popf", { 0x9D }, 1 }, { "rdmsr", { 0x0F, 0x32 }, 2 },
        { "wrmsr", { 0x0F, 0x30 }, 2 }, { "lretq", { 0x48, 0xCB }, 2 }, { "lret", { 0xCB }, 1 },
        { "iretq", { 0x48, 0xCF }, 2 }, { "swapgs", { 0x0F, 0x01, 0xF8 }, 3 },
        { "xsetbv", { 0x0F, 0x01, 0xD1 }, 3 }, { "xgetbv", { 0x0F, 0x01, 0xD0 }, 3 },
        { "rdtscp", { 0x0F, 0x01, 0xF9 }, 3 }, { "sysretq", { 0x48, 0x0F, 0x07 }, 3 },
        { "fninit", { 0xDB, 0xE3 }, 2 }, { "clts", { 0x0F, 0x06 }, 2 }, { "wbinvd", { 0x0F, 0x09 }, 2 },
        { "int1", { 0xF1 }, 1 }, { "cmc", { 0xF5 }, 1 }, { "clc", { 0xF8 }, 1 }, { "stc", { 0xF9 }, 1 },
        { "sahf", { 0x9E }, 1 }, { "lahf", { 0x9F }, 1 }, { "fwait", { 0x9B }, 1 }, { "wait", { 0x9B }, 1 },
    };
    if (nops == 0) {
        for (size_t i = 0; i < sizeof simple / sizeof simple[0]; i++)
            if (!strcmp(simple[i].n, m)) {
                emit_bytes(simple[i].b, (size_t)simple[i].nb);
                return;
            }
    }

    /* ---- branches ---- */
    if (!strcmp(m, "jmp") || !strcmp(m, "jmpq") || !strcmp(m, "call") || !strcmp(m, "callq")) {
        int is_call = m[0] == 'c';
        if (nops != 1) { too_many(m); return; }
        if (ops[0].indirect || ops[0].kind == O_REG) {
            Op rm = ops[0];
            if (rm.kind == O_MEM && rm.bare) { /* *sym: absolute */ }
            uint8_t opc = 0xFF;
            enc_modrm(&in, 0, 0, 0, &opc, 1, is_call ? 2 : 4, 0, &rm, 0);
            finish_insn(&in);
            return;
        }
        Expr t = ops[0].kind == O_MEM ? ops[0].disp : ops[0].imm;
        if (is_call) {
            ib(&in, 0xE8);
            int k = in.nfx++;
            in.fx[k].used = 1;
            in.fx[k].off = 1;
            in.fx[k].size = 4;
            in.fx[k].pcrel = 1;
            in.fx[k].branch = 1;
            in.fx[k].e = t;
            ile(&in, 0, 4);
            finish_insn(&in);
            return;
        }
        branch(-1, t);
        return;
    }
    if (m[0] == 'j' && nops == 1 && !ops[0].indirect) {
        int cc = cond_code(m + 1);
        if (cc >= 0) {
            branch(cc, ops[0].kind == O_MEM ? ops[0].disp : ops[0].imm);
            return;
        }
        if (!strcmp(m, "jrcxz")) err("jrcxz 는 아직 안 됨");
    }

    /* ---- setcc, cmovcc ---- */
    if (!strncmp(m, "set", 3) && nops == 1) {
        int cc = cond_code(m + 3);
        if (cc < 0 && ml > 4 && m[ml - 1] == 'b') { m[ml - 1] = 0; cc = cond_code(m + 3); }
        if (cc >= 0) {
            uint8_t opc[2] = { 0x0F, (uint8_t)(0x90 + cc) };
            enc_modrm(&in, 0, 0, 0, opc, 2, 0, 0, &ops[0], 0);
            finish_insn(&in);
            return;
        }
    }
    if (!strncmp(m, "cmov", 4) && nops == 2) {
        int cc = cond_code(m + 4);
        int sz = 0;
        if (cc < 0 && ml > 5) {
            sz = suffix_size(m[ml - 1]);
            m[ml - 1] = 0;
            cc = cond_code(m + 4);
        }
        if (cc >= 0) {
            sz = infer_size(sz, ops, nops);
            uint8_t opc[2] = { 0x0F, (uint8_t)(0x40 + cc) };
            enc_modrm(&in, 0, sz == 2, sz == 8, opc, 2, ops[1].reg, 0, &ops[0], 0);
            finish_insn(&in);
            return;
        }
    }

    /* ---- SSE ---- */
    for (size_t i = 0; i < sizeof sse_rr / sizeof sse_rr[0]; i++)
        if (!strcmp(sse_rr[i].n, m)) {
            if (nops != 2 || ops[1].kind != O_REG) { too_many(m); return; }
            if (!strcmp(m, "pmovmskb") || !strncmp(m, "movmsk", 6)) {
                enc_modrm(&in, sse_rr[i].pfx, 0, 0, sse_rr[i].op, sse_rr[i].nop, ops[1].reg, 0, &ops[0], 0);
            } else {
                enc_modrm(&in, sse_rr[i].pfx, 0, sse_rr[i].w, sse_rr[i].op, sse_rr[i].nop, ops[1].reg, 0, &ops[0], 0);
            }
            finish_insn(&in);
            return;
        }
    for (size_t i = 0; i < sizeof sse_mov / sizeof sse_mov[0]; i++)
        if (!strcmp(sse_mov[i].n, m) && nops == 2) {
            uint8_t opc[2] = { 0x0F, 0 };
            if (ops[1].kind == O_REG && ops[1].cls == R_XMM) {
                opc[1] = sse_mov[i].ld;
                enc_modrm(&in, sse_mov[i].pfx, 0, 0, opc, 2, ops[1].reg, 0, &ops[0], 0);
            } else if (ops[0].kind == O_REG && ops[0].cls == R_XMM) {
                opc[1] = sse_mov[i].st;
                enc_modrm(&in, sse_mov[i].pfx, 0, 0, opc, 2, ops[0].reg, 0, &ops[1], 0);
            } else {
                too_many(m);
                return;
            }
            finish_insn(&in);
            return;
        }
    /* Conversions between integer registers and xmm. */
    if (!strncmp(m, "cvtsi2sd", 8) || !strncmp(m, "cvtsi2ss", 8)) {
        int pfx = m[7] == 'd' ? 0xF2 : 0xF3;
        int sz = m[8] ? suffix_size(m[8]) : (ops[0].kind == O_REG ? ops[0].size : 4);
        uint8_t opc[2] = { 0x0F, 0x2A };
        if (nops != 2) { too_many(m); return; }
        enc_modrm(&in, pfx, 0, sz == 8, opc, 2, ops[1].reg, 0, &ops[0], 0);
        finish_insn(&in);
        return;
    }
    if (!strncmp(m, "cvttsd2si", 9) || !strncmp(m, "cvtsd2si", 8) || !strncmp(m, "cvttss2si", 9) ||
        !strncmp(m, "cvtss2si", 8)) {
        int trunc = m[3] == 't';
        const char *rest = m + (trunc ? 4 : 3);
        int pfx = rest[1] == 'd' ? 0xF2 : 0xF3;
        char last = m[ml - 1];
        int sz = (last == 'q' || last == 'l') ? suffix_size(last) : ops[1].size;
        uint8_t opc[2] = { 0x0F, (uint8_t)(trunc ? 0x2C : 0x2D) };
        if (nops != 2) { too_many(m); return; }
        enc_modrm(&in, pfx, 0, sz == 8, opc, 2, ops[1].reg, 0, &ops[0], 0);
        finish_insn(&in);
        return;
    }
    {
        /* SSE compares: cmpss/cmpsd/cmpps/cmppd $pred, and the named forms
         * cmp<pred>ss ... with the predicate in the mnemonic.  A plain
         * cmpsd with no xmm operands is the string compare, handled later. */
        static const char *const preds[] = { "eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord" };
        size_t ml2 = strlen(m);
        if (ml2 >= 5 && !strncmp(m, "cmp", 3) && (m[ml2 - 2] == 's' || m[ml2 - 2] == 'p') &&
            (m[ml2 - 1] == 's' || m[ml2 - 1] == 'd') && nops >= 2 && ops[nops - 1].kind == O_REG &&
            ops[nops - 1].cls == R_XMM) {
            int pred = -1;
            size_t plen = ml2 - 5;
            if (plen == 0) {
                if (nops == 3 && ops[0].kind == O_IMM) pred = (int)ops[0].imm.c;
            } else {
                for (int k = 0; k < 8; k++)
                    if (strlen(preds[k]) == plen && !strncmp(m + 3, preds[k], plen)) pred = k;
            }
            if (pred >= 0 && nops == (plen == 0 ? 3 : 2)) {
                char t = m[ml2 - 2], w = m[ml2 - 1];
                int pfx = t == 'p' ? (w == 'd' ? 0x66 : 0) : (w == 'd' ? 0xF2 : 0xF3);
                uint8_t opc[2] = { 0x0F, 0xC2 };
                enc_modrm(&in, pfx, 0, 0, opc, 2, ops[nops - 1].reg, 0, &ops[nops - 2], 1);
                ib(&in, pred);
                finish_insn(&in);
                return;
            }
        }
    }
    if (!strcmp(m, "pinsrw") || !strcmp(m, "pextrw") || !strcmp(m, "pshufd") || !strcmp(m, "shufps") ||
        !strcmp(m, "shufpd")) {
        if (nops != 3 || ops[0].kind != O_IMM) { too_many(m); return; }
        int pfx = !strcmp(m, "shufps") ? 0 : 0x66;
        uint8_t opc[2] = { 0x0F, (uint8_t)(m[1] == 'i' ? 0xC4 : m[1] == 'e' ? 0xC5 : m[1] == 's' ? 0x70 : 0xC6) };
        enc_modrm(&in, pfx, 0, 0, opc, 2, ops[2].reg, 0, &ops[1], 1);
        ib(&in, (int)ops[0].imm.c);
        finish_insn(&in);
        return;
    }
    {
        /* Packed shifts: by an immediate (group 12/13/14) or by an xmm register. */
        static const struct { const char *n; uint8_t grp, ext, rr; } psh[] = {
            { "psrlw", 0x71, 2, 0xD1 }, { "psraw", 0x71, 4, 0xE1 }, { "psllw", 0x71, 6, 0xF1 },
            { "psrld", 0x72, 2, 0xD2 }, { "psrad", 0x72, 4, 0xE2 }, { "pslld", 0x72, 6, 0xF2 },
            { "psrlq", 0x73, 2, 0xD3 }, { "psllq", 0x73, 6, 0xF3 },
            { "psrldq", 0x73, 3, 0 }, { "pslldq", 0x73, 7, 0 },
        };
        for (size_t i = 0; i < sizeof psh / sizeof psh[0]; i++)
            if (!strcmp(psh[i].n, m)) {
                if (nops != 2 || ops[1].kind != O_REG) { too_many(m); return; }
                if (ops[0].kind == O_IMM) {
                    uint8_t opc[2] = { 0x0F, psh[i].grp };
                    enc_modrm(&in, 0x66, 0, 0, opc, 2, psh[i].ext, 0, &ops[1], 1);
                    ib(&in, (int)ops[0].imm.c);
                } else {
                    uint8_t opc[2] = { 0x0F, psh[i].rr };
                    enc_modrm(&in, 0x66, 0, 0, opc, 2, ops[1].reg, 0, &ops[0], 0);
                }
                finish_insn(&in);
                return;
            }
    }
    if (!strcmp(m, "roundsd") || !strcmp(m, "roundss")) {
        if (nops != 3 || ops[0].kind != O_IMM) { too_many(m); return; }
        uint8_t opc[3] = { 0x0F, 0x3A, (uint8_t)(m[6] == 'd' ? 0x0B : 0x0A) };
        enc_modrm(&in, 0x66, 0, 0, opc, 3, ops[2].reg, 0, &ops[1], 1);
        ib(&in, (int)ops[0].imm.c);
        finish_insn(&in);
        return;
    }
    if ((!strcmp(m, "movq") || !strcmp(m, "movd")) && nops == 2 &&
        ((ops[0].kind == O_REG && ops[0].cls == R_XMM) || (ops[1].kind == O_REG && ops[1].cls == R_XMM))) {
        int q = m[3] == 'q';
        if (ops[1].kind == O_REG && ops[1].cls == R_XMM) {
            if (ops[0].kind == O_REG && ops[0].cls == R_XMM) {            /* xmm -> xmm */
                uint8_t opc[2] = { 0x0F, 0x7E };
                enc_modrm(&in, 0xF3, 0, 0, opc, 2, ops[1].reg, 0, &ops[0], 0);
            } else if (ops[0].kind == O_MEM && q) {                       /* mem -> xmm */
                uint8_t opc[2] = { 0x0F, 0x7E };
                enc_modrm(&in, 0xF3, 0, 0, opc, 2, ops[1].reg, 0, &ops[0], 0);
            } else {                                                      /* gpr/mem32 -> xmm */
                uint8_t opc[2] = { 0x0F, 0x6E };
                enc_modrm(&in, 0x66, 0, q, opc, 2, ops[1].reg, 0, &ops[0], 0);
            }
        } else {
            if (ops[1].kind == O_MEM && q) {                              /* xmm -> mem */
                uint8_t opc[2] = { 0x0F, 0xD6 };
                enc_modrm(&in, 0x66, 0, 0, opc, 2, ops[0].reg, 0, &ops[1], 0);
            } else {                                                      /* xmm -> gpr/mem32 */
                uint8_t opc[2] = { 0x0F, 0x7E };
                enc_modrm(&in, 0x66, 0, q, opc, 2, ops[0].reg, 0, &ops[1], 0);
            }
        }
        finish_insn(&in);
        return;
    }

    /* ---- movabs ---- */
    if (!strncmp(m, "movabs", 6) && nops == 2 && (ops[0].kind == O_MEM || ops[1].kind == O_MEM)) {
        /* 64-bit absolute address to or from the accumulator. */
        int load = ops[0].kind == O_MEM;
        Op *mem = load ? &ops[0] : &ops[1], *acc = load ? &ops[1] : &ops[0];
        int asz = m[6] ? suffix_size(m[6]) : acc->size;
        if (acc->kind != O_REG || acc->reg != 0 || !mem->bare) { too_many(m); return; }
        if (asz == 2) ib(&in, 0x66);
        if (asz == 8) ib(&in, 0x48);
        ib(&in, (load ? 0xA0 : 0xA2) + (asz == 1 ? 0 : 1));
        imm_field(&in, mem->disp, 8, 0);
        finish_insn(&in);
        return;
    }
    if (!strcmp(m, "movabsq") || !strcmp(m, "movabs")) {
        if (nops != 2 || ops[1].kind != O_REG || ops[0].kind != O_IMM) { too_many(m); return; }
        int r = ops[1].reg;
        ib(&in, 0x48 | (r >= 8 ? 1 : 0));
        ib(&in, 0xB8 + (r & 7));
        imm_field(&in, ops[0].imm, 8, 0);
        finish_insn(&in);
        return;
    }

    /* ---- moves with extension ---- */
    static const struct { const char *n; int from, to; uint8_t op[2]; int nop; } ext[] = {
        { "movzbq", 1, 8, { 0x0F, 0xB6 }, 2 }, { "movzbl", 1, 4, { 0x0F, 0xB6 }, 2 },
        { "movzbw", 1, 2, { 0x0F, 0xB6 }, 2 }, { "movzwq", 2, 8, { 0x0F, 0xB7 }, 2 },
        { "movzwl", 2, 4, { 0x0F, 0xB7 }, 2 }, { "movsbq", 1, 8, { 0x0F, 0xBE }, 2 },
        { "movsbl", 1, 4, { 0x0F, 0xBE }, 2 }, { "movsbw", 1, 2, { 0x0F, 0xBE }, 2 },
        { "movswq", 2, 8, { 0x0F, 0xBF }, 2 }, { "movswl", 2, 4, { 0x0F, 0xBF }, 2 },
        { "movslq", 4, 8, { 0x63 }, 1 },
    };
    for (size_t i = 0; i < sizeof ext / sizeof ext[0]; i++)
        if (!strcmp(ext[i].n, m)) {
            if (nops != 2 || ops[1].kind != O_REG) { too_many(m); return; }
            enc_modrm(&in, 0, ext[i].to == 2, ext[i].to == 8, ext[i].op, ext[i].nop, ops[1].reg,
                      0, &ops[0], 0);
            if (ops[0].kind == O_REG && ext[i].from == 1 && ops[0].reg >= 4 && ops[0].reg < 8 &&
                !(in.b[0] & 0x40)) {
                /* spl..dil need a REX: re-encode with one */
            }
            finish_insn(&in);
            return;
        }

    /* ---- system instructions with one memory or register operand ---- */
    static const struct { const char *n; int w; uint8_t op[2]; int nop, ext; } sysm[] = {
        { "invlpg", 0, { 0x0F, 0x01 }, 2, 7 }, { "lgdt", 0, { 0x0F, 0x01 }, 2, 2 },
        { "lidt", 0, { 0x0F, 0x01 }, 2, 3 }, { "sgdt", 0, { 0x0F, 0x01 }, 2, 0 },
        { "sidt", 0, { 0x0F, 0x01 }, 2, 1 }, { "lgdtq", 0, { 0x0F, 0x01 }, 2, 2 },
        { "lidtq", 0, { 0x0F, 0x01 }, 2, 3 }, { "ltr", 0, { 0x0F, 0x00 }, 2, 3 },
        { "ltrw", 0, { 0x0F, 0x00 }, 2, 3 }, { "lldt", 0, { 0x0F, 0x00 }, 2, 2 },
        { "stmxcsr", 0, { 0x0F, 0xAE }, 2, 3 }, { "ldmxcsr", 0, { 0x0F, 0xAE }, 2, 2 },
        { "fxsave", 0, { 0x0F, 0xAE }, 2, 0 }, { "fxrstor", 0, { 0x0F, 0xAE }, 2, 1 },
        { "fxsave64", 1, { 0x0F, 0xAE }, 2, 0 }, { "fxrstor64", 1, { 0x0F, 0xAE }, 2, 1 },
        { "xsave", 0, { 0x0F, 0xAE }, 2, 4 }, { "xrstor", 0, { 0x0F, 0xAE }, 2, 5 },
        { "xsave64", 1, { 0x0F, 0xAE }, 2, 4 }, { "xrstor64", 1, { 0x0F, 0xAE }, 2, 5 },
        { "fnstcw", 0, { 0xD9 }, 1, 7 }, { "fldcw", 0, { 0xD9 }, 1, 5 },
        { "fnstenv", 0, { 0xD9 }, 1, 6 }, { "fldenv", 0, { 0xD9 }, 1, 4 },
        { "prefetcht0", 0, { 0x0F, 0x18 }, 2, 1 }, { "prefetcht1", 0, { 0x0F, 0x18 }, 2, 2 },
        { "prefetcht2", 0, { 0x0F, 0x18 }, 2, 3 }, { "prefetchnta", 0, { 0x0F, 0x18 }, 2, 0 },
        { "clflush", 0, { 0x0F, 0xAE }, 2, 7 },
    };
    for (size_t i = 0; i < sizeof sysm / sizeof sysm[0]; i++)
        if (!strcmp(sysm[i].n, m) && nops == 1) {
            enc_modrm(&in, 0, 0, sysm[i].w, sysm[i].op, sysm[i].nop, sysm[i].ext, 0, &ops[0], 0);
            finish_insn(&in);
            return;
        }
    if (m[0] == 'f' && x87(&in, m, ops, nops)) return;
    if (!strcmp(m, "fnstsw") && nops == 1) {
        if (ops[0].kind == O_REG) { ib(&in, 0xDF); ib(&in, 0xE0); }
        else { uint8_t opc = 0xDD; enc_modrm(&in, 0, 0, 0, &opc, 1, 7, 0, &ops[0], 0); }
        finish_insn(&in);
        return;
    }
    if ((!strcmp(m, "mov") || !strcmp(m, "movq")) && nops == 2 && ops[0].kind == O_REG && ops[1].kind == O_REG &&
        (ops[0].cls == R_CR || ops[0].cls == R_DR || ops[1].cls == R_CR || ops[1].cls == R_DR)) {
        int to = ops[1].cls == R_CR || ops[1].cls == R_DR;
        Op *special = to ? &ops[1] : &ops[0], *gpr = to ? &ops[0] : &ops[1];
        uint8_t opc[2] = { 0x0F, (uint8_t)((special->cls == R_CR ? 0x20 : 0x21) + (to ? 2 : 0)) };
        enc_modrm(&in, 0, 0, 0, opc, 2, special->reg, 0, gpr, 0);
        finish_insn(&in);
        return;
    }

    /* ---- sized instructions: strip the suffix ---- */
    int sfx = 0;
    char base[64];
    snprintf(base, sizeof base, "%s", m);
    {
        int known = alu_index(base) >= 0 || shift_index(base) >= 0 || !strcmp(base, "mov") ||
                    !strcmp(base, "lea") || !strcmp(base, "test") || !strcmp(base, "push") ||
                    !strcmp(base, "pop") || !strcmp(base, "imul") || !strcmp(base, "xchg") ||
                    !strcmp(base, "bsf") || !strcmp(base, "bsr") || !strcmp(base, "popcnt") ||
                    !strcmp(base, "lzcnt") || !strcmp(base, "tzcnt") || !strcmp(base, "bswap") ||
                    !strcmp(base, "cmpxchg") || !strcmp(base, "xadd") || !strcmp(base, "bt") ||
                    !strcmp(base, "bts") || !strcmp(base, "btr") || !strcmp(base, "btc") ||
                    !strcmp(base, "shld") || !strcmp(base, "shrd") || !strcmp(base, "in") ||
                    !strcmp(base, "out") || !strcmp(base, "rdrand") || !strcmp(base, "rdseed");
        int dummy;
        if (unary_index(base, &dummy) >= 0) known = 1;
        if (!known && ml > 1 && suffix_size(base[ml - 1])) {
            sfx = suffix_size(base[ml - 1]);
            base[ml - 1] = 0;
        }
    }
    int sz = infer_size(sfx, ops, nops);
    int w = sz == 8, o16 = sz == 2, byte = sz == 1;

    int a = alu_index(base);
    if (a >= 0) {
        if (nops != 2) { too_many(m); return; }
        Op *src = &ops[0], *dst = &ops[1];
        if (src->kind == O_IMM) {
            if (!sz) { err("'%s' 크기를 알 수 없음 (접미사를 붙이세요)", m); return; }
            if (byte) {
                if (dst->kind == O_REG && dst->reg == 0) {
                    ib(&in, (a << 3) | 4);
                    imm_field(&in, src->imm, 1, 0);
                } else {
                    uint8_t opc = 0x80;
                    enc_modrm(&in, 0, 0, 0, &opc, 1, a, 0, dst, 1);
                    imm_field(&in, src->imm, 1, 0);
                }
            } else if (is_const(src->imm) && fits8(sext(src->imm.c, sz))) {
                uint8_t opc = 0x83;
                enc_modrm(&in, 0, o16, w, &opc, 1, a, 0, dst, 1);
                ib(&in, (int)(int8_t)src->imm.c);
            } else if (dst->kind == O_REG && dst->reg == 0) {
                if (o16) ib(&in, 0x66);
                if (w) ib(&in, 0x48);
                ib(&in, (a << 3) | 5);
                imm_field(&in, src->imm, o16 ? 2 : 4, w);
            } else {
                uint8_t opc = 0x81;
                enc_modrm(&in, 0, o16, w, &opc, 1, a, 0, dst, o16 ? 2 : 4);
                imm_field(&in, src->imm, o16 ? 2 : 4, w);
            }
        } else if (src->kind == O_REG) {
            uint8_t opc = (uint8_t)((a << 3) | (byte ? 0 : 1));
            enc_modrm(&in, 0, o16, w, &opc, 1, src->reg, byte && !src->high, dst, 0);
        } else if (dst->kind == O_REG) {
            uint8_t opc = (uint8_t)((a << 3) | (byte ? 2 : 3));
            enc_modrm(&in, 0, o16, w, &opc, 1, dst->reg, byte && !dst->high, src, 0);
        } else {
            too_many(m);
            return;
        }
        finish_insn(&in);
        return;
    }

    if (!strcmp(base, "mov")) {
        if (nops != 2) { too_many(m); return; }
        Op *src = &ops[0], *dst = &ops[1];
        if (!sz) { err("'%s' 크기를 알 수 없음 (접미사를 붙이세요)", m); return; }
        if (src->kind == O_IMM) {
            if (dst->kind == O_REG) {
                if (sz == 8) {
                    if (is_const(src->imm) && !fits32(src->imm.c)) {
                        ib(&in, 0x48 | (dst->reg >= 8));
                        ib(&in, 0xB8 + (dst->reg & 7));
                        ile(&in, (uint64_t)src->imm.c, 8);
                    } else {
                        uint8_t opc = 0xC7;
                        enc_modrm(&in, 0, 0, 1, &opc, 1, 0, 0, dst, 4);
                        imm_field(&in, src->imm, 4, 1);
                    }
                } else {
                    if (o16) ib(&in, 0x66);
                    if (dst->reg >= 8 || (byte && dst->reg >= 4 && !dst->high)) ib(&in, 0x40 | (dst->reg >= 8));
                    ib(&in, (byte ? 0xB0 : 0xB8) + (dst->reg & 7));
                    imm_field(&in, src->imm, byte ? 1 : o16 ? 2 : 4, 0);
                }
            } else {
                uint8_t opc = byte ? 0xC6 : 0xC7;
                int isz = byte ? 1 : o16 ? 2 : 4;
                enc_modrm(&in, 0, o16, w, &opc, 1, 0, 0, dst, isz);
                imm_field(&in, src->imm, isz, w);
            }
        } else if (dst->kind == O_REG && dst->cls == R_SEG) {
            uint8_t opc = 0x8E;
            enc_modrm(&in, 0, 0, 0, &opc, 1, dst->reg, 0, src, 0);
        } else if (src->kind == O_REG && src->cls == R_SEG) {
            uint8_t opc = 0x8C;
            enc_modrm(&in, 0, o16 && dst->kind == O_REG, 0, &opc, 1, src->reg, 0, dst, 0);
        } else if (src->kind == O_REG) {
            uint8_t opc = byte ? 0x88 : 0x89;
            enc_modrm(&in, 0, o16, w, &opc, 1, src->reg, byte && !src->high, dst, 0);
        } else if (dst->kind == O_REG) {
            uint8_t opc = byte ? 0x8A : 0x8B;
            enc_modrm(&in, 0, o16, w, &opc, 1, dst->reg, byte && !dst->high, src, 0);
        } else {
            too_many(m);
            return;
        }
        finish_insn(&in);
        return;
    }

    if (!strcmp(base, "lea")) {
        if (nops != 2 || ops[0].kind != O_MEM || ops[1].kind != O_REG) { too_many(m); return; }
        uint8_t opc = 0x8D;
        enc_modrm(&in, 0, o16, w, &opc, 1, ops[1].reg, 0, &ops[0], 0);
        finish_insn(&in);
        return;
    }

    if (!strcmp(base, "test")) {
        if (nops != 2) { too_many(m); return; }
        Op *src = &ops[0], *dst = &ops[1];
        if (src->kind == O_IMM) {
            if (dst->kind == O_REG && dst->reg == 0) {
                if (o16) ib(&in, 0x66);
                if (w) ib(&in, 0x48);
                ib(&in, byte ? 0xA8 : 0xA9);
                imm_field(&in, src->imm, byte ? 1 : o16 ? 2 : 4, w);
            } else {
                uint8_t opc = byte ? 0xF6 : 0xF7;
                int isz = byte ? 1 : o16 ? 2 : 4;
                enc_modrm(&in, 0, o16, w, &opc, 1, 0, 0, dst, isz);
                imm_field(&in, src->imm, isz, w);
            }
        } else if (src->kind == O_REG) {
            uint8_t opc = byte ? 0x84 : 0x85;
            enc_modrm(&in, 0, o16, w, &opc, 1, src->reg, byte && !src->high, dst, 0);
        } else if (dst->kind == O_REG) {
            uint8_t opc = byte ? 0x84 : 0x85;
            enc_modrm(&in, 0, o16, w, &opc, 1, dst->reg, byte && !dst->high, src, 0);
        } else {
            too_many(m);
            return;
        }
        finish_insn(&in);
        return;
    }

    int ubase;
    int u = unary_index(base, &ubase);
    if (u >= 0) {
        if (nops != 1) { too_many(m); return; }
        if (!sz) { err("'%s' 크기를 알 수 없음 (접미사를 붙이세요)", m); return; }
        uint8_t opc = (uint8_t)(ubase + (byte ? 0 : 1));
        enc_modrm(&in, 0, o16, w, &opc, 1, u, 0, &ops[0], 0);
        finish_insn(&in);
        return;
    }

    if (!strcmp(base, "imul")) {
        if (nops == 1) {
            uint8_t opc = byte ? 0xF6 : 0xF7;
            enc_modrm(&in, 0, o16, w, &opc, 1, 5, 0, &ops[0], 0);
        } else if (nops == 2 && ops[0].kind != O_IMM) {
            uint8_t opc[2] = { 0x0F, 0xAF };
            enc_modrm(&in, 0, o16, w, opc, 2, ops[1].reg, 0, &ops[0], 0);
        } else if (nops == 2 || nops == 3) {
            Op *src = nops == 3 ? &ops[1] : &ops[1];
            Op *dst = nops == 3 ? &ops[2] : &ops[1];
            Expr imm = ops[0].imm;
            if (is_const(imm) && fits8(sext(imm.c, sz))) {
                uint8_t opc = 0x6B;
                enc_modrm(&in, 0, o16, w, &opc, 1, dst->reg, 0, src, 1);
                ib(&in, (int)(int8_t)imm.c);
            } else {
                uint8_t opc = 0x69;
                enc_modrm(&in, 0, o16, w, &opc, 1, dst->reg, 0, src, o16 ? 2 : 4);
                imm_field(&in, imm, o16 ? 2 : 4, w);
            }
        } else {
            too_many(m);
            return;
        }
        finish_insn(&in);
        return;
    }

    int s = shift_index(base);
    if (s >= 0) {
        Op *dst = &ops[nops - 1];
        if (nops == 1 || (nops == 2 && ops[0].kind == O_IMM && is_const(ops[0].imm) && ops[0].imm.c == 1)) {
            uint8_t opc = byte ? 0xD0 : 0xD1;
            enc_modrm(&in, 0, o16, w, &opc, 1, s, 0, dst, 0);
        } else if (nops == 2 && ops[0].kind == O_IMM) {
            uint8_t opc = byte ? 0xC0 : 0xC1;
            enc_modrm(&in, 0, o16, w, &opc, 1, s, 0, dst, 1);
            ib(&in, (int)ops[0].imm.c);
        } else if (nops == 2 && ops[0].kind == O_REG && ops[0].reg == 1 && ops[0].size == 1) {
            uint8_t opc = byte ? 0xD2 : 0xD3;
            enc_modrm(&in, 0, o16, w, &opc, 1, s, 0, dst, 0);
        } else {
            too_many(m);
            return;
        }
        finish_insn(&in);
        return;
    }

    if (!strcmp(base, "push") || !strcmp(base, "pop")) {
        int push = base[1] == 'u';
        if (nops != 1) { too_many(m); return; }
        if (ops[0].kind == O_REG) {
            if (ops[0].reg >= 8) ib(&in, 0x41);
            ib(&in, (push ? 0x50 : 0x58) + (ops[0].reg & 7));
        } else if (ops[0].kind == O_IMM && push) {
            if (is_const(ops[0].imm) && fits8(ops[0].imm.c)) {
                ib(&in, 0x6A);
                ib(&in, (int)(int8_t)ops[0].imm.c);
            } else {
                ib(&in, 0x68);
                imm_field(&in, ops[0].imm, 4, 1);
            }
        } else {
            uint8_t opc = push ? 0xFF : 0x8F;
            enc_modrm(&in, 0, 0, 0, &opc, 1, push ? 6 : 0, 0, &ops[0], 0);
        }
        finish_insn(&in);
        return;
    }

    if (!strcmp(base, "xchg")) {
        if (nops != 2) { too_many(m); return; }
        Op *a1 = &ops[0], *b1 = &ops[1];
        if (a1->kind != O_REG) { Op *t = a1; a1 = b1; b1 = t; }
        if (a1->kind != O_REG) { too_many(m); return; }
        if (!byte && b1->kind == O_REG && (a1->reg == 0 || b1->reg == 0) && !(sz == 4 && a1->reg == 0 && b1->reg == 0)) {
            int r = a1->reg == 0 ? b1->reg : a1->reg;   /* xchg with the accumulator: 90+r */
            if (o16) ib(&in, 0x66);
            if (w || r >= 8) ib(&in, 0x40 | (w ? 8 : 0) | (r >= 8));
            ib(&in, 0x90 + (r & 7));
            finish_insn(&in);
            return;
        }
        uint8_t opc = byte ? 0x86 : 0x87;
        enc_modrm(&in, 0, o16, w, &opc, 1, a1->reg, byte && !a1->high, b1, 0);
        finish_insn(&in);
        return;
    }

    static const struct { const char *n; int pfx; uint8_t op[2]; } bitops[] = {
        { "bsf", 0, { 0x0F, 0xBC } }, { "bsr", 0, { 0x0F, 0xBD } }, { "popcnt", 0xF3, { 0x0F, 0xB8 } },
        { "lzcnt", 0xF3, { 0x0F, 0xBD } }, { "tzcnt", 0xF3, { 0x0F, 0xBC } },
    };
    for (size_t i = 0; i < sizeof bitops / sizeof bitops[0]; i++)
        if (!strcmp(base, bitops[i].n)) {
            if (nops != 2 || ops[1].kind != O_REG) { too_many(m); return; }
            /* The 0x66 prefix goes before the mandatory one. */
            enc_modrm(&in, bitops[i].pfx, o16, w, bitops[i].op, 2, ops[1].reg, 0, &ops[0], 0);
            finish_insn(&in);
            return;
        }
    if (!strcmp(base, "bswap")) {
        if (nops != 1 || ops[0].kind != O_REG) { too_many(m); return; }
        if (w || ops[0].reg >= 8) ib(&in, 0x40 | (w ? 8 : 0) | (ops[0].reg >= 8));
        ib(&in, 0x0F);
        ib(&in, 0xC8 + (ops[0].reg & 7));
        finish_insn(&in);
        return;
    }
    if (!strcmp(base, "cmpxchg") || !strcmp(base, "xadd")) {
        if (nops != 2 || ops[0].kind != O_REG) { too_many(m); return; }
        uint8_t opc[2] = { 0x0F, (uint8_t)((base[1] == 'm' ? 0xB0 : 0xC0) + (byte ? 0 : 1)) };
        enc_modrm(&in, 0, o16, w, opc, 2, ops[0].reg, byte && !ops[0].high, &ops[1], 0);
        finish_insn(&in);
        return;
    }
    if (!strcmp(base, "bt") || !strcmp(base, "bts") || !strcmp(base, "btr") || !strcmp(base, "btc")) {
        int k = base[2] == 0 ? 0 : base[2] == 's' ? 1 : base[2] == 'r' ? 2 : 3;
        if (nops != 2) { too_many(m); return; }
        if (ops[0].kind == O_IMM) {
            uint8_t opc[2] = { 0x0F, 0xBA };
            enc_modrm(&in, 0, o16, w, opc, 2, 4 + k, 0, &ops[1], 1);
            ib(&in, (int)ops[0].imm.c);
        } else {
            static const uint8_t rr[] = { 0xA3, 0xAB, 0xB3, 0xBB };
            uint8_t opc[2] = { 0x0F, rr[k] };
            enc_modrm(&in, 0, o16, w, opc, 2, ops[0].reg, 0, &ops[1], 0);
        }
        finish_insn(&in);
        return;
    }
    if (!strcmp(base, "shld") || !strcmp(base, "shrd")) {
        int r = base[2] == 'r';
        if (nops != 3 || ops[1].kind != O_REG) { too_many(m); return; }
        int imm = ops[0].kind == O_IMM;
        uint8_t opc[2] = { 0x0F, (uint8_t)((r ? 0xAC : 0xA4) + (imm ? 0 : 1)) };
        enc_modrm(&in, 0, o16, w, opc, 2, ops[1].reg, 0, &ops[2], imm);
        if (imm) ib(&in, (int)ops[0].imm.c);
        finish_insn(&in);
        return;
    }
    if (!strcmp(base, "rdrand") || !strcmp(base, "rdseed")) {
        if (nops != 1 || ops[0].kind != O_REG) { too_many(m); return; }
        uint8_t opc[2] = { 0x0F, 0xC7 };
        enc_modrm(&in, 0, o16, w, opc, 2, base[2] == 'r' ? 6 : 7, 0, &ops[0], 0);
        finish_insn(&in);
        return;
    }
    if (!strcmp(base, "in") || !strcmp(base, "out")) {
        int out = base[0] == 'o';
        if (nops != 2) { too_many(m); return; }
        Op *port = out ? &ops[1] : &ops[0];
        Op *acc = out ? &ops[0] : &ops[1];
        int asz = sfx ? sfx : acc->size;
        if (asz == 2) ib(&in, 0x66);
        if (port->kind == O_IMM) {
            ib(&in, (out ? 0xE6 : 0xE4) + (asz == 1 ? 0 : 1));
            ib(&in, (int)port->imm.c);
        } else {
            ib(&in, (out ? 0xEE : 0xEC) + (asz == 1 ? 0 : 1));
        }
        finish_insn(&in);
        return;
    }

    err("모르는 명령 '%s'", mn);
}

/* ---------------------------------------------------------------- */
/* directives                                                        */

static int parse_string(uint8_t **out, size_t *len)
{
    skip_ws();
    if (*p != '"') { err("문자열이 필요함"); return 0; }
    p++;
    size_t cap = 64, n = 0;
    uint8_t *b = xmalloc(cap);
    while (*p && *p != '"') {
        int c = (unsigned char)*p++;
        if (c == '\\') {
            c = (unsigned char)*p++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'v': c = '\v'; break;
            case 'a': c = 7; break;
            case 'e': c = 27; break;
            case 'x': {
                int v = 0;
                while (isxdigit((unsigned char)*p)) {
                    int d = *p++;
                    v = v * 16 + (isdigit(d) ? d - '0' : (tolower(d) - 'a' + 10));
                }
                c = v & 0xFF;
                break;
            }
            default:
                if (c >= '0' && c <= '7') {
                    int v = c - '0';
                    for (int k = 0; k < 2 && *p >= '0' && *p <= '7'; k++) v = v * 8 + (*p++ - '0');
                    c = v & 0xFF;
                }
                break;
            }
        }
        if (n + 1 >= cap) { cap *= 2; b = xrealloc(b, cap); }
        b[n++] = (uint8_t)c;
    }
    if (*p == '"') p++;
    else err("문자열이 끝나지 않음");
    *out = b;
    *len = n;
    return 1;
}

static int b64val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static void do_align(int64_t n, int pow2_given)
{
    int64_t a = pow2_given ? ((int64_t)1 << n) : n;
    if (a <= 0 || (a & (a - 1))) { err("정렬은 2의 거듭제곱이어야 함"); return; }
    Section *s = &secs[cur];
    if (a > s->align) s->align = a;
    Frag *f = cur_frag();
    f->vkind = V_ALIGN;
    f->align = (int)a;
    f->fill = (s->flags & SHF_EXECINSTR) ? 0x90 : 0;
    f->max_skip = 0;
    new_frag(s);
}

static void parse_section_directive(void)
{
    char name[256];
    skip_ws();
    if (!read_name(name, sizeof name)) { err("구역 이름이 필요함"); return; }
    uint32_t type;
    uint64_t flags;
    default_attrs(name, &type, &flags);
    int explicit_attrs = 0;
    int64_t entsize = 0;
    skip_ws();
    if (*p == ',') {
        p++;
        skip_ws();
        if (*p == '"') {
            explicit_attrs = 1;
            p++;
            flags = 0;
            while (*p && *p != '"') {
                switch (*p) {
                case 'a': flags |= SHF_ALLOC; break;
                case 'w': flags |= SHF_WRITE; break;
                case 'x': flags |= SHF_EXECINSTR; break;
                case 'M': flags |= SHF_MERGE; break;
                case 'S': flags |= SHF_STRINGS; break;
                case 'T': flags |= SHF_TLS; break;
                case 'G': flags |= SHF_GROUP; break;
                }
                p++;
            }
            if (*p == '"') p++;
            skip_ws();
            if (*p == ',') {
                p++;
                skip_ws();
                if (*p == '@' || *p == '%') {
                    p++;
                    char t[32];
                    read_name(t, sizeof t);
                    if (!strcmp(t, "nobits")) type = SHT_NOBITS;
                    else if (!strcmp(t, "progbits")) type = SHT_PROGBITS;
                    else if (!strcmp(t, "note")) type = SHT_NOTE;
                    else if (!strcmp(t, "init_array")) type = SHT_INIT_ARRAY;
                    else if (!strcmp(t, "fini_array")) type = SHT_FINI_ARRAY;
                    else if (!strcmp(t, "unwind")) type = 0x70000001;     /* SHT_X86_64_UNWIND */
                }
                skip_ws();
                if (*p == ',') {
                    p++;
                    Expr e = parse_expr();
                    entsize = e.c;
                }
            }
        }
    }
    flags &= ~(uint64_t)SHF_GROUP;
    int s = section_get(name, type, flags, explicit_attrs);
    if (entsize) secs[s].entsize = entsize;
    if (s != cur) prev_sec = cur;
    cur = s;
}

static void sym_list(void (*fn)(int))
{
    for (;;) {
        skip_ws();
        char name[512];
        if (!read_name(name, sizeof name)) break;
        fn(sym_get(name));
        skip_ws();
        if (*p != ',') break;
        p++;
    }
}

static void set_global(int i) { syms[i].bind = STB_GLOBAL; }
static void set_weak(int i) { syms[i].bind = STB_WEAK; }
static void set_local(int i) { syms[i].bind = STB_LOCAL; syms[i].other |= 0x100; }
static void set_hidden(int i) { syms[i].other = (syms[i].other & ~3) | STV_HIDDEN; }
static void set_protected(int i) { syms[i].other = (syms[i].other & ~3) | STV_PROTECTED; }
static void set_internal(int i) { syms[i].other = (syms[i].other & ~3) | STV_INTERNAL; }

static void data_list(int size)
{
    for (;;) {
        skip_ws();
        if (!*p) break;
        Expr e = parse_expr();
        if (size == 8 && e.reloc == 0) emit_value(e, 8, 0);
        else emit_value(e, size, 0);
        skip_ws();
        if (*p != ',') break;
        p++;
    }
}

static int directive(const char *d)
{
    if (!strcmp(d, ".text")) { switch_section(".text"); return 1; }
    if (!strcmp(d, ".data")) { switch_section(".data"); return 1; }
    if (!strcmp(d, ".bss")) { switch_section(".bss"); return 1; }
    if (!strcmp(d, ".section")) { parse_section_directive(); return 1; }
    if (!strcmp(d, ".pushsection")) { parse_section_directive(); return 1; }
    if (!strcmp(d, ".previous") || !strcmp(d, ".popsection")) {
        if (prev_sec >= 0) { int t = cur; cur = prev_sec; prev_sec = t; }
        return 1;
    }
    if (!strcmp(d, ".globl") || !strcmp(d, ".global")) { sym_list(set_global); return 1; }
    if (!strcmp(d, ".weak")) { sym_list(set_weak); return 1; }
    if (!strcmp(d, ".local")) { sym_list(set_local); return 1; }
    if (!strcmp(d, ".hidden")) { sym_list(set_hidden); return 1; }
    if (!strcmp(d, ".protected")) { sym_list(set_protected); return 1; }
    if (!strcmp(d, ".internal")) { sym_list(set_internal); return 1; }
    if (!strcmp(d, ".type")) {
        skip_ws();
        char name[512];
        if (!read_name(name, sizeof name)) { err(".type 에 이름이 필요함"); return 1; }
        int i = sym_get(name);
        skip_ws();
        if (*p == ',') p++;
        skip_ws();
        if (*p == '@' || *p == '%' || *p == '"') p++;
        char t[32];
        read_name(t, sizeof t);
        if (!strcmp(t, "function")) syms[i].type = STT_FUNC;
        else if (!strcmp(t, "object")) syms[i].type = STT_OBJECT;
        else if (!strcmp(t, "tls_object")) syms[i].type = STT_TLS;
        else if (!strcmp(t, "notype")) syms[i].type = STT_NOTYPE;
        else if (!strcmp(t, "gnu_indirect_function")) syms[i].type = STT_GNU_IFUNC;
        return 1;
    }
    if (!strcmp(d, ".size")) {
        skip_ws();
        char name[512];
        if (!read_name(name, sizeof name)) return 1;
        int i = sym_get(name);
        skip_ws();
        if (*p == ',') p++;
        Expr e = parse_expr();
        syms[i].has_size = 1;
        syms[i].size_expr = expr_save(e);
        return 1;
    }
    if (!strcmp(d, ".set") || !strcmp(d, ".equ")) {
        skip_ws();
        char name[512];
        if (!read_name(name, sizeof name)) return 1;
        int i = sym_get(name);
        skip_ws();
        if (*p == ',') p++;
        Expr e = fold(parse_expr());
        syms[i].is_set = 1;
        syms[i].set_expr = expr_save(e);
        syms[i].defined = 1;
        if (!e.add && !e.sub) { syms[i].sec = SEC_ABS; syms[i].off = e.c; }
        return 1;
    }
    if (!strcmp(d, ".comm") || !strcmp(d, ".lcomm")) {
        skip_ws();
        char name[512];
        if (!read_name(name, sizeof name)) return 1;
        int i = sym_get(name);
        skip_ws();
        if (*p == ',') p++;
        Expr sz = parse_expr();
        int64_t al = 1;
        skip_ws();
        if (*p == ',') { p++; al = parse_expr().c; }
        if (d[1] == 'l' || (syms[i].other & 0x100)) {  /* .lcomm, or .local + .comm: in .bss */
            int save = cur;
            int bss = section_get(".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, 0);
            cur = section_get("\001.bss.1", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, 0);
            secs[cur].parent = bss;
            if (al > 1) do_align(al, 0);
            define_label(name);
            Frag *f = cur_frag();
            f->vkind = V_SPACE;
            f->space = sz.c;
            f->space_expr = -1;
            new_frag(&secs[cur]);
            cur = save;
            syms[i].type = STT_OBJECT;
            syms[i].has_size = 1;
            syms[i].size_expr = expr_save(sz);
        } else {
            syms[i].common = 1;
            syms[i].common_align = al;
            syms[i].has_size = 1;
            syms[i].size_expr = expr_save(sz);
            if (syms[i].bind == STB_LOCAL && !(syms[i].other & 0x100)) syms[i].bind = STB_GLOBAL;
            syms[i].type = STT_OBJECT;
        }
        return 1;
    }
    if (!strcmp(d, ".byte")) { data_list(1); return 1; }
    if (!strcmp(d, ".short") || !strcmp(d, ".value") || !strcmp(d, ".word") || !strcmp(d, ".hword") || !strcmp(d, ".2byte")) { data_list(2); return 1; }
    if (!strcmp(d, ".long") || !strcmp(d, ".int") || !strcmp(d, ".4byte")) { data_list(4); return 1; }
    if (!strcmp(d, ".quad") || !strcmp(d, ".8byte")) { data_list(8); return 1; }
    if (!strcmp(d, ".double") || !strcmp(d, ".float") || !strcmp(d, ".single")) {
        int dbl = d[1] == 'd';
        for (;;) {
            skip_ws();
            if (!*p) break;
            char *end;
            double v = strtod(p, &end);
            if (end == p) { err("수가 필요함"); return 1; }
            p = end;
            if (dbl) { uint64_t u; memcpy(&u, &v, 8); emit_le(u, 8); }
            else { float f = (float)v; uint32_t u; memcpy(&u, &f, 4); emit_le(u, 4); }
            skip_ws();
            if (*p != ',') break;
            p++;
        }
        return 1;
    }
    if (!strcmp(d, ".ascii") || !strcmp(d, ".asciz") || !strcmp(d, ".string")) {
        for (;;) {
            uint8_t *b;
            size_t n;
            if (!parse_string(&b, &n)) return 1;
            emit_bytes(b, n);
            if (d[3] == 'c' && d[5] == 'z') emit_byte(0);
            else if (d[1] == 's') emit_byte(0);
            free(b);
            skip_ws();
            if (*p != ',') break;
            p++;
        }
        return 1;
    }
    if (!strcmp(d, ".base64")) {
        uint8_t *s;
        size_t n;
        if (!parse_string(&s, &n)) return 1;
        int acc = 0, bits = 0;
        for (size_t i = 0; i < n; i++) {
            int v = b64val(s[i]);
            if (v < 0) continue;
            acc = (acc << 6) | v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                emit_byte((acc >> bits) & 0xFF);
            }
        }
        free(s);
        return 1;
    }
    if (!strcmp(d, ".fill")) {
        Expr rep = parse_expr();
        int64_t size = 1, val = 0;
        skip_ws();
        if (*p == ',') {
            p++;
            skip_ws();
            if (*p != ',') size = parse_expr().c;
            skip_ws();
            if (*p == ',') { p++; val = parse_expr().c; }
        }
        if (size > 8) size = 8;
        for (int64_t i = 0; i < rep.c; i++) {
            emit_le((uint64_t)val, (int)(size > 4 ? 4 : size));
            if (size > 4) emit_le(0, (int)size - 4);
        }
        return 1;
    }
    if (!strcmp(d, ".skip") || !strcmp(d, ".space") || !strcmp(d, ".zero")) {
        Expr n = parse_expr();
        int64_t fill = 0;
        skip_ws();
        if (*p == ',') { p++; fill = parse_expr().c; }
        if (!is_const(n)) { err("크기는 상수여야 함"); return 1; }
        if (secs[cur].type == SHT_NOBITS || n.c > 4096) {
            Frag *f = cur_frag();
            f->vkind = V_SPACE;
            f->space = n.c;
            f->space_expr = -1;
            f->fill = (int)fill;
            new_frag(&secs[cur]);
        } else {
            for (int64_t i = 0; i < n.c; i++) emit_byte((int)fill);
        }
        return 1;
    }
    if (!strcmp(d, ".align") || !strcmp(d, ".balign") || !strcmp(d, ".p2align")) {
        Expr n = parse_expr();
        int fill = -1, max_skip = 0;
        skip_ws();
        if (*p == ',') {
            p++;
            skip_ws();
            if (*p != ',') fill = (int)parse_expr().c;
            skip_ws();
            if (*p == ',') { p++; max_skip = (int)parse_expr().c; }
        }
        do_align(n.c, d[1] == 'p');
        Frag *af = &secs[cur].frags[secs[cur].nfrags - 2];
        if (fill >= 0) af->fill = fill;
        af->max_skip = max_skip;
        return 1;
    }
    if (!strcmp(d, ".ident")) {
        uint8_t *b;
        size_t n;
        if (!parse_string(&b, &n)) return 1;
        int save = cur, fresh = !section_exists(".comment");
        cur = section_get(".comment", SHT_PROGBITS, SHF_MERGE | SHF_STRINGS, 1);
        secs[cur].entsize = 1;
        if (fresh) emit_byte(0);
        emit_bytes(b, n);
        emit_byte(0);
        free(b);
        cur = save;
        return 1;
    }
    if (!strcmp(d, ".file") || !strcmp(d, ".loc") || !strcmp(d, ".intel_syntax") ||
        !strcmp(d, ".att_syntax") || !strcmp(d, ".code64") || !strncmp(d, ".cfi_", 5) ||
        !strcmp(d, ".addrsig") || !strcmp(d, ".addrsig_sym") || !strcmp(d, ".file_info"))
        return 1;
    return 0;
}

/* ---------------------------------------------------------------- */
/* lines                                                             */

static void statement(char *line)
{
    p = line;
    for (;;) {
        skip_ws();
        if (!*p) return;
        /* Labels: name: (possibly several on a line). */
        const char *start = p;
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            while (isdigit((unsigned char)*q)) q++;
            if (*q == ':') {
                int num = atoi(p);
                if (num > 99) { err("숫자 이름표는 0~99"); return; }
                char buf[64];
                numlab_name(buf, sizeof buf, num, ++numlab_count[num]);
                define_label(buf);
                p = q + 1;
                continue;
            }
        }
        char name[512];
        if (read_name(name, sizeof name)) {
            skip_ws();
            if (*p == ':') {
                p++;
                define_label(name);
                continue;
            }
            if (*p == '=') {        /* sym = expr */
                p++;
                Expr e = parse_expr();
                int i = sym_get(name);
                syms[i].is_set = 1;
                syms[i].set_expr = expr_save(e);
                syms[i].defined = 1;
                if (!e.add && !e.sub) { syms[i].sec = SEC_ABS; syms[i].off = e.c; }
                return;
            }
            if (name[0] == '.') {
                if (!directive(name)) err("모르는 지시어 '%s'", name);
                return;
            }
            /* Prefixes. */
            char mn[64];
            snprintf(mn, sizeof mn, "%.63s", name);
            if (!strcmp(mn, "lock") || !strcmp(mn, "notrack") || !strcmp(mn, "data16")) {
                emit_byte(mn[0] == 'l' ? 0xF0 : mn[0] == 'n' ? 0x3E : 0x66);
                continue;
            }
            if (!strcmp(mn, "rep") || !strcmp(mn, "repe") || !strcmp(mn, "repz") ||
                !strcmp(mn, "repne") || !strcmp(mn, "repnz")) {
                emit_byte(mn[3] == 'n' ? 0xF2 : 0xF3);
                continue;
            }
            for (int i = 0; mn[i]; i++) mn[i] = (char)tolower((unsigned char)mn[i]);
            Op ops[4];
            int nops = 0;
            skip_ws();
            while (*p && nops < 4) {
                if (!parse_operand(&ops[nops])) return;
                nops++;
                skip_ws();
                if (*p == ',') { p++; continue; }
                break;
            }
            skip_ws();
            if (*p) { err("알 수 없는 내용 '%s'", p); return; }
            encode(mn, ops, nops);
            return;
        }
        err("알 수 없는 줄: '%s'", start);
        return;
    }
}

/* Strip a comment (# outside strings and character literals). */
static void strip_comment(char *s)
{
    int in_str = 0;
    for (char *q = s; *q; q++) {
        if (in_str) {
            if (*q == '\\' && q[1]) q++;
            else if (*q == '"') in_str = 0;
        } else if (*q == '"') {
            in_str = 1;
        } else if (*q == '#') {
            *q = 0;
            return;
        } else if (*q == '/' && q[1] == '/') {
            *q = 0;
            return;
        }
    }
}

static void assemble_text(char *text)
{
    char *line = text;
    while (line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        src_line++;
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r') line[n - 1] = 0;
        strip_comment(line);
        /* Split on ';' outside strings. */
        char *stmt = line;
        int in_str = 0;
        for (char *q = line;; q++) {
            if (!*q) { statement(stmt); break; }
            if (in_str) {
                if (*q == '\\' && q[1]) q++;
                else if (*q == '"') in_str = 0;
            } else if (*q == '"') {
                in_str = 1;
            } else if (*q == ';') {
                *q = 0;
                statement(stmt);
                stmt = q + 1;
            }
        }
        line = nl ? nl + 1 : NULL;
    }
}

/* ---------------------------------------------------------------- */
/* layout                                                            */

static int64_t sym_addr(int i)
{
    Sym *s = &syms[i];
    if (s->sec < 0) return s->off;
    return secs[s->sec].frags[s->frag].addr + s->off;
}

/* Symbols defined by .set to other symbols: resolve to their target. */
static void resolve_sets(void)
{
    for (int pass = 0; pass < 8; pass++)
        for (int i = 1; i < nsyms; i++) {
            Sym *s = &syms[i];
            if (!s->is_set || s->set_expr < 0) continue;
            Expr e = exprs[s->set_expr];
            if (e.add && !e.sub && syms[e.add].defined && syms[e.add].sec >= 0) {
                s->sec = syms[e.add].sec;
                s->frag = syms[e.add].frag;
                s->off = syms[e.add].off + e.c;
            }
        }
}

/* Is the branch target resolvable in place (same section, local)? */
static int local_target(Expr t, int sec)
{
    if (!t.add || t.sub || t.reloc) return 0;
    Sym *s = &syms[t.add];
    if (!s->defined || s->sec != sec) return 0;
    if (s->bind != STB_LOCAL) return 0;
    return 1;
}

static int64_t align_pad(const Frag *f, int64_t at)
{
    int64_t pad = (f->align - at % f->align) % f->align;
    if (f->max_skip && pad > f->max_skip) pad = 0;
    return pad;
}

static int64_t branch_size(const Frag *f)
{
    return f->is_long ? (f->bop < 0 ? 5 : 6) : 2;
}

/* Subsections (.bss for local commons is subsection 1) go after their parent. */
static void merge_subsections(void)
{
    for (int c = 0; c < nsecs; c++) {
        if (secs[c].parent < 0) continue;
        Section *par = &secs[secs[c].parent], *ch = &secs[c];
        int base = par->nfrags;
        for (int i = 0; i < ch->nfrags; i++) {
            GROW(par->frags, par->nfrags, par->capfrags);
            par->frags[par->nfrags++] = ch->frags[i];
        }
        if (ch->align > par->align) par->align = ch->align;
        for (int i = 1; i < nsyms; i++)
            if (syms[i].sec == c) {
                syms[i].sec = secs[c].parent;
                syms[i].frag += base;
            }
        ch->nfrags = 0;
    }
}

/*
 * Choose short or long branches.  This follows GNU as's relax_segment
 * step by step, including how it guesses where not-yet-visited code
 * will land, because that guess decides some borderline jumps and the
 * output must be the same bytes.
 */
/*
 * A jmp/jcc target that GNU as resolves itself, with no relocation:
 * any symbol defined in the same section unless it is weak or reached
 * through @PLT (a global can't be preempted in a static executable).
 */
static int branch_resolvable(Expr t, int sec)
{
    if (!t.add || t.sub || t.reloc) return 0;
    Sym *s = &syms[t.add];
    return s->defined && s->sec == sec && s->bind != STB_WEAK && s->type != STT_GNU_IFUNC;
}

static void layout(void)
{
    resolve_sets();
    merge_subsections();
    for (int si = 0; si < nsecs; si++) {
        Section *s = &secs[si];
        if (s->parent >= 0) continue;
        int64_t addr = 0;
        int region = 0;
        for (int i = 0; i < s->nfrags; i++) {
            Frag *f = &s->frags[i];
            if (f->vkind == V_BRANCH && !branch_resolvable(f->target, si)) f->is_long = 1;
            f->region = region;
            if (f->vkind == V_ALIGN) region++;
            f->addr = addr;
            addr += (int64_t)f->len;
            switch (f->vkind) {
            case V_ALIGN: f->vsize = align_pad(f, addr); break;
            case V_BRANCH: f->vsize = branch_size(f); break;
            case V_SPACE: f->vsize = f->space; break;
            default: f->vsize = 0;
            }
            addr += f->vsize;
        }
        for (int pass = 0; pass < 1000; pass++) {
            int64_t stretch = 0;
            int stretched = 0;
            for (int i = 0; i < s->nfrags; i++) {
                Frag *f = &s->frags[i];
                int64_t was = f->addr;
                f->addr += stretch;
                int64_t growth = 0;
                if (f->vkind == V_ALIGN) {
                    int64_t oldoff = align_pad(f, was + (int64_t)f->len);
                    int64_t newoff = align_pad(f, f->addr + (int64_t)f->len);
                    growth = newoff - oldoff;
                    f->vsize = newoff;
                } else if (f->vkind == V_BRANCH && !f->is_long) {
                    Sym *t = &syms[f->target.add];
                    int64_t target = s->frags[t->frag].addr + t->off + f->target.c;
                    int skip = 0;
                    if (stretch && t->frag > i) {
                        /* A not-yet-visited target moves with us, unless an
                         * alignment between us may absorb the stretch. */
                        if (stretch < 0 || s->frags[t->frag].region == f->region) target += stretch;
                        else if (target < f->addr + (int64_t)f->len + 1) skip = 1;
                    }
                    int64_t aim = target - f->addr - ((int64_t)f->len + 1);
                    if (!skip && (aim < -127 || aim > 128)) {
                        f->is_long = 1;
                        growth = branch_size(f) - f->vsize;
                        f->vsize = branch_size(f);
                    }
                }
                if (growth) {
                    stretch += growth;
                    stretched = 1;
                }
            }
            if (!stretched) break;
        }
        Frag *last = &s->frags[s->nfrags - 1];
        s->size = last->addr + (int64_t)last->len + last->vsize;
    }
    /* Symbols in thread-local sections are thread-local symbols. */
    for (int i = 1; i < nsyms; i++) {
        Sym *s = &syms[i];
        if (s->defined && s->sec >= 0 && (secs[s->sec].flags & SHF_TLS) &&
            (s->type == STT_NOTYPE || s->type == STT_OBJECT))
            s->type = STT_TLS;
    }
    /* `.set len, . - msg`: a difference of two labels in one section is a
     * plain number once the section is laid out, also where it was used
     * before the .set. */
    for (int pass = 0; pass < 8; pass++)
        for (int i = 1; i < nsyms; i++) {
            Sym *s = &syms[i];
            if (!s->is_set || s->set_expr < 0 || s->sec == SEC_ABS) continue;
            Expr e = exprs[s->set_expr];
            if (!e.add || !e.sub || e.reloc) continue;
            Sym *a = &syms[e.add], *b = &syms[e.sub];
            if (!a->defined || !b->defined) continue;
            int64_t v;
            if (a->sec == SEC_ABS && b->sec == SEC_ABS) v = a->off - b->off;
            else if (a->sec >= 0 && a->sec == b->sec) v = sym_addr(e.add) - sym_addr(e.sub);
            else continue;
            s->sec = SEC_ABS;
            s->off = v + e.c;
        }
}

/* ---------------------------------------------------------------- */
/* output                                                            */

typedef struct { uint64_t off; uint32_t type; int sym; int64_t addend; } Rel;
typedef struct { Rel *r; int n, cap; } RelList;
static RelList *rels;

static void add_rel(int sec, uint64_t off, uint32_t type, int sym, int64_t addend)
{
    RelList *l = &rels[sec];
    GROW(l->r, l->n, l->cap);
    l->r[l->n].off = off;
    l->r[l->n].type = type;
    l->r[l->n].sym = sym;
    l->r[l->n].addend = addend;
    l->n++;
    syms[sym].referenced = 1;
}

/* The symbol a relocation should name: locals go through the section symbol. */
static int rel_sym(int i, int64_t *addend)
{
    Sym *s = &syms[i];
    /* GNU as keeps the symbol when the target is in a mergeable section
     * and the addend is not zero: the linker may move the string. */
    if (s->defined && s->sec >= 0 && (secs[s->sec].flags & SHF_MERGE) && *addend != 0) {
        s->in_reloc = 1;
        return i;
    }
    if (s->defined && s->sec >= 0 && s->bind == STB_LOCAL && s->type != STT_SECTION &&
        s->type != STT_TLS && !s->common) {
        *addend += sym_addr(i);
        return secs[s->sec].sym;
    }
    return i;
}

static void put_le(uint8_t *d, uint64_t v, int n)
{
    for (int k = 0; k < n; k++) d[k] = (uint8_t)(v >> (8 * k));
}

static void apply_fixup(int si, Frag *f, Fixup *x)
{
    uint8_t *d = secs[si].data + f->addr + x->off;
    uint64_t at = (uint64_t)(f->addr + x->off);
    Expr e = x->e;
    int64_t v = e.c;
    src_line = x->line;
    if (e.sub) {
        Sym *b = &syms[e.sub];
        if (!b->defined) { err("'%s' 가 정의되지 않음", b->name); return; }
        if (e.add) {
            Sym *a = &syms[e.add];
            if (a->defined && a->sec == b->sec) {
                v += sym_addr(e.add) - sym_addr(e.sub);
                put_le(d, (uint64_t)v, x->size);
                return;
            }
            if (b->sec == si) {         /* sym - . : PC-relative */
                int64_t add = v + ((int64_t)at - sym_addr(e.sub));
                int rs = rel_sym(e.add, &add);
                add_rel(si, at, x->size == 8 ? R_X86_64_PC64 : R_X86_64_PC32, rs, add);
                put_le(d, 0, x->size);
                return;
            }
            err("다른 구역의 기호끼리 뺄 수 없음");
            return;
        }
        if (b->sec == SEC_ABS) { put_le(d, (uint64_t)(v - b->off), x->size); return; }
        err("기호를 뺄 수 없음");
        return;
    }
    if (!e.add) { put_le(d, (uint64_t)v, x->size); return; }
    Sym *a = &syms[e.add];
    if (a->defined && a->sec == SEC_ABS && !e.reloc) {
        v += a->off;
        if (x->pcrel) { err("절대 주소로 PC 상대 참조"); return; }
        put_le(d, (uint64_t)v, x->size);
        return;
    }
    if (x->pcrel) {
        /* The CPU adds the address of the end of the field (plus what
         * follows, already folded into e.c by the encoder). */
        int64_t end = (int64_t)at + x->size;
        if (!e.reloc && local_target(e, si) && a->type != STT_TLS) {
            v += sym_addr(e.add) - end;
            put_le(d, (uint64_t)v, x->size);
            return;
        }
        int64_t add = v - x->size;
        uint32_t type;
        if (e.reloc == R_X86_64_GOTPCREL) {
            /* Loads through the GOT that a linker may relax get the X forms,
             * as GNU as gives them: mov, test and the ALU ops reading the
             * slot into a register, and call/jmp through it.  Everything
             * else (lea, cmp $imm, two-byte opcodes) keeps GOTPCREL. */
            int64_t pos = f->addr + x->off;     /* offset of the field in its section */
            uint8_t opc = pos >= 2 ? d[-2] : 0, modrm = pos >= 1 ? d[-1] : 0;
            int two_byte = pos >= 3 && d[-3] == 0x0F;
            int has_rex = pos >= 3 && (d[-3] & 0xF0) == 0x40;
            int ext = (modrm >> 3) & 7;
            if (!two_byte && opc == 0xFF && (ext == 2 || ext == 4))
                type = R_X86_64_GOTPCRELX;
            else if (!two_byte && (opc == 0x8B || opc == 0x85 || (opc & 0xC7) == 0x03))
                type = has_rex ? R_X86_64_REX_GOTPCRELX : R_X86_64_GOTPCRELX;
            else
                type = R_X86_64_GOTPCREL;
        } else if (e.reloc) {
            type = e.reloc;
        } else {
            type = x->branch ? R_X86_64_PLT32 : R_X86_64_PC32;
        }
        int rs = (e.reloc || type == R_X86_64_PLT32) ? e.add : rel_sym(e.add, &add);
        if (type == R_X86_64_PLT32 && a->defined && a->bind == STB_LOCAL) {
            rs = rel_sym(e.add, &add);
            type = R_X86_64_PC32;
        }
        add_rel(si, at, type, rs, add);
        put_le(d, 0, x->size);
        return;
    }
    int64_t add = v;
    uint32_t type;
    if (e.reloc) type = e.reloc;
    else if (x->size == 8) type = R_X86_64_64;
    else if (x->size == 4) type = x->sign ? R_X86_64_32S : R_X86_64_32;
    else if (x->size == 2) type = R_X86_64_16;
    else type = R_X86_64_8;
    int rs = (e.reloc == R_X86_64_TPOFF32 || a->type == STT_TLS) ? e.add : rel_sym(e.add, &add);
    add_rel(si, at, type, rs, add);
    put_le(d, 0, x->size);
}

static void emit_section_data(int si)
{
    Section *s = &secs[si];
    if (s->type == SHT_NOBITS) {
        for (int i = 0; i < s->nfrags; i++)
            if (s->frags[i].len) {
                src_line = 0;
                err("%s 구역(초기값 없음)에 데이터가 있음", s->name);
                break;
            }
        return;
    }
    s->data = xmalloc((size_t)s->size);
    memset(s->data, 0, (size_t)s->size);
    for (int i = 0; i < s->nfrags; i++) {
        Frag *f = &s->frags[i];
        memcpy(s->data + f->addr, f->buf, f->len);
        uint8_t *v = s->data + f->addr + f->len;
        if (f->vkind == V_ALIGN) {
            /* Code is padded with the multi-byte NOPs GNU as uses. */
            if (f->fill == 0x90) {
                static const uint8_t nops[][11] = {
                    { 0 },
                    { 0x90 },
                    { 0x66, 0x90 },
                    { 0x0f, 0x1f, 0x00 },
                    { 0x0f, 0x1f, 0x40, 0x00 },
                    { 0x0f, 0x1f, 0x44, 0x00, 0x00 },
                    { 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00 },
                    { 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00 },
                    { 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
                    { 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
                    { 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
                    { 0x66, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
                };
                int64_t left = f->vsize;
                uint8_t *q = v;
                while (left > 0) {
                    int k = left > 11 ? 11 : (int)left;
                    if (left > 11 && left - 11 < 0) k = (int)left;
                    memcpy(q, nops[k], (size_t)k);
                    q += k;
                    left -= k;
                }
            } else {
                memset(v, f->fill, (size_t)f->vsize);
            }
        } else if (f->vkind == V_SPACE) {
            memset(v, f->fill, (size_t)f->vsize);
        } else if (f->vkind == V_BRANCH) {
            int64_t end = f->addr + (int64_t)f->len + f->vsize;
            if (!f->is_long) {
                v[0] = (uint8_t)(f->bop < 0 ? 0xEB : 0x70 + f->bop);
                v[1] = (uint8_t)(int8_t)(sym_addr(f->target.add) + f->target.c - end);
            } else {
                int k = 0;
                if (f->bop < 0) v[k++] = 0xE9;
                else { v[k++] = 0x0F; v[k++] = (uint8_t)(0x80 + f->bop); }
                if (branch_resolvable(f->target, si)) {
                    put_le(v + k, (uint64_t)(sym_addr(f->target.add) + f->target.c - end), 4);
                    continue;
                }
                Fixup x;
                memset(&x, 0, sizeof x);
                x.off = (int64_t)f->len + k;
                x.size = 4;
                x.e = f->target;
                x.pcrel = 1;
                x.branch = 1;
                x.line = f->line;
                apply_fixup(si, f, &x);
            }
        }
    }
    for (int i = 0; i < s->nfrags; i++) {
        Frag *f = &s->frags[i];
        for (int k = 0; k < f->nfix; k++) apply_fixup(si, f, &f->fix[k]);
    }
}

typedef struct { char *b; size_t n, cap; } Buf;

static size_t buf_add(Buf *b, const void *p, size_t n)
{
    while (b->n + n > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 1024;
        b->b = xrealloc(b->b, b->cap);
    }
    size_t at = b->n;
    memcpy(b->b + at, p, n);
    b->n += n;
    return at;
}

static uint32_t str_add(Buf *b, const char *s)
{
    return (uint32_t)buf_add(b, s, strlen(s) + 1);
}

static int write_object(const char *path)
{
    rels = xmalloc(sizeof *rels * (size_t)nsecs);
    memset(rels, 0, sizeof *rels * (size_t)nsecs);
    for (int i = 0; i < nsecs; i++) {
        if (secs[i].parent >= 0) continue;
        emit_section_data(i);
        /* Relocations in address order, as GNU as writes them. */
        RelList *l = &rels[i];
        for (int a = 1; a < l->n; a++) {
            Rel r = l->r[a];
            int b = a - 1;
            while (b >= 0 && l->r[b].off > r.off) { l->r[b + 1] = l->r[b]; b--; }
            l->r[b + 1] = r;
        }
    }
    if (nerrors) return 1;

    /* An undefined .L name stays an undefined global, as with GNU as
     * (the linker reports it if nothing defines it). */

    /* Section headers: null, user sections, rela sections, symtab, strtab, shstrtab. */
    int nsh = 1;
    for (int i = 0; i < nsecs; i++)
        if (secs[i].parent < 0) secs[i].elf_index = nsh++;
    int *rela_index = xmalloc(sizeof(int) * (size_t)nsecs);
    for (int i = 0; i < nsecs; i++) rela_index[i] = rels[i].n ? nsh++ : 0;
    int symtab_index = nsh++, strtab_index = nsh++, shstrtab_index = nsh++;

    /* Symbol table: null, section symbols, other locals, then globals. */
    Buf strtab = { 0 }, symtab = { 0 };
    char zero = 0;
    buf_add(&strtab, &zero, 1);
    Elf64_Sym null;
    memset(&null, 0, sizeof null);
    buf_add(&symtab, &null, sizeof null);
    int nout = 1;
    for (int i = 0; i < nsecs; i++) {
        if (secs[i].parent >= 0) continue;
        Elf64_Sym es;
        memset(&es, 0, sizeof es);
        es.st_info = ELF64_ST_INFO(STB_LOCAL, STT_SECTION);
        es.st_shndx = (uint16_t)secs[i].elf_index;
        buf_add(&symtab, &es, sizeof es);
        syms[secs[i].sym].elf_index = nout++;
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 1; i < nsyms; i++) {
            Sym *s = &syms[i];
            if (s->type == STT_SECTION) continue;
            int global = s->bind != STB_LOCAL || (!s->defined && !s->common);
            if (s->other & 0x100) global = !s->defined && !s->common;
            if (global != pass) continue;
            if (!global) {
                if (!s->defined) continue;
                if (s->name[0] == '.' && s->name[1] == 'L' && !s->in_reloc) continue;
                if (strchr(s->name, '\001') || strchr(s->name, '\002') || strchr(s->name, '\003')) continue;
            } else if (!s->defined && !s->common && !s->referenced && s->bind == STB_LOCAL) {
                continue;
            }
            Elf64_Sym es;
            memset(&es, 0, sizeof es);
            es.st_name = str_add(&strtab, s->name);
            int bind = s->bind;
            if (!s->defined && !s->common && bind == STB_LOCAL) bind = STB_GLOBAL;
            if (s->other & 0x100) bind = STB_LOCAL;
            es.st_info = ELF64_ST_INFO(bind, s->type);
            es.st_other = (uint8_t)(s->other & 3);
            if (s->common) {
                es.st_shndx = SHN_COMMON;
                es.st_value = (uint64_t)s->common_align;
            } else if (!s->defined) {
                es.st_shndx = SHN_UNDEF;
            } else if (s->sec == SEC_ABS) {
                es.st_shndx = SHN_ABS;
                es.st_value = (uint64_t)s->off;
            } else {
                es.st_shndx = (uint16_t)secs[s->sec].elf_index;
                es.st_value = (uint64_t)sym_addr(i);
            }
            if (s->has_size && s->size_expr >= 0) {
                Expr e = exprs[s->size_expr];
                int64_t v = e.c;
                if (e.add) v += sym_addr(e.add);
                if (e.sub) v -= sym_addr(e.sub);
                es.st_size = (uint64_t)v;
            }
            buf_add(&symtab, &es, sizeof es);
            s->elf_index = nout++;
        }
        if (pass == 0) syms[0].elf_index = nout;     /* first global, kept in syms[0] */
    }
    int first_global = syms[0].elf_index;

    for (int i = 0; i < nsecs; i++)
        for (int k = 0; k < rels[i].n; k++)
            if (!syms[rels[i].r[k].sym].elf_index) {
                src_line = 0;
                err("재배치가 출력되지 않는 기호 '%s' 를 가리킴", syms[rels[i].r[k].sym].name);
            }
    if (nerrors) return 1;

    /* Lay out the file. */
    Buf out = { 0 };
    Elf64_Ehdr eh;
    memset(&eh, 0, sizeof eh);
    buf_add(&out, &eh, sizeof eh);
    Buf shstr = { 0 };
    buf_add(&shstr, &zero, 1);
    Elf64_Shdr *sh = xmalloc(sizeof(Elf64_Shdr) * (size_t)nsh);
    memset(sh, 0, sizeof(Elf64_Shdr) * (size_t)nsh);
    for (int i = 0; i < nsecs; i++) {
        Section *s = &secs[i];
        if (s->parent >= 0) continue;
        Elf64_Shdr *h = &sh[s->elf_index];
        h->sh_name = str_add(&shstr, s->name);
        h->sh_type = s->type;
        h->sh_flags = s->flags;
        h->sh_addralign = (uint64_t)s->align;
        h->sh_size = (uint64_t)s->size;
        h->sh_entsize = (uint64_t)s->entsize;
        if (s->type != SHT_NOBITS) {
            while (out.n % (s->align > 1 ? (size_t)s->align : 1)) buf_add(&out, &zero, 1);
            h->sh_offset = buf_add(&out, s->data, (size_t)s->size);
            if (!s->size) h->sh_offset = out.n;
        } else {
            h->sh_offset = out.n;
        }
    }
    for (int i = 0; i < nsecs; i++) {
        if (!rela_index[i]) continue;
        Elf64_Shdr *h = &sh[rela_index[i]];
        char name[300];
        snprintf(name, sizeof name, ".rela%s", secs[i].name);
        h->sh_name = str_add(&shstr, name);
        h->sh_type = SHT_RELA;
        h->sh_flags = SHF_INFO_LINK;
        h->sh_link = (uint32_t)symtab_index;
        h->sh_info = (uint32_t)secs[i].elf_index;
        h->sh_addralign = 8;
        h->sh_entsize = sizeof(Elf64_Rela);
        while (out.n % 8) buf_add(&out, &zero, 1);
        h->sh_offset = out.n;
        for (int k = 0; k < rels[i].n; k++) {
            Rel *r = &rels[i].r[k];
            Elf64_Rela ra;
            ra.r_offset = r->off;
            ra.r_info = ELF64_R_INFO((uint64_t)syms[r->sym].elf_index, r->type);
            ra.r_addend = r->addend;
            buf_add(&out, &ra, sizeof ra);
        }
        h->sh_size = (uint64_t)rels[i].n * sizeof(Elf64_Rela);
    }
    {
        Elf64_Shdr *h = &sh[symtab_index];
        h->sh_name = str_add(&shstr, ".symtab");
        h->sh_type = SHT_SYMTAB;
        h->sh_link = (uint32_t)strtab_index;
        h->sh_info = (uint32_t)first_global;
        h->sh_addralign = 8;
        h->sh_entsize = sizeof(Elf64_Sym);
        while (out.n % 8) buf_add(&out, &zero, 1);
        h->sh_offset = buf_add(&out, symtab.b, symtab.n);
        h->sh_size = symtab.n;
    }
    {
        Elf64_Shdr *h = &sh[strtab_index];
        h->sh_name = str_add(&shstr, ".strtab");
        h->sh_type = SHT_STRTAB;
        h->sh_addralign = 1;
        h->sh_offset = buf_add(&out, strtab.b, strtab.n);
        h->sh_size = strtab.n;
    }
    {
        Elf64_Shdr *h = &sh[shstrtab_index];
        h->sh_name = str_add(&shstr, ".shstrtab");
        h->sh_type = SHT_STRTAB;
        h->sh_addralign = 1;
        h->sh_offset = buf_add(&out, shstr.b, shstr.n);
        h->sh_size = shstr.n;
    }
    while (out.n % 8) buf_add(&out, &zero, 1);
    size_t shoff = buf_add(&out, sh, sizeof(Elf64_Shdr) * (size_t)nsh);

    Elf64_Ehdr *e = (Elf64_Ehdr *)out.b;
    memcpy(e->e_ident, ELFMAG, SELFMAG);
    e->e_ident[EI_CLASS] = ELFCLASS64;
    e->e_ident[EI_DATA] = ELFDATA2LSB;
    e->e_ident[EI_VERSION] = EV_CURRENT;
    e->e_ident[EI_OSABI] = ELFOSABI_NONE;
    e->e_type = ET_REL;
    e->e_machine = EM_X86_64;
    e->e_version = EV_CURRENT;
    e->e_shoff = shoff;
    e->e_ehsize = sizeof(Elf64_Ehdr);
    e->e_shentsize = sizeof(Elf64_Shdr);
    e->e_shnum = (uint16_t)nsh;
    e->e_shstrndx = (uint16_t)shstrtab_index;

    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "das: %s: 열 수 없음: %s\n", path, strerror(errno));
        return 1;
    }
    if (fwrite(out.b, 1, out.n, f) != out.n || fclose(f)) {
        fprintf(stderr, "das: %s: 쓸 수 없음: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}

static char *read_all(const char *path)
{
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) {
        fprintf(stderr, "das: %s: 열 수 없음: %s\n", path, strerror(errno));
        exit(1);
    }
    size_t cap = 1 << 16, n = 0;
    char *b = xmalloc(cap);
    for (;;) {
        if (n + 4096 + 1 > cap) { cap *= 2; b = xrealloc(b, cap); }
        size_t k = fread(b + n, 1, cap - n - 1, f);
        if (!k) break;
        n += k;
    }
    b[n] = 0;
    if (f != stdin) fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    const char *out = "a.out.o";
    const char *in = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("사용법: das [-o 출력.o] 입력.s\n"
                   "x86-64 어셈블리(GNU as AT&T 문법)를 ELF 목적 파일로 바꿉니다.\n");
            return 0;
        } else if (!strcmp(argv[i], "--64") || !strcmp(argv[i], "-c")) {
            /* accepted for compatibility */
        } else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "das: 모르는 옵션 '%s'\n", argv[i]);
            return 2;
        } else {
            in = argv[i];
        }
    }
    if (!in) {
        fprintf(stderr, "사용법: das [-o 출력.o] 입력.s\n");
        return 2;
    }
    nsyms = 1;      /* index 0 means "no symbol" */
    capsyms = 1024;
    syms = xmalloc(sizeof *syms * (size_t)capsyms);
    memset(&syms[0], 0, sizeof syms[0]);
    syms[0].name = "";
    cur = section_get(".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, 0);
    section_get(".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, 0);
    section_get(".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, 0);
    src_name = in;
    char *text = read_all(in);
    assemble_text(text);
    if (nerrors) return 1;
    layout();
    return write_object(out) ? 1 : 0;
}
