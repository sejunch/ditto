/* io.h: msvcrt's low-level files.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_IO_H
#define DITTO_SDK_IO_H
#include <stddef.h>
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
