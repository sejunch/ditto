/*
 * msg.c: messages in the user's language.
 *
 * Ditto speaks Korean first.  English is used when LC_ALL, LC_MESSAGES
 * or LANG (the first one that is set) starts with "en"; anything else,
 * including no setting at all, gets Korean.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "sh.h"
#include "../lib/ko.h"
#include "../lib/stdcmds.h"

bool lang_korean(void)
{
    const char *names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (int i = 0; i < 3; i++) {
        const char *v = var_get(names[i]);
        if (v && *v) return strncmp(v, "en", 2) != 0;
    }
    return true;
}

static void vmsg(const char *fmt, va_list ap)
{
    fflush(stdout);
    struct str b = { 0 };
    str_puts(&b, "dsh: ");
    char tmp[1024];
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    str_puts(&b, tmp);
    str_putc(&b, '\n');
    write(2, b.s, b.len);
    str_free(&b);
}

void sh_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vmsg(fmt, ap);
    va_end(ap);
}

/* Hooks for user/lib/stdcmds.c: the builtins speak like the shell. */
bool stdcmd_korean(void) { return lang_korean(); }

void stdcmd_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vmsg(fmt, ap);
    va_end(ap);
}

void sh_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vmsg(fmt, ap);
    va_end(ap);
}

static const struct {
    int sig;
    const char *name;
    const char *ko;
    const char *en;
} sigs[] = {
    { SIGHUP, "HUP", "연결 끊김", "Hangup" },
    { SIGINT, "INT", "인터럽트", "Interrupt" },
    { SIGQUIT, "QUIT", "종료 요청", "Quit" },
    { SIGILL, "ILL", "잘못된 명령어", "Illegal instruction" },
    { SIGTRAP, "TRAP", "트랩", "Trace/breakpoint trap" },
    { SIGABRT, "ABRT", "중단됨", "Aborted" },
    { SIGBUS, "BUS", "버스 오류", "Bus error" },
    { SIGFPE, "FPE", "산술 오류", "Floating point exception" },
    { SIGKILL, "KILL", "강제 종료됨", "Killed" },
    { SIGUSR1, "USR1", "사용자 신호 1", "User defined signal 1" },
    { SIGSEGV, "SEGV", "잘못된 메모리 접근", "Segmentation fault" },
    { SIGUSR2, "USR2", "사용자 신호 2", "User defined signal 2" },
    { SIGPIPE, "PIPE", "끊어진 파이프", "Broken pipe" },
    { SIGALRM, "ALRM", "알람", "Alarm clock" },
    { SIGTERM, "TERM", "종료됨", "Terminated" },
    { SIGSTKFLT, "STKFLT", "스택 오류", "Stack fault" },
    { SIGCHLD, "CHLD", "자식 상태 변경", "Child status changed" },
    { SIGCONT, "CONT", "계속", "Continued" },
    { SIGSTOP, "STOP", "정지됨", "Stopped (signal)" },
    { SIGTSTP, "TSTP", "정지됨", "Stopped" },
    { SIGTTIN, "TTIN", "정지됨 (터미널 입력)", "Stopped (tty input)" },
    { SIGTTOU, "TTOU", "정지됨 (터미널 출력)", "Stopped (tty output)" },
    { SIGURG, "URG", "긴급 입출력", "Urgent I/O condition" },
    { SIGXCPU, "XCPU", "CPU 시간 초과", "CPU time limit exceeded" },
    { SIGXFSZ, "XFSZ", "파일 크기 초과", "File size limit exceeded" },
    { SIGVTALRM, "VTALRM", "가상 타이머", "Virtual timer expired" },
    { SIGPROF, "PROF", "프로파일 타이머", "Profiling timer expired" },
    { SIGWINCH, "WINCH", "창 크기 변경", "Window changed" },
    { SIGIO, "IO", "입출력 가능", "I/O possible" },
    { SIGPWR, "PWR", "전원 이상", "Power failure" },
    { SIGSYS, "SYS", "잘못된 시스템 호출", "Bad system call" },
};

const char *sig_name(int sig)
{
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        if (sigs[i].sig == sig) return sigs[i].name;
    static char buf[16];
    snprintf(buf, sizeof buf, "%d", sig);
    return buf;
}

int sig_number(const char *name)
{
    if (!name || !*name) return -1;
    char *end;
    long n = strtol(name, &end, 10);
    if (!*end) return n >= 0 && n < NSIG ? (int)n : -1;
    if (strncasecmp(name, "SIG", 3) == 0) name += 3;
    if (strcasecmp(name, "EXIT") == 0) return 0;
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        if (strcasecmp(sigs[i].name, name) == 0) return sigs[i].sig;
    return -1;
}

const char *sig_describe(int sig)
{
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        if (sigs[i].sig == sig) return TR(sigs[i].ko, sigs[i].en);
    static char buf[48];
    snprintf(buf, sizeof buf, TR("신호 %d", "Signal %d"), sig);
    return buf;
}

const char *errno_text(int e)
{
    return lang_korean() ? ko_strerror(e) : strerror(e);
}
