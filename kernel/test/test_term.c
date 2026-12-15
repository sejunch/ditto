/*
 * test_term.c: the terminal emulator's grid, with wide (Hangul) characters.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/ktest.h>
#include <kernel/term.h>
#include <lib/string.h>

#define FW 10
#define FH 3

/* A screen that remembers what was drawn where. */
static struct {
    uint32_t ch[FH][FW];
    uint8_t width[FH][FW];
    uint8_t bg[FH][FW];
    int cx, cy, cw;
} fake;

static void fake_put(struct screen *s, int x, int y, uint32_t ch, struct cell_attr a, int width)
{
    (void)s;
    fake.ch[y][x] = ch;
    fake.width[y][x] = (uint8_t)width;
    fake.bg[y][x] = a.bg;
    if (width == 2) { fake.ch[y][x + 1] = 0; fake.width[y][x + 1] = 0; }
}

static void fake_move(struct screen *s, int dst, int src, int n)
{
    (void)s;
    memmove(fake.ch[dst], fake.ch[src], (size_t)n * sizeof fake.ch[0]);
    memmove(fake.width[dst], fake.width[src], (size_t)n * sizeof fake.width[0]);
    memmove(fake.bg[dst], fake.bg[src], (size_t)n * sizeof fake.bg[0]);
}

static void fake_cursor(struct screen *s, int x, int y, bool visible, int width)
{
    (void)s;
    (void)visible;
    fake.cx = x;
    fake.cy = y;
    fake.cw = width;
}

static struct screen fake_screen = { FW, FH, NULL, fake_put, fake_move, fake_cursor, false };
static struct cell fake_cells[FW * FH];
static struct term tt;

static void fresh(void)
{
    memset(&fake, 0, sizeof fake);
    term_init(&tt, &fake_screen, fake_cells);
}

static void w(const char *s)
{
    term_write(&tt, s, strlen(s));
}

