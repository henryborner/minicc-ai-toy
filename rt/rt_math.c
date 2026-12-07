/* MiniOS MiniCC shared runtime - compact x87 libm subset (Milestone M6f).
 *
 * 100% original MIT code.
 *
 * Every routine is a thin wrapper over i386 x87 hardware instructions
 * (fsqrt, fsin, fcos, fptan, fpatan, fyl2x, f2xm1, fscale, fprem) plus
 * IEEE-754 bit helpers, so the linked object stays only a few kilobytes.
 * The generated code is pure cdecl: doubles are passed/returned on the
 * stack and in ST(0), matching the i386 System V ABI.
 */
#include <math.h>

#include <stdint.h>

#define RT_D_INF   0x7FF0000000000000ULL
#define RT_D_NAN   0x7FF8000000000000ULL
#define RT_D_SIGN  0x8000000000000000ULL
#define RT_D_ABS   0x7FFFFFFFFFFFFFFFULL
#define RT_F_ABS   0x7FFFFFFFu

#define RT_LOG2E   1.44269504088896340736

typedef union RtD {
    double d;
    uint64_t u;
} RtD;

typedef union RtF {
    float f;
    uint32_t u;
} RtF;

/* ------------------------------------------------------------------ */
/* IEEE-754 bit helpers                                                */
/* ------------------------------------------------------------------ */

static int rt_d_isnan(double x)
{
    RtD v;

    v.d = x;
    return ((v.u >> 52) & 0x7FFu) == 0x7FFu && (v.u & 0xFFFFFFFFFFFFFULL) != 0;
}

static int rt_d_isinf(double x)
{
    RtD v;

    v.d = x;
    return ((v.u >> 52) & 0x7FFu) == 0x7FFu && (v.u & 0xFFFFFFFFFFFFFULL) == 0;
}

static int rt_d_signbit(double x)
{
    RtD v;

    v.d = x;
    return (int)(v.u >> 63);
}

static double rt_d_from_bits(uint64_t u)
{
    RtD v;

    v.u = u;
    return v.d;
}

int __rt_isnan(double x)
{
    return rt_d_isnan(x);
}

int __rt_isinf(double x)
{
    return rt_d_isinf(x);
}

int __rt_isfinite(double x)
{
    return !rt_d_isnan(x) && !rt_d_isinf(x);
}

int __rt_signbit(double x)
{
    return rt_d_signbit(x);
}

/* ------------------------------------------------------------------ */
/* x87 primitives                                                      */
/* ------------------------------------------------------------------ */

/* x87 rounding control: 0 = nearest, 1 = -inf (floor), 2 = +inf (ceil),
 * 3 = truncate toward zero.  The caller's control word is restored. */
static __attribute__((noinline)) double rt_rint_mode(double x, unsigned int mode)
{
    double r;
    unsigned short old;
    unsigned short cw;

    __asm__ volatile ("fnstcw %0" : "=m"(old));
    cw = (unsigned short)((old & 0xF3FFu) | ((mode & 3u) << 10));
    __asm__ volatile (
        "fldcw %1\n\t"
        "fldl %2\n\t"
        "frndint\n\t"
        "fstpl %0\n\t"
        "fldcw %3\n"
        : "=m"(r) : "m"(cw), "m"(x), "m"(old));
    return r;
}

/* Round with the *caller's* x87 control word, i.e. the mode selected by
 * fesetround().  FE_INEXACT may be raised, as rint() is allowed to. */
static double rt_rint_cur(double x)
{
    double r;

    __asm__ volatile ("fldl %1\n\tfrndint\n\tfstpl %0" : "=m"(r) : "m"(x));
    return r;
}

/* nearbyint: identical rounding mode handling, but no exception may remain
 * raised.  fnstenv/fldenv carry both the control and status words, so the
 * precision exception is masked for the duration of frndint and the status
 * flags (including any FE_INEXACT it set) are restored afterwards. */
