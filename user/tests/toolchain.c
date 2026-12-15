/*
 * toolchain: Ditto builds programs by itself.
 *
 * das assembles and dld links inside Ditto, with musl's C library from
 * /usr/lib/musl.  The C programs under /test/tc were compiled to assembly
 * on the build machine (gcc -S) next to the output they printed there;
 * here they are assembled, linked and run, and must print the same.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define LIBDIR "/usr/lib/musl"

static char *const env[] = { "PATH=/bin:/sbin", "HOME=/", "TERM=dumb", NULL };

/* Runs argv with its output in `out` (when given); returns the exit status,
 * or -1 if it did not exit. */
static int run(char *const argv[], const char *out)
{
    pid_t c = fork();
    if (c == 0) {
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

static char *slurp(const char *path)
{
    static char buf[2][8192];
    static int which;
    char *b = buf[which ^= 1];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? 0 : read(fd, b, sizeof buf[0] - 1);
    if (fd >= 0) close(fd);
    b[n > 0 ? n : 0] = 0;
    return b;
}

static void put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, text, strlen(text)), (long long)strlen(text));
    close(fd);
}

static bool have_tools(void)
{
    if (access("/bin/das", X_OK) || access("/bin/dld", X_OK) || access(LIBDIR "/libc.a", R_OK)) {
        printf("    (no das, dld or C library in this image: skipped)\n");
        return false;
    }
    return true;
}

/* A program with no library at all: two system calls. */
T(assemble_and_link_without_libc)
{
    if (!have_tools()) return;
    mkdir("/tmp/tc", 0755);
    put("/tmp/tc/raw.s",
        "\t.globl _start\n"
        "\t.text\n"
        "_start:\n"
        "\tmovl $1, %edi\n"
        "\tleaq msg(%rip), %rsi\n"
        "\tmovl $len, %edx\n"
        "\tmovl $1, %eax\n"
        "\tsyscall\n"
        "\tmovl $42, %edi\n"
        "\tmovl $60, %eax\n"
        "\tsyscall\n"
        "\t.section .rodata\n"
        "msg:\t.ascii \"Ditto가 직접 만든 프로그램\\n\"\n"
        "\t.set len, . - msg\n");
    char *as[] = { "/bin/das", "-o", "/tmp/tc/raw.o", "/tmp/tc/raw.s", NULL };
    CHECK_EQ(run(as, NULL), 0);
    char *ld[] = { "/bin/dld", "-o", "/tmp/tc/raw", "/tmp/tc/raw.o", NULL };
    CHECK_EQ(run(ld, NULL), 0);
    char *prog[] = { "/tmp/tc/raw", NULL };
    CHECK_EQ(run(prog, "/tmp/tc/raw.out"), 42);
    CHECK(!strcmp(slurp("/tmp/tc/raw.out"), "Ditto가 직접 만든 프로그램\n"));
}

/* main in assembly, printf from the C library. */
T(link_with_the_c_library)
{
    if (!have_tools()) return;
    mkdir("/tmp/tc", 0755);
    put("/tmp/tc/hi.s",
        "\t.section .rodata.str1.1,\"aMS\",@progbits,1\n"
        ".LC0:\t.string \"%s %d\\n\"\n"
        ".LC1:\t.string \"안녕, libc\"\n"
        "\t.text\n"
        "\t.globl main\n"
        "\t.type main, @function\n"
        "main:\n"
        "\tsubq $8, %rsp\n"
        "\tleaq .LC1(%rip), %rsi\n"
        "\tmovl $2026, %edx\n"
        "\tleaq .LC0(%rip), %rdi\n"
        "\txorl %eax, %eax\n"
        "\tcall printf@PLT\n"
        "\tmovl $7, %eax\n"
        "\taddq $8, %rsp\n"
        "\tret\n"
        "\t.size main, .-main\n");
    char *as[] = { "/bin/das", "-o", "/tmp/tc/hi.o", "/tmp/tc/hi.s", NULL };
    CHECK_EQ(run(as, NULL), 0);
    char *ld[] = { "/bin/dld", "-o", "/tmp/tc/hi", LIBDIR "/crt1.o", LIBDIR "/crti.o", "/tmp/tc/hi.o",
                   "-L" LIBDIR, "-lc", LIBDIR "/crtn.o", NULL };
    CHECK_EQ(run(ld, "/tmp/tc/hi.ld"), 0);
    char *prog[] = { "/tmp/tc/hi", NULL };
    CHECK_EQ(run(prog, "/tmp/tc/hi.out"), 7);
    CHECK(!strcmp(slurp("/tmp/tc/hi.out"), "안녕, libc 2026\n"));
}