/* Row y as the grid has it: wide characters once, as UTF-8 would print. */
static const char *row(int y)
{
    static char buf[64];
    size_t n = 0;
    for (int x = 0; x < FW; x++) {
        uint32_t c = term_char_at(&tt, x, y);
        if (!c) continue;
        if (c < 0x80) buf[n++] = (char)c;
        else {      /* three bytes: all the tests use */
            buf[n++] = (char)(0xE0 | (c >> 12));
            buf[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            buf[n++] = (char)(0x80 | (c & 0x3F));
        }
    }
    while (n && buf[n - 1] == ' ') n--;
    buf[n] = 0;
    return buf;
}

KTEST(term_hangul_takes_two_columns)
{
    fresh();
    w("가나a");
    KEXPECT_STREQ(row(0), "가나a");
    KEXPECT_EQ(term_char_at(&tt, 0, 0), 0xAC00);
    KEXPECT_EQ(term_char_at(&tt, 1, 0), 0);
    KEXPECT_EQ(term_char_at(&tt, 2, 0), 0xB098);
    KEXPECT_EQ(term_char_at(&tt, 4, 0), 'a');
    KEXPECT_EQ(tt.x, 5);
    /* The screen was asked for one glyph two cells wide. */
    KEXPECT_EQ(fake.ch[0][0], 0xAC00);
    KEXPECT_EQ(fake.width[0][0], 2);
    KEXPECT_EQ(fake.width[0][4], 1);
    /* The cursor on a wide character covers both halves. */
    w("\r");
    KEXPECT_EQ(fake.cw, 2);
}

KTEST(term_wide_char_does_not_split_at_the_edge)
{
    fresh();
    w("123456789한");
    KEXPECT_STREQ(row(0), "123456789");
    KEXPECT_STREQ(row(1), "한");
    KEXPECT_EQ(tt.y, 1);
    KEXPECT_EQ(tt.x, 2);
    /* Exactly filling the line leaves the cursor in the last column. */
    fresh();
    w("12345678한");
    KEXPECT_STREQ(row(0), "12345678한");
    KEXPECT_EQ(tt.y, 0);
    KEXPECT(tt.wrap_pending);
    w("x");
    KEXPECT_STREQ(row(1), "x");
}

KTEST(term_writing_over_half_a_wide_char)
{
    fresh();
    w("가나다\r\033[1Cx");      /* over the right half of 가 */
    KEXPECT_STREQ(row(0), " x나다");
    KEXPECT_EQ(fake.ch[0][0], ' ');
    w("\r\033[3Cy");            /* over the right half of 나 */
    KEXPECT_STREQ(row(0), " x y다");
    w("\r\033[4C라");           /* a wide one over the left half of 다 */
    KEXPECT_STREQ(row(0), " x y라");
    KEXPECT_EQ(term_char_at(&tt, 6, 0), ' ');
    KEXPECT_EQ(fake.ch[0][6], ' ');
}

KTEST(term_erase_cuts_wide_chars_whole)
{
    fresh();
    w("가나다\r\033[3C\033[K");   /* erase from the right half of 나 */
    KEXPECT_STREQ(row(0), "가");
    fresh();
    w("가나\r\033[1C\033[1X");    /* erase one cell: the right half of 가 */
    KEXPECT_STREQ(row(0), "  나");
}

KTEST(term_insert_and_delete_chars)
{
    fresh();
    w("ab한cd\r\033[1P");
    KEXPECT_STREQ(row(0), "b한cd");
    KEXPECT_EQ(fake.ch[0][1], 0xD55C);
    KEXPECT_EQ(fake.width[0][1], 2);
    w("\r\033[2@");
    KEXPECT_STREQ(row(0), "  b한cd");
    /* Pushed against the edge, a wide char that no longer fits is gone. */
    w("\r\033[4@");
    KEXPECT_STREQ(row(0), "      b한c");
    w("\r\033[2@");
    KEXPECT_STREQ(row(0), "        b");
    KEXPECT_EQ(fake.ch[0][9], ' ');
    /* Deleting from inside a wide char takes the whole of it. */
    fresh();
    w("x가y\r\033[2C\033[1P");
    KEXPECT_STREQ(row(0), "x y");
}

KTEST(term_scrolling_keeps_wide_chars)
{
    fresh();
    w("한\r\n글\r\n자\r\n끝");
    KEXPECT_STREQ(row(0), "글");
    KEXPECT_STREQ(row(1), "자");
    KEXPECT_STREQ(row(2), "끝");
    KEXPECT_EQ(fake.ch[0][0], 0xAE00);
    KEXPECT_EQ(fake.width[0][0], 2);
}

KTEST(term_overlay_leaves_the_text_alone)
{
    fresh();
    w("ab");
    term_set_overlay(&tt, 0xD55C);      /* 한, being typed */
    KEXPECT_EQ(fake.ch[0][2], 0xD55C);
    KEXPECT_EQ(fake.width[0][2], 2);
    KEXPECT_EQ(fake.bg[0][2], 7);
    KEXPECT_EQ(term_char_at(&tt, 2, 0), ' ');
    term_set_overlay(&tt, 0x314E);      /* ㅎ: changed */
    KEXPECT_EQ(fake.ch[0][2], 0x314E);
    term_set_overlay(&tt, 0);
    KEXPECT_EQ(fake.ch[0][2], ' ');
    KEXPECT_EQ(fake.width[0][2], 1);
    KEXPECT_EQ(fake.ch[0][3], ' ');
    /* Output while it is up: it moves along with the cursor. */
    term_set_overlay(&tt, 0xAC00);
    w("c");
    KEXPECT_STREQ(row(0), "abc");
    KEXPECT_EQ(fake.ch[0][2], 'c');
    KEXPECT_EQ(fake.ch[0][3], 0xAC00);
    term_set_overlay(&tt, 0);
}
