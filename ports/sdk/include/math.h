/* math.h for programs built against msvcrt.dll.  SPDX-License-Identifier: MIT */
#ifndef DITTO_SDK_MATH_H
#define DITTO_SDK_MATH_H
#define M_PI 3.14159265358979323846
#define HUGE_VAL __builtin_huge_val()
double sqrt(double), sin(double), cos(double), tan(double), asin(double), acos(double), atan(double);
double atan2(double, double), exp(double), log(double), log10(double), pow(double, double);
double floor(double), ceil(double), fabs(double), fmod(double, double), modf(double, double *);
double frexp(double, int *), ldexp(double, int), sinh(double), cosh(double), tanh(double);
float sqrtf(float), sinf(float), cosf(float), tanf(float), asinf(float), acosf(float), atanf(float);
float atan2f(float, float), expf(float), logf(float), log10f(float), powf(float, float), floorf(float), ceilf(float);
float fabsf(float), fmodf(float, float), modff(float, float *);
double log2(double), exp2(double), round(double), trunc(double), hypot(double, double), cbrt(double), copysign(double, double);
float log2f(float), exp2f(float), roundf(float), truncf(float), hypotf(float, float), copysignf(float, float);
long lrint(double), lround(double);
long lrintf(float), lroundf(float);
double rint(double), nearbyint(double), fmin(double, double), fmax(double, double);
float rintf(float), fminf(float, float), fmaxf(float, float);
int _isnan(double), _finite(double);
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define HUGE_VALF __builtin_huge_valf()
#define M_E 2.7182818284590452354
#define M_SQRT2 1.41421356237309504880
#define M_LN2 0.69314718055994530942
#endif
