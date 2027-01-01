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
/* Whether the regex matches all of s. */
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
    const char *append;         /* "console=ttyS0 ditto.shell=/usr/lib/ditto/bin/dsh" when NULL */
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
/* Split a string at blanks, honouring '' and "" as a shell does (for
   QEMU_FLAGS). */
void argv_split(struct argv *a, const char *s);
/* The NULL-terminated vector (the list keeps owning the strings). */
char **argv_get(struct argv *a);

/* Run a program and wait; its output into *out when out is given (stderr
   too with ERR_MERGE, or thrown away with ERR_NULL), otherwise inherited.  Returns the exit code, or -1
   when it could not run or was killed. */
int run_prog(char *const argv[], struct buf *out, int err);
#define ERR_KEEP 0      /* stderr stays ours */
#define ERR_MERGE 1     /* into *out with stdout */
#define ERR_NULL 2      /* thrown away */
/* The same with stdout and stderr each into its own buffer. */
int run_prog2(char *const argv[], struct buf *out, struct buf *err);
/* Run "sh -c CMD"; the same. */
int run_sh(const char *cmd, struct buf *out);
/* Whether a program is on PATH. */
bool have_prog(const char *name);
/* A new temporary folder, and removing one with all it holds. */
char *make_temp_dir(const char *prefix);
void remove_tree(const char *path);
/* Copy a file (contents and mode). */
void copy_file(const char *src, const char *dst);
/* The source tree, for the files the tests put on disks: DITTO_SRC, or
   the current folder (make runs the tests from the top of the tree). */
const char *src_dir(void);
/* The environment variable, or def when unset or empty. */
const char *env_or(const char *name, const char *def);
/* The folder of a path ("." when it has none). */
char *dir_of(const char *path);
/* A small HTTP server for the files in a folder (GET and HEAD, one
   thread a connection), on 127.0.0.1 or all addresses; returns its port. */
int http_serve_dir(const char *dir, bool all_addresses);
/* The same on a given port (0: any free one). */
int http_serve_dir_port(const char *dir, bool all_addresses, int port);
/* The SHA-256 of bytes, as 64 hex digits (sha256sum does the work). */
char *sha256_hex(const void *data, size_t len);
/* The last line of s that is not blank, stripped (empty when none). */
char *last_line(const char *s);
/* Print the last n lines of text (split at \n, \r\n or \r), each after prefix. */
void print_last_lines(const char *prefix, const char *text, size_t n);
/* ---- checks and questions at the serial console, as the boot and net
   tests ask them ---- */

/* The word before each check's name ("boot", "net"), and the counts. */
extern const char *check_prefix;
extern int checks_passed, checks_failed;
/* Print "    ok   PREFIX.name" or "    FAIL PREFIX.name detail" and count it. */
void vm_check(const char *name, bool ok, const char *detail);
/* Wait for the shell's prompt. */
bool vm_prompt(struct vm *vm, double timeout);
/* Run `echo "<$(cmd)>"`, compare what is between < and > with the regex
   (all of it), check it, wait for the prompt; returns what came (NULL: nothing). */
char *vm_ask(struct vm *vm, const char *name, const char *cmd, const char *expect, double timeout);
/* Type cmd and wait for the prompt. */
void vm_cmd(struct vm *vm, const char *cmd, double timeout);
/* A string quoted for messages: '...' with escapes (None for NULL). */
char *py_repr(const char *s);
/* The same of bytes (b'...'). */
char *py_repr_bytes(const void *p, size_t n);
/* A regex that matches s literally. */
char *ere_escape(const char *s);
/* GET http://127.0.0.1:port/path (HTTP/1.1, Connection: close): the status
   (-1 when it could not connect or read) and the body. */
int http_get(int port, const char *path, double timeout, struct buf *body);

/* ---- files, for the game tests ---- */

/* run_prog2 with dir as the current folder */
int run_in_dir(const char *dir, char *const argv[], struct buf *out, struct buf *err);
/* The names in a folder, sorted (without . and ..); -1 when it cannot be read. */
int dir_list(const char *dir, char ***names);
void dir_list_free(char **names, int n);
/* The bytes of all the files under a folder. */
long long tree_bytes(const char *dir);
/* cp -R; mkdir -p. */
void tree_copy(const char *src, const char *dst);
void dirs_make(const char *path);
/* An ext4 image of mb MiB with what is in dir (mke2fs -d); dies when it fails. */
void ext4_from_dir(const char *img, const char *label, const char *dir, long long mb);
/* Latin-1 text as UTF-8; a file of it (empty when there is none). */
char *latin1_to_utf8(const uint8_t *p, size_t n);
char *latin1_file(const char *path);

/* CRC-32 (IEEE, as zlib's crc32) of bytes. */
uint32_t crc32_ieee(const void *data, size_t n);
/* Strip trailing white space (in place). */
char *rstrip(char *s);
/* Whether s holds sub. */
static inline bool has(const char *s, const char *sub) { return s && strstr(s, sub) != NULL; }

#endif
