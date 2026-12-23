/*
 * mkimports: import libraries for a Windows program that winrun runs.
 *
 *   mkimports EXPORTS_INC OBJ_DIR OUT_DIR
 *
 * Looks at what the objects in OBJ_DIR use and do not define (llvm-nm),
 * finds each name in winrun's export table (build/user/w64/exports.inc,
 * made by tools/w64exports.c) and writes one .def and one import library
 * (llvm-dlltool) per DLL into OUT_DIR.  A name winrun does not export is
 * an error: the program would stop at load time on Ditto anyway.  Used by
 * ports/quake/build.sh and ports/ioq3/build.sh.
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* when winrun exports a name from more than one DLL, the first DLL here
   wins; the second column is the DLL the program imports it from */
static const char *const ORDER[][2] = {
    {"opengl32", "opengl32"}, {"ws2_32", "wsock32"}, {"winmm", "winmm"},       {"comctl32", "comctl32"},
    {"user32", "user32"},     {"gdi32", "gdi32"},    {"kernel32", "kernel32"}, {"advapi32", "advapi32"},
    {"shell32", "shell32"},   {"psapi", "psapi"},    {"mscrt", "msvcrt"},      {"crt", "msvcrt"},
};
#define NORDER (sizeof ORDER / sizeof ORDER[0])

struct strs {
    char **v;
    size_t n, cap;
};

static void add(struct strs *s, const char *p, size_t n)
{
    if (s->n == s->cap) s->v = xrealloc(s->v, (s->cap = s->cap ? s->cap * 2 : 256) * sizeof *s->v);
    s->v[s->n++] = xstrndup(p, n);
}

/* sort and drop repeats */
static void uniq(struct strs *s)
{
    if (!s->n) return;
    qsort(s->v, s->n, sizeof *s->v, cmp_strp);
    size_t k = 1;
    for (size_t i = 1; i < s->n; i++) {
        if (strcmp(s->v[i], s->v[k - 1])) s->v[k++] = s->v[i];
        else free(s->v[i]);
    }
    s->n = k;
}

static bool in(const struct strs *s, const char *name)
{
    return s->n && bsearch(&name, s->v, s->n, sizeof *s->v, cmp_strp);
}

static bool is_word(int c) { return isalnum(c) || c == '_'; }

/* the "name" of each {"group", "name", ...} in the table, per group of ORDER */
static void read_exports(const char *inc, struct strs *have)
{
    size_t n;
    char *t = (char *)read_file(inc, &n);
    for (char *p = t; (p = strstr(p, "{\""));) {
        char *g = p + 2, *ge = g;
        p += 2;
        while (is_word((unsigned char)*ge)) ge++;
        if (ge == g || strncmp(ge, "\", \"", 4)) continue;
        char *nm = ge + 4, *ne = nm;
        while (is_word((unsigned char)*ne)) ne++;
        if (ne == nm || *ne != '"') continue;
        for (size_t i = 0; i < NORDER; i++)
            if (strlen(ORDER[i][0]) == (size_t)(ge - g) && !strncmp(ORDER[i][0], g, ge - g)) add(&have[i], nm, ne - nm);
        p = ne;
    }
    free(t);
    for (size_t i = 0; i < NORDER; i++) uniq(&have[i]);
}

/* the names an object uses (U) and the ones it defines for others */
static void read_symbols(const char *obj, struct strs *undef, struct strs *def)
{
    char *cmd = xasprintf("llvm-nm '%s'", obj);
    FILE *f = popen(cmd, "r");
    if (!f) die_errno("llvm-nm");
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        char *w[4];
        int n = 0;
        for (char *s = strtok(line, " \t\r\n"); s && n < 4; s = strtok(NULL, " \t\r\n")) w[n++] = s;
        if (n == 2 && !strcmp(w[0], "U")) add(undef, w[1], strlen(w[1]));
        /* a file's static functions (lower-case kinds) do not count */
        else if (n == 3 && w[1][0] && isupper((unsigned char)w[1][0]) && !w[1][1]) add(def, w[2], strlen(w[2]));
    }
    int st = pclose(f);
    if (st == -1 || !WIFEXITED(st) || WEXITSTATUS(st)) die("llvm-nm failed on %s", obj);
    free(cmd);
}

