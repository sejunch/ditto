/*
 * crt_math.c: the Windows C runtime's mathematics, floating-point
 * control, sorting and random numbers.
 *
 * musl does the arithmetic.  What's Windows' own: errno is set when a
 * function fails (EDOM for an argument outside its domain, ERANGE for a
 * result too large), long double is double, long is 32 bits, the
 * floating-point control word has Windows' layout (_controlfp), and
 * rand() is msvcrt's generator, so a program seeded with srand(1) sees
 * the same numbers it would on Windows.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "crt.h"

/* ---- errno the Windows way ---- */

static double chk1(double x, double r)
{
    if (isnan(r) && !isnan(x)) crt_set_errno(W_EDOM);
    else if (isinf(r) && isfinite(x)) crt_set_errno(W_ERANGE);
    return r;
}

static double chk2(double x, double y, double r)
{
    if (isnan(r) && !isnan(x) && !isnan(y)) crt_set_errno(W_EDOM);
    else if (isinf(r) && isfinite(x) && isfinite(y)) crt_set_errno(W_ERANGE);
    return r;
}

/* one function, three names: double, long double (also double on Windows) and float */
#define M1(name, fn) \
    WINAPI double name(double x) { return chk1(x, fn(x)); }
#define M1F(name, fn) \
    WINAPI float name(float x) { return (float)chk1(x, fn(x)); }
#define M2(name, fn) \
    WINAPI double name(double x, double y) { return chk2(x, y, fn(x, y)); }
#define M2F(name, fn) \
    WINAPI float name(float x, float y) { return (float)chk2(x, y, fn(x, y)); }
/* functions that can't fail */
#define P1(name, fn) \
    WINAPI double name(double x) { return fn(x); }
#define P1F(name, fn) \
    WINAPI float name(float x) { return fn(x); }
#define P2(name, fn) \
    WINAPI double name(double x, double y) { return fn(x, y); }
#define P2F(name, fn) \
    WINAPI float name(float x, float y) { return fn(x, y); }

