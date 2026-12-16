/* stdlib.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_STDLIB_H
#define DITTO_SDK_STDLIB_H
#include <stddef.h>
#define RAND_MAX 0x7fff
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define _MAX_PATH 260
void *malloc(size_t), *calloc(size_t, size_t), *realloc(void *, size_t);
void free(void *);
__declspec(noreturn) void exit(int), abort(void), _exit(int);
int atexit(void (*)(void));
char *getenv(const char *);
int _putenv(const char *);
#define putenv _putenv
int system(const char *);
int abs(int), atoi(const char *), rand(void);
long labs(long), atol(const char *), strtol(const char *, char **, int);
unsigned long strtoul(const char *, char **, int);
double atof(const char *), strtod(const char *, char **);
void srand(unsigned);
void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
void *bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));
char *_itoa(int, char *, int);
#define itoa _itoa
#endif
