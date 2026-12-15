/*
 * arith.c: $(( ... )) arithmetic.
 *
 * C's integer operators and precedence on `long`, with assignment
 * operators, ++/--, the ternary operator and short-circuit && and ||
 * (a branch that is not taken does not assign anything).  A variable's
 * value is itself evaluated as an expression, as in other shells, so
 * x=y+1 then $((x)) works.  Numbers may be decimal, 0x hex, 0 octal, or
 * base#digits.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh.h"

struct ap {
    const char *p;
    bool err;
    int noeval;             /* > 0 inside a branch that is not taken */
    int depth;
};

static long assign_expr(struct ap *a);

static void skip_ws(struct ap *a)
{
    while (*a->p == ' ' || *a->p == '\t' || *a->p == '\n') a->p++;
}

static void fail(struct ap *a, const char *ko, const char *en)
{
    if (!a->err) sh_error("arithmetic: %s", TR(ko, en));
    a->err = true;
}

static bool match(struct ap *a, const char *op)
{
    skip_ws(a);
    size_t n = strlen(op);
    if (strncmp(a->p, op, n) != 0) return false;
    /* don't take "<" out of "<<" or "<=", "&" out of "&&", and so on */
    char next = a->p[n];
    if (n == 1 && strchr("<>&|=!", op[0]) && (next == op[0] || next == '=')) {
        if (!(op[0] == '!' && next == '!')) return false;
    }
    if (n == 2 && (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) && next == '=') return false;
    if (n == 1 && strchr("+-*/%^", op[0]) && next == '=') return false;
    if (n == 1 && (op[0] == '+' || op[0] == '-') && next == op[0]) return false;
    a->p += n;
    return true;
}

static bool eval_var(struct ap *a, const char *name, long *out)
{
    const char *v = var_get(name);
    if (!v || !*v) {
        if (sh.opt_nounset && !v) {
            sh_error(TR("%s: 설정되지 않은 변수입니다", "%s: parameter not set"), name);
            a->err = true;
            return false;
        }
        *out = 0;
        return true;
    }
    if (a->depth > 32) {
        fail(a, "변수가 너무 깊게 이어집니다", "expression recursion too deep");
        return false;
    }
    struct ap b = { v, false, 0, a->depth + 1 };
    long r = assign_expr(&b);
    skip_ws(&b);
    if (b.err || *b.p) {
        if (!b.err) sh_error(TR("arithmetic: %s: 숫자가 아닙니다", "arithmetic: %s: not a number"), v);
        a->err = true;
        return false;
    }
    *out = r;
    return true;
}

static void set_var(struct ap *a, const char *name, long v)
{
    if (a->noeval) return;
    char buf[32];
    snprintf(buf, sizeof buf, "%ld", v);
    if (!var_set(name, buf, 0)) a->err = true;
}

static long number(struct ap *a)
{
    const char *s = a->p;
    long base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    } else if (s[0] == '0' && isdigit((unsigned char)s[1])) {
        base = 8;
        s++;
    } else {
        const char *h = s;
        while (isdigit((unsigned char)*h)) h++;
        if (*h == '#') {
            base = strtol(s, NULL, 10);
            if (base < 2 || base > 64) {
                fail(a, "잘못된 진법입니다", "invalid base");
                return 0;
            }
            s = h + 1;
        }
    }
    long v = 0;
    const char *start = s;
    for (;; s++) {
        int d;
        char c = *s;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = base <= 36 ? c - 'A' + 10 : c - 'A' + 36;
        else if (c == '@' && base > 36) d = 62;
        else if (c == '_' && base > 36) d = 63;
        else break;
        if (d >= base) {
            fail(a, "진법에 맞지 않는 숫자가 있습니다", "digit out of range for the base");
            return 0;
        }
        v = v * base + d;
    }
    if (s == start) fail(a, "숫자가 필요합니다", "number expected");
    a->p = s;
    return v;
}

static long unary(struct ap *a);

static long primary(struct ap *a)
{
    skip_ws(a);
    if (*a->p == '(') {
        a->p++;
        long v = assign_expr(a);
        skip_ws(a);
        if (*a->p != ')') {
            fail(a, "')'가 없습니다", "missing ')'");
            return 0;
        }
        a->p++;
        return v;
    }
    if (isdigit((unsigned char)*a->p)) return number(a);
    if (*a->p == '_' || isalpha((unsigned char)*a->p)) {
        const char *s = a->p;
        while (*a->p == '_' || isalnum((unsigned char)*a->p)) a->p++;
        char *name = xstrndup(s, (size_t)(a->p - s));
        long v = 0;
        eval_var(a, name, &v);
        skip_ws(a);
        if (strncmp(a->p, "++", 2) == 0 || strncmp(a->p, "--", 2) == 0) {
            long nv = a->p[0] == '+' ? v + 1 : v - 1;
            a->p += 2;
            set_var(a, name, nv);
        }
        free(name);
        return v;
    }
    if (*a->p == 0) fail(a, "식이 끝나지 않았습니다", "expression expected");
    else fail(a, "알 수 없는 기호가 있습니다", "syntax error in expression");
    return 0;
}

