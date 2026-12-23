/*
 * ui.h: small pieces the desktop apps share: their colours, buttons, a
 * one-line text field that takes Hangul (with the syllable being typed
 * shown), the clipboard, and starting other programs.
 *
 * The clipboard is a file, /tmp/.dwin-clipboard, so every program of the
 * window system sees the same one: its first line says what it holds
 * ("text", or "files" with one path per line), the rest is the data.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_UI_H
#define DITTO_WIN_UI_H

#include <stdbool.h>
#include <stddef.h>

#include "dwin.h"

/* The apps' colours: light next to the server's dark frame, or dark,
 * with the accent colour chosen in Settings (display.theme and
 * display.accent).  They are read when the program starts. */
struct ui_palette {
    uint32_t bg, panel, line, text, muted, accent, select, hover, danger;
    uint32_t border;            /* buttons and fields */
    uint32_t disabled;          /* text that cannot be used */
    uint32_t accent_line;       /* the edge of a pressed button */
    bool dark;
};
extern struct ui_palette ui_pal;
/* Read the theme again (done once by itself at start). */
void ui_theme_load(void);
/* An accent name ("blue", "violet"...) as 0xRRGGBB, and its lighter shade. */
uint32_t ui_accent_rgb(const char *name, bool light);

#define UI_BG        (ui_pal.bg)
#define UI_PANEL     (ui_pal.panel)     /* side bars, tool bars */
#define UI_LINE      (ui_pal.line)
#define UI_TEXT      (ui_pal.text)
#define UI_MUTED     (ui_pal.muted)
#define UI_ACCENT    (ui_pal.accent)
#define UI_SELECT    (ui_pal.select)    /* chosen rows, selected text */
#define UI_HOVER     (ui_pal.hover)
#define UI_DANGER    (ui_pal.danger)

/* A flat button with rounded corners; `on` draws it pressed/active. */
void ui_button(surface *s, rect r, const char *label, bool on, bool enabled);
/* A thin scroll bar along the right of r for `total` rows of which `shown`
 * from `first` are visible. */
void ui_scrollbar(surface *s, rect r, int total, int shown, int first);

/* ---- a one-line text field ---- */

#define UI_FIELD_MAX 1024
typedef struct {
    char s[UI_FIELD_MAX];
    int len, cur;               /* bytes; the cursor sits on a character start */
    int sel;                    /* the other end of the selection, -1 none */
    uint32_t pre;               /* the Hangul syllable being typed, or 0 */
    int scroll;                 /* pixels scrolled off on the left */
} ui_field;

void ui_field_set(ui_field *f, const char *text);  /* all of it selected */
/* A key for the field: true if it used it (Enter and Esc are left to the
 * caller).  Typing replaces the selection; Ctrl+A/C/X/V work. */
bool ui_field_key(ui_field *f, const struct dw_ev_key *k);
void ui_field_preedit(ui_field *f, uint32_t cp);
void ui_field_draw(surface *s, rect r, ui_field *f, bool focused);
/* The cursor to where x falls in a field drawn at r. */
void ui_field_click(ui_field *f, rect r, int x);

/* ---- the clipboard ---- */

bool ui_clip_set(const char *kind, const char *data, size_t len);
/* What the clipboard holds if it is of that kind (malloc'd), else NULL. */
char *ui_clip_get(const char *kind, size_t *len);

/* ---- programs ---- */

/* Start a program in the folder dir (NULL: this one), not waiting for
 * it.  The child starts with the default signal handling and its own
 * session.  false (errno set) if it could not be started. */
bool ui_spawn(const char *dir, const char *const argv[]);

/* utf-8 helpers */
int ui_prev_char(const char *s, int i);
int ui_next_char(const char *s, int len, int i);
int ui_put_utf8(char *out, uint32_t cp);

#endif
