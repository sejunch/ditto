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
/* The argument comes into [-pi, pi] in one step, in double: a loop of
 * subtractions took gamesnd32 tens of ms per refill of its streaming
 * buffer (a 659 Hz tone's phase reaches thousands of radians), long
 * enough to miss the play cursor and starve the mixer on one CPU. */
static __attribute__((unused)) float sin_(float x)
{
    const double tau = 6.283185307179586;
    double d = x;
    if (d > 3.14159265 || d < -3.14159265) d -= tau * (double)(int)(d / tau + (d >= 0 ? 0.5 : -0.5));
    x = (float)d;
    float x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
}
#define sinf(x) sin_(x)
#define cosf(x) sin_((x) + 1.57079633f)
#undef stdout
#define stdout NULL
#endif
#endif