static long unary(struct ap *a)
{
    skip_ws(a);
    if (strncmp(a->p, "++", 2) == 0 || strncmp(a->p, "--", 2) == 0) {
        bool inc = a->p[0] == '+';
        a->p += 2;
        skip_ws(a);
        const char *s = a->p;
        while (*a->p == '_' || isalnum((unsigned char)*a->p)) a->p++;
        if (s == a->p || isdigit((unsigned char)*s)) {
            fail(a, "++ 와 -- 는 변수에만 쓸 수 있습니다", "++ and -- need a variable");
            return 0;
        }
        char *name = xstrndup(s, (size_t)(a->p - s));
        long v = 0;
        eval_var(a, name, &v);
        v += inc ? 1 : -1;
        set_var(a, name, v);
        free(name);
        return v;
    }
    if (*a->p == '+') { a->p++; return unary(a); }
    if (*a->p == '-') { a->p++; return -unary(a); }
    if (*a->p == '!') { a->p++; return !unary(a); }
    if (*a->p == '~') { a->p++; return ~unary(a); }
    return primary(a);
}

static long mul(struct ap *a)
{
    long v = unary(a);
    for (;;) {
        if (match(a, "*")) v *= unary(a);
        else if (match(a, "/") || match(a, "%")) {
            char op = a->p[-1];
            long r = unary(a);
            if (r == 0) {
                if (!a->noeval) fail(a, "0으로 나눌 수 없습니다", "division by zero");
                v = 0;
            } else if (r == -1) {
                v = op == '/' ? -v : 0;
            } else {
                v = op == '/' ? v / r : v % r;
            }
        } else return v;
    }
}

static long add(struct ap *a)
{
    long v = mul(a);
    for (;;) {
        if (match(a, "+")) v += mul(a);
        else if (match(a, "-")) v -= mul(a);
        else return v;
    }
}

static long shift(struct ap *a)
{
    long v = add(a);
    for (;;) {
        if (match(a, "<<")) v = (long)((unsigned long)v << (add(a) & 63));
        else if (match(a, ">>")) v >>= add(a) & 63;
        else return v;
    }
}

static long rel(struct ap *a)
{
    long v = shift(a);
    for (;;) {
        if (match(a, "<=")) v = v <= shift(a);
        else if (match(a, ">=")) v = v >= shift(a);
        else if (match(a, "<")) v = v < shift(a);
        else if (match(a, ">")) v = v > shift(a);
        else return v;
    }
}

static long eq(struct ap *a)
{
    long v = rel(a);
    for (;;) {
        if (match(a, "==")) v = v == rel(a);
        else if (match(a, "!=")) v = v != rel(a);
        else return v;
    }
}

static long band(struct ap *a)
{
    long v = eq(a);
    while (match(a, "&")) v &= eq(a);
    return v;
}

static long bxor(struct ap *a)
{
    long v = band(a);
    while (match(a, "^")) v ^= band(a);
    return v;
}

static long bor(struct ap *a)
{
    long v = bxor(a);
    while (match(a, "|")) v |= bxor(a);
    return v;
}

static long land(struct ap *a)
{
    long v = bor(a);
    while (match(a, "&&")) {
        if (!v) a->noeval++;
        long r = bor(a);
        if (!v) a->noeval--;
        v = v && r;
    }
    return v;
}

static long lor(struct ap *a)
{
    long v = land(a);
    while (match(a, "||")) {
        if (v) a->noeval++;
        long r = land(a);
        if (v) a->noeval--;
        v = v || r;
    }
    return v;
}

static long ternary(struct ap *a)
{
    long c = lor(a);
    if (!match(a, "?")) return c;
    if (!c) a->noeval++;
    long t = assign_expr(a);
    if (!c) a->noeval--;
    if (!match(a, ":")) {
        fail(a, "?:에서 ':'가 없습니다", "missing ':' in ?:");
        return 0;
    }
    if (c) a->noeval++;
    long f = ternary(a);
    if (c) a->noeval--;
    return c ? t : f;
}

static long assign_expr(struct ap *a)
{
    skip_ws(a);
    const char *save = a->p;
    if (*a->p == '_' || isalpha((unsigned char)*a->p)) {
        const char *s = a->p;
        while (*a->p == '_' || isalnum((unsigned char)*a->p)) a->p++;
        size_t nl = (size_t)(a->p - s);
        skip_ws(a);
        static const char *const ops[] = { "<<=", ">>=", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "=", NULL };
        for (int i = 0; ops[i]; i++) {
            size_t ol = strlen(ops[i]);
            if (strncmp(a->p, ops[i], ol) != 0) continue;
            if (ol == 1 && a->p[1] == '=') break;   /* == is not assignment */
            a->p += ol;
            char *name = xstrndup(s, nl);
            long r = assign_expr(a);
            long v = 0;
            if (ol > 1) eval_var(a, name, &v);
            switch (ops[i][0]) {
            case '=': v = r; break;
            case '+': v += r; break;
            case '-': v -= r; break;
            case '*': v *= r; break;
            case '/':
            case '%':
                if (r == 0) { if (!a->noeval) fail(a, "0으로 나눌 수 없습니다", "division by zero"); v = 0; }
                else v = ops[i][0] == '/' ? v / r : v % r;
                break;
            case '&': v &= r; break;
            case '^': v ^= r; break;
            case '|': v |= r; break;
            case '<': v = (long)((unsigned long)v << (r & 63)); break;
            case '>': v >>= r & 63; break;
            }
            set_var(a, name, v);
            free(name);
            return v;
        }
    }
    a->p = save;
    return ternary(a);
}

bool arith_eval(const char *expr, long *result)
{
    struct ap a = { expr, false, 0, 0 };
    skip_ws(&a);
    if (!*a.p) {
        *result = 0;
        return true;
    }
    long v = assign_expr(&a);
    skip_ws(&a);
    if (!a.err && *a.p) fail(&a, "식 뒤에 남는 글자가 있습니다", "syntax error in expression");
    if (a.err) return false;
    *result = v;
    return true;
}
