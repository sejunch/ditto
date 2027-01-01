/*
 * vm.c: Ditto in QEMU for the test programs (see vm.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/socket.h>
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
    /* Ditto's shell on the console, whatever root's login shell is (the
       commands below are sh's): ditto.shell, user/sbin/init.c */
    argv_add(&a, o->append ? o->append : "console=ttyS0 ditto.shell=/usr/lib/ditto/bin/dsh");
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
            /* no NUL bytes: the text is handled as a C string */
            size_t k = 0;
            for (size_t i = 0, len = at - vm->seen.data - vm->pos; i < len; i++)
                if (out[i]) out[k++] = out[i];
            out[k] = 0;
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

int run_prog(char *const argv[], struct buf *out, int err)
{
    int p[2];
    if (out && pipe(p)) die_errno("pipe");
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        if (out) {
            dup2(p[1], 1);
            if (err == ERR_MERGE) dup2(p[1], 2);
            close(p[0]), close(p[1]);
        }
        if (err == ERR_NULL) {
            int null = open("/dev/null", O_WRONLY);
            if (null >= 0) dup2(null, 2);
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

const char *src_dir(void) { return env_or("DITTO_SRC", "."); }

/* ---- a small HTTP server ---- */

struct http_conn {
    int fd;
    const char *dir;
};

static int hexdig(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void send_all(int fd, const void *p, size_t n)
{
    const char *b = p;
    while (n) {
        ssize_t w = send(fd, b, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return;
        }
        b += w, n -= w;
    }
}

static void *http_conn(void *arg)
{
    struct http_conn *c = arg;
    char req[8192];
    size_t got = 0;
    while (got < sizeof req - 1) {
        ssize_t n = recv(c->fd, req + got, sizeof req - 1 - got, 0);
        if (n <= 0) break;
        got += n;
        req[got] = 0;
        if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) break;
    }
    req[got] = 0;
    char method[16] = "", target[4096] = "";
    if (sscanf(req, "%15s %4095s", method, target) != 2) goto out;
    bool head = !strcmp(method, "HEAD");
    /* the path: no query, %XX decoded, without "." and empty parts */
    char *q = strpbrk(target, "?#");
    if (q) *q = 0;
    struct buf path = {0};
    buf_adds(&path, c->dir);
    bool bad = false;
    char *save;
    for (char *part = strtok_r(target, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        struct buf dec = {0};
        buf_reserve(&dec, 0);
        for (char *p = part; *p; p++) {
            if (*p == '%' && hexdig(p[1]) >= 0 && hexdig(p[2]) >= 0) {
                buf_addc(&dec, hexdig(p[1]) << 4 | hexdig(p[2]));
                p += 2;
            } else {
                buf_addc(&dec, *p);
            }
        }
        if (!strcmp((char *)dec.data, ".") || !dec.len) {
        } else if (!strcmp((char *)dec.data, "..") || strchr((char *)dec.data, '/')) {
            bad = true;
        } else {
            buf_addc(&path, '/');
            buf_adds(&path, (char *)dec.data);
        }
        buf_free(&dec);
    }
    size_t len = 0;
    struct stat st;
    uint8_t *data = NULL;
    if (!bad && (!strcmp(method, "GET") || head) && stat((char *)path.data, &st) == 0 && S_ISREG(st.st_mode))
        data = try_read_file((char *)path.data, &len);
    if (data) {
        char *h = xasprintf("HTTP/1.0 200 OK\r\nServer: ditto-test\r\nContent-Type: application/octet-stream\r\n"
                            "Content-Length: %zu\r\nConnection: close\r\n\r\n", len);
        send_all(c->fd, h, strlen(h));
        if (!head) send_all(c->fd, data, len);
        free(h);
        free(data);
    } else {
        static const char nf[] = "HTTP/1.0 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 10\r\n"
                                 "Connection: close\r\n\r\nnot found\n";
        send_all(c->fd, nf, head ? strlen(nf) - 10 : strlen(nf));
    }
    buf_free(&path);
out:
    shutdown(c->fd, SHUT_WR);
    close(c->fd);
    free(c);
    return NULL;
}

struct http_srv {
    int fd;
    char *dir;
};

static void *http_accept(void *arg)
{
    struct http_srv *s = arg;
    for (;;) {
        int fd = accept(s->fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            return NULL;
        }
        struct http_conn *c = xmalloc(sizeof *c);
        c->fd = fd;
        c->dir = s->dir;
        pthread_t t;
        if (pthread_create(&t, NULL, http_conn, c)) {
            close(fd);
            free(c);
            continue;
        }
        pthread_detach(t);
    }
}

int http_serve_dir(const char *dir, bool all_addresses) { return http_serve_dir_port(dir, all_addresses, 0); }

int http_serve_dir_port(const char *dir, bool all_addresses, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) die_errno("socket");
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    a.sin_addr.s_addr = htonl(all_addresses ? INADDR_ANY : INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 64)) die_errno("bind");
    socklen_t al = sizeof a;
    getsockname(fd, (struct sockaddr *)&a, &al);
    struct http_srv *s = xmalloc(sizeof *s);
    s->fd = fd;
    s->dir = xstrdup(dir);
    pthread_t t;
    if (pthread_create(&t, NULL, http_accept, s)) die("pthread_create failed");
    pthread_detach(t);
    return ntohs(a.sin_port);
}

char *sha256_hex(const void *data, size_t len)
{
    char *tmp = make_temp_dir("sha256-"), *f = xasprintf("%s/data", tmp);
    write_file(f, data, len);
    char *argv[] = {"sha256sum", f, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, false) || out.len < 64) die("sha256sum failed");
    char *h = xstrndup((char *)out.data, 64);
    buf_free(&out);
    remove_tree(tmp);
    free(f), free(tmp);
    return h;
}

