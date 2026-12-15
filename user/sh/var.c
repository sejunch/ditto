/*
 * var.c: shell variables, positional parameters and function scopes.
 *
 * Variables live in one hash table.  `local` inside a function saves the
 * variable's old state in the function's scope, and leaving the function
 * puts it back, so locals are dynamically scoped as in other shells.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sh.h"

struct var {
    struct var *next;
    char *name;
    char *value;            /* NULL: declared but unset (export x) */
    int flags;
};

#define NBUCKETS 251
static struct var *table[NBUCKETS];

struct params params;

/* A saved variable, restored when its function returns. */
struct saved_var {
    struct deck_node node;
    char *name;
    char *value;
    int flags;
    bool existed;
};

struct scope {
    struct deck_node node;
    struct deck saved;
};

static struct deck scopes = DECK_INIT(scopes);

static unsigned hash(const char *s)
{
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h % NBUCKETS;
}

static struct var *lookup(const char *name)
{
    for (struct var *v = table[hash(name)]; v; v = v->next)
        if (strcmp(v->name, name) == 0) return v;
    return NULL;
}

static struct var *create(const char *name)
{
    struct var *v = lookup(name);
    if (v) return v;
    v = xzalloc(sizeof *v);
    v->name = xstrdup(name);
    unsigned h = hash(name);
    v->next = table[h];
    table[h] = v;
    return v;
}

void var_init(char **envp)
{
    for (char **e = envp; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq || !is_name(*e, (size_t)(eq - *e))) continue;
        char *name = xstrndup(*e, (size_t)(eq - *e));
        var_set(name, eq + 1, V_EXPORT);
        free(name);
    }
    var_set("IFS", " \t\n", 0);
    if (!var_get("PATH")) var_set("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", V_EXPORT);
    if (!var_get("PS2")) var_set("PS2", "> ", 0);
    if (!var_get("PS4")) var_set("PS4", "+ ", 0);
    if (!var_get("OPTIND")) var_set("OPTIND", "1", 0);
    char ppid[24];
    snprintf(ppid, sizeof ppid, "%d", (int)getppid());
    var_set("PPID", ppid, 0);
}

const char *var_get(const char *name)
{
    struct var *v = lookup(name);
    return v ? v->value : NULL;
}

int var_flags(const char *name)
{
    struct var *v = lookup(name);
    return v ? v->flags : 0;
}

bool var_set(const char *name, const char *value, int flags)
{
    struct var *v = create(name);
    if (v->flags & V_READONLY) {
        sh_error(TR("%s: 읽기 전용 변수입니다", "%s: readonly variable"), name);
        return false;
    }
    char *nv = value ? xstrdup(value) : NULL;
    free(v->value);
    v->value = nv;
    v->flags |= flags;
    if (sh.opt_allexport) v->flags |= V_EXPORT;
    return true;
}

void var_flag(const char *name, int flags)
{
    create(name)->flags |= flags;
}

bool var_unset(const char *name)
{
    unsigned h = hash(name);
    for (struct var **p = &table[h]; *p; p = &(*p)->next) {
        struct var *v = *p;
        if (strcmp(v->name, name) != 0) continue;
        if (v->flags & V_READONLY) {
            sh_error(TR("%s: 읽기 전용 변수는 지울 수 없습니다", "%s: cannot unset a readonly variable"),
                     name);
            return false;
        }
        *p = v->next;
        free(v->name);
        free(v->value);
        free(v);
        return true;
    }
    return true;
}

bool var_assign(const char *word, int flags)
{
    const char *eq = strchr(word, '=');
    if (!eq) return false;
    char *name = xstrndup(word, (size_t)(eq - word));
    bool ok = var_set(name, eq + 1, flags);
    free(name);
    return ok;
}

char **var_environ(void)
{
    struct strv env = { 0 };
    for (int i = 0; i < NBUCKETS; i++)
        for (struct var *v = table[i]; v; v = v->next) {
            if (!(v->flags & V_EXPORT) || !v->value) continue;
            struct str b = { 0 };
            str_printf(&b, "%s=%s", v->name, v->value);
            strv_push(&env, str_take(&b));
        }
    if (!env.v) strv_push(&env, NULL), env.n = 0;
    return env.v;
}

