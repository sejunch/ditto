/*
 * shlink.h: a shortcut's contents, and its .lnk file (shlink.c), shared
 * by the ShellLink objects of 64-bit (shlink.c) and 32-bit (pe32.c)
 * programs.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_SHLINK_H
#define W64_SHLINK_H

#include "w64.h"

#define SHLINK_MAX 1024     /* characters a string, its NUL included */
enum { SHLINK_PATH, SHLINK_DESC, SHLINK_DIR, SHLINK_ARGS, SHLINK_ICON, SHLINK_RELPATH, SHLINK_FIELDS };

struct shlink {
    WCHAR text[SHLINK_FIELDS][SHLINK_MAX];
    int icon_index, show;
    WORD hotkey;
};

extern const uint8_t shlink_clsid[16], shlink_iid_w[16], shlink_iid_a[16], shlink_iid_file[16],
    shlink_iid_persist[16], shlink_iid_unknown[16];

void shlink_set(struct shlink *l, int field, const WCHAR *v);
void shlink_set_a(struct shlink *l, int field, const char *v);
void shlink_get(const struct shlink *l, int field, WCHAR *buf, int cap);
void shlink_get_a(const struct shlink *l, int field, char *buf, int cap);
LONG shlink_save(const struct shlink *l, const WCHAR *file);       /* an HRESULT */
LONG shlink_load(struct shlink *l, const WCHAR *file);
LONG shlink_create64(const void *iid, void **out);
void shlink_find_data(const struct shlink *l, void *fd);              /* WIN32_FIND_DATAW of the target */

#endif
