/* MiniOS MiniCC shared runtime - freestanding <math.h>
 * 100% original MIT code.
 *
 * Compact x87-backed libm subset (Milestone M6f/M15c).  Long double shares
 * the binary64 format because MiniOS runs the FPU in 53-bit precision, so
 * every `...l` entry point is a header-only cast to the double version.
 */
#ifndef MINICC_RT_MATH_H
#define MINICC_RT_MATH_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_MATH_H__ 202311L

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

typedef float float_t;
typedef double double_t;

#define M_PI    3.14159265358979323846
#define M_PI_2  1.57079632679489661923
#define M_PI_4  0.78539816339744830962
#define M_2_PI  0.63661977236758134308
#define M_E     2.71828182845904523536
#define M_LN2   0.69314718055994530942
#define M_LN10  2.30258509299404568402
#define M_LOG2E 1.44269504088896340736
#define M_LOG10E 0.43429448190325182765
#define M_SQRT2 1.41421356237309504880

#define HUGE_VAL  (__builtin_huge_val())
#define HUGE_VALF (__builtin_huge_valf())
#define HUGE_VALL (__builtin_huge_vall())
#define INFINITY (__builtin_inf())
#define NAN      (__builtin_nan(""))

/* ISO C 7.12: floating-point classification values. */
#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4

/* IEEE-754 classification helpers (exported, also used by the macros). */
int __rt_isnan(double x);
int __rt_isinf(double x);
int __rt_isfinite(double x);
int __rt_signbit(double x);
int __rt_fpclassify(double x);

#define isnan(x)    __rt_isnan((double)(x))
#define isinf(x)    __rt_isinf((double)(x))
#define isfinite(x) __rt_isfinite((double)(x))
#define signbit(x)  __rt_signbit((double)(x))
#define fpclassify(x) __rt_fpclassify((double)(x))
#define isnormal(x) (__rt_fpclassify((double)(x)) == FP_NORMAL)

/* Absolute value / sign */
double fabs(double x);
float fabsf(float x);
double copysign(double x, double y);
float copysignf(float x, float y);

/* Square root */
double sqrt(double x);
float sqrtf(float x);

/* Rounding */
double floor(double x);
float floorf(float x);
double ceil(double x);
float ceilf(float x);
double trunc(double x);
float truncf(float x);
double round(double x);
float roundf(float x);

/* Remainder and exponent manipulation */
double fmod(double x, double y);
float fmodf(float x, float y);
double ldexp(double x, int exp);
float ldexpf(float x, int exp);
double frexp(double x, int *exp);
float frexpf(float x, int *exp);

/* Trigonometry */
double sin(double x);
float sinf(float x);
double cos(double x);
float cosf(float x);
double tan(double x);
float tanf(float x);
double atan(double x);
float atanf(float x);
double atan2(double y, double x);
float atan2f(float y, float x);
double asin(double x);
float asinf(float x);
double acos(double x);
float acosf(float x);

/* Exponential / logarithm */
double exp(double x);
float expf(float x);
double exp2(double x);
float exp2f(float x);
double log(double x);
float logf(float x);
double log2(double x);
float log2f(float x);
double log10(double x);
float log10f(float x);
double pow(double x, double y);
float powf(float x, float y);

/* Hyperbolic */
double hypot(double x, double y);
float hypotf(float x, float y);
double sinh(double x);
float sinhf(float x);
double cosh(double x);
float coshf(float x);
double tanh(double x);
float tanhf(float x);

/* ISO C23 7.12 additions. */
double fmin(double x, double y);
float fminf(float x, float y);
double fmax(double x, double y);
float fmaxf(float x, float y);
double fdim(double x, double y);
float fdimf(float x, float y);
double fma(double x, double y, double z);
float fmaf(float x, float y, float z);
double cbrt(double x);
float cbrtf(float x);
double expm1(double x);
float expm1f(float x);
double log1p(double x);
float log1pf(float x);
double asinh(double x);
float asinhf(float x);
double acosh(double x);
float acoshf(float x);
double atanh(double x);
float atanhf(float x);
double remainder(double x, double y);
float remainderf(float x, float y);
double rint(double x);
float rintf(float x);
double nearbyint(double x);
float nearbyintf(float x);
long lrint(double x);
long lrintf(float x);
long long llrint(double x);
long long llrintf(float x);
long lround(double x);
long lroundf(float x);
long long llround(double x);
long long llroundf(float x);
double scalbn(double x, int exp);
float scalbnf(float x, int exp);

