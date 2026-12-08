/* MiniOS MiniCC shared runtime - ISO C23 <complex.h> (N3220 7.3, M15d).
 *
 * 100% original MIT code.
 *
 * ABI SAFETY
 * ----------
 * Clang's i386 System V ABI returns `float _Complex` in EAX:EDX and
 * `double _Complex` through a hidden sret pointer with a callee-cleanup
 * `ret $4`.  MiniCC uses one uniform aggregate convention: a hidden sret
 * pointer at [ebp+8] and a caller-cleanup plain `ret` for BOTH complex
 * types.  The public complex-returning entry points are therefore tiny
 * naked assembly trampolines (the exact pattern used by lldiv()/imaxdiv()
 * in rt_libc.c).  They read the sret pointer from [ebp+8], pass it plus the
 * raw stack components to a plain internal C helper, and return with a
 * normal `ret`.
 *
 * Real-returning functions (creal, cimag, cabs, carg) receive the complex
 * argument exactly as two real cdecl arguments and return in ST(0), which
 * is identical in both ABIs, so they are written as ordinary C functions.
 *
 * All arithmetic is implemented on plain double/float values; this file
 * never uses the C `_Complex` type, so there is zero dependence on Clang's
 * complex ABI anywhere.
 */
#include <math.h>

#define CX_FLOAT 0
#define CX_DOUBLE 1

/* ------------------------------------------------------------------------- */
/* Internal double-precision complex helpers                                 */
/* ------------------------------------------------------------------------- */

static void cx_mul(double ar, double ai, double br, double bi,
                   double *re, double *im)
{
    *re = ar * br - ai * bi;
    *im = ar * bi + ai * br;
}

/* Smith's scaled division: never overflows or underflows for large/small
 * magnitudes (the classic `(a+bi)/(c+di)` formula does).  If both components
 * come out NaN, recover the infinity/zero limits required by C23 Annex G.5.1
 * (infinite/zero, infinite/finite and finite/infinite operands). */
static void cx_div(double ar, double ai, double br, double bi,
                   double *re, double *im)
{
    double x;
    double y;

    if (fabs(br) >= fabs(bi)) {
        double r = bi / br;
        double den = br + bi * r;
        x = (ar + ai * r) / den;
        y = (ai - ar * r) / den;
    } else {
        double r = br / bi;
        double den = br * r + bi;
        x = (ar * r + ai) / den;
        y = (ai * r - ar) / den;
    }

    if (isnan(x) && isnan(y)) {
        if (br == 0.0 && bi == 0.0 && (!isnan(ar) || !isnan(ai))) {
            /* nonzero / zero -> infinity, sign of the zero denominator */
            x = copysign(INFINITY, br) * ar;
            y = copysign(INFINITY, br) * ai;
        } else if ((isinf(ar) || isinf(ai)) && isfinite(br) && isfinite(bi)) {
            /* infinite / finite -> box the infinities and recompute */
            double sa = copysign(isinf(ar) ? 1.0 : 0.0, ar);
            double sb = copysign(isinf(ai) ? 1.0 : 0.0, ai);
            x = INFINITY * (sa * br + sb * bi);
            y = INFINITY * (sb * br - sa * bi);
        } else if ((isinf(br) || isinf(bi)) && isfinite(ar) && isfinite(ai)) {
            /* finite / infinite -> signed zero */
            double sc = copysign(isinf(br) ? 1.0 : 0.0, br);
            double sd = copysign(isinf(bi) ? 1.0 : 0.0, bi);
            x = 0.0 * (ar * sc + ai * sd);
            y = 0.0 * (ai * sc - ar * sd);
        }
    }

    *re = x;
    *im = y;
}

static void cx_exp(double ar, double ai, double *re, double *im)
{
    double e;
    double c;
    double s;

    if (isinf(ar) && ar < 0.0) {
        *re = 0.0;
        *im = 0.0;
        return;
    }
    if (ai == 0.0) {
        *re = exp(ar);
        *im = copysign(0.0, ai);
        return;
    }
    c = cos(ai);
    s = sin(ai);
    if (ar > 709.0 && ar < 1420.0) {
        double half = exp(ar * 0.5);
        *re = (half * c) * half;
        *im = (half * s) * half;
        return;
    }
    e = exp(ar);
    if (isinf(e)) {
        /* Inf * 0 is NaN: a mathematically zero component stays zero. */
        *re = (c == 0.0) ? copysign(0.0, c) : e * c;
        *im = (s == 0.0) ? copysign(0.0, s) : e * s;
    } else {
        *re = e * c;
        *im = e * s;
    }
}

