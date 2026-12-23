/*
 * vm.h: Ditto in QEMU for the test programs in tools/: start QEMU with
 * the console on its serial line (our pipe), wait for what it prints,
 * type at it, and run shell commands one at a time.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_VM_H
#define DITTO_VM_H

#include "tool.h"

#include <regex.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

struct vm {
    pid_t pid;
    int in, out;            /* QEMU's stdin, and its stdout and stderr */
    struct buf seen;        /* everything it printed so far */
    size_t pos;             /* where the next wait starts looking */
    FILE *log;              /* a copy of everything, when set */
    bool eof;
    int status;             /* its wait status, once it ended */
    bool ended;
};

/* A match of vm_wait_re: g[0] the whole, g[1..] the groups, as offsets
   into vm.seen (rm_so == -1 for a group that did not take part). */
struct vm_match {
    regmatch_t g[10];
};

/* Seconds since some fixed point, as a double. */
double now(void);
void sleep_s(double s);

/* Start argv (QEMU) with pipes; dies when it cannot. */
void vm_spawn(struct vm *vm, char *const argv[]);
/* Read what has arrived within timeout seconds; false on nothing or EOF. */
bool vm_pump(struct vm *vm, double timeout);
/* Wait for the POSIX extended regular expression after pos; on a match
   move pos past it.  Literal bytes (Hangul, \r, \n) may stand in it. */
bool vm_wait_re(struct vm *vm, const char *ere, double timeout, struct vm_match *m);
/* The same for a literal string. */
bool vm_wait_str(struct vm *vm, const char *s, double timeout);
/* A group of a match, as a new string ("" when it did not take part). */
char *vm_group(struct vm *vm, const struct vm_match *m, int i);
/* Whether the regex matches all of s (Python's re.fullmatch). */
bool re_full(const char *ere, const char *s);
/* Whether the regex matches somewhere in s; groups into m when given. */
bool re_find(const char *ere, const char *s, regmatch_t *m, size_t nm);

void vm_write(struct vm *vm, const void *p, size_t n);
void vm_puts(struct vm *vm, const char *s);
/* Type a line slowly enough for a 16550 without flow control, then \r. */
void vm_type(struct vm *vm, const char *line);
/* Wait for QEMU to end: its exit code, or -1 when it is still running. */
int vm_wait_exit(struct vm *vm, double timeout);
/* SIGTERM first: QEMU then finishes its files (a WAV recording's header
   gets its sizes); SIGKILL only if it does not go within 10 s. */
void vm_close(struct vm *vm);

/* ---- Ditto, driven from its serial shell one command at a time ---- */

struct ditto_opts {
    const char *kernel, *initrd;
    const char *mem;            /* "1024M" when NULL */
    const char *append;         /* "console=ttyS0" when NULL */
    const char *const *disks;   /* raw virtio disks, NULL-terminated */
    const char *const *drives;  /* raw -drive specs, e.g. fat:rw:16:DIR */
    const char *const *extra;   /* more QEMU options */
    int cpus;                   /* 0: DITTO_CPUS, else 1 */
};

/* Boot and wait for the shell's prompt; false (QEMU stopped) when it does
   not come within 90 s. */
bool ditto_boot(struct vm *vm, const struct ditto_opts *o);
/* Text up to tok, consuming it; NULL when it does not come within t s. */
char *ditto_wait(struct vm *vm, const char *tok, double t);
/* The output of cmd (without the echoed line, prompts and blank lines)
   and its exit status; dies when no answer comes within t seconds. */
char *ditto_run(struct vm *vm, const char *cmd, double t, int *status);
/* The same, but NULL instead of dying. */
char *ditto_try_run(struct vm *vm, const char *cmd, double t, int *status);
/* Power off cleanly, so QEMU writes back what it buffers (vvfat). */
bool ditto_poweroff(struct vm *vm, double t);

/* ---- small things the tests share ---- */

/* argv lists that grow */
struct argv {
    char **v;
    size_t n;
};
void argv_add(struct argv *a, const char *s);
__attribute__((format(printf, 2, 3))) void argv_addf(struct argv *a, const char *fmt, ...);
/* Split a string at blanks, honouring '' and "" (Python's shlex.split, for
   QEMU_FLAGS). */
void argv_split(struct argv *a, const char *s);
/* The NULL-terminated vector (the list keeps owning the strings). */
char **argv_get(struct argv *a);

/* Run a program and wait; its output into *out when out is given (stderr
   too when merge_err), otherwise inherited.  Returns the exit code, or -1
   when it could not run or was killed. */
int run_prog(char *const argv[], struct buf *out, bool merge_err);
/* Run "sh -c CMD"; the same. */
int run_sh(const char *cmd, struct buf *out);
/* Whether a program is on PATH. */
bool have_prog(const char *name);
/* A new temporary folder, and removing one with all it holds. */
char *make_temp_dir(const char *prefix);
void remove_tree(const char *path);
/* Copy a file (contents and mode). */
void copy_file(const char *src, const char *dst);
/* The environment variable, or def when unset or empty. */
const char *env_or(const char *name, const char *def);
/* The folder of a path ("." when it has none). */
char *dir_of(const char *path);
/* Strip trailing white space (in place). */
char *rstrip(char *s);
/* Whether s holds sub. */
static inline bool has(const char *s, const char *sub) { return s && strstr(s, sub) != NULL; }

#endif
