/*
 * sys.c: commands about the system: processes, memory, time, mounts,
 * users and power.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "cmd.h"
#include "../lib/ulimits.h"

extern char **environ;

/* Print s, then pad it with spaces to width columns (Hangul counts two). */
static void pad(const char *s, int width)
{
    fputs(s, stdout);
    for (int w = text_width(s); w < width; w++) putchar(' ');
}

static void rpad(const char *s, int width)
{
    for (int w = text_width(s); w < width; w++) putchar(' ');
    fputs(s, stdout);
}

/* Read a small file into buf; false if it can't be read. */
static bool slurp(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t got = 0;
    ssize_t r;
    while (got + 1 < n && (r = read(fd, buf + got, n - 1 - got)) > 0) got += (size_t)r;
    close(fd);
    buf[got] = 0;
    return true;
}

static double uptime_seconds(void)
{
    char buf[128];
    if (!slurp("/proc/uptime", buf, sizeof buf)) return 0;
    return strtod(buf, NULL);
}

/* ---- signals, shared by kill ---- */

static const struct {
    const char *name;
    int num;
} signals[] = {
    { "HUP", SIGHUP }, { "INT", SIGINT }, { "QUIT", SIGQUIT }, { "ILL", SIGILL }, { "TRAP", SIGTRAP },
    { "ABRT", SIGABRT }, { "BUS", SIGBUS }, { "FPE", SIGFPE }, { "KILL", SIGKILL }, { "USR1", SIGUSR1 },
    { "SEGV", SIGSEGV }, { "USR2", SIGUSR2 }, { "PIPE", SIGPIPE }, { "ALRM", SIGALRM }, { "TERM", SIGTERM },
    { "STKFLT", SIGSTKFLT }, { "CHLD", SIGCHLD }, { "CONT", SIGCONT }, { "STOP", SIGSTOP }, { "TSTP", SIGTSTP },
    { "TTIN", SIGTTIN }, { "TTOU", SIGTTOU }, { "URG", SIGURG }, { "XCPU", SIGXCPU }, { "XFSZ", SIGXFSZ },
    { "VTALRM", SIGVTALRM }, { "PROF", SIGPROF }, { "WINCH", SIGWINCH }, { "IO", SIGIO }, { "PWR", SIGPWR },
    { "SYS", SIGSYS },
};

static int signal_number(const char *s)
{
    if (isdigit((unsigned char)*s)) {
        char *end;
        long v = strtol(s, &end, 10);
        return *end || v < 0 || v >= _NSIG ? -1 : (int)v;
    }
    if (strncasecmp(s, "SIG", 3) == 0) s += 3;
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; i++)
        if (strcasecmp(s, signals[i].name) == 0) return signals[i].num;
    return -1;
}

static const char *signal_name(int n)
{
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; i++)
        if (signals[i].num == n) return signals[i].name;
    return NULL;
}

/* ---- ps ---- */

struct proc {
    int pid, ppid, pgrp, sid, tty;
    char state;
    char comm[64];
    char *cmdline;
    unsigned long long utime, stime, start;
    long rss;           /* pages */
    unsigned long vsize;
    uid_t uid;
    int threads;
};

static bool read_proc(int pid, struct proc *p)
{
    char path[64], buf[2048];
    memset(p, 0, sizeof *p);
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (!slurp(path, buf, sizeof buf)) return false;
    char *open_paren = strchr(buf, '('), *close_paren = strrchr(buf, ')');
    if (!open_paren || !close_paren) return false;
    p->pid = pid;
    size_t cl = (size_t)(close_paren - open_paren - 1);
    if (cl >= sizeof p->comm) cl = sizeof p->comm - 1;
    memcpy(p->comm, open_paren + 1, cl);
    p->comm[cl] = 0;
    /* fields from 3 on */
    char *f[52] = { 0 };
    int nf = 0;
    char *save = NULL;
    for (char *t = strtok_r(close_paren + 2, " \n", &save); t && nf < 52; t = strtok_r(NULL, " \n", &save)) f[nf++] = t;
    if (nf < 22) return false;
    p->state = f[0][0];
    p->ppid = atoi(f[1]);
    p->pgrp = atoi(f[2]);
    p->sid = atoi(f[3]);
    p->tty = atoi(f[4]);
    p->utime = strtoull(f[11], NULL, 10);
    p->stime = strtoull(f[12], NULL, 10);
    p->threads = atoi(f[17]);
    p->start = strtoull(f[19], NULL, 10);
    p->vsize = strtoul(f[20], NULL, 10);
    p->rss = atol(f[21]);
    struct stat st;
    snprintf(path, sizeof path, "/proc/%d", pid);
    if (stat(path, &st) == 0) p->uid = st.st_uid;
    snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
    char cmd[4096];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, cmd, sizeof cmd - 1) : -1;
    if (fd >= 0) close(fd);
    if (n > 0) {
        for (ssize_t i = 0; i < n; i++)
            if (cmd[i] == 0) cmd[i] = ' ';
        while (n > 0 && cmd[n - 1] == ' ') n--;
        cmd[n] = 0;
        p->cmdline = strdup(cmd);
    } else {
        /* kernel threads and zombies: [name] */
        size_t l = strlen(p->comm) + 3;
        p->cmdline = malloc(l);
        snprintf(p->cmdline, l, "[%s]", p->comm);
    }
    return true;
}

static void tty_name(int nr, char *buf, size_t n)
{
    unsigned maj = (unsigned)nr >> 8 & 0xfff, min = ((unsigned)nr & 0xff) | ((unsigned)nr >> 12 & 0xfff00);
    if (nr == 0) snprintf(buf, n, "?");
    else if (maj == 4 && min >= 64) snprintf(buf, n, "ttyS%u", min - 64);
    else if (maj == 4) snprintf(buf, n, "tty%u", min);
    else if (maj >= 136 && maj <= 143) snprintf(buf, n, "pts/%u", (maj - 136) * 256 + min);
    else if (maj == 5 && min == 1) snprintf(buf, n, "console");
    else snprintf(buf, n, "%u,%u", maj, min);
}

static int cmp_pid(const void *a, const void *b)
{
    return ((const struct proc *)a)->pid - ((const struct proc *)b)->pid;
}