static void cx_log(double ar, double ai, double *re, double *im)
{
    double a = fabs(ar);
    double b = fabs(ai);

    if (a < b) {
        double t = a;
        a = b;
        b = t;
    }
    if (a >= 0.5 && a <= 2.0 && !isinf(a))
        *re = 0.5 * log1p((a - 1.0) * (a + 1.0) + b * b);
    else
        *re = log(hypot(ar, ai));
    *im = atan2(ai, ar);
}

static void cx_sqrt(double ar, double ai, double *re, double *im)
{
    double mag;
    double t;

    if (ar == 0.0 && ai == 0.0) {
        *re = 0.0;
        *im = ai;               /* preserve the sign of a zero imaginary */
        return;
    }
    mag = hypot(ar, ai);
    if (ar >= 0.0) {
        t = sqrt(0.5 * (mag + ar));
        *re = t;
        *im = ai / (2.0 * t);
    } else {
        t = sqrt(0.5 * (mag - ar));
        *re = fabs(ai) / (2.0 * t);
        *im = copysign(t, ai);
    }
}

static double cx_mul_half_exp(double trig, double ay)
{
    double half = exp(0.5 * ay);
    return (0.5 * trig * half) * half;
}

/* Multiply an overflowing hyperbolic factor by a trigonometric factor.  Once
 * sinh/cosh overflow to +-Inf, a mathematically zero component would otherwise
 * become Inf * 0 = NaN (e.g. csinh(1500 + 0i)); keep the IEEE 754 sign. */
static double cx_mul_hyper(double hyper, double trig)
{
    if (isinf(hyper) && trig == 0.0)
        return copysign(0.0, hyper < 0.0 ? -trig : trig);
    return hyper * trig;
}

static void cx_sinh(double ar, double ai, double *re, double *im);
static void cx_cosh(double ar, double ai, double *re, double *im);

static void cx_sin(double ar, double ai, double *re, double *im)
{
    /* sin(x + i*y) = sin(x)cosh(y) + i*cos(x)sinh(y) = swap(sinh(y + i*x)). */
    double tr;
    double ti;
    cx_sinh(ai, ar, &tr, &ti);
    *re = ti;
    *im = tr;
}

static void cx_cos(double ar, double ai, double *re, double *im)
{
    /* cos(x + i*y) = cos(x)cosh(y) - i*sin(x)sinh(y) = conj(cosh(y + i*x)). */
    double tr;
    double ti;
    cx_cosh(ai, ar, &tr, &ti);
    *re = tr;
    *im = -ti;
}

static void cx_sinh(double ar, double ai, double *re, double *im)
{
    double ax = fabs(ar);

    if (ax > 709.0 && ax < 1420.0) {
        *re = cx_mul_half_exp(ar < 0.0 ? -cos(ai) : cos(ai), ax);
        *im = cx_mul_half_exp(sin(ai), ax);
        return;
    }
    *re = cx_mul_hyper(sinh(ar), cos(ai));
    *im = cx_mul_hyper(cosh(ar), sin(ai));
}

static void cx_cosh(double ar, double ai, double *re, double *im)
{
    double ax = fabs(ar);

    if (ax > 709.0 && ax < 1420.0) {
        *re = cx_mul_half_exp(cos(ai), ax);
        *im = cx_mul_half_exp(ar < 0.0 ? -sin(ai) : sin(ai), ax);
        return;
    }
    *re = cx_mul_hyper(cosh(ar), cos(ai));
    *im = cx_mul_hyper(sinh(ar), sin(ai));
}

/* ------------------------------------------------------------------------- */
/* Internal implementation functions (called only from this file / shims)    */
/* ------------------------------------------------------------------------- */

void impl_conj(double ar, double ai, double *out)
{
    out[0] = ar;
    out[1] = -ai;
}

void impl_proj(double ar, double ai, double *out)
{
    if (isinf(ar) || isinf(ai)) {
        out[0] = INFINITY;
        out[1] = copysign(0.0, ai);
    } else {
        out[0] = ar;
        out[1] = ai;
    }
}

