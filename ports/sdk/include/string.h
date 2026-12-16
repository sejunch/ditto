/* string.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_STRING_H
#define DITTO_SDK_STRING_H
#include <stddef.h>
void *memcpy(void *, const void *, size_t), *memmove(void *, const void *, size_t), *memset(void *, int, size_t);
void *memchr(const void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *), strspn(const char *, const char *), strcspn(const char *, const char *);
char *strcpy(char *, const char *), *strncpy(char *, const char *, size_t), *strcat(char *, const char *);
char *strncat(char *, const char *, size_t), *strchr(const char *, int), *strrchr(const char *, int);
char *strstr(const char *, const char *), *strpbrk(const char *, const char *), *strtok(char *, const char *);
char *_strdup(const char *), *_strlwr(char *), *_strupr(char *), *strerror(int);
int strcmp(const char *, const char *), strncmp(const char *, const char *, size_t);
int _stricmp(const char *, const char *), _strnicmp(const char *, const char *, size_t);
#define strdup _strdup
#define stricmp _stricmp
#define strnicmp _strnicmp
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define strlwr _strlwr
#define strupr _strupr
#endif
