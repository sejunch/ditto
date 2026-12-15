/*
 * ditto-link: assemble and link, the way `gcc file.s -o prog` does.
 *
 *     ditto-link [-o out] [-c] [-Ldir] [-lname] file.s file.o lib.a ...
 *
 * Each .s (or .S without preprocessor lines) is assembled with das, and
 * the objects are linked with dld against musl's C library:
 *
 *     crt1.o crti.o  your objects  -lname ...  libc.a  crtn.o
 *
 * -nostartfiles leaves out crt1.o, crti.o and crtn.o; -nostdlib also libc.
 * das and dld are looked for next to ditto-link, then on PATH; the C
 * library in $DITTO_LIBC, then /usr/lib/musl, then next to ditto-link
 * in ../lib/musl.  Options of gcc that mean nothing for a static program
 * (-no-pie, -static, -O2, -g, -pthread ...) are accepted and ignored, so
 * programs such as the hanlang compiler can call it in gcc's place.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define BUF (PATH_MAX + 64)     /* a directory plus a file name */

static char self_dir[PATH_MAX - 64];
static char *tmpfiles[4096];
static int ntmp;
static int verbose;

static void cleanup(void)
{
    for (int i = 0; i < ntmp; i++) unlink(tmpfiles[i]);
}

static void die(const char *fmt, const char *arg)
{
    fprintf(stderr, "ditto-link: ");
    fprintf(stderr, fmt, arg);
    fputc('\n', stderr);
    cleanup();
    exit(1);
}

static int exists(const char *path, int mode)
{
    return access(path, mode) == 0;
}

/* A tool (das, dld): next to us, then on PATH. */
static char *find_tool(const char *name)
{
    static char buf[2][BUF];
    static int which;
    char *b = buf[which ^= 1];
    if (self_dir[0]) {
        snprintf(b, BUF, "%s/%s", self_dir, name);
        if (exists(b, X_OK)) return b;
    }
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/bin:/usr/bin";
    while (*path) {
        const char *end = strchr(path, ':');
        size_t n = end ? (size_t)(end - path) : strlen(path);
        snprintf(b, BUF, "%.*s/%s", (int)n, path, name);
        if (n && exists(b, X_OK)) return b;
        path += n + (end ? 1 : 0);
    }
    die("'%s' 를 찾을 수 없음", name);
    return NULL;
}

static const char *find_libc(void)
{
    static char buf[BUF];
    const char *env = getenv("DITTO_LIBC");
    if (env && *env) return env;
    if (exists("/usr/lib/musl/libc.a", R_OK)) return "/usr/lib/musl";
    if (self_dir[0]) {
        snprintf(buf, sizeof buf, "%s/../lib/musl", self_dir);
        if (exists(buf, R_OK)) return buf;
    }
    die("C 라이브러리(%s)를 찾을 수 없음 ($DITTO_LIBC 로 알려 주세요)", "libc.a");
    return NULL;
}

