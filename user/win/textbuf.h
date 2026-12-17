/*
 * textbuf.h: the text being edited in dedit, the text editor, without
 * anything about windows: lines of UTF-8, inserting and deleting, undo and
 * redo, finding and replacing.  The tests use it directly
 * (user/tests/textbuf.c).
 *
 * A position is a line and a byte offset in it, always at the start of a
 * character.  Text with newlines in it may be inserted anywhere.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_TEXTBUF_H
#define DITTO_WIN_TEXTBUF_H

#include <stdbool.h>
#include <stddef.h>

typedef struct { int line, col; } tpos;

typedef struct {
    char *s;
    int len, cap;
} tline;

struct tb_undo;

typedef struct {
    tline *l;
    int n, cap;
    bool crlf;                  /* the file had \r\n: saved the same way */
    bool final_newline;         /* the file ended with a newline */
    /* undo: records [0, upos) are done, [upos, nu) can be redone */
    struct tb_undo *u;
    int nu, capu, upos;
    int group, next_group;
    int saved_upos;             /* upos when last saved, -1 if unreachable */
} tbuf;

static inline int tpos_cmp(tpos a, tpos b)
{
    return a.line != b.line ? (a.line < b.line ? -1 : 1) : (a.col < b.col ? -1 : a.col > b.col);
}

void tb_init(tbuf *b);                      /* one empty line */
void tb_free(tbuf *b);
/* Replace everything with this text (undo history is cleared). */
void tb_load(tbuf *b, const char *data, size_t len);
/* The whole text as it is saved (newlines as the file had them). */
char *tb_save_text(const tbuf *b, size_t *len);
/* The text between two positions, with \n for line ends (malloc'd). */
char *tb_text(const tbuf *b, tpos a, tpos e, size_t *len);
size_t tb_size(const tbuf *b);

/* Start a new undo step: what is done until the next call is undone at
 * once.  Without a call, edits join the step before (typing a word). */
void tb_step(tbuf *b);
/* Insert at `at`; returns the position after the inserted text. */
tpos tb_insert(tbuf *b, tpos at, const char *s, size_t len);
/* Delete from a to e (either order). */
void tb_delete(tbuf *b, tpos a, tpos e);
/* Undo or redo one step; the cursor goes where the change was. */
bool tb_undo(tbuf *b, tpos *cur);
bool tb_redo(tbuf *b, tpos *cur);
bool tb_can_undo(const tbuf *b);
bool tb_can_redo(const tbuf *b);
bool tb_modified(const tbuf *b);
void tb_mark_saved(tbuf *b);

/* Moving by characters and words; false at the ends. */
bool tb_left(const tbuf *b, tpos *p);
bool tb_right(const tbuf *b, tpos *p);
tpos tb_word_left(const tbuf *b, tpos p);
tpos tb_word_right(const tbuf *b, tpos p);
/* The word (letters, digits, _ or Hangul) around p, for double clicks. */
void tb_word_at(const tbuf *b, tpos p, tpos *a, tpos *e);
tpos tb_clamp(const tbuf *b, tpos p);       /* inside the text, on a character */
tpos tb_end(const tbuf *b);

/* Find `needle` (no newlines) from `from`, wrapping around; *a and *e get
 * the match.  icase folds ASCII letters only. */
bool tb_find(const tbuf *b, const char *needle, tpos from, bool forward, bool icase, tpos *a, tpos *e);
/* Replace every match, as one undo step; returns how many. */
int tb_replace_all(tbuf *b, const char *needle, const char *with, bool icase);

#endif
