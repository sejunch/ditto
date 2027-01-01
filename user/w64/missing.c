/*
 * missing.c: winrun --missing PROGRAM.exe
 *
 * Everything a Windows program needs that winrun doesn't provide yet, in
 * one list: the program's imports (and its delay-loaded ones), DLL by
 * DLL, and the same for each DLL of its own it brings in its folder,
 * followed as far as they go.  Each import is one of
 *
 *   - provided: winrun has it (a 32-bit program's also needs its
 *     arguments' signature in pe32.c, to be passed to 64-bit code);
 *   - missing: winrun has the DLL but not the function;
 *   - in a missing DLL: neither winrun nor the program's folder has it.
 *
 * The program isn't run, so this works for any .exe or .dll, 32- or
 * 64-bit, and lists in one go what running would find one at a time.
 * The output is short enough to photograph; "> file" keeps it.  The exit
 * status is 0 when nothing is missing, 1 when something is, 2 when the
 * file can't be read.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "pe.h"
#include "w64.h"
#include "pe32.h"

static int en;

#define T(ko, e) (en ? (e) : (ko))

struct pefile {
    uint8_t *d;
    size_t n;
    int pe32;
    uint64_t base;
    const struct pe_section *sec;
    int nsec;
    struct pe_dirent imp, delay;
};

static int load(const char *path, struct pefile *f)
{
    memset(f, 0, sizeof *f);
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    struct stat st;
    if (fstat(fileno(fp), &st) < 0 || st.st_size < 0x200 || st.st_size > (1l << 31)) {
        fclose(fp);
        return 0;
    }
    f->n = (size_t)st.st_size;
    f->d = malloc(f->n);
    if (!f->d || fread(f->d, 1, f->n, fp) != f->n) {
        fclose(fp);
        free(f->d);
        f->d = NULL;
        return 0;
    }
    fclose(fp);
    uint32_t pe = *(const uint32_t *)(f->d + 0x3c);
    if (f->d[0] != 'M' || f->d[1] != 'Z' || pe > f->n - 24 - 240 || memcmp(f->d + pe, "PE\0\0", 4)) return 0;
    const struct pe_file *fh = (const void *)(f->d + pe + 4);
    const uint8_t *o = (const uint8_t *)(fh + 1);
    uint16_t magic = *(const uint16_t *)o;
    uint32_t ndirs, at;
    if (magic == 0x10b) f->pe32 = 1, f->base = *(const uint32_t *)(o + 28), ndirs = *(const uint32_t *)(o + 92), at = 96;
    else if (magic == 0x20b) f->base = *(const uint64_t *)(o + 24), ndirs = *(const uint32_t *)(o + 108), at = 112;
    else return 0;
    const struct pe_dirent *dir = (const void *)(o + at);
    if (ndirs > PE_DIR_IMPORT) f->imp = dir[PE_DIR_IMPORT];
    if (ndirs > PE_DIR_DELAY_IMPORT) f->delay = dir[PE_DIR_DELAY_IMPORT];
    f->sec = (const void *)(o + fh->size_of_optional_header);
    f->nsec = fh->number_of_sections;
    if ((const uint8_t *)(f->sec + f->nsec) > f->d + f->n) return 0;
    return 1;
}

/* the file's bytes at an RVA, n of them, or NULL */
static const uint8_t *at(const struct pefile *f, uint32_t rva, uint32_t n)
{
    for (int i = 0; i < f->nsec; i++) {
        const struct pe_section *s = &f->sec[i];
        uint32_t len = s->virtual_size > s->size_of_raw_data ? s->virtual_size : s->size_of_raw_data;
        if (rva < s->virtual_address || rva - s->virtual_address >= len) continue;
        uint64_t off = (uint64_t)s->pointer_to_raw_data + (rva - s->virtual_address);
        if (rva - s->virtual_address + n > s->size_of_raw_data || off + n > f->n) return NULL;
        return f->d + off;
    }
    return rva + n <= f->n && rva < 0x1000 ? f->d + rva : NULL;     /* the headers */
}

static const char *str_at(const struct pefile *f, uint32_t rva)
{
    const uint8_t *p = at(f, rva, 1);
    if (!p) return NULL;
    size_t left = f->n - (size_t)(p - f->d);
    return memchr(p, 0, left < 512 ? left : 512) ? (const char *)p : NULL;
}