M1(crt_sin, sin)
M1(crt_sinl, sin)
M1F(crt_sinf, sinf)
M1(crt_cos, cos)
M1(crt_cosl, cos)
M1F(crt_cosf, cosf)
M1(crt_tan, tan)
M1(crt_tanl, tan)
M1F(crt_tanf, tanf)
M1(crt_asin, asin)
M1(crt_asinl, asin)
M1F(crt_asinf, asinf)
M1(crt_acos, acos)
M1(crt_acosl, acos)
M1F(crt_acosf, acosf)
P1(crt_atan, atan)
P1(crt_atanl, atan)
P1F(crt_atanf, atanf)
M2(crt_atan2, atan2)
M2(crt_atan2l, atan2)
M2F(crt_atan2f, atan2f)
M1(crt_sinh, sinh)
M1(crt_sinhl, sinh)
M1F(crt_sinhf, sinhf)
M1(crt_cosh, cosh)
M1(crt_coshl, cosh)
M1F(crt_coshf, coshf)
P1(crt_tanh, tanh)
P1(crt_tanhl, tanh)
P1F(crt_tanhf, tanhf)
M1(crt_asinh, asinh)
M1(crt_asinhl, asinh)
M1F(crt_asinhf, asinhf)
M1(crt_acosh, acosh)
M1(crt_acoshl, acosh)
M1F(crt_acoshf, acoshf)
M1(crt_atanh, atanh)
M1(crt_atanhl, atanh)
M1F(crt_atanhf, atanhf)
M1(crt_exp, exp)
M1(crt_expl, exp)
M1F(crt_expf, expf)
M1(crt_exp2, exp2)
M1(crt_exp2l, exp2)
M1F(crt_exp2f, exp2f)
M1(crt_expm1, expm1)
M1(crt_expm1l, expm1)
M1F(crt_expm1f, expm1f)
M1(crt_log, log)
M1(crt_logl, log)
M1F(crt_logf, logf)
M1(crt_log10, log10)
M1(crt_log10l, log10)
M1F(crt_log10f, log10f)
M1(crt_log2, log2)
M1(crt_log2l, log2)
M1F(crt_log2f, log2f)
M1(crt_log1p, log1p)
M1(crt_log1pl, log1p)
M1F(crt_log1pf, log1pf)
M1(crt_logb, logb)
M1(crt_logbl, logb)
M1F(crt_logbf, logbf)
M1(crt__logb, logb)
M1F(crt__logbf, logbf)
M1(crt_sqrt, sqrt)
M1(crt_sqrtl, sqrt)
M1F(crt_sqrtf, sqrtf)
P1(crt_cbrt, cbrt)
P1(crt_cbrtl, cbrt)
P1F(crt_cbrtf, cbrtf)
M2(crt_pow, pow)
M2(crt_powl, pow)
M2F(crt_powf, powf)
M2(crt_hypot, hypot)
M2(crt_hypotl, hypot)
M2F(crt_hypotf, hypotf)
M2(crt__hypot, hypot)
M2F(crt__hypotf, hypotf)
M2(crt_fmod, fmod)
M2(crt_fmodl, fmod)
M2F(crt_fmodf, fmodf)
M2(crt_remainder, remainder)
M2(crt_remainderl, remainder)
M2F(crt_remainderf, remainderf)
M1(crt_erf, erf)
M1(crt_erfl, erf)
M1F(crt_erff, erff)
M1(crt_erfc, erfc)
M1(crt_erfcl, erfc)
M1F(crt_erfcf, erfcf)
M1(crt_tgamma, tgamma)
M1(crt_tgammal, tgamma)
M1F(crt_tgammaf, tgammaf)
M1(crt_lgamma, lgamma)
M1(crt_lgammal, lgamma)
M1F(crt_lgammaf, lgammaf)
P1(crt_ceil, ceil)
P1(crt_ceill, ceil)
P1F(crt_ceilf, ceilf)
P1(crt_floor, floor)
P1(crt_floorl, floor)
P1F(crt_floorf, floorf)
P1(crt_fabs, fabs)
P1(crt_fabsl, fabs)
P1F(crt_fabsf, fabsf)
P1(crt_round, round)
P1(crt_roundl, round)
P1F(crt_roundf, roundf)
P1(crt_trunc, trunc)
P1(crt_truncl, trunc)
P1F(crt_truncf, truncf)
P1(crt_rint, rint)
P1(crt_rintl, rint)
P1F(crt_rintf, rintf)
P1(crt_nearbyint, nearbyint)
P1(crt_nearbyintl, nearbyint)
P1F(crt_nearbyintf, nearbyintf)
P2(crt_copysign, copysign)
P2(crt_copysignl, copysign)
P2F(crt_copysignf, copysignf)
P2(crt__copysign, copysign)
P2F(crt__copysignf, copysignf)
P2(crt_nextafter, nextafter)
P2(crt_nextafterl, nextafter)
P2F(crt_nextafterf, nextafterf)
P2(crt__nextafter, nextafter)
P2F(crt__nextafterf, nextafterf)
P2(crt_nexttoward, nextafter)
P2(crt_nexttowardl, nextafter)
P2(crt_fmin, fmin)
P2(crt_fminl, fmin)
P2F(crt_fminf, fminf)
P2(crt_fmax, fmax)
P2(crt_fmaxl, fmax)
P2F(crt_fmaxf, fmaxf)
P2(crt_fdim, fdim)
P2(crt_fdiml, fdim)
P2F(crt_fdimf, fdimf)
M1(crt__j0, j0)
M1(crt__j1, j1)
M1(crt__y0, y0)
M1(crt__y1, y1)

