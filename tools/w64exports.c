/*
 * w64exports: make the table of Windows DLL functions winrun provides.
 *
 *   w64exports FILE.c... > exports.inc
 *
 * Reads the C files of user/w64 and finds the functions written for Windows
 * programs: their names start with the DLL they stand in for
 * (k32_CreateFileW is kernel32's CreateFileW).  Four forms are found:
 *
 *   WINAPI ... k32_Name(...) {       a definition (a body follows)
 *   SOME_MACRO(nt_Name, ...)         a function made by a macro
 *   ".globl nt_Name\n"               one written in assembly
 *   W64_DATA ... crt_name[ = ;       data a program imports
 *
 * Prints a C file of declarations and one table entry for each.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const prefix[][2] = {
    {"k32", "kernel32"},
    {"nt", "ntdll"},
    {"bcp", "bcryptprimitives"},
    {"bcrypt", "bcrypt"},
    {"userenv", "userenv"},
    {"advapi32", "advapi32"},
    {"shell32", "shell32"},
    {"user32", "user32"},
    {"gdi32", "gdi32"},
    {"opengl32", "opengl32"},
    {"glu32", "glu32"},
    {"ws2", "ws2_32"},
    {"winmm", "winmm"},
    {"comctl32", "comctl32"},
    {"ole32", "ole32"},
    {"oleaut32", "oleaut32"},
    {"shlwapi", "shlwapi"},
    {"psapi", "psapi"},
    {"secur32", "secur32"},
    {"version", "version"},
    {"wininet", "wininet"},
    {"winhttp", "winhttp"},
    {"gdiplus", "gdiplus"},
    {"vulkan", "vulkan-1"},
    {"dsound", "dsound"},
    {"xaudio2", "xaudio2"},
    {"x3daudio", "x3daudio"},
    {"xapofx", "xapofx"},
    {"avrt", "avrt"},
    {"xinput", "xinput"},
    {"dinput8", "dinput8"},
    {"dinput", "dinput"},
    {"vcr", "vcruntime140"},
    {"msvcp", "msvcp"}, /* the C++ library: msvcp100 to msvcp140 */
    {"crt", "crt"},     /* the C runtime: msvcrt, ucrtbase, api-ms-win-crt-*, vcruntime140 */
    {"mscrt", "mscrt"}, /* where old msvcrt.dll differs from ucrt (searched first for msvcrt) */
};
#define NPREFIX (sizeof prefix / sizeof prefix[0])

struct export {
    int prefix;
    char *name;
    const char *path;
    bool data;
};

static struct export *ex;
static size_t nex;

/* Regex word and space characters (\w, \s), closely enough: bytes of
   UTF-8 sequences count as word characters (the sources' non-ASCII text is Hangul). */