char *last_line(const char *s)
{
    char *c = xstrdup(s ? s : "");
    rstrip(c);
    char *nl = strrchr(c, '\n');
    char *l = nl ? nl + 1 : c;
    if (!nl)
        while (*l == ' ' || *l == '\t' || *l == '\n' || *l == '\r') l++;
    char *r = xstrdup(l);
    free(c);
    return r;
}

void print_last_lines(const char *prefix, const char *text, size_t n)
{
    char *c = xstrdup(text);
    size_t len = strlen(c);
    if (len && c[len - 1] == '\n') c[--len] = 0;
    char **lines = NULL;
    size_t nl = 0;
    for (char *line = c, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) {
            if (next[0] == '\r' && next[1] == '\n') *next++ = 0;
            *next++ = 0;
        }
        lines = xrealloc(lines, (nl + 1) * sizeof *lines);
        lines[nl++] = line;
    }
    if (len == 0) nl = 0;
    for (size_t i = nl > n ? nl - n : 0; i < nl; i++) printf("%s%s\n", prefix, lines[i]);
    free(lines);
    free(c);
}

/* ---- checks and questions ---- */

const char *check_prefix = "test";
int checks_passed, checks_failed;

void vm_check(const char *name, bool ok, const char *detail)
{
    if (ok) {
        checks_passed++;
        printf("    ok   %s.%s\n", check_prefix, name);
    } else {
        checks_failed++;
        printf("    FAIL %s.%s %s\n", check_prefix, name, detail ? detail : "");
    }
}

bool vm_prompt(struct vm *vm, double timeout) { return vm_wait_re(vm, "[#$] ", timeout, NULL); }

char *vm_ask(struct vm *vm, const char *name, const char *cmd, const char *expect, double timeout)
{
    char *line = xasprintf("echo \"<$(%s)>\"", cmd);
    vm_type(vm, line);
    free(line);
    struct vm_match m;
    char *got = vm_wait_re(vm, "\r?\n<([^\r\n]*)>\r?\n", timeout, &m) ? vm_group(vm, &m, 1) : NULL;
    bool ok = got && re_full(expect, got);
    char *r = py_repr(got), *detail = xasprintf("expected /%s/, got %s", expect, r);
    vm_check(name, ok, detail);
    free(r), free(detail);
    vm_prompt(vm, 10);
    return got;
}

void vm_cmd(struct vm *vm, const char *cmd, double timeout)
{
    vm_type(vm, cmd);
    vm_prompt(vm, timeout);
}

static char *repr_of(const char *p, size_t n, bool bytes)
{
    struct buf b = {0};
    bool dq = memchr(p, '\'', n) && !memchr(p, '"', n);
    char q = dq ? '"' : '\'';
    if (bytes) buf_addc(&b, 'b');
    buf_addc(&b, q);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = p[i];
        if (c == q || c == '\\') buf_printf(&b, "\\%c", c);
        else if (c == '\n') buf_adds(&b, "\\n");
        else if (c == '\r') buf_adds(&b, "\\r");
        else if (c == '\t') buf_adds(&b, "\\t");
        else if (c < 0x20 || c == 0x7f || (bytes && c >= 0x80)) buf_printf(&b, "\\x%02x", c);
        else buf_addc(&b, c);
    }
    buf_addc(&b, q);
    return (char *)b.data;
}

char *py_repr(const char *s) { return s ? repr_of(s, strlen(s), false) : xstrdup("None"); }

char *py_repr_bytes(const void *p, size_t n) { return repr_of(p, n, true); }

char *ere_escape(const char *s)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (; *s; s++) {
        if (strchr(".[]()*+?{}|^$\\", *s)) buf_addc(&b, '\\');
        buf_addc(&b, *s);
    }
    return (char *)b.data;
}