WINAPI float crt_nexttowardf(float x, double y) { return nexttowardf(x, y); }
WINAPI double crt__jn(int n, double x) { return chk1(x, jn(n, x)); }
WINAPI double crt__yn(int n, double x) { return chk1(x, yn(n, x)); }
WINAPI double crt_fma(double x, double y, double z) { return fma(x, y, z); }
WINAPI double crt_fmal(double x, double y, double z) { return fma(x, y, z); }
WINAPI float crt_fmaf(float x, float y, float z) { return fmaf(x, y, z); }
WINAPI double crt_modf(double x, double *ip) { return modf(x, ip); }
WINAPI double crt_modfl(double x, double *ip) { return modf(x, ip); }
WINAPI float crt_modff(float x, float *ip) { return modff(x, ip); }
WINAPI double crt_frexp(double x, int *e) { return frexp(x, e); }
WINAPI double crt_frexpl(double x, int *e) { return frexp(x, e); }
WINAPI float crt_frexpf(float x, int *e) { return frexpf(x, e); }
WINAPI double crt_ldexp(double x, int e) { return chk1(x, ldexp(x, e)); }
WINAPI double crt_ldexpl(double x, int e) { return chk1(x, ldexp(x, e)); }
WINAPI float crt_ldexpf(float x, int e) { return (float)chk1(x, ldexpf(x, e)); }
WINAPI double crt_scalbn(double x, int e) { return chk1(x, scalbn(x, e)); }
WINAPI double crt_scalbnl(double x, int e) { return chk1(x, scalbn(x, e)); }
WINAPI float crt_scalbnf(float x, int e) { return (float)chk1(x, scalbnf(x, e)); }
WINAPI double crt_scalbln(double x, int32_t e) { return chk1(x, scalbln(x, e)); }
WINAPI double crt_scalblnl(double x, int32_t e) { return chk1(x, scalbln(x, e)); }
WINAPI float crt_scalblnf(float x, int32_t e) { return (float)chk1(x, scalblnf(x, e)); }
WINAPI double crt__scalb(double x, int32_t e) { return chk1(x, scalbln(x, e)); }
WINAPI float crt__scalbf(float x, int32_t e) { return (float)chk1(x, scalblnf(x, e)); }
WINAPI int crt_ilogb(double x) { return ilogb(x); }
WINAPI int crt_ilogbl(double x) { return ilogb(x); }
WINAPI int crt_ilogbf(float x) { return ilogbf(x); }
WINAPI double crt_remquo(double x, double y, int *q) { return chk2(x, y, remquo(x, y, q)); }
WINAPI double crt_remquol(double x, double y, int *q) { return chk2(x, y, remquo(x, y, q)); }
WINAPI float crt_remquof(float x, float y, int *q) { return (float)chk2(x, y, remquof(x, y, q)); }
WINAPI double crt_nan(const char *s) { return nan(s); }
WINAPI double crt_nanl(const char *s) { return nan(s); }
WINAPI float crt_nanf(const char *s) { return nanf(s); }

/* the conversions to long: 32 bits on Windows */
static int32_t to_long_checked(double r)
{
    if (isnan(r) || r >= 2147483648.0 || r < -2147483648.0) {
        crt_set_errno(W_EDOM);
        return INT32_MIN;
    }
    return (int32_t)r;
}

static int64_t to_llong_checked(double r)
{
    if (isnan(r) || r >= 9223372036854775808.0 || r < -9223372036854775808.0) {
        crt_set_errno(W_EDOM);
        return INT64_MIN;
    }
    return (int64_t)r;
}

WINAPI int32_t crt_lround(double x) { return to_long_checked(round(x)); }
WINAPI int32_t crt_lroundl(double x) { return to_long_checked(round(x)); }
WINAPI int32_t crt_lroundf(float x) { return to_long_checked(roundf(x)); }
WINAPI int64_t crt_llround(double x) { return to_llong_checked(round(x)); }
WINAPI int64_t crt_llroundl(double x) { return to_llong_checked(round(x)); }
WINAPI int64_t crt_llroundf(float x) { return to_llong_checked(roundf(x)); }
WINAPI int32_t crt_lrint(double x) { return to_long_checked(rint(x)); }
WINAPI int32_t crt_lrintl(double x) { return to_long_checked(rint(x)); }
WINAPI int32_t crt_lrintf(float x) { return to_long_checked(rintf(x)); }
WINAPI int64_t crt_llrint(double x) { return to_llong_checked(rint(x)); }
WINAPI int64_t crt_llrintl(double x) { return to_llong_checked(rint(x)); }
WINAPI int64_t crt_llrintf(float x) { return to_llong_checked(rintf(x)); }

/* ---- classification ---- */

#define FPCLASS_SNAN 0x1
#define FPCLASS_QNAN 0x2
#define FPCLASS_NINF 0x4
#define FPCLASS_NN 0x8
#define FPCLASS_ND 0x10
#define FPCLASS_NZ 0x20
#define FPCLASS_PZ 0x40
#define FPCLASS_PD 0x80
#define FPCLASS_PN 0x100
#define FPCLASS_PINF 0x200

static int fpclass(double x, int quiet_bit)
{
    int neg = signbit(x) != 0;
    switch (fpclassify(x)) {
    case FP_NAN:
        return quiet_bit ? FPCLASS_QNAN : FPCLASS_SNAN;
    case FP_INFINITE:
        return neg ? FPCLASS_NINF : FPCLASS_PINF;
    case FP_ZERO:
        return neg ? FPCLASS_NZ : FPCLASS_PZ;
    case FP_SUBNORMAL:
        return neg ? FPCLASS_ND : FPCLASS_PD;
    default:
        return neg ? FPCLASS_NN : FPCLASS_PN;
    }
}