static bool is_word(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

static bool is_space(unsigned char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

/* At p: PREFIX_NAME; on success the prefix index, the name's span, and
   the position after it. */
static int match_name(const char *p, const char **name, size_t *len, const char **after)
{
    for (size_t i = 0; i < NPREFIX; i++) {
        size_t pl = strlen(prefix[i][0]);
        if (strncmp(p, prefix[i][0], pl) || p[pl] != '_') continue;
        const char *n = p + pl + 1, *e = n;
        while (is_word(*e)) e++;
        if (e == n) continue;
        *name = n, *len = e - n, *after = e;
        return i;
    }
    return -1;
}

/* After the name: optional white space, then one of `ends`. */
static const char *match_end(const char *p, const char *ends)
{
    while (is_space(*p)) p++;
    return *p && strchr(ends, *p) ? p + 1 : NULL;
}

/* ^KEYWORD\b[^STOP]*?\bPREFIX_NAME\s*[END] at line start ls */
static const char *match_decl(const char *ls, const char *kw, const char *stop, const char *ends, int *pi,
                              const char **name, size_t *len)
{
    size_t kl = strlen(kw);
    if (strncmp(ls, kw, kl) || is_word(ls[kl])) return NULL;
    for (const char *p = ls + kl;; p++) {
        if (!is_word(p[-1]) && is_word(*p)) {
            const char *after, *end;
            int i = match_name(p, name, len, &after);
            if (i >= 0 && (end = match_end(after, ends))) {
                *pi = i;
                return end;
            }
        }
        if (!*p || strchr(stop, *p)) return NULL;
    }
}

/* ^[A-Z][A-Z0-9_]*\(PREFIX_NAME\s*[,)] at line start ls */
static const char *match_stub(const char *ls, int *pi, const char **name, size_t *len)
{
    if (!(*ls >= 'A' && *ls <= 'Z')) return NULL;
    const char *p = ls + 1;
    while ((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_') p++;
    if (*p != '(') return NULL;
    const char *after, *end;
    int i = match_name(p + 1, name, len, &after);
    if (i < 0 || !(end = match_end(after, ",)"))) return NULL;
    *pi = i;
    return end;
}

static void record(const char *path, int pi, const char *name, size_t len, bool data)
{
    const char *dll = prefix[pi][1];
    for (size_t i = 0; i < nex; i++) {
        if (strcmp(prefix[ex[i].prefix][1], dll) || strlen(ex[i].name) != len || memcmp(ex[i].name, name, len))
            continue;
        if (strcmp(ex[i].path, path))
            die("%s_%.*s is defined in %s and %s", prefix[pi][0], (int)len, name, ex[i].path, path);
        if (data) ex[i].data = true;
        return;
    }
    ex = xrealloc(ex, (nex + 1) * sizeof *ex);
    ex[nex++] = (struct export){pi, xstrndup(name, len), path, data};
}

static void scan(const char *path)
{
    const char *text = (const char *)read_file(path, NULL);
    const char *name, *end;
    size_t len;
    int pi;

    /* definitions: a body must follow before any ';' */
    for (const char *ls = text, *pos = text; ls; ls = strchr(ls, '\n') ? strchr(ls, '\n') + 1 : NULL) {
        if (ls < pos || !(end = match_decl(ls, "WINAPI", "(;=", "(", &pi, &name, &len))) continue;
        pos = end;
        const char *brace = strchr(end, '{'), *semi = strchr(end, ';');
        if (!brace || (semi && semi < brace)) continue;
        record(path, pi, name, len, false);
    }
    for (const char *ls = text, *pos = text; ls; ls = strchr(ls, '\n') ? strchr(ls, '\n') + 1 : NULL) {
        if (ls < pos || !(end = match_stub(ls, &pi, &name, &len))) continue;
        pos = end;
        record(path, pi, name, len, false);
    }
    static const char globl[] = "\".globl ";
    for (const char *p = text; (p = strstr(p, globl));) {
        const char *after;
        p += sizeof globl - 1;
        pi = match_name(p, &name, &len, &after);
        if (pi >= 0 && after[0] == '\\' && after[1] == 'n' && after[2] == '"') {
            record(path, pi, name, len, false);
            p = after + 3;
        }
    }
    for (const char *ls = text, *pos = text; ls; ls = strchr(ls, '\n') ? strchr(ls, '\n') + 1 : NULL) {
        if (ls < pos || !(end = match_decl(ls, "W64_DATA", ";=(", "[=;", &pi, &name, &len))) continue;
        pos = end;
        record(path, pi, name, len, true);
    }
}

static int by_symbol(const void *a, const void *b)
{
    const struct export *x = a, *y = b;
    char *s = xasprintf("%s_%s", prefix[x->prefix][0], x->name), *t = xasprintf("%s_%s", prefix[y->prefix][0], y->name);
    int c = strcmp(s, t);
    free(s), free(t);
    return c;
}

static int by_dll(const void *a, const void *b)
{
    const struct export *x = a, *y = b;
    int c = strcmp(prefix[x->prefix][1], prefix[y->prefix][1]);
    return c ? c : strcmp(x->name, y->name);
}

int main(int argc, char **argv)
{
    tool_name = "w64exports";
    for (int i = 1; i < argc; i++) scan(argv[i]);
    printf("/* made by tools/w64exports.c from the sources in user/w64; do not edit */\n");
    qsort(ex, nex, sizeof *ex, by_symbol);
    for (size_t i = 0; i < nex; i++) printf("extern void %s_%s(void);\n", prefix[ex[i].prefix][0], ex[i].name);
    printf("static const struct w64_export w64_exports[] = {\n");
    qsort(ex, nex, sizeof *ex, by_dll);
    for (size_t i = 0; i < nex; i++)
        printf("    {\"%s\", \"%s\", (void *)%s_%s, %d},\n", prefix[ex[i].prefix][1], ex[i].name, prefix[ex[i].prefix][0],
               ex[i].name, ex[i].data);
    printf("};\n");
    return 0;
}
