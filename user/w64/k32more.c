/*
 * k32more.c: the rest of kernel32 that a large program (a web browser)
 * asks for as it starts: dates and times written out in the user's
 * format, the user's languages and region, the A forms of a few
 * functions, power requests and restart registration, cycle counts,
 * the K32 forms of psapi's functions, and double-byte code pages.
 *
 * The locale is en-US for formatting (as winrun's GetLocaleInfo says),
 * with text in UTF-16.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "w64.h"

struct systemtime {
    WORD year, month, dow, day, hour, minute, second, ms;
};

WINAPI void k32_GetLocalTime(struct systemtime *st);
WINAPI BOOL k32_GetComputerNameExW(int format, WCHAR *buf, DWORD *size);
WINAPI BOOL k32_GetFileAttributesExW(const WCHAR *name, int level, void *buf);
WINAPI BOOL k32_MoveFileW(const WCHAR *from, const WCHAR *to);
WINAPI BOOL k32_MoveFileExW(const WCHAR *from, const WCHAR *to, DWORD flags);
WINAPI BOOL k32_FreeEnvironmentStringsW(void *p);
WINAPI char *k32_GetEnvironmentStringsA(void);
WINAPI DWORD k32_GetTimeZoneInformation(void *tzi);
WINAPI BOOL k32_GetProcessMemoryInfo(HANDLE h, void *pmc, DWORD cb);
WINAPI BOOL k32_GetProcessTimes(HANDLE h, uint64_t *c, uint64_t *e, uint64_t *k, uint64_t *u);
WINAPI BOOL k32_GetThreadTimes(HANDLE h, uint64_t *c, uint64_t *e, uint64_t *k, uint64_t *u);
WINAPI DWORD k32_GetModuleFileNameW(HMODULE m, WCHAR *buf, DWORD n);
WINAPI DWORD k32_GetProcessId(HANDLE h);
WINAPI BOOL k32_QueryFullProcessImageNameW(HANDLE h, DWORD flags, WCHAR *buf, DWORD *size);

/* ---- A forms ---- */

static WCHAR *wide(const char *s)
{
    return s ? u2w(s, -1, NULL) : NULL;
}

WINAPI BOOL k32_GetComputerNameExA(int format, char *buf, DWORD *size)
{
    WCHAR w[256];
    DWORD n = 256;
    if (!k32_GetComputerNameExW(format, w, &n)) return FALSE;
    char *u = w2u(w, n);
    if (!u) return fail_errno();
    size_t l = strlen(u);
    if (!buf || *size < l + 1) {
        *size = (DWORD)l + 1;
        free(u);
        set_error(ERROR_MORE_DATA);
        return FALSE;
    }
    memcpy(buf, u, l + 1);
    *size = (DWORD)l;
    free(u);
    return TRUE;
}

WINAPI char *k32_GetEnvironmentStrings(void)
{
    return k32_GetEnvironmentStringsA();
}

WINAPI BOOL k32_FreeEnvironmentStringsA(void *p)
{
    return k32_FreeEnvironmentStringsW(p);
}

WINAPI BOOL k32_GetFileAttributesExA(const char *name, int level, void *buf)
{
    WCHAR *w = wide(name);
    BOOL r = w && k32_GetFileAttributesExW(w, level, buf);
    free(w);
    return r;
}

WINAPI BOOL k32_MoveFileA(const char *from, const char *to)
{
    WCHAR *a = wide(from), *b = wide(to);
    BOOL r = a && b && k32_MoveFileW(a, b);
    free(a);
    free(b);
    return r;
}

WINAPI BOOL k32_MoveFileExA(const char *from, const char *to, DWORD flags)
{
    WCHAR *a = wide(from), *b = wide(to);
    BOOL r = a && k32_MoveFileExW(a, b, flags);
    free(a);
    free(b);
    return r;
}

/* ReplaceFile: the replacement takes the replaced file's place, and the
 * replaced one is kept under the backup name if one is given */
WINAPI BOOL k32_ReplaceFileW(const WCHAR *replaced, const WCHAR *replacement, const WCHAR *backup, DWORD flags,
                             void *r1, void *r2)
{
    if (backup && !k32_MoveFileExW(replaced, backup, 1 /* MOVEFILE_REPLACE_EXISTING */)) return FALSE;
    return k32_MoveFileExW(replacement, replaced, 1);
}

WINAPI BOOL k32_ReplaceFileA(const char *replaced, const char *replacement, const char *backup, DWORD flags,
                             void *r1, void *r2)
{
    WCHAR *a = wide(replaced), *b = wide(replacement), *c = wide(backup);
    BOOL r = a && b && k32_ReplaceFileW(a, b, c, flags, r1, r2);
    free(a);
    free(b);
    free(c);
    return r;
}

