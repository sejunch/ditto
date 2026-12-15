/*
 * exec.c: running syntax trees.
 *
 * Simple commands are expanded first, then looked up in this order:
 * special builtins, functions, builtins, then $PATH.  Anything that runs
 * in another process (an external command, a pipeline, a subshell, a
 * background list) is started as a job; with job control on (set -m,
 * the default when interactive) a job gets its own process group and the
 * terminal while it runs in the foreground.
 *
 * When EV_EXIT says nothing else will run in this process afterwards, an
 * external command is exec'd in place instead of forking again: a
 * pipeline's child execs the command directly.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sh.h"

enum skip skip_kind;
int skip_count;
int loop_depth;
int func_depth;
int cmdsub_count;

/* ---- forking ---- */

pid_t fork_child(bool job)
{
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        sh_error("fork: %s", errno_text(errno));
        return -1;
    }
    if (pid == 0) {
        sh.in_subshell = true;
        sh.interactive = false;
        signals_child();
        jobs_forget_all();
        if (!job) sh.opt_monitor = false;
    }
    return pid;
}

/* ---- redirections ---- */

struct saved_fds {
    int n;
    struct { int fd, saved; } v[16];
};

static void save_fd(struct saved_fds *s, int fd)
{
    if (!s) return;
    for (int i = 0; i < s->n; i++)
        if (s->v[i].fd == fd) return;
    if (s->n == (int)(sizeof s->v / sizeof s->v[0])) return;
    int saved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    s->v[s->n].fd = fd;
    s->v[s->n].saved = saved;     /* -1: fd was closed */
    s->n++;
}

void redir_restore(struct saved_fds *s)
{
    if (!s) return;
    fflush(stdout);
    fflush(stderr);
    for (int i = s->n - 1; i >= 0; i--) {
        if (s->v[i].saved >= 0) {
            dup2(s->v[i].saved, s->v[i].fd);
            close(s->v[i].saved);
        } else {
            close(s->v[i].fd);
        }
    }
    free(s);
}

static int here_fd(const char *text)
{
    size_t n = strlen(text);
    if (n <= 60000) {
        int p[2];
        if (pipe(p) < 0) return -1;
        size_t off = 0;
        while (off < n) {
            ssize_t w = write(p[1], text + off, n - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) break;
            off += (size_t)w;
        }
        close(p[1]);
        return p[0];
    }
    char tmpl[] = "/tmp/dsh-here.XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    unlink(tmpl);
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, text + off, n - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    lseek(fd, 0, SEEK_SET);
    return fd;
}

struct saved_fds *redir_apply(struct redir *r, bool save, bool *ok)
{
    struct saved_fds *s = save ? xzalloc(sizeof *s) : NULL;
    *ok = true;
    fflush(stdout);
    fflush(stderr);
    for (; r; r = r->next) {
        int fd = -1;
        char *target = NULL;
        if (r->kind == R_HERE) {
            char *body = expand_heredoc(r->here ? r->here : "", r->here_quoted);
            if (!body) { *ok = false; break; }
            fd = here_fd(body);
            free(body);
        } else {
            target = expand_one(r->word, X_TILDE);
            if (!target) { *ok = false; break; }
        }
        switch (r->kind) {
        case R_IN:
            fd = open(target, O_RDONLY);
            break;
        case R_OUT:
            if (sh.opt_noclobber) {
                struct stat st;
                if (stat(target, &st) == 0 && S_ISREG(st.st_mode)) {
                    sh_error(TR("%s: 이미 있는 파일은 덮어쓰지 않습니다 (set -C)",
                                "%s: cannot overwrite existing file (set -C)"), target);
                    free(target);
                    *ok = false;
                    goto out;
                }
            }
            fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            break;
        case R_CLOBBER:
            fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            break;
        case R_APPEND:
            fd = open(target, O_WRONLY | O_CREAT | O_APPEND, 0666);
            break;
        case R_RDWR:
            fd = open(target, O_RDWR | O_CREAT, 0666);
            break;
        case R_HERESTR: {
            struct str b = { 0 };
            str_printf(&b, "%s\n", target);
            fd = here_fd(str_cstr(&b));
            str_free(&b);
            break;
        }
        case R_DUPIN:
        case R_DUPOUT: {
            if (strcmp(target, "-") == 0) {
                save_fd(s, r->fd);
                close(r->fd);
                free(target);
                continue;
            }
            char *end;
            long src = strtol(target, &end, 10);
            if (*end || end == target || src < 0) {
                sh_error(TR("%s: 잘못된 파일 번호입니다", "%s: bad file descriptor"), target);
                free(target);
                *ok = false;
                goto out;
            }
            if (fcntl((int)src, F_GETFD) < 0) {
                sh_error(TR("%ld: 열려 있지 않은 파일 번호입니다", "%ld: bad file descriptor"), src);
                free(target);
                *ok = false;
                goto out;
            }
            if (src != r->fd) {
                save_fd(s, r->fd);
                dup2((int)src, r->fd);
            }
            free(target);
            continue;
        }
        case R_HERE:
            break;
        }
        if (fd < 0) {
            if (target) sh_error("%s: %s", target, errno_text(errno));
            else sh_error("here-document: %s", errno_text(errno));
            free(target);
            *ok = false;
            goto out;
        }
        free(target);
        if (fd != r->fd) {
            save_fd(s, r->fd);
            dup2(fd, r->fd);
            close(fd);
        } else {
            save_fd(s, r->fd);   /* keeps nothing open; restore closes it */
        }
    }
out:
    if (!*ok && s) {
        redir_restore(s);
        return NULL;
    }
    return s;
}

