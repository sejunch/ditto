/*
 * screentest: types on Ditto's screen console and reads the screen back.
 *
 *   screentest build/ditto.bin build/ditto-initramfs.cpio FONT.hex...
 *
 * Boots the image in QEMU with the standard VGA (the framebuffer console)
 * and a PS/2 keyboard, presses keys through the QEMU monitor, takes screen
 * dumps, and turns each dump back into text by matching every 8x16 cell
 * against the glyphs of the same font the kernel draws with (tools/screen.c).
 * So a test checks what a person would see: that Hangul typed with the
 * 2-set layout is composed, shown while being typed, and reaches the shell
 * as text.
 *
 * Prints one line per case and exits non-zero if any failed.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>

static struct machine m;
static struct glyphs *glyphs;

struct more_prompts {
    int before;
};

static bool more_prompts(const struct lines *l, const void *ctx)
{
    return lines_count_prefix(l, PROMPT) > ((const struct more_prompts *)ctx)->before;
}

static int prompts_now(void)
{
    struct lines l = machine_screen(&m, glyphs);
    int n = lines_count_prefix(&l, PROMPT);
    lines_free(&l);
    return n;
}

/* the last n non-blank lines */
static struct lines last_nonblank(const struct lines *l, size_t n)
{
    struct lines nb = lines_nonblank(l), r = {0};
    for (size_t i = nb.n > n ? nb.n - n : 0; i < nb.n; i++) lines_add(&r, nb.v[i]);
    lines_free(&nb);
    return r;
}

/* Type a command, half of it in Hangul, and check its echo and output;
   the screen while the Hangul was being typed comes back. */
static struct lines command(const char *latin, const char *hangul_keys, const char *want_echo, const char *want_out,
                            const char *name)
{
    struct more_prompts c = {prompts_now()};
    machine_type(&m, latin);
    machine_press(&m, "alt_r");
    machine_type(&m, hangul_keys);
    struct lines shown = machine_screen(&m, glyphs);
    machine_press(&m, "alt_r");
    machine_press(&m, "ret");
    struct lines after = machine_wait_for(&m, glyphs, more_prompts, &c, 10);
    struct lines tail = last_nonblank(&after, 3);
    char *echo = xasprintf(PROMPT " %s", want_echo);
    bool ok = tail.n == 3 && !strcmp(tail.v[0], echo) && !strcmp(tail.v[1], want_out) && starts_with(tail.v[2], PROMPT);
    struct lines s1 = last_nonblank(&shown, 1);
    char *a = lines_tail(&s1, 1), *b = lines_tail(&tail, 3);
    char *detail = *a ? xasprintf("%s\n%s", a, b) : xstrdup(b);
    check(name, ok, detail);
    free(a), free(b), free(detail), free(echo);
    lines_free(&s1), lines_free(&tail), lines_free(&after);
    return shown;
}

int main(int argc, char **argv)
{
    tool_name = "screentest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) {
        fprintf(stderr, "screentest build/ditto.bin build/ditto-initramfs.cpio fonts/*.hex\n");
        return 2;
    }
    glyphs = load_glyphs(argv + 3, argc - 3);
    char *tmp = make_temp_dir("screentest.");
    machine_start(&m, argv[1], argv[2], tmp, NULL);

    struct lines lines = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    char *d = lines_tail_nonblank(&lines, 6);
    check("boot_banner_in_hangul", lines_any_has(&lines, "모든 실행을 다시 돌릴 수 있는 운영체제"), d);
    free(d);
    d = lines_tail_nonblank(&lines, 3);
    check("prompt_appears", lines_any_prefix(&lines, PROMPT), d);
    free(d);
    lines_free(&lines);

    struct lines shown = command("echo ", "gksrmf dlqfur", "echo 한글 입력", "한글 입력", "typing_hangul_reaches_the_shell");
    /* While typing, the unfinished syllable is drawn at the cursor. */
    struct lines s1 = last_nonblank(&shown, 1);
    d = lines_tail(&s1, 1);
    check("syllable_being_typed_is_shown", s1.n == 1 && !strcmp(s1.v[0], PROMPT " echo 한글 입력"), d);
    free(d);
    lines_free(&s1), lines_free(&shown);

    shown = command("echo ", "ekfrk djqtdj", "echo 달가 없어", "달가 없어", "compound_finals_split_before_a_vowel");
    lines_free(&shown);
    shown = command("echo ", "dhkdhk Rkcl", "echo 와와 까치", "와와 까치", "compound_vowels_and_double_consonants");
    lines_free(&shown);
    shown = command("echo ", "gks\b\bk rk\b\bt", "echo 하 ㅅ", "하 ㅅ", "backspace_takes_back_one_key");
    lines_free(&shown);

    /* Shift+Space switches too; a committed syllable is erased as a whole. */
    struct more_prompts c = {prompts_now()};
    machine_type(&m, "echo ");
    machine_press(&m, "shift-spc");
    machine_type(&m, "rkskek");
    machine_press(&m, "shift-spc");
    machine_press(&m, "backspace");
    machine_press(&m, "backspace");
    machine_type(&m, "ok\n");
    struct lines after = machine_wait_for(&m, glyphs, more_prompts, &c, 10);
    struct lines tail = last_nonblank(&after, 3);
    d = lines_tail(&tail, 3);
    check("shift_space_switches_and_erase_is_whole",
          tail.n >= 2 && !strcmp(tail.v[0], PROMPT " echo 가ok") && !strcmp(tail.v[1], "가ok"), d);
    free(d);
    lines_free(&tail), lines_free(&after);

    /* Ctrl+C still interrupts, and the arrows reach the line editor. */
    c.before = prompts_now();
    machine_type(&m, "sleep 100\n");
    sleep_s(0.5);
    machine_press(&m, "ctrl-c");
    after = machine_wait_for(&m, glyphs, more_prompts, &c, 10);
    d = lines_tail_nonblank(&after, 3);
    check("ctrl_c_interrupts", lines_count_prefix(&after, PROMPT) > c.before, d);
    free(d);
    lines_free(&after);

    c.before = prompts_now();
    machine_type(&m, "echo bc");
    machine_press(&m, "left");
    machine_press(&m, "left");
    machine_type(&m, "a");
    machine_press(&m, "end");
    machine_type(&m, "d\n");
    after = machine_wait_for(&m, glyphs, more_prompts, &c, 10);
    tail = last_nonblank(&after, 3);
    d = lines_tail(&tail, 3);
    check("arrow_keys_edit_the_line", tail.n >= 2 && !strcmp(tail.v[1], "abcd"), d);
    free(d);
    lines_free(&tail), lines_free(&after);

    machine_stop(&m);
    remove_tree(tmp);
    printf("screentest: %d개 중 %d개 통과, %d개 실패\n", checks_total, checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}
