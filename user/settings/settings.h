/*
 * settings.h: Ditto's settings, one table for the Settings app (dsettings),
 * the `settings` command and the programs that follow them (dwin, dterm,
 * dfiles, ditto-rr, /etc/rc).
 *
 * Each setting has a key ("display.theme"), a Korean label and help, a
 * type and a default.  Where it is kept:
 *
 *   - most in /etc/ditto/settings.conf (the whole machine) or, for the
 *     ones marked ST_USER, in ~/.config/ditto/settings.conf (each user),
 *     "key = value" a line (conf.h);
 *   - some in the file every Unix keeps them in: /etc/hostname,
 *     /etc/resolv.conf, /etc/localtime and /etc/timezone, /etc/locale.conf,
 *     /etc/environment (the proxy), /etc/passwd and /etc/shadow, /etc/fstab,
 *     ~/.config/mimeapps.list (default apps), the package mirror list.
 *
 * st_set() checks a value, stores it and makes it take effect: at once
 * where it can (the kernel's settings, the network, the volume), or
 * through the program that follows it (dwin looks at the files again
 * when they change).  `settings apply boot`, run by /etc/rc, sets again
 * what the kernel forgets at power-off.
 *
 * SETTINGS_ROOT=dir puts every file under dir (for tests).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SETTINGS_H
#define DITTO_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum st_type {
    ST_BOOL,                    /* "on" / "off" */
    ST_CHOICE,                  /* one of a list */
    ST_INT,                     /* min..max */
    ST_TEXT,
    ST_ACTION,                  /* a button: st_set(key, "") does it */
    ST_INFO,                    /* shown, not changed */
};

/* When a change shows. */
enum st_when {
    ST_NOW,                     /* at once */
    ST_NEW_APPS,                /* in programs started after */
    ST_LOGIN,                   /* after logging in again */
    ST_BOOT,                    /* after the next boot */
};

#define ST_USER   0x1           /* each user's own (~/.config) */
#define ST_ADMIN  0x2           /* changing it needs root */

struct st_choice {
    char value[160];
    char label[160];
};

struct setting {
    const char *key;
    const char *cat;            /* category id (st_cats) */
    const char *label;
    const char *help;           /* one line, may be NULL */
    const char *words;          /* more words to be found by */
    enum st_type type;
    const char *def;
    int min, max, step;         /* ST_INT */
    const char *unit;           /* ST_INT, after the number */
    const char *const *choices; /* ST_CHOICE: value, label, value, label, ..., NULL */
    int (*list)(struct st_choice *out, int max);    /* or a list made now */
    unsigned flags;
    enum st_when when;
    const char *needs;          /* "key=value": only then does it matter (shown) */
    /* Its own storage (instead of settings.conf); get false = the default. */
    bool (*get)(char *out, size_t len);
    bool (*put)(const char *value, char *err, size_t errlen);
    /* More checking than the type does. */
    bool (*check)(const char *value, char *err, size_t errlen);
    /* Make it take effect now. */
    bool (*apply)(const char *value, char *err, size_t errlen);
};

struct st_cat {
    const char *id, *label, *glyph;
    uint32_t colour;
    const char *words;
};

extern const struct setting st_table[];
extern const int st_count;
extern const struct st_cat st_cats[];
extern const int st_ncats;

const struct setting *st_find(const char *key);
const struct st_cat *st_cat(const char *id);

/* The value now (its own file, the user's, the system's, the default). */
void st_get(const char *key, char *out, size_t len);
int st_get_int(const char *key);
bool st_get_bool(const char *key);
/* The choices of a setting (static or made now); how many. */
int st_choices(const struct setting *s, struct st_choice *out, int max);
/* The label of the value now, for a choice; the value otherwise. */
void st_get_label(const struct setting *s, char *out, size_t len);
/* Whether its `needs` holds now (it matters). */
bool st_relevant(const struct setting *s);

/* Check, store and apply.  false with a reason in err. */
bool st_set(const char *key, const char *value, char *err, size_t errlen);
/* Whether changing it takes root (the machine's settings, the clock, the
 * kernel's), and so goes through the `settings` command for others. */
bool st_needs_root(const struct setting *s);

/* Back to the default. */
bool st_reset(const char *key, char *err, size_t errlen);
/* What a change to it will take ("바로", "새로 켜는 프로그램부터"...). */
const char *st_when_text(enum st_when w);
/* Words a search matches (label, help, words, category). */
bool st_matches(const struct setting *s, const char *query);

/* At boot (/etc/rc): what the kernel and the network forget. */
void st_apply_boot(void);

/* A number that changes whenever a settings file does (dwin compares it
 * to see when to look again). */
uint64_t st_stamp(void);
/* Read the files again on the next st_get. */
void st_reload(void);

/* A path under SETTINGS_ROOT (or the path itself). */
const char *st_path(const char *abs, char *buf, size_t len);
/* The user's settings file, ~/.config/ditto/settings.conf. */
void st_user_file(char *out, size_t len);
/* The user's home (HOME, else the password file), and their name. */
void st_home(char *out, size_t len);
void st_user_name(char *out, size_t len);

/* ---- for the programs that follow settings ---- */

/* The terminal's shell: terminal.shell, else the login shell, else dsh. */
void st_terminal_shell(char *out, size_t len);
/* The program that opens a kind of file ("text/plain", "inode/directory",
 * "x-scheme-handler/http", "image/x-portable-pixmap"...), as a command
 * line; false when none is chosen. */
bool st_default_app(const char *mime, char *cmd, size_t len);
/* The wallpaper file, NULL for the built-in one. */

/* Copy s into d (n bytes), cut at a whole UTF-8 character if it is too long. */
static inline void st_copy(char *d, size_t n, const char *s)
{
    if (!n) return;
    size_t l = 0;
    while (s[l] && l + 1 < n) l++;
    if (s[l]) while (l && ((unsigned char)s[l] & 0xC0) == 0x80) l--;
    for (size_t i = 0; i < l; i++) d[i] = s[i];
    d[l] = 0;
}

/* ---- running things ---- */

/* Run argv and wait; its exit status (-1 when it could not start).  The
 * output goes to out (NUL-terminated) when out is not NULL, else nowhere. */
int st_run(const char *const argv[], char *out, size_t len);
/* Start argv in the background (not waited for). */
bool st_spawn(const char *const argv[]);
/* The first line of a file. */
bool st_read_line(const char *path, char *out, size_t len);

/* A disk in /etc/fstab (on) or out of it, by its device. */
bool st_fstab(const char *dev, const char *dir, const char *type, bool on, char *err, size_t errlen);

/* ---- time ---- */
/* Ask an NTP server for the time and set the clock; how far it moved (s). */
bool st_ntp_sync(const char *server, double *offset, char *err, size_t errlen);

#endif
