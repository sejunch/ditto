/*
 * textbuf: the text editor's text, undo and search (user/win/textbuf.c).
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../win/textbuf.c"

static char *all(const tbuf *b)
{
    size_t n;
    return tb_save_text(b, &n);
}

#define CHECK_TEXT(b, want) do { \
        char *t_ = all(b); \
        CHECK_EQ(strcmp(t_, want), 0); \
        if (strcmp(t_, want)) printf("    got [%s]\n", t_); \
        free(t_); \
    } while (0)

T(load_and_save_keep_the_file_as_it_was)
{
    tbuf b;
    tb_init(&b);
    const char *files[] = { "", "한 줄\n", "끝에 줄바꿈 없음", "a\r\nb\r\n", "\n\n셋째\n", "x\r\ny" };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        tb_load(&b, files[i], strlen(files[i]));
        CHECK_TEXT(&b, files[i]);
    }
    tb_load(&b, "a\r\nb\r\n", 6);
    CHECK_EQ(b.n, 2);
    CHECK_EQ(b.l[0].len, 1);                   /* no \r in the lines */
    tb_free(&b);
}

T(typing_newlines_and_deleting)
{
    tbuf b;
    tb_init(&b);
    tpos p = tb_insert(&b, (tpos){ 0, 0 }, "안녕하세요", strlen("안녕하세요"));
    CHECK_EQ(p.col, 15);
    p = tb_insert(&b, (tpos){ 0, 6 }, "\n", 1);
    CHECK_EQ(p.line, 1);
    CHECK_EQ(p.col, 0);
    CHECK_EQ(b.n, 2);
    CHECK(!strcmp(b.l[0].s, "안녕"));
    CHECK(!strcmp(b.l[1].s, "하세요"));
    tb_delete(&b, (tpos){ 0, 6 }, (tpos){ 1, 0 });             /* join them again */
    CHECK_EQ(b.n, 1);
    CHECK(!strcmp(b.l[0].s, "안녕하세요"));
    tb_insert(&b, (tpos){ 0, 15 }, "\n둘\n셋", strlen("\n둘\n셋"));
    CHECK_EQ(b.n, 3);
    size_t n;
    char *t = tb_text(&b, (tpos){ 0, 12 }, (tpos){ 2, 3 }, &n);
    CHECK(!strcmp(t, "요\n둘\n셋"));
    free(t);
    tb_free(&b);
}

T(undo_and_redo_whole_steps)
{
    tbuf b;
    tb_init(&b);
    tb_load(&b, "하나\n", 7);
    CHECK(!tb_modified(&b));
    tb_step(&b);
    tpos p = { 0, 6 };
    p = tb_insert(&b, p, " 둘", 4);                /* typed as one word */
    p = tb_insert(&b, p, "셋", 3);
    tb_step(&b);
    tb_delete(&b, (tpos){ 0, 0 }, (tpos){ 0, 6 });
    CHECK_TEXT(&b, " 둘셋\n");
    CHECK(tb_modified(&b));
    tpos cur;
    CHECK(tb_undo(&b, &cur));
    CHECK_TEXT(&b, "하나 둘셋\n");
    CHECK_EQ(cur.col, 6);
    CHECK(tb_undo(&b, &cur));
    CHECK_TEXT(&b, "하나\n");
    CHECK(!tb_modified(&b));                     /* back where it was saved */
    CHECK(!tb_undo(&b, &cur));
    CHECK(tb_redo(&b, &cur));
    CHECK_TEXT(&b, "하나 둘셋\n");
    CHECK(tb_redo(&b, &cur));
    CHECK_TEXT(&b, " 둘셋\n");
    CHECK(!tb_redo(&b, &cur));
    tb_undo(&b, &cur);
    tb_step(&b);
    tb_insert(&b, (tpos){ 0, 0 }, "!", 1);          /* a new edit drops the redo */
    CHECK(!tb_can_redo(&b));
    CHECK_TEXT(&b, "!하나 둘셋\n");
    tb_free(&b);
}

