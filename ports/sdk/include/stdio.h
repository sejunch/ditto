/* stdio.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_STDIO_H
#define DITTO_SDK_STDIO_H
#include <stdarg.h>
#include <stddef.h>
typedef struct _iobuf { char *_ptr; int _cnt; char *_base; int _flag, _file, _charbuf, _bufsiz; char *_tmpfname; } FILE;
typedef long long fpos_t;
FILE *__iob_func(void);
#define stdin (&__iob_func()[0])
#define stdout (&__iob_func()[1])
#define stderr (&__iob_func()[2])
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ 512
#define FILENAME_MAX 260
#define _MAX_PATH 260
FILE *fopen(const char *, const char *), *freopen(const char *, const char *, FILE *), *_fdopen(int, const char *);
int fclose(FILE *), fflush(FILE *), fputs(const char *, FILE *), puts(const char *), fputc(int, FILE *), putc(int, FILE *);
int putchar(int), fgetc(FILE *), getc(FILE *), getchar(void), ungetc(int, FILE *), feof(FILE *), ferror(FILE *);
char *fgets(char *, int, FILE *);
size_t fwrite(const void *, size_t, size_t, FILE *), fread(void *, size_t, size_t, FILE *);
int fseek(FILE *, long, int);
long ftell(FILE *);
void rewind(FILE *), clearerr(FILE *), setbuf(FILE *, char *);
int setvbuf(FILE *, char *, int, size_t);
int remove(const char *), rename(const char *, const char *), _unlink(const char *);
int _fileno(FILE *);
int printf(const char *, ...), fprintf(FILE *, const char *, ...), sprintf(char *, const char *, ...);
int vprintf(const char *, va_list), vfprintf(FILE *, const char *, va_list), vsprintf(char *, const char *, va_list);
int _snprintf(char *, size_t, const char *, ...), _vsnprintf(char *, size_t, const char *, va_list);
int scanf(const char *, ...), fscanf(FILE *, const char *, ...), sscanf(const char *, const char *, ...);
void perror(const char *);
int snprintf(char *, size_t, const char *, ...), vsnprintf(char *, size_t, const char *, va_list);
int vsscanf(const char *, const char *, va_list);
FILE *tmpfile(void), *_popen(const char *, const char *);
char *tmpnam(char *);
int _pclose(FILE *);
int fgetpos(FILE *, fpos_t *), fsetpos(FILE *, const fpos_t *);
int _fseeki64(FILE *, long long, int);
long long _ftelli64(FILE *);
#define _IOFBF 0x0000
#define _IOLBF 0x0040
#define _IONBF 0x0004
#define L_tmpnam 14
#define popen _popen
#define pclose _pclose
#define fileno _fileno
#define unlink _unlink
#endif
