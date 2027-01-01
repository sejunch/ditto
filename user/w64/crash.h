/*
 * crash.h: the crash report and what it draws on (crash.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_CRASH_H
#define W64_CRASH_H

#include <stdint.h>
#include <stdio.h>

/* the ring of the last Windows functions called */
void w64_ring_note(const char *name);
/* fn, or a stub that notes name in the ring and jumps to fn (64-bit) */
void *w64_ring_stub(const char *dll, const char *name, void *fn);
/* a missing function the program called ("kernel32.dll!Foo"): 1 the first time */
int w64_note_called_missing(const char *what);
/* the imports module.c found missing at load, "dll!name, ..." */
const char *w64_missing_imports(void);
/* winrun's function for a Windows DLL nearest below addr (exports.c) */
int w64_export_near(const void *addr, const char **dll, const char **name, uint64_t *fn);

/* the named export at or before rva of an image mapped at base */
const char *w64_export_before(const uint8_t *base, uint64_t size, uint32_t rva, uint32_t *off);
/* a 64-bit address as "module+0xoff (Export+0xoff)"; 0 if in no module */
int w64_addr_name(char *buf, size_t n, uint64_t a);
/* whether the code before a return address is a call */
int w64_after_call(const uint8_t *a);

/* the report: open (its first lines written), the common end, close and say where */
FILE *w64_crash_open(const char *exe, char *path, size_t n);
void w64_crash_tail(FILE *f);
void w64_crash_done(FILE *f, const char *path);
extern void (*w64_crash_more)(FILE *f);     /* more for the end (pe32.c) */

#endif