int http_get(int port, const char *path, double timeout, struct buf *body)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct timeval tv = {(time_t)timeout, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) {
        close(fd);
        return -1;
    }
    char *req = xasprintf("GET %s HTTP/1.1\r\nAccept-Encoding: identity\r\nHost: 127.0.0.1:%d\r\n"
                          "User-Agent: ditto-test\r\nConnection: close\r\n\r\n", path, port);
    send_all(fd, req, strlen(req));
    free(req);
    struct buf r = {0};
    char tmp[65536];
    for (;;) {
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf_add(&r, tmp, n);
    }
    close(fd);
    buf_reserve(&r, 0);
    char *end = strstr((char *)r.data, "\r\n\r\n");
    int status = -1;
    if (!end || sscanf((char *)r.data, "HTTP/%*s %d", &status) != 1) {
        buf_free(&r);
        return -1;
    }
    *end = 0;
    const uint8_t *b = (uint8_t *)end + 4, *lim = r.data + r.len;
    bool chunked = false;
    long clen = -1;
    for (char *h = (char *)r.data, *next; h; h = next) {
        next = strstr(h, "\r\n");
        if (next) *next = 0, next += 2;
        if (!strncasecmp(h, "transfer-encoding:", 18) && strcasestr(h, "chunked")) chunked = true;
        if (!strncasecmp(h, "content-length:", 15)) clen = atol(h + 15);
    }
    buf_reserve(body, 0);
    if (chunked) {
        while (b < lim) {
            char *e;
            long n = strtol((const char *)b, &e, 16);
            const uint8_t *data = memmem(b, lim - b, "\r\n", 2);
            if (!data || n <= 0) break;
            data += 2;
            if (data + n > lim) n = lim - data;
            buf_add(body, data, n);
            b = data + n + 2;
        }
    } else {
        size_t n = lim - b;
        if (clen >= 0 && (size_t)clen < n) n = clen;
        buf_add(body, b, n);
    }
    buf_free(&r);
    return status;
}

int run_prog2(char *const argv[], struct buf *out, struct buf *err)
{
    int po[2], pe[2];
    if (pipe(po) || pipe(pe)) die_errno("pipe");
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        dup2(po[1], 1);
        dup2(pe[1], 2);
        close(po[0]), close(po[1]), close(pe[0]), close(pe[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(po[1]);
    close(pe[1]);
    buf_reserve(out, 0);
    buf_reserve(err, 0);
    struct pollfd p[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
    int open_fds = 2;
    while (open_fds) {
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (p[i].fd < 0 || !(p[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char tmp[65536];
            ssize_t n = read(p[i].fd, tmp, sizeof tmp);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                close(p[i].fd);
                p[i].fd = -1;
                open_fds--;
                continue;
            }
            buf_add(i ? err : out, tmp, n);
        }
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(st) && WEXITSTATUS(st) != 127 ? WEXITSTATUS(st) : -1;
}

uint32_t crc32_ieee(const void *data, size_t n)
{
    static uint32_t t[256];
    if (!t[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
            t[i] = c;
        }
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---- files of the game tests ---- */

int run_in_dir(const char *dir, char *const argv[], struct buf *out, struct buf *err)
{
    char *here = getcwd(NULL, 0);
    if (!here) die_errno("getcwd");
    if (chdir(dir)) die_errno("%s", dir);
    int st = run_prog2(argv, out, err);
    if (chdir(here)) die_errno("%s", here);
    free(here);
    return st;
}

int dir_list(const char *dir, char ***names)
{
    DIR *d = opendir(dir);
    *names = NULL;
    if (!d) return -1;
    size_t n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) *names = xrealloc(*names, (cap = cap ? cap * 2 : 16) * sizeof **names);
        (*names)[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(*names, n, sizeof **names, cmp_strp);
    return (int)n;
}

void dir_list_free(char **names, int n)
{
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
}

static long long tree_sum;

static int add_size(const char *path, const struct stat *st, int flag, struct FTW *f)
{
    (void)path, (void)f;
    if (flag == FTW_F) tree_sum += st->st_size;
    return 0;
}

long long tree_bytes(const char *dir)
{
    tree_sum = 0;
    nftw(dir, add_size, 16, 0);
    return tree_sum;
}

void tree_copy(const char *src, const char *dst)
{
    char *argv[] = {"cp", "-R", (char *)src, (char *)dst, NULL};
    if (run_prog(argv, NULL, 0)) die("cp -R %s %s failed", src, dst);
}

void dirs_make(const char *path)
{
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(p, 0755) && errno != EEXIST) die_errno("%s", p);
        *s = '/';
    }
    if (mkdir(p, 0755) && errno != EEXIST) die_errno("%s", p);
    free(p);
}

void ext4_from_dir(const char *img, const char *label, const char *dir, long long mb)
{
    char size[32];
    snprintf(size, sizeof size, "%lldM", mb);
    char *argv[] = {"mke2fs", "-q", "-t", "ext4", "-L", (char *)label, "-d", (char *)dir, (char *)img, size, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, ERR_KEEP)) die("mke2fs of %s failed", img);
    buf_free(&out);
}

char *latin1_to_utf8(const uint8_t *p, size_t n)
{
    char *s = xmalloc(2 * n + 1), *o = s;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < 0x80) {
            *o++ = p[i];
        } else {
            *o++ = 0xc0 | p[i] >> 6;
            *o++ = 0x80 | (p[i] & 0x3f);
        }
    }
    *o = 0;
    return s;
}

char *latin1_file(const char *path)
{
    size_t n;
    uint8_t *d = try_read_file(path, &n);
    if (!d) return xstrdup("");
    char *s = latin1_to_utf8(d, n);
    free(d);
    return s;
}