void impl_cexp(double ar, double ai, double *out)
{
    cx_exp(ar, ai, &out[0], &out[1]);
}

void impl_clog(double ar, double ai, double *out)
{
    cx_log(ar, ai, &out[0], &out[1]);
}

void impl_csqrt(double ar, double ai, double *out)
{
    cx_sqrt(ar, ai, &out[0], &out[1]);
}

void impl_cpow(double ar, double ai, double br, double bi, double *out)
{
    double lr;
    double li;
    double mr;
    double mi;

    if (ar == 0.0 && ai == 0.0) {
        if (br == 0.0 && bi == 0.0) {
            out[0] = 1.0;
            out[1] = 0.0;
        } else if (isnan(br) || isnan(bi)) {
            out[0] = NAN;
            out[1] = NAN;
        } else if (br > 0.0 && !isnan(bi)) {
            out[0] = 0.0;
            out[1] = 0.0;
        } else {
            out[0] = INFINITY;
            out[1] = 0.0;
        }
        return;
    }
    cx_log(ar, ai, &lr, &li);
    cx_mul(br, bi, lr, li, &mr, &mi);
    cx_exp(mr, mi, &out[0], &out[1]);
}

void impl_csin(double ar, double ai, double *out)
{
    cx_sin(ar, ai, &out[0], &out[1]);
}

void impl_ccos(double ar, double ai, double *out)
{
    cx_cos(ar, ai, &out[0], &out[1]);
}

void impl_ctanh(double ar, double ai, double *out);

void impl_ctan(double ar, double ai, double *out)
{
    double tmp[2];

    if (isnan(ar)) {
        out[0] = isinf(ai) ? 0.0 : NAN;
        out[1] = isinf(ai) ? copysign(1.0, ai) : NAN;
        return;
    }
    /* tan(x + i*y) = swap(tanh(y + i*x)). */
    impl_ctanh(ai, ar, tmp);
    out[0] = tmp[1];
    out[1] = tmp[0];
}

void impl_csinh(double ar, double ai, double *out)
{
    cx_sinh(ar, ai, &out[0], &out[1]);
}

void impl_ccosh(double ar, double ai, double *out)
{
    cx_cosh(ar, ai, &out[0], &out[1]);
}

void impl_ctanh(double ar, double ai, double *out)
{
    if (isnan(ai) || isinf(ai)) {
        out[0] = isinf(ar) ? copysign(1.0, ar) : NAN;
        out[1] = isinf(ar) ? 0.0 : NAN;
        return;
    }
    if (isnan(ar)) {
        out[0] = NAN;
        out[1] = (ai == 0.0) ? ai : NAN;
        return;
    }
    if (ar == 0.0) {
        out[0] = ar;
        out[1] = tan(ai);
        return;
    }
    /* For |x| > 20, tanh(x) == +/-1 and Im(tanh(x + i*y)) ~ 2*sin(2y)*exp(-2|x|). */
    if (fabs(ar) > 20.0) {
        double ax = fabs(ar);
        double s2 = sin(2.0 * ai);
        out[0] = (ar > 0.0) ? 1.0 : -1.0;
        if (ax > 400.0) {
            out[1] = copysign(0.0, s2);
        } else {
            double e = exp(-ax);
            out[1] = (2.0 * s2 * e) * e;
        }
        return;
    }
    /* tanh(x+iy) = (sinh(2x) + i sin(2y)) / (cosh(2x) + cos(2y))
     *            = (sinh x cosh x + i sin y cos y) / (sinh^2 x + cos^2 y).
     * The factor 2 cancels.  The second denominator is a sum of two squares
     * (no cancellation); the first subtracts values near 1 and -1, losing all
     * precision for tiny x near a pole (|cos(y)| << 1). */
    {
        double sh = sinh(ar);
        double ch = cosh(ar);
        double sy = sin(ai);
        double cy = cos(ai);
        double den = sh * sh + cy * cy;

        out[0] = (sh * ch) / den;
        out[1] = (sy * cy) / den;
    }
}

void impl_casin(double ar, double ai, double *out)
{
    double zr;
    double zi;
    double sr;
    double si;
    double lr;
    double li;

    /* -i * clog(i*z + csqrt(1 - z*z)) */
    zr = ar * ar - ai * ai;
    zi = 2.0 * ar * ai;
    cx_sqrt(1.0 - zr, -zi, &sr, &si);
    cx_log(sr - ai, si + ar, &lr, &li);
    out[0] = li;
    out[1] = -lr;
}

