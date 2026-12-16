/*
 * dlla.dll: imports dllb.dll, exports by name, by ordinal only and by
 * forwarding, keeps static TLS and counts what its DllMain hears.
 *
 * SPDX-License-Identifier: MIT
 */
#include "common.h"

IMP int mul(int, int);
IMP int next_seq(void);

EXPORT int attach_seq = -1;      /* next_seq() when dlla started: 100 if dllb was ready */
EXPORT int counts[4];            /* DllMain calls by reason */
static __declspec(thread) int tls_var = 7;

EXPORT int add(int a, int b) { return a + b; }
EXPORT int square_plus(int x) { return mul(x, x) + 1; }
int secret(void) { return 55; }       /* exported by ordinal 5 only (dlla.def) */

/* this thread's tls_var, then one more */
EXPORT int tls_value(void) { return tls_var++; }

BOOL WINAPI DllMain(HMODULE m, DWORD why, void *reserved)
{
    if (why < 4) counts[why]++;
    if (why == DLL_PROCESS_ATTACH) attach_seq = next_seq();
    if (why == DLL_PROCESS_DETACH) out("dlla: DLL_PROCESS_DETACH\n");
    return TRUE;
}
