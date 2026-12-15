/*
 * sh.h: dsh, the Ditto shell.
 *
 * dsh is a POSIX shell with job control, a line editor that knows Hangul
 * takes two columns, and Korean messages and help by default.  It is
 * organised the way the shell works:
 *
 *   input.c    where characters come from (a string, a file, the editor)
 *   parse.c    tokens and the syntax tree
 *   expand.c   words to fields: $x, $(...), $((...)), splitting, globs
 *   arith.c    $(( ... )) arithmetic
 *   exec.c     running trees: commands, pipelines, redirections
 *   jobs.c     process groups, the job table, fg/bg/wait
 *   var.c      variables, positional parameters, function scopes
 *   builtin.c  cd, read, set, trap, ... and help (도움말)
 *   edit.c     the interactive line editor and history
 *   msg.c      messages in Korean (default) or English
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DSH_H
#define DSH_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../lib/deck.h"

/* ---- memory and strings ---- */

void *xmalloc(size_t n);
void *xzalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

struct str {
    char *s;
    size_t len, cap;
};

void str_putc(struct str *b, char c);
void str_putn(struct str *b, const char *s, size_t n);
void str_puts(struct str *b, const char *s);
void str_printf(struct str *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const char *str_cstr(struct str *b);    /* NUL-terminated, still owned by b */
char *str_take(struct str *b);          /* caller owns; b is reset */
void str_free(struct str *b);

/* A growable vector of strings, NULL-terminated. */
struct strv {
    char **v;
    int n, cap;
};

void strv_push(struct strv *a, char *s);
void strv_free(struct strv *a);

/* An arena: every node of one parsed command lives in one.  Functions
 * keep their arena alive with a reference. */
struct arena;
struct arena *arena_new(void);
void *arena_alloc(struct arena *a, size_t n);
char *arena_strdup(struct arena *a, const char *s);
void arena_get(struct arena *a);
void arena_put(struct arena *a);

/* ---- messages (msg.c) ---- */

bool lang_korean(void);
/* Pick the Korean or English text for the user's language. */
#define TR(ko, en) (lang_korean() ? (ko) : (en))

void sh_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void sh_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *sig_name(int sig);      /* "INT" */
int sig_number(const char *name);   /* "INT", "SIGINT", "2" -> 2; -1 if unknown */
const char *sig_describe(int sig);  /* "인터럽트" / "Interrupt" */
const char *errno_text(int e);      /* strerror in the user's language */

/* ---- input (input.c) ---- */

struct input {
    struct input *prev;         /* the input this one interrupted (`.`) */
    const char *buf;            /* the current chunk */
    size_t len, pos;
    char *own;                  /* buf, when we own it */
    int fd;                     /* -1 for a string */
    bool interactive;           /* read lines through the editor */
    bool eof;
    int line;
    const char *name;           /* for messages: script name or "-c" */
};

void input_push_string(const char *s, const char *name);
void input_push_fd(int fd, const char *name, bool interactive);
void input_pop(void);
struct input *input_current(void);

int in_peek(void);
int in_next(void);
int in_peek2(void);             /* the character after in_peek() */

/* The text of the command being parsed, for job names and history. */
extern struct str cmd_text;
/* Which prompt the next line read from the editor shows: 1 or 2. */
extern int prompt_level;

/* ---- the syntax tree (parse.c) ---- */

enum redir_kind {
    R_IN,       /* <  */
    R_OUT,      /* >  */
    R_CLOBBER,  /* >| */
    R_APPEND,   /* >> */
    R_RDWR,     /* <> */
    R_DUPIN,    /* <& */
    R_DUPOUT,   /* >& */
    R_HERE,     /* << and <<- */
    R_HERESTR,  /* <<< */
};

struct redir {
    struct redir *next;
    enum redir_kind kind;
    int fd;
    char *word;             /* raw target, or the here-document's delimiter */
    char *here;             /* here-document body */
    bool here_quoted;       /* delimiter was quoted: no expansion in the body */
    bool strip_tabs;        /* <<- */
};

enum node_kind {
    N_SIMPLE,
    N_PIPE,
    N_AND,
    N_OR,
    N_LIST,
    N_SUBSHELL,
    N_GROUP,
    N_IF,
    N_WHILE,
    N_UNTIL,
    N_FOR,
    N_CASE,
    N_FUNC,
};

struct case_item {
    struct case_item *next;
    char **pats;
    int npats;
    struct node *body;
    bool fallthrough;       /* ;& */
};

struct node {
    enum node_kind kind;
    int line;
    struct redir *redirs;
    char *text;             /* source text, for job names (pipelines, lists) */

    /* N_SIMPLE */
    char **assigns;
    int nassigns;
    char **words;
    int nwords;

    /* N_PIPE (kids are the commands), N_LIST (kids with async flags) */
    struct node **kids;
    bool *async;
    int nkids;
    bool bang;

    /* N_AND, N_OR: a, b.  N_IF: a cond, b then, c else.  N_WHILE/UNTIL:
     * a cond, b body.  N_SUBSHELL/GROUP/FUNC: a body.  N_FOR: b body. */
    struct node *a, *b, *c;

    char *name;             /* N_FOR variable, N_FUNC name */
    char **list;            /* N_FOR words; NULL means "$@" */
    int nlist;
    char *subject;          /* N_CASE word */
    struct case_item *items;

    struct arena *arena;    /* N_FUNC: keeps the body alive */
};

/* Parse one complete command from the current input.  Returns NULL at end
 * of input; *err is set on a syntax error (the rest of the line is
 * dropped).  *arena receives the arena holding the tree. */
struct node *parse_command(struct arena **arena, bool *err, bool *eof);
/* Finding the ')' that closes "$(", with case patterns inside. */
struct paren_track {
    int cases[16];
    int ncase;
    char kw[8];
    int kwlen;
    bool word_start, pat_start;
};
void ptrack_init(struct paren_track *t);
/* Feed one unquoted character; returns the change in depth.  Sets
 * *eat_next when c and next form ";;" or ";&". */
int ptrack_feed(struct paren_track *t, int c, int next, bool *eat_next);

bool is_name(const char *s, size_t n);
bool valid_name(const char *s);

/* ---- variables (var.c) ---- */

enum {
    V_EXPORT = 1,
    V_READONLY = 2,
};

void var_init(char **envp);
const char *var_get(const char *name);
bool var_set(const char *name, const char *value, int flags);  /* false if readonly */
bool var_unset(const char *name);
int var_flags(const char *name);
void var_flag(const char *name, int flags);
char **var_environ(void);           /* a fresh envp for execve */
void var_list(int flags_mask, bool as_export);
bool var_local(const char *name);   /* inside a function: make it local */
void var_scope_push(void);
void var_scope_pop(void);
int var_scope_depth(void);
bool var_assign(const char *word, int flags);  /* "NAME=value" (already expanded) */

/* The positional parameters $1... */
struct params {
    char **v;
    int n;
};
extern struct params params;
void params_set(char **v, int n);   /* copies */
void params_free(struct params *p);

/* ---- expansion (expand.c) ---- */

enum {
    X_FIELDS = 1,       /* split fields and expand globs */
    X_TILDE = 2,
    X_ASSIGN = 4,       /* tilde after = and : too */
    X_PATTERN = 8,      /* result is a pattern: quoted chars come out escaped */
    X_HEREDOC = 16,     /* only $, ` and \ are special */
    X_NOQUOTE = 32,     /* `"$@"` joins (for ${x#"$y"} and similar) */
};

/* Expand one raw word.  With X_FIELDS the result may be several fields
 * (pushed to out); without, exactly one.  Returns false on an error
 * (unset with set -u, ${x?}, bad arithmetic), after printing it. */
bool expand_word(const char *raw, int flags, struct strv *out);
char *expand_one(const char *raw, int flags);  /* NULL on error */
bool expand_words(char **raw, int n, struct strv *out);
char *expand_heredoc(const char *body, bool quoted);
char *command_subst(const char *cmd, bool *ok);

/* ---- arithmetic (arith.c) ---- */

bool arith_eval(const char *expr, long *result);

/* ---- execution (exec.c) ---- */

enum {
    EV_EXIT = 1,        /* this is the last thing the process does */
    EV_TESTED = 2,      /* a condition: set -e does not apply */
    EV_BACKGROUND = 4,  /* N_PIPE runs as a background job */
};

int exec_node(struct node *n, int flags);
int exec_string(const char *s, const char *name);  /* eval, -c, traps */
int exec_input(void);       /* parse and run until end of input */
pid_t fork_child(bool job);  /* fork; the child is set up as a subshell */
const char *prompt_string(int level);   /* PS1 (1) or PS2 (2), expanded */
char *find_in_path(const char *name);
void sh_exit(int status) __attribute__((noreturn));

/* Redirections applied for a builtin or a group, undone afterwards. */
struct saved_fds;
struct saved_fds *redir_apply(struct redir *r, bool save, bool *ok);
void redir_restore(struct saved_fds *s);

/* Loop and function control: break, continue, return. */
enum skip { SKIP_NONE, SKIP_BREAK, SKIP_CONTINUE, SKIP_RETURN };
extern enum skip skip_kind;
extern int skip_count;
extern int loop_depth;
extern int func_depth;
extern int cmdsub_count;      /* command substitutions run so far */

/* Functions. */
struct node *func_get(const char *name);
void func_set(const char *name, struct node *def);
bool func_unset(const char *name);
void func_list(void);

/* ---- the shell's state ---- */

struct shell {
    int status;             /* $? */
    pid_t pid;              /* $$ */
    pid_t last_bg;          /* $! */
    char *arg0;             /* $0 */
    bool interactive;       /* -i */
    bool login;
    /* set -o options */
    bool opt_errexit;       /* -e */
    bool opt_nounset;       /* -u */
    bool opt_xtrace;        /* -x */
    bool opt_noglob;        /* -f */
    bool opt_noclobber;     /* -C */
    bool opt_monitor;       /* -m: job control */
    bool opt_noexec;        /* -n */
    bool opt_allexport;     /* -a */
    bool opt_verbose;       /* -v */
    bool opt_pipefail;
    bool opt_notify;        /* -b */
    bool opt_ignoreeof;
    bool in_subshell;       /* a forked copy: no job control */
    int tty_fd;             /* the terminal for job control, or -1 */
    pid_t pgid;             /* the shell's process group */
    int line;               /* $LINENO */
    bool exiting;
};

extern struct shell sh;

/* ---- jobs (jobs.c) ---- */

struct job;
void jobs_init(void);
struct job *job_new(const char *text, bool background);
void job_add_proc(struct job *j, pid_t pid);
int job_wait_fg(struct job *j);         /* wait for a foreground job; its status */
void job_background(struct job *j);     /* print [n] pid when interactive */
void jobs_notify(void);                 /* report finished or stopped jobs */
void jobs_reap(bool block);
int jobs_wait_all(void);                /* `wait`: returns 128+sig if interrupted */
int jobs_wait_spec(const char *spec, bool *found);
struct job *job_find(const char *spec, bool quiet);
int job_fg(struct job *j);
int job_bg(struct job *j);
void jobs_print(bool long_fmt, bool pids_only, const char *spec);
pid_t job_pgid(struct job *j);
int job_kill(struct job *j, int sig);
int jobs_count_running(void);
void jobs_forget_all(void);             /* in a subshell: the parent's jobs are not ours */
int status_of(int wstatus);             /* wait status -> $? */

/* ---- signals and traps (in builtin.c) ---- */

extern volatile sig_atomic_t pending_sigs[NSIG];
extern volatile sig_atomic_t any_pending;
extern volatile sig_atomic_t got_sigint;
void signals_init(void);
void signals_child(void);               /* reset in a forked child */
void traps_run(void);
bool set_option_letter(char c, bool on);   /* set -x etc.; false if unknown */
void trap_exit(void);
bool trap_ignored(int sig);

/* ---- builtins (builtin.c) ---- */

typedef int (*builtin_fn)(int argc, char **argv);
struct builtin {
    const char *name;
    builtin_fn fn;
    bool special;           /* POSIX special builtin */
    const char *usage;
    const char *help_ko;
    const char *help_en;
};

const struct builtin *builtin_find(const char *name);
const struct builtin *builtin_table(int *n);
int builtin_run(const struct builtin *b, int argc, char **argv);

/* ---- line editor (edit.c) ---- */

/* Read one line with editing; NULL at end of input (^D on an empty
 * line).  The line ends in '\n'. */
char *edit_readline(const char *prompt);
void history_add(const char *line);
void history_load(void);
void history_save(void);
void history_print(int last);
int str_width(const char *s, size_t n);   /* terminal columns */

#endif
