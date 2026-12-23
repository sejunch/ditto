/*
 * vm.c: Ditto in QEMU for the test programs (see vm.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

void sleep_s(double s)
{
    if (s <= 0) return;
    struct timespec ts = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
    while (nanosleep(&ts, &ts) && errno == EINTR)
        ;
}

void vm_spawn(struct vm *vm, char *const argv[])
{
    int in[2], out[2];
    memset(vm, 0, sizeof *vm);
    if (pipe(in) || pipe(out)) die_errno("pipe");
    signal(SIGPIPE, SIG_IGN);
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        dup2(out[1], 2);
        close(in[0]), close(in[1]), close(out[0]), close(out[1]);
        execvp(argv[0], argv);
        fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    fcntl(in[1], F_SETFD, FD_CLOEXEC);
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    vm->pid = pid;
    vm->in = in[1];
    vm->out = out[0];
    buf_reserve(&vm->seen, 0);
}

bool vm_pump(struct vm *vm, double timeout)
{
    if (vm->eof) return false;
    struct pollfd p = {vm->out, POLLIN, 0};
    int ms = timeout <= 0 ? 0 : (int)(timeout * 1000 + 0.5);
    int r = poll(&p, 1, ms);
    if (r <= 0) return false;
    buf_reserve(&vm->seen, 65536);
    ssize_t n = read(vm->out, vm->seen.data + vm->seen.len, 65536);
    if (n <= 0) {
        if (n < 0 && errno == EINTR) return true;
        vm->eof = true;
        return false;
    }
    if (vm->log) {
        fwrite(vm->seen.data + vm->seen.len, 1, n, vm->log);
        fflush(vm->log);
    }
    vm->seen.len += n;
    vm->seen.data[vm->seen.len] = 0;
    return true;
}

/* whether QEMU has ended (reaping it) */
static bool vm_done(struct vm *vm)
{
    if (vm->ended) return true;
    int st;
    pid_t r = waitpid(vm->pid, &st, WNOHANG);
    if (r == vm->pid) {
        vm->ended = true;
        vm->status = st;
    }
    return vm->ended;
}

static bool search_at(regex_t *rx, struct vm *vm, struct vm_match *m)
{
    struct vm_match tmp;
    if (!m) m = &tmp;
    m->g[0].rm_so = vm->pos;
    m->g[0].rm_eo = vm->seen.len;
    if (regexec(rx, (const char *)vm->seen.data, 10, m->g, REG_STARTEND)) return false;
    return true;
}

static void compile(regex_t *rx, const char *ere)
{
    int e = regcomp(rx, ere, REG_EXTENDED);
    if (e) {
        char msg[256];
        regerror(e, rx, msg, sizeof msg);
        die("bad pattern /%s/: %s", ere, msg);
    }
}

bool vm_wait_re(struct vm *vm, const char *ere, double timeout, struct vm_match *m)
{
    regex_t rx;
    compile(&rx, ere);
    double deadline = now() + timeout;
    bool ok;
    for (;;) {
        struct vm_match mm;
        if ((ok = search_at(&rx, vm, &mm))) {
            vm->pos = mm.g[0].rm_eo;
            if (m) *m = mm;
            break;
        }
        if (vm_done(vm) && !vm_pump(vm, 0.1)) break;
        double left = deadline - now();
        if (left < 0) break;
        vm_pump(vm, left < 0.5 ? left : 0.5);
    }
    regfree(&rx);
    return ok;
}

bool vm_wait_str(struct vm *vm, const char *s, double timeout)
{
    double deadline = now() + timeout;
    size_t n = strlen(s);
    for (;;) {
        uint8_t *at = vm->seen.len >= vm->pos + n ? memmem(vm->seen.data + vm->pos, vm->seen.len - vm->pos, s, n) : NULL;
        if (at) {
            vm->pos = at - vm->seen.data + n;
            return true;
        }
        if (vm_done(vm) && !vm_pump(vm, 0.1)) return false;
        double left = deadline - now();
        if (left < 0) return false;
        vm_pump(vm, left < 0.5 ? left : 0.5);
    }
}

char *vm_group(struct vm *vm, const struct vm_match *m, int i)
{
    if (m->g[i].rm_so < 0) return xstrdup("");
    return xstrndup((const char *)vm->seen.data + m->g[i].rm_so, m->g[i].rm_eo - m->g[i].rm_so);
}

bool re_full(const char *ere, const char *s)
{
    char *full = xasprintf("^(%s)$", ere);
    regex_t rx;
    compile(&rx, full);
    bool ok = regexec(&rx, s, 0, NULL, 0) == 0;
    regfree(&rx);
    free(full);
    return ok;
}

bool re_find(const char *ere, const char *s, regmatch_t *m, size_t nm)
{
    regex_t rx;
    compile(&rx, ere);
    bool ok = regexec(&rx, s, m ? nm : 0, m, 0) == 0;
    regfree(&rx);
    return ok;
}

void vm_write(struct vm *vm, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(vm->in, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;         /* QEMU went away; the waits will say so */
        }
        b += w, n -= w;
    }
}

