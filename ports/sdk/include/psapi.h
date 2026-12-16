/*
 * psapi.h: process listing.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_PSAPI_H
#define DITTO_SDK_PSAPI_H
#include <windows.h>
BOOL WINAPI EnumProcesses(DWORD *, DWORD, DWORD *);
#endif