/* ---- dates and times as text ---- */

static const char *const month_names[] = {"January", "February", "March", "April", "May", "June", "July",
                                          "August", "September", "October", "November", "December"};
static const char *const day_names[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
                                        "Saturday"};

#define DATE_SHORTDATE 0x1
#define DATE_LONGDATE 0x2
#define DATE_YEARMONTH 0x8
#define TIME_NOMINUTESORSECONDS 0x1
#define TIME_NOSECONDS 0x2
#define TIME_NOTIMEMARKER 0x4
#define TIME_FORCE24HOURFORMAT 0x8

/* the day of the week of a date (0 Sunday) */
static int weekday(int y, int m, int d)
{
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* a date or time picture ("dddd, MMMM d, yyyy", "h:mm:ss tt") filled in */
static size_t format_picture(const char *pic, const struct systemtime *st, char *out, size_t cap)
{
    size_t o = 0;
#define PUT(...) o += (size_t)snprintf(out + o, o < cap ? cap - o : 0, __VA_ARGS__)
    for (const char *p = pic; *p;) {
        char c = *p;
        size_t n = 1;
        while (p[n] == c) n++;
        if (c == '\'') {                /* quoted text */
            const char *e = strchr(p + 1, '\'');
            size_t len = e ? (size_t)(e - p - 1) : strlen(p + 1);
            PUT("%.*s", (int)len, p + 1);
            p += len + (e ? 2 : 1);
            continue;
        }
        int h12 = st->hour % 12 ? st->hour % 12 : 12;
        switch (c) {
        case 'd':
            if (n == 1) PUT("%d", st->day);
            else if (n == 2) PUT("%02d", st->day);
            else if (n == 3) PUT("%.3s", day_names[st->dow % 7]);
            else PUT("%s", day_names[st->dow % 7]);
            break;
        case 'M':
            if (n == 1) PUT("%d", st->month);
            else if (n == 2) PUT("%02d", st->month);
            else if (n == 3) PUT("%.3s", month_names[(st->month + 11) % 12]);
            else PUT("%s", month_names[(st->month + 11) % 12]);
            break;
        case 'y':
            if (n <= 2) PUT("%02d", st->year % 100);
            else PUT("%d", st->year);
            break;
        case 'g': PUT("A.D."); break;
        case 'h': PUT(n == 1 ? "%d" : "%02d", h12); break;
        case 'H': PUT(n == 1 ? "%d" : "%02d", st->hour); break;
        case 'm': PUT(n == 1 ? "%d" : "%02d", st->minute); break;
        case 's': PUT(n == 1 ? "%d" : "%02d", st->second); break;
        case 't': PUT("%.*s", n == 1 ? 1 : 2, st->hour < 12 ? "AM" : "PM"); break;
        default: PUT("%.*s", (int)n, p); break;
        }
        p += n;
    }
#undef PUT
    return o;
}

/* the result as Windows gives it: the length with the zero, or the
 * length needed when cap is 0 */
static int put_text(const char *s, WCHAR *out, int cap)
{
    size_t n;
    WCHAR *w = u2w(s, -1, &n);
    if (!w) {
        set_error(ERROR_OUTOFMEMORY);
        return 0;
    }
    if (cap == 0) {
        free(w);
        return (int)n + 1;
    }
    if ((size_t)cap < n + 1) {
        free(w);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(out, w, (n + 1) * 2);
    free(w);
    return (int)n + 1;
}

static int get_date(DWORD flags, const struct systemtime *in, const WCHAR *wpic, WCHAR *out, int cap)
{
    struct systemtime st;
    if (in) {
        st = *in;
        if (st.month < 1 || st.month > 12 || st.day < 1 || st.day > 31) {
            set_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        st.dow = (WORD)weekday(st.year, st.month, st.day);
    } else {
        k32_GetLocalTime(&st);
    }
    char *pic = wpic ? w2u(wpic, -1) : NULL;
    const char *p = pic ? pic : (flags & DATE_LONGDATE) ? "dddd, MMMM d, yyyy" : (flags & DATE_YEARMONTH) ? "MMMM yyyy" : "M/d/yyyy";
    char buf[512];
    format_picture(p, &st, buf, sizeof buf);
    free(pic);
    return put_text(buf, out, cap);
}

static int get_time(DWORD flags, const struct systemtime *in, const WCHAR *wpic, WCHAR *out, int cap)
{
    struct systemtime st;
    if (in) {
        st = *in;
        if (st.hour > 23 || st.minute > 59 || st.second > 59) {
            set_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
    } else {
        k32_GetLocalTime(&st);
    }
    char *pic = wpic ? w2u(wpic, -1) : NULL;
    char def[32];
    if (!pic) {
        snprintf(def, sizeof def, "%s%s%s%s", (flags & TIME_FORCE24HOURFORMAT) ? "H" : "h",
                 (flags & TIME_NOMINUTESORSECONDS) ? "" : ":mm",
                 (flags & (TIME_NOMINUTESORSECONDS | TIME_NOSECONDS)) ? "" : ":ss",
                 (flags & (TIME_NOTIMEMARKER | TIME_FORCE24HOURFORMAT)) ? "" : " tt");
    }
    char buf[256];
    format_picture(pic ? pic : def, &st, buf, sizeof buf);
    free(pic);
    return put_text(buf, out, cap);
}

WINAPI int k32_GetDateFormatEx(const WCHAR *loc, DWORD flags, const struct systemtime *st, const WCHAR *pic,
                               WCHAR *out, int cap, const WCHAR *cal)
{
    return get_date(flags, st, pic, out, cap);
}

WINAPI int k32_GetDateFormatW(DWORD lcid, DWORD flags, const struct systemtime *st, const WCHAR *pic, WCHAR *out,
                              int cap)
{
    return get_date(flags, st, pic, out, cap);
}

WINAPI int k32_GetTimeFormatEx(const WCHAR *loc, DWORD flags, const struct systemtime *st, const WCHAR *pic,
                               WCHAR *out, int cap)
{
    return get_time(flags, st, pic, out, cap);
}

WINAPI int k32_GetTimeFormatW(DWORD lcid, DWORD flags, const struct systemtime *st, const WCHAR *pic, WCHAR *out,
                              int cap)
{
    return get_time(flags, st, pic, out, cap);
}

/* the A forms: the same text in UTF-8 (the ANSI code page) */
static int to_a(int n, const WCHAR *w, char *out, int cap)
{
    if (!n) return 0;
    char *u = w2u(w, -1);
    if (!u) return 0;
    int l = (int)strlen(u) + 1;
    if (cap && cap < l) {
        free(u);
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (cap) memcpy(out, u, (size_t)l);
    free(u);
    return l;
}

WINAPI int k32_GetDateFormatA(DWORD lcid, DWORD flags, const struct systemtime *st, const char *pic, char *out,
                              int cap)
{
    WCHAR w[512], *wp = wide(pic);
    int n = get_date(flags, st, wp, w, 512);
    free(wp);
    return to_a(n, w, out, cap);
}

WINAPI int k32_GetTimeFormatA(DWORD lcid, DWORD flags, const struct systemtime *st, const char *pic, char *out,
                              int cap)
{
    WCHAR w[256], *wp = wide(pic);
    int n = get_time(flags, st, wp, w, 256);
    free(wp);
    return to_a(n, w, out, cap);
}

/* numbers: "1,234,567.89" (and "$" before them for money) */
static int get_number(const WCHAR *value, int money, WCHAR *out, int cap)
{
    char *v = w2u(value, -1);
    if (!v) return 0;
    const char *p = v;
    int neg = *p == '-';
    if (neg) p++;
    const char *dot = strchr(p, '.');
    size_t intlen = dot ? (size_t)(dot - p) : strlen(p);
    for (size_t i = 0; i < intlen; i++)
        if (p[i] < '0' || p[i] > '9') {
            free(v);
            set_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
    char buf[256];
    size_t o = 0;
    if (neg) buf[o++] = money ? '(' : '-';
    if (money) buf[o++] = '$';
    for (size_t i = 0; i < intlen && o < 200; i++) {
        if (i && (intlen - i) % 3 == 0) buf[o++] = ',';
        buf[o++] = p[i];
    }
    if (!intlen) buf[o++] = '0';
    char frac[3] = {'0', '0', 0};
    if (dot) {
        for (int i = 0; i < 2 && dot[1 + i] >= '0' && dot[1 + i] <= '9'; i++) frac[i] = dot[1 + i];
    }
    buf[o++] = '.';
    buf[o++] = frac[0];
    buf[o++] = frac[1];
    if (neg && money) buf[o++] = ')';
    buf[o] = 0;
    free(v);
    return put_text(buf, out, cap);
}

WINAPI int k32_GetNumberFormatEx(const WCHAR *loc, DWORD flags, const WCHAR *value, const void *fmt, WCHAR *out,
                                 int cap)
{
    return get_number(value, 0, out, cap);
}

WINAPI int k32_GetNumberFormatW(DWORD lcid, DWORD flags, const WCHAR *value, const void *fmt, WCHAR *out, int cap)
{
    return get_number(value, 0, out, cap);
}

WINAPI int k32_GetCurrencyFormatEx(const WCHAR *loc, DWORD flags, const WCHAR *value, const void *fmt, WCHAR *out,
                                   int cap)
{
    return get_number(value, 1, out, cap);
}

WINAPI int k32_GetCurrencyFormatW(DWORD lcid, DWORD flags, const WCHAR *value, const void *fmt, WCHAR *out,
                                  int cap)
{
    return get_number(value, 1, out, cap);
}

/* ---- the user's languages and region ---- */

/* the user's languages: Korean first (Ditto's language), then English,
 * as a list of names each ended by a zero, and a zero after the list */
static const char *const ui_languages[] = {"ko-KR", "en-US"};

static BOOL put_language_list(DWORD flags, ULONG *count, WCHAR *buf, ULONG *len)
{
    size_t need = 1;
    for (size_t i = 0; i < 2; i++) need += strlen(ui_languages[i]) + 1;
    if (count) *count = 2;
    if (!len) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!buf) {
        *len = (ULONG)need;
        return TRUE;
    }
    if (*len < need) {
        *len = (ULONG)need;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    size_t o = 0;
    for (size_t i = 0; i < 2; i++) {
        for (const char *c = ui_languages[i]; *c; c++) buf[o++] = (WCHAR)*c;
        buf[o++] = 0;
    }
    buf[o++] = 0;
    *len = (ULONG)need;
    return TRUE;
}

WINAPI BOOL k32_GetUserPreferredUILanguages(DWORD flags, ULONG *count, WCHAR *buf, ULONG *len)
{
    return put_language_list(flags, count, buf, len);
}

WINAPI BOOL k32_GetSystemPreferredUILanguages(DWORD flags, ULONG *count, WCHAR *buf, ULONG *len)
{
    return put_language_list(flags, count, buf, len);
}

WINAPI BOOL k32_GetThreadPreferredUILanguages(DWORD flags, ULONG *count, WCHAR *buf, ULONG *len)
{
    return put_language_list(flags, count, buf, len);
}

WINAPI BOOL k32_GetProcessPreferredUILanguages(DWORD flags, ULONG *count, WCHAR *buf, ULONG *len)
{
    return put_language_list(flags, count, buf, len);
}

WINAPI BOOL k32_SetThreadPreferredUILanguages(DWORD flags, const WCHAR *langs, ULONG *count) { return TRUE; }
WINAPI BOOL k32_SetProcessPreferredUILanguages(DWORD flags, const WCHAR *langs, ULONG *count) { return TRUE; }

#define GEO_KOREA 134

WINAPI LONG k32_GetUserGeoID(int cls)
{
    return GEO_KOREA;
}

WINAPI int k32_GetUserDefaultGeoName(WCHAR *buf, int cap)
{
    return put_text("KR", buf, cap);
}

/* GEO_ISO2 4, GEO_ISO3 5, GEO_FRIENDLYNAME 8, GEO_OFFICIALNAME 9, GEO_NATION 1 */
WINAPI int k32_GetGeoInfoW(LONG geo, int type, WCHAR *buf, int cap, WORD lang)
{
    if (geo != GEO_KOREA) {
        set_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    const char *s = NULL;
    char num[16];
    switch (type) {
    case 1: snprintf(num, sizeof num, "%d", GEO_KOREA); s = num; break;
    case 4: s = "KR"; break;
    case 5: s = "KOR"; break;
    case 8: s = "Korea"; break;
    case 9: s = "Republic of Korea"; break;
    case 13: s = "410"; break;     /* GEO_ISO_UN_NUMBER */
    default:
        set_error(1004);
        return 0;
    }
    return put_text(s, buf, cap);
}

WINAPI int k32_ResolveLocaleName(const WCHAR *name, WCHAR *buf, int cap)
{
    char *n = name ? w2u(name, -1) : NULL;
    const char *r = "en-US";
    if (n && (!strncmp(n, "ko", 2))) r = "ko-KR";
    free(n);
    return put_text(r, buf, cap);
}

/* ---- the session, and the process's restart and shutdown ---- */

WINAPI BOOL k32_ProcessIdToSessionId(DWORD pid, DWORD *session)
{
    if (!session) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *session = 1;                   /* everyone's in the one desktop session */
    return TRUE;
}

WINAPI DWORD k32_WTSGetActiveConsoleSessionId(void)
{
    return 1;
}

/* No restart manager restarts programs after an update or a crash: the
 * registration is kept, and nothing reads it. */
static WCHAR *restart_cmd;
static DWORD restart_flags;

WINAPI LONG k32_RegisterApplicationRestart(const WCHAR *cmd, DWORD flags)
{
    free(restart_cmd);
    restart_cmd = NULL;
    if (cmd) {
        size_t n = wlen(cmd);
        restart_cmd = malloc((n + 1) * 2);
        if (restart_cmd) memcpy(restart_cmd, cmd, (n + 1) * 2);
    }
    restart_flags = flags;
    return 0;
}

WINAPI LONG k32_UnregisterApplicationRestart(void)
{
    free(restart_cmd);
    restart_cmd = NULL;
    return 0;
}

WINAPI LONG k32_GetApplicationRestartSettings(HANDLE process, WCHAR *cmd, DWORD *size, DWORD *flags)
{
    if (!restart_cmd) return (LONG)0x80070490;     /* HRESULT_FROM_WIN32(ERROR_NOT_FOUND) */
    size_t n = wlen(restart_cmd);
    if (!cmd || *size < n + 1) {
        *size = (DWORD)n + 1;
        return cmd ? (LONG)0x8007007A : 0;          /* HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) */
    }
    memcpy(cmd, restart_cmd, (n + 1) * 2);
    if (flags) *flags = restart_flags;
    return 0;
}

WINAPI LONG k32_RegisterApplicationRecoveryCallback(void *cb, void *param, DWORD ping, DWORD flags)
{
    return 0;
}

static DWORD shutdown_level = 0x280, shutdown_flags;

WINAPI BOOL k32_SetProcessShutdownParameters(DWORD level, DWORD flags)
{
    shutdown_level = level;
    shutdown_flags = flags;
    return TRUE;
}

WINAPI BOOL k32_GetProcessShutdownParameters(DWORD *level, DWORD *flags)
{
    *level = shutdown_level;
    *flags = shutdown_flags;
    return TRUE;
}

/* ---- power ----
 * Ditto doesn't put the machine to sleep or blank the screen on its own,
 * so a request to keep it awake is granted and has nothing to hold off. */

#define POWER_REQUEST ((HANDLE)(intptr_t)0x6400)

WINAPI HANDLE k32_PowerCreateRequest(void *reason)
{
    return POWER_REQUEST;
}

WINAPI BOOL k32_PowerSetRequest(HANDLE h, int type)
{
    return h == POWER_REQUEST;
}

WINAPI BOOL k32_PowerClearRequest(HANDLE h, int type)
{
    return h == POWER_REQUEST;
}

WINAPI DWORD k32_SetThreadExecutionState(DWORD flags)
{
    return 0x80000000;              /* ES_CONTINUOUS: the state before */
}

/* SYSTEM_POWER_STATUS: on mains power, no battery */
WINAPI BOOL k32_GetSystemPowerStatus(BYTE *s)
{
    memset(s, 0, 12);
    s[0] = 1;                       /* ACLineStatus: online */
    s[1] = 128;                     /* BatteryFlag: no system battery */
    s[2] = 255;                     /* BatteryLifePercent: unknown */
    memset(s + 4, 0xff, 8);         /* BatteryLifeTime, BatteryFullLifeTime: unknown */
    return TRUE;
}

/* ---- memory: notifications and the heap's odd functions ---- */

#define MEMORY_NOTIFICATION ((HANDLE)(intptr_t)0x6404)

/* a low- or high-memory notification: an event that is never set (the
 * kernel tells no one of memory running low) */
WINAPI HANDLE k32_CreateMemoryResourceNotification(int type)
{
    WINAPI HANDLE k32_CreateEventW(void *sa, BOOL manual, BOOL initial, const WCHAR *name);
    return k32_CreateEventW(NULL, TRUE, FALSE, NULL);
}

WINAPI BOOL k32_QueryMemoryResourceNotification(HANDLE h, BOOL *state)
{
    if (!state) return FALSE;
    *state = FALSE;
    return TRUE;
}

WINAPI SIZE_T k32_HeapCompact(HANDLE heap, DWORD flags)
{
    return 1 << 20;                 /* the largest free block: a guess, as Windows' is */
}

WINAPI BOOL k32_HeapLock(HANDLE heap) { return TRUE; }
WINAPI BOOL k32_HeapUnlock(HANDLE heap) { return TRUE; }

/* walking the heap's blocks isn't supported: there are no more entries */
WINAPI BOOL k32_HeapWalk(HANDLE heap, void *entry)
{
    set_error(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

WINAPI BOOL k32_HeapQueryInformation(HANDLE heap, int cls, void *buf, SIZE_T len, SIZE_T *ret)
{
    if (cls == 0 && len >= 4) {     /* HeapCompatibilityInformation: the low-fragmentation heap */
        *(ULONG *)buf = 2;
        if (ret) *ret = 4;
        return TRUE;
    }
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* ---- times and counts of the process and its threads ---- */

/* cycles: the CPU time in units of 100 ns, as a stand-in for a cycle
 * count (it grows with the work done, which is what callers compare) */
WINAPI BOOL k32_QueryProcessCycleTime(HANDLE h, uint64_t *cycles)
{
    uint64_t c, e, k, u;
    if (!k32_GetProcessTimes(h, &c, &e, &k, &u)) return FALSE;
    *cycles = (k + u) * 300;        /* as if at 3 GHz */
    return TRUE;
}

WINAPI BOOL k32_QueryThreadCycleTime(HANDLE h, uint64_t *cycles)
{
    uint64_t c, e, k, u;
    if (!k32_GetThreadTimes(h, &c, &e, &k, &u)) return FALSE;
    *cycles = (k + u) * 300;
    return TRUE;
}

WINAPI BOOL k32_QueryIdleProcessorCycleTime(ULONG *len, uint64_t *cycles)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    if (!cycles || *len < (ULONG)n * 8) {
        *len = (ULONG)n * 8;
        return cycles == NULL;
    }
    memset(cycles, 0, (size_t)n * 8);
    *len = (ULONG)n * 8;
    return TRUE;
}

/* ---- psapi's functions under kernel32's K32 names ---- */

WINAPI BOOL k32_K32GetProcessMemoryInfo(HANDLE h, void *pmc, DWORD cb)
{
    return k32_GetProcessMemoryInfo(h, pmc, cb);
}

/* PERFORMANCE_INFORMATION: memory in pages */
WINAPI BOOL k32_K32GetPerformanceInfo(void *buf, DWORD cb)
{
    WINAPI BOOL k32_GlobalMemoryStatusEx(void *ms);
    struct {
        DWORD len, load;
        uint64_t total, avail, total_pf, avail_pf, total_virt, avail_virt, avail_ext;
    } ms;
    memset(&ms, 0, sizeof ms);
    ms.len = sizeof ms;
    if (cb < 104) {
        set_error(ERROR_BAD_LENGTH);
        return FALSE;
    }
    k32_GlobalMemoryStatusEx(&ms);
    memset(buf, 0, 104);
    SIZE_T *f = (SIZE_T *)((uint8_t *)buf + 8);
    *(DWORD *)buf = 104;
    f[0] = (ms.total - ms.avail) / 4096;        /* CommitTotal */
    f[1] = ms.total_pf / 4096;                  /* CommitLimit */
    f[2] = f[0];                                /* CommitPeak */
    f[3] = ms.total / 4096;                     /* PhysicalTotal */
    f[4] = ms.avail / 4096;                     /* PhysicalAvailable */
    f[5] = 0;                                   /* SystemCache */
    f[9] = 4096;                                /* PageSize */
    return TRUE;
}

/* the native name of the process's program */
WINAPI DWORD k32_K32GetProcessImageFileNameW(HANDLE h, WCHAR *buf, DWORD cap)
{
    DWORD n = cap;
    if (!k32_QueryFullProcessImageNameW(h, 1 /* PROCESS_NAME_NATIVE */, buf, &n)) return 0;
    return n;
}

WINAPI DWORD k32_GetProcessImageFileNameW(HANDLE h, WCHAR *buf, DWORD cap)
{
    return k32_K32GetProcessImageFileNameW(h, buf, cap);
}

/* the program and its DLLs, as module handles */
WINAPI BOOL k32_K32EnumProcessModules(HANDLE h, HMODULE *mods, DWORD cb, DWORD *needed)
{
    if (k32_GetProcessId(h) != (DWORD)getpid()) {
        set_error(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    DWORD n = 0;
    for (int i = 0; i < w64_nmodules; i++) {
        struct pe_image *im = w64_modules[i];
        if (!im || !im->base || im->failed) continue;
        if ((n + 1) * sizeof(HMODULE) <= cb) mods[n] = im->base;
        n++;
    }
    *needed = n * (DWORD)sizeof(HMODULE);
    return TRUE;
}

WINAPI BOOL k32_K32EnumProcessModulesEx(HANDLE h, HMODULE *mods, DWORD cb, DWORD *needed, DWORD filter)
{
    return k32_K32EnumProcessModules(h, mods, cb, needed);
}

WINAPI DWORD k32_K32GetModuleFileNameExW(HANDLE h, HMODULE m, WCHAR *buf, DWORD cap)
{
    if (k32_GetProcessId(h) != (DWORD)getpid()) {
        set_error(ERROR_ACCESS_DENIED);
        return 0;
    }
    return k32_GetModuleFileNameW(m, buf, cap);
}

WINAPI DWORD k32_K32GetModuleBaseNameW(HANDLE h, HMODULE m, WCHAR *buf, DWORD cap)
{
    WCHAR path[1024];
    DWORD n = k32_K32GetModuleFileNameExW(h, m, path, 1024);
    if (!n) return 0;
    DWORD s = n;
    while (s && path[s - 1] != '\\') s--;
    DWORD len = n - s;
    if (len >= cap) len = cap ? cap - 1 : 0;
    memcpy(buf, path + s, len * 2);
    if (cap) buf[len] = 0;
    return len;
}

/* MODULEINFO: base, size, entry point */
WINAPI BOOL k32_K32GetModuleInformation(HANDLE h, HMODULE m, void *info, DWORD cb)
{
    struct pe_image *im = w64_module_at(m);
    if (!im || im->base != m || cb < 24) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    uint8_t *p = info;
    void *entry = im->entry ? im->base + im->entry : NULL;
    DWORD size = (DWORD)im->size;
    memcpy(p, &im->base, 8);
    memcpy(p + 8, &size, 4);
    memset(p + 12, 0, 4);
    memcpy(p + 16, &entry, 8);
    return TRUE;
}

/* the working set isn't listed page by page */
WINAPI BOOL k32_K32QueryWorkingSet(HANDLE h, void *buf, DWORD cb)
{
    if (cb < 8) {
        set_error(ERROR_BAD_LENGTH);
        return FALSE;
    }
    memset(buf, 0, 8);
    return TRUE;
}

WINAPI BOOL k32_K32QueryWorkingSetEx(HANDLE h, void *buf, DWORD cb)
{
    set_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

/* ---- odds and ends ---- */

WINAPI LONG k32_CompareFileTime(const uint64_t *a, const uint64_t *b)
{
    return *a < *b ? -1 : *a > *b ? 1 : 0;
}

WINAPI BOOL k32_SetThreadErrorMode(DWORD mode, DWORD *old)
{
    static __thread DWORD thread_mode;
    if (old) *old = thread_mode;
    thread_mode = mode;
    return TRUE;
}

WINAPI DWORD k32_GetThreadErrorMode(void)
{
    return 0;
}

/* GROUP_AFFINITY of a thread: every processor, group 0 */
WINAPI BOOL k32_GetThreadGroupAffinity(HANDLE h, void *ga)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    uint64_t mask = n >= 64 ? ~0ull : (1ull << n) - 1;
    memset(ga, 0, 16);
    memcpy(ga, &mask, 8);
    return TRUE;
}

WINAPI BOOL k32_SetThreadGroupAffinity(HANDLE h, const void *ga, void *old)
{
    if (old) k32_GetThreadGroupAffinity(h, old);
    return TRUE;
}

WINAPI WORD k32_GetActiveProcessorGroupCount(void) { return 1; }
WINAPI WORD k32_GetMaximumProcessorGroupCount(void) { return 1; }

WINAPI DWORD k32_GetMaximumProcessorCount(WORD group)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : (DWORD)n;
}

/* DYNAMIC_TIME_ZONE_INFORMATION for a year: the zone's rule, which
 * doesn't change from year to year here */
WINAPI BOOL k32_GetTimeZoneInformationForYear(WORD year, const void *dtzi, void *tzi)
{
    if (k32_GetTimeZoneInformation(tzi) == 0xffffffffu) return FALSE;
    return TRUE;
}

WINAPI BOOL k32_GetComputerNameA(char *buf, DWORD *size)
{
    return k32_GetComputerNameExA(0, buf, size);
}

WINAPI BOOL k32_GetVolumeInformationW(const WCHAR *root, WCHAR *name, DWORD name_cap, DWORD *serial, DWORD *max_comp,
                                      DWORD *flags, WCHAR *fs, DWORD fs_cap);

WINAPI BOOL k32_GetVolumeInformationA(const char *root, char *name, DWORD name_cap, DWORD *serial, DWORD *max_comp,
                                      DWORD *flags, char *fs, DWORD fs_cap)
{
    WCHAR *r = wide(root), wn[64], wf[64];
    BOOL ok = k32_GetVolumeInformationW(r, wn, 64, serial, max_comp, flags, wf, 64);
    free(r);
    if (!ok) return FALSE;
    char *un = w2u(wn, -1), *uf = w2u(wf, -1);
    if (name && name_cap) snprintf(name, name_cap, "%s", un ? un : "");
    if (fs && fs_cap) snprintf(fs, fs_cap, "%s", uf ? uf : "");
    free(un);
    free(uf);
    return TRUE;
}

/* ---- debugging a thread ---- */

WINAPI void k32_DebugBreak(void)
{
    __asm__ volatile("int3");
}

WINAPI void k32_RtlCaptureContext(void *ctx);
WINAPI DWORD k32_GetCurrentThreadId(void);
WINAPI DWORD k32_GetThreadId(HANDLE h);

/* GetThreadContext: the calling thread's own registers; another thread
 * would have to be stopped first, and SuspendThread can't do that here */
WINAPI BOOL k32_GetThreadContext(HANDLE h, void *ctx)
{
    if (h == PSEUDO_THREAD || k32_GetThreadId(h) == k32_GetCurrentThreadId()) {
        DWORD flags = *(DWORD *)((uint8_t *)ctx + 0x30);    /* ContextFlags */
        k32_RtlCaptureContext(ctx);
        *(DWORD *)((uint8_t *)ctx + 0x30) = flags;
        return TRUE;
    }
    set_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

WINAPI BOOL k32_SetThreadContext(HANDLE h, const void *ctx)
{
    set_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

/* ---- double-byte code pages and text that may be UTF-16 ----
 * The ANSI code page is UTF-8 (65001), which has no lead bytes; the
 * East Asian double-byte pages are told apart as Windows does. */

static int dbcs_lead(UINT cp, BYTE b)
{
    switch (cp) {
    case 932: return (b >= 0x81 && b <= 0x9f) || (b >= 0xe0 && b <= 0xfc);     /* Shift JIS */
    case 936: case 949: case 950: return b >= 0x81 && b <= 0xfe;              /* GBK, UHC, Big5 */
    default: return 0;
    }
}

WINAPI BOOL k32_IsDBCSLeadByteEx(UINT cp, BYTE b) { return dbcs_lead(cp, b); }
WINAPI BOOL k32_IsDBCSLeadByte(BYTE b) { return FALSE; }

/* the next character: a UTF-8 sequence for the ANSI page (0, 3, 65001), two bytes after a lead byte */
WINAPI char *user32_CharNextExA(WORD cp, const char *p, DWORD flags)
{
    if (!p || !*p) return (char *)p;
    const unsigned char *s = (const unsigned char *)p;
    if (cp == 0 || cp == 3 || cp == 65001) {
        s++;
        while ((*s & 0xc0) == 0x80) s++;
        return (char *)s;
    }
    return (char *)(dbcs_lead(cp, s[0]) && s[1] ? s + 2 : s + 1);
}

/* the character before p in a UTF-8 string that starts at start */
WINAPI char *user32_CharPrevA(const char *start, const char *p)
{
    if (!start || !p || p <= start) return (char *)start;
    const unsigned char *s = (const unsigned char *)p - 1;
    while (s > (const unsigned char *)start && (*s & 0xc0) == 0x80) s--;
    return (char *)s;
}

/* IsTextUnicode: the tests the caller asks for (all with NULL), and
 * which of them passed back in *result */
#define IS_TEXT_UNICODE_ASCII16 0x1
#define IS_TEXT_UNICODE_STATISTICS 0x2
#define IS_TEXT_UNICODE_SIGNATURE 0x8
#define IS_TEXT_UNICODE_REVERSE_SIGNATURE 0x80
#define IS_TEXT_UNICODE_ILLEGAL_CHARS 0x100
#define IS_TEXT_UNICODE_ODD_LENGTH 0x200
#define IS_TEXT_UNICODE_NULL_BYTES 0x1000

WINAPI BOOL advapi32_IsTextUnicode(const void *buf, int len, int *result)
{
    const uint8_t *b = buf;
    int want = result && *result ? *result : -1, got = 0;
    if (!b || len < 2) {
        if (result) *result = 0;
        return FALSE;
    }
    if (len & 1) got |= IS_TEXT_UNICODE_ODD_LENGTH;
    if (b[0] == 0xff && b[1] == 0xfe) got |= IS_TEXT_UNICODE_SIGNATURE;
    if (b[0] == 0xfe && b[1] == 0xff) got |= IS_TEXT_UNICODE_REVERSE_SIGNATURE;
    int n = len / 2, ascii = 0, high_zero = 0, low_zero = 0;
    for (int i = 0; i < n; i++) {
        uint8_t lo = b[2 * i], hi = b[2 * i + 1];
        if (!hi && lo) high_zero++;
        if (!lo && hi) low_zero++;
        if (!hi && lo >= 0x20 && lo < 0x7f) ascii++;
        if (lo == 0xff && hi == 0xff) got |= IS_TEXT_UNICODE_ILLEGAL_CHARS;
    }
    if (ascii == n) got |= IS_TEXT_UNICODE_ASCII16;
    if (high_zero * 2 > n && low_zero * 4 < n) got |= IS_TEXT_UNICODE_STATISTICS;
    for (int i = 0; i < len; i++)
        if (!b[i] && (i & 1) == 0 && i + 1 < len && !b[i + 1]) got |= IS_TEXT_UNICODE_NULL_BYTES;
    got &= want;
    if (result) *result = got;
    if (got & (IS_TEXT_UNICODE_ILLEGAL_CHARS | IS_TEXT_UNICODE_ODD_LENGTH | IS_TEXT_UNICODE_REVERSE_SIGNATURE))
        return FALSE;
    return (got & (IS_TEXT_UNICODE_SIGNATURE | IS_TEXT_UNICODE_ASCII16 | IS_TEXT_UNICODE_STATISTICS)) != 0;
}
