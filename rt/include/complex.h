/* MiniOS MiniCC shared runtime - freestanding <complex.h> (ISO C23 7.3).
 * 100% original MIT code.
 *
 * `float _Complex` and `double _Complex` use the ISO C23 6.2.5p16 layout
 * (two real components, immediately adjacent).  `long double` is binary64
 * on MiniOS (x87 precision control 53 bits), so every `...l` entry point is
 * a header-only cast to the double version with zero runtime overhead.
 */
#ifndef MINICC_RT_COMPLEX_H
#define MINICC_RT_COMPLEX_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_COMPLEX_H__ 202311L

#include <math.h>

#ifndef __cplusplus
#define complex _Complex
#endif

#define _Complex_I (__builtin_complex(0.0f, 1.0f))
#define I _Complex_I

#define CMPLX(x, y)  (__builtin_complex((double)(x), (double)(y)))
#define CMPLXF(x, y) (__builtin_complex((float)(x), (float)(y)))
#define CMPLXL(x, y) (__builtin_complex((long double)(x), (long double)(y)))

/* creal / cimag / cabs / carg */
double creal(double _Complex z);
float crealf(float _Complex z);
double cimag(double _Complex z);
float cimagf(float _Complex z);
double cabs(double _Complex z);
float cabsf(float _Complex z);
double carg(double _Complex z);
float cargf(float _Complex z);

/* conj / cproj / cexp / clog / csqrt */
double _Complex conj(double _Complex z);
float _Complex conjf(float _Complex z);
double _Complex cproj(double _Complex z);
float _Complex cprojf(float _Complex z);
double _Complex cexp(double _Complex z);
float _Complex cexpf(float _Complex z);
double _Complex clog(double _Complex z);
float _Complex clogf(float _Complex z);
double _Complex csqrt(double _Complex z);
float _Complex csqrtf(float _Complex z);

/* cpow */
double _Complex cpow(double _Complex x, double _Complex y);
float _Complex cpowf(float _Complex x, float _Complex y);

/* trigonometric */
double _Complex csin(double _Complex z);
float _Complex csinf(float _Complex z);
double _Complex ccos(double _Complex z);
float _Complex ccosf(float _Complex z);
double _Complex ctan(double _Complex z);
float _Complex ctanf(float _Complex z);

/* hyperbolic */
double _Complex csinh(double _Complex z);
float _Complex csinhf(float _Complex z);
double _Complex ccosh(double _Complex z);
float _Complex ccoshf(float _Complex z);
double _Complex ctanh(double _Complex z);
float _Complex ctanhf(float _Complex z);

/* inverse trigonometric */
double _Complex casin(double _Complex z);
float _Complex casinf(float _Complex z);
double _Complex cacos(double _Complex z);
float _Complex cacosf(float _Complex z);
double _Complex catan(double _Complex z);
float _Complex catanf(float _Complex z);

/* inverse hyperbolic */
double _Complex casinh(double _Complex z);
float _Complex casinhf(float _Complex z);
double _Complex cacosh(double _Complex z);
float _Complex cacoshf(float _Complex z);
double _Complex catanh(double _Complex z);
float _Complex catanhf(float _Complex z);

/* long double wrappers (binary64 on MiniOS) */
static inline long double creall(long double _Complex z) { return (long double)creal((double _Complex)z); }
static inline long double cimagl(long double _Complex z) { return (long double)cimag((double _Complex)z); }
static inline long double cabsl(long double _Complex z) { return (long double)cabs((double _Complex)z); }
static inline long double cargl(long double _Complex z) { return (long double)carg((double _Complex)z); }

static inline long double _Complex conjl(long double _Complex z) { return (long double _Complex)conj((double _Complex)z); }
static inline long double _Complex cprojl(long double _Complex z) { return (long double _Complex)cproj((double _Complex)z); }
static inline long double _Complex cexpl(long double _Complex z) { return (long double _Complex)cexp((double _Complex)z); }
static inline long double _Complex clogl(long double _Complex z) { return (long double _Complex)clog((double _Complex)z); }
static inline long double _Complex csqrtl(long double _Complex z) { return (long double _Complex)csqrt((double _Complex)z); }
static inline long double _Complex cpowl(long double _Complex x, long double _Complex y) { return (long double _Complex)cpow((double _Complex)x, (double _Complex)y); }

static inline long double _Complex csinl(long double _Complex z) { return (long double _Complex)csin((double _Complex)z); }
static inline long double _Complex ccosl(long double _Complex z) { return (long double _Complex)ccos((double _Complex)z); }
static inline long double _Complex ctanl(long double _Complex z) { return (long double _Complex)ctan((double _Complex)z); }
static inline long double _Complex csinhl(long double _Complex z) { return (long double _Complex)csinh((double _Complex)z); }
static inline long double _Complex ccoshl(long double _Complex z) { return (long double _Complex)ccosh((double _Complex)z); }
static inline long double _Complex ctanhl(long double _Complex z) { return (long double _Complex)ctanh((double _Complex)z); }
static inline long double _Complex casinl(long double _Complex z) { return (long double _Complex)casin((double _Complex)z); }
static inline long double _Complex cacosl(long double _Complex z) { return (long double _Complex)cacos((double _Complex)z); }
static inline long double _Complex catanl(long double _Complex z) { return (long double _Complex)catan((double _Complex)z); }
static inline long double _Complex casinhl(long double _Complex z) { return (long double _Complex)casinh((double _Complex)z); }
static inline long double _Complex cacoshl(long double _Complex z) { return (long double _Complex)cacosh((double _Complex)z); }
static inline long double _Complex catanhl(long double _Complex z) { return (long double _Complex)catanh((double _Complex)z); }

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_COMPLEX_H */
