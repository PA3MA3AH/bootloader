#ifndef CFOS_MATH_RENAME_H
#define CFOS_MATH_RENAME_H

/* Keep the kernel implementations separate from host libm and compiler builtins. */
#ifndef CFOS_LIBM
#define fabs   tcc_math_fabs
#define fmod   tcc_math_fmod
#define floor  tcc_math_floor
#define ceil   tcc_math_ceil
#define sqrt   tcc_math_sqrt
#define pow    tcc_math_pow
#define log    tcc_math_log
#define log10  tcc_math_log10
#define exp    tcc_math_exp
#define expm1  tcc_math_expm1
#define sin    tcc_math_sin
#define cos    tcc_math_cos
#define tan    tcc_math_tan
#define asin   tcc_math_asin
#define acos   tcc_math_acos
#define atan   tcc_math_atan
#define atan2  tcc_math_atan2
#define sinh   tcc_math_sinh
#define cosh   tcc_math_cosh
#define tanh   tcc_math_tanh
#define isnan  tcc_math_isnan
#define isinf  tcc_math_isinf
#define scalbn  tcc_math_scalbn
#define scalbnl tcc_math_scalbnl
#define ldexpl  tcc_math_ldexpl
#define copysignl tcc_math_copysignl
#define fmodl tcc_math_fmodl
#define fabsl tcc_math_fabsl
#endif

#include "api.h"
double scalbn(double, int);
long double scalbnl(long double, int);
long double ldexpl(long double, int);
long double copysignl(long double, long double);
long double fmodl(long double, long double);
long double fabsl(long double);

#endif