static int run(char **argv)
{
    if (verbose) {
        for (int i = 0; argv[i]; i++) fprintf(stderr, "%s%s", i ? " " : "", argv[i]);
        fputc('\n', stderr);
    }
    pid_t pid = fork();
    if (pid < 0) die("fork: %s", strerror(errno));
    if (pid == 0) {
        execv(argv[0], argv);
        fprintf(stderr, "ditto-link: %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) die("waitpid: %s", strerror(errno));
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

static int ignored(const char *a)
{
    static const char *const exact[] = {
        "-no-pie", "-static", "-pthread", "-g", "-s", "-w", "-pipe", NULL,
    };
    for (int i = 0; exact[i]; i++)
        if (!strcmp(a, exact[i])) return 1;
    return !strncmp(a, "-O", 2) || !strncmp(a, "-W", 2) || !strncmp(a, "-f", 2) || !strncmp(a, "-m", 2) ||
           !strncmp(a, "-std=", 5);
}

int main(int argc, char **argv)
{
    ssize_t n = readlink("/proc/self/exe", self_dir, sizeof self_dir - 1);
    if (n > 0) {
        self_dir[n] = 0;
        char *slash = strrchr(self_dir, '/');
        if (slash) *slash = 0;
    } else {
        self_dir[0] = 0;
    }
    const char *out = "a.out";
    int compile_only = 0, nostart = 0, nolibc = 0;
    char **objs = calloc((size_t)argc + 1, sizeof *objs);
    char **libs = calloc((size_t)argc + 1, sizeof *libs);
    char **srcs = calloc((size_t)argc + 1, sizeof *srcs);
    int nobjs = 0, nlibs = 0, nsrcs = 0;
    if (!objs || !libs || !srcs) die("%s", "메모리 부족");
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-c")) compile_only = 1;
        else if (!strcmp(a, "-v")) verbose = 1;
        else if (!strcmp(a, "-nostartfiles")) nostart = 1;
        else if (!strcmp(a, "-nostdlib")) nostart = nolibc = 1;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            printf("사용법: ditto-link [-o 출력] [-c] [-L디렉터리] [-l이름] 파일.s 파일.o 라이브러리.a ...\n"
                   ".s 는 das 로 어셈블하고, musl C 라이브러리와 함께 dld 로 정적 실행 파일을 만듭니다.\n");
            return 0;
        } else if (!strncmp(a, "-l", 2) || !strncmp(a, "-L", 2)) {
            /* libm and libpthread are inside musl's libc. */
            if (!strcmp(a, "-lm") || !strcmp(a, "-lpthread") || !strcmp(a, "-lc") || !strcmp(a, "-lrt") ||
                !strcmp(a, "-ldl"))
                continue;
            libs[nlibs++] = argv[i];
        } else if (ignored(a)) {
            continue;
        } else if (a[0] == '-') {
            die("모르는 옵션 '%s'", a);
        } else if (ends_with(a, ".s") || ends_with(a, ".S") || ends_with(a, ".asm")) {
            srcs[nsrcs++] = argv[i];
            objs[nobjs++] = NULL;       /* filled in after assembling, in order */
        } else {
            objs[nobjs++] = argv[i];
        }
    }
    if (!nobjs) die("%s", "입력 파일이 없음 (ditto-link --help)");
    if (compile_only && nsrcs != nobjs) die("%s", "-c 에는 .s 파일만 줄 수 있음");
    if (compile_only && nsrcs > 1 && strcmp(out, "a.out")) die("%s", "-c 와 -o 에는 .s 파일 하나만");

    char *das = strdup(find_tool("das"));
    int si = 0;
    for (int i = 0; i < nobjs; i++) {
        if (objs[i]) continue;
        const char *src = srcs[si++];
        char *obj = malloc(BUF);
        if (!obj) die("%s", "메모리 부족");
        if (compile_only) {
            if (strcmp(out, "a.out")) {
                snprintf(obj, BUF, "%s", out);
            } else {
                const char *base = strrchr(src, '/');
                base = base ? base + 1 : src;
                snprintf(obj, BUF, "%.*s.o", (int)(strrchr(base, '.') - base), base);
            }
        } else {
            const char *tmp = getenv("TMPDIR");
            snprintf(obj, BUF, "%s/ditto-link-%d-%d.o", tmp && *tmp ? tmp : "/tmp", (int)getpid(), i);
            tmpfiles[ntmp++] = obj;
        }
        char *args[] = { das, "-o", obj, (char *)src, NULL };
        if (run(args)) {
            cleanup();
            return 1;
        }
        objs[i] = obj;
    }
    if (compile_only) return 0;

    const char *libc = nostart && nolibc ? "" : find_libc();
    char *dld = strdup(find_tool("dld"));
    char **args = calloc((size_t)(nobjs + nlibs + 16), sizeof *args);
    char crt1[BUF + 16], crti[BUF + 16], crtn[BUF + 16], libdir[BUF + 16], libca[BUF + 16];
    snprintf(crt1, sizeof crt1, "%s/crt1.o", libc);
    snprintf(crti, sizeof crti, "%s/crti.o", libc);
    snprintf(crtn, sizeof crtn, "%s/crtn.o", libc);
    snprintf(libdir, sizeof libdir, "-L%s", libc);
    snprintf(libca, sizeof libca, "%s/libc.a", libc);
    int k = 0;
    args[k++] = dld;
    args[k++] = "-o";
    args[k++] = (char *)out;
    if (!nostart) {
        args[k++] = crt1;
        args[k++] = crti;
    }
    for (int i = 0; i < nobjs; i++) args[k++] = objs[i];
    if (!nolibc) args[k++] = libdir;
    for (int i = 0; i < nlibs; i++) args[k++] = libs[i];
    if (!nolibc) args[k++] = libca;
    if (!nostart) args[k++] = crtn;
    args[k] = NULL;
    int r = run(args);
    cleanup();
    return r;
}
