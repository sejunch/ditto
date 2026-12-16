/* process.h: msvcrt's threads and processes.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_PROCESS_H
#define DITTO_SDK_PROCESS_H
#include <stddef.h>
#include <stdint.h>
uintptr_t _beginthreadex(void *, unsigned, unsigned(__stdcall *)(void *), void *, unsigned, unsigned *);
void _endthreadex(unsigned);
uintptr_t _beginthread(void(__cdecl *)(void *), unsigned, void *);
void _endthread(void);
int _getpid(void);
#define getpid _getpid
#endif
