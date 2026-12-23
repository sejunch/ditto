/*
 * conf.h: the files settings are kept in, "key = value" a line.
 *
 *     # a comment
 *     display.theme = dark
 *
 * Lines that are not settings (comments, blank lines) stay where they are
 * when the file is written again, and a changed key keeps its place, so a
 * file a person edited by hand stays readable.  Writing goes to a new file
 * that then replaces the old one, so a crash never leaves half a file.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SETTINGS_CONF_H
#define DITTO_SETTINGS_CONF_H

#include <stdbool.h>
#include <stddef.h>

struct conf_line {
    char *key;                  /* NULL for a comment or a blank line */
    char *value;                /* the whole line when key is NULL */
};

struct conf {
    struct conf_line *v;
    int n, cap;
};

/* Read path; a missing file is an empty conf (true).  false only when it
 * is there but cannot be read. */
bool conf_load(struct conf *c, const char *path);
void conf_free(struct conf *c);
const char *conf_get(const struct conf *c, const char *key);
/* Set key (value NULL takes it out). */
void conf_set(struct conf *c, const char *key, const char *value);
/* Write it to path (making the folder if need be) with the given mode. */
bool conf_save(const struct conf *c, const char *path, int mode);

/* Write text to path the same safe way: a new file, then rename. */
bool file_put(const char *path, const char *text, int mode);
/* A whole small file (malloc'd, NUL-terminated), or NULL. */
char *file_get(const char *path, size_t *len);
/* mkdir -p for the folder path is in. */
bool make_parent(const char *path);

#endif
