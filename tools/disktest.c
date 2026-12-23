/*
 * disktest: DittoFS on a virtio disk, end to end.
 *
 *   disktest build/ditto.bin build/test-initramfs.cpio build/host
 *
 * 1. mkfs.dittofs (built for this machine) makes an image.
 * 2. Ditto boots with it; utest mounts it and runs the dittofs and files
 *    tests there, leaves files behind and unmounts.  fsck.dittofs finds it
 *    clean, and tools/dfs.c reads the files Ditto wrote.
 * 3. Ditto boots again: the files are intact; deleting them all gives
 *    back every block and inode.  fsck.dittofs: clean.
 * 4. Crashes: Ditto writes until QEMU is killed at a different moment each
 *    round.  The next boot replays the journal and processes the orphans;
 *    the files are whole or a correct prefix, and fsck.dittofs finds it
 *    clean.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"
#include "vm.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *KERNEL, *INITRD, *HOST;
static int failures;

static void print_indented(const char *text)
{
    printf("    ");
    for (const char *p = text; *p; p++) {
        putchar(*p);
        if (*p == '\n') printf("    ");
    }
    printf("\n");
}

static char *strip(const char *s)
{
    while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
    char *c = xstrdup(s);
    return rstrip(c);
}

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("  FAIL: %s\n", what);
    if (detail && *detail) {
        char *s = strip(detail);
        size_t n = strlen(s);
        print_indented(n > 3000 ? s + n - 3000 : s);
        free(s);
    }
}

static struct argv qemu(const char *img, const char *mode, const char *log)
{
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_split(&a, getenv("QEMU_FLAGS") ? getenv("QEMU_FLAGS")
                                        : "-m 512M -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04");
    argv_add(&a, "-kernel");
    argv_add(&a, KERNEL);
    argv_add(&a, "-initrd");
    argv_add(&a, INITRD);
    argv_add(&a, "-append");
    argv_addf(&a, "panic=exit console=ttyS0 utest.disk=%s", mode);
    argv_add(&a, "-drive");
    argv_addf(&a, "file=%s,if=virtio,format=raw", img);
    argv_add(&a, "-display");
    argv_add(&a, "none");
    argv_add(&a, "-serial");
    argv_addf(&a, "file:%s", log);
    argv_add(&a, "-monitor");
    argv_add(&a, "none");
    return a;
}

static pid_t start(char **argv)
{
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

static char *read_log(const char *log)
{
    char *t = (char *)try_read_file(log, NULL);
    return t ? t : xstrdup("");
}

static void boot(const char *img, const char *mode, const char *log)
{
    struct argv a = qemu(img, mode, log);
    pid_t pid = start(argv_get(&a));
    int st = 0;
    double end = now() + 600;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (now() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            die("QEMU took more than 600 s (%s)", mode);
        }
        sleep_s(0.05);
    }
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st);
    char *out = read_log(log), *rep = strstr(out, "utest:");
    if (!rep) rep = out;
    struct buf b = {0};
    buf_reserve(&b, 0);
    char *c = xstrdup(rep);
    for (char *line = c, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) {
            if (*next == '\r' && next[1] == '\n') *next++ = 0;
            *next++ = 0;
        }
        if (!*line && !next) break;
        if (starts_with(line, "utest:") || starts_with(line, "[ ") || starts_with(line, "  FAIL") ||
            starts_with(line, "    ") || starts_with(line, "dittofs:")) {
            if (b.len) buf_adds(&b, "\n    ");
            buf_adds(&b, line);
        }
    }
    printf("    %s\n", b.data);
    if (code != 1) {
        char *w = xasprintf("boot (%s): QEMU exit %d, want 1 (every test passed)", mode, code);
        fail(w, NULL);
        free(w);
    }
    free(c), free(out), buf_free(&b);
}

/* fsck.dittofs on img: its exit code; *text gets what it printed */
static int fsck(const char *img, bool may_fix, char **text)
{
    char *prog = xasprintf("%s/fsck.dittofs", HOST);
    char *argv[] = {prog, (char *)img, NULL};
    struct buf out = {0}, err = {0};
    int rc = run_prog2(argv, &out, &err);
    buf_add(&out, err.data, err.len);
    char *s = strip((char *)out.data);
    print_indented(s);
    free(s);
    if (!(rc == 0 || (may_fix && rc == 1))) {
        char *w = xasprintf("fsck.dittofs exit %d, want %s", rc, may_fix ? "(0, 1)" : "(0,)");
        fail(w, (char *)out.data);
        free(w);
    }
    if (text) *text = (char *)out.data;
    else buf_free(&out);
    buf_free(&err);
    free(prog);
    return rc;
}