/* the DLL's file in the program's folder (any case), malloc'd, or NULL */
static char *in_folder(const char *dir, const char *dll)
{
    DIR *d = opendir(dir);
    if (!d) return NULL;
    struct dirent *e;
    char *r = NULL;
    while ((e = readdir(d)))
        if (!strcasecmp(e->d_name, dll)) {
            if (asprintf(&r, "%s/%s", dir, e->d_name) < 0) r = NULL;
            break;
        }
    closedir(d);
    return r;
}

/* ---- the walk ---- */

#define MAXMOD 256
static char *queue[MAXMOD], *seen_key[MAXMOD];
static int nqueue, nseen;
static int total_missing, total_nosig, total_dlls, modules;
static char missing_dlls[4096], seen_dlls[4096];

static int seen(const char *key)
{
    for (int i = 0; i < nseen; i++)
        if (!strcmp(seen_key[i], key)) return 1;
    return 0;
}

static void enqueue(const char *path, const char *key)
{
    if (seen(key) || nqueue >= MAXMOD || nseen >= MAXMOD) return;
    seen_key[nseen++] = strdup(key);
    queue[nqueue++] = strdup(path);
}

struct list {
    char text[1600];
    int n;
};

static void add(struct list *l, const char *s)
{
    size_t k = strlen(l->text);
    if (k + strlen(s) + 8 < sizeof l->text) snprintf(l->text + k, sizeof l->text - k, "%s%s", l->n ? ", " : "", s);
    else if (!strstr(l->text, "...")) snprintf(l->text + k, sizeof l->text - k, ", ...");
    l->n++;
}

/* one DLL's import list: names (or ordinals) from thunks of 4 or 8 bytes */
static void one_dll(const struct pefile *f, const char *dir, const char *dll, uint32_t thunks, int delay)
{
    char key[64];
    w64_dll_base(dll, key, sizeof key);
    char *own = in_folder(dir, dll);
    int from_winrun = !strncmp(key, "msvcp", 5) && own ? 0 : w64_known_dll(key);
    int nf = 0;
    struct list miss = { "", 0 }, nosig = { "", 0 };
    uint32_t step = f->pe32 ? 4 : 8;
    for (uint32_t t = thunks;; t += step) {
        const uint8_t *p = at(f, t, step);
        if (!p) break;
        uint64_t v = f->pe32 ? *(const uint32_t *)p : *(const uint64_t *)p;
        if (!v) break;
        nf++;
        if (!from_winrun) continue;
        int by_ord = f->pe32 ? (v & 0x80000000u) != 0 : (v >> 63) != 0;
        char name[300];
        uint32_t ord = 0;
        if (by_ord) {
            ord = (uint32_t)(v & 0xffff);
            snprintf(name, sizeof name, "#%u", ord);
        } else {
            const char *s = str_at(f, (uint32_t)v + 2);
            if (!s) break;
            snprintf(name, sizeof name, "%s", s);
        }
        int state = f->pe32 ? pe32_import_state(dll, by_ord ? NULL : name, ord) : w64_provides(key, name) ? 2 : 0;
        if (state == 0) add(&miss, name);
        else if (state == 1) add(&nosig, name);
    }
    const char *how = delay ? T(" (늦게 불러옴)", " (delay-loaded)") : "";
    if (!from_winrun) {
        if (own) {
            char k2[64];
            w64_dll_base(own, k2, sizeof k2);
            if (!seen(k2)) printf(T("  %s%s: 프로그램 폴더의 DLL, 아래에서 따로 봅니다\n",
                                    "  %s%s: the program's own DLL, looked at below\n"), dll, how);
            enqueue(own, k2);
        } else {
            printf(T("  %s%s: DLL이 없습니다 (Ditto에도 프로그램 폴더에도) — 함수 %d개\n",
                     "  %s%s: DLL not found (neither in Ditto nor in the program's folder), %d functions\n"),
                   dll, how, nf);
            if (!strcmp(key, "d3d11") || !strcmp(key, "dxgi") || !strcmp(key, "d3d9") || !strcmp(key, "d3d10core"))
                printf(T("    (Direct3D: DXVK의 %s.dll을 프로그램 옆에 두면 됩니다, docs/graphics.md)\n",
                         "    (Direct3D: put DXVK's %s.dll beside the program, docs/graphics.md)\n"), key);
            char mark[80];
            snprintf(mark, sizeof mark, "%s,", key);
            if (!strstr(seen_dlls, mark)) {
                total_dlls++;
                if (strlen(seen_dlls) + strlen(mark) < sizeof seen_dlls) strcat(seen_dlls, mark);
                size_t k = strlen(missing_dlls);
                if (k + strlen(dll) + 3 < sizeof missing_dlls)
                    snprintf(missing_dlls + k, sizeof missing_dlls - k, "%s%s", k ? ", " : "", dll);
            }
        }
    } else if (miss.n || nosig.n) {
        if (miss.n)
            printf(T("  %s%s: 함수 %d개 중 없는 것 %d개: %s\n", "  %s%s: %d functions, %d missing: %s\n"), dll, how, nf,
                   miss.n, miss.text);
        if (nosig.n)
            printf(T("  %s%s: 32비트로 넘기는 법을 아직 모르는 것 %d개: %s\n",
                     "  %s%s: %d not yet passed from 32-bit code: %s\n"), dll, how, nosig.n, nosig.text);
        total_missing += miss.n;
        total_nosig += nosig.n;
    }
    free(own);
}

