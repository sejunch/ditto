/* Weak symbols, common symbols, function pointers in data, strings. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int maybe(void) __attribute__((weak));
int weak_default(void) __attribute__((weak));
int weak_default(void) { return 17; }
int tentative;                              /* may be a common symbol with -fcommon */
static const char *const words[] = { "zero", "one", "two", "three" };
static int (*const table[])(const char *) = { atoi, puts };
struct big { char pad[1 << 20]; int last; } big_bss;
static jmp_buf env;

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int main(void)
{
    printf("maybe is %s\n", maybe ? "defined" : "missing");
    printf("weak_default %d\n", weak_default());
    tentative += 3;
    big_bss.last = 9;
    const char *sorted[4];
    memcpy(sorted, words, sizeof sorted);
    qsort(sorted, 4, sizeof *sorted, cmp);
    for (int i = 0; i < 4; i++) printf("%s ", sorted[i]);
    printf("\n%d %d %d\n", table[0]("42"), tentative, big_bss.last);
    table[1]("puts through a table");
    if (!setjmp(env)) longjmp(env, 1);
    else printf("longjmp ok\n");
    return 0;
}
