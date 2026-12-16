/* setjmp.h as msvcrt.dll has it on x64.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_SETJMP_H
#define DITTO_SDK_SETJMP_H
typedef struct __declspec(align(16)) { unsigned long long part[2]; } _SETJMP_FLOAT128;
typedef _SETJMP_FLOAT128 jmp_buf[16];
int __cdecl _setjmp(jmp_buf, void *);
__declspec(noreturn) void __cdecl longjmp(jmp_buf, int);
/* a frame of 0: longjmp only restores the registers, which is all C needs */
#define setjmp(b) _setjmp((b), 0)
#endif