void impl_cacos(double ar, double ai, double *out)
{
    double o[2];
    impl_casin(ar, ai, o);
    out[0] = M_PI_2 - o[0];
    out[1] = -o[1];
}

void impl_catan(double ar, double ai, double *out)
{
    double l1r;
    double l1i;
    double l2r;
    double l2i;
    double dx;
    double dy;

    /* (i/2) * (clog(1 - i*z) - clog(1 + i*z)) */
    cx_log(1.0 + ai, -ar, &l1r, &l1i);
    cx_log(1.0 - ai, ar, &l2r, &l2i);
    dx = l1r - l2r;
    dy = l1i - l2i;
    out[0] = -0.5 * dy;
    out[1] = 0.5 * dx;
}

void impl_casinh(double ar, double ai, double *out)
{
    double zr;
    double zi;
    double sr;
    double si;

    /* casinh is odd: evaluating at -z avoids the catastrophic cancellation
     * of z + csqrt(z*z + 1) for large negative real parts. */
    if (ar < 0.0 || (ar == 0.0 && signbit(ar))) {
        impl_casinh(-ar, -ai, out);
        out[0] = -out[0];
        out[1] = -out[1];
        return;
    }
    /* For |z| > 1e20, 1/z^2 < 1e-40 << eps, so casinh(z) = clog(2*z) is
     * exact to double precision and avoids overflow in z*z below. */
    if (ar > 1e20 || ai > 1e20 || ai < -1e20) {
        cx_log(ar, ai, &out[0], &out[1]);
        out[0] += M_LN2;
        return;
    }
    /* Compute w = csqrt(z*z + 1) using (1 - ai)*(1 + ai) to avoid cancellation
     * near +/-i.  For ar >= 0, sr >= 0 and ai*si >= 0, so |z + w|^2 - 1 =
     * 2*(ar*(ar + sr) + si*(ai + si)) is a sum of non-negative terms and
     * 0.5*log1p(...) retains full accuracy all the way down to ar -> 0+. */
    zr = (1.0 - ai) * (1.0 + ai) + ar * ar;
    zi = 2.0 * ar * ai;
    cx_sqrt(zr, zi, &sr, &si);
    out[0] = 0.5 * log1p(2.0 * (ar * (ar + sr) + si * (ai + si)));
    out[1] = atan2(ai + si, ar + sr);
}

void impl_cacosh(double ar, double ai, double *out)
{
    double s1r;
    double s1i;
    double s2r;
    double s2i;
    double pr;
    double pi;

    /* clog(z + csqrt(z+1)*csqrt(z-1)) */
    cx_sqrt(ar + 1.0, ai, &s1r, &s1i);
    cx_sqrt(ar - 1.0, ai, &s2r, &s2i);
    cx_mul(s1r, s1i, s2r, s2i, &pr, &pi);
    cx_log(ar + pr, ai + pi, &out[0], &out[1]);
}

void impl_catanh(double ar, double ai, double *out)
{
    double l1r;
    double l1i;
    double l2r;
    double l2i;

    /* 0.5 * (clog(1 + z) - clog(1 - z)) */
    cx_log(1.0 + ar, ai, &l1r, &l1i);
    cx_log(1.0 - ar, -ai, &l2r, &l2i);
    out[0] = 0.5 * (l1r - l2r);
    out[1] = 0.5 * (l1i - l2i);
}

/* ------------------------------------------------------------------------- */
/* Real-returning functions: identical ABI in Clang i386 and MiniCC           */
/* ------------------------------------------------------------------------- */

double creal(double re, double im)
{
    (void)im;
    return re;
}

double cimag(double re, double im)
{
    (void)re;
    return im;
}

double cabs(double re, double im)
{
    return hypot(re, im);
}

double carg(double re, double im)
{
    return atan2(im, re);
}

float crealf(float re, float im)
{
    (void)im;
    return re;
}

float cimagf(float re, float im)
{
    (void)re;
    return im;
}

float cabsf(float re, float im)
{
    return hypotf(re, im);
}

float cargf(float re, float im)
{
    return atan2f(im, re);
}

/* ------------------------------------------------------------------------- */
/* Binary helpers used by the MiniCC code generator for `*` and `/`           */
/* ------------------------------------------------------------------------- */

