/*
 * dllb.dll: the DLL that dlla.dll imports, so it must be ready first.
 * Linked at the same preferred base as dlla.dll: one of them is moved.
 *
 * SPDX-License-Identifier: MIT
 */
#include "common.h"

static int seq;
static const char greeting[] = "dllb의 문자열";
EXPORT const char *dllb_greeting = greeting;     /* a pointer the loader must relocate */

EXPORT int mul(int a, int b) { return a * b; }

/* each caller gets the next number; 100 once dllb's DllMain has run */
EXPORT int next_seq(void) { return seq++; }

EXPORT void raise_it(void)
{
    RaiseException(0xE0004321, 0, 0, NULL);
}

BOOL WINAPI DllMain(HMODULE m, DWORD why, void *reserved)
{
    if (why == DLL_PROCESS_ATTACH) seq = 100;
    if (why == DLL_PROCESS_DETACH) out("dllb: DLL_PROCESS_DETACH\n");
    return TRUE;
}
