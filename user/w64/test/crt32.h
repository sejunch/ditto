/*
 * crt32.h: for the test programs built for 32-bit Windows as well
 * (vkcheck.c, d3dcheck.c), included after the C headers.  msvcrt.dll for
 * x86 has no sinf or cosf (MSVC inlines them), and stdout is reached
 * another way there; fflush(NULL) flushes it too.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef CRT32_H
#define CRT32_H
#ifndef _WIN64
static __attribute__((unused)) float sin_(float x)
{
    const float pi = 3.14159265f;
    while (x > pi) x -= 2 * pi;
    while (x < -pi) x += 2 * pi;
    float x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
}
#define sinf(x) sin_(x)
#define cosf(x) sin_((x) + 1.57079633f)
#undef stdout
#define stdout NULL
#endif
#endif
