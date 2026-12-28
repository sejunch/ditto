/*
 * msvcp.h: the C++ standard library's machinery (msvcp.c), for the
 * 64-bit msvcp140.dll and the 32-bit one (msvcp32.c).  Each takes the
 * size of a pointer in the program (ps: 4 or 8), as the objects are the
 * program's and laid out for it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MSVCP_H
#define MSVCP_H

#include <stdint.h>

#include "w64.h"

/* _Thrd_result */
#define MSVCP_THRD_SUCCESS 0
#define MSVCP_THRD_NOMEM 1
#define MSVCP_THRD_TIMEDOUT 2
#define MSVCP_THRD_BUSY 3
#define MSVCP_THRD_ERROR 4

void msvcp_mtx_init(uint8_t *m, int type, int ps);
int msvcp_mtx_lock(uint8_t *m, int ps);
int msvcp_mtx_trylock(uint8_t *m, int ps);
int msvcp_mtx_timedlock(uint8_t *m, int ps, long ms);
int msvcp_mtx_unlock(uint8_t *m, int ps);
int msvcp_mtx_current_owns(uint8_t *m, int ps);
void msvcp_mtx_set_owner(uint8_t *m, int ps, int mine);    /* _Mtx_reset_owner (1), _Mtx_clear_owner (0) */
int msvcp_cnd_wait(uint8_t *c, uint8_t *m, int ps, long ms);    /* ms < 0: no limit */
int msvcp_cnd_wake(uint8_t *c, int ps, int all);

int64_t msvcp_xtime_ticks(void);                 /* 100 ns since 1970 */
long msvcp_xtime_ms_from_now(const void *xt);    /* an xtime: { int64_t sec; int32_t nsec } */
long msvcp_xtime_diff_ms(const void *a, const void *b);
int msvcp_xtime_fill(void *xt, int base);       /* xtime_get */
int64_t msvcp_perf_counter(void);
int64_t msvcp_perf_frequency(void);
void msvcp_sleep_ms(long ms);
void msvcp_yield(void);
unsigned msvcp_hardware_concurrency(void);
int msvcp_thrd_join(HANDLE h, int *res);
int msvcp_thrd_detach(HANDLE h);

void msvcp_lockit(int kind, int on);
int msvcp_winerror_map(int e);
const char *msvcp_syserror_map(int e);
const char *msvcp_cpp_error(int code);           /* _Throw_Cpp_error's words */
unsigned msvcp_random_device(void);

/* msvcpio.c: iostreams and the locale.  For 32-bit programs (msvcp32.c) the
 * cdecl functions by signature, the members and objects by address; for
 * 64-bit ones (exports.c) the function or the object.  dll is the DLL the
 * name is imported from ("msvcp100", a path, or NULL for a question about
 * the signature alone): its version picks the layouts (msvcp100 lays
 * basic_streambuf and the facets out otherwise than msvcp110 to 140). */
const char *msvcpio_sig(const char *dll, const char *name, void **fn);
uint32_t msvcpio_native32(const char *dll, const char *name, int make);
void *msvcpio_lookup64(const char *dll, const char *name);
int msvcp_version(const char *dll);              /* "msvcp100" -> 100; 0 for another DLL or NULL */

/* msvcpstr.c: the std::basic_string<char>, <wchar_t> and <unsigned short> that
 * msvcp71, msvcp80 and msvcp90 export, and msvcp60's reference-counted one (v 60:
 * the version of the DLL the name comes from); reached through the three above */
const char *msvcpstr_sig(int v, const char *name, void **fn);
uint32_t msvcpstr_native32(int v, const char *name, int make);
void *msvcpstr_lookup64(int v, const char *name);

/* msvcp32.c, for msvcpio.c: a member function's 32-bit entry; a call of
 * 32-bit code: a __thiscall one (the object in ecx) and a plain one, with
 * their 4-byte argument slots; ios_base::failure thrown */
uint32_t msvcp32_entry(const char *name, const char *sig, void *fn);
uint32_t msvcp32_thiscall(uint32_t fn, uint32_t self, const uint32_t *slots, int n);
uint32_t msvcp32_call(uint32_t fn, const uint32_t *slots, int n);
_Noreturn void msvcp32_throw_failure(const char *what);
_Noreturn void msvcp32_throw_string(int range);    /* std::out_of_range (range) or std::length_error */

/* cxx.c: the C++ exceptions winrun's runtime throws in 64-bit programs (msvcp32.c
 * has the 32-bit ones): the class, with its bases and std::exception */
enum {
    CXX_BAD_ALLOC, CXX_LENGTH, CXX_OUT_OF_RANGE, CXX_INVALID_ARG, CXX_OVERFLOW, CXX_RUNTIME, CXX_BAD_FUNCTION_CALL,
    CXX_SYSTEM, CXX_BAD_CAST, CXX_BAD_TYPEID, CXX_REGEX, CXX_FAILURE, CXX_NKINDS
};
struct context;
/* from the registers of the Windows code that called winrun (code: system_error's value) */
_Noreturn void w64_cxx_throw_std(struct context *c, int kind, const char *what, int code);
/* from inside winrun, to the caller of the guard it was reached through;
 * returns only if there is none */
void w64_cxx_throw_here(int kind, const char *what, int code);
/* an entry for fn that lets it throw from inside (made once for each fn) */
void *w64_cxx_guard(void *fn);

#endif
