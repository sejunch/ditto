/*
 * debug: the rewind debugger (ditto-rr debug) on a recorded program.
 *
 * `/test/debug demo` is the program: it reads a file, a clock and random
 * bytes, then counts.  Each test records it once, changes the file, and
 * drives the debugger with a script of commands, checking what it prints.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <fcntl.h>
#include <stdarg.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <time.h>

static long counter;
static char buf[32];

/* Line numbers of the demo, for the checks: keep the layout below.  Built
 * without optimisation, as a program is when it is being debugged. */
enum { L_BUMP = __LINE__ + 2, L_ADD = __LINE__ + 3, L_RET = __LINE__ + 4, L_END = __LINE__ + 5 };
__attribute__((noinline, optimize("O0"))) static long bump(long by)
{
    counter += by;
    return counter;
}

enum { L_READ = __LINE__ + 7, L_LOOP = __LINE__ + 10, L_CALL = __LINE__ + 11, L_DOUBLE = __LINE__ + 12 };
__attribute__((noinline, optimize("O0"))) static int demo(void)
{
    unsigned r = 0;
    getrandom(&r, sizeof r, 0);
    long t = (long)time(NULL);
    int fd = open("/tmp/dbg-in", O_RDONLY);
    if (fd < 0 || read(fd, buf, sizeof buf - 1) <= 0) return 3;
    close(fd);
    __asm__ volatile("" ::: "memory");
    for (int i = 0; i < 5; i++)
        bump(i + 1);
    counter = counter * 2;
    printf("결과 %ld %s %u %ld\n", counter, buf, r, t);
    return 0;
}

/* ---- driving the debugger ---- */

static bool recorded;

static int run(char *const argv[], const char *in, const char *out)
{
    pid_t c = fork();
    if (c == 0) {
        int i = open(in ? in : "/dev/null", O_RDONLY);
        int o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dup2(i, 0);
        dup2(o, 1);
        dup2(o, 2);
        execv(argv[0], argv);
        _exit(127);
    }
    int st;
    waitpid(c, &st, 0);
    return st;
}

static bool put_file(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0 && write(fd, s, strlen(s)) == (ssize_t)strlen(s);
    if (fd >= 0) close(fd);
    return ok;
}

static bool record(void)
{
    if (recorded) return true;
    if (!put_file("/tmp/dbg-in", "recorded")) return false;
    char *rec[] = { "/bin/ditto-rr", "record", "-o", "/tmp/dbg.drr", "/test/debug", "demo", NULL };
    int st = run(rec, NULL, "/tmp/dbg-rec.out");
    if (st) { printf("    record: status %#x\n", st); return false; }
    /* Today's file differs: the debugger must show the recorded one. */
    recorded = put_file("/tmp/dbg-in", "CHANGED!");
    return recorded;
}

static char out[65536];

/* Run the debugger with these commands (one per line); its output is in
 * out. */
static bool debug(const char *script)
{
    if (!record()) return false;
    if (!put_file("/tmp/dbg.cmd", script)) return false;
    char *dbg[] = { "/bin/ditto-rr", "debug", "/tmp/dbg.drr", NULL };
    int st = run(dbg, "/tmp/dbg.cmd", "/tmp/dbg.out");
    int fd = open("/tmp/dbg.out", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, out, sizeof out - 1) : -1;
    if (fd >= 0) close(fd);
    out[n > 0 ? n : 0] = 0;
    if (st) printf("    debugger: status %#x\n", st);
    return st == 0;
}

static void dump(void)
{
    printf("    --- debugger output ---\n%s    ---\n", out);
}

static int count(const char *s)
{
    int n = 0;
    for (const char *p = out; (p = strstr(p, s)); p++) n++;
    return n;
}

/* The text after the n-th (from 1) occurrence of mark, or "". */
static const char *after(const char *mark, int n)
{
    const char *p = out;
    for (int i = 0; i < n; i++) {
        p = strstr(p, mark);
        if (!p) return "";
        p += strlen(mark);
    }
    return p;
}

