/*
 * rsrc.h: a module's resource directory (rsrc.c), for the 64-bit
 * functions and pe32.c's 32-bit ones.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_RSRC_H
#define W64_RSRC_H

#include <stdint.h>

struct w64_rsrc {
    const uint8_t *root;            /* the directory's start, or NULL: none */
    uint32_t size;
};

struct w64_rsrc_key {
    uint32_t id;                    /* when w and a are NULL */
    const WCHAR *w;
    const char *a;
};

#define W64_RESOURCE_ENUM_LN 1
#define W64_RESOURCE_ENUM_MUI 2

/* the resources of an image mapped at base: 0 if it has none */
int w64_rsrc_at(const void *base, uint64_t image_size, struct w64_rsrc *r);
/* FindResourceEx: the data entry, or NULL with the error set.  type and
 * name as the program gives them (wide: UTF-16, else ANSI) */
const void *w64_rsrc_find(const struct w64_rsrc *r, const void *type, const void *name, WORD lang, int wide);
/* One call of visit for each type (level 0), name of a type (1) or
 * language of a name (2): a string s (a NUL-terminated copy, gone after
 * the call) or the number id; lang for languages.  visit returns 0 to
 * stop.  Returns 1 when all were visited, else 0 with the error set. */
typedef int (*w64_rsrc_visit)(void *ctx, const WCHAR *s, uint32_t id, WORD lang);
int w64_rsrc_enum(const struct w64_rsrc *r, int level, const void *type, const void *name, int wide, DWORD flags,
                  WORD lang, w64_rsrc_visit visit, void *ctx);

#endif