static int one_module(const char *path, const char *dir, int want_pe32)
{
    struct pefile f;
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    if (!load(path, &f)) {
        printf(T("[%s] 윈도우 프로그램이나 DLL로 읽을 수 없습니다\n", "[%s] can't be read as a Windows program or DLL\n"), b);
        free(f.d);
        return 0;
    }
    modules++;
    printf("[%s] %s\n", b, f.pe32 ? T("32비트", "32-bit") : T("64비트", "64-bit"));
    if (want_pe32 >= 0 && f.pe32 != want_pe32)
        printf(T("  이 DLL은 프로그램과 비트 수가 달라 쓸 수 없습니다\n",
                 "  this DLL's bitness differs from the program's: it can't be used\n"));
    int before = total_missing + total_nosig + total_dlls;
    if (f.imp.rva)
        for (uint32_t r = f.imp.rva;; r += 20) {
            const struct pe_import *im = (const void *)at(&f, r, 20);
            if (!im || (!im->name && !im->first_thunk)) break;
            const char *dll = str_at(&f, im->name);
            if (!dll) break;
            one_dll(&f, dir, dll, im->original_first_thunk ? im->original_first_thunk : im->first_thunk, 0);
        }
    if (f.delay.rva)
        for (uint32_t r = f.delay.rva;; r += 32) {
            const struct pe_delay *dl = (const void *)at(&f, r, 32);
            if (!dl || !dl->dll_name) break;
            /* attributes bit 0: RVAs; old linkers wrote addresses */
            uint32_t sub = dl->attributes & 1 ? 0 : (uint32_t)f.base;
            const char *dll = str_at(&f, dl->dll_name - sub);
            if (!dll) break;
            one_dll(&f, dir, dll, dl->import_name_table - sub, 1);
        }
    if (total_missing + total_nosig + total_dlls == before) printf(T("  빠진 것 없음\n", "  nothing missing\n"));
    int pe32 = f.pe32;
    free(f.d);
    return pe32 + 1;
}

int w64_missing_main(int argc, char **argv)
{
    const char *l = getenv("LANG");
    en = l && !strncmp(l, "en", 2);
    if (argc < 1) {
        fprintf(stderr, T("사용법: winrun --missing 프로그램.exe [DLL...]\n", "usage: winrun --missing PROGRAM.exe [DLL...]\n"));
        return 2;
    }
    char *abs = realpath(argv[0], NULL);
    if (!abs) {
        perror(argv[0]);
        return 2;
    }
    char *dir = strdup(abs);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    time_t t = time(NULL);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&t));
    printf(T("winrun --missing %s (%s)\n", "winrun --missing %s (%s)\n"), abs, when);
    char key[64];
    w64_dll_base(abs, key, sizeof key);
    enqueue(abs, key);
    for (int i = 1; i < argc; i++) {                    /* more the program loads itself (LoadLibrary) */
        char *p = realpath(argv[i], NULL);
        if (!p) continue;
        w64_dll_base(p, key, sizeof key);
        enqueue(p, key);
        free(p);
    }
    int want = -1;
    for (int i = 0; i < nqueue; i++) {
        int r = one_module(queue[i], dir, want);
        if (i == 0 && r) want = r - 1;
        if (i == 0 && !r) return 2;
    }
    printf(T("요약: 없는 함수 %d개, 없는 DLL %d개%s%s, 32비트로 넘기는 법을 모르는 함수 %d개 (본 모듈 %d개)\n",
             "summary: %d missing functions, %d missing DLLs%s%s, %d functions not yet passed from 32-bit code (%d modules)\n"),
           total_missing, total_dlls, *missing_dlls ? " — " : "", missing_dlls, total_nosig, modules);
    return total_missing || total_dlls || total_nosig ? 1 : 0;
}
