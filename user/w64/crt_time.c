/*
 * crt_time.c: time in the Windows C runtime.
 *
 * Windows' struct tm is the nine ints of C, without musl's two extra
 * fields, so every function converts.  time_t is 64 bits (the *32
 * forms take 32), times before 1970 or after the year 3000 are refused
 * as on Windows, asctime writes the day with two digits ("Jan 02"), and
 * strftime is Windows' own, with the '#' flag.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "crt.h"

struct wtm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};

#define MAX_TIME64 32535215999LL        /* 3000-12-31 23:59:59 UTC */
#define MAX_TIME32 0x7fffffffLL

static void to_w(struct wtm *w, const struct tm *t)
{
    w->tm_sec = t->tm_sec;
    w->tm_min = t->tm_min;
    w->tm_hour = t->tm_hour;
    w->tm_mday = t->tm_mday;
    w->tm_mon = t->tm_mon;
    w->tm_year = t->tm_year;
    w->tm_wday = t->tm_wday;
    w->tm_yday = t->tm_yday;
    w->tm_isdst = t->tm_isdst;
}

static void from_w(struct tm *t, const struct wtm *w)
{
    memset(t, 0, sizeof *t);
    t->tm_sec = w->tm_sec;
    t->tm_min = w->tm_min;
    t->tm_hour = w->tm_hour;
    t->tm_mday = w->tm_mday;
    t->tm_mon = w->tm_mon;
    t->tm_year = w->tm_year;
    t->tm_wday = w->tm_wday;
    t->tm_yday = w->tm_yday;
    t->tm_isdst = w->tm_isdst;
}

/* ---- the time zone ---- */

W64_DATA int crt__daylight;
W64_DATA LONG crt__timezone;
W64_DATA LONG crt__dstbias = -3600;
static char tzname0[64] = "UTC", tzname1[64] = "UTC";
W64_DATA char *crt__tzname[2] = {tzname0, tzname1};

WINAPI void crt__tzset(void)
{
    tzset();
    crt__daylight = daylight;
    crt__timezone = (LONG)timezone;
    snprintf(tzname0, sizeof tzname0, "%s", tzname[0] ? tzname[0] : "UTC");
    snprintf(tzname1, sizeof tzname1, "%s", tzname[1] ? tzname[1] : tzname0);
}

__attribute__((constructor)) static void tz_init(void) { crt__tzset(); }

WINAPI int *crt___daylight(void) { return &crt__daylight; }
WINAPI LONG *crt___timezone(void) { return &crt__timezone; }
WINAPI LONG *crt___dstbias(void) { return &crt__dstbias; }
WINAPI char **crt___tzname(void) { return crt__tzname; }
WINAPI int *crt___p__daylight(void) { return &crt__daylight; }
WINAPI LONG *crt___p__timezone(void) { return &crt__timezone; }
WINAPI LONG *crt___p__dstbias(void) { return &crt__dstbias; }
WINAPI char **crt___p__tzname(void) { return crt__tzname; }

WINAPI int crt__get_daylight(int *v)
{
    if (!v) return crt_inval(W_EINVAL);
    *v = crt__daylight;
    return 0;
}

WINAPI int crt__get_timezone(LONG *v)
{
    if (!v) return crt_inval(W_EINVAL);
    *v = crt__timezone;
    return 0;
}

WINAPI int crt__get_dstbias(LONG *v)
{
    if (!v) return crt_inval(W_EINVAL);
    *v = crt__dstbias;
    return 0;
}

WINAPI int crt__get_tzname(size_t *ret, char *buf, size_t n, int i)
{
    if (!ret || (i != 0 && i != 1) || (!buf && n)) return crt_inval(W_EINVAL);
    *ret = strlen(crt__tzname[i]) + 1;
    if (!buf) return 0;
    if (*ret > n) return crt_inval(W_ERANGE);
    memcpy(buf, crt__tzname[i], *ret);
    return 0;
}

/* ---- the clock ---- */

