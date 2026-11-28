/* MiniOS MiniCC shared runtime - freestanding <float.h> (ISO C23 7.7).
 * 100% original MIT code.
 *
 * IEEE-754 binary32 (float) and binary64 (double).  MiniOS runs the x87 FPU
 * in 53-bit precision (control word 0x027F), so long double shares the
 * binary64 format of double.  FLT_ROUNDS is dynamic: it reports the real x87
 * rounding mode as maintained by fesetround() (N3220 5.2.5.3.3).
 */
#ifndef MINICC_RT_FLOAT_H
#define MINICC_RT_FLOAT_H

#define __STDC_VERSION_FLOAT_H__ 202311L

int __rt_flt_rounds(void);
#define FLT_ROUNDS __rt_flt_rounds()

#define FLT_RADIX       2
#define FLT_EVAL_METHOD 0

#define FLT_MANT_DIG    24
#define DBL_MANT_DIG    53
#define LDBL_MANT_DIG   53

#define FLT_DIG         6
#define DBL_DIG         15
#define LDBL_DIG        15

#define FLT_MIN_EXP     (-125)
#define FLT_MAX_EXP     128
#define DBL_MIN_EXP     (-1021)
#define DBL_MAX_EXP     1024
#define LDBL_MIN_EXP    (-1021)
#define LDBL_MAX_EXP    1024

#define FLT_MIN_10_EXP  (-37)
#define FLT_MAX_10_EXP  38
#define DBL_MIN_10_EXP  (-307)
#define DBL_MAX_10_EXP  308
#define LDBL_MIN_10_EXP (-307)
#define LDBL_MAX_10_EXP 308

#define FLT_MIN         1.17549435e-38F
#define FLT_MAX         3.40282347e+38F
#define DBL_MIN         2.2250738585072014e-308
#define DBL_MAX         1.7976931348623157e+308
#define LDBL_MIN        2.2250738585072014e-308
#define LDBL_MAX        1.7976931348623157e+308

#define FLT_EPSILON     1.19209290e-7F
#define DBL_EPSILON     2.2204460492503131e-16
#define LDBL_EPSILON    2.2204460492503131e-16

#define FLT_DECIMAL_DIG  9
#define DBL_DECIMAL_DIG  17
#define LDBL_DECIMAL_DIG 17
#define DECIMAL_DIG      17

#define FLT_HAS_SUBNORM  1
#define DBL_HAS_SUBNORM  1
#define LDBL_HAS_SUBNORM 1

#define FLT_TRUE_MIN  1.40129846e-45F
#define DBL_TRUE_MIN  4.9406564584124654e-324
#define LDBL_TRUE_MIN 4.9406564584124654e-324

#define FLT_NORM_MAX  FLT_MAX
#define DBL_NORM_MAX  DBL_MAX
#define LDBL_NORM_MAX LDBL_MAX

#ifndef INFINITY
#define INFINITY (__builtin_inf())
#endif
#ifndef NAN
#define NAN (__builtin_nan(""))
#endif

#endif /* MINICC_RT_FLOAT_H */