static int ps_main(int argc, char **argv)
{
    bool all = false, full = false, bsd = false, with_tty_only = true;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-') {
            /* BSD style: ps aux */
            bsd = true;
            for (; *a; a++) {
                if (*a == 'a' || *a == 'x') all = true;
                else if (*a == 'u') full = true;
                else if (*a == 'w') {}
                else diex(1, TR("알 수 없는 옵션입니다: %c", "unknown option: %c"), *a);
            }
            continue;
        }
        for (a++; *a; a++) {
            if (*a == 'e' || *a == 'A') all = true;
            else if (*a == 'f' || *a == 'l') full = true;
            else usage();
        }
    }
    if (all) with_tty_only = false;
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    char mytty_path[64];
    int my_tty = 0;
    snprintf(mytty_path, sizeof mytty_path, "/proc/%d", getpid());
    struct proc me;
    if (read_proc(getpid(), &me)) my_tty = me.tty;
    free(me.cmdline);

    DIR *d = opendir("/proc");
    if (!d) diee(1, "/proc");
    struct proc *v = NULL;
    size_t n = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            v = realloc(v, cap * sizeof *v);
        }
        if (!read_proc(atoi(de->d_name), &v[n])) continue;
        if (with_tty_only && (v[n].tty != my_tty || my_tty == 0) && !(my_tty == 0 && v[n].uid == geteuid())) {
            free(v[n].cmdline);
            continue;
        }
        n++;
    }
    closedir(d);
    qsort(v, n, sizeof *v, cmp_pid);
    double up = uptime_seconds();
    time_t now = time(NULL);
    bool ko = lang_is_korean();
    const char *h_user = ko ? "사용자" : bsd ? "USER" : "UID", *h_tty = ko ? "터미널" : "TTY",
               *h_time = ko ? "시간" : "TIME", *h_cmd = ko ? "명령" : bsd || !full ? (bsd ? "COMMAND" : "CMD") : "CMD",
               *h_start = ko ? "시작" : bsd ? "START" : "STIME";
    if (bsd && full) {
        pad(h_user, 8); putchar(' '); rpad("PID", 6); putchar(' '); rpad("%CPU", 4); putchar(' ');
        rpad("%MEM", 4); putchar(' '); rpad("VSZ", 6); putchar(' '); rpad("RSS", 5); putchar(' ');
        pad(h_tty, 8); putchar(' '); pad(ko ? "상태" : "STAT", 4); putchar(' '); rpad(h_start, 5); putchar(' ');
        rpad(h_time, 6); putchar(' '); puts(h_cmd);
    } else if (full) {
        pad(h_user, 8); putchar(' '); rpad("PID", 6); putchar(' '); rpad("PPID", 5); putchar(' ');
        pad(ko ? "상태" : "S", ko ? 4 : 1); putchar(' '); rpad(h_start, 5); putchar(' ');
        pad(h_tty, 8); putchar(' '); rpad(h_time, 8); putchar(' '); puts(h_cmd);
    } else {
        rpad("PID", 5); putchar(' '); pad(h_tty, 8); putchar(' '); rpad(h_time, 8); putchar(' '); puts(h_cmd);
    }
    long total_kb = 0;
    char mem[256];
    if (slurp("/proc/meminfo", mem, sizeof mem)) {
        char *p = strstr(mem, "MemTotal:");
        if (p) total_kb = atol(p + 9);
    }
    for (size_t i = 0; i < n; i++) {
        struct proc *p = &v[i];
        char tty[32], tm[32], user[32], start[16];
        tty_name(p->tty, tty, sizeof tty);
        unsigned long long secs = (p->utime + p->stime) / (unsigned long long)hz;
        snprintf(tm, sizeof tm, "%02llu:%02llu:%02llu", secs / 3600, secs / 60 % 60, secs % 60);
        struct passwd *pw = getpwuid(p->uid);
        if (pw) snprintf(user, sizeof user, "%s", pw->pw_name);
        else snprintf(user, sizeof user, "%u", (unsigned)p->uid);
        time_t started = now - (time_t)(up - (double)p->start / (double)hz);
        struct tm st;
        localtime_r(&started, &st);
        strftime(start, sizeof start, "%H:%M", &st);
        if (bsd && full) {
            double age = up - (double)p->start / (double)hz;
            double cpu = age > 0 ? 100.0 * (double)(p->utime + p->stime) / (double)hz / age : 0;
            double pmem = total_kb ? 100.0 * (double)(p->rss * page_kb) / (double)total_kb : 0;
            pad(user, 8);
            printf(" %6d %4.1f %4.1f %6lu %5ld ", p->pid, cpu, pmem, p->vsize / 1024, p->rss * page_kb);
            pad(tty, 8);
            printf(" %c    %5s %6s %s\n", p->state, start, tm + 3, p->cmdline);
        } else if (full) {
            pad(user, 8);
            printf(" %6d %5d %c%s %5s ", p->pid, p->ppid, p->state, ko ? "   " : "", start);
            pad(tty, ko ? 8 : 8);
            printf(" %8s %s\n", tm, p->cmdline);
        } else {
            printf("%5d ", p->pid);
            pad(tty, 8);
            printf(" %8s %s\n", tm, p->comm);
        }
        free(p->cmdline);
    }
    free(v);
    return 0;
}

/* ---- free ---- */

static long meminfo_kb(const char *text, const char *key)
{
    const char *p = text;
    size_t kl = strlen(key);
    while ((p = strstr(p, key))) {
        if ((p == text || p[-1] == '\n') && p[kl] == ':') return atol(p + kl + 1);
        p += kl;
    }
    return 0;
}

static int free_main(int argc, char **argv)
{
    int unit = 1;       /* in KB */
    bool human = false;
    struct opts o;
    opts_init(&o, argc, argv, "kmgbh");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'k': unit = 1; break;
        case 'm': unit = 1024; break;
        case 'g': unit = 1024 * 1024; break;
        case 'b': unit = -1; break;
        case 'h': human = true; break;
        default: usage();
        }
    }
    char buf[4096];
    if (!slurp("/proc/meminfo", buf, sizeof buf)) diee(1, "/proc/meminfo");
    long total = meminfo_kb(buf, "MemTotal"), freek = meminfo_kb(buf, "MemFree"),
         avail = meminfo_kb(buf, "MemAvailable"), buffers = meminfo_kb(buf, "Buffers"),
         cached = meminfo_kb(buf, "Cached"), shared = meminfo_kb(buf, "Shmem"),
         stotal = meminfo_kb(buf, "SwapTotal"), sfree = meminfo_kb(buf, "SwapFree");
    if (!avail) avail = freek + buffers + cached;
    long used = total - freek - buffers - cached;
    if (used < 0) used = total - freek;
    long row1[6] = { total, used, freek, shared, buffers + cached, avail };
    long row2[3] = { stotal, stotal - sfree, sfree };
    bool ko = lang_is_korean();
    const char *heads_ko[] = { "전체", "사용", "남음", "공유", "버퍼/캐시", "사용 가능" };
    const char *heads_en[] = { "total", "used", "free", "shared", "buff/cache", "available" };
    printf("%*s", ko ? 7 : 7, "");
    for (int i = 0; i < 6; i++) {
        putchar(' ');
        rpad(ko ? heads_ko[i] : heads_en[i], 11);
    }
    putchar('\n');
    for (int r = 0; r < 2; r++) {
        const char *label = r == 0 ? TR("메모리:", "Mem:") : TR("스왑:", "Swap:");
        pad(label, 7);
        int cols = r == 0 ? 6 : 3;
        for (int i = 0; i < cols; i++) {
            long kb = r == 0 ? row1[i] : row2[i];
            char s[32];
            if (human) human_size(s, sizeof s, (unsigned long long)kb * 1024);
            else if (unit < 0) snprintf(s, sizeof s, "%lld", (long long)kb * 1024);
            else snprintf(s, sizeof s, "%ld", kb / unit);
            putchar(' ');
            rpad(s, 11);
        }
        putchar('\n');
    }
    return 0;
}