static void mkfs(const char *img)
{
    unlink(img);
    char *prog = xasprintf("%s/mkfs.dittofs", HOST);
    char *argv[] = {prog, "-q", "-L", "disktest", (char *)img, "64M", NULL};
    if (run_prog(argv, NULL, ERR_KEEP)) die("mkfs.dittofs failed");
    free(prog);
}

static void crash_round(const char *tmp, int n, double after)
{
    char *img = xasprintf("%s/crash%d.img", tmp, n), *log = xasprintf("%s/crash%d.log", tmp, n);
    mkfs(img);
    printf("crash %d: switched off %.1f s into the writing\n", n, after);
    struct argv a = qemu(img, "crash", log);
    pid_t pid = start(argv_get(&a));
    double started = -1, deadline = now() + 300;
    int st;
    while (now() < deadline && waitpid(pid, &st, WNOHANG) == 0) {
        char *out = read_log(log);
        if (started < 0 && strstr(out, "crash: 쓰기 시작")) started = now();
        free(out);
        if (started >= 0 && now() - started >= after) break;
        sleep_s(0.05);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    char *out = read_log(log);
    if (started < 0) {
        size_t len = strlen(out);
        fail("the crash test never started writing", len > 2000 ? out + len - 2000 : out);
        return;
    }
    char *last = NULL;
    for (char *line = out, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) *next++ = 0;
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (starts_with(s, "crash:")) last = line;
    }
    if (last) {
        char *s = strip(last);
        printf("    %s\n", s);
        free(s);
    } else {
        printf("    (no progress line)\n");
    }
    /* fsck on a copy, as the machine was left: it may replay the journal
       and free the orphan; anything else would be damage. */
    char *copy = xasprintf("%s.copy", img), *text;
    copy_file(img, copy);
    fsck(copy, true, &text);
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (strstr(line, "(fixed)") && !strstr(line, "orphan") && !strstr(line, "free counts") && !strstr(line, "bitmap"))
            fail("fsck found damage after the crash", line);
    }
    unlink(copy);
    char *rlog = xasprintf("%s/recover%d.log", tmp, n);
    boot(img, "recover", rlog);
    fsck(img, false, NULL);
}

int main(int argc, char **argv)
{
    tool_name = "disktest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: disktest KERNEL INITRD HOSTDIR");
    KERNEL = argv[1], INITRD = argv[2], HOST = argv[3];
    setenv("LANG", "en_US.UTF-8", 1);
    char *tmp = make_temp_dir("disktest.");
    char *img = xasprintf("%s/disk.img", tmp), *log;
    mkfs(img);
    printf("boot 1: the dittofs and files tests on the disk\n");
    log = xasprintf("%s/check.log", tmp);
    boot(img, "check", log);
    fsck(img, false, NULL);
    struct dfs d;
    if (!dfs_open(&d, img)) die_errno("%s", img);
    size_t len;
    uint8_t *data = dfs_read(&d, "/keep/pattern", &len);
    if (!data) {
        fail("the host cannot find '/keep/pattern' in the image", NULL);
    } else {
        bool ok = len == 3 * 1024 * 1024 + 7;
        for (size_t k = 0; ok && k < len; k += 997) ok = data[k] == (((k + 7) * 2654435761ull >> 13) & 0xFF);
        if (!ok) fail("the host reads back what Ditto wrote", NULL);
        uint8_t *k = dfs_read(&d, "/keep/한글 이름.txt", &len);
        static const char want[] = "안녕하세요\n";
        if (!k || len != strlen(want) || memcmp(k, want, len)) fail("Korean file name and contents", NULL);
    }
    dfs_close(&d);
    printf("boot 2: after a reboot\n");
    log = xasprintf("%s/verify.log", tmp);
    boot(img, "verify", log);
    fsck(img, false, NULL);
    static const double afters[] = {0.3, 1.5, 4.0};
    for (int n = 0; n < 3; n++) crash_round(tmp, n + 1, afters[n]);
    remove_tree(tmp);
    printf("disktest: %d failures\n", failures);
    return failures ? 1 : 0;
}
