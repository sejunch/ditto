/*
 * screen.h: Ditto's screen, for the tests that read it: QEMU with a
 * display and its monitor on a socket, keys sent through the monitor,
 * screen dumps (PPM) read as pixels or turned back into text by matching
 * every 8x16 cell against the font the kernel draws with, and the window
 * system's mouse pointer steered to a place.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SCREEN_H
#define DITTO_SCREEN_H

#include "vm.h"

#define CELL_W 8
#define CELL_H 16
#define PROMPT "root@ditto:~#"

/* ---- the font: bitmap -> character ---- */

struct glyphs;
/* The glyphs of .hex font files (the first file that has a bitmap wins). */
struct glyphs *load_glyphs(char *const *paths, int n);
/* The .hex files in fonts/ of the source tree, sorted. */
struct glyphs *load_tree_glyphs(void);

/* ---- pictures ---- */

struct image {
    int w, h;
    uint8_t *rgb;               /* w * h * 3 bytes */
    uint8_t *mem;               /* what to free */
};

/* Read a binary PPM (P6, 8 bits; a short one is filled with black);
   false when it cannot be read or is no such picture. */
bool read_ppm(const char *path, struct image *im);
void free_image(struct image *im);
void write_ppm(const char *path, int w, int h, const uint8_t *rgb);
/* A PNG (8 or 16 bits, not interlaced) as RGB, and an RGB picture as a PNG (zlib). */
bool read_png(const char *path, struct image *im);
void write_png(const char *path, int w, int h, const uint8_t *rgb);
/* The colour at x, y (black outside the picture). */
struct rgb {
    int r, g, b;
};
struct rgb pixel(const struct image *im, int x, int y);
bool rgb_eq(struct rgb a, struct rgb b);
/* Each channel within tol of want. */
bool near(struct rgb c, struct rgb want, int tol);
int rgb_max(struct rgb c);
int rgb_min(struct rgb c);
/* "(r, g, b)", in a static buffer that the next few calls reuse */
const char *rgb_str(struct rgb c);

/* ---- text ---- */

/* Lines of text (UTF-8). */
struct lines {
    char **v;
    size_t n;
};
void lines_add(struct lines *l, const char *s);
void lines_free(struct lines *l);
/* Whether a line is exactly s. */
bool lines_has(const struct lines *l, const char *s);
/* Whether a line holds s. */
bool lines_any_has(const struct lines *l, const char *s);
bool lines_any_prefix(const struct lines *l, const char *prefix);
int lines_count_prefix(const struct lines *l, const char *prefix);
/* The lines that are not blank (copies). */
struct lines lines_nonblank(const struct lines *l);
/* The last n lines (all when fewer), as one text with \n between. */
char *lines_tail(const struct lines *l, size_t n);
/* The first n lines, the same. */
char *lines_head(const struct lines *l, size_t n);
/* The last n non-blank lines, the same. */
char *lines_tail_nonblank(const struct lines *l, size_t n);
/* The last n lines of text that hold a (or b, when not NULL), \n between. */
char *grep_tail_lines(const char *text, const char *a, const char *b, size_t n);
/* The last n lines of text (split at \n, \r\n or \r), \n between. */
char *last_lines(const char *text, size_t n);

/* The text of a screen dump, one line per row of cells (trailing blanks
   taken off; ? for a cell that is no glyph). */
struct lines screen_text_image(const struct image *im, const struct glyphs *g);
struct lines screen_text(const char *ppm, const struct glyphs *g);

/* ---- checks, printed as "    ok   name" or "    FAIL name" ---- */

extern int checks_total, checks_bad;
/* With the detail (lines with \n between) under a failed check, each
   after "         | ". */
void check(const char *name, bool ok, const char *detail);
__attribute__((format(printf, 3, 4))) void checkf(const char *name, bool ok, const char *fmt, ...);

/* ---- QEMU with a display ---- */

struct machine {
    pid_t pid;
    int mon;                    /* the monitor's socket */
    char *tmp, *sock, *dump, *serial;
};

