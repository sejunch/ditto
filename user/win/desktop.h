/*
 * desktop.h: reading the .desktop files that installed Linux programs
 * bring (freedesktop's Desktop Entry), for the launcher's tiles.
 *
 * A file gives a tile when its [Desktop Entry] says Type=Application and
 * neither NoDisplay nor Hidden is true, and it has a Name and an Exec.
 * The name is Name[ko] when there is one.  The words it is found by are
 * its names, GenericName, Keywords and the program's own name.  Exec loses
 * its field codes (%f %U and the like, which a launcher with no file to
 * open drops) and Terminal=true asks for a terminal around it.
 *
 * Header-only, so the launcher (user/win/server.c) and its test
 * (user/tests/desktop.c) share it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_DESKTOP_H
#define DITTO_WIN_DESKTOP_H

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct desktop_entry {
    char name[64];
    char keys[256];
    char exec[256];
    bool terminal;
};

static inline void desktop_trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
}

static inline void desktop_append(char *dst, size_t len, const char *s)
{
    size_t n = strlen(dst);
    if (n && n + 1 < len) dst[n++] = ' ', dst[n] = 0;
    for (; *s && n + 1 < len; s++) dst[n++] = *s == ';' ? ' ' : *s;
    dst[n] = 0;
}

/* Exec without its field codes: %% stays a %, other %x go. */
static inline void desktop_exec(const char *in, char *out, size_t len)
{
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < len; p++) {
        if (*p == '%' && p[1]) {
            if (p[1] == '%') out[n++] = '%';
            p++;
            continue;
        }
        out[n++] = *p;
    }
    out[n] = 0;
    while (n && out[n - 1] == ' ') out[--n] = 0;
}

/* Parse one file's text; true when it makes a tile. */
static inline bool desktop_parse(const char *text, struct desktop_entry *e)
{
    memset(e, 0, sizeof *e);
    char name[64] = "", name_ko[64] = "", exec[256] = "", type[32] = "";
    char generic[64] = "", keywords[128] = "", line[512];
    bool in_entry = false, hidden = false;
    const char *p = text;
    while (*p) {
        size_t k = 0;
        while (*p && *p != '\n' && k + 1 < sizeof line) line[k++] = *p++;
        while (*p && *p != '\n') p++;
        if (*p) p++;
        line[k] = 0;
        desktop_trim(line);
        if (line[0] == '[') {
            in_entry = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_entry || !line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        desktop_trim(key);
        while (*val == ' ') val++;
        if (!strcmp(key, "Name")) snprintf(name, sizeof name, "%s", val);
        else if (!strcmp(key, "Name[ko]") || (!name_ko[0] && !strcmp(key, "Name[ko_KR]")))
            snprintf(name_ko, sizeof name_ko, "%s", val);
        else if (!strcmp(key, "Exec")) snprintf(exec, sizeof exec, "%s", val);
        else if (!strcmp(key, "Type")) snprintf(type, sizeof type, "%s", val);
        else if (!strcmp(key, "GenericName") || !strcmp(key, "GenericName[ko]"))
            desktop_append(generic, sizeof generic, val);
        else if (!strcmp(key, "Keywords") || !strcmp(key, "Keywords[ko]")) desktop_append(keywords, sizeof keywords, val);
        else if ((!strcmp(key, "NoDisplay") || !strcmp(key, "Hidden")) && !strcmp(val, "true")) hidden = true;
        else if (!strcmp(key, "Terminal")) e->terminal = !strcmp(val, "true");
    }
    if (hidden || strcmp(type, "Application") || !name[0] || !exec[0]) return false;
    snprintf(e->name, sizeof e->name, "%s", name_ko[0] ? name_ko : name);
    desktop_exec(exec, e->exec, sizeof e->exec);
    if (!e->exec[0]) return false;
    desktop_append(e->keys, sizeof e->keys, name);
    if (name_ko[0]) desktop_append(e->keys, sizeof e->keys, name_ko);
    if (generic[0]) desktop_append(e->keys, sizeof e->keys, generic);
    if (keywords[0]) desktop_append(e->keys, sizeof e->keys, keywords);
    char prog[64];
    size_t i = 0;
    const char *x = e->exec, *slash = x;
    for (const char *q = x; *q && *q != ' '; q++)
        if (*q == '/') slash = q + 1;
    for (; slash[i] && slash[i] != ' ' && i + 1 < sizeof prog; i++) prog[i] = slash[i];
    prog[i] = 0;
    desktop_append(e->keys, sizeof e->keys, prog);
    return true;
}

#endif
