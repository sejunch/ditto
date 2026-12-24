/*
 * fileops.h: what the file manager (dfiles) does to files, without
 * anything about windows: listing a folder, copying and moving whole
 * trees, the trash (the freedesktop.org layout, ~/.local/share/Trash, so
 * Linux programs on the same disk agree), and telling what a file is.
 * The tests use it directly (user/tests/fileops.c).
 *
 * Calls return 0 or -errno.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_FILEOPS_H
#define DITTO_WIN_FILEOPS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#define FO_NAME_MAX 256
#define FO_PATH_MAX 1024

struct fentry {
    char name[FO_NAME_MAX];
    bool dir, link, exec;
    off_t size;
    time_t mtime;
    mode_t mode;
};

enum fo_kind { FK_DIR, FK_TEXT, FK_IMAGE, FK_EXEC, FK_HAN, FK_OTHER, FK_APPIMAGE };

/* The folder's entries, folders first, then by name (Latin letters
 * without case); `.` and `..` left out, and names starting with `.` unless
 * `hidden`.  *out is malloc'd; returns the count or -errno. */
int fo_list(const char *dir, bool hidden, struct fentry **out);

/* `dir/name`, or if that exists `dir/name (2)`, `(3)`... keeping an
 * extension at the end: "보고서 (2).txt".  out gets the name only. */
void fo_unique(const char *dir, const char *name, char *out, size_t outlen);

/* Copy (folders with everything in them) or move src into the folder
 * dstdir, under a name that isn't taken there; `made` (may be NULL) gets
 * the new path.  Moving across disks copies, then removes.  Copying a
 * folder into itself is EINVAL. */
int fo_copy(const char *src, const char *dstdir, char *made, size_t madelen);
int fo_move(const char *src, const char *dstdir, char *made, size_t madelen);
int fo_rename(const char *path, const char *newname);
int fo_mkdir(const char *dir, const char *name, char *made, size_t madelen);
/* Delete a file or a whole folder for good. */
int fo_remove_all(const char *path);

/* The trash, under home. */
void fo_trash_dir(const char *home, char *out, size_t outlen);      /* .../Trash/files */
int fo_trash(const char *home, const char *path);
/* Put a trashed item (its name in Trash/files) back where it was. */
int fo_restore(const char *home, const char *name, char *made, size_t madelen);
/* Where a trashed item came from, or "" when not known. */
void fo_trash_origin(const char *home, const char *name, char *out, size_t outlen);
int fo_empty_trash(const char *home);

enum fo_kind fo_kind(const char *path, const struct fentry *e);
/* "1.5 KB", "12 MB"... */
void fo_size_text(off_t n, char *out, size_t outlen);
/* a/b joined, without a doubled slash */
void fo_join(const char *a, const char *b, char *out, size_t outlen);
/* The folder above (/ stays /). */
void fo_parent(const char *path, char *out, size_t outlen);

#endif