static int cmp_var(const void *a, const void *b)
{
    return strcmp((*(struct var *const *)a)->name, (*(struct var *const *)b)->name);
}

/* Print a value so the shell can read it back. */
static void print_quoted(const char *s)
{
    bool plain = *s != 0;
    for (const char *p = s; *p && plain; p++)
        plain = strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./:,+@%", *p) ||
                (unsigned char)*p >= 0x80;
    if (plain) { fputs(s, stdout); return; }
    putchar('\'');
    for (const char *p = s; *p; p++) {
        if (*p == '\'') fputs("'\\''", stdout);
        else putchar(*p);
    }
    putchar('\'');
}

void var_list(int flags_mask, bool as_export)
{
    int n = 0;
    for (int i = 0; i < NBUCKETS; i++)
        for (struct var *v = table[i]; v; v = v->next) n++;
    struct var **all = xmalloc((size_t)n * sizeof *all);
    n = 0;
    for (int i = 0; i < NBUCKETS; i++)
        for (struct var *v = table[i]; v; v = v->next)
            if (!flags_mask || (v->flags & flags_mask)) all[n++] = v;
    qsort(all, (size_t)n, sizeof *all, cmp_var);
    for (int i = 0; i < n; i++) {
        struct var *v = all[i];
        if (as_export)
            printf("%s ", flags_mask & V_READONLY ? "readonly" : "export");
        else if (!v->value)
            continue;
        fputs(v->name, stdout);
        if (v->value) {
            putchar('=');
            print_quoted(v->value);
        }
        putchar('\n');
    }
    free(all);
}

void var_scope_push(void)
{
    struct scope *s = xzalloc(sizeof *s);
    deck_init(&s->saved);
    deck_push_front(&scopes, &s->node);
}

int var_scope_depth(void)
{
    return (int)deck_count(&scopes);
}

bool var_local(const char *name)
{
    struct deck_node *f = deck_front(&scopes);
    if (!f) {
        sh_error(TR("local: 함수 안에서만 쓸 수 있습니다", "local: can only be used in a function"));
        return false;
    }
    struct scope *s = deck_entry(f, struct scope, node);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &s->saved) {
        if (strcmp(deck_entry(pos, struct saved_var, node)->name, name) == 0) return true;
    }
    struct saved_var *sv = xzalloc(sizeof *sv);
    sv->name = xstrdup(name);
    struct var *v = lookup(name);
    if (v) {
        sv->existed = true;
        sv->value = v->value ? xstrdup(v->value) : NULL;
        sv->flags = v->flags;
    }
    deck_push_back(&s->saved, &sv->node);
    return true;
}

void var_scope_pop(void)
{
    struct deck_node *f = deck_pop_front(&scopes);
    if (!f) return;
    struct scope *s = deck_entry(f, struct scope, node);
    struct deck_node *n;
    while ((n = deck_pop_back(&s->saved))) {
        struct saved_var *sv = deck_entry(n, struct saved_var, node);
        struct var *v = lookup(sv->name);
        if (v) v->flags &= ~V_READONLY;
        if (sv->existed) {
            v = create(sv->name);
            free(v->value);
            v->value = sv->value;
            v->flags = sv->flags;
        } else {
            var_unset(sv->name);
        }
        free(sv->name);
        free(sv);
    }
    free(s);
}

void params_set(char **v, int n)
{
    struct params np = { xmalloc((size_t)(n + 1) * sizeof(char *)), n };
    for (int i = 0; i < n; i++) np.v[i] = xstrdup(v[i]);
    np.v[n] = NULL;
    params_free(&params);
    params = np;
}

void params_free(struct params *p)
{
    for (int i = 0; i < p->n; i++) free(p->v[i]);
    free(p->v);
    p->v = NULL;
    p->n = 0;
}
