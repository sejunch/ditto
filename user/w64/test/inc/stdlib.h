/* SPDX-License-Identifier: MIT */
#ifndef DITTO_W_STDLIB_H
#define DITTO_W_STDLIB_H
#include <stddef.h>
void *malloc(size_t), *calloc(size_t, size_t), *realloc(void *, size_t);
void free(void *);
__declspec(noreturn) void exit(int);
char *getenv(const char *);
int abs(int), atoi(const char *);
double atof(const char *);
unsigned long strtoul(const char *, char **, int);
#endif
