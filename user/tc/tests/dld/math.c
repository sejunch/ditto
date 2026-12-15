/* libm, floating point formatting, and a long-double constant pool. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    double x = argc + 0.5;
    printf("%.6f %.6f %.6f %.6f\n", sin(x), exp(x), log(x), pow(x, 2.5));
    long double l = 1.0L / 3;
    printf("%.15Lf %g %e\n", l, strtod("1e-5", NULL), 6.02e23);
    printf("%s\n", argv[0] ? "argv ok" : "no argv");
    return (int)floor(x * 10) % 256;
}
