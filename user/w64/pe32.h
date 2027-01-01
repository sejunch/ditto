/*
 * pe32.h: between the 32-bit call layer (pe32.c) and the C runtime of
 * 32-bit programs (crt32.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PE32_H
#define PE32_H

#include <stddef.h>
#include <stdint.h>

/* pe32.c */
uint32_t pe32_call32(uint32_t fn, const uint32_t *args, int n);  /* a 32-bit function of the program, its eax */
uint32_t pe32_import_stub(const char *dll, const char *name);    /* a 32-bit address that calls winrun's function */
uint16_t *pe32_fcw(void);               /* the program's x87 control word, kept while winrun's code runs */
uint32_t pe32_vars_reg(int which);      /* the program's ebx, esi, edi, ebp at its call: 0..3 */
uint32_t *pe32_arg_cell(int which);     /* argc, argv, wargv, environ, wenviron: cells below 4 GiB */
void pe32_widen(const void *fmt, int wide, const uint32_t *ap, uint64_t *out, int max);  /* printf's arguments */
uint32_t pe32_run32(uint32_t fn, const uint32_t *args, int n);  /* a 32-bit function (up to 6 arguments) from any thread */
uint32_t pe32_stub(const char *name, const char *sig, void *fn); /* a 32-bit address that calls fn, by sig */
/* winrun --missing: a 32-bit import 2 callable, 1 without its signature yet, 0 missing (name NULL: ordinal ord) */
int pe32_import_state(const char *dll, const char *name, uint32_t ord);

/* gameio32.c: game sound and input; its signature (and in *fn its own
 * function, or NULL for winrun's 64-bit one), or NULL */
const char *gio32_sig(const char *name, void **fn);
uint32_t gio32_create(uint64_t clsid, uint64_t iid, uint64_t out);    /* CoCreateInstance of its classes */

/* msvcp32.c: msvcp100 to msvcp140 and the RTTI of vcruntime140 and msvcrt: as gio32_sig;
 * msvcp32_native gives what is imported as an address (member functions,
 * type_info's vtable; make 0: only whether).  dll: the DLL it is imported from, which
 * picks the iostreams' layouts (NULL: any, for the signature alone) */
const char *msvcp32_sig(const char *dll, const char *name, void **fn);
uint32_t msvcp32_native(const char *dll, const char *name, int make);
/* pe32.c: throw a C++ exception (an object and its ThrowInfo, below 4 GiB)
 * from inside a call the program made */
_Noreturn void pe32_cxx_throw(uint32_t obj, uint32_t ti);

/* gl32.c: opengl32 and glu32; as gio32_sig (*fn NULL: gl.c's own) */
const char *gl32_sig(const char *name, void **fn);
/* and whether a call to it may wait in pe32.c's ring until the next call into
 * winrun that is not one (0: no; else how its arguments are kept: pe32.c's
 * stub_batch) */
uint32_t gl32_batch(const char *name, const char *sig);
/* a call whose array's size its pname gives (glLightfv...): gl32_batch puts
 * the table to find it in at this bit, and gl32_pnames writes table k (pname,
 * bytes, ..., 0; the words written, at most max) */
#define GL32_PNAME_SHIFT 25
#define GL32_PNAME_TABLES 16
int gl32_pnames(unsigned k, uint32_t *out, int max);

/* crt32.c */
const char *crt32_sig(const char *name);                        /* NULL: not one of its own */
void *crt32_fn(const char *dll, const char *name);          /* its function, or winrun's 64-bit one (dll: NULL any) */
uint32_t crt32_native(const char *name, int make);   /* a variable or a 32-bit helper; 0: none (make 0: only whether) */
void *crt32_file64(uint32_t f);                                  /* a 32-bit FILE: winrun's own, or NULL */
uint32_t crt32_file32(void *f);                                  /* and back (a stand-in below 4 GiB) */
void crt32_file_sync(uint32_t f);                                /* the stand-in's flags after a call */
uint32_t crt32_low_copy(const void *key, const void *p, size_t n);   /* a per-thread copy below 4 GiB */
uint32_t *crt32_errno_cell(void);                                /* the thread's errno as the program sees it */

#endif