/* An undefined function is reported, in Korean, and nothing is written. */
T(undefined_symbol_is_an_error)
{
    if (!have_tools()) return;
    mkdir("/tmp/tc", 0755);
    put("/tmp/tc/bad.s", "\t.globl _start\n_start:\n\tcall nowhere\n");
    char *as[] = { "/bin/das", "-o", "/tmp/tc/bad.o", "/tmp/tc/bad.s", NULL };
    CHECK_EQ(run(as, NULL), 0);
    unlink("/tmp/tc/bad");
    char *ld[] = { "/bin/dld", "-o", "/tmp/tc/bad", "/tmp/tc/bad.o", NULL };
    CHECK_EQ(run(ld, "/tmp/tc/bad.err"), 1);
    CHECK(strstr(slurp("/tmp/tc/bad.err"), "정의되지 않은 기호 'nowhere'") != NULL);
    CHECK(access("/tmp/tc/bad", F_OK) != 0);
}

/* C programs (threads, thread-local variables, constructors, libm, weak
 * symbols) compiled on the build machine, assembled and linked here. */
T(c_programs_behave_as_on_the_build_machine)
{
    if (!have_tools()) return;
    DIR *d = opendir("/test/tc");
    if (!d) {
        printf("    (no /test/tc: skipped)\n");
        return;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t len = strlen(e->d_name);
        if (len < 3 || strcmp(e->d_name + len - 2, ".s")) continue;
        char name[128], src[256], obj[256], exe[256], out[256], expect[256];
        snprintf(name, sizeof name, "%.*s", (int)(len - 2), e->d_name);
        snprintf(src, sizeof src, "/test/tc/%s.s", name);
        snprintf(obj, sizeof obj, "/tmp/tc/%s.o", name);
        snprintf(exe, sizeof exe, "/tmp/tc/%s", name);
        snprintf(out, sizeof out, "/tmp/tc/%s.out", name);
        snprintf(expect, sizeof expect, "/test/tc/%s.expected", name);
        mkdir("/tmp/tc", 0755);
        char *as[] = { "/bin/das", "-o", obj, src, NULL };
        int r = run(as, NULL);
        CHECK_EQ(r, 0);
        char *ld[] = { "/bin/dld", "-o", exe, LIBDIR "/crt1.o", LIBDIR "/crti.o", obj,
                       LIBDIR "/libc.a", LIBDIR "/crtn.o", NULL };
        int l = run(ld, NULL);
        CHECK_EQ(l, 0);
        char *prog[] = { exe, NULL };
        int status = r == 0 && l == 0 ? run(prog, out) : -1;
        char got[8192];
        snprintf(got, sizeof got, "%sexit %d\n", slurp(out), status);
        const char *want = slurp(expect);
        if (strcmp(got, want)) {
            printf("    %s: output differs\n--- expected\n%s--- got\n%s", name, want, got);
            t_failed_checks++;
        }
        n++;
    }
    closedir(d);
    CHECK(n >= 4);
}

T_MAIN("toolchain",
       TCASE(assemble_and_link_without_libc),
       TCASE(link_with_the_c_library),
       TCASE(undefined_symbol_is_an_error),
       TCASE(c_programs_behave_as_on_the_build_machine))