void vm_puts(struct vm *vm, const char *s) { vm_write(vm, s, strlen(s)); }

void vm_type(struct vm *vm, const char *line)
{
    size_t n = strlen(line);
    for (size_t i = 0; i < n; i += 8) {
        vm_write(vm, line + i, n - i < 8 ? n - i : 8);
        sleep_s(0.01);
    }
    vm_write(vm, "\r", 1);
}

int vm_wait_exit(struct vm *vm, double timeout)
{
    double deadline = now() + timeout;
    while (!vm_done(vm)) {
        if (now() > deadline) return -1;
        /* keep reading, so QEMU never blocks on a full pipe */
        if (!vm_pump(vm, 0.05)) sleep_s(0.02);
    }
    return WIFEXITED(vm->status) ? WEXITSTATUS(vm->status) : 128 + WTERMSIG(vm->status);
}

void vm_close(struct vm *vm)
{
    if (!vm->pid) return;
    if (!vm_done(vm)) {
        kill(vm->pid, SIGTERM);
        if (vm_wait_exit(vm, 10) < 0) {
            kill(vm->pid, SIGKILL);
            waitpid(vm->pid, &vm->status, 0);
            vm->ended = true;
        }
    }
    if (vm->in >= 0) close(vm->in);
    if (vm->out >= 0) close(vm->out);
    vm->in = vm->out = -1;
}

/* ---- Ditto's shell ---- */

bool ditto_boot(struct vm *vm, const struct ditto_opts *o)
{
    struct argv a = {0};
    int cpus = o->cpus ? o->cpus : atoi(env_or("DITTO_CPUS", "1"));
    if (cpus < 1) cpus = 1;
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_add(&a, "-m");
    argv_add(&a, o->mem ? o->mem : "1024M");
    argv_add(&a, "-smp");
    argv_addf(&a, "%d", cpus);
    argv_add(&a, "-no-reboot");
    argv_add(&a, "-kernel");
    argv_add(&a, o->kernel);
    argv_add(&a, "-initrd");
    argv_add(&a, o->initrd);
    argv_add(&a, "-append");
    argv_add(&a, o->append ? o->append : "console=ttyS0");
    const char *fixed[] = {"-display", "none", "-serial", "stdio", "-monitor", "none"};
    for (int i = 0; i < 6; i++) argv_add(&a, fixed[i]);
    const char *cpu = getenv("DITTO_CPU");         /* a CPU model, e.g. max (FSGSBASE, SMAP) */
    if (cpu && *cpu) {
        argv_add(&a, "-cpu");
        argv_add(&a, cpu);
    }
    for (const char *const *d = o->disks; d && *d; d++) {
        argv_add(&a, "-drive");
        argv_addf(&a, "file=%s,if=virtio,format=raw", *d);
    }
    for (const char *const *d = o->drives; d && *d; d++) {
        argv_add(&a, "-drive");
        argv_add(&a, *d);
    }
    for (const char *const *x = o->extra; x && *x; x++) argv_add(&a, *x);
    vm_spawn(vm, argv_get(&a));
    char *out = ditto_wait(vm, "# ", 90);
    if (!out) {
        vm_close(vm);
        return false;
    }
    free(out);
    return true;
}

char *ditto_wait(struct vm *vm, const char *tok, double t)
{
    double end = now() + t;
    size_t n = strlen(tok);
    for (;;) {
        uint8_t *at = vm->seen.len >= vm->pos + n ? memmem(vm->seen.data + vm->pos, vm->seen.len - vm->pos, tok, n) : NULL;
        if (at) {
            char *out = xstrndup((const char *)vm->seen.data + vm->pos, at - vm->seen.data - vm->pos);
            vm->pos = at - vm->seen.data + n;
            return out;
        }
        double left = end - now();
        if (left <= 0) return NULL;
        if (!vm_pump(vm, left < 0.2 ? left : 0.2) && vm->eof) return NULL;
    }
}

/* the body of an answer: no echo, no escape sequences, no prompts or
   blank lines */
static char *clean_body(char *out, int *status)
{
    char *s = NULL;
    for (char *p = out; (p = strstr(p, "__S")); p++) s = p;
    if (status) *status = s ? atoi(s + 3) : -1;
    if (s) *s = 0;
    char *body = out;
    for (char *p = out; (p = strstr(p, "E''ND__")); p++) body = p + 7;
    struct buf b = {0};
    buf_reserve(&b, strlen(body));
    for (char *p = body; *p;) {
        if (*p == '\r') {
            p++;
            continue;
        }
        if (p[0] == 0x1b && p[1] == '[') {
            char *q = p + 2;
            while ((*q >= '0' && *q <= '9') || *q == ';' || *q == '?') q++;
            if ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z')) {
                p = q + 1;
                continue;
            }
        }
        buf_addc(&b, *p++);
    }
    struct buf r = {0};
    buf_reserve(&r, 0);
    for (char *line = (char *)b.data, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        bool blank = true;
        for (char *c = line; *c; c++)
            if (*c != ' ' && *c != '\t' && *c != '\f' && *c != '\v') blank = false;
        if (blank || strstr(line, "root@ditto")) continue;
        if (r.len) buf_addc(&r, '\n');
        buf_adds(&r, line);
    }
    buf_free(&b);
    return (char *)r.data;
}

