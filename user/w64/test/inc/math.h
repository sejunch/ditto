/* the float functions of msvcrt.dll that the game uses.  SPDX-License-Identifier: MIT */
#ifndef DITTO_W_MATH_H
#define DITTO_W_MATH_H
float sinf(float), cosf(float), tanf(float), atan2f(float, float), sqrtf(float), fabsf(float), floorf(float),
    ceilf(float), fmodf(float, float), hypotf(float, float), powf(float, float), expf(float), logf(float);
int ilogbf(float);
long lrintf(float);
double sqrt(double), sin(double), cos(double), floor(double), fabs(double), pow(double, double);
#endif