WINAPI int crt__fpclass(double x)
{
    uint64_t b;
    memcpy(&b, &x, 8);
    return fpclass(x, (b >> 51) & 1);
}

WINAPI int crt__fpclassf(float x)
{
    uint32_t b;
    memcpy(&b, &x, 4);
    return fpclass(x, (b >> 22) & 1);
}

WINAPI int crt__isnan(double x) { return isnan(x) != 0; }
WINAPI int crt__isnanf(float x) { return isnan(x) != 0; }
WINAPI int crt__finite(double x) { return isfinite(x) != 0; }
WINAPI int crt__finitef(float x) { return isfinite(x) != 0; }
WINAPI double crt__chgsign(double x) { return -x; }
WINAPI float crt__chgsignf(float x) { return -x; }

/* ucrt's fpclassify, signbit and comparisons: <math.h>'s macros call these */
#define W_FP_INFINITE 1
#define W_FP_NAN 2
#define W_FP_NORMAL (-1)
#define W_FP_SUBNORMAL (-2)
#define W_FP_ZERO 0

static short dclass(double x)
{
    switch (fpclassify(x)) {
    case FP_NAN: return W_FP_NAN;
    case FP_INFINITE: return W_FP_INFINITE;
    case FP_ZERO: return W_FP_ZERO;
    case FP_SUBNORMAL: return W_FP_SUBNORMAL;
    default: return W_FP_NORMAL;
    }
}

static int pcomp(double a, double b)
{
    if (isnan(a) || isnan(b)) return 0;
    return a < b ? 1 : a == b ? 2 : 4;
}

WINAPI short crt__dclass(double x) { return dclass(x); }
WINAPI short crt__ldclass(double x) { return dclass(x); }
WINAPI short crt__fdclass(float x) { return dclass(x); }
WINAPI short crt__dtest(double *x) { return dclass(*x); }
WINAPI short crt__ldtest(double *x) { return dclass(*x); }
WINAPI short crt__fdtest(float *x) { return dclass(*x); }
WINAPI int crt__dsign(double x) { return signbit(x) ? 0x8000 : 0; }
WINAPI int crt__ldsign(double x) { return signbit(x) ? 0x8000 : 0; }
WINAPI int crt__fdsign(float x) { return signbit(x) ? 0x8000 : 0; }
WINAPI int crt__dpcomp(double a, double b) { return pcomp(a, b); }
WINAPI int crt__ldpcomp(double a, double b) { return pcomp(a, b); }
WINAPI int crt__fdpcomp(float a, float b) { return pcomp(a, b); }

static int fma3 = 1;
WINAPI int crt__set_FMA3_enable(int on)
{
    int old = fma3;
    fma3 = on;
    return old;
}
WINAPI int crt__get_FMA3_enable(void) { return fma3; }

static void *user_matherr;
WINAPI void crt___setusermatherr(void *fn) { user_matherr = fn; }
WINAPI int crt__matherr(void *e) { return 0; }

/* ---- the floating-point control word: Windows' layout, kept in MXCSR ---- */

#define CW_EM_INEXACT 0x01
#define CW_EM_UNDERFLOW 0x02
#define CW_EM_OVERFLOW 0x04
#define CW_EM_ZERODIVIDE 0x08
#define CW_EM_INVALID 0x10
#define CW_EM_DENORMAL 0x80000
#define CW_MCW_EM 0x8001f
#define CW_MCW_RC 0x300
#define CW_MCW_DN 0x3000000
#define CW_MCW_PC 0x30000
#define CW_MCW_IC 0x40000
#define CW_PC_53 0x10000

static unsigned get_mxcsr(void)
{
    unsigned m;
    __asm__ volatile("stmxcsr %0" : "=m"(m));
    return m;
}

static void set_mxcsr(unsigned m)
{
    __asm__ volatile("ldmxcsr %0" : : "m"(m));
}

