/* msvcrt's stdio, as much as the game uses.  SPDX-License-Identifier: MIT */
#ifndef DITTO_W_STDIO_H
#define DITTO_W_STDIO_H
#include <stdarg.h>
#include <stddef.h>
typedef struct _iobuf FILE;
FILE *__acrt_iob_func(unsigned);
#define stdin (__acrt_iob_func(0))
#define stdout (__acrt_iob_func(1))
#define stderr (__acrt_iob_func(2))
FILE *fopen(const char *, const char *);
int fclose(FILE *), fflush(FILE *), fputs(const char *, FILE *), puts(const char *);
size_t fwrite(const void *, size_t, size_t, FILE *);
int printf(const char *, ...), fprintf(FILE *, const char *, ...), sscanf(const char *, const char *, ...);
int snprintf(char *, size_t, const char *, ...), vsnprintf(char *, size_t, const char *, va_list);
#endif
