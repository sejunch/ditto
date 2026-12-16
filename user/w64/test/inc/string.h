/* SPDX-License-Identifier: MIT */
#ifndef DITTO_W_STRING_H
#define DITTO_W_STRING_H
#include <stddef.h>
void *memcpy(void *, const void *, size_t), *memset(void *, int, size_t), *memmove(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t), strcmp(const char *, const char *);
size_t strlen(const char *);
char *strstr(const char *, const char *);
#endif