static unsigned mxcsr_to_cw(unsigned m)
{
    unsigned cw = 0;
    if (m & 0x80) cw |= CW_EM_INVALID;
    if (m & 0x100) cw |= CW_EM_DENORMAL;
    if (m & 0x200) cw |= CW_EM_ZERODIVIDE;
    if (m & 0x400) cw |= CW_EM_OVERFLOW;
    if (m & 0x800) cw |= CW_EM_UNDERFLOW;
    if (m & 0x1000) cw |= CW_EM_INEXACT;
    cw |= ((m >> 13) & 3) == 1 ? 0x100 : ((m >> 13) & 3) == 2 ? 0x200 : ((m >> 13) & 3) == 3 ? 0x300 : 0;
    /* flush-to-zero and denormals-are-zero */
    int ftz = (m >> 15) & 1, daz = (m >> 6) & 1;
    if (ftz && daz) cw |= 0x1000000;
    else if (daz) cw |= 0x3000000;
    else if (ftz) cw |= 0x2000000;
    return cw;
}

static unsigned cw_to_mxcsr(unsigned cw, unsigned m)
{
    m &= ~(0x1f80u | 0x6000u | 0x8000u | 0x40u);
    if (cw & CW_EM_INVALID) m |= 0x80;
    if (cw & CW_EM_DENORMAL) m |= 0x100;
    if (cw & CW_EM_ZERODIVIDE) m |= 0x200;
    if (cw & CW_EM_OVERFLOW) m |= 0x400;
    if (cw & CW_EM_UNDERFLOW) m |= 0x800;
    if (cw & CW_EM_INEXACT) m |= 0x1000;
    switch (cw & CW_MCW_RC) {
    case 0x100: m |= 0x2000; break;
    case 0x200: m |= 0x4000; break;
    case 0x300: m |= 0x6000; break;
    }
    switch (cw & CW_MCW_DN) {
    case 0x1000000: m |= 0x8040; break;
    case 0x2000000: m |= 0x8000; break;
    case 0x3000000: m |= 0x40; break;
    }
    return m;
}

static unsigned control(unsigned val, unsigned mask)
{
    unsigned m = get_mxcsr();
    unsigned cw = mxcsr_to_cw(m);
    mask &= CW_MCW_EM | CW_MCW_RC | CW_MCW_DN;
    if (mask) {
        cw = (cw & ~mask) | (val & mask);
        set_mxcsr(cw_to_mxcsr(cw, m));
    }
    /* the x87 unit's precision isn't used by 64-bit code; report 53 bits */
    return cw | CW_PC_53;
}

WINAPI unsigned crt__controlfp(unsigned val, unsigned mask) { return control(val, mask & ~CW_EM_DENORMAL); }
WINAPI unsigned crt__control87(unsigned val, unsigned mask) { return control(val, mask); }

WINAPI int crt__controlfp_s(unsigned *cur, unsigned val, unsigned mask)
{
    if (mask & ~(CW_MCW_EM | CW_MCW_RC | CW_MCW_DN | CW_MCW_PC | CW_MCW_IC)) {
        if (cur) *cur = control(0, 0);
        return crt_inval(W_EINVAL);
    }
    unsigned r = control(val, mask);
    if (cur) *cur = r;
    return 0;
}

WINAPI int crt___control87_2(unsigned val, unsigned mask, unsigned *x86, unsigned *sse)
{
    unsigned r = control(val, mask);
    if (x86) *x86 = r;
    if (sse) *sse = r;
    return 1;
}

static unsigned status_bits(unsigned m)
{
    unsigned s = 0;
    if (m & 0x01) s |= 0x10;            /* invalid */
    if (m & 0x02) s |= 0x80000;         /* denormal */
    if (m & 0x04) s |= 0x08;            /* zero divide */
    if (m & 0x08) s |= 0x04;            /* overflow */
    if (m & 0x10) s |= 0x02;            /* underflow */
    if (m & 0x20) s |= 0x01;            /* inexact */
    return s;
}

static unsigned mxcsr_flags(unsigned s)
{
    unsigned m = 0;
    if (s & 0x10) m |= 0x01;
    if (s & 0x80000) m |= 0x02;
    if (s & 0x08) m |= 0x04;
    if (s & 0x04) m |= 0x08;
    if (s & 0x02) m |= 0x10;
    if (s & 0x01) m |= 0x20;
    return m;
}

WINAPI unsigned crt__statusfp(void) { return status_bits(get_mxcsr()); }

WINAPI void crt__statusfp2(unsigned *x86, unsigned *sse)
{
    if (x86) *x86 = 0;
    if (sse) *sse = status_bits(get_mxcsr());
}