/* Whether the reply to the n-th (from 1) command cmd holds the text
 * fmt: only that reply, up to the next command's echo. */
static bool reply_has(const char *cmd, int n, const char *fmt, ...)
{
    char mark[64], want[256];
    snprintf(mark, sizeof mark, "(되감기) %s\n", cmd);
    const char *p = after(mark, n);
    const char *end = strstr(p, "(되감기) ");
    size_t len = end ? (size_t)(end - p) : strlen(p);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(want, sizeof want, fmt, ap);
    va_end(ap);
    for (const char *q = p; q + strlen(want) <= p + len; q++)
        if (!strncmp(q, want, strlen(want))) return true;
    printf("    expected in reply %d to %s: %s\n", n, cmd, want);
    return false;
}

static bool has(const char *fmt, ...)
{
    char want[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(want, sizeof want, fmt, ap);
    va_end(ap);
    if (strstr(out, want)) return true;
    printf("    expected in the output: %s\n", want);
    return false;
}

#define EXPECT(cond) do { if (!(cond)) { CHECK(cond); dump(); return; } } while (0)

T(breakpoints_and_values)
{
    EXPECT(debug("b bump\nc\np $rdi\nc\np $rdi\np counter\ni\nq\n"));
    EXPECT(has("멈춤 1: bump (debug.c:%d)", L_BUMP));
    EXPECT(count("멈춤 1 (bump)") == 2);
    EXPECT(has("$rdi = 1 (0x1)"));
    EXPECT(has("$rdi = 2 (0x2)"));
    EXPECT(has("counter = 1 (0x1)"));
    EXPECT(has("2번 멈춤"));
}

T(runs_to_the_end_with_the_recorded_input)
{
    EXPECT(debug("c\nq\n"));
    /* The program's output, as recorded: the file said "recorded". */
    EXPECT(has("결과 30 recorded "));
    EXPECT(has("프로그램이 끝났습니다 (종료 코드 0)"));
}

T(watch_and_reverse_continue)
{
    /* Run to the end, then ask who changed counter last, and before. */
    EXPECT(debug("c\nw counter\nrc\nrc\np $rdi\nrc\nc\nc\nq\n"));
    EXPECT(has("감시점 1: counter"));
    EXPECT(has("되감음: 감시점 1 (counter): 15 (0xf) → 30 (0x1e)"));
    EXPECT(has("되감음: 감시점 1 (counter): 10 (0xa) → 15 (0xf)"));
    EXPECT(has("$rdi = 5 (0x5)"));
    EXPECT(has("되감음: 감시점 1 (counter): 6 (0x6) → 10 (0xa)"));
    /* Forward again: the same changes, in order. */
    const char *fwd = after("6 (0x6) → 10 (0xa)", 1);
    EXPECT(strstr(fwd, "감시점 1 (counter): 10 (0xa) → 15 (0xf)"));
    /* The output was shown once, however often the replay went by it. */
    EXPECT(count("결과 30 recorded") == 1);
}

T(watch_sees_replayed_system_call_writes)
{
    EXPECT(debug("w buf\nc\np buf\nrs\nq\n"));
    /* read() wrote buf: the recorded bytes, not today's file. */
    EXPECT(has("감시점 1 (buf (앞부분)): 0 (0) → \"recorded\" (0x646564726f636572)"));
    EXPECT(has("buf = \"recorded\""));
    /* The stop is inside the C library, which has no line table: a step
     * back goes to the line that called it. */
    EXPECT(reply_has("rs", 1, "demo+") && reply_has("rs", 1, "(debug.c:%d)", L_READ));
}

T(step_and_next_by_lines)
{
    EXPECT(debug("b bump\nc\nn\nn\nn\nn\ns\ns\nq\n"));
    EXPECT(has("bump+0xc (debug.c:%d)", L_ADD));
    EXPECT(has("(debug.c:%d)", L_RET));
    EXPECT(has("(debug.c:%d)", L_END));
    /* The fourth n returns to the loop in demo; s then goes into bump. */
    const char *n4 = after("(되감기) n", 4);
    EXPECT(strstr(n4, "demo+"));
    const char *s2 = after("(되감기) s", 2);
    char want[64];
    snprintf(want, sizeof want, "bump (debug.c:%d)", L_BUMP);
    EXPECT(strstr(s2, want));
}

T(reverse_step_by_lines_and_instructions)
{
    /* At the second call of bump (by = 2), step back by lines: out to
     * the call in demo, to the loop line, then one instruction back into
     * the end of the first call, and back through its lines.  Then step
     * back over a whole call with rn. */
    EXPECT(debug("b bump\nc\nc\nrs\nrs\nrsi\nrs\nrs\np $rdi\nrn\nrn\nq\n"));
    EXPECT(has("$rdi = 1 (0x1)"));
    EXPECT(reply_has("rs", 1, "demo+") && reply_has("rs", 1, "(debug.c:%d)", L_CALL));
    EXPECT(reply_has("rs", 2, "(debug.c:%d)", L_LOOP));
    EXPECT(reply_has("rsi", 1, "bump+") && reply_has("rsi", 1, "(debug.c:%d)", L_END));
    EXPECT(reply_has("rs", 3, "(debug.c:%d)", L_RET));
    EXPECT(reply_has("rs", 4, "(debug.c:%d)", L_ADD));
    EXPECT(reply_has("rn", 1, "bump (debug.c:%d)", L_BUMP));
    /* From the first line of bump, rn goes back to the call in demo. */
    EXPECT(reply_has("rn", 2, "(debug.c:%d)", L_CALL));
}

T(reading_a_variable_does_not_move_the_start)
{
    /* Reading counter (its page not yet touched by the program) maps the
     * page in; the start must still be the same moment, so stepping back
     * from it stays there instead of running on to the end. */
    EXPECT(debug("w counter\nrestart\nrsi\nrs\nq\n"));
    EXPECT(count("처음까지 되감았습니다") == 2);
    EXPECT(count("결과 30") == 0);
}

T(goto_events_and_restart)
{
    EXPECT(debug("goto 4\nev\ngoto 2\nrestart\nrc\nq\n"));
    EXPECT(has("사건 4 직후입니다"));
    EXPECT(has("▶ #4"));
    EXPECT(has("처음입니다"));
    EXPECT(has("처음까지 되감았습니다"));
}

T(reverse_from_the_end_without_breakpoints)
{
    EXPECT(debug("c\nrsi\nrc\nq\n"));
    /* One instruction before the end: the exit system call. */
    EXPECT(has("되감음\n"));
    EXPECT(has("처음까지 되감았습니다"));
}

T(bad_commands)
{
    EXPECT(debug("b nosuchfunction\nw nosuchvar\nfoo\nd 7\nq\n"));
    EXPECT(has("함수 nosuchfunction를 찾지 못했습니다"));
    EXPECT(has("nosuchvar를 찾지 못했습니다"));
    EXPECT(has("모르는 명령입니다: foo"));
    EXPECT(has("7번은 없습니다"));
}

static const struct t_case cases[] = {
    TCASE(breakpoints_and_values), TCASE(runs_to_the_end_with_the_recorded_input),
    TCASE(watch_and_reverse_continue), TCASE(watch_sees_replayed_system_call_writes),
    TCASE(step_and_next_by_lines), TCASE(reverse_step_by_lines_and_instructions),
    TCASE(reading_a_variable_does_not_move_the_start),
    TCASE(goto_events_and_restart), TCASE(reverse_from_the_end_without_breakpoints),
    TCASE(bad_commands),
};

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "demo")) return demo();
    return t_run("debug", cases, (int)(sizeof cases / sizeof cases[0]));
}
