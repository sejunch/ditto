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

#endif
