/*
 * parse.c: tokens and the syntax tree.
 *
 * The lexer turns characters into words, operators and newlines.  A word
 * is kept as its raw source text, quotes and all ("$x"'y'z), and expanded
 * only when the command runs (expand.c); the lexer's job is only to find
 * where each word ends, which means matching quotes, $(...), ${...} and
 * `...` here.  Reserved words (if, then, ...) are ordinary words that the
 * parser recognises where a command may start.
 *
 * The parser is recursive descent over the POSIX grammar:
 *
 *   list      := and_or ((';' | '&') and_or)*
 *   and_or    := pipeline (('&&' | '||') newline* pipeline)*
 *   pipeline  := ['!'] command ('|' newline* command)*
 *   command   := compound redir* | name '(' ')' compound | simple
 *
 * Here-document bodies are read when the newline after their operator is
 * reached.  A syntax error longjmps back to parse_command, which drops the
 * rest of the line.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh.h"

enum tok_type {
    T_WORD,
    T_NEWLINE,
    T_EOF,
    T_SEMI,     /* ; */
    T_AMP,      /* & */
    T_PIPE,     /* | */
    T_AND,      /* && */
    T_OR,       /* || */
    T_DSEMI,    /* ;; */
    T_SEMIAMP,  /* ;& */
    T_LPAREN,
    T_RPAREN,
    T_REDIR,
};

struct token {
    enum tok_type type;
    char *word;             /* T_WORD: raw text (arena) */
    enum redir_kind rkind;  /* T_REDIR */
    int fd;                 /* T_REDIR: -1 when not given */
    bool strip;             /* <<- */
    size_t start, end;      /* offsets in cmd_text */
};

static struct arena *A;
static struct token toks[3];    /* lookahead stack: toks[0] is next */
static int ntoks;
static size_t last_end;         /* end of the last consumed token */
static jmp_buf err_jmp;

/* Here-documents waiting for the next newline. */
static struct redir *pending_here[16];
static int npending_here;

static void syntax_error(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));

#include <stdarg.h>
static void syntax_error(const char *fmt, ...)
{
    struct input *in = input_current();
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (in && in->name && !in->interactive)
        sh_error(TR("%s: %d번째 줄: 구문 오류: %s", "%s: line %d: syntax error: %s"),
                 in->name, in ? in->line : 0, buf);
    else
        sh_error(TR("구문 오류: %s", "syntax error: %s"), buf);
    longjmp(err_jmp, 1);
}