T(moving_by_characters_and_words)
{
    tbuf b;
    tb_init(&b);
    const char *s = "한글 abc_1, 끝\n둘";
    tb_load(&b, s, strlen(s));
    tpos p = { 0, 0 };
    CHECK(tb_right(&b, &p));
    CHECK_EQ(p.col, 3);                          /* one whole syllable */
    CHECK(tb_left(&b, &p));
    CHECK_EQ(p.col, 0);
    CHECK(!tb_left(&b, &p));
    p = tb_word_right(&b, (tpos){ 0, 0 });
    CHECK_EQ(p.col, 6);
    p = tb_word_right(&b, p);
    CHECK_EQ(p.col, 12);                         /* "abc_1" is one word */
    p = tb_word_left(&b, p);
    CHECK_EQ(p.col, 7);
    p = (tpos){ 0, b.l[0].len };
    CHECK(tb_right(&b, &p));
    CHECK_EQ(p.line, 1);
    tpos a, e;
    tb_word_at(&b, (tpos){ 0, 8 }, &a, &e);
    CHECK_EQ(a.col, 7);
    CHECK_EQ(e.col, 12);
    p = tb_clamp(&b, (tpos){ 0, 1 });            /* inside a syllable */
    CHECK_EQ(p.col, 0);
    tb_free(&b);
}

T(find_wraps_around_and_replace_all_is_one_step)
{
    tbuf b;
    tb_init(&b);
    const char *s = "고양이와 개\nCat 고양이\n끝";
    tb_load(&b, s, strlen(s));
    tpos a, e;
    CHECK(tb_find(&b, "고양이", (tpos){ 0, 3 }, true, false, &a, &e));
    CHECK_EQ(a.line, 1);
    CHECK_EQ(a.col, 4);
    CHECK(tb_find(&b, "고양이", e, true, false, &a, &e));       /* wraps to the top */
    CHECK_EQ(a.line, 0);
    CHECK_EQ(a.col, 0);
    CHECK(tb_find(&b, "고양이", (tpos){ 0, 0 }, false, false, &a, &e));
    CHECK_EQ(a.line, 1);
    CHECK(tb_find(&b, "cat", (tpos){ 0, 0 }, true, true, &a, &e));
    CHECK_EQ(a.line, 1);
    CHECK(!tb_find(&b, "cat", (tpos){ 0, 0 }, true, false, &a, &e));
    CHECK(!tb_find(&b, "없음", (tpos){ 0, 0 }, true, false, &a, &e));
    CHECK_EQ(tb_replace_all(&b, "고양이", "강아지 고양이", false), 2);
    CHECK_TEXT(&b, "강아지 고양이와 개\nCat 강아지 고양이\n끝");
    tpos cur;
    tb_undo(&b, &cur);
    CHECK_TEXT(&b, s);
    tb_free(&b);
}

T(big_text)
{
    tbuf b;
    tb_init(&b);
    size_t n = 200000;
    char *s = malloc(n);
    for (size_t i = 0; i < n; i++) s[i] = i % 50 == 49 ? '\n' : (char)('a' + i % 26);
    tb_load(&b, s, n);
    CHECK_EQ(b.n, 4000);
    CHECK_EQ(tb_size(&b), n - 1);                /* the last newline ends the file */
    char *t = all(&b);
    CHECK_EQ(memcmp(t, s, n), 0);
    free(t);
    free(s);
    tb_free(&b);
}

T_MAIN("textbuf",
       TCASE(load_and_save_keep_the_file_as_it_was),
       TCASE(typing_newlines_and_deleting),
       TCASE(undo_and_redo_whole_steps),
       TCASE(moving_by_characters_and_words),
       TCASE(find_wraps_around_and_replace_all_is_one_step),
       TCASE(big_text))
