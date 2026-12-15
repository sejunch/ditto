/*
 * hanlang: Ditto's scripting language compiles and runs inside Ditto.
 *
 * hanc (the hanlang compiler, itself built by das and dld) turns a .han
 * file into assembly, and links it by running /bin/ditto-link through
 * /bin/sh, so this test covers the compiler, the shell, das, dld and
 * musl together.  The programs under /test/han come from hanlang's own
 * examples and tests, with the output its test suite expects.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>

static char *const env[] = { "PATH=/bin:/sbin", "HOME=/", "TERM=dumb", "HAN_SEED=1", NULL };

/* Runs argv in `dir` with stdin from `in` and stdout and stderr to `out`
 * (each when given); returns the exit status, or -1 if it did not exit. */
static int run(const char *dir, char *const argv[], const char *in, const char *out)
{
    pid_t c = fork();
    if (c == 0) {
        if (dir && chdir(dir)) _exit(126);
        if (in) {
            int fd = open(in, O_RDONLY);
            if (fd < 0) _exit(126);
            dup2(fd, 0);
            close(fd);
        }
        if (out) {
            int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) _exit(126);
            dup2(fd, 1);
            dup2(fd, 2);
            close(fd);
        }
        execve(argv[0], argv, env);
        _exit(127);
    }
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

/* The whole file, NUL-terminated, in a buffer the caller frees. */
static char *slurp(const char *path)
{
    int fd = open(path, O_RDONLY);
    size_t cap = 4096, len = 0;
    char *b = malloc(cap);
    if (fd >= 0) {
        ssize_t n;
        while ((n = read(fd, b + len, cap - len - 1)) > 0) {
            len += n;
            if (cap - len < 2) b = realloc(b, cap *= 2);
        }
        close(fd);
    }
    b[len] = 0;
    return b;
}

static void put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, text, strlen(text)), (long long)strlen(text));
    close(fd);
}

static bool have_hanlang(void)
{
    if (access("/bin/hanc", X_OK) || access("/lib/hanlang/runtime.s", R_OK)) {
        printf("    (no hanlang in this image: skipped)\n");
        return false;
    }
    return true;
}

/* hanc compiles, links through the shell, and leaves no assembly behind. */
T(compile_and_run_a_program)
{
    if (!have_hanlang()) return;
    mkdir("/tmp/han", 0755);
    put("/tmp/han/hello.han",
        "\"안녕, Ditto\"를 말하다.\n"
        "합은 0이다.\n"
        "i는 0이다.\n"
        "10번 반복하다 { i는 (i + 1)이다. 합은 (합 + i)이다. }\n"
        "합을 말하다.\n");
    char *hanc[] = { "/bin/hanc", "/tmp/han/hello.han", "-o", "/tmp/han/hello", NULL };
    CHECK_EQ(run(NULL, hanc, NULL, "/tmp/han/hanc.out"), 0);
    char *prog[] = { "/tmp/han/hello", NULL };
    CHECK_EQ(run(NULL, prog, NULL, "/tmp/han/hello.out"), 0);
    char *got = slurp("/tmp/han/hello.out");
    CHECK(strcmp(got, "안녕, Ditto\n55\n") == 0);
    free(got);
    CHECK(access("/tmp/han/hello.s", F_OK) != 0);
}

/* han compiles to a temporary file, runs it with the arguments, and
 * passes its exit status on. */
T(han_runs_a_script_in_one_step)
{
    if (!have_hanlang()) return;
    mkdir("/tmp/han", 0755);
    put("/tmp/han/greet.han",
        "\"한 번에\"를 말하다.\n"
        "3으로 종료하다.\n");
    char *han[] = { "/bin/han", "/tmp/han/greet.han", NULL };
    CHECK_EQ(run(NULL, han, NULL, "/tmp/han/greet.out"), 3);
    char *got = slurp("/tmp/han/greet.out");
    CHECK(strcmp(got, "한 번에\n") == 0);
    free(got);
}

/* A mistake in the program is reported, in Korean, with its line. */
T(errors_are_reported_in_korean)
{
    if (!have_hanlang()) return;
    mkdir("/tmp/han", 0755);
    put("/tmp/han/bad.han", "\"하나\"를 말하다.\n없는이름을 말하다.\n");
    char *hanc[] = { "/bin/hanc", "/tmp/han/bad.han", "-o", "/tmp/han/bad", NULL };
    CHECK(run(NULL, hanc, NULL, "/tmp/han/bad.out") != 0);
    char *got = slurp("/tmp/han/bad.out");
    CHECK(strstr(got, "2") != NULL);
    CHECK(strstr(got, "없는이름") != NULL);
    free(got);
    CHECK(access("/tmp/han/bad", F_OK) != 0);
}

