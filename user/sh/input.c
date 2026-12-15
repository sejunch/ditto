/*
 * input.c: where the parser's characters come from.
 *
 * Inputs form a stack: `.` and `eval` push one and pop it when done.  A
 * file is read a line at a time when it is standard input, so a command
 * in the script that reads stdin gets the lines after it, as POSIX wants;
 * other files are read in blocks.  An interactive input reads lines from
 * the line editor, showing PS1 for a new command and PS2 for the rest.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sh.h"

struct str cmd_text;
int prompt_level = 1;

static struct input *cur;

const char *prompt_string(int level);   /* main.c */

struct input *input_current(void)
{
    return cur;
}

void input_push_string(const char *s, const char *name)
{
    struct input *in = xzalloc(sizeof *in);
    in->own = xstrdup(s);
    in->buf = in->own;
    in->len = strlen(s);
    in->fd = -1;
    in->line = 1;
    in->name = name;
    in->prev = cur;
    cur = in;
}

void input_push_fd(int fd, const char *name, bool interactive)
{
    struct input *in = xzalloc(sizeof *in);
    in->fd = fd;
    in->interactive = interactive;
    in->line = 1;
    in->name = name;
    in->prev = cur;
    cur = in;
}

void input_pop(void)
{
    struct input *in = cur;
    if (!in) return;
    cur = in->prev;
    free(in->own);
    free(in);
}

/* Read the next chunk into cur->buf.  False at end of input. */
static bool refill(void)
{
    struct input *in = cur;
    if (in->eof || in->fd < 0) {
        in->eof = true;
        return false;
    }
    free(in->own);
    in->own = NULL;
    in->buf = NULL;
    in->len = in->pos = 0;

    if (in->interactive) {
        char *line = edit_readline(prompt_string(prompt_level));
        prompt_level = 2;
        if (!line) {
            in->eof = true;
            return false;
        }
        in->own = line;
        in->buf = line;
        in->len = strlen(line);
        return true;
    }

    struct str b = { 0 };
    if (in->fd == 0) {
        /* One byte at a time: leave the rest of stdin to the commands. */
        for (;;) {
            char c;
            ssize_t r = read(0, &c, 1);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            str_putc(&b, c);
            if (c == '\n') break;
        }
    } else {
        char tmp[4096];
        ssize_t r;
        while ((r = read(in->fd, tmp, sizeof tmp)) < 0 && errno == EINTR) { }
        if (r > 0) str_putn(&b, tmp, (size_t)r);
    }
    if (b.len == 0) {
        str_free(&b);
        in->eof = true;
        return false;
    }
    in->len = b.len;
    in->own = str_take(&b);
    in->buf = in->own;
    return true;
}

int in_peek(void)
{
    if (!cur) return -1;
    while (cur->pos >= cur->len) {
        if (!refill()) return -1;
    }
    unsigned char c = (unsigned char)cur->buf[cur->pos];
    if (c == 0) {           /* a NUL in a script: skip it */
        cur->pos++;
        return in_peek();
    }
    return c;
}

int in_peek2(void)
{
    if (in_peek() < 0) return -1;
    if (cur->pos + 1 < cur->len) return (unsigned char)cur->buf[cur->pos + 1];
    return -1;
}

int in_next(void)
{
    int c = in_peek();
    if (c < 0) return c;
    cur->pos++;
    if (c == '\n') cur->line++;
    str_putc(&cmd_text, (char)c);
    return c;
}