char *ditto_try_run(struct vm *vm, const char *cmd, double t, int *status)
{
    char *line = xasprintf("%s; echo __S$?__E''ND__\n", cmd);
    vm_puts(vm, line);
    free(line);
    char *out = ditto_wait(vm, "__END__", t);
    if (!out) return NULL;
    char *body = clean_body(out, status);
    free(out);
    return body;
}

char *ditto_run(struct vm *vm, const char *cmd, double t, int *status)
{
    char *r = ditto_try_run(vm, cmd, t, status);
    if (!r) {
        vm_close(vm);
        die("no answer to: %s", cmd);
    }
    return r;
}

bool ditto_poweroff(struct vm *vm, double t)
{
    vm_puts(vm, "poweroff\n");
    if (vm_wait_exit(vm, t) >= 0) {
        vm_close(vm);
        return true;
    }
    vm_close(vm);
    return false;
}

/* ---- small things ---- */

void argv_add(struct argv *a, const char *s)
{
    a->v = xrealloc(a->v, (a->n + 2) * sizeof *a->v);
    a->v[a->n++] = xstrdup(s);
    a->v[a->n] = NULL;
}

void argv_addf(struct argv *a, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    argv_add(a, s);
    free(s);
}

void argv_split(struct argv *a, const char *s)
{
    struct buf w = {0};
    bool in_word = false;
    for (const char *p = s; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\n') {
            if (in_word) argv_add(a, (char *)w.data);
            in_word = false;
            w.len = 0;
            continue;
        }
        if (!in_word) buf_reserve(&w, 0), w.data[0] = 0;
        in_word = true;
        if (*p == '\'' || *p == '"') {
            char q = *p++;
            while (*p && *p != q) {
                if (q == '"' && *p == '\\' && p[1]) p++;
                buf_addc(&w, *p++);
            }
            if (!*p) break;
        } else if (*p == '\\' && p[1]) {
            buf_addc(&w, *++p);
        } else {
            buf_addc(&w, *p);
        }
    }
    if (in_word) argv_add(a, (char *)w.data);
    buf_free(&w);
}

char **argv_get(struct argv *a)
{
    if (!a->v) {
        a->v = xcalloc(1, sizeof *a->v);
    }
    return a->v;
}

int run_prog(char *const argv[], struct buf *out, bool merge_err)
{
    int p[2];
    if (out && pipe(p)) die_errno("pipe");
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        if (out) {
            dup2(p[1], 1);
            if (merge_err) dup2(p[1], 2);
            close(p[0]), close(p[1]);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (out) {
        close(p[1]);
        buf_reserve(out, 0);
        char tmp[65536];
        for (;;) {
            ssize_t n = read(p[0], tmp, sizeof tmp);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            buf_add(out, tmp, n);
        }
        close(p[0]);
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(st) && WEXITSTATUS(st) != 127 ? WEXITSTATUS(st) : -1;
}

int run_sh(const char *cmd, struct buf *out)
{
    char *argv[] = {"sh", "-c", (char *)cmd, NULL};
    return run_prog(argv, out, true);
}

bool have_prog(const char *name)
{
    const char *path = getenv("PATH");
    if (strchr(name, '/')) return access(name, X_OK) == 0;
    char *copy = xstrdup(path ? path : "/usr/bin:/bin"), *save;
    bool found = false;
    for (char *d = strtok_r(copy, ":", &save); d && !found; d = strtok_r(NULL, ":", &save)) {
        char *p = xasprintf("%s/%s", d, name);
        struct stat st;
        found = stat(p, &st) == 0 && S_ISREG(st.st_mode) && access(p, X_OK) == 0;
        free(p);
    }
    free(copy);
    return found;
}

char *make_temp_dir(const char *prefix)
{
    const char *t = env_or("TMPDIR", "/tmp");
    char *p = xasprintf("%s/%sXXXXXX", t, prefix);
    if (!mkdtemp(p)) die_errno("mkdtemp");
    return p;
}

static int rm_one(const char *p, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st, (void)ftw;
    if (flag == FTW_DP) rmdir(p);
    else unlink(p);
    return 0;
}

void remove_tree(const char *path) { nftw(path, rm_one, 64, FTW_DEPTH | FTW_PHYS); }

void copy_file(const char *src, const char *dst)
{
    size_t n;
    uint8_t *d = read_file(src, &n);
    struct stat st;
    write_file(dst, d, n);
    if (stat(src, &st) == 0) chmod(dst, st.st_mode & 07777);
    free(d);
}

const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

char *dir_of(const char *path)
{
    const char *s = strrchr(path, '/');
    if (!s) return xstrdup(".");
    if (s == path) return xstrdup("/");
    return xstrndup(path, s - path);
}

char *rstrip(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
    return s;
}
