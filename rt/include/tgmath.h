/* MiniOS MiniCC shared runtime - freestanding <tgmath.h> (ISO C23 7.27).
 * 100% original MIT code.
 *
 * Header-only type-generic wrappers built on `_Generic`.  A single argument
 * dispatches on its own type; two-argument functions return float only when
 * BOTH arguments are float, so `pow(2.0f, 3)` correctly selects the double
 * `pow` (N3220 7.27).  Integer arguments therefore always promote to double.
 * `long double` has the binary64 format on MiniOS, so it uses the double
 * entry points.
 *
 * M15d: <tgmath.h> includes <complex.h> (N3220 7.27p1) and dispatches every
 * shared real/complex function: float -> *f, float _Complex -> c*f,
 * double _Complex -> c*, and double/integer -> the double entry point.
 */
#ifndef MINICC_RT_TGMATH_H
#define MINICC_RT_TGMATH_H

#define __STDC_VERSION_TGMATH_H__ 202311L

#include <math.h>
#include <complex.h>

#define acos(x)   _Generic((x), float: acosf, float _Complex: cacosf, \
                           double _Complex: cacos, default: acos)(x)
#define asin(x)   _Generic((x), float: asinf, float _Complex: casinf, \
                           double _Complex: casin, default: asin)(x)
#define atan(x)   _Generic((x), float: atanf, float _Complex: catanf, \
                           double _Complex: catan, default: atan)(x)
#define acosh(x)  _Generic((x), float: acoshf, float _Complex: cacoshf, \
                           double _Complex: cacosh, default: acosh)(x)
#define asinh(x)  _Generic((x), float: asinhf, float _Complex: casinhf, \
                           double _Complex: casinh, default: asinh)(x)
#define atanh(x)  _Generic((x), float: atanhf, float _Complex: catanhf, \
                           double _Complex: catanh, default: atanh)(x)
#define ceil(x)   _Generic((x), float: ceilf,   default: ceil)(x)
#define cos(x)    _Generic((x), float: cosf, float _Complex: ccosf, \
                           double _Complex: ccos, default: cos)(x)
#define cosh(x)   _Generic((x), float: coshf, float _Complex: ccoshf, \
                           double _Complex: ccosh, default: cosh)(x)
#define exp(x)    _Generic((x), float: expf, float _Complex: cexpf, \
                           double _Complex: cexp, default: exp)(x)
#define exp2(x)   _Generic((x), float: exp2f,   default: exp2)(x)
#define fabs(x)   _Generic((x), float: fabsf, float _Complex: cabsf, \
                           double _Complex: cabs, default: fabs)(x)
#define floor(x)  _Generic((x), float: floorf,  default: floor)(x)
#define log(x)    _Generic((x), float: logf, float _Complex: clogf, \
                           double _Complex: clog, default: log)(x)
#define log10(x)  _Generic((x), float: log10f,  default: log10)(x)
#define log2(x)   _Generic((x), float: log2f,   default: log2)(x)
#define round(x)  _Generic((x), float: roundf,  default: round)(x)
#define sin(x)    _Generic((x), float: sinf, float _Complex: csinf, \
                           double _Complex: csin, default: sin)(x)
#define sinh(x)   _Generic((x), float: sinhf, float _Complex: csinhf, \
                           double _Complex: csinh, default: sinh)(x)
#define sqrt(x)   _Generic((x), float: sqrtf, float _Complex: csqrtf, \
                           double _Complex: csqrt, default: sqrt)(x)
#define tan(x)    _Generic((x), float: tanf, float _Complex: ctanf, \
                           double _Complex: ctan, default: tan)(x)
#define tanh(x)   _Generic((x), float: tanhf, float _Complex: ctanhf, \
                           double _Complex: ctanh, default: tanh)(x)
#define trunc(x)  _Generic((x), float: truncf,  default: trunc)(x)

/* Complex-only functions. */
#define carg(x)   _Generic((x), float _Complex: cargf, default: carg)(x)
#define cimag(x)  _Generic((x), float _Complex: cimagf, default: cimag)(x)
#define conj(x)   _Generic((x), float _Complex: conjf, default: conj)(x)
#define cproj(x)  _Generic((x), float _Complex: cprojf, default: cproj)(x)
#define creal(x)  _Generic((x), float _Complex: crealf, default: creal)(x)

#define atan2(x, y) _Generic((x), \
    float: _Generic((y), float: atan2f, default: atan2), \
    default: atan2)(x, y)
#define copysign(x, y) _Generic((x), \
    float: _Generic((y), float: copysignf, default: copysign), \
    default: copysign)(x, y)
#define fmod(x, y) _Generic((x), \
    float: _Generic((y), float: fmodf, default: fmod), \
    default: fmod)(x, y)
#define hypot(x, y) _Generic((x), \
    float: _Generic((y), float: hypotf, default: hypot), \
    default: hypot)(x, y)
#define pow(x, y) _Generic((x), \
    float _Complex: _Generic((y), float _Complex: cpowf, default: cpow), \
    double _Complex: cpow, \
    float: _Generic((y), float _Complex: cpow, double _Complex: cpow, \
                    float: powf, default: pow), \
    default: _Generic((y), float _Complex: cpow, double _Complex: cpow, \
                      default: pow))(x, y)

/* frexp()/ldexp() dispatch on the floating argument only. */
#define frexp(x, exp) _Generic((x), float: frexpf, default: frexp)(x, exp)
#define ldexp(x, exp) _Generic((x), float: ldexpf, default: ldexp)(x, exp)

/* M15c: the remaining ISO C23 <math.h> functions. */
#define cbrt(x)   _Generic((x), float: cbrtf,   default: cbrt)(x)
#define expm1(x)  _Generic((x), float: expm1f,  default: expm1)(x)
#define log1p(x)  _Generic((x), float: log1pf,  default: log1p)(x)
#define lrint(x)  _Generic((x), float: lrintf,  default: lrint)(x)
#define llrint(x) _Generic((x), float: llrintf, default: llrint)(x)
#define lround(x) _Generic((x), float: lroundf, default: lround)(x)
#define llround(x) _Generic((x), float: llroundf, default: llround)(x)
#define nearbyint(x) _Generic((x), float: nearbyintf, default: nearbyint)(x)
#define rint(x)   _Generic((x), float: rintf,   default: rint)(x)

#define fdim(x, y) _Generic((x), \
    float: _Generic((y), float: fdimf, default: fdim), \
    default: fdim)(x, y)
#define fmax(x, y) _Generic((x), \
    float: _Generic((y), float: fmaxf, default: fmax), \
    default: fmax)(x, y)
#define fmin(x, y) _Generic((x), \
    float: _Generic((y), float: fminf, default: fmin), \
    default: fmin)(x, y)
#define remainder(x, y) _Generic((x), \
    float: _Generic((y), float: remainderf, default: remainder), \
    default: remainder)(x, y)

#define fma(x, y, z) _Generic((x), \
    float: _Generic((y), float: fmaf, default: fma), \
    default: fma)(x, y, z)

/* scalbn() dispatches on the floating argument only. */
#define scalbn(x, exp) _Generic((x), float: scalbnf, default: scalbn)(x, exp)

#endif /* MINICC_RT_TGMATH_H */