/* ---- uptime ---- */

static void say_duration(char *buf, size_t n, long secs, bool ko)
{
    long d = secs / 86400, h = secs / 3600 % 24, m = secs / 60 % 60;
    size_t k = 0;
    if (ko) {
        if (d) k += (size_t)snprintf(buf + k, n - k, "%ld일 ", d);
        if (h) k += (size_t)snprintf(buf + k, n - k, "%ld시간 ", h);
        if (m || (!d && !h)) k += (size_t)snprintf(buf + k, n - k, "%ld분", m);
        while (k && buf[k - 1] == ' ') buf[--k] = 0;
    } else {
        if (d) k += (size_t)snprintf(buf + k, n - k, "%ld day%s, ", d, d == 1 ? "" : "s");
        if (h) k += (size_t)snprintf(buf + k, n - k, "%ld hour%s, ", h, h == 1 ? "" : "s");
        k += (size_t)snprintf(buf + k, n - k, "%ld minute%s", m, m == 1 ? "" : "s");
    }
}

static int uptime_main(int argc, char **argv)
{
    bool pretty = false, since = false;
    struct opts o;
    opts_init(&o, argc, argv, "ps");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'p') pretty = true;
        else if (ch == 's') since = true;
        else usage();
    }
    long up = (long)uptime_seconds();
    bool ko = lang_is_korean();
    char dur[96];
    say_duration(dur, sizeof dur, up, ko);
    if (since) {
        time_t boot = time(NULL) - up;
        struct tm tm;
        localtime_r(&boot, &tm);
        char b[64];
        strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm);
        puts(b);
        return 0;
    }
    if (pretty) {
        printf(ko ? "켜진 지 %s\n" : "up %s\n", dur);
        return 0;
    }
    char load[128] = "0 0 0";
    slurp("/proc/loadavg", load, sizeof load);
    double l1 = 0, l5 = 0, l15 = 0;
    sscanf(load, "%lf %lf %lf", &l1, &l5, &l15);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char t[16];
    strftime(t, sizeof t, "%H:%M:%S", &tm);
    if (ko) printf(" %s  켜진 지 %s,  평균 부하: %.2f, %.2f, %.2f\n", t, dur, l1, l5, l15);
    else printf(" %s up %s,  load average: %.2f, %.2f, %.2f\n", t, dur, l1, l5, l15);
    return 0;
}

/* ---- uname ---- */

static int uname_main(int argc, char **argv)
{
    bool s = false, n = false, r = false, v = false, m = false, o_ = false;
    struct opts o;
    opts_init(&o, argc, argv, "asnrvmop");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'a': s = n = r = v = m = o_ = true; break;
        case 's': s = true; break;
        case 'n': n = true; break;
        case 'r': r = true; break;
        case 'v': v = true; break;
        case 'm': case 'p': m = true; break;
        case 'o': o_ = true; break;
        default: usage();
        }
    }
    if (!s && !n && !r && !v && !m && !o_) s = true;
    struct utsname u;
    if (uname(&u) < 0) diee(1, "uname");
    const char *parts[6] = { s ? u.sysname : NULL, n ? u.nodename : NULL, r ? u.release : NULL,
                             v ? u.version : NULL, m ? u.machine : NULL, o_ ? "Ditto" : NULL };
    bool first = true;
    for (int i = 0; i < 6; i++) {
        if (!parts[i]) continue;
        if (!first) putchar(' ');
        fputs(parts[i], stdout);
        first = false;
    }
    putchar('\n');
    return 0;
}

/* ---- date ---- */

static const char *const ko_wday[] = { "일", "월", "화", "수", "목", "금", "토" };

/* strftime, plus a Korean default and Korean %a/%A/%p when LANG is Korean. */
static void format_date(char *out, size_t n, const char *fmt, const struct tm *tm, bool utc)
{
    bool ko = lang_is_korean();
    if (!fmt) {
        if (ko) {
            int h12 = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12;
            char zone[16];
            strftime(zone, sizeof zone, "%Z", tm);
            snprintf(out, n, "%d년 %d월 %d일 (%s) %s %d:%02d:%02d %s", tm->tm_year + 1900, tm->tm_mon + 1,
                     tm->tm_mday, ko_wday[tm->tm_wday], tm->tm_hour < 12 ? "오전" : "오후", h12, tm->tm_min,
                     tm->tm_sec, utc ? "UTC" : zone);
            return;
        }
        fmt = "%a %b %e %H:%M:%S %Z %Y";
    }
    /* expand the Korean names first, then hand the rest to strftime */
    char f2[1024];
    size_t k = 0;
    for (const char *p = fmt; *p && k + 16 < sizeof f2; p++) {
        if (ko && p[0] == '%' && (p[1] == 'a' || p[1] == 'A' || p[1] == 'p')) {
            const char *rep = p[1] == 'a' ? ko_wday[tm->tm_wday] : p[1] == 'A' ? NULL : tm->tm_hour < 12 ? "오전" : "오후";
            char tmp[16];
            if (!rep) {
                snprintf(tmp, sizeof tmp, "%s요일", ko_wday[tm->tm_wday]);
                rep = tmp;
            }
            size_t l = strlen(rep);
            memcpy(f2 + k, rep, l);
            k += l;
            p++;
            continue;
        }
        if (p[0] == '%' && p[1] == 'N') {
            /* nanoseconds: struct tm has none; print zeros unless set below */
            memcpy(f2 + k, "000000000", 9);
            k += 9;
            p++;
            continue;
        }
        f2[k++] = *p;
        if (p[0] == '%' && p[1]) f2[k++] = *++p;
    }
    f2[k] = 0;
    if (strftime(out, n, f2, tm) == 0 && *f2) out[0] = 0;
}

