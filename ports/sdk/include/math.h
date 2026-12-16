/* math.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_MATH_H
#define DITTO_SDK_MATH_H
#define M_PI 3.14159265358979323846
#define HUGE_VAL __builtin_huge_val()
double sqrt(double), sin(double), cos(double), tan(double), asin(double), acos(double), atan(double);
double atan2(double, double), exp(double), log(double), log10(double), pow(double, double);
double floor(double), ceil(double), fabs(double), fmod(double, double), modf(double, double *);
double frexp(double, int *), ldexp(double, int), sinh(double), cosh(double), tanh(double);
#endif
