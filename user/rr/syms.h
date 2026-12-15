/*
 * syms.h: what the debugger knows about a program from its ELF file: the
 * symbol table and the DWARF line table (.debug_line, versions 2 to 5).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_RR_SYMS_H
#define DITTO_RR_SYMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sym {
    uint64_t addr, size;
    const char *name;
    bool func;
};

/* One row of the line table, after relocation.  A sequence ends with a
 * row whose line is 0 (the address just past its code). */
struct line_row {
    uint64_t addr;
    uint32_t file;              /* index into program.files */
    uint32_t line;
    bool stmt;                  /* a recommended breakpoint address */
};

struct program {
    uint64_t base;              /* load bias: 0 for a fixed-address program */
    char *strtab;               /* owned copies */
    struct sym *syms;           /* functions and data, sorted by address */
    size_t nsyms;
    struct line_row *rows;      /* sorted by address */
    size_t nrows;
    char **files;
    size_t nfiles;
    bool is_pie;
};

/* Read path's symbols and line table; base is the load bias.  Returns 0,
 * or -1 if the file is not a readable x86-64 ELF.  A program without
 * symbols or line information loads, with nothing in it. */
int prog_load(struct program *p, const char *path, uint64_t base);
void prog_free(struct program *p);

/* The symbol containing addr (functions first), or NULL. */
const struct sym *sym_at(const struct program *p, uint64_t addr);
const struct sym *sym_named(const struct program *p, const char *name);

/* The row in effect at addr, or NULL where there is no line information. */
const struct line_row *row_at(const struct program *p, uint64_t addr);
/* The row that starts exactly at addr with stmt set, or NULL. */
const struct line_row *stmt_at(const struct program *p, uint64_t addr);

/* Breakpoint addresses for "file:line" (file matched by its last path
 * components): the first statement address in each function that has code
 * for the line, or for the next line that has code.  Returns the count
 * (at most max) and sets *got_line to the line used. */
int line_addrs(const struct program *p, const char *file, uint32_t line, uint64_t *out, int max,
               uint32_t *got_line);

/* "name+0x12 (file.c:34)" into buf. */
void describe_addr(const struct program *p, uint64_t addr, char *buf, size_t len);

#endif