static bool parse_when(const char *s, time_t *out)
{
    if (s[0] == '@') {
        char *end;
        long long v = strtoll(s + 1, &end, 10);
        if (*end) return false;
        *out = (time_t)v;
        return true;
    }
    time_t now = time(NULL);
    if (strcmp(s, "now") == 0 || strcmp(s, "지금") == 0 || strcmp(s, "오늘") == 0 || strcmp(s, "today") == 0) {
        *out = now;
        return true;
    }
    if (strcmp(s, "어제") == 0 || strcmp(s, "yesterday") == 0) { *out = now - 86400; return true; }
    if (strcmp(s, "내일") == 0 || strcmp(s, "tomorrow") == 0) { *out = now + 86400; return true; }
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    int y, mo, d, h = 0, mi = 0, sec = 0;
    int got = sscanf(s, "%d-%d-%d%*[ T]%d:%d:%d", &y, &mo, &d, &h, &mi, &sec);
    if (got < 3) got = sscanf(s, "%d.%d.%d %d:%d:%d", &y, &mo, &d, &h, &mi, &sec);
    if (got < 3) got = sscanf(s, "%d년 %d월 %d일 %d:%d:%d", &y, &mo, &d, &h, &mi, &sec);
    if (got < 3) {
        if (sscanf(s, "%d:%d:%d", &h, &mi, &sec) >= 2) {
            localtime_r(&now, &tm);
            tm.tm_hour = h;
            tm.tm_min = mi;
            tm.tm_sec = sec;
            tm.tm_isdst = -1;
            *out = mktime(&tm);
            return true;
        }
        return false;
    }
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec;
    tm.tm_isdst = -1;
    *out = mktime(&tm);
    return true;
}

static int date_main(int argc, char **argv)
{
    bool utc = false, iso = false, rfc = false;
    const char *when = NULL, *set = NULL, *ref = NULL;
    struct opts o;
    opts_init(&o, argc, argv, "ud:s:r:IR");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'u': utc = true; break;
        case 'd': when = o.val; break;
        case 's': set = o.val; break;
        case 'r': ref = o.val; break;
        case 'I': iso = true; break;
        case 'R': rfc = true; break;
        default: usage();
        }
    }
    const char *fmt = NULL;
    for (int i = o.ind; i < argc; i++) {
        if (argv[i][0] == '+') fmt = argv[i] + 1;
        else if (!set) set = argv[i];
        else usage();
    }
    if (utc) setenv("TZ", "UTC0", 1);
    tzset();
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    if (set) {
        if (!parse_when(set, &t)) diex(1, TR("날짜를 알아볼 수 없습니다: %s", "invalid date: %s"), set);
        struct timeval tv = { .tv_sec = t };
        if (settimeofday(&tv, NULL) < 0) diee(1, TR("시각을 바꿀 수 없습니다", "cannot set date"));
    } else if (when) {
        if (!parse_when(when, &t)) diex(1, TR("날짜를 알아볼 수 없습니다: %s", "invalid date: %s"), when);
    } else if (ref) {
        struct stat st;
        if (stat(ref, &st) < 0) diee(1, "%s", ref);
        t = st.st_mtim.tv_sec;
    }
    struct tm tm;
    localtime_r(&t, &tm);
    char out[1024];
    if (iso) fmt = "%Y-%m-%d";
    if (rfc) {
        /* RFC 5322 stays in English: it is meant for programs */
        unsetenv("LANG");
        strftime(out, sizeof out, "%a, %d %b %Y %H:%M:%S %z", &tm);
    } else {
        format_date(out, sizeof out, fmt, &tm, utc);
        if (fmt && strstr(fmt, "%N")) {
            /* fill in real nanoseconds */
            char ns[10];
            snprintf(ns, sizeof ns, "%09ld", ts.tv_nsec);
            char *p = strstr(out, "000000000");
            if (p) memcpy(p, ns, 9);
        }
    }
    puts(out);
    return 0;
}

/* ---- sleep ---- */

static int sleep_main(int argc, char **argv)
{
    if (argc < 2) usage();
    double total = 0;
    for (int i = 1; i < argc; i++) {
        char *end;
        double v = strtod(argv[i], &end);
        if (end == argv[i] || v < 0) diex(1, TR("잘못된 시간입니다: %s", "invalid time interval: %s"), argv[i]);
        if (strcmp(end, "s") == 0 || strcmp(end, "초") == 0 || !*end) {}
        else if (strcmp(end, "m") == 0 || strcmp(end, "분") == 0) v *= 60;
        else if (strcmp(end, "h") == 0 || strcmp(end, "시간") == 0) v *= 3600;
        else if (strcmp(end, "d") == 0 || strcmp(end, "일") == 0) v *= 86400;
        else diex(1, TR("잘못된 시간입니다: %s", "invalid time interval: %s"), argv[i]);
        total += v;
    }
    struct timespec ts = { (time_t)total, (long)((total - (double)(time_t)total) * 1e9) };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
    return 0;
}

/* ---- env, printenv ---- */

static int env_main(int argc, char **argv)
{
    bool clear = false, nul = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-") == 0 || strcmp(a, "-i") == 0) clear = true;
        else if (strcmp(a, "-0") == 0) nul = true;
        else if (strcmp(a, "-u") == 0) {
            if (++i >= argc) usage();
            unsetenv(argv[i]);
        } else if (strncmp(a, "-u", 2) == 0) unsetenv(a + 2);
        else if (strcmp(a, "--") == 0) { i++; break; }
        else usage();
    }
    if (clear) {
        static char *empty[] = { NULL };
        environ = empty;
    }
    for (; i < argc && strchr(argv[i], '='); i++) {
        char *eq = strchr(argv[i], '=');
        *eq = 0;
        setenv(argv[i], eq + 1, 1);
        *eq = '=';
    }
    if (i >= argc) {
        for (char **e = environ; *e; e++) {
            fputs(*e, stdout);
            putchar(nul ? 0 : '\n');
        }
        return 0;
    }
    fflush(stdout);
    execvp(argv[i], argv + i);
    int e = errno;
    warne("%s", argv[i]);
    return e == ENOENT ? 127 : 126;
}

static int printenv_main(int argc, char **argv)
{
    if (argc < 2) {
        for (char **e = environ; *e; e++) puts(*e);
        return 0;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        const char *v = getenv(argv[i]);
        if (v) puts(v);
        else rc = 1;
    }
    return rc;
}

/* ---- hostname ---- */

static int hostname_main(int argc, char **argv)
{
    const char *file = NULL;
    bool short_name = false;
    struct opts o;
    opts_init(&o, argc, argv, "F:s");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'F') file = o.val;
        else if (ch == 's') short_name = true;
        else usage();
    }
    char name[256];
    if (file) {
        FILE *f = fopen(file, "re");
        if (!f) diee(1, "%s", file);
        if (!fgets(name, sizeof name, f)) name[0] = 0;
        fclose(f);
        name[strcspn(name, "\r\n")] = 0;
    } else if (o.ind < argc) {
        snprintf(name, sizeof name, "%s", argv[o.ind]);
    } else {
        if (gethostname(name, sizeof name) < 0) diee(1, "gethostname");
        if (short_name) name[strcspn(name, ".")] = 0;
        puts(name);
        return 0;
    }
    if (sethostname(name, strlen(name)) < 0) diee(1, TR("호스트 이름을 바꿀 수 없습니다", "cannot set hostname"));
    return 0;
}

/* ---- mount, umount, df ---- */