static int64_t now_ns(clockid_t c)
{
    struct timespec ts;
    clock_gettime(c, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int64_t start_ns;
__attribute__((constructor)) static void clock_init(void) { start_ns = now_ns(CLOCK_MONOTONIC); }

/* Windows' clock() counts wall time since the program started, in ms */
WINAPI LONG crt_clock(void) { return (LONG)((now_ns(CLOCK_MONOTONIC) - start_ns) / 1000000); }

WINAPI int64_t crt__time64(int64_t *t)
{
    int64_t v = now_ns(CLOCK_REALTIME) / 1000000000;
    if (t) *t = v;
    return v;
}

WINAPI int32_t crt__time32(int32_t *t)
{
    int64_t v = crt__time64(NULL);
    if (v > MAX_TIME32) v = -1;
    if (t) *t = (int32_t)v;
    return (int32_t)v;
}

WINAPI int64_t crt_time(int64_t *t) { return crt__time64(t); }

struct timespec64_w {
    int64_t tv_sec;
    LONG tv_nsec;
    int pad;
};
struct timespec32_w {
    int32_t tv_sec;
    LONG tv_nsec;
};

WINAPI int crt__timespec64_get(struct timespec64_w *ts, int base)
{
    if (!ts) return crt_inval(W_EINVAL), 0;
    if (base != 1) return 0;        /* TIME_UTC */
    int64_t ns = now_ns(CLOCK_REALTIME);
    ts->tv_sec = ns / 1000000000;
    ts->tv_nsec = (LONG)(ns % 1000000000);
    return base;
}

WINAPI int crt__timespec32_get(struct timespec32_w *ts, int base)
{
    if (!ts) return crt_inval(W_EINVAL), 0;
    if (base != 1) return 0;
    int64_t ns = now_ns(CLOCK_REALTIME);
    ts->tv_sec = (int32_t)(ns / 1000000000);
    ts->tv_nsec = (LONG)(ns % 1000000000);
    return base;
}

WINAPI int crt_timespec_get(struct timespec64_w *ts, int base) { return crt__timespec64_get(ts, base); }

struct timeb64_w {
    int64_t time;
    unsigned short millitm;
    short timezone, dstflag;
};
struct timeb32_w {
    int32_t time;
    unsigned short millitm;
    short timezone, dstflag;
};

static void ftime_parts(int64_t *sec, unsigned short *ms, short *tz, short *dst)
{
    int64_t ns = now_ns(CLOCK_REALTIME);
    *sec = ns / 1000000000;
    *ms = (unsigned short)(ns / 1000000 % 1000);
    *tz = (short)(crt__timezone / 60);
    time_t t = (time_t)*sec;
    struct tm tm;
    localtime_r(&t, &tm);
    *dst = tm.tm_isdst > 0;
}

WINAPI void crt__ftime64(struct timeb64_w *tb)
{
    if (!tb) {
        crt_inval(W_EINVAL);
        return;
    }
    ftime_parts(&tb->time, &tb->millitm, &tb->timezone, &tb->dstflag);
}

WINAPI int crt__ftime64_s(struct timeb64_w *tb)
{
    if (!tb) return crt_inval(W_EINVAL);
    crt__ftime64(tb);
    return 0;
}

WINAPI void crt__ftime32(struct timeb32_w *tb)
{
    if (!tb) {
        crt_inval(W_EINVAL);
        return;
    }
    int64_t s;
    ftime_parts(&s, &tb->millitm, &tb->timezone, &tb->dstflag);
    tb->time = (int32_t)s;
}

WINAPI int crt__ftime32_s(struct timeb32_w *tb)
{
    if (!tb) return crt_inval(W_EINVAL);
    crt__ftime32(tb);
    return 0;
}

WINAPI void crt__ftime(struct timeb64_w *tb) { crt__ftime64(tb); }
WINAPI int crt__ftime_s(struct timeb64_w *tb) { return crt__ftime64_s(tb); }

WINAPI double crt_difftime(int64_t a, int64_t b) { return (double)(a - b); }
WINAPI double crt__difftime64(int64_t a, int64_t b) { return (double)(a - b); }
WINAPI double crt__difftime32(int32_t a, int32_t b) { return (double)a - b; }

/* ---- breaking a time down ---- */

static __thread struct wtm tm_buf;

static int break_down(struct wtm *out, int64_t t, int64_t max, int local)
{
    if (t < 0 || t > max) {
        if (out) memset(out, 0xff, sizeof *out);
        return W_EINVAL;
    }
    time_t tt = (time_t)t;
    struct tm r;
    if (!(local ? localtime_r(&tt, &r) : gmtime_r(&tt, &r))) return W_EINVAL;
    to_w(out, &r);
    return 0;
}

#define BREAK(name, T, max, local)                                             \
    WINAPI struct wtm *name(const T *t)                                        \
    {                                                                          \
        if (!t) return crt_inval(W_EINVAL), NULL;                              \
        int e = break_down(&tm_buf, *t, max, local);                           \
        if (e) return crt_set_errno(e), NULL;                                  \
        return &tm_buf;                                                        \
    }                                                                          \
    WINAPI int name##_s(struct wtm *out, const T *t)                           \
    {                                                                          \
        if (!out) return crt_inval(W_EINVAL);                                  \
        if (!t) {                                                              \
            memset(out, 0xff, sizeof *out);                                    \
            return crt_inval(W_EINVAL);                                        \
        }                                                                      \
        int e = break_down(out, *t, max, local);                               \
        return e ? crt_inval(e) : 0;                                           \
    }

BREAK(crt__localtime64, int64_t, MAX_TIME64, 1)
BREAK(crt__gmtime64, int64_t, MAX_TIME64, 0)
BREAK(crt__localtime32, int32_t, MAX_TIME32, 1)
BREAK(crt__gmtime32, int32_t, MAX_TIME32, 0)

WINAPI struct wtm *crt_localtime(const int64_t *t) { return crt__localtime64(t); }
WINAPI struct wtm *crt_gmtime(const int64_t *t) { return crt__gmtime64(t); }

/* mktime: the fields may be out of range; they come back normalised */
static int64_t make_time(struct wtm *w, int64_t max, int local)
{
    if (!w) return crt_inval(W_EINVAL), -1;
    struct tm t;
    from_w(&t, w);
    time_t r = local ? mktime(&t) : timegm(&t);
    if (r == (time_t)-1 && !(t.tm_year == 69 && t.tm_mon == 11 && t.tm_mday == 31)) return crt_set_errno(W_EINVAL), -1;
    if (r < 0 || r > max) return crt_set_errno(W_EINVAL), -1;
    to_w(w, &t);
    return r;
}

WINAPI int64_t crt__mktime64(struct wtm *w) { return make_time(w, MAX_TIME64, 1); }
WINAPI int32_t crt__mktime32(struct wtm *w) { return (int32_t)make_time(w, MAX_TIME32, 1); }
WINAPI int64_t crt_mktime(struct wtm *w) { return make_time(w, MAX_TIME64, 1); }
WINAPI int64_t crt__mkgmtime64(struct wtm *w) { return make_time(w, MAX_TIME64, 0); }
WINAPI int32_t crt__mkgmtime32(struct wtm *w) { return (int32_t)make_time(w, MAX_TIME32, 0); }
WINAPI int64_t crt__mkgmtime(struct wtm *w) { return make_time(w, MAX_TIME64, 0); }

/* ---- writing a time ---- */

static const char *const day_abbr[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const day_full[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *const mon_abbr[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *const mon_full[] = {"January", "February", "March",     "April",   "May",      "June",
                                       "July",    "August",   "September", "October", "November", "December"};

static int valid_tm(const struct wtm *w)
{
    return w->tm_sec >= 0 && w->tm_sec <= 60 && w->tm_min >= 0 && w->tm_min <= 59 && w->tm_hour >= 0 &&
           w->tm_hour <= 23 && w->tm_mday >= 1 && w->tm_mday <= 31 && w->tm_mon >= 0 && w->tm_mon <= 11 &&
           w->tm_wday >= 0 && w->tm_wday <= 6 && w->tm_yday >= 0 && w->tm_yday <= 365 && w->tm_year >= 0;
}

/* "Wed Jan 02 02:03:55 1980\n", 26 bytes with the NUL */
static void asc(char *out, const struct wtm *w)
{
    snprintf(out, 26, "%s %s %02d %02d:%02d:%02d %04d\n", day_abbr[w->tm_wday], mon_abbr[w->tm_mon], w->tm_mday,
             w->tm_hour, w->tm_min, w->tm_sec, (w->tm_year + 1900) % 10000);
}

static __thread char asc_buf[26];
static __thread WCHAR wasc_buf[26];

static void widen26(WCHAR *out, const char *s)
{
    for (int i = 0; i < 26; i++) {
        out[i] = (unsigned char)s[i];
        if (!s[i]) break;
    }
}

WINAPI char *crt_asctime(const struct wtm *w)
{
    if (!w || !valid_tm(w)) return crt_inval(W_EINVAL), NULL;
    asc(asc_buf, w);
    return asc_buf;
}

WINAPI int crt_asctime_s(char *buf, size_t n, const struct wtm *w)
{
    if (!buf || !n) return crt_inval(W_EINVAL);
    buf[0] = 0;
    if (!w || !valid_tm(w)) return crt_inval(W_EINVAL);
    if (n < 26) return crt_inval(W_EINVAL);
    asc(buf, w);
    return 0;
}

WINAPI WCHAR *crt__wasctime(const struct wtm *w)
{
    char *s = crt_asctime(w);
    if (!s) return NULL;
    widen26(wasc_buf, s);
    return wasc_buf;
}

WINAPI int crt__wasctime_s(WCHAR *buf, size_t n, const struct wtm *w)
{
    char tmp[26];
    int e = crt_asctime_s(tmp, n < 26 ? n : 26, w);
    if (e) {
        if (buf && n) buf[0] = 0;
        return e;
    }
    widen26(buf, tmp);
    return 0;
}

#define CTIME(name, T, local)                                                  \
    WINAPI char *name(const T *t)                                              \
    {                                                                          \
        struct wtm *w = local(t);                                              \
        return w ? crt_asctime(w) : NULL;                                      \
    }                                                                          \
    WINAPI int name##_s(char *buf, size_t n, const T *t)                       \
    {                                                                          \
        struct wtm w;                                                          \
        if (!buf || !n) return crt_inval(W_EINVAL);                            \
        buf[0] = 0;                                                            \
        if (n < 26) return crt_inval(W_EINVAL);                                \
        int e = local##_s(&w, t);                                              \
        return e ? e : crt_asctime_s(buf, n, &w);                              \
    }
#define WCTIME(name, T, local)                                                 \
    WINAPI WCHAR *name(const T *t)                                             \
    {                                                                          \
        struct wtm *w = local(t);                                              \
        return w ? crt__wasctime(w) : NULL;                                    \
    }                                                                          \
    WINAPI int name##_s(WCHAR *buf, size_t n, const T *t)                      \
    {                                                                          \
        struct wtm w;                                                          \
        if (!buf || !n) return crt_inval(W_EINVAL);                            \
        buf[0] = 0;                                                            \
        if (n < 26) return crt_inval(W_EINVAL);                                \
        int e = local##_s(&w, t);                                              \
        return e ? e : crt__wasctime_s(buf, n, &w);                            \
    }

CTIME(crt__ctime64, int64_t, crt__localtime64)
CTIME(crt__ctime32, int32_t, crt__localtime32)
WCTIME(crt__wctime64, int64_t, crt__localtime64)
WCTIME(crt__wctime32, int32_t, crt__localtime32)

WINAPI char *crt_ctime(const int64_t *t) { return crt__ctime64(t); }
WINAPI WCHAR *crt__wctime(const int64_t *t) { return crt__wctime64(t); }

/* _strdate and _strtime: "MM/DD/YY" and "HH:MM:SS" */
static void now_local(struct tm *t)
{
    time_t s = time(NULL);
    localtime_r(&s, t);
}

static void date_str(char *out)
{
    struct tm t;
    now_local(&t);
    snprintf(out, 9, "%02u/%02u/%02u", (unsigned)(t.tm_mon + 1) % 100, (unsigned)t.tm_mday % 100, (unsigned)t.tm_year % 100);
}

static void time_str(char *out)
{
    struct tm t;
    now_local(&t);
    snprintf(out, 9, "%02u:%02u:%02u", (unsigned)t.tm_hour % 100, (unsigned)t.tm_min % 100, (unsigned)t.tm_sec % 100);
}

WINAPI char *crt__strdate(char *out)
{
    if (!out) return crt_inval(W_EINVAL), NULL;
    date_str(out);
    return out;
}

WINAPI char *crt__strtime(char *out)
{
    if (!out) return crt_inval(W_EINVAL), NULL;
    time_str(out);
    return out;
}

WINAPI int crt__strdate_s(char *out, size_t n)
{
    if (!out || !n) return crt_inval(W_EINVAL);
    out[0] = 0;
    if (n < 9) return crt_inval(W_ERANGE);
    date_str(out);
    return 0;
}

WINAPI int crt__strtime_s(char *out, size_t n)
{
    if (!out || !n) return crt_inval(W_EINVAL);
    out[0] = 0;
    if (n < 9) return crt_inval(W_ERANGE);
    time_str(out);
    return 0;
}

static void widen9(WCHAR *out, const char *s)
{
    for (int i = 0; i < 9; i++) out[i] = (unsigned char)s[i];
}

WINAPI WCHAR *crt__wstrdate(WCHAR *out)
{
    char b[9];
    if (!out) return crt_inval(W_EINVAL), NULL;
    date_str(b);
    widen9(out, b);
    return out;
}

WINAPI WCHAR *crt__wstrtime(WCHAR *out)
{
    char b[9];
    if (!out) return crt_inval(W_EINVAL), NULL;
    time_str(b);
    widen9(out, b);
    return out;
}

WINAPI int crt__wstrdate_s(WCHAR *out, size_t n)
{
    char b[9];
    if (!out || !n) return crt_inval(W_EINVAL);
    out[0] = 0;
    if (n < 9) return crt_inval(W_ERANGE);
    date_str(b);
    widen9(out, b);
    return 0;
}

WINAPI int crt__wstrtime_s(WCHAR *out, size_t n)
{
    char b[9];
    if (!out || !n) return crt_inval(W_EINVAL);
    out[0] = 0;
    if (n < 9) return crt_inval(W_ERANGE);
    time_str(b);
    widen9(out, b);
    return 0;
}

/* ---- strftime ---- */

struct sbuf {
    char *p;
    size_t n, len;
    int full;
};

static void put(struct sbuf *b, const char *s)
{
    for (; *s; s++) {
        if (b->len + 1 >= b->n) {
            b->full = 1;
            return;
        }
        b->p[b->len++] = *s;
    }
}

static void num(struct sbuf *b, int v, int width, int alt)
{
    char t[16];
    if (alt) snprintf(t, sizeof t, "%d", v);
    else snprintf(t, sizeof t, "%0*d", width, v);
    put(b, t);
}

/* ISO 8601 week-based year and week, for %G, %g and %V */
static int is_leap(int y) { return (y % 4 == 0 && y % 100) || y % 400 == 0; }

/* 53 weeks when 1 January is a Thursday, or a Wednesday in a leap year (Monday is 0) */
static int weeks_in(int y, int jan1)
{
    return jan1 == 3 || (jan1 == 2 && is_leap(y)) ? 53 : 52;
}

static int iso_week(const struct wtm *w, int *year)
{
    int y = w->tm_year + 1900, wday = (w->tm_wday + 6) % 7;
    int jan1 = ((wday - w->tm_yday) % 7 + 7) % 7;
    int week = (w->tm_yday - wday + 10) / 7;
    if (week < 1) {
        int pjan1 = ((jan1 - 365 - is_leap(y - 1)) % 7 + 7) % 7;
        y--;
        week = weeks_in(y, pjan1);
    } else if (week > weeks_in(y, jan1)) {
        y++;
        week = 1;
    }
    if (year) *year = y;
    return week;
}

static int fmt(struct sbuf *b, const char *f, const struct wtm *w);

static int one(struct sbuf *b, char c, int alt, const struct wtm *w)
{
    int hour12 = w->tm_hour % 12 ? w->tm_hour % 12 : 12;
    int iy;
    switch (c) {
    case 'a': put(b, day_abbr[w->tm_wday]); break;
    case 'A': put(b, day_full[w->tm_wday]); break;
    case 'b': case 'h': put(b, mon_abbr[w->tm_mon]); break;
    case 'B': put(b, mon_full[w->tm_mon]); break;
    case 'c':
        if (alt) return fmt(b, "%A, %B %#d, %Y %H:%M:%S", w);
        return fmt(b, "%m/%d/%y %H:%M:%S", w);
    case 'C': num(b, (w->tm_year + 1900) / 100, 2, alt); break;
    case 'd': num(b, w->tm_mday, 2, alt); break;
    case 'D': return fmt(b, alt ? "%#m/%#d/%#y" : "%m/%d/%y", w);
    case 'e': {
        char t[8];
        snprintf(t, sizeof t, alt ? "%d" : "%2d", w->tm_mday);
        put(b, t);
        break;
    }
    case 'F': return fmt(b, "%Y-%m-%d", w);
    case 'g': iso_week(w, &iy); num(b, iy % 100, 2, alt); break;
    case 'G': iso_week(w, &iy); num(b, iy, 4, alt); break;
    case 'H': num(b, w->tm_hour, 2, alt); break;
    case 'I': num(b, hour12, 2, alt); break;
    case 'j': num(b, w->tm_yday + 1, 3, alt); break;
    case 'm': num(b, w->tm_mon + 1, 2, alt); break;
    case 'M': num(b, w->tm_min, 2, alt); break;
    case 'n': put(b, "\n"); break;
    case 'p': put(b, w->tm_hour < 12 ? "AM" : "PM"); break;
    case 'r': return fmt(b, "%I:%M:%S %p", w);
    case 'R': return fmt(b, "%H:%M", w);
    case 'S': num(b, w->tm_sec, 2, alt); break;
    case 't': put(b, "\t"); break;
    case 'T': return fmt(b, "%H:%M:%S", w);
    case 'u': num(b, w->tm_wday ? w->tm_wday : 7, 1, alt); break;
    case 'U': num(b, (w->tm_yday + 7 - w->tm_wday) / 7, 2, alt); break;
    case 'V': num(b, iso_week(w, NULL), 2, alt); break;
    case 'w': num(b, w->tm_wday, 1, alt); break;
    case 'W': num(b, (w->tm_yday + 7 - (w->tm_wday + 6) % 7) / 7, 2, alt); break;
    case 'x': return fmt(b, alt ? "%A, %B %#d, %Y" : "%m/%d/%y", w);
    case 'X': return fmt(b, "%H:%M:%S", w);
    case 'y': num(b, (w->tm_year + 1900) % 100, 2, alt); break;
    case 'Y': num(b, w->tm_year + 1900, 4, alt); break;
    case 'z': {
        long off = -(long)crt__timezone + (w->tm_isdst > 0 ? -crt__dstbias : 0);
        char t[16];
        snprintf(t, sizeof t, "%c%02ld%02ld", off < 0 ? '-' : '+', labs(off) / 3600, labs(off) / 60 % 60);
        put(b, t);
        break;
    }
    case 'Z': put(b, crt__tzname[w->tm_isdst > 0]); break;
    case '%': put(b, "%"); break;
    default: return -1;
    }
    return 0;
}

static int fmt(struct sbuf *b, const char *f, const struct wtm *w)
{
    for (; *f; f++) {
        if (*f != '%') {
            char c[2] = {*f, 0};
            put(b, c);
            continue;
        }
        f++;
        int alt = 0;
        if (*f == '#') {
            alt = 1;
            f++;
        }
        /* C99's E and O modifiers mean nothing in the C locale */
        if (*f == 'E' || *f == 'O') f++;
        if (!*f || one(b, *f, alt, w) < 0) return -1;
    }
    return 0;
}

static size_t do_strftime(char *out, size_t n, const char *f, const struct wtm *w)
{
    if (!out || !n) return crt_inval(W_EINVAL), 0;
    out[0] = 0;
    if (!f || !w) return crt_inval(W_EINVAL), 0;
    if (w->tm_mon < 0 || w->tm_mon > 11 || w->tm_wday < 0 || w->tm_wday > 6 || w->tm_yday < 0 ||
        w->tm_yday > 365 || w->tm_hour < 0 || w->tm_hour > 23)
        return crt_inval(W_EINVAL), 0;
    struct sbuf b = {out, n, 0, 0};
    if (fmt(&b, f, w) < 0) {
        out[0] = 0;
        return crt_inval(W_EINVAL), 0;
    }
    if (b.full) {
        out[0] = 0;
        crt_set_errno(W_ERANGE);
        return 0;
    }
    out[b.len] = 0;
    return b.len;
}

WINAPI size_t crt_strftime(char *out, size_t n, const char *f, const struct wtm *w)
{
    return do_strftime(out, n, f, w);
}

WINAPI size_t crt__strftime_l(char *out, size_t n, const char *f, const struct wtm *w, void *loc)
{
    return do_strftime(out, n, f, w);
}

WINAPI size_t crt__Strftime(char *out, size_t n, const char *f, const struct wtm *w, void *lc_time)
{
    return do_strftime(out, n, f, w);
}

static size_t do_wcsftime(WCHAR *out, size_t n, const WCHAR *f, const struct wtm *w)
{
    if (!out || !n) return crt_inval(W_EINVAL), 0;
    out[0] = 0;
    if (!f) return crt_inval(W_EINVAL), 0;
    char *nf = crt_utf8_dup(f);
    size_t cap = n * 4 + 1;
    char *tmp = malloc(cap);
    size_t r = 0;
    if (nf && tmp && (do_strftime(tmp, cap, nf, w) || (!*nf && w))) {
        size_t k = utf8_to_utf16(tmp, strlen(tmp), out, n, NULL);
        if (k >= n) {
            out[0] = 0;
            crt_set_errno(W_ERANGE);
        } else {
            out[k] = 0;
            r = k;
        }
    }
    free(nf);
    free(tmp);
    return r;
}

WINAPI size_t crt_wcsftime(WCHAR *out, size_t n, const WCHAR *f, const struct wtm *w)
{
    return do_wcsftime(out, n, f, w);
}

WINAPI size_t crt__wcsftime_l(WCHAR *out, size_t n, const WCHAR *f, const struct wtm *w, void *loc)
{
    return do_wcsftime(out, n, f, w);
}

WINAPI size_t crt__Wcsftime(WCHAR *out, size_t n, const WCHAR *f, const struct wtm *w, void *lc_time)
{
    return do_wcsftime(out, n, f, w);
}

/* the names of days and months, for msvcp's time_get and time_put */
static char *join_names(const char *const *abbr, const char *const *full, int n)
{
    size_t len = 1;
    for (int i = 0; i < n; i++) len += strlen(abbr[i]) + strlen(full[i]) + 2;
    char *s = malloc(len), *p = s;
    if (!s) return NULL;
    for (int i = 0; i < n; i++) {
        p += sprintf(p, ":%s:%s", abbr[i], full[i]);
    }
    return s;
}

WINAPI char *crt__Getdays(void) { return join_names(day_abbr, day_full, 7); }
WINAPI char *crt__Getmonths(void) { return join_names(mon_abbr, mon_full, 12); }

WINAPI WCHAR *crt__W_Getdays(void)
{
    char *s = crt__Getdays();
    WCHAR *w = s ? crt_wcsdup_utf8(s) : NULL;
    free(s);
    return w;
}

WINAPI WCHAR *crt__W_Getmonths(void)
{
    char *s = crt__Getmonths();
    WCHAR *w = s ? crt_wcsdup_utf8(s) : NULL;
    free(s);
    return w;
}