WINAPI unsigned crt__clearfp(void)
{
    unsigned m = get_mxcsr();
    set_mxcsr(m & ~0x3fu);
    return status_bits(m);
}

WINAPI void crt__fpreset(void)
{
    set_mxcsr(0x1f80);
}

/* <fenv.h>: fenv_t is two unsigned longs, the control word and the status */
struct w_fenv {
    uint32_t ctl, stat;
};

WINAPI int crt_fegetround(void) { return control(0, 0) & CW_MCW_RC; }

WINAPI int crt_fesetround(int r)
{
    if (r & ~CW_MCW_RC) return 1;
    control(r, CW_MCW_RC);
    return 0;
}

WINAPI int crt_feclearexcept(int e)
{
    set_mxcsr(get_mxcsr() & ~mxcsr_flags(e & 0x1f));
    return 0;
}

WINAPI int crt_fetestexcept(int e) { return status_bits(get_mxcsr()) & e & 0x1f; }

WINAPI int crt_feraiseexcept(int e)
{
    set_mxcsr(get_mxcsr() | mxcsr_flags(e & 0x1f));
    return 0;
}

WINAPI int crt_fegetexceptflag(uint32_t *f, int e)
{
    *f = status_bits(get_mxcsr()) & e & 0x1f;
    return 0;
}

WINAPI int crt_fesetexceptflag(const uint32_t *f, int e)
{
    unsigned m = get_mxcsr() & ~mxcsr_flags(e & 0x1f);
    set_mxcsr(m | mxcsr_flags(*f & e & 0x1f));
    return 0;
}

WINAPI int crt_fegetenv(struct w_fenv *env)
{
    unsigned m = get_mxcsr();
    env->ctl = mxcsr_to_cw(m);
    env->stat = status_bits(m);
    return 0;
}

WINAPI int crt_fesetenv(const struct w_fenv *env)
{
    unsigned m = cw_to_mxcsr(env->ctl, get_mxcsr()) & ~0x3fu;
    set_mxcsr(m | mxcsr_flags(env->stat));
    return 0;
}

WINAPI int crt_feholdexcept(struct w_fenv *env)
{
    crt_fegetenv(env);
    set_mxcsr((get_mxcsr() & ~0x3fu) | 0x1f80);
    return 0;
}

WINAPI int crt_feupdateenv(const struct w_fenv *env)
{
    unsigned raised = status_bits(get_mxcsr());
    crt_fesetenv(env);
    crt_feraiseexcept(raised);
    return 0;
}

/* ---- integers ---- */

typedef struct {
    int quot, rem;
} w_div_t;
typedef struct {
    int64_t quot, rem;
} w_lldiv_t;

WINAPI int crt_abs(int v) { return v < 0 ? -v : v; }
WINAPI int32_t crt_labs(int32_t v) { return v < 0 ? -v : v; }
WINAPI int64_t crt_llabs(int64_t v) { return v < 0 ? -v : v; }
WINAPI int64_t crt__abs64(int64_t v) { return v < 0 ? -v : v; }
WINAPI int64_t crt_imaxabs(int64_t v) { return v < 0 ? -v : v; }
WINAPI w_div_t crt_div(int a, int b) { return (w_div_t){a / b, a % b}; }
WINAPI w_div_t crt_ldiv(int32_t a, int32_t b) { return (w_div_t){a / b, a % b}; }
WINAPI w_lldiv_t crt_lldiv(int64_t a, int64_t b) { return (w_lldiv_t){a / b, a % b}; }
WINAPI w_lldiv_t crt_imaxdiv(int64_t a, int64_t b) { return (w_lldiv_t){a / b, a % b}; }

WINAPI unsigned crt__rotl(unsigned v, int s) { s &= 31; return s ? v << s | v >> (32 - s) : v; }
WINAPI unsigned crt__rotr(unsigned v, int s) { s &= 31; return s ? v >> s | v << (32 - s) : v; }
WINAPI uint32_t crt__lrotl(uint32_t v, int s) { return crt__rotl(v, s); }
WINAPI uint32_t crt__lrotr(uint32_t v, int s) { return crt__rotr(v, s); }
WINAPI uint64_t crt__rotl64(uint64_t v, int s) { s &= 63; return s ? v << s | v >> (64 - s) : v; }
WINAPI uint64_t crt__rotr64(uint64_t v, int s) { s &= 63; return s ? v >> s | v << (64 - s) : v; }
WINAPI uint16_t crt__byteswap_ushort(uint16_t v) { return __builtin_bswap16(v); }
WINAPI uint32_t crt__byteswap_ulong(uint32_t v) { return __builtin_bswap32(v); }
WINAPI uint64_t crt__byteswap_uint64(uint64_t v) { return __builtin_bswap64(v); }