struct machine_opts {
    const char *mem;                    /* "512M" when NULL */
    const char *const *disks;           /* raw disks, snapshot=on */
    const char *const *vga;             /* "-vga std" when NULL */
    const char *const *extra;           /* more QEMU options */
};

/* Start QEMU in the folder tmp (the serial line goes to tmp/serial.log)
   and connect to its monitor; dies when it cannot.  The machine is
   stopped when the program exits. */
void machine_start(struct machine *m, const char *kernel, const char *initrd, const char *tmp,
                   const struct machine_opts *o);
/* A monitor command; its answer (up to the next prompt). */
char *machine_cmd(struct machine *m, const char *c);
__attribute__((format(printf, 2, 3))) void machine_cmdf(struct machine *m, const char *fmt, ...);
/* Press keys (QEMU's names, e.g. alt_r, ctrl-c), each after the other. */
void machine_press(struct machine *m, const char *key);
/* Type text: Latin letters, digits and the usual signs. */
void machine_type(struct machine *m, const char *text);
/* The screen's text now. */
struct lines machine_screen(struct machine *m, const struct glyphs *g);
/* Read the screen until pred holds (or timeout seconds); the last text. */
typedef bool (*lines_pred)(const struct lines *l, const void *ctx);
struct lines machine_wait_for(struct machine *m, const struct glyphs *g, lines_pred pred, const void *ctx,
                              double timeout);
/* Ready-made predicates: a line starts with ctx; a line is ctx; a line holds ctx. */
bool pred_prefix(const struct lines *l, const void *ctx);
bool pred_line(const struct lines *l, const void *ctx);
bool pred_holds(const struct lines *l, const void *ctx);
/* What the machine wrote to its serial line so far. */
char *machine_serial(struct machine *m);
/* A screen dump into m->dump, read as pixels (waits for at least min
   bytes of file; 0: any).  False when it could not be read. */
bool machine_pixels(struct machine *m, struct image *im, size_t min);
void machine_stop(struct machine *m);

/* ---- the window system (user/win/server.c) on a 1024x768 screen ---- */

#define WIN_W 1024
#define WIN_H 768
#define BAR_H 44
#define START_X 26                          /* the launcher button, left on the task bar */
#define START_Y (WIN_H - BAR_H + 22)
#define LAUNCHER_X ((WIN_W - 600) / 2)      /* its panel's top left */
#define LAUNCHER_Y ((WIN_H - BAR_H - 440) / 2)
/* The middle of the i-th app shown in the launcher (0 is the terminal,
   1 the clock, then 시스템 정보, 그림판 and the caves). */
static inline int tile_x(int i) { return LAUNCHER_X + 20 + (i % 5) * 112 + 56; }
static inline int tile_y(int i) { return LAUNCHER_Y + 80 + (i / 5) * 104 + 38; }

/* The mouse.  QEMU may merge quick moves into one packet, and dwin speeds
   up big ones, so the pointer is steered: dwin (started with
   DWIN_DEBUG=/dev/ttyS0) reports where it is after every packet, and
   small steps go toward the target until it is there. */
bool pointer_where(struct machine *m, int *x, int *y);
void pointer_to(struct machine *m, int x, int y);
void pointer_click(struct machine *m, int x, int y, int button);
void pointer_drag(struct machine *m, int x0, int y0, int x1, int y1);
/* A screen dump of the 1024x768 desktop as pixels (wintest's pixels()). */
bool desk_pixels(struct machine *m, struct image *im);

/* A set of colours (how many different ones were seen). */
struct colours {
    uint8_t *bits;
    int n;
};
int colours_add(struct colours *c, struct rgb v);
void colours_free(struct colours *c);

/* ---- sound ---- */

/* QEMU options for an AC'97 card whose output is recorded to the WAV
   file path, added to a. */
void wav_card(struct argv *a, const char *path);
/* How much of such a 16-bit recording is sound: the seconds recorded, the
   seconds of sound (10 ms windows whose RMS is above 1% of full scale)
   and the loudest window's RMS; all 0 when there is no recording. */
struct loudness {
    double secs, loud, peak;
};
struct loudness wav_loudness(const char *path);

#endif