/* hanlang's own programs, run the way its test suite runs them: in an
 * empty directory, with "10 20 12" on standard input and the arguments
 * 가나 12, printing exactly the expected output and exit code. */
T(hanlang_test_programs_give_the_expected_output)
{
    if (!have_hanlang()) return;
    DIR *d = opendir("/test/han");
    if (!d) {
        printf("    (no /test/han: skipped)\n");
        return;
    }
    mkdir("/tmp/hanrun", 0755);
    put("/tmp/hanrun.in", "10\n20\n12\n");
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t len = strlen(e->d_name);
        if (len < 5 || strcmp(e->d_name + len - 4, ".han")) continue;
        char src[256], expect[256], exe[64] = "/tmp/hanrun/gp";
        snprintf(src, sizeof src, "/test/han/%s", e->d_name);
        snprintf(expect, sizeof expect, "/test/han/%.*s.out", (int)(len - 4), e->d_name);
        /* A fresh directory, as the suite's rm -f t_*.txt t_*.csv leaves it. */
        DIR *w = opendir("/tmp/hanrun");
        struct dirent *f;
        while (w && (f = readdir(w))) {
            if (f->d_name[0] == '.') continue;
            char p[300];
            snprintf(p, sizeof p, "/tmp/hanrun/%s", f->d_name);
            unlink(p);
        }
        if (w) closedir(w);
        char *hanc[] = { "/bin/hanc", src, "-o", exe, NULL };
        int c = run(NULL, hanc, NULL, "/tmp/hanc.err");
        char *prog[] = { "./gp", "가나", "12", NULL };
        int status = c == 0 ? run("/tmp/hanrun", prog, "/tmp/hanrun.in", "/tmp/hanrun.out") : -1;
        char *out = slurp("/tmp/hanrun.out");
        char *want = slurp(expect);
        size_t glen = strlen(out) + 32;
        char *got = malloc(glen);
        snprintf(got, glen, "%src=%d\n", c == 0 ? out : "", status);
        if (c != 0) {
            char *err = slurp("/tmp/hanc.err");
            printf("    %s: hanc failed (%d)\n%s", e->d_name, c, err);
            free(err);
            t_failed_checks++;
        } else if (strcmp(got, want)) {
            printf("    %s: output differs\n--- expected\n%s--- got\n%s", e->d_name, want, got);
            t_failed_checks++;
        }
        free(out);
        free(want);
        free(got);
        n++;
    }
    closedir(d);
    printf("    %d programs\n", n);
    CHECK(n >= 10);
}

/* The compiler rebuilds itself inside Ditto, and the new compiler turns
 * its own source into the same assembly as the one in the image. */
T(the_compiler_rebuilds_itself)
{
    if (!have_hanlang()) return;
    if (access("/test/hanc/한랭.han", R_OK)) {
        printf("    (no compiler source in this image: skipped)\n");
        return;
    }
    mkdir("/tmp/hanc", 0755);
    char *build[] = { "/bin/hanc", "/test/hanc/한랭.han", "-o", "/tmp/hanc/hanc", NULL };
    CHECK_EQ(run(NULL, build, NULL, "/tmp/hanc/build.out"), 0);
    /* The new compiler looks for its runtime next to itself. */
    mkdir("/tmp/hanc/runtime", 0755);
    CHECK_EQ(symlink("/lib/hanlang/runtime.s", "/tmp/hanc/runtime/runtime.s"), 0);
    char *old_s[] = { "/bin/hanc", "/test/hanc/한랭.han", NULL };
    char *new_s[] = { "/tmp/hanc/hanc", "/test/hanc/한랭.han", NULL };
    CHECK_EQ(run(NULL, old_s, NULL, "/tmp/hanc/old.s"), 0);
    CHECK_EQ(run(NULL, new_s, NULL, "/tmp/hanc/new.s"), 0);
    char *a = slurp("/tmp/hanc/old.s"), *b = slurp("/tmp/hanc/new.s");
    CHECK(strlen(a) > 1000000);
    CHECK(strcmp(a, b) == 0);
    free(a);
    free(b);
}

T_MAIN("hanlang",
       TCASE(compile_and_run_a_program),
       TCASE(han_runs_a_script_in_one_step),
       TCASE(errors_are_reported_in_korean),
       TCASE(hanlang_test_programs_give_the_expected_output),
       TCASE(the_compiler_rebuilds_itself))