struct mnt {
    char src[256], dir[256], type[64], opts[128];
};

static int read_mounts(struct mnt **out)
{
    FILE *f = fopen("/proc/mounts", "re");
    if (!f) diee(1, "/proc/mounts");
    struct mnt *v = NULL;
    int n = 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        v = realloc(v, (size_t)(n + 1) * sizeof *v);
        if (sscanf(line, "%255s %255s %63s %127s", v[n].src, v[n].dir, v[n].type, v[n].opts) == 4) n++;
    }
    fclose(f);
    *out = v;
    return n;
}

/* Mounts under a directory whose name starts with a dot, and the boot
 * image at /run/ditto/system once the disk is the root (user/sbin/init.c),
 * are Ditto's own business: left out of the lists below unless asked for
 * by path. */
static bool hidden_mount(const char *dir)
{
    if (!strncmp(dir, "/run/ditto/", 11)) return true;
    return dir[0] == '/' && dir[1] == '.' && dir[2] != 0 && dir[2] != '.';
}

static unsigned long mount_flags(const char *opts, char *data, size_t dn)
{
    unsigned long fl = 0;
    char *copy = strdup(opts), *save = NULL;
    size_t k = 0;
    data[0] = 0;
    for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        if (strcmp(t, "ro") == 0) fl |= MS_RDONLY;
        else if (strcmp(t, "rw") == 0) fl &= ~(unsigned long)MS_RDONLY;
        else if (strcmp(t, "nosuid") == 0) fl |= MS_NOSUID;
        else if (strcmp(t, "nodev") == 0) fl |= MS_NODEV;
        else if (strcmp(t, "noexec") == 0) fl |= MS_NOEXEC;
        else if (strcmp(t, "remount") == 0) fl |= MS_REMOUNT;
        else if (strcmp(t, "bind") == 0) fl |= MS_BIND;
        else if (strcmp(t, "defaults") == 0) {}
        else k += (size_t)snprintf(data + k, dn > k ? dn - k : 0, "%s%s", k ? "," : "", t);
    }
    free(copy);
    return fl;
}

/* What file system a device or image holds, from its first bytes. */
static const char *probe_fs(const char *src)
{
    int fd = open(src, O_RDONLY);
    if (fd < 0) return NULL;
    static unsigned char b[4096], c[8];
    const char *t = NULL;
    ssize_t n = pread(fd, b, sizeof b, 0);
    if (n >= 2048 && b[1080] == 0x53 && b[1081] == 0xEF) {
        unsigned incompat = b[1120] | b[1121] << 8 | b[1122] << 16 | (unsigned)b[1123] << 24;
        unsigned compat = b[1116] | b[1117] << 8;
        t = (incompat & 0x40) ? "ext4" : (compat & 4) ? "ext3" : "ext2";
    } else if (n >= 512 && memcmp(b, "DITTOFS1", 8) == 0) {
        t = "dittofs";
    } else if (n >= 512 && memcmp(b + 3, "EXFAT   ", 8) == 0) {
        t = "exfat";
    } else if (n >= 512 && memcmp(b + 3, "NTFS    ", 8) == 0) {
        t = "ntfs";
    } else if (n >= 512 && b[510] == 0x55 && b[511] == 0xAA &&
               (memcmp(b + 54, "FAT", 3) == 0 || memcmp(b + 82, "FAT32", 5) == 0)) {
        t = "vfat";
    } else if (pread(fd, c, 6, 32768) == 6 && memcmp(c + 1, "CD001", 5) == 0) {
        t = "iso9660";
    }
    close(fd);
    return t;
}

static int mount_main(int argc, char **argv)
{
    const char *type = NULL, *opts = "";
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--bind") == 0 || strcmp(argv[i], "--rbind") == 0) argv[i] = "-B";
        else if (strcmp(argv[i], "--move") == 0) argv[i] = "-M";
    bool bind = false, move = false;
    struct opts o;
    opts_init(&o, argc, argv, "t:o:rwaBM");
    int ch;
    bool ro = false;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 't': type = o.val; break;
        case 'o': opts = o.val; break;
        case 'r': ro = true; break;
        case 'w': ro = false; break;
        case 'a': return 0;     /* no /etc/fstab yet */
        case 'B': bind = true; break;
        case 'M': move = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    if (n == 0) {
        struct mnt *v;
        int k = read_mounts(&v);
        for (int i = 0; i < k; i++) {
            if (type && strcmp(type, v[i].type) != 0) continue;
            if (hidden_mount(v[i].dir)) continue;
            if (lang_is_korean()) printf("%s → %s (%s, %s)\n", v[i].src, v[i].dir, v[i].type, v[i].opts);
            else printf("%s on %s type %s (%s)\n", v[i].src, v[i].dir, v[i].type, v[i].opts);
        }
        free(v);
        return 0;
    }
    if (n == 1) diex(1, TR("어디에 붙일지도 적어 주세요: mount -t 종류 원본 위치", "usage: mount -t TYPE SOURCE DIR"));
    if (n != 2) usage();
    const char *src = argv[o.ind], *dir = argv[o.ind + 1];
    char data[256];
    unsigned long fl = mount_flags(opts, data, sizeof data);
    if (ro) fl |= MS_RDONLY;
    if (bind) fl |= MS_BIND;
    if (move) fl |= MS_MOVE;
    if (!type && (fl & (MS_BIND | MS_MOVE | MS_REMOUNT))) type = "none";
    if (!type || strcmp(type, "auto") == 0) {
        /* well known names need no -t; a disk says what it holds */
        if (strcmp(src, "proc") == 0 || strcmp(src, "tmpfs") == 0 || strcmp(src, "ramfs") == 0 ||
            strcmp(src, "sysfs") == 0 || strcmp(src, "devpts") == 0)
            type = src;
        else if (!(type = probe_fs(src)))
            diex(1, TR("%s에 든 파일 시스템을 알아볼 수 없습니다. -t로 알려 주세요",
                       "cannot tell what file system %s holds (use -t)"), src);
    }
    if (mount(src, dir, type, fl, data[0] ? data : NULL) < 0)
        diee(1, TR("%s를 %s에 붙일 수 없습니다", "cannot mount %s on %s"), src, dir);
    return 0;
}

/* chroot --user=NAME: become NAME (a name or uid in the new root's
 * /etc/passwd) with its group and the groups /etc/group lists it in, as
 * login does; a terminal on standard input that root owns becomes the
 * user's, so programs that open their terminal by name may. */
static void become(const char *who)
{
    char *end;
    unsigned long n = strtoul(who, &end, 10);
    struct passwd *pw = *end || !*who ? getpwnam(who) : getpwuid((uid_t)n);
    if (!pw) diee(125, TR("%s라는 사용자가 없습니다", "no user %s"), who);
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid;
    struct stat st;
    if (isatty(0) && fstat(0, &st) == 0 && st.st_uid == 0 && uid != 0) {
        if (fchown(0, uid, (gid_t)-1) < 0) { /* the user goes on without it */ }
    }
    if (getuid() == 0) apply_user_limits_for(pw->pw_name, gid);       /* as pam_limits would */
    if (initgroups(pw->pw_name, gid) < 0 || setgid(gid) < 0 || setuid(uid) < 0)
        diee(125, TR("%s가 될 수 없습니다", "cannot become %s"), who);
}