int main(int argc, char **argv)
{
    tool_name = "mkimports";
    if (argc != 4) {
        fprintf(stderr, "usage: mkimports EXPORTS_INC OBJ_DIR OUT_DIR\n");
        return 2;
    }
    const char *inc = argv[1], *objdir = argv[2], *out = argv[3];
    struct strs have[NORDER] = {{0}};
    read_exports(inc, have);

    struct strs objs = {0}, undef = {0}, def = {0};
    DIR *d = opendir(objdir);
    if (!d) die_errno("%s", objdir);
    for (struct dirent *e; (e = readdir(d));)
        if (ends_with(e->d_name, ".obj")) {
            char *p = xasprintf("%s/%s", objdir, e->d_name);
            add(&objs, p, strlen(p));
            free(p);
        }
    closedir(d);
    uniq(&objs);
    for (size_t i = 0; i < objs.n; i++) read_symbols(objs.v[i], &undef, &def);
    uniq(&def);
    struct strs need = {0};
    for (size_t i = 0; i < undef.n; i++) {
        if (in(&def, undef.v[i])) continue;
        const char *n = undef.v[i];
        if (!strncmp(n, "__imp_", 6)) n += 6;
        add(&need, n, strlen(n));
    }
    uniq(&need);

    /* each name to the first DLL of ORDER that has it */
    struct strs per[NORDER] = {{0}}, missing = {0};
    for (size_t i = 0; i < need.n; i++) {
        size_t g = 0;
        while (g < NORDER && !in(&have[g], need.v[i])) g++;
        if (g == NORDER) {
            add(&missing, need.v[i], strlen(need.v[i]));
            continue;
        }
        /* the import DLL: the first group of ORDER naming the same DLL
           collects the names of all the groups that share it */
        size_t first = 0;
        while (strcmp(ORDER[first][1], ORDER[g][1])) first++;
        add(&per[first], need.v[i], strlen(need.v[i]));
    }
    if (missing.n) {
        fprintf(stderr, "mkimports: winrun does not export:");
        for (size_t i = 0; i < missing.n; i++) fprintf(stderr, " %s", missing.v[i]);
        fprintf(stderr, "\n");
        return 1;
    }
    if (mkdir(out, 0755) && errno != EEXIST) die_errno("%s", out);

    /* the DLLs in the order of their names */
    size_t idx[NORDER], ndll = 0;
    for (size_t i = 0; i < NORDER; i++)
        if (per[i].n) {
            uniq(&per[i]);
            size_t k = ndll++;
            while (k && strcmp(ORDER[idx[k - 1]][1], ORDER[i][1]) > 0) idx[k] = idx[k - 1], k--;
            idx[k] = i;
        }
    struct buf summary = {0};
    for (size_t k = 0; k < ndll; k++) {
        size_t i = idx[k];
        const char *dll = ORDER[i][1];
        char *def_path = xasprintf("%s/%s.def", out, dll), *lib = xasprintf("%s/%s.lib", out, dll);
        FILE *f = fopen(def_path, "w");
        if (!f) die_errno("%s", def_path);
        fprintf(f, "LIBRARY %s.dll\nEXPORTS\n", dll);
        for (size_t j = 0; j < per[i].n; j++) fprintf(f, "%s\n", per[i].v[j]);
        if (fclose(f)) die_errno("%s", def_path);
        char *cmd = xasprintf("llvm-dlltool -m i386:x86-64 -d '%s' -l '%s'", def_path, lib);
        int st = system(cmd);
        if (st == -1 || !WIFEXITED(st) || WEXITSTATUS(st)) die("llvm-dlltool failed on %s", def_path);
        buf_printf(&summary, "%s%s %zu", k ? ", " : "", dll, per[i].n);
        free(cmd), free(def_path), free(lib);
    }
    printf("  IMPORTS  %s\n", summary.data ? (char *)summary.data : "");
    return 0;
}