/* ---- functions ---- */

struct func {
    struct func *next;
    char *name;
    struct node *def;
};

static struct func *funcs;

struct node *func_get(const char *name)
{
    for (struct func *f = funcs; f; f = f->next)
        if (strcmp(f->name, name) == 0) return f->def;
    return NULL;
}

void func_set(const char *name, struct node *def)
{
    arena_get(def->arena);
    for (struct func *f = funcs; f; f = f->next) {
        if (strcmp(f->name, name) == 0) {
            arena_put(f->def->arena);
            f->def = def;
            return;
        }
    }
    struct func *f = xzalloc(sizeof *f);
    f->name = xstrdup(name);
    f->def = def;
    f->next = funcs;
    funcs = f;
}

bool func_unset(const char *name)
{
    for (struct func **p = &funcs; *p; p = &(*p)->next) {
        if (strcmp((*p)->name, name) == 0) {
            struct func *f = *p;
            *p = f->next;
            arena_put(f->def->arena);
            free(f->name);
            free(f);
            return true;
        }
    }
    return false;
}

void func_list(void)
{
    for (struct func *f = funcs; f; f = f->next) printf("%s() { ... }\n", f->name);
}

/* ---- PATH ---- */

char *find_in_path(const char *name)
{
    if (strchr(name, '/')) return xstrdup(name);
    const char *path = var_get("PATH");
    if (!path) path = "/bin:/sbin:/usr/bin:/usr/sbin";
    const char *p = path;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        struct str b = { 0 };
        if (len == 0) str_puts(&b, ".");
        else str_putn(&b, p, len);
        str_printf(&b, "/%s", name);
        struct stat st;
        if (stat(str_cstr(&b), &st) == 0 && S_ISREG(st.st_mode) && access(b.s, X_OK) == 0)
            return str_take(&b);
        str_free(&b);
        if (!colon) break;
        p = colon + 1;
    }
    return NULL;
}

/* ---- running things in a child ---- */

void sh_exit(int status)
{
    trap_exit();        /* a subshell runs an EXIT trap it set itself */
    if (!sh.in_subshell && sh.interactive) history_save();
    fflush(stdout);
    fflush(stderr);
    exit(status & 0xff);
}