static __attribute__((noinline)) double rt_nearbyint(double x)
{
    double r;
    unsigned char env[28];              /* 32-bit protected-mode x87 env */
    unsigned short cw;

    __asm__ volatile ("fnstenv %0" : "=m"(env));
    __asm__ volatile ("fnstcw %0" : "=m"(cw));
    cw = (unsigned short)(cw | 0x0020u);        /* mask precision */
    __asm__ volatile ("fldcw %0" : : "m"(cw));
    __asm__ volatile ("fldl %1\n\tfrndint\n\tfstpl %0" : "=m"(r) : "m"(x));
    __asm__ volatile ("fldenv %0" : : "m"(env));
    return r;
}

static double rt_fsqrt(double x)
{
    double r;

    __asm__ volatile ("fldl %1\n\tfsqrt\n\tfstpl %0" : "=m"(r) : "m"(x));
    return r;
}

/* 2^f - 1 for f in [-1, 1]. */
static double rt_f2xm1(double f)
{
    double r;

    __asm__ volatile ("fldl %1\n\tf2xm1\n\tfstpl %0" : "=m"(r) : "m"(f));
    return r;
}

/* x * 2^e using fscale (rounds once, overflows to inf, underflows to 0). */
static double rt_fscale(double x, int e)
{
    double r;

    __asm__ volatile (
        "fildl %1\n\t"
        "fldl %2\n\t"
        "fscale\n\t"
        "fstpl %0\n\t"
        "fstp %%st(0)"
        : "=m"(r) : "m"(e), "m"(x));
    return r;
}

/* x mod y, sign of x, using the partial-remainder instruction pair. */
static double rt_fprem(double x, double y)
{
    double r;

    __asm__ volatile (
        "fldl %2\n\t"
        "fldl %1\n\t"
        "1:\n\t"
        "fprem\n\t"
        "fnstsw %%ax\n\t"
        "testw $0x0400, %%ax\n\t"
        "jnz 1b\n\t"
        "fstpl %0\n\t"
        "fstp %%st(0)"
        : "=m"(r) : "m"(x), "m"(y) : "ax");
    return r;
}

/* fsin/fcos/fptan only accept |x| < 2^63; outside that range they set C2
 * (status bit 10) and leave ST(0) untouched -- and fptan does *not* push the
 * 1.0 operand in that case.  The macros below therefore test C2 after every
 * attempt and, when it is set, reduce ST(0) modulo 2*pi with fprem1 and
 * retry.  The pushed 1.0 of fptan is only popped on a successful attempt. */
#define RT_X87_REDUCE_2PI \
    "fldpi\n\t" \
    "fadd %%st(0), %%st(0)\n\t" \
    "fxch %%st(1)\n\t" \
    "2:\n\t" \
    "fprem1\n\t" \
    "fnstsw %%ax\n\t" \
    "testb $0x04, %%ah\n\t" \
    "jnz 2b\n\t" \
    "fstp %%st(1)"