/* ------------------------------------------------------------------------- */
/* long double wrappers: zero runtime overhead because long double is         */
/* binary64 on MiniOS (x87 precision control 53 bits).                        */
/* ------------------------------------------------------------------------- */

static inline long double acosl(long double x) { return (long double)acos((double)x); }
static inline long double asinl(long double x) { return (long double)asin((double)x); }
static inline long double atanl(long double x) { return (long double)atan((double)x); }
static inline long double atan2l(long double y, long double x) { return (long double)atan2((double)y, (double)x); }
static inline long double ceill(long double x) { return (long double)ceil((double)x); }
static inline long double cosl(long double x) { return (long double)cos((double)x); }
static inline long double coshl(long double x) { return (long double)cosh((double)x); }
static inline long double expl(long double x) { return (long double)exp((double)x); }
static inline long double exp2l(long double x) { return (long double)exp2((double)x); }
static inline long double fabsl(long double x) { return (long double)fabs((double)x); }
static inline long double floorl(long double x) { return (long double)floor((double)x); }
static inline long double fmodl(long double x, long double y) { return (long double)fmod((double)x, (double)y); }
static inline long double frexpl(long double x, int *e) { return (long double)frexp((double)x, e); }
static inline long double hypotl(long double x, long double y) { return (long double)hypot((double)x, (double)y); }
static inline long double ldexpl(long double x, int e) { return (long double)ldexp((double)x, e); }
static inline long double logl(long double x) { return (long double)log((double)x); }
static inline long double log10l(long double x) { return (long double)log10((double)x); }
static inline long double log2l(long double x) { return (long double)log2((double)x); }
static inline long double powl(long double x, long double y) { return (long double)pow((double)x, (double)y); }
static inline long double roundl(long double x) { return (long double)round((double)x); }
static inline long double sinl(long double x) { return (long double)sin((double)x); }
static inline long double sinhl(long double x) { return (long double)sinh((double)x); }
static inline long double sqrtl(long double x) { return (long double)sqrt((double)x); }
static inline long double tanl(long double x) { return (long double)tan((double)x); }
static inline long double tanhl(long double x) { return (long double)tanh((double)x); }
static inline long double truncl(long double x) { return (long double)trunc((double)x); }
static inline long double copysignl(long double x, long double y) { return (long double)copysign((double)x, (double)y); }

static inline long double fminl(long double x, long double y) { return (long double)fmin((double)x, (double)y); }
static inline long double fmaxl(long double x, long double y) { return (long double)fmax((double)x, (double)y); }
static inline long double fdiml(long double x, long double y) { return (long double)fdim((double)x, (double)y); }
static inline long double fmal(long double x, long double y, long double z) { return (long double)fma((double)x, (double)y, (double)z); }
static inline long double cbrtl(long double x) { return (long double)cbrt((double)x); }
static inline long double expm1l(long double x) { return (long double)expm1((double)x); }
static inline long double log1pl(long double x) { return (long double)log1p((double)x); }
static inline long double asinhl(long double x) { return (long double)asinh((double)x); }
static inline long double acoshl(long double x) { return (long double)acosh((double)x); }
static inline long double atanhl(long double x) { return (long double)atanh((double)x); }
static inline long double remainderl(long double x, long double y) { return (long double)remainder((double)x, (double)y); }
static inline long double rintl(long double x) { return (long double)rint((double)x); }
static inline long double nearbyintl(long double x) { return (long double)nearbyint((double)x); }
static inline long lrintl(long double x) { return lrint((double)x); }
static inline long long llrintl(long double x) { return llrint((double)x); }
static inline long lroundl(long double x) { return lround((double)x); }
static inline long long llroundl(long double x) { return llround((double)x); }
static inline long double scalbnl(long double x, int e) { return (long double)scalbn((double)x, e); }

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_MATH_H */
