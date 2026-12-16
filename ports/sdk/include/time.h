/* time.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_TIME_H
#define DITTO_SDK_TIME_H
#include <stddef.h>
typedef long long time_t;
typedef long clock_t;
#define CLOCKS_PER_SEC 1000
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; };
time_t _time64(time_t *);
struct tm *_localtime64(const time_t *), *_gmtime64(const time_t *);
clock_t clock(void);
size_t strftime(char *, size_t, const char *, const struct tm *);
char *asctime(const struct tm *), *_ctime64(const time_t *);
time_t _mktime64(struct tm *);
double _difftime64(time_t, time_t);
static __inline char *ctime(const time_t *t) { return _ctime64(t); }
static __inline time_t mktime(struct tm *t) { return _mktime64(t); }
static __inline double difftime(time_t a, time_t b) { return _difftime64(a, b); }
static __inline time_t time(time_t *t) { return _time64(t); }
static __inline struct tm *localtime(const time_t *t) { return _localtime64(t); }
static __inline struct tm *gmtime(const time_t *t) { return _gmtime64(t); }
#endif