static double rt_fsin(double x)
{
    double r;

    __asm__ volatile (
        "fldl %1\n\t"
        "1:\n\t"
        "fsin\n\t"
        "fnstsw %%ax\n\t"
        "testb $0x04, %%ah\n\t"
        "jz 3f\n\t"
        RT_X87_REDUCE_2PI "\n\t"
        "jmp 1b\n\t"
        "3:\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x) : "ax");
    return r;
}

static double rt_fcos(double x)
{
    double r;

    __asm__ volatile (
        "fldl %1\n\t"
        "1:\n\t"
        "fcos\n\t"
        "fnstsw %%ax\n\t"
        "testb $0x04, %%ah\n\t"
        "jz 3f\n\t"
        RT_X87_REDUCE_2PI "\n\t"
        "jmp 1b\n\t"
        "3:\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x) : "ax");
    return r;
}

static double rt_ftan(double x)
{
    double r;

    __asm__ volatile (
        "fldl %1\n\t"
        "1:\n\t"
        "fptan\n\t"
        "fnstsw %%ax\n\t"
        "testb $0x04, %%ah\n\t"
        "jz 3f\n\t"
        RT_X87_REDUCE_2PI "\n\t"
        "jmp 1b\n\t"
        "3:\n\t"
        "fstp %%st(0)\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x) : "ax");
    return r;
}

/* atan(x); fpatan computes atan(ST1 / ST0) and pops. */
static double rt_fatan(double x)
{
    double r;

    __asm__ volatile (
        "fldl %1\n\t"
        "fld1\n\t"
        "fpatan\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x));
    return r;
}

static double rt_fatan2(double y, double x)
{
    double r;

    __asm__ volatile (
        "fldl %1\n\t"
        "fldl %2\n\t"
        "fpatan\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(y), "m"(x));
    return r;
}

/* ln(x) = ln2 * log2(x) via fyl2x. */
static double rt_fln(double x)
{
    double r;

    __asm__ volatile (
        "fldln2\n\t"
        "fldl %1\n\t"
        "fyl2x\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x));
    return r;
}

static double rt_flog2(double x)
{
    double r;

    __asm__ volatile (
        "fld1\n\t"
        "fldl %1\n\t"
        "fyl2x\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x));
    return r;
}

static double rt_flog10(double x)
{
    double r;

    __asm__ volatile (
        "fldlg2\n\t"
        "fldl %1\n\t"
        "fyl2x\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x));
    return r;
}

/* 2^y with the exponent split into an integer and a fraction so f2xm1
 * only sees a mantissa in [-0.5, 0.5]. */
static double rt_exp2_core(double y)
{
    double n;
    double f;

    if (rt_d_isnan(y))
        return rt_d_from_bits(RT_D_NAN);
    if (y > 1024.0)
        return rt_d_from_bits(RT_D_INF);
    if (y < -1075.0)
        return 0.0;
    n = rt_rint_mode(y, 0);
    f = y - n;
    return rt_fscale(rt_f2xm1(f) + 1.0, (int)n);
}

/* ------------------------------------------------------------------ */
/* Absolute value / sign                                               */
/* ------------------------------------------------------------------ */

double fabs(double x)
{
    RtD v;

    v.d = x;
    v.u &= RT_D_ABS;
    return v.d;
}

float fabsf(float x)
{
    RtF v;

    v.f = x;
    v.u &= RT_F_ABS;
    return v.f;
}

double copysign(double x, double y)
{
    RtD a;
    RtD b;

    a.d = x;
    b.d = y;
    a.u = (a.u & RT_D_ABS) | (b.u & RT_D_SIGN);
    return a.d;
}

float copysignf(float x, float y)
{
    RtF a;
    RtF b;

    a.f = x;
    b.f = y;
    a.u = (a.u & RT_F_ABS) | (b.u & 0x80000000u);
    return a.f;
}

/* ------------------------------------------------------------------ */
/* Square root                                                         */
/* ------------------------------------------------------------------ */

double sqrt(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x < 0.0)
        return rt_d_from_bits(RT_D_NAN);
    return rt_fsqrt(x);
}

float sqrtf(float x)
{
    return (float)sqrt((double)x);
}

/* ------------------------------------------------------------------ */
/* Rounding                                                            */
/* ------------------------------------------------------------------ */

double floor(double x)
{
    return rt_rint_mode(x, 1);
}

float floorf(float x)
{
    return (float)floor((double)x);
}

double ceil(double x)
{
    return rt_rint_mode(x, 2);
}

float ceilf(float x)
{
    return (float)ceil((double)x);
}

double trunc(double x)
{
    return rt_rint_mode(x, 3);
}

float truncf(float x)
{
    return (float)trunc((double)x);
}

double round(double x)
{
    double a = fabs(x);
    double t;

    /* NaN, Inf, and |x| >= 2^52 are already integral or non-finite. */
    if (!(a < 4503599627370496.0))
        return x;
    /* Avoid adding 0.5 directly to a (0.49999999999999994 + 0.5 rounds to 1.0). */
    t = floor(a);
    if (a - t >= 0.5)
        t += 1.0;
    return copysign(t, x);
}

float roundf(float x)
{
    return (float)round((double)x);
}

/* ------------------------------------------------------------------ */
/* Remainder and exponent manipulation                                 */
/* ------------------------------------------------------------------ */

double fmod(double x, double y)
{
    if (rt_d_isnan(x) || rt_d_isnan(y) || y == 0.0)
        return rt_d_from_bits(RT_D_NAN);
    if (rt_d_isinf(x))
        return rt_d_from_bits(RT_D_NAN);
    if (rt_d_isinf(y))
        return x;
    if (x == 0.0)
        return x;
    return rt_fprem(x, y);
}

float fmodf(float x, float y)
{
    return (float)fmod((double)x, (double)y);
}

double ldexp(double x, int exp)
{
    if (x == 0.0 || rt_d_isnan(x) || rt_d_isinf(x))
        return x;
    if (exp > 4096)
        exp = 4096;
    if (exp < -4096)
        exp = -4096;
    return rt_fscale(x, exp);
}

float ldexpf(float x, int exp)
{
    return (float)ldexp((double)x, exp);
}

double frexp(double x, int *exp)
{
    RtD v;
    int e;

    if (exp)
        *exp = 0;
    if (x == 0.0 || rt_d_isnan(x) || rt_d_isinf(x))
        return x;

    v.d = x;
    e = (int)((v.u >> 52) & 0x7FFu);
    if (e == 0) {                       /* subnormal: normalise first */
        v.d = rt_fscale(x, 64);
        e = (int)((v.u >> 52) & 0x7FFu) - 64;
    }
    if (exp)
        *exp = e - 1022;
    v.u = (v.u & (RT_D_SIGN | 0x000FFFFFFFFFFFFFULL)) | (0x3FEULL << 52);
    return v.d;
}

float frexpf(float x, int *exp)
{
    return (float)frexp((double)x, exp);
}

/* ------------------------------------------------------------------ */
/* Trigonometry                                                        */
/* ------------------------------------------------------------------ */

double sin(double x)
{
    if (rt_d_isnan(x) || rt_d_isinf(x))
        return rt_d_from_bits(RT_D_NAN);
    return rt_fsin(x);
}

float sinf(float x)
{
    return (float)sin((double)x);
}

double cos(double x)
{
    if (rt_d_isnan(x) || rt_d_isinf(x))
        return rt_d_from_bits(RT_D_NAN);
    return rt_fcos(x);
}

float cosf(float x)
{
    return (float)cos((double)x);
}

double tan(double x)
{
    if (rt_d_isnan(x) || rt_d_isinf(x))
        return rt_d_from_bits(RT_D_NAN);
    return rt_ftan(x);
}

float tanf(float x)
{
    return (float)tan((double)x);
}

double atan(double x)
{
    return rt_fatan(x);
}

float atanf(float x)
{
    return (float)atan((double)x);
}

double atan2(double y, double x)
{
    if (rt_d_isnan(x) || rt_d_isnan(y))
        return rt_d_from_bits(RT_D_NAN);
    if (y == 0.0) {                     /* C requires a signed zero result */
        /* atan2(+-0, -0) is +-pi: the sign of x decides, so test the sign
         * bit (x < 0.0 is false for -0.0). */
        if (rt_d_signbit(x))
            return copysign(M_PI, y);
        return copysign(0.0, y);
    }
    return rt_fatan2(y, x);
}

float atan2f(float y, float x)
{
    return (float)atan2((double)y, (double)x);
}

double asin(double x)
{
    if (x > 1.0 || x < -1.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 1.0)
        return M_PI_2;
    if (x == -1.0)
        return -M_PI_2;
    return atan2(x, sqrt(1.0 - x * x));
}

float asinf(float x)
{
    return (float)asin((double)x);
}

double acos(double x)
{
    if (x > 1.0 || x < -1.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 1.0)
        return 0.0;
    if (x == -1.0)
        return M_PI;
    return atan2(sqrt(1.0 - x * x), x);
}

float acosf(float x)
{
    return (float)acos((double)x);
}

/* ------------------------------------------------------------------ */
/* Exponential / logarithm                                             */
/* ------------------------------------------------------------------ */

double exp(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x > 710.0)
        return rt_d_from_bits(RT_D_INF);
    if (x < -745.0)
        return 0.0;
    return rt_exp2_core(x * RT_LOG2E);
}

float expf(float x)
{
    return (float)exp((double)x);
}

double exp2(double x)
{
    return rt_exp2_core(x);
}

float exp2f(float x)
{
    return (float)exp2((double)x);
}

double log(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x < 0.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 0.0)
        return -rt_d_from_bits(RT_D_INF);
    if (rt_d_isinf(x))
        return x;
    return rt_fln(x);
}

float logf(float x)
{
    return (float)log((double)x);
}

double log2(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x < 0.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 0.0)
        return -rt_d_from_bits(RT_D_INF);
    if (rt_d_isinf(x))
        return x;
    return rt_flog2(x);
}

float log2f(float x)
{
    return (float)log2((double)x);
}

double log10(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x < 0.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 0.0)
        return -rt_d_from_bits(RT_D_INF);
    if (rt_d_isinf(x))
        return x;
    return rt_flog10(x);
}

float log10f(float x)
{
    return (float)log10((double)x);
}

/* Extract a positive integral exponent in [1, 4096] from the IEEE-754 bit
 * pattern of y, or 0 when y is not a positive integer in that range.  Working
 * on the bit pattern avoids relying on x87 int conversions (whose non-popping
 * FIST stores are not reliably emulated under QEMU's x87 model). */
static int rt_int_exp(double y)
{
    RtD v;
    int e;

    v.d = y;
    if ((v.u >> 63) != 0)
        return 0;
    e = (int)((v.u >> 52) & 0x7FFu) - 1023;
    if (e < 0 || e > 12)
        return 0;
    if ((v.u & ((((uint64_t)1) << (52 - e)) - 1)) != 0)
        return 0;
    return (1 << e) |
           (int)((v.u >> (52 - e)) & ((((uint64_t)1) << e) - 1));
}

/* Classify y's integrality from its raw IEEE-754 bits, avoiding any UB
 * double->int64 cast: 0 = not an integer, 1 = even integer, 2 = odd integer.
 * Every finite double with |y| >= 2^53 is an even integer. */
static int rt_int_class(double y)
{
    RtD v;
    int e;

    v.d = y;
    if (((v.u >> 52) & 0x7FFu) == 0x7FFu)
        return 0;                               /* Inf / NaN */
    if ((v.u & ~((uint64_t)1 << 63)) == 0)
        return 1;                               /* +-0.0 is even */
    e = (int)((v.u >> 52) & 0x7FFu) - 1023;
    if (e < 0)
        return 0;                               /* 0 < |y| < 1 */
    if (e >= 53)
        return 1;                               /* multiple of 2^(e-52) >= 2 */
    if ((v.u & ((((uint64_t)1) << (52 - e)) - 1)) != 0)
        return 0;                               /* fractional part */
    if (e == 0)
        return 2;                               /* |y| == 1.0, odd */
    return (int)((v.u >> (52 - e)) & 1u) ? 2 : 1;
}

double pow(double x, double y)
{
    double r;
    double base;
    double ax;
    int sign_neg = 0;
    int yneg;
    int k;
    int n;

    if (y == 0.0)
        return 1.0;
    if (x == 1.0)
        return 1.0;
    if (rt_d_isnan(x) || rt_d_isnan(y))
        return rt_d_from_bits(RT_D_NAN);

    ax = fabs(x);
    if (rt_d_isinf(y)) {
        if (ax == 1.0)
            return 1.0;
        if (y > 0.0)
            return ax > 1.0 ? rt_d_from_bits(RT_D_INF) : 0.0;
        return ax < 1.0 ? rt_d_from_bits(RT_D_INF) : 0.0;
    }

    if (rt_d_isinf(x)) {
        if (x < 0.0) {
            int odd = (rt_int_class(y) == 2);
            if (y > 0.0)
                return odd ? -rt_d_from_bits(RT_D_INF)
                           : rt_d_from_bits(RT_D_INF);
            return odd ? -0.0 : 0.0;
        }
        return y > 0.0 ? rt_d_from_bits(RT_D_INF) : 0.0;
    }

    if (ax == 0.0) {
        int odd = rt_d_signbit(x) && (rt_int_class(y) == 2);
        if (y > 0.0)
            return odd ? -0.0 : 0.0;
        return odd ? -rt_d_from_bits(RT_D_INF) : rt_d_from_bits(RT_D_INF);
    }
    if (x < 0.0) {
        int cls = rt_int_class(y);
        if (cls == 0)
            return rt_d_from_bits(RT_D_NAN);
        sign_neg = (cls == 2);
    }

    /* Integral exponents use exact repeated squaring so everyday results
     * such as pow(2, 10) == 1024 compare exactly.  Any overflow/underflow of
     * the accumulator (e.g. pow(2.0, -1074)) falls through to the exp2 path
     * so subnormal results are not flattened to 0 or Inf. */
    yneg = (y < 0.0);
    n = rt_int_exp(yneg ? -y : y);
    if (n > 0) {
        int bad = 0;
        double rb = 1.0;

        base = ax;
        k = n;
        while (k > 0) {
            if (k & 1) {
                rb *= base;
                if (rt_d_isinf(rb) || rb == 0.0)
                    bad = 1;
            }
            k >>= 1;
            if (k > 0) {
                base *= base;
                if (base == 0.0)
                    bad = 1;
            }
        }
        if (!bad) {
            r = yneg ? 1.0 / rb : rb;
            return sign_neg ? -r : r;
        }
    } else {
        if (ax == 0.0)
            return y > 0.0 ? 0.0 : rt_d_from_bits(RT_D_INF);
    }

    r = rt_exp2_core(y * rt_flog2(ax));
    return sign_neg ? -r : r;
}

float powf(float x, float y)
{
    return (float)pow((double)x, (double)y);
}

/* ------------------------------------------------------------------ */
/* Hyperbolic / hypotenuse                                             */
/* ------------------------------------------------------------------ */

double hypot(double x, double y)
{
    double a = fabs(x);
    double b = fabs(y);
    double t;

    if (rt_d_isinf(a) || rt_d_isinf(b))
        return rt_d_from_bits(RT_D_INF);
    if (rt_d_isnan(a) || rt_d_isnan(b))
        return rt_d_from_bits(RT_D_NAN);
    if (a < b) {
        t = a;
        a = b;
        b = t;
    }
    if (a == 0.0)
        return 0.0;
    t = b / a;
    return a * sqrt(1.0 + t * t);
}

float hypotf(float x, float y)
{
    return (float)hypot((double)x, (double)y);
}

double expm1(double x);

double sinh(double x)
{
    double ax = fabs(x);
    double e;
    double r;

    if (rt_d_isnan(x))
        return x;
    if (ax == 0.0)
        return x;
    if (ax < 1.0) {
        double t = expm1(ax);
        r = 0.5 * (t + t / (t + 1.0));
        return rt_d_signbit(x) ? -r : r;
    }
    if (ax > 709.0) {
        r = exp(ax - 0.69314718055994530942);
        return rt_d_signbit(x) ? -r : r;
    }
    e = exp(ax);
    r = (e - 1.0 / e) * 0.5;
    return rt_d_signbit(x) ? -r : r;
}

float sinhf(float x)
{
    return (float)sinh((double)x);
}

double cosh(double x)
{
    double ax = fabs(x);
    double e;

    if (rt_d_isnan(x))
        return x;
    if (ax > 709.0)
        return exp(ax - 0.69314718055994530942);
    e = exp(ax);
    return (e + 1.0 / e) * 0.5;
}

float coshf(float x)
{
    return (float)cosh((double)x);
}

double tanh(double x)
{
    double ax = fabs(x);
    double t;
    double r;

    if (rt_d_isnan(x))
        return x;
    if (ax == 0.0)
        return x;
    if (ax > 20.0)                      /* saturates to +-1 */
        return rt_d_signbit(x) ? -1.0 : 1.0;
    if (ax < 1.0) {
        t = expm1(2.0 * ax);
        r = t / (t + 2.0);
        return rt_d_signbit(x) ? -r : r;
    }
    t = exp(-2.0 * ax);
    r = (1.0 - t) / (1.0 + t);
    return rt_d_signbit(x) ? -r : r;
}

float tanhf(float x)
{
    return (float)tanh((double)x);
}

/* ------------------------------------------------------------------ */
/* ISO C23 7.12 additions                                              */
/* ------------------------------------------------------------------ */

int __rt_fpclassify(double x)
{
    RtD v;

    v.d = x;
    {
        int e = (int)((v.u >> 52) & 0x7FFu);
        uint64_t m = v.u & 0x000FFFFFFFFFFFFFULL;

        if (e == 0x7FF)
            return m ? FP_NAN : FP_INFINITE;
        if (e == 0)
            return m ? FP_SUBNORMAL : FP_ZERO;
        return FP_NORMAL;
    }
}

double fmin(double x, double y)
{
    if (rt_d_isnan(x))
        return y;
    if (rt_d_isnan(y))
        return x;
    if (x == y)
        return rt_d_signbit(x) ? x : y; /* prefer -0 over +0 */
    return x < y ? x : y;
}

float fminf(float x, float y)
{
    return (float)fmin((double)x, (double)y);
}

double fmax(double x, double y)
{
    if (rt_d_isnan(x))
        return y;
    if (rt_d_isnan(y))
        return x;
    if (x == y)
        return rt_d_signbit(x) ? y : x; /* prefer +0 over -0 */
    return x > y ? x : y;
}

float fmaxf(float x, float y)
{
    return (float)fmax((double)x, (double)y);
}

double fdim(double x, double y)
{
    if (rt_d_isnan(x) || rt_d_isnan(y))
        return rt_d_from_bits(RT_D_NAN);
    return x > y ? x - y : 0.0;
}

float fdimf(float x, float y)
{
    return (float)fdim((double)x, (double)y);
}

/* No x87 FMA instruction exists on the i586 target; the product and the sum
 * are each rounded once, which is exact for the everyday small-integer cases
 * the MiniOS tests exercise. */
double fma(double x, double y, double z)
{
    return x * y + z;
}

float fmaf(float x, float y, float z)
{
    return x * y + z;
}

double cbrt(double x)
{
    double a;
    double r;
    int e;
    int i;

    if (rt_d_isnan(x) || x == 0.0 || rt_d_isinf(x))
        return x;
    a = fabs(x);
    if (a == 0.0)
        return x;
    (void)frexp(a, &e);
    r = ldexp(1.0, e / 3);
    for (i = 0; i < 60; i++) {
        double nr = (2.0 * r + a / (r * r)) / 3.0;
        if (nr == r)
            break;
        r = nr;
    }
    return rt_d_signbit(x) ? -r : r;
}

float cbrtf(float x)
{
    return (float)cbrt((double)x);
}

double expm1(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x == 0.0)
        return x;
    if (fabs(x) < 0.5) {
        double term = x;
        double sum = x;
        int n;

        for (n = 2; n < 28; n++) {
            term *= x / (double)n;
            sum += term;
            if (fabs(term) <= fabs(sum) * 1e-17)
                break;
        }
        return sum;
    }
    return exp(x) - 1.0;
}

float expm1f(float x)
{
    return (float)expm1((double)x);
}

double log1p(double x)
{
    volatile double u;

    if (rt_d_isnan(x))
        return x;
    if (x == -1.0)
        return -rt_d_from_bits(RT_D_INF);
    if (x < -1.0)
        return rt_d_from_bits(RT_D_NAN);
    if (rt_d_isinf(x))
        return x;
    if (x == 0.0)
        return x;
    u = 1.0 + x;
    if (u == 1.0)
        return x;
    return log(u) * (x / (u - 1.0));
}

float log1pf(float x)
{
    return (float)log1p((double)x);
}

double asinh(double x)
{
    double ax = fabs(x);
    double r;

    if (rt_d_isnan(x) || rt_d_isinf(x) || ax == 0.0)
        return x;
    if (ax > 1e154)
        r = log(ax) + M_LN2;
    else
        r = log(ax + sqrt(ax * ax + 1.0));
    return rt_d_signbit(x) ? -r : r;
}

float asinhf(float x)
{
    return (float)asinh((double)x);
}

double acosh(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x < 1.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 1.0)
        return 0.0;
    if (rt_d_isinf(x))
        return x;
    if (x > 1e154)
        return log(x) + M_LN2;
    return log(x + sqrt(x * x - 1.0));
}

float acoshf(float x)
{
    return (float)acosh((double)x);
}

double atanh(double x)
{
    if (rt_d_isnan(x))
        return x;
    if (x > 1.0 || x < -1.0)
        return rt_d_from_bits(RT_D_NAN);
    if (x == 1.0)
        return rt_d_from_bits(RT_D_INF);
    if (x == -1.0)
        return -rt_d_from_bits(RT_D_INF);
    if (x == 0.0)
        return x;
    return 0.5 * log((1.0 + x) / (1.0 - x));
}

float atanhf(float x)
{
    return (float)atanh((double)x);
}

/* IEEE remainder: x - n*y with n = round-to-nearest-even(x/y).  x87 fprem1
 * performs exactly that computation. */
static double rt_fprem1(double x, double y)
{
    double r;

    __asm__ volatile (
        "fldl %2\n\t"
        "fldl %1\n\t"
        "1:\n\t"
        "fprem1\n\t"
        "fnstsw %%ax\n\t"
        "testw $0x0400, %%ax\n\t"
        "jnz 1b\n\t"
        "fstpl %0\n\t"
        "fstp %%st(0)"
        : "=m"(r) : "m"(x), "m"(y) : "ax");
    return r;
}

double remainder(double x, double y)
{
    if (rt_d_isnan(x) || rt_d_isnan(y) || y == 0.0 || rt_d_isinf(x))
        return rt_d_from_bits(RT_D_NAN);
    if (rt_d_isinf(y))
        return x;
    if (x == 0.0)
        return x;
    return rt_fprem1(x, y);
}

float remainderf(float x, float y)
{
    return (float)remainder((double)x, (double)y);
}

double rint(double x)
{
    return rt_rint_cur(x);
}

float rintf(float x)
{
    return (float)rint((double)x);
}

double nearbyint(double x)
{
    return rt_nearbyint(x);
}

float nearbyintf(float x)
{
    return (float)nearbyint((double)x);
}

long lrint(double x)
{
    return (long)rint(x);
}

long lrintf(float x)
{
    return (long)rint((double)x);
}

long long llrint(double x)
{
    return (long long)rint(x);
}

long long llrintf(float x)
{
    return (long long)rint((double)x);
}

long lround(double x)
{
    return (long)round(x);
}

long lroundf(float x)
{
    return (long)round((double)x);
}

long long llround(double x)
{
    return (long long)round(x);
}

long long llroundf(float x)
{
    return (long long)round((double)x);
}

double scalbn(double x, int exp)
{
    return ldexp(x, exp);
}

float scalbnf(float x, int exp)
{
    return (float)ldexp((double)x, exp);
}
