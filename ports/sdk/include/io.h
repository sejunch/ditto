/* io.h: msvcrt's low-level files.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_IO_H
#define DITTO_SDK_IO_H
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#define _A_NORMAL 0x00
#define _A_RDONLY 0x01
#define _A_HIDDEN 0x02
#define _A_SYSTEM 0x04
#define _A_SUBDIR 0x10
#define _A_ARCH 0x20
/* _findfirst on 64-bit msvcrt: 64-bit times, 32-bit size */
struct _finddata_t {
    unsigned attrib;
    long long time_create, time_access, time_write;
    unsigned long size;
    char name[260];
};
intptr_t _findfirst(const char *, struct _finddata_t *);
int _findnext(intptr_t, struct _finddata_t *);
int _findclose(intptr_t);
int _open(const char *, int, ...), _close(int), _read(int, void *, unsigned), _write(int, const void *, unsigned);
long _lseek(int, long, int), _filelength(int);
int _access(const char *, int), _isatty(int), _dup(int), _dup2(int, int);
#define open _open
#define close _close
#define read _read
#define write _write
#define lseek _lseek
#define access _access
#endif
