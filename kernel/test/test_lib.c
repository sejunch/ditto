/* Unit tests: deck, formatting, strings.  SPDX-License-Identifier: MIT */
#include <kernel/ktest.h>
#include <kernel/deck.h>
#include <kernel/printk.h>
#include <lib/format.h>
#include <lib/string.h>
#include <lib/utf8.h>
#include <lib/crc32c.h>

struct item { int v; struct deck_node node; };

KTEST(deck_both_ends)
{
    struct deck d;
    deck_init(&d);
    struct item it[5];
    for (int i = 0; i < 5; i++) { it[i].v = i; deck_node_init(&it[i].node); }
    deck_push_back(&d, &it[0].node);    /* 0 */
    deck_push_back(&d, &it[1].node);    /* 0 1 */
    deck_push_front(&d, &it[2].node);   /* 2 0 1 */
    deck_push_front(&d, &it[3].node);   /* 3 2 0 1 */
    deck_push_back(&d, &it[4].node);    /* 3 2 0 1 4 */
    KEXPECT_EQ(deck_count(&d), 5);
    KEXPECT_EQ(deck_entry(deck_front(&d), struct item, node)->v, 3);
    KEXPECT_EQ(deck_entry(deck_back(&d), struct item, node)->v, 4);
    deck_remove(&d, &it[0].node);       /* 3 2 1 4 */
    KEXPECT(!deck_node_linked(&it[0].node));
    int expect[] = { 3, 2, 1, 4 }, k = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &d) KEXPECT_EQ(deck_entry(pos, struct item, node)->v, expect[k++]);
    KEXPECT_EQ(k, 4);
    KEXPECT_EQ(deck_entry(deck_pop_back(&d), struct item, node)->v, 4);
    KEXPECT_EQ(deck_entry(deck_pop_front(&d), struct item, node)->v, 3);
    KEXPECT_EQ(deck_entry(deck_pop_front(&d), struct item, node)->v, 2);
    KEXPECT_EQ(deck_entry(deck_pop_front(&d), struct item, node)->v, 1);
    KEXPECT(deck_empty(&d));
    KEXPECT(deck_pop_front(&d) == NULL);
    KEXPECT(deck_pop_back(&d) == NULL);
}

KTEST(deck_splice)
{
    struct deck a, b;
    deck_init(&a);
    deck_init(&b);
    struct item it[4];
    for (int i = 0; i < 4; i++) { it[i].v = i; deck_push_back(i < 2 ? &a : &b, &it[i].node); }
    deck_splice_back(&a, &b);
    KEXPECT_EQ(deck_count(&a), 4);
    KEXPECT(deck_empty(&b));
    struct deck_node *pos, *tmp;
    int k = 0;
    deck_for_each(pos, tmp, &a) KEXPECT_EQ(deck_entry(pos, struct item, node)->v, k++);
    k = 3;
    deck_for_each_reverse(pos, tmp, &a) KEXPECT_EQ(deck_entry(pos, struct item, node)->v, k--);
}

