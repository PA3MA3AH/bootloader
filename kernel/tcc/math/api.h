#ifndef CFOS_MATH_H
#define CFOS_MATH_H

/* Also embedded verbatim as <math.h> for programs compiled inside CFOS. */
#define M_E        2.71828182845904523536
#define M_LOG2E    1.44269504088896340736
#define M_LOG10E   0.434294481903251827651
#define M_LN2      0.693147180559945309417
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.785398163397448309616
#define M_1_PI     0.318309886183790671538
#define M_2_PI     0.636619772367581343076
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.707106781186547524401
#ifndef NAN
#define NAN        (0.0/0.0)
#endif
#ifndef INFINITY
#define INFINITY   (1.0/0.0)
#endif
#define HUGE_VAL   INFINITY

double fabs(double);
double fmod(double, double);
double floor(double);
double ceil(double);
double sqrt(double);
double pow(double, double);
double log(double);
double log10(double);
double exp(double);
double expm1(double);
double sin(double);
double cos(double);
double tan(double);
double asin(double);
double acos(double);
double atan(double);
double atan2(double, double);
double sinh(double);
double cosh(double);
double tanh(double);
int isnan(double);
int isinf(double);

#endif