static void exec_external(char **argv, char **assigns, int nassigns) __attribute__((noreturn));
static void exec_external(char **argv, char **assigns, int nassigns)
{
    for (int i = 0; i < nassigns; i++) var_assign(assigns[i], V_EXPORT);
    char *path = find_in_path(argv[0]);
    if (!path) {
        sh_error(TR("%s: 명령을 찾을 수 없습니다", "%s: command not found"), argv[0]);
        fflush(stderr);
        _exit(127);
    }
    char **env = var_environ();
    fflush(stdout);
    execve(path, argv, env);
    int e = errno;
    if (e == ENOEXEC) {
        /* a script with no #! line: run it with the shell */
        int n = 0;
        while (argv[n]) n++;
        char **nv = xmalloc((size_t)(n + 2) * sizeof *nv);
        nv[0] = (char *)"sh";
        nv[1] = path;
        for (int i = 1; i <= n; i++) nv[i + 1] = argv[i];
        execve("/bin/sh", nv, env);
    }
    struct stat st;
    if (e == EACCES && stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        sh_error(TR("%s: 디렉터리입니다", "%s: is a directory"), argv[0]);
    else
        sh_error("%s: %s", argv[0], errno_text(e));
    fflush(stderr);
    _exit(e == ENOENT ? 127 : 126);
}

/* Give the terminal to a job's process group.  Parent and child both do
 * it, so whichever runs first wins the race with the program reading
 * the terminal.  The child has already reset SIGTTOU to the default, and
 * tcsetpgrp from a background group would stop it: hold SIGTTOU off. */
static void take_terminal(pid_t pgid)
{
    if (sh.tty_fd < 0) return;
    struct sigaction ign = { .sa_handler = SIG_IGN }, old;
    sigaction(SIGTTOU, &ign, &old);
    tcsetpgrp(sh.tty_fd, pgid);
    sigaction(SIGTTOU, &old, NULL);
}

/* Fork a job running fn(arg); wait for it unless it is in the background. */
typedef void (*child_fn)(void *arg);

static int run_job(const char *text, bool background, child_fn fn, void *arg)
{
    struct job *j = job_new(text, background);
    pid_t pid = fork_child(true);
    if (pid < 0) return 2;
    if (pid == 0) {
        if (sh.opt_monitor) {
            setpgid(0, 0);
            if (!background) take_terminal(getpid());
        } else if (background) {
            int fd = open("/dev/null", O_RDONLY);
            if (fd >= 0 && fd != 0) { dup2(fd, 0); close(fd); }
        }
        sh.opt_monitor = false;
        fn(arg);
        sh_exit(sh.status);
    }
    if (sh.opt_monitor) {
        setpgid(pid, pid);
        if (!background) take_terminal(pid);
    }
    job_add_proc(j, pid);
    if (background) {
        sh.last_bg = pid;
        job_background(j);
        return 0;
    }
    return job_wait_fg(j);
}

struct ext_args {
    char **argv;
    char **assigns;
    int nassigns;
    struct redir *redirs;
};

static void ext_child(void *p)
{
    struct ext_args *a = p;
    bool ok;
    redir_apply(a->redirs, false, &ok);
    if (!ok) _exit(1);
    exec_external(a->argv, a->assigns, a->nassigns);
}

struct node_args {
    struct node *n;
};

static void node_child(void *p)
{
    struct node_args *a = p;
    sh_exit(exec_node(a->n, EV_EXIT));
}

/* ---- simple commands ---- */

static void xtrace(char **assigns, int na, char **argv, int argc)
{
    const char *ps4 = var_get("PS4");
    struct str b = { 0 };
    str_puts(&b, ps4 ? ps4 : "+ ");
    for (int i = 0; i < na; i++) str_printf(&b, "%s%s", i ? " " : "", assigns[i]);
    for (int i = 0; i < argc; i++) str_printf(&b, "%s%s", i || na ? " " : "", argv[i]);
    str_putc(&b, '\n');
    fflush(stdout);
    write(2, b.s, b.len);
    str_free(&b);
}

struct saved_assign {
    char *name;
    char *value;
    int flags;
    bool existed;
};

static int call_function(struct node *def, int argc, char **argv, int flags)
{
    struct params saved = params;
    params.v = NULL;
    params.n = 0;
    params_set(argv + 1, argc - 1);
    var_scope_push();
    func_depth++;
    int saved_loop = loop_depth;
    loop_depth = 0;
    arena_get(def->arena);
    int st = exec_node(def->a, flags & ~EV_EXIT);
    arena_put(def->arena);
    loop_depth = saved_loop;
    func_depth--;
    if (skip_kind == SKIP_RETURN) {
        skip_kind = SKIP_NONE;
        st = sh.status;
    }
    var_scope_pop();
    params_free(&params);
    params = saved;
    return st;
}

static int exec_simple(struct node *n, int flags)
{
    sh.line = n->line;
    int cmdsub_before = cmdsub_count;
    struct strv argv = { 0 };
    if (!expand_words(n->words, n->nwords, &argv)) {
        strv_free(&argv);
        return 1;
    }
    struct strv assigns = { 0 };
    for (int i = 0; i < n->nassigns; i++) {
        const char *eq = strchr(n->assigns[i], '=');
        char *v = expand_one(eq + 1, X_ASSIGN | X_TILDE);
        if (!v) {
            strv_free(&argv);
            strv_free(&assigns);
            return 1;
        }
        struct str b = { 0 };
        str_putn(&b, n->assigns[i], (size_t)(eq - n->assigns[i]) + 1);
        str_puts(&b, v);
        free(v);
        strv_push(&assigns, str_take(&b));
    }
    if (sh.opt_xtrace) xtrace(assigns.v, assigns.n, argv.v, argv.n);

    int st = 0;
    if (argv.n == 0) {
        bool ok = true;
        for (int i = 0; i < assigns.n && ok; i++) ok = var_assign(assigns.v[i], 0);
        struct saved_fds *s = redir_apply(n->redirs, true, &ok);
        redir_restore(s);
        st = !ok ? 1 : (cmdsub_count != cmdsub_before ? sh.status : 0);
        goto done;
    }

    const char *name = argv.v[0];
    const struct builtin *b = strchr(name, '/') ? NULL : builtin_find(name);
    struct node *fn = (!b || !b->special) && !strchr(name, '/') ? func_get(name) : NULL;

    if (b && b->special && strcmp(name, "exec") == 0 && argv.n == 1) {
        bool ok = true;
        for (int i = 0; i < assigns.n; i++) var_assign(assigns.v[i], 0);
        redir_apply(n->redirs, false, &ok);
        st = ok ? 0 : 1;
        goto done;
    }

    if ((b && b->special) || fn || b) {
        /* Runs in this shell.  Assignments before a special builtin stay;
         * before anything else they last for the command only. */
        bool keep = b && b->special && !fn;
        struct saved_assign *sv = NULL;
        if (!keep && assigns.n) {
            sv = xzalloc((size_t)assigns.n * sizeof *sv);
            for (int i = 0; i < assigns.n; i++) {
                const char *eq = strchr(assigns.v[i], '=');
                sv[i].name = xstrndup(assigns.v[i], (size_t)(eq - assigns.v[i]));
                const char *old = var_get(sv[i].name);
                sv[i].existed = old != NULL || var_flags(sv[i].name);
                sv[i].value = old ? xstrdup(old) : NULL;
                sv[i].flags = var_flags(sv[i].name);
            }
        }
        bool ok = true;
        for (int i = 0; i < assigns.n && ok; i++) ok = var_assign(assigns.v[i], keep ? 0 : V_EXPORT);
        struct saved_fds *s = ok ? redir_apply(n->redirs, true, &ok) : NULL;
        if (!ok) {
            st = 1;
            if (b && b->special && !sh.interactive) sh_exit(1);
        } else if (fn) {
            st = call_function(fn, argv.n, argv.v, flags);
        } else {
            st = builtin_run(b, argv.n, argv.v);
            fflush(stdout);
            fflush(stderr);
        }
        redir_restore(s);
        if (sv) {
            for (int i = 0; i < assigns.n; i++) {
                if (sv[i].existed) {
                    var_unset(sv[i].name);
                    var_set(sv[i].name, sv[i].value, sv[i].flags);
                } else {
                    var_unset(sv[i].name);
                }
                free(sv[i].name);
                free(sv[i].value);
            }
            free(sv);
        }
        goto done;
    }

    /* an external command */
    struct ext_args ea = { argv.v, assigns.v, assigns.n, n->redirs };
    if (flags & EV_EXIT) {
        ext_child(&ea);
    }
    struct str text = { 0 };
    for (int i = 0; i < argv.n; i++) str_printf(&text, "%s%s", i ? " " : "", argv.v[i]);
    st = run_job(str_cstr(&text), false, ext_child, &ea);
    str_free(&text);

done:
    strv_free(&argv);
    strv_free(&assigns);
    return st;
}

/* ---- pipelines ---- */

static int exec_pipe(struct node *n, int flags, bool background)
{
    struct job *j = job_new(n->text ? n->text : "", background);
    int in_fd = -1;
    pid_t pgid = 0, last = 0;
    for (int i = 0; i < n->nkids; i++) {
        int p[2] = { -1, -1 };
        if (i < n->nkids - 1 && pipe(p) < 0) {
            sh_error("pipe: %s", errno_text(errno));
            break;
        }
        pid_t pid = fork_child(true);
        if (pid < 0) break;
        if (pid == 0) {
            if (sh.opt_monitor) {
                setpgid(0, pgid);
                if (!background) take_terminal(pgid ? pgid : getpid());
            } else if (background && i == 0) {
                int fd = open("/dev/null", O_RDONLY);
                if (fd >= 0 && fd != 0) { dup2(fd, 0); close(fd); }
            }
            sh.opt_monitor = false;
            if (in_fd >= 0) { dup2(in_fd, 0); close(in_fd); }
            if (p[1] >= 0) { dup2(p[1], 1); close(p[1]); close(p[0]); }
            sh_exit(exec_node(n->kids[i], EV_EXIT));
        }
        if (!pgid) pgid = pid;
        if (sh.opt_monitor) {
            setpgid(pid, pgid);
            if (!background) take_terminal(pgid);
        }
        job_add_proc(j, pid);
        last = pid;
        if (in_fd >= 0) close(in_fd);
        if (p[1] >= 0) close(p[1]);
        in_fd = p[0];
    }
    if (in_fd >= 0) close(in_fd);
    (void)flags;
    if (background) {
        sh.last_bg = last;
        job_background(j);
        return 0;
    }
    int st = job_wait_fg(j);
    return n->bang ? !st : st;
}

/* ---- the evaluator ---- */

static bool loop_skip(void)
{
    /* After a loop body: true if the loop should stop. */
    if (skip_kind == SKIP_BREAK) {
        if (--skip_count <= 0) skip_kind = SKIP_NONE;
        return true;
    }
    if (skip_kind == SKIP_CONTINUE) {
        if (--skip_count <= 0) {
            skip_kind = SKIP_NONE;
            return false;
        }
        return true;
    }
    return skip_kind == SKIP_RETURN;
}

static int exec_case(struct node *n, int flags)
{
    char *subject = expand_one(n->subject, X_TILDE);
    if (!subject) return 1;
    int st = 0;
    bool running = false;
    for (struct case_item *it = n->items; it; it = it->next) {
        if (!running) {
            for (int i = 0; i < it->npats && !running; i++) {
                char *pat = expand_one(it->pats[i], X_PATTERN | X_TILDE);
                if (pat && fnmatch(pat, subject, 0) == 0) running = true;
                free(pat);
            }
        }
        if (running) {
            st = it->body ? exec_node(it->body, flags) : 0;
            if (!it->fallthrough || skip_kind) break;
        }
    }
    free(subject);
    return st;
}

static int exec_for(struct node *n, int flags)
{
    struct strv items = { 0 };
    if (n->list) {
        if (!expand_words(n->list, n->nlist, &items)) {
            strv_free(&items);
            return 1;
        }
    } else {
        for (int i = 0; i < params.n; i++) strv_push(&items, xstrdup(params.v[i]));
    }
    int st = 0;
    loop_depth++;
    for (int i = 0; i < items.n; i++) {
        if (!var_set(n->name, items.v[i], 0)) { st = 1; break; }
        st = exec_node(n->b, flags & ~EV_EXIT);
        if (loop_skip()) break;
    }
    loop_depth--;
    strv_free(&items);
    return st;
}

static int exec_loop(struct node *n, int flags)
{
    int st = 0;
    loop_depth++;
    for (;;) {
        int c = exec_node(n->a, (flags & ~EV_EXIT) | EV_TESTED);
        if (skip_kind) {
            if (loop_skip()) break;
            continue;
        }
        if (n->kind == N_WHILE ? c != 0 : c == 0) break;
        st = exec_node(n->b, flags & ~EV_EXIT);
        if (loop_skip()) break;
    }
    loop_depth--;
    return st;
}

int exec_node(struct node *n, int flags)
{
    if (!n) return 0;
    if (sh.opt_noexec && sh.interactive == false && n->kind != N_LIST) return 0;
    int st = 0;
    struct saved_fds *saved = NULL;
    bool redirs_here = n->redirs && n->kind != N_SIMPLE && n->kind != N_SUBSHELL && n->kind != N_FUNC;
    if (redirs_here) {
        bool ok;
        saved = redir_apply(n->redirs, true, &ok);
        if (!ok) {
            sh.status = 1;
            return 1;
        }
    }

    switch (n->kind) {
    case N_SIMPLE:
        st = exec_simple(n, flags);
        break;
    case N_PIPE:
        st = exec_pipe(n, flags, false);
        break;
    case N_AND:
    case N_OR: {
        st = exec_node(n->a, (flags & ~EV_EXIT) | EV_TESTED);
        if (skip_kind) break;
        if ((n->kind == N_AND) == (st == 0)) {
            sh.status = st;
            st = exec_node(n->b, flags);
        }
        break;
    }
    case N_LIST:
        for (int i = 0; i < n->nkids; i++) {
            struct node *k = n->kids[i];
            bool last = i == n->nkids - 1;
            if (n->async[i]) {
                if (k->kind == N_PIPE) {
                    st = exec_pipe(k, 0, true);
                } else {
                    struct node_args na = { k };
                    st = run_job(k->text ? k->text : "", true, node_child, &na);
                }
            } else {
                st = exec_node(k, last ? flags : flags & ~EV_EXIT);
            }
            sh.status = st;
            if (any_pending) traps_run();
            if (skip_kind) break;
        }
        break;
    case N_SUBSHELL:
        if (flags & EV_EXIT) {
            bool ok;
            redir_apply(n->redirs, false, &ok);
            if (!ok) sh_exit(1);
            sh_exit(exec_node(n->a, EV_EXIT));
        } else {
            struct node_args na = { n };
            /* the child takes the EV_EXIT path above */
            st = run_job(n->text ? n->text : "( ... )", false, node_child, &na);
        }
        break;
    case N_GROUP:
        st = exec_node(n->a, flags);
        break;
    case N_IF:
        if (exec_node(n->a, (flags & ~EV_EXIT) | EV_TESTED) == 0 && !skip_kind)
            st = exec_node(n->b, flags);
        else if (!skip_kind)
            st = n->c ? exec_node(n->c, flags) : 0;
        break;
    case N_WHILE:
    case N_UNTIL:
        st = exec_loop(n, flags);
        break;
    case N_FOR:
        st = exec_for(n, flags);
        break;
    case N_CASE:
        st = exec_case(n, flags);
        break;
    case N_FUNC:
        func_set(n->name, n);
        st = 0;
        break;
    }

    if (saved) redir_restore(saved);
    sh.status = st;
    if (any_pending) traps_run();
    if (sh.opt_errexit && st != 0 && !(flags & EV_TESTED) && !skip_kind &&
        (n->kind == N_SIMPLE || n->kind == N_PIPE || n->kind == N_SUBSHELL) && !(n->kind == N_PIPE && n->bang))
        sh_exit(st);
    if (flags & EV_EXIT) sh_exit(st);
    return st;
}

/* ---- reading and running input ---- */

int exec_input(void)
{
    int st = 0;
    for (;;) {
        struct input *in = input_current();
        if (in && in->interactive) jobs_notify();
        struct arena *a;
        bool err, eof;
        struct node *n = parse_command(&a, &err, &eof);
        if (eof) break;
        if (err) {
            sh.status = 2;
            if (!in || !in->interactive) {
                if (in && in->fd >= 0) sh_exit(2);
                st = 2;
                break;
            }
            continue;
        }
        if (!n) continue;
        if (in && in->interactive && cmd_text.len) history_add(cmd_text.s);
        if (sh.opt_verbose) {
            fputs(cmd_text.s ? cmd_text.s : "", stderr);
        }
        st = sh.opt_noexec ? 0 : exec_node(n, 0);
        sh.status = st;
        arena_put(a);
        if (skip_kind) break;   /* break/continue/return leave eval and `.` */
    }
    return st;
}

int exec_string(const char *s, const char *name)
{
    /* the parser's command text belongs to the outer command; keep it */
    struct str saved = cmd_text;
    memset(&cmd_text, 0, sizeof cmd_text);
    input_push_string(s, name);
    int st = exec_input();
    input_pop();
    str_free(&cmd_text);
    cmd_text = saved;
    return st;
}