static int chroot_main(int argc, char **argv)
{
    const char *user = NULL;
    if (argc > 1 && !strncmp(argv[1], "--user=", 7)) {
        user = argv[1] + 7;
        argv++;
        argc--;
    }
    if (argc < 2) usage();
    if (chroot(argv[1]) < 0) diee(125, TR("%s를 루트로 삼을 수 없습니다", "cannot change root to %s"), argv[1]);
    if (chdir("/") < 0) diee(125, "/");
    if (user) become(user);
    char *sh[] = { getenv("SHELL") ? getenv("SHELL") : "/bin/sh", "-i", NULL };
    char **cmd = argc > 2 ? argv + 2 : sh;
    execvp(cmd[0], cmd);
    diee(errno == ENOENT ? 127 : 126, TR("%s를 실행할 수 없습니다", "cannot run %s"), cmd[0]);
    return 127;
}

static int umount_main(int argc, char **argv)
{
    int flags = 0;
    struct opts o;
    opts_init(&o, argc, argv, "lf");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'l') flags |= MNT_DETACH;
        else if (ch == 'f') flags |= MNT_FORCE;
        else usage();
    }
    if (o.ind >= argc) usage();
    int rc = 0;
    for (int i = o.ind; i < argc; i++) {
        if (umount2(argv[i], flags) == 0) continue;
        if (errno == EBUSY) warnx(TR("%s: 사용 중이라 뗄 수 없습니다 (그 안의 파일이나 디렉터리를 쓰는 프로그램이 있습니다)",
                                     "%s: target is busy"), argv[i]);
        else if (errno == EINVAL) warnx(TR("%s: 붙어 있는 파일 시스템이 아닙니다", "%s: not mounted"), argv[i]);
        else warne("%s", argv[i]);
        rc = 1;
    }
    return rc;
}

static int df_main(int argc, char **argv)
{
    bool human = false, show_type = false, all = false;
    struct opts o;
    opts_init(&o, argc, argv, "hTak");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'h': human = true; break;
        case 'T': show_type = true; break;
        case 'a': all = true; break;
        case 'k': human = false; break;
        default: usage();
        }
    }
    struct mnt *v;
    int n = read_mounts(&v);
    bool ko = lang_is_korean();
    pad(ko ? "파일 시스템" : "Filesystem", 14);
    if (show_type) {
        putchar(' ');
        pad(ko ? "종류" : "Type", 7);
    }
    const char *heads[] = { human ? TR("크기", "Size") : TR("1K-블록", "1K-blocks"), TR("사용", "Used"),
                            TR("남음", "Available") };
    for (int i = 0; i < 3; i++) {
        putchar(' ');
        rpad(heads[i], 10);
    }
    putchar(' ');
    rpad(TR("사용%", "Use%"), 5);
    printf(" %s\n", TR("붙은 곳", "Mounted on"));
    int rc = 0;
    for (int i = 0; i < n; i++) {
        bool wanted = o.ind >= argc && !hidden_mount(v[i].dir);
        for (int k = o.ind; k < argc; k++) {
            struct stat a, b;
            if (stat(argv[k], &a) == 0 && stat(v[i].dir, &b) == 0 && a.st_dev == b.st_dev) wanted = true;
        }
        if (!wanted) continue;
        struct statfs s;
        if (statfs(v[i].dir, &s) < 0) {
            warne("%s", v[i].dir);
            rc = 1;
            continue;
        }
        if (!all && s.f_blocks == 0) continue;
        unsigned long long bs = (unsigned long long)s.f_bsize;
        unsigned long long total = s.f_blocks * bs, avail = s.f_bavail * bs, used = (s.f_blocks - s.f_bfree) * bs;
        char a[32], b[32], c[32], pct[8];
        if (human) {
            human_size(a, sizeof a, total);
            human_size(b, sizeof b, used);
            human_size(c, sizeof c, avail);
        } else {
            snprintf(a, sizeof a, "%llu", total / 1024);
            snprintf(b, sizeof b, "%llu", used / 1024);
            snprintf(c, sizeof c, "%llu", avail / 1024);
        }
        if (used + avail) snprintf(pct, sizeof pct, "%llu%%", (used * 100 + used + avail - 1) / (used + avail));
        else snprintf(pct, sizeof pct, "-");
        pad(v[i].src, 14);
        if (show_type) {
            putchar(' ');
            pad(v[i].type, 7);
        }
        printf(" %10s %10s %10s ", a, b, c);
        rpad(pct, ko ? 5 : 5);
        printf(" %s\n", v[i].dir);
    }
    free(v);
    return rc;
}

/* ---- dmesg ---- */

static int dmesg_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "c");
    int ch;
    bool clear = false;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'c') clear = true;
        else usage();
    }
    int size = klogctl(10, NULL, 0);
    if (size <= 0) size = 1 << 16;
    char *buf = malloc((size_t)size);
    int n = klogctl(clear ? 4 : 3, buf, size);
    if (n < 0) diee(1, TR("커널 기록을 읽을 수 없습니다", "cannot read the kernel log"));
    fwrite(buf, 1, (size_t)n, stdout);
    if (n && buf[n - 1] != '\n') putchar('\n');
    free(buf);
    return 0;
}

/* ---- power ---- */

/* Ask init first, so it can stop everything cleanly; fall back to the
 * system call when init does not answer (or with -f). */
static int power(int argc, char **argv, int init_signal, int how)
{
    bool force = false;
    struct opts o;
    opts_init(&o, argc, argv, "fn");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'f') force = true;
        else if (ch == 'n') {}
        else usage();
    }
    if (geteuid() != 0) diex(1, TR("관리자(root)만 할 수 있습니다", "must be root"));
    if (!force && kill(1, init_signal) == 0) {
        /* init takes it from here; wait to be stopped */
        for (int i = 0; i < 30; i++) sleep(1);
        warnx(TR("init이 응답하지 않아서 직접 끕니다", "init did not respond, doing it directly"));
    }
    sync();
    if (reboot(how) < 0) diee(1, "reboot");
    return 0;
}

static int reboot_main(int argc, char **argv) { return power(argc, argv, SIGTERM, RB_AUTOBOOT); }
static int poweroff_main(int argc, char **argv) { return power(argc, argv, SIGUSR2, RB_POWER_OFF); }
static int halt_main(int argc, char **argv) { return power(argc, argv, SIGUSR1, RB_HALT_SYSTEM); }

/* ---- small ones ---- */

