/*
 * dllc.dll: loaded at run time with LoadLibrary.  Asks not to hear of
 * threads (DisableThreadLibraryCalls).
 *
 * SPDX-License-Identifier: MIT
 */
#include "common.h"

static int calls[4];

EXPORT int hello(void) { return 42; }
EXPORT int dllc_calls(int why) { return calls[why]; }
int three(void) { return 3; }        /* ordinal 3 only (dllc.def) */

BOOL WINAPI DllMain(HMODULE m, DWORD why, void *reserved)
{
    if (why < 4) calls[why]++;
    if (why == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(m);
    return TRUE;
}
