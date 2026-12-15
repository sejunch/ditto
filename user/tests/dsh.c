/*
 * dsh: the Ditto shell.
 *
 * The same scripts BusyBox's shell passes (lang, tools, procs), run by
 * dsh, plus dsh.sh for what only dsh has.  The external commands in them
 * still come from BusyBox; without it those cases are skipped.  Then an
 * interactive dsh on a pty: Korean job messages, job control, and the
 * line editor with Hangul, history and Tab completion.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "ptyterm.h"

static char *const script_env[] = { "PATH=/opt/busybox/bin:/bin:/sbin", "HOME=/", "TERM=dumb", "DSH=/bin/dsh", NULL };
/* LANG unset: dsh speaks Korean.  vt100: the line editor is on. */
static char *const tty_env[] = { "PATH=/opt/busybox/bin:/bin:/sbin", "HOME=/tmp", "TERM=vt100", "PS1=$ ", NULL };

static bool have_tools(void)
{
    if (access("/opt/busybox/bin/busybox", X_OK) == 0) return true;
    static bool said;
    if (!said) printf("    (no /opt/busybox/bin/busybox for the external commands: skipped)\n");
    said = true;
    return false;
}

static int run_script(const char *name)
{
    char path[64];
    snprintf(path, sizeof path, "/test/sh/%s", name);
    long t0 = now_ms();
    pid_t c = fork();
    if (c == 0) {
        char *argv[] = { "dsh", path, NULL };
        execve("/bin/dsh", argv, script_env);
        _exit(127);
    }
    int st;
    if (waitpid(c, &st, 0) != c) return -1;
    printf("    (%s: %ld ms)\n", name, now_ms() - t0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

T(builds_and_runs)
{
    pid_t c = fork();
    if (c == 0) {
        char *argv[] = { "dsh", "-c", "exit $((6 * 7))", NULL };
        execve("/bin/dsh", argv, script_env);
        _exit(127);
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 42);
}

T(shell_language)       { if (have_tools()) CHECK_EQ(run_script("lang.sh"), 0); }
T(text_and_file_tools)  { if (have_tools()) CHECK_EQ(run_script("tools.sh"), 0); }
T(processes_and_system) { if (have_tools()) CHECK_EQ(run_script("procs.sh"), 0); }
T(dsh_features)         { if (have_tools()) CHECK_EQ(run_script("dsh.sh"), 0); }

/* Type a line once the prompt for it is up: what is typed before the
 * editor takes the terminal is handled by the kernel's line discipline
 * instead (typeahead), as on Linux. */
static void cmd(int m, const char *s)
{
    expect(m, "$ \033[K", 3000);
    type(m, s);
}

static int start(pid_t *c)
{
    char *argv[] = { "dsh", "-i", NULL };
    int hold = -1;
    int m = pty_spawn("/bin/dsh", argv, tty_env, c, &hold);
    if (m < 0) return -1;
    type(m, "echo READY-$((40 + 2))\n");
    bool ready = expect(m, "\r\nREADY-42", 3000);
    close(hold);
    return ready ? m : -1;
}

static void finish(int m, pid_t c)
{
    cmd(m, "exit 5\n");
    int st = pty_reap(c, 3000);
    CHECK(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 5);
    close(m);
}

T(job_control_in_korean)
{
    if (!have_tools()) return;
    pid_t c = -1;
    int m = start(&c);
    CHECK(m >= 0);

    cmd(m, "sleep 30 &\n");
    pause_ms(100);
    cmd(m, "jobs\n");
    CHECK(expect(m, "실행 중", 2000));
    cmd(m, "kill %1; wait %1; echo KILLED=$?\n");
    CHECK(expect(m, "KILLED=143", 3000));

    cmd(m, "sleep 30\n");
    pause_ms(300);
    type(m, "\x1a");
    CHECK(expect(m, "정지됨", 3000));
    cmd(m, "fg\n");
    pause_ms(300);
    type(m, "\x03");
    cmd(m, "echo FG=$?\n");
    CHECK(expect(m, "\r\nFG=130", 3000));

    cmd(m, "sleep 30\n");
    pause_ms(300);
    type(m, "\x1a");
    CHECK(expect(m, "정지됨", 3000));
    cmd(m, "bg; jobs\n");
    CHECK(expect(m, "실행 중", 3000));
    cmd(m, "kill %1; wait %1; echo BG=$?\n");
    CHECK(expect(m, "\r\nBG=143", 3000));

    /* exit refuses once while a job is stopped */
    cmd(m, "sleep 30\n");
    pause_ms(300);
    type(m, "\x1a");
    CHECK(expect(m, "정지됨", 3000));
    cmd(m, "exit\n");
    CHECK(expect(m, "멈춘 작업", 3000));
    cmd(m, "kill -9 %1; wait %1\n");
    finish(m, c);
}

T(line_editor_hangul)
{
    pid_t c = -1;
    int m = start(&c);
    CHECK(m >= 0);

    /* ← moves over a whole Hangul syllable, Backspace removes one. */
    cmd(m, "echo A가나다B\033[D\033[D\x7f\n");
    CHECK(expect(m, "\r\nA가다B", 3000));
    /* ^A to the start, insert, ^E to the end, append */
    cmd(m, "cho 한글\x01" "e\x05" "OK\n");
    CHECK(expect(m, "\r\n한글OK", 3000));
    /* ^W deletes a word, ^U the whole line */
    cmd(m, "echo one two\x17three\n");
    CHECK(expect(m, "\r\none three", 3000));
    cmd(m, "garbage\x15" "echo CLEAN\n");
    CHECK(expect(m, "\r\nCLEAN", 3000));
    /* ^C at the prompt only drops the line */
    cmd(m, "echo never\x03");
    cmd(m, "echo ALI\"\"VE\n");
    CHECK(expect(m, "\r\nALIVE", 3000));
    finish(m, c);
}

T(history_and_completion)
{
    pid_t c = -1;
    int m = start(&c);
    CHECK(m >= 0);

    cmd(m, "echo FIRST-$((1 + 1))\n");
    CHECK(expect(m, "\r\nFIRST-2", 3000));
    cmd(m, "echo other\n");
    CHECK(expect(m, "\r\nother", 3000));
    /* ↑↑ brings back the first command */
    cmd(m, "\033[A\033[A\n");
    CHECK(expect(m, "\r\nFIRST-2", 3000));
    /* ^R finds it by a piece of its text */
    cmd(m, "\x12" "FIRST\n");
    CHECK(expect(m, "\r\nFIRST-2", 3000));
    /* Tab completes a builtin's name and a file name */
    cmd(m, "ech\t TAB-OK\n");
    CHECK(expect(m, "\r\nTAB-OK", 3000));
    cmd(m, "mkdir -p /tmp/compl && : > /tmp/compl/unique_name.txt\n");
    cmd(m, "echo /tmp/compl/uni\t\n");
    CHECK(expect(m, "\r\n/tmp/compl/unique_name.txt", 3000));
    cmd(m, "history | tail -n 1\n");
    CHECK(expect(m, "history | tail -n 1", 3000));
    finish(m, c);
}

T_MAIN("dsh",
       TCASE(builds_and_runs), TCASE(shell_language), TCASE(text_and_file_tools),
       TCASE(processes_and_system), TCASE(dsh_features),
       TCASE(job_control_in_korean), TCASE(line_editor_hangul), TCASE(history_and_completion))