static const char *fmt(const char *f, ...) __printf(1, 2);
static const char *fmt(const char *f, ...)
{
    static char buf[128];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

KTEST(format_integers)
{
    KEXPECT_STREQ(fmt("%d", 0), "0");
    KEXPECT_STREQ(fmt("%d", -42), "-42");
    KEXPECT_STREQ(fmt("%5d|%-5d|%05d", 42, 42, 42), "   42|42   |00042");
    KEXPECT_STREQ(fmt("%+d % d", 7, 7), "+7  7");
    KEXPECT_STREQ(fmt("%x %X %#x %#o", 255, 255, 255, 8), "ff FF 0xff 010");
    KEXPECT_STREQ(fmt("%ld", (long)-9223372036854775807L - 1), "-9223372036854775808");
    KEXPECT_STREQ(fmt("%lu", 18446744073709551615UL), "18446744073709551615");
    KEXPECT_STREQ(fmt("%.3d", 5), "005");
    KEXPECT_STREQ(fmt("%.0d", 0), "");
    KEXPECT_STREQ(fmt("%hhu", 257), "1");
    KEXPECT_STREQ(fmt("%016lx", 0xdeadbeefUL), "00000000deadbeef");
    KEXPECT_STREQ(fmt("%*d", 4, 1), "   1");
}

KTEST(format_strings)
{
    KEXPECT_STREQ(fmt("%s|%5s|%-5s|%.2s", "ab", "ab", "ab", "abc"), "ab|   ab|ab   |ab");
    KEXPECT_STREQ(fmt("%c%c", 'h', 'i'), "hi");
    KEXPECT_STREQ(fmt("%s", (char *)NULL), "(null)");
    KEXPECT_STREQ(fmt("100%%"), "100%");
    KEXPECT_STREQ(fmt("%p", (void *)0x1000), "0x1000");
    KEXPECT_STREQ(fmt("한글 %s", "출력"), "한글 출력");
    char small[4];
    int n = snprintf(small, sizeof small, "%s", "hello");
    KEXPECT_EQ(n, 5);
    KEXPECT_STREQ(small, "hel");
}

KTEST(string_functions)
{
    char buf[16];
    KEXPECT_EQ(strlcpy(buf, "hello world", 6), 11);
    KEXPECT_STREQ(buf, "hello");
    KEXPECT_EQ(strlcat(buf, "!!", sizeof buf), 7);
    KEXPECT_STREQ(buf, "hello!!");
    KEXPECT(strcmp("a", "b") < 0);
    KEXPECT(strncmp("abcd", "abce", 3) == 0);
    KEXPECT_STREQ(strstr("find the needle", "needle"), "needle");
    KEXPECT(strstr("abc", "x") == NULL);
    KEXPECT_EQ(strtoul("0x1F", NULL, 0), 31);
    KEXPECT_EQ(strtol("-123", NULL, 10), -123);
    char ov[8] = "abcdefg";
    memmove(ov + 2, ov, 4);
    KEXPECT_STREQ(ov, "ababcdg");
    memmove(ov, ov + 1, 4);
    KEXPECT_STREQ(ov, "babccdg");
}

const char *ksym_lookup(uint64_t addr, uint64_t *off);
uint64_t ksym_address(const char *name);

KTEST(kallsyms_lookup)
{
    uint64_t a = ksym_address("kmain");
    KEXPECT(a != 0);
    uint64_t off = 99;
    const char *name = ksym_lookup(a + 3, &off);
    KEXPECT(name != NULL);
    KEXPECT_STREQ(name, "kmain");
    KEXPECT_EQ(off, 3);
    KEXPECT(ksym_lookup(0x1234, NULL) == NULL);
}

KTEST(utf8_widths)
{
    KEXPECT_EQ(wcwidth_cp('a'), 1);
    KEXPECT_EQ(wcwidth_cp(0x1B), -1);          /* control */
    KEXPECT_EQ(wcwidth_cp(0xD55C), 2);         /* 한 */
    KEXPECT_EQ(wcwidth_cp(0x1100), 2);         /* leading jamo ㄱ */
    KEXPECT_EQ(wcwidth_cp(0x1161), 0);         /* conjoining vowel ㅏ */
    KEXPECT_EQ(wcwidth_cp(0x11A8), 0);         /* conjoining final ㄱ */
    KEXPECT_EQ(wcwidth_cp(0x3131), 2);         /* compatibility jamo ㄱ */
    KEXPECT_EQ(wcwidth_cp(0x4E00), 2);         /* CJK 一 */
    KEXPECT_EQ(wcwidth_cp(0x0301), 0);         /* combining acute */
    KEXPECT_EQ(wcwidth_cp(0x200B), 0);         /* zero-width space */
    KEXPECT_EQ(wcwidth_cp(0xFF21), 2);         /* fullwidth Ａ */
    KEXPECT_EQ(wcwidth_cp(0x1F600), 2);        /* emoji */
    KEXPECT_EQ(wcwidth_cp(0x00E9), 1);         /* é */
}

KTEST(utf8_decoding)
{
    uint32_t cp;
    const uint8_t han[] = { 0xED, 0x95, 0x9C };
    KEXPECT_EQ(utf8_decode(han, 3, &cp), 3);
    KEXPECT_EQ(cp, 0xD55C);
    KEXPECT_EQ(utf8_decode(han, 2, &cp), 1);   /* truncated */
    KEXPECT_EQ(cp, 0xFFFD);
    const uint8_t overlong[] = { 0xC0, 0x80 };
    KEXPECT_EQ(utf8_decode(overlong, 2, &cp), 1);
    KEXPECT_EQ(cp, 0xFFFD);
    const uint8_t surrogate[] = { 0xED, 0xA0, 0x80 };
    KEXPECT_EQ(utf8_decode(surrogate, 3, &cp), 1);
    KEXPECT_EQ(cp, 0xFFFD);
    const uint8_t emoji[] = { 0xF0, 0x9F, 0x98, 0x80 };
    KEXPECT_EQ(utf8_decode(emoji, 4, &cp), 4);
    KEXPECT_EQ(cp, 0x1F600);
    KEXPECT(utf8_is_cont(0x95));
    KEXPECT(!utf8_is_cont(0xED));
    KEXPECT_EQ(utf8_seq_len(0xED), 3);
}

KTEST(crc32c_vectors)
{
    /* The check value, and RFC 3720 (iSCSI) B.4's 32 zero bytes. */
    KEXPECT_EQ(crc32c(0, "123456789", 9), 0xE3069283u);
    static const uint8_t zeros[32];
    KEXPECT_EQ(crc32c(0, zeros, 32), 0x8A9136AAu);
    uint8_t ones[32];
    for (int i = 0; i < 32; i++) ones[i] = 0xFF;
    KEXPECT_EQ(crc32c(0, ones, 32), 0x62A8AB43u);
    /* Continuing over a second piece equals one pass over both. */
    KEXPECT_EQ(crc32c(crc32c(0, "12345", 5), "6789", 4), 0xE3069283u);
}