static int clear_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    fputs("\033[H\033[2J\033[3J", stdout);
    return 0;
}

static int sync_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    sync();
    return 0;
}

static int true_main(int argc, char **argv) { (void)argc; (void)argv; return 0; }
static int false_main(int argc, char **argv) { (void)argc; (void)argv; return 1; }

static int nproc_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    printf("%ld\n", n > 0 ? n : 1);
    return 0;
}

static int tty_main(int argc, char **argv)
{
    bool silent = argc > 1 && strcmp(argv[1], "-s") == 0;
    const char *t = ttyname(0);
    if (!t) {
        if (!silent) puts(TR("터미널이 아닙니다", "not a tty"));
        return 1;
    }
    if (!silent) puts(t);
    return 0;
}

static int whoami_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    struct passwd *pw = getpwuid(geteuid());
    if (pw) puts(pw->pw_name);
    else printf("%u\n", (unsigned)geteuid());
    return 0;
}

static void print_id(const char *what, unsigned id, const char *name)
{
    printf("%s=%u", what, id);
    if (name) printf("(%s)", name);
}

static int id_main(int argc, char **argv)
{
    bool u = false, g = false, G = false, names = false;
    struct opts o;
    opts_init(&o, argc, argv, "ugGnr");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'u': u = true; break;
        case 'g': g = true; break;
        case 'G': G = true; break;
        case 'n': names = true; break;
        case 'r': break;
        default: usage();
        }
    }
    uid_t uid = geteuid();
    gid_t gid = getegid();
    if (o.ind < argc) {
        struct passwd *pw = getpwnam(argv[o.ind]);
        if (!pw) diex(1, TR("%s: 그런 사용자가 없습니다", "%s: no such user"), argv[o.ind]);
        uid = pw->pw_uid;
        gid = pw->pw_gid;
    }
    struct passwd *pw = getpwuid(uid);
    struct group *gr = getgrgid(gid);
    if (u) {
        if (names && pw) puts(pw->pw_name);
        else printf("%u\n", (unsigned)uid);
        return 0;
    }
    if (g) {
        if (names && gr) puts(gr->gr_name);
        else printf("%u\n", (unsigned)gid);
        return 0;
    }
    gid_t groups[64];
    int ng = o.ind < argc ? 0 : getgroups(64, groups);
    if (ng < 0) ng = 0;
    if (G) {
        printf("%u", (unsigned)gid);
        for (int i = 0; i < ng; i++)
            if (groups[i] != gid) printf(" %u", (unsigned)groups[i]);
        putchar('\n');
        return 0;
    }
    print_id("uid", uid, pw ? pw->pw_name : NULL);
    putchar(' ');
    print_id("gid", gid, gr ? gr->gr_name : NULL);
    if (ng) {
        printf(" groups=");
        for (int i = 0; i < ng; i++) {
            struct group *x = getgrgid(groups[i]);
            if (i) putchar(',');
            printf("%u", (unsigned)groups[i]);
            if (x) printf("(%s)", x->gr_name);
        }
    }
    putchar('\n');
    return 0;
}

static int which_main(int argc, char **argv)
{
    bool all = false;
    struct opts o;
    opts_init(&o, argc, argv, "a");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'a') all = true;
        else usage();
    }
    if (o.ind >= argc) usage();
    const char *path = getenv("PATH");
    if (!path) path = "/bin:/sbin:/usr/bin";
    int rc = 0;
    for (int i = o.ind; i < argc; i++) {
        const char *name = argv[i];
        bool found = false;
        if (strchr(name, '/')) {
            if (access(name, X_OK) == 0) {
                puts(name);
                found = true;
            }
        } else {
            char *copy = strdup(path), *save = NULL;
            for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
                char full[PATH_MAX];
                snprintf(full, sizeof full, "%s/%s", *dir ? dir : ".", name);
                struct stat st;
                if (stat(full, &st) == 0 && S_ISREG(st.st_mode) && access(full, X_OK) == 0) {
                    puts(full);
                    found = true;
                    if (!all) break;
                }
            }
            free(copy);
        }
        if (!found) rc = 1;
    }
    return rc;
}

static int kill_main(int argc, char **argv)
{
    int sig = SIGTERM;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-l") == 0) {
        if (i + 1 < argc) {
            /* kill -l 9  -> KILL;  kill -l 137 -> KILL */
            for (int k = i + 1; k < argc; k++) {
                int n = atoi(argv[k]);
                if (n > 128) n -= 128;
                const char *nm = isdigit((unsigned char)argv[k][0]) ? signal_name(n) : NULL;
                if (nm) puts(nm);
                else {
                    int s = signal_number(argv[k]);
                    if (s < 0) diex(1, TR("알 수 없는 신호입니다: %s", "unknown signal: %s"), argv[k]);
                    printf("%d\n", s);
                }
            }
            return 0;
        }
        for (size_t k = 0; k < sizeof signals / sizeof signals[0]; k++)
            printf("%2d) SIG%-8s%s", signals[k].num, signals[k].name, k % 4 == 3 ? "\n" : " ");
        putchar('\n');
        return 0;
    }
    if (i < argc && strcmp(argv[i], "-s") == 0) {
        if (i + 1 >= argc) usage();
        sig = signal_number(argv[i + 1]);
        if (sig < 0) diex(1, TR("알 수 없는 신호입니다: %s", "unknown signal: %s"), argv[i + 1]);
        i += 2;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] && !(isdigit((unsigned char)argv[i][1]) && i + 1 >= argc)) {
        if (strcmp(argv[i], "--") != 0) {
            sig = signal_number(argv[i] + 1);
            if (sig < 0) diex(1, TR("알 수 없는 신호입니다: %s", "unknown signal: %s"), argv[i] + 1);
        }
        i++;
    }
    if (i < argc && strcmp(argv[i], "--") == 0) i++;
    if (i >= argc) usage();
    int rc = 0;
    for (; i < argc; i++) {
        char *end;
        long pid = strtol(argv[i], &end, 10);
        if (*end || end == argv[i]) {
            warnx(TR("%s: 프로세스 번호가 아닙니다", "%s: not a process id"), argv[i]);
            rc = 1;
            continue;
        }
        if (kill((pid_t)pid, sig) < 0) {
            warne("(%ld)", pid);
            rc = 1;
        }
    }
    return rc;
}

/* ---- the table ---- */