bool is_name(const char *s, size_t n)
{
    if (n == 0 || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (size_t i = 1; i < n; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return false;
    return true;
}

bool valid_name(const char *s)
{
    return is_name(s, strlen(s));
}

/* ---- lexer ---- */

static void eof_in(const char *what)
{
    syntax_error(TR("%s: 닫히지 않은 채로 입력이 끝났습니다", "unexpected end of file in %s"), what);
}

static void read_dq(struct str *w);
static void read_paren(struct str *w);
static void read_brace(struct str *w);
static void read_backquote(struct str *w);

/* After '$' has been copied: copy what belongs to it. */
static void read_dollar(struct str *w)
{
    int c = in_peek();
    if (c == '(') {
        str_putc(w, (char)in_next());
        read_paren(w);
    } else if (c == '{') {
        str_putc(w, (char)in_next());
        read_brace(w);
    }
}

static void read_squote(struct str *w)
{
    for (;;) {
        int c = in_next();
        if (c < 0) eof_in("'...'");
        str_putc(w, (char)c);
        if (c == '\'') return;
    }
}

/* After '"' has been copied. */
static void read_dq(struct str *w)
{
    for (;;) {
        int c = in_next();
        if (c < 0) eof_in("\"...\"");
        if (c == '\\') {
            int d = in_next();
            if (d < 0) eof_in("\"...\"");
            if (d == '\n') continue;            /* line continuation */
            str_putc(w, '\\');
            str_putc(w, (char)d);
            continue;
        }
        str_putc(w, (char)c);
        if (c == '"') return;
        if (c == '$') read_dollar(w);
        else if (c == '`') read_backquote(w);
    }
}

/* After '`' has been copied. */
static void read_backquote(struct str *w)
{
    for (;;) {
        int c = in_next();
        if (c < 0) eof_in("`...`");
        str_putc(w, (char)c);
        if (c == '\\') {
            int d = in_next();
            if (d < 0) eof_in("`...`");
            str_putc(w, (char)d);
        } else if (c == '`') {
            return;
        }
    }
}

/* ---- matching the ')' of "$(" ----
 *
 * A case statement inside needs care: in `$(case x in a) ...;; esac)`
 * the ')' after a pattern does not close anything.  paren_track follows
 * the case keywords: after `case ... in` we are reading patterns, a ')'
 * there starts the body, ";;" or ";&" goes back to patterns and `esac`
 * ends it.  The lexer here and the expander (expand.c) share it, so both
 * find the same closing parenthesis. */
enum { CS_WORD, CS_PATTERN, CS_BODY };

void ptrack_init(struct paren_track *t)
{
    memset(t, 0, sizeof *t);
    t->word_start = true;
    t->kwlen = -1;
}

int ptrack_feed(struct paren_track *t, int c, int next, bool *eat_next)
{
    *eat_next = false;
    bool boundary = c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '(' || c == ')' || c == '|' ||
                    c == '&' || c == '<' || c == '>';
    if (boundary && t->kwlen > 0) {
        t->kw[t->kwlen] = 0;
        int top = t->ncase ? t->cases[t->ncase - 1] : -1;
        if (strcmp(t->kw, "case") == 0 && t->ncase < 16) t->cases[t->ncase++] = CS_WORD;
        else if (strcmp(t->kw, "in") == 0 && top == CS_WORD) {
            t->cases[t->ncase - 1] = CS_PATTERN;
            t->pat_start = true;
        } else if (strcmp(t->kw, "esac") == 0 && (top == CS_PATTERN || top == CS_BODY)) {
            t->ncase--;
        }
    }
    if (boundary) t->kwlen = -1;
    else if (t->word_start) t->kwlen = 0;
    if (t->kwlen >= 0 && !boundary) {
        if (t->kwlen < 7 && c >= 'a' && c <= 'z') t->kw[t->kwlen++] = (char)c;
        else t->kwlen = -1;
    }
    int top = t->ncase ? t->cases[t->ncase - 1] : -1;
    int delta = 0;
    if (c == '(') {
        if (!(top == CS_PATTERN && t->pat_start)) delta = 1;   /* `(pattern)` */
    } else if (c == ')') {
        if (top == CS_PATTERN) t->cases[t->ncase - 1] = CS_BODY;
        else delta = -1;
    } else if (c == ';' && top == CS_BODY && (next == ';' || next == '&')) {
        *eat_next = true;
        t->cases[t->ncase - 1] = CS_PATTERN;
        t->pat_start = true;
    }
    if (c != ' ' && c != '\t' && c != '\n' && c != ';' && c != '&') t->pat_start = false;
    if (*eat_next) t->pat_start = true;
    t->word_start = c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '(' || c == '|' || c == '&';
    return delta;
}

/* After '(' has been copied (of "$(" or "$(("): copy to the matching ')'. */
static void read_paren(struct str *w)
{
    int depth = 1;
    struct paren_track t;
    ptrack_init(&t);
    while (depth > 0) {
        int c = in_next();
        if (c < 0) eof_in("$(...)");
        bool word_start = t.word_start;
        bool eat;
        depth += ptrack_feed(&t, c, in_peek(), &eat);
        str_putc(w, (char)c);
        if (eat) str_putc(w, (char)in_next());
        switch (c) {
        case '\\': {
            int d = in_next();
            if (d < 0) eof_in("$(...)");
            str_putc(w, (char)d);
            break;
        }
        case '\'': read_squote(w); break;
        case '"': read_dq(w); break;
        case '`': read_backquote(w); break;
        case '$': read_dollar(w); break;
        case '#':
            if (word_start) {
                while (in_peek() >= 0 && in_peek() != '\n') str_putc(w, (char)in_next());
            }
            break;
        }
    }
}

/* After '{' has been copied (of "${"): copy to the matching '}'. */
static void read_brace(struct str *w)
{
    int depth = 1;
    while (depth > 0) {
        int c = in_next();
        if (c < 0) eof_in("${...}");
        str_putc(w, (char)c);
        switch (c) {
        case '\\': {
            int d = in_next();
            if (d < 0) eof_in("${...}");
            str_putc(w, (char)d);
            break;
        }
        case '\'': read_squote(w); break;
        case '"': read_dq(w); break;
        case '`': read_backquote(w); break;
        case '$': read_dollar(w); break;
        case '{': depth++; break;
        case '}': depth--; break;
        }
    }
}

static bool is_meta(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '&' || c == '|' ||
           c == '<' || c == '>' || c == '(' || c == ')' || c < 0;
}

static void read_word(struct str *w)
{
    for (;;) {
        int c = in_peek();
        if (is_meta(c)) return;
        in_next();
        if (c == '\\') {
            int d = in_peek();
            if (d == '\n') { in_next(); continue; }     /* line continuation */
            str_putc(w, '\\');
            if (d >= 0) str_putc(w, (char)in_next());
            continue;
        }
        str_putc(w, (char)c);
        if (c == '\'') read_squote(w);
        else if (c == '"') read_dq(w);
        else if (c == '`') read_backquote(w);
        else if (c == '$') read_dollar(w);
    }
}

static void read_heredocs(void);

static void lex(struct token *t)
{
    memset(t, 0, sizeof *t);
    t->fd = -1;
    for (;;) {
        int c = in_peek();
        if (c == ' ' || c == '\t') { in_next(); continue; }
        if (c == '\\' && in_peek2() == '\n') { in_next(); in_next(); continue; }
        if (c == '#') {
            while (in_peek() >= 0 && in_peek() != '\n') in_next();
            continue;
        }
        break;
    }
    t->start = cmd_text.len;
    int c = in_peek();
    if (c < 0) {
        t->type = T_EOF;
    } else if (c == '\n') {
        in_next();
        t->type = T_NEWLINE;
        if (npending_here) read_heredocs();
    } else if (c == ';') {
        in_next();
        if (in_peek() == ';') { in_next(); t->type = T_DSEMI; }
        else if (in_peek() == '&') { in_next(); t->type = T_SEMIAMP; }
        else t->type = T_SEMI;
    } else if (c == '&') {
        in_next();
        if (in_peek() == '&') { in_next(); t->type = T_AND; }
        else t->type = T_AMP;
    } else if (c == '|') {
        in_next();
        if (in_peek() == '|') { in_next(); t->type = T_OR; }
        else t->type = T_PIPE;
    } else if (c == '(') {
        in_next();
        t->type = T_LPAREN;
    } else if (c == ')') {
        in_next();
        t->type = T_RPAREN;
    } else {
        struct str w = { 0 };
        if (c != '<' && c != '>') read_word(&w);
        int d = in_peek();
        bool number = w.len > 0 && w.len < 8;
        for (size_t i = 0; i < w.len && number; i++) number = isdigit((unsigned char)w.s[i]);
        if ((d == '<' || d == '>') && (w.len == 0 || number)) {
            t->type = T_REDIR;
            t->fd = w.len ? atoi(w.s) : -1;
            in_next();
            if (d == '<') {
                if (in_peek() == '<') {
                    in_next();
                    if (in_peek() == '-') { in_next(); t->rkind = R_HERE; t->strip = true; }
                    else if (in_peek() == '<') { in_next(); t->rkind = R_HERESTR; }
                    else t->rkind = R_HERE;
                } else if (in_peek() == '&') { in_next(); t->rkind = R_DUPIN; }
                else if (in_peek() == '>') { in_next(); t->rkind = R_RDWR; }
                else t->rkind = R_IN;
            } else {
                if (in_peek() == '>') { in_next(); t->rkind = R_APPEND; }
                else if (in_peek() == '&') { in_next(); t->rkind = R_DUPOUT; }
                else if (in_peek() == '|') { in_next(); t->rkind = R_CLOBBER; }
                else t->rkind = R_OUT;
            }
            str_free(&w);
        } else {
            t->type = T_WORD;
            t->word = arena_strdup(A, str_cstr(&w));
            str_free(&w);
        }
    }
    t->end = cmd_text.len;
}

static struct token *peek(void)
{
    if (ntoks == 0) lex(&toks[ntoks++]);
    return &toks[0];
}

static struct token next(void)
{
    peek();
    struct token t = toks[0];
    memmove(&toks[0], &toks[1], (size_t)(ntoks - 1) * sizeof toks[0]);
    ntoks--;
    last_end = t.end;
    return t;
}

static void unget(struct token t)
{
    memmove(&toks[1], &toks[0], (size_t)ntoks * sizeof toks[0]);
    toks[0] = t;
    ntoks++;
}

static bool is_kw(const struct token *t, const char *kw)
{
    return t->type == T_WORD && strcmp(t->word, kw) == 0;
}

static const char *const keywords[] = {
    "if", "then", "else", "elif", "fi", "do", "done", "case", "esac",
    "while", "until", "for", "in", "{", "}", "!", "function", NULL,
};

static bool is_keyword(const struct token *t)
{
    if (t->type != T_WORD) return false;
    for (int i = 0; keywords[i]; i++)
        if (strcmp(t->word, keywords[i]) == 0) return true;
    return false;
}

static const char *describe(const struct token *t)
{
    switch (t->type) {
    case T_WORD: return t->word;
    case T_NEWLINE: return TR("줄바꿈", "newline");
    case T_EOF: return TR("입력 끝", "end of file");
    case T_SEMI: return ";";
    case T_AMP: return "&";
    case T_PIPE: return "|";
    case T_AND: return "&&";
    case T_OR: return "||";
    case T_DSEMI: return ";;";
    case T_SEMIAMP: return ";&";
    case T_LPAREN: return "(";
    case T_RPAREN: return ")";
    case T_REDIR: return TR("방향 바꾸기", "redirection");
    }
    return "?";
}

static void unexpected(const struct token *t) __attribute__((noreturn));
static void unexpected(const struct token *t)
{
    if (t->type == T_EOF) eof_in(TR("명령", "a command"));
    syntax_error(TR("예상하지 못한 '%s'", "unexpected '%s'"), describe(t));
}

static void expect_kw(const char *kw)
{
    struct token t = next();
    if (!is_kw(&t, kw)) {
        if (t.type == T_EOF)
            syntax_error(TR("'%s'가 와야 하는데 입력이 끝났습니다", "expected '%s' before end of file"), kw);
        syntax_error(TR("'%s'가 와야 하는데 '%s'가 왔습니다", "expected '%s' but got '%s'"), kw, describe(&t));
    }
}

static void skip_newlines(void)
{
    while (peek()->type == T_NEWLINE) next();
}

/* ---- here-documents ---- */

/* Remove quoting from a delimiter; note whether there was any. */
static char *unquote_delim(const char *raw, bool *quoted)
{
    struct str b = { 0 };
    *quoted = false;
    for (const char *p = raw; *p; p++) {
        if (*p == '\'') {
            *quoted = true;
            for (p++; *p && *p != '\''; p++) str_putc(&b, *p);
            if (!*p) break;
        } else if (*p == '"') {
            *quoted = true;
            for (p++; *p && *p != '"'; p++) {
                if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$' || p[1] == '`')) p++;
                str_putc(&b, *p);
            }
            if (!*p) break;
        } else if (*p == '\\') {
            *quoted = true;
            if (p[1]) str_putc(&b, *++p);
        } else {
            str_putc(&b, *p);
        }
    }
    char *s = arena_strdup(A, str_cstr(&b));
    str_free(&b);
    return s;
}

static void read_heredocs(void)
{
    int n = npending_here;
    npending_here = 0;
    for (int i = 0; i < n; i++) {
        struct redir *r = pending_here[i];
        const char *delim = r->word;
        struct str body = { 0 };
        for (;;) {
            struct str line = { 0 };
            int c;
            bool got = false;
            while ((c = in_next()) >= 0) {
                got = true;
                if (c == '\n') break;
                str_putc(&line, (char)c);
            }
            const char *l = str_cstr(&line);
            if (r->strip_tabs) while (*l == '\t') l++;
            if (strcmp(l, delim) == 0 || !got) {
                if (!got && !sh.interactive)
                    sh_warn(TR("문서 안 텍스트가 '%s' 없이 끝났습니다", "here-document ended without '%s'"),
                            delim);
                str_free(&line);
                break;
            }
            str_puts(&body, l);
            str_putc(&body, '\n');
            str_free(&line);
            if (c < 0) break;
        }
        r->here = arena_strdup(A, str_cstr(&body));
        str_free(&body);
    }
}

/* ---- parser ---- */

enum {
    ST_RBRACE = 1 << 0,
    ST_RPAREN = 1 << 1,
    ST_THEN = 1 << 2,
    ST_ELSE = 1 << 3,     /* else, elif */
    ST_FI = 1 << 4,
    ST_DO = 1 << 5,
    ST_DONE = 1 << 6,
    ST_ESAC = 1 << 7,     /* esac, ;;, ;& */
};

static bool at_stop(int stops)
{
    struct token *t = peek();
    if (t->type == T_EOF) return true;
    if ((stops & ST_RPAREN) && t->type == T_RPAREN) return true;
    if ((stops & ST_ESAC) && (t->type == T_DSEMI || t->type == T_SEMIAMP || is_kw(t, "esac"))) return true;
    if ((stops & ST_RBRACE) && is_kw(t, "}")) return true;
    if ((stops & ST_THEN) && is_kw(t, "then")) return true;
    if ((stops & ST_ELSE) && (is_kw(t, "else") || is_kw(t, "elif"))) return true;
    if ((stops & ST_FI) && is_kw(t, "fi")) return true;
    if ((stops & ST_DO) && is_kw(t, "do")) return true;
    if ((stops & ST_DONE) && is_kw(t, "done")) return true;
    return false;
}

static struct node *new_node(enum node_kind k)
{
    struct node *n = arena_alloc(A, sizeof *n);
    n->kind = k;
    struct input *in = input_current();
    n->line = in ? in->line : 0;
    return n;
}

static char *text_from(size_t start)
{
    size_t end = last_end;
    if (end > cmd_text.len) end = cmd_text.len;
    if (start > end) start = end;
    while (end > start && (cmd_text.s[end - 1] == '\n' || cmd_text.s[end - 1] == ' ' ||
                           cmd_text.s[end - 1] == '\t'))
        end--;
    char *s = arena_alloc(A, end - start + 1);
    memcpy(s, cmd_text.s + start, end - start);
    s[end - start] = 0;
    return s;
}

static struct node *parse_and_or(void);
static struct node *parse_command_(void);

/* Pointer arrays grow in the arena by copying; lists are short. */
static void push_kid(struct node *n, struct node *kid, bool async)
{
    struct node **kids = arena_alloc(A, (size_t)(n->nkids + 1) * sizeof *kids);
    bool *as = arena_alloc(A, (size_t)(n->nkids + 1) * sizeof *as);
    if (n->nkids) {
        memcpy(kids, n->kids, (size_t)n->nkids * sizeof *kids);
        memcpy(as, n->async, (size_t)n->nkids * sizeof *as);
    }
    kids[n->nkids] = kid;
    as[n->nkids] = async;
    n->kids = kids;
    n->async = as;
    n->nkids++;
}

static void push_str(char ***v, int *n, char *s)
{
    char **nv = arena_alloc(A, (size_t)(*n + 2) * sizeof *nv);
    if (*n) memcpy(nv, *v, (size_t)*n * sizeof *nv);
    nv[(*n)++] = s;
    nv[*n] = NULL;
    *v = nv;
}

/* A compound list: and_or lists separated by ; & or newlines, up to a
 * stop word (which is left unread). */
static struct node *parse_clist(int stops)
{
    struct node *list = new_node(N_LIST);
    skip_newlines();
    while (!at_stop(stops)) {
        struct node *n = parse_and_or();
        struct token *t = peek();
        bool async = false;
        if (t->type == T_AMP) { async = true; next(); }
        else if (t->type == T_SEMI) next();
        else if (t->type == T_NEWLINE) ;
        else if (!at_stop(stops)) unexpected(t);
        push_kid(list, n, async);
        skip_newlines();
    }
    if (list->nkids == 1 && !list->async[0]) return list->kids[0];
    return list;
}

static void parse_redir(struct node *n)
{
    struct token t = next();
    struct token w = next();
    if (w.type != T_WORD) {
        if (w.type == T_EOF || w.type == T_NEWLINE)
            syntax_error(TR("방향 바꾸기 뒤에 파일 이름이 없습니다", "missing file name after redirection"));
        unexpected(&w);
    }
    struct redir *r = arena_alloc(A, sizeof *r);
    r->kind = t.rkind;
    r->fd = t.fd >= 0 ? t.fd
          : (t.rkind == R_IN || t.rkind == R_DUPIN || t.rkind == R_RDWR || t.rkind == R_HERE ||
             t.rkind == R_HERESTR) ? 0 : 1;
    r->word = w.word;
    if (t.rkind == R_HERE) {
        r->strip_tabs = t.strip;
        r->word = unquote_delim(w.word, &r->here_quoted);
        if (npending_here == (int)(sizeof pending_here / sizeof pending_here[0]))
            syntax_error(TR("문서 안 텍스트가 너무 많습니다", "too many here-documents"));
        pending_here[npending_here++] = r;
    }
    struct redir **p = &n->redirs;
    while (*p) p = &(*p)->next;
    *p = r;
}

static void parse_redirs(struct node *n)
{
    while (peek()->type == T_REDIR) parse_redir(n);
}

static bool is_assignment(const char *w)
{
    const char *eq = strchr(w, '=');
    return eq && is_name(w, (size_t)(eq - w));
}

static struct node *parse_simple(void)
{
    struct node *n = new_node(N_SIMPLE);
    for (;;) {
        struct token *t = peek();
        if (t->type == T_REDIR) {
            parse_redir(n);
        } else if (t->type == T_WORD) {
            struct token w = next();
            if (n->nwords == 0 && is_assignment(w.word)) push_str(&n->assigns, &n->nassigns, w.word);
            else push_str(&n->words, &n->nwords, w.word);
        } else {
            break;
        }
    }
    if (n->nwords == 0 && n->nassigns == 0 && !n->redirs) unexpected(peek());
    return n;
}

static struct node *parse_if(void)
{
    struct node *n = new_node(N_IF);
    n->a = parse_clist(ST_THEN);
    expect_kw("then");
    n->b = parse_clist(ST_ELSE | ST_FI);
    struct token t = next();
    if (is_kw(&t, "elif")) {
        n->c = parse_if();
        return n;              /* the inner if consumed the fi */
    }
    if (is_kw(&t, "else")) {
        n->c = parse_clist(ST_FI);
        t = next();
    }
    if (!is_kw(&t, "fi")) {
        if (t.type == T_EOF) syntax_error(TR("'fi'가 없습니다", "missing 'fi'"));
        unexpected(&t);
    }
    return n;
}

static struct node *parse_loop(enum node_kind k)
{
    struct node *n = new_node(k);
    n->a = parse_clist(ST_DO);
    expect_kw("do");
    n->b = parse_clist(ST_DONE);
    expect_kw("done");
    return n;
}

static struct node *parse_for(void)
{
    struct node *n = new_node(N_FOR);
    struct token name = next();
    if (name.type != T_WORD || !valid_name(name.word))
        syntax_error(TR("for 뒤에 변수 이름이 와야 합니다", "for needs a variable name"));
    n->name = name.word;
    struct token *t = peek();
    if (t->type == T_SEMI) {
        next();
    } else {
        skip_newlines();
        if (is_kw(peek(), "in")) {
            next();
            n->list = arena_alloc(A, sizeof *n->list);   /* empty list, not "$@" */
            while (peek()->type == T_WORD) {
                struct token w = next();
                push_str(&n->list, &n->nlist, w.word);
            }
            t = peek();
            if (t->type == T_SEMI || t->type == T_NEWLINE) next();
            else unexpected(t);
        }
    }
    skip_newlines();
    expect_kw("do");
    n->b = parse_clist(ST_DONE);
    expect_kw("done");
    return n;
}

static struct node *parse_case(void)
{
    struct node *n = new_node(N_CASE);
    struct token w = next();
    if (w.type != T_WORD) syntax_error(TR("case 뒤에 단어가 와야 합니다", "case needs a word"));
    n->subject = w.word;
    skip_newlines();
    expect_kw("in");
    skip_newlines();
    struct case_item **tail = &n->items;
    for (;;) {
        struct token *t = peek();
        if (is_kw(t, "esac")) { next(); break; }
        if (t->type == T_EOF) syntax_error(TR("'esac'가 없습니다", "missing 'esac'"));
        struct case_item *it = arena_alloc(A, sizeof *it);
        if (t->type == T_LPAREN) next();
        for (;;) {
            struct token p = next();
            if (p.type != T_WORD) unexpected(&p);
            push_str(&it->pats, &it->npats, p.word);
            struct token sep = next();
            if (sep.type == T_RPAREN) break;
            if (sep.type != T_PIPE) unexpected(&sep);
        }
        it->body = parse_clist(ST_ESAC);
        t = peek();
        if (t->type == T_DSEMI) next();
        else if (t->type == T_SEMIAMP) { next(); it->fallthrough = true; }
        *tail = it;
        tail = &it->next;
        skip_newlines();
    }
    return n;
}

static bool compound_start(const struct token *t)
{
    return t->type == T_LPAREN || is_kw(t, "{") || is_kw(t, "if") || is_kw(t, "while") ||
           is_kw(t, "until") || is_kw(t, "for") || is_kw(t, "case");
}

static struct node *parse_compound(void)
{
    struct token t = next();
    struct node *n;
    if (t.type == T_LPAREN) {
        n = new_node(N_SUBSHELL);
        n->a = parse_clist(ST_RPAREN);
        struct token r = next();
        if (r.type != T_RPAREN) syntax_error(TR("')'가 없습니다", "missing ')'"));
    } else if (is_kw(&t, "{")) {
        n = new_node(N_GROUP);
        n->a = parse_clist(ST_RBRACE);
        expect_kw("}");
    } else if (is_kw(&t, "if")) {
        n = parse_if();
    } else if (is_kw(&t, "while")) {
        n = parse_loop(N_WHILE);
    } else if (is_kw(&t, "until")) {
        n = parse_loop(N_UNTIL);
    } else if (is_kw(&t, "for")) {
        n = parse_for();
    } else if (is_kw(&t, "case")) {
        n = parse_case();
    } else {
        unexpected(&t);
    }
    parse_redirs(n);
    return n;
}

static struct node *parse_funcdef(const char *name)
{
    if (!valid_name(name) && strchr(name, '/'))
        syntax_error(TR("'%s'는 함수 이름으로 쓸 수 없습니다", "'%s' is not a valid function name"), name);
    skip_newlines();
    if (!compound_start(peek()))
        syntax_error(TR("함수 몸체는 { ... } 같은 복합 명령이어야 합니다",
                        "a function body must be a compound command such as { ... }"));
    struct node *n = new_node(N_FUNC);
    n->name = arena_strdup(A, name);
    n->a = parse_compound();
    n->arena = A;
    return n;
}

static struct node *parse_command_(void)
{
    struct token *t = peek();
    if (compound_start(t)) return parse_compound();
    if (is_kw(t, "function")) {
        next();
        struct token name = next();
        if (name.type != T_WORD) unexpected(&name);
        if (peek()->type == T_LPAREN) {
            next();
            struct token r = next();
            if (r.type != T_RPAREN) unexpected(&r);
        }
        return parse_funcdef(name.word);
    }
    if (t->type == T_WORD && !is_keyword(t)) {
        struct token w = next();
        if (peek()->type == T_LPAREN) {
            next();
            struct token r = next();
            if (r.type != T_RPAREN) unexpected(&r);
            return parse_funcdef(w.word);
        }
        unget(w);
        return parse_simple();
    }
    if (t->type == T_WORD && is_keyword(t)) unexpected(t);
    return parse_simple();
}

static struct node *parse_pipeline(void)
{
    size_t start = peek()->start;
    bool bang = false;
    while (is_kw(peek(), "!")) {
        next();
        bang = !bang;
    }
    struct node *first = parse_command_();
    if (peek()->type != T_PIPE && !bang) return first;
    struct node *p = new_node(N_PIPE);
    p->bang = bang;
    push_kid(p, first, false);
    while (peek()->type == T_PIPE) {
        next();
        skip_newlines();
        push_kid(p, parse_command_(), false);
    }
    p->text = text_from(start);
    return p;
}

static struct node *parse_and_or(void)
{
    size_t start = peek()->start;
    struct node *n = parse_pipeline();
    for (;;) {
        struct token *t = peek();
        if (t->type != T_AND && t->type != T_OR) break;
        enum node_kind k = t->type == T_AND ? N_AND : N_OR;
        next();
        skip_newlines();
        struct node *m = new_node(k);
        m->a = n;
        m->b = parse_pipeline();
        n = m;
    }
    if (!n->text) n->text = text_from(start);
    return n;
}

struct node *parse_command(struct arena **arena, bool *err, bool *eof)
{
    *err = false;
    *eof = false;
    *arena = NULL;
    cmd_text.len = 0;
    if (cmd_text.s) cmd_text.s[0] = 0;
    ntoks = 0;
    npending_here = 0;
    last_end = 0;
    A = arena_new();
    prompt_level = 1;

    if (setjmp(err_jmp)) {
        *err = true;
        /* Drop the rest of the line we were in. */
        struct input *in = input_current();
        if (in) {
            if (in->interactive || in->fd == 0) in->pos = in->len;
            else while (in_peek() >= 0 && in_peek() != '\n') in_next();
        }
        ntoks = 0;
        npending_here = 0;
        arena_put(A);
        A = NULL;
        return NULL;
    }

    struct token *t = peek();
    if (t->type == T_EOF) {
        *eof = true;
        arena_put(A);
        A = NULL;
        return NULL;
    }
    if (t->type == T_NEWLINE) {
        next();
        arena_put(A);
        A = NULL;
        return NULL;
    }

    struct node *list = new_node(N_LIST);
    for (;;) {
        struct node *n = parse_and_or();
        t = peek();
        bool async = false, sep = false;
        if (t->type == T_AMP) { async = sep = true; next(); }
        else if (t->type == T_SEMI) { sep = true; next(); }
        push_kid(list, n, async);
        t = peek();
        if (t->type == T_NEWLINE) { next(); break; }
        if (t->type == T_EOF) break;
        if (!sep) unexpected(t);
    }
    *arena = A;
    A = NULL;
    if (list->nkids == 1 && !list->async[0]) return list->kids[0];
    return list;
}
