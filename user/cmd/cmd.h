/*
 * cmd.h: Ditto's own commands, one program with many names.
 *
 * /bin/ls, /bin/cat, ... are links to /bin/ditto-cmd, which looks at
 * the name it was started under.  Every command speaks Korean first
 * (English when LANG says so) and answers --help (or --도움말) with
 * its own help in that language.
 *
 *   files.c   ls cat cp mv rm mkdir rmdir ln touch chmod stat readlink
 *             basename dirname du find realpath dd
 *   text.c    head tail wc sort uniq grep tr cut tee seq yes more rev
 *   sed.c     sed (listed in text.c's table)
 *   util.c    echo printf test [ pwd xargs
 *   sys.c     ps free uptime uname date sleep env hostname mount umount
 *             dmesg reboot poweroff clear id whoami which true false df
 *             sync tty kill nproc printenv
 *   sound.c   play tone volume
 *   hw.c      hwinfo
 *   appimage.c appimage (AppImages: run, integrate into the launcher)
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_CMD_H
#define DITTO_CMD_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "../lib/ko.h"

#define TR(ko, en) (lang_is_korean() ? (ko) : (en))

struct command {
    const char *name;
    int (*main)(int argc, char **argv);
    const char *usage;          /* after the name: "[-la] [파일...]" */
    const char *help_ko;        /* what it does, then the options, one per line */
    const char *help_en;
};

extern const char *prog;        /* the command's name, for messages */

/* "ls: 메시지" on stderr. */
void warnx(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* "ls: 메시지: <errno text>" on stderr. */
void warne(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* warnx/warne, then exit(status). */
__attribute__((noreturn, format(printf, 2, 3))) void diex(int status, const char *fmt, ...);
__attribute__((noreturn, format(printf, 2, 3))) void diee(int status, const char *fmt, ...);
const char *err_text(int e);

/*
 * Options.  opts lists the letters; a letter followed by ':' takes a
 * value, and by "::" a value only when attached (-iREPL).  Clusters
 * (-la), values joined or apart (-n5, -n 5), "--" and --help work
 * everywhere.  next_opt returns the letter, '?' after
 * printing a message for an unknown one, or -1 at the first operand;
 * *optval gets a value.  After -1, *ind is the first operand.
 */
struct opts {
    int argc;
    char **argv;
    const char *spec;
    int ind;            /* the argument being read */
    int pos;            /* position inside a cluster */
    const char *val;
    bool numeric_ok;    /* "-5" means a number option (head -5) */
};
void opts_init(struct opts *o, int argc, char **argv, const char *spec);
int next_opt(struct opts *o);

/* Print the command's usage line ("사용법: ls ...") and exit 2. */
__attribute__((noreturn)) void usage(void);

/* Numbers with a Korean error on nonsense. */
long parse_long(const char *s, const char *what);
/* 1536 -> "1.5K" */
void human_size(char *buf, size_t n, unsigned long long bytes);

/* Open "-" as stdin.  Prints the error and returns NULL on failure. */
FILE *open_input(const char *path);
void close_input(FILE *f);

/* Display width of a UTF-8 string (Hangul takes two columns). */
int text_width(const char *s);

/* Read a whole line of any length; NULL at the end. */
char *read_line(FILE *f, size_t *len);

/* Commands that live in a file of their own. */
int sed_main(int argc, char **argv);

/* The tables, one per file. */
extern const struct command files_commands[], text_commands[], sys_commands[], util_commands[], net_commands[],
    sound_commands[], hw_commands[], appimage_commands[], diag_commands[];

#endif