void __rt_cmul_d(const double *a, const double *b, double *out)
{
    cx_mul(a[0], a[1], b[0], b[1], &out[0], &out[1]);
}

void __rt_cdiv_d(const double *a, const double *b, double *out)
{
    cx_div(a[0], a[1], b[0], b[1], &out[0], &out[1]);
}

void __rt_cmul_f(const float *a, const float *b, float *out)
{
    double re;
    double im;
    cx_mul((double)a[0], (double)a[1], (double)b[0], (double)b[1],
           &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}

void __rt_cdiv_f(const float *a, const float *b, float *out)
{
    double re;
    double im;
    cx_div((double)a[0], (double)a[1], (double)b[0], (double)b[1],
           &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}

/* ------------------------------------------------------------------------- */
/* Public complex-returning entry points (ABI-safe i386 trampolines)          */
/* ------------------------------------------------------------------------- */

#if defined(__i386__) && !defined(__MINICC__)
#define CX_SHIM_D(NAME, IMPL)                                                 \
    __asm__(                                                                  \
        ".text\n"                                                             \
        ".p2align 4\n"                                                        \
        ".globl " #NAME "\n"                                                  \
        ".type " #NAME ", @function\n"                                        \
        #NAME ":\n"                                                           \
        "    pushl %ebp\n"                                                    \
        "    movl %esp, %ebp\n"                                               \
        "    movl 8(%ebp), %ecx\n"                                            \
        "    pushl %ecx\n"                                                    \
        "    pushl 24(%ebp)\n"                                                \
        "    pushl 20(%ebp)\n"                                                \
        "    pushl 16(%ebp)\n"                                                \
        "    pushl 12(%ebp)\n"                                                \
        "    call " #IMPL "\n"                                                \
        "    addl $20, %esp\n"                                                \
        "    movl 8(%ebp), %eax\n"                                            \
        "    popl %ebp\n"                                                     \
        "    ret\n"                                                           \
        ".size " #NAME ", .-" #NAME "\n");

#define CX_SHIM_D2(NAME, IMPL)                                                \
    __asm__(                                                                  \
        ".text\n"                                                             \
        ".p2align 4\n"                                                        \
        ".globl " #NAME "\n"                                                  \
        ".type " #NAME ", @function\n"                                        \
        #NAME ":\n"                                                           \
        "    pushl %ebp\n"                                                    \
        "    movl %esp, %ebp\n"                                               \
        "    movl 8(%ebp), %ecx\n"                                            \
        "    pushl %ecx\n"                                                    \
        "    pushl 40(%ebp)\n"                                                \
        "    pushl 36(%ebp)\n"                                                \
        "    pushl 32(%ebp)\n"                                                \
        "    pushl 28(%ebp)\n"                                                \
        "    pushl 24(%ebp)\n"                                                \
        "    pushl 20(%ebp)\n"                                                \
        "    pushl 16(%ebp)\n"                                                \
        "    pushl 12(%ebp)\n"                                                \
        "    call " #IMPL "\n"                                                \
        "    addl $36, %esp\n"                                                \
        "    movl 8(%ebp), %eax\n"                                            \
        "    popl %ebp\n"                                                     \
        "    ret\n"                                                           \
        ".size " #NAME ", .-" #NAME "\n");

#define CX_SHIM_F(NAME, IMPL)                                                 \
    __asm__(                                                                  \
        ".text\n"                                                             \
        ".p2align 4\n"                                                        \
        ".globl " #NAME "\n"                                                  \
        ".type " #NAME ", @function\n"                                        \
        #NAME ":\n"                                                           \
        "    pushl %ebp\n"                                                    \
        "    movl %esp, %ebp\n"                                               \
        "    movl 8(%ebp), %ecx\n"                                            \
        "    pushl %ecx\n"                                                    \
        "    pushl 16(%ebp)\n"                                                \
        "    pushl 12(%ebp)\n"                                                \
        "    call " #IMPL "\n"                                                \
        "    addl $12, %esp\n"                                                \
        "    movl 8(%ebp), %eax\n"                                            \
        "    popl %ebp\n"                                                     \
        "    ret\n"                                                           \
        ".size " #NAME ", .-" #NAME "\n");

#define CX_SHIM_F2(NAME, IMPL)                                                \
    __asm__(                                                                  \
        ".text\n"                                                             \
        ".p2align 4\n"                                                        \
        ".globl " #NAME "\n"                                                  \
        ".type " #NAME ", @function\n"                                        \
        #NAME ":\n"                                                           \
        "    pushl %ebp\n"                                                    \
        "    movl %esp, %ebp\n"                                               \
        "    movl 8(%ebp), %ecx\n"                                            \
        "    pushl %ecx\n"                                                    \
        "    pushl 24(%ebp)\n"                                                \
        "    pushl 20(%ebp)\n"                                                \
        "    pushl 16(%ebp)\n"                                                \
        "    pushl 12(%ebp)\n"                                                \
        "    call " #IMPL "\n"                                                \
        "    addl $20, %esp\n"                                                \
        "    movl 8(%ebp), %eax\n"                                            \
        "    popl %ebp\n"                                                     \
        "    ret\n"                                                           \
        ".size " #NAME ", .-" #NAME "\n");

/* Double complex (one complex argument). */
CX_SHIM_D(conj, impl_conj)
CX_SHIM_D(cproj, impl_proj)
CX_SHIM_D(cexp, impl_cexp)
CX_SHIM_D(clog, impl_clog)
CX_SHIM_D(csqrt, impl_csqrt)
CX_SHIM_D(csin, impl_csin)
CX_SHIM_D(ccos, impl_ccos)
CX_SHIM_D(ctan, impl_ctan)
CX_SHIM_D(csinh, impl_csinh)
CX_SHIM_D(ccosh, impl_ccosh)
CX_SHIM_D(ctanh, impl_ctanh)
CX_SHIM_D(casin, impl_casin)
CX_SHIM_D(cacos, impl_cacos)
CX_SHIM_D(catan, impl_catan)
CX_SHIM_D(casinh, impl_casinh)
CX_SHIM_D(cacosh, impl_cacosh)
CX_SHIM_D(catanh, impl_catanh)

/* Double complex (two complex arguments). */
CX_SHIM_D2(cpow, impl_cpow)

/* Float complex wrappers: promote to double, compute, narrow. */
void impl_conjf(float ar, float ai, float *out)
{
    out[0] = ar;
    out[1] = -ai;
}
void impl_projf(float ar, float ai, float *out)
{
    if (isinf((double)ar) || isinf((double)ai)) {
        out[0] = INFINITY;
        out[1] = (float)copysign(0.0, (double)ai);
    } else {
        out[0] = ar;
        out[1] = ai;
    }
}
void impl_cexpf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_exp(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_clogf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_log(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_csqrtf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_sqrt(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_cpowf(float ar, float ai, float br, float bi, float *out)
{
    double o[2];
    impl_cpow(ar, ai, br, bi, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_csinf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_sin(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_ccosf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_cos(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_ctanf(float ar, float ai, float *out)
{
    double o[2];
    impl_ctan(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_csinhf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_sinh(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_ccoshf(float ar, float ai, float *out)
{
    double re;
    double im;
    cx_cosh(ar, ai, &re, &im);
    out[0] = (float)re;
    out[1] = (float)im;
}
void impl_ctanhf(float ar, float ai, float *out)
{
    double o[2];
    impl_ctanh(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_casinf(float ar, float ai, float *out)
{
    double o[2];
    impl_casin(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_cacosf(float ar, float ai, float *out)
{
    double o[2];
    impl_cacos(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_catanf(float ar, float ai, float *out)
{
    double o[2];
    impl_catan(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_casinhf(float ar, float ai, float *out)
{
    double o[2];
    impl_casinh(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_cacoshf(float ar, float ai, float *out)
{
    double o[2];
    impl_cacosh(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}
void impl_catanhf(float ar, float ai, float *out)
{
    double o[2];
    impl_catanh(ar, ai, o);
    out[0] = (float)o[0];
    out[1] = (float)o[1];
}

CX_SHIM_F(conjf, impl_conjf)
CX_SHIM_F(cprojf, impl_projf)
CX_SHIM_F(cexpf, impl_cexpf)
CX_SHIM_F(clogf, impl_clogf)
CX_SHIM_F(csqrtf, impl_csqrtf)
CX_SHIM_F(csinf, impl_csinf)
CX_SHIM_F(ccosf, impl_ccosf)
CX_SHIM_F(ctanf, impl_ctanf)
CX_SHIM_F(csinhf, impl_csinhf)
CX_SHIM_F(ccoshf, impl_ccoshf)
CX_SHIM_F(ctanhf, impl_ctanhf)
CX_SHIM_F(casinf, impl_casinf)
CX_SHIM_F(cacosf, impl_cacosf)
CX_SHIM_F(catanf, impl_catanf)
CX_SHIM_F(casinhf, impl_casinhf)
CX_SHIM_F(cacoshf, impl_cacoshf)
CX_SHIM_F(catanhf, impl_catanhf)

CX_SHIM_F2(cpowf, impl_cpowf)

#else
/* Non-i386 / self-host build.  These plain C definitions use only the
 * internal helpers (no Clang `_Complex` parameter or return ABI), so they
 * are also valid when MiniCC compiles this file. */

#define CX_DEF_FROM_IMPL(NAME, IMPL)                                          \
    double _Complex NAME(double _Complex z)                                   \
    {                                                                         \
        double o[2];                                                          \
        IMPL(__real__ z, __imag__ z, o);                                      \
        return __builtin_complex(o[0], o[1]);                                 \
    }

CX_DEF_FROM_IMPL(conj, impl_conj)
CX_DEF_FROM_IMPL(cproj, impl_proj)
CX_DEF_FROM_IMPL(cexp, impl_cexp)
CX_DEF_FROM_IMPL(clog, impl_clog)
CX_DEF_FROM_IMPL(csqrt, impl_csqrt)
CX_DEF_FROM_IMPL(csin, impl_csin)
CX_DEF_FROM_IMPL(ccos, impl_ccos)
CX_DEF_FROM_IMPL(ctan, impl_ctan)
CX_DEF_FROM_IMPL(csinh, impl_csinh)
CX_DEF_FROM_IMPL(ccosh, impl_ccosh)
CX_DEF_FROM_IMPL(ctanh, impl_ctanh)
CX_DEF_FROM_IMPL(casin, impl_casin)
CX_DEF_FROM_IMPL(cacos, impl_cacos)
CX_DEF_FROM_IMPL(catan, impl_catan)
CX_DEF_FROM_IMPL(casinh, impl_casinh)
CX_DEF_FROM_IMPL(cacosh, impl_cacosh)
CX_DEF_FROM_IMPL(catanh, impl_catanh)

double _Complex cpow(double _Complex x, double _Complex y)
{
    double o[2];
    impl_cpow(__real__ x, __imag__ x, __real__ y, __imag__ y, o);
    return __builtin_complex(o[0], o[1]);
}

#define CX_DEF_F_FROM_IMPL(NAME, IMPL)                                        \
    float _Complex NAME(float _Complex z)                                     \
    {                                                                         \
        double o[2];                                                          \
        IMPL(__real__ z, __imag__ z, o);                                      \
        return __builtin_complex((float)o[0], (float)o[1]);                   \
    }

CX_DEF_F_FROM_IMPL(conjf, impl_conj)
CX_DEF_F_FROM_IMPL(cprojf, impl_proj)
CX_DEF_F_FROM_IMPL(cexpf, impl_cexp)
CX_DEF_F_FROM_IMPL(clogf, impl_clog)
CX_DEF_F_FROM_IMPL(csqrtf, impl_csqrt)
CX_DEF_F_FROM_IMPL(csinf, impl_csin)
CX_DEF_F_FROM_IMPL(ccosf, impl_ccos)
CX_DEF_F_FROM_IMPL(ctanf, impl_ctan)
CX_DEF_F_FROM_IMPL(csinhf, impl_csinh)
CX_DEF_F_FROM_IMPL(ccoshf, impl_ccosh)
CX_DEF_F_FROM_IMPL(ctanhf, impl_ctanh)
CX_DEF_F_FROM_IMPL(casinf, impl_casin)
CX_DEF_F_FROM_IMPL(cacosf, impl_cacos)
CX_DEF_F_FROM_IMPL(catanf, impl_catan)
CX_DEF_F_FROM_IMPL(casinhf, impl_casinh)
CX_DEF_F_FROM_IMPL(cacoshf, impl_cacosh)
CX_DEF_F_FROM_IMPL(catanhf, impl_catanh)

float _Complex cpowf(float _Complex x, float _Complex y)
{
    double o[2];
    impl_cpow(__real__ x, __imag__ x, __real__ y, __imag__ y, o);
    return __builtin_complex((float)o[0], (float)o[1]);
}
#endif