WINAPI void crt__swab(char *src, char *dst, int n)
{
    for (int i = 0; i + 1 < n; i += 2) {
        char a = src[i], b = src[i + 1];
        dst[i] = b;
        dst[i + 1] = a;
    }
}

/* ---- sorting and searching: the comparison is a Windows function ---- */

typedef int(WINAPI *cmp_fn)(const void *, const void *);
typedef int(WINAPI *cmp_ctx_fn)(void *, const void *, const void *);

struct cmp_ctx {
    cmp_ctx_fn fn;
    void *ctx;
};

static int call_cmp(const void *a, const void *b, void *fn)
{
    return ((cmp_fn)fn)(a, b);
}

static int call_cmp_ctx(const void *a, const void *b, void *p)
{
    struct cmp_ctx *c = p;
    return c->fn(c->ctx, a, b);
}

WINAPI void crt_qsort(void *base, size_t n, size_t size, cmp_fn cmp)
{
    if (!cmp || (n && !base)) {
        crt_inval(W_EINVAL);
        return;
    }
    qsort_r(base, n, size, call_cmp, (void *)cmp);
}

WINAPI void crt_qsort_s(void *base, size_t n, size_t size, cmp_ctx_fn cmp, void *ctx)
{
    if (!cmp || (n && !base)) {
        crt_inval(W_EINVAL);
        return;
    }
    struct cmp_ctx c = {cmp, ctx};
    qsort_r(base, n, size, call_cmp_ctx, &c);
}

static void *bsearch_any(const void *key, const void *base, size_t n, size_t size,
                         int (*cmp)(const void *, const void *, void *), void *ctx)
{
    const char *lo = base;
    while (n) {
        const char *mid = lo + (n / 2) * size;
        int c = cmp(key, mid, ctx);
        if (!c) return (void *)mid;
        if (c > 0) {
            lo = mid + size;
            n -= n / 2 + 1;
        } else {
            n /= 2;
        }
    }
    return NULL;
}

WINAPI void *crt_bsearch(const void *key, const void *base, size_t n, size_t size, cmp_fn cmp)
{
    if (!cmp) return crt_inval(W_EINVAL), NULL;
    return bsearch_any(key, base, n, size, call_cmp, (void *)cmp);
}

WINAPI void *crt_bsearch_s(const void *key, const void *base, size_t n, size_t size, cmp_ctx_fn cmp, void *ctx)
{
    if (!cmp) return crt_inval(W_EINVAL), NULL;
    struct cmp_ctx c = {cmp, ctx};
    return bsearch_any(key, base, n, size, call_cmp_ctx, &c);
}

WINAPI void *crt__lfind(const void *key, const void *base, unsigned *n, unsigned size, cmp_fn cmp)
{
    const char *p = base;
    for (unsigned i = 0; i < *n; i++, p += size)
        if (!cmp(key, p)) return (void *)p;
    return NULL;
}

WINAPI void *crt__lfind_s(const void *key, const void *base, unsigned *n, size_t size, cmp_ctx_fn cmp, void *ctx)
{
    const char *p = base;
    for (unsigned i = 0; i < *n; i++, p += size)
        if (!cmp(ctx, key, p)) return (void *)p;
    return NULL;
}

WINAPI void *crt__lsearch(const void *key, void *base, unsigned *n, unsigned size, cmp_fn cmp)
{
    void *r = crt__lfind(key, base, n, size, cmp);
    if (r) return r;
    r = (char *)base + (size_t)*n * size;
    memcpy(r, key, size);
    ++*n;
    return r;
}

/* ---- random numbers: msvcrt's generator, one seed per thread ---- */

static __thread uint32_t seed = 1;

WINAPI void crt_srand(unsigned s) { seed = s; }

WINAPI int crt_rand(void)
{
    seed = seed * 214013 + 2531011;
    return (seed >> 16) & 0x7fff;
}

WINAPI int crt_rand_s(unsigned *out)
{
    if (!out) return crt_inval(W_EINVAL);
    if (getrandom(out, sizeof *out, 0) != sizeof *out) return W_ENOMEM;
    return 0;
}