const struct command sys_commands[] = {
    { "ps", ps_main, "[-ef] | [aux]",
      "실행 중인 프로세스를 보여 줍니다. 그냥 쓰면 이 터미널의 것만 보입니다.\n  -e  모두    -f  자세히    aux  BSD 방식 (CPU와 메모리 사용량 포함)",
      "Show processes (this terminal's by default).\n  -e all  -f full  aux BSD style" },
    { "free", free_main, "[-hkmgb]", "메모리 사용량을 보여 줍니다.\n  -h  K, M, G로    -m  MB로    -g  GB로    -b  바이트로",
      "Show memory usage.\n  -h human  -k KB  -m MB  -g GB  -b bytes" },
    { "uptime", uptime_main, "[-ps]", "켜진 지 얼마나 됐는지와 평균 부하를 보여 줍니다.\n  -p  짧게    -s  켜진 시각",
      "Show how long the system has been up.\n  -p pretty  -s since" },
    { "uname", uname_main, "[-asnrvmo]", "시스템 정보를 보여 줍니다.\n  -a 모두  -s 커널 이름  -n 호스트 이름  -r 릴리스  -v 버전  -m 기계  -o 운영 체제",
      "Print system information.\n  -a all  -s kernel  -n node  -r release  -v version  -m machine  -o OS" },
    { "date", date_main, "[-uIR] [-d 날짜] [-r 파일] [-s 날짜] [+형식]",
      "날짜와 시각을 보여 주거나 바꿉니다. 기본은 '2026년 12월 16일 (수) 오전 2:10:33 KST' 처럼 한국어입니다.\n"
      "  +%Y-%m-%d  형식 지정 (%a 는 '수', %A 는 '수요일', %p 는 '오전')    -u  UTC로\n"
      "  -d '2026-12-25 09:00' 또는 -d @초 또는 -d 내일    -r  파일이 바뀐 시각    -I  ISO 날짜    -s  시각 바꾸기",
      "Show or set the date.\n  +FORMAT  -u UTC  -d DATE (@SECONDS, YYYY-MM-DD HH:MM)  -r FILE  -I ISO  -R RFC 5322  -s set" },
    { "sleep", sleep_main, "시간...", "잠시 기다립니다. 5, 0.5, 2m, 1h 처럼 쓰고 여러 개는 더합니다 (5초, 2분도 됩니다).",
      "Wait. Accepts 5, 0.5, 2m, 1h; several are added." },
    { "env", env_main, "[-i] [-u 이름] [이름=값...] [명령 [인자...]]",
      "환경 변수를 보여 주거나, 바꾼 환경에서 명령을 실행합니다.\n  -i  빈 환경에서    -u  변수 빼기    -0  줄 대신 NUL로 구분",
      "Show the environment or run a command in a changed one.\n  -i empty  -u unset  -0 NUL separated" },
    { "printenv", printenv_main, "[이름...]", "환경 변수의 값을 보여 줍니다.", "Print environment variables." },
    { "hostname", hostname_main, "[-s] [-F 파일] [새 이름]", "호스트 이름을 보여 주거나 바꿉니다.\n  -s  첫 점 앞까지만    -F  파일에서 읽기",
      "Show or set the host name.\n  -s short  -F file" },
    { "mount", mount_main, "[-t 종류] [-o 옵션] [-r] [원본 위치]",
      "파일 시스템을 붙이거나, 붙어 있는 목록을 보여 줍니다.\n  mount -t tmpfs tmpfs /mnt    -o ro,nosuid 같은 옵션    -r  읽기 전용",
      "Mount a file system, or list mounts.\n  -t type  -o options  -r read only" },
    { "chroot", chroot_main, "[--user=사용자] 디렉터리 [명령 [인자...]]",
      "디렉터리를 루트(/)로 삼아 명령을 실행합니다. 명령이 없으면 셸을 띄웁니다.\n"
      "  --user=사용자  그 안의 /etc/passwd에 있는 사용자(와 그룹)로 실행\n"
      "  예: 리눅스 프로그램 디스크를 /mnt에 붙인 뒤 chroot /mnt /bin/bash",
      "Run a command with DIR as the root directory (default: a shell).\n  --user=NAME  as that user of DIR's /etc/passwd" },
    { "umount", umount_main, "[-l] 위치...", "붙어 있는 파일 시스템을 뗍니다.\n  -l  쓰는 프로그램이 있어도 지금 떼기 (그들이 끝나면 정리)",
      "Unmount file systems.\n  -l lazy detach" },
    { "df", df_main, "[-hTa] [경로...]", "파일 시스템별 남은 공간을 보여 줍니다.\n  -h  K, M, G로    -T  종류도    -a  크기가 0인 것도",
      "Show free space per file system.\n  -h human  -T type  -a all" },
    { "dmesg", dmesg_main, "", "커널이 남긴 기록(부팅 과정 등)을 보여 줍니다.", "Print the kernel log." },
    { "reboot", reboot_main, "[-f]", "다시 시작합니다. init에게 프로그램들을 정리해 달라고 한 다음 다시 켭니다.\n  -f  init을 거치지 않고 바로",
      "Restart the machine (through init; -f directly)." },
    { "poweroff", poweroff_main, "[-f]", "전원을 끕니다. init이 프로그램들을 정리한 다음 끕니다.\n  -f  init을 거치지 않고 바로",
      "Power off (through init; -f directly)." },
    { "halt", halt_main, "[-f]", "시스템을 멈춥니다.\n  -f  init을 거치지 않고 바로", "Halt the system (through init; -f directly)." },
    { "clear", clear_main, "", "화면을 지웁니다.", "Clear the screen." },
    { "sync", sync_main, "", "아직 디스크에 쓰지 않은 내용을 씁니다.", "Write cached data to disk." },
    { "true", true_main, "", "아무것도 하지 않고 성공(0)으로 끝납니다.", "Do nothing, successfully." },
    { "false", false_main, "", "아무것도 하지 않고 실패(1)로 끝납니다.", "Do nothing, unsuccessfully." },
    { "nproc", nproc_main, "", "쓸 수 있는 CPU 수를 보여 줍니다.", "Print the number of CPUs." },
    { "tty", tty_main, "[-s]", "표준 입력이 연결된 터미널 이름을 보여 줍니다.\n  -s  출력 없이 종료 상태만", "Print the terminal name.\n  -s silent" },
    { "whoami", whoami_main, "", "지금 사용자 이름을 보여 줍니다.", "Print the current user name." },
    { "id", id_main, "[-ugGn] [사용자]", "사용자와 그룹 번호를 보여 줍니다.\n  -u  사용자만  -g  그룹만  -G  모든 그룹  -n  번호 대신 이름",
      "Print user and group ids.\n  -u user  -g group  -G groups  -n names" },
    { "which", which_main, "[-a] 명령...", "명령이 어디 있는지 PATH에서 찾아 줍니다.\n  -a  맞는 것 모두", "Locate a command in PATH.\n  -a all matches" },
    { "kill", kill_main, "[-신호 | -s 신호] 번호... | -l [신호]",
      "프로세스에 신호를 보냅니다 (기본 TERM).\n  kill 123    kill -9 123    kill -s HUP 123    kill -l  신호 목록    음수 번호는 프로세스 그룹",
      "Send a signal (TERM by default).\n  -SIGNAL or -s SIGNAL  -l list" },
    { NULL, NULL, NULL, NULL, NULL },
};
