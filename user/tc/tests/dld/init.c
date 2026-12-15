/* Constructors, destructors, atexit and their order. */
#include <stdio.h>
#include <stdlib.h>

static int order[8], n;
__attribute__((constructor(101))) static void first(void) { order[n++] = 1; }
__attribute__((constructor(200))) static void second(void) { order[n++] = 2; }
__attribute__((constructor)) static void third(void) { order[n++] = 3; }
__attribute__((destructor)) static void bye(void) { printf("destructor\n"); }
static void at(void) { printf("atexit\n"); }

int main(void)
{
    atexit(at);
    for (int i = 0; i < n; i++) printf("ctor %d\n", order[i]);
    return n;
}
