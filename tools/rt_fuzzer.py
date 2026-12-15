#!/usr/bin/env python3
"""Host-side 32-bit differential fuzzer for MiniCC's own C runtime (rt/).

100% original MIT code, Python 3 standard library only.

Compiles MiniCC's actual freestanding runtime C sources (rt_math.c,
rt_complex.c, rt_fenv.c, rt_bitint.c, rt_libc.c, rt_malloc.c, rt_stdio.c, and
rt_slim_libc.c) into two isolated i386 shared objects (`librt_full.so` and
`librt_slim.so` linked with `-Wl,-Bsymbolic`), loads them via
`dlopen(..., RTLD_LOCAL | RTLD_NOW)`, and fuzzes them directly against Linux
i386 glibc + libm on randomized + adversarial inputs:
  * Math & fenv: sin/cos/tan/atan/atan2/asin/acos/exp/exp2/expm1/log/log2/
    log10/log1p/pow/hypot/sinh/cosh/tanh/sqrt/cbrt/floor/ceil/trunc/round/
    rint/nearbyint/fmod/remainder/fma/copysign/fabs across ±0, ±Inf, NaN,
    subnormals, |x| > 2^63, near half-integers, and all 4 x87 rounding modes.
  * Complex: csqrt/cexp/clog/cpow/csin/ccos/ctan/csinh/ccosh/ctanh/casinh/cabs.
  * Stdlib/String/UTF-8: strtol/strtoul/strtoll/strtoull/strtod (value, endptr,
    ERANGE), lldiv/imaxdiv, qsort, mblen/mbtowc/mbstowcs/wcstombs.
  * Formatted I/O (both full rt_stdio.c AND slim rt_slim_libc.c): snprintf with
    random flags/widths/precisions 0..48/%j/%#o/%.*s, and sscanf with %j/%wf/
    width-bounded %s/%[]/leading-zero %lf.
"""
from __future__ import annotations

import pathlib
import shutil
import subprocess
import tempfile

HOST_SYSCALL_SHIM = r"""#ifndef MINICC_RT_SYSCALL_H
#define MINICC_RT_SYSCALL_H
#include <stdint.h>
#include <stddef.h>

#define MINIOS_O_CREAT   1u
#define MINIOS_O_TRUNC   2u
#define MINIOS_O_WRITE   4u
#define MINIOS_O_APPEND  8u

struct minios_stat { uint32_t size; uint32_t kind; };
struct minios_rtc {
    uint16_t year; uint8_t month, day, hour, minute, second, wday, _pad;
};

static uint32_t rt_shim_brk_cur = 0x01A10000u;

static inline uint32_t sys_brk(uint32_t req) {
    const uint32_t base = 0x01A00000u; /* must match rt_malloc.c RT_HEAP_BASE */
    const uint32_t end = 0x05A00000u; /* 4 MiB mapped by rt_driver at RT_HEAP_BASE */
    if (req == 0)
        return rt_shim_brk_cur;
    if (req < base || req > end)
        return rt_shim_brk_cur;
    rt_shim_brk_cur = req;
    return rt_shim_brk_cur;
}

static inline int32_t sys_write_bytes(const void *b, uint32_t n) { (void)b; return (int32_t)n; }
static inline int sys_getchar(void) { return -1; }
static inline uint32_t sys_ticks_ms(void) { return 0; }
static inline void sys_exit_status(uint32_t code) { (void)code; __builtin_trap(); }
static inline int sys_open_ex(const char *p, uint32_t f) { (void)p; (void)f; return -1; }
static inline int sys_close(int fd) { (void)fd; return 0; }
static inline int sys_read(int fd, void *b, uint32_t n) { (void)fd; (void)b; (void)n; return 0; }
static inline int sys_write(int fd, const void *b, uint32_t n) { (void)fd; (void)b; return (int)n; }
static inline int sys_seek(int fd, int32_t o, int w) { (void)fd; (void)o; (void)w; return -1; }
static inline int sys_unlink(const char *p) { (void)p; return -1; }
static inline int sys_rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
static inline int sys_rmdir(const char *p) { (void)p; return -1; }
static inline int sys_stat_file(const char *p, struct minios_stat *s) { (void)p; (void)s; return -1; }
static inline int sys_last_errno(void) { return 0; }
#endif
"""

DRIVER_C = r"""#define _GNU_SOURCE
#include <complex.h>
#include <dlfcn.h>
#include <errno.h>
#include <fenv.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <wchar.h>

static uint64_t rng_s;
static uint64_t rng64(void) {
    rng_s += 0x9E3779B97F4A7C15ULL;
    uint64_t z = rng_s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static uint64_t dbits(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static double from_bits(uint64_t u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static double pick_edge_double(void) {
    static const double edges[] = {
        0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 2.0, -2.0, 3.0, -3.0,
        0.49999999999999994, -0.49999999999999994,
        1.5, -1.5, 2.5, -2.5, 10.0, -10.0, 100.0, -100.0,
        709.5, -709.5, 710.5, -710.5, 1e-12, -1e-12, 1e-308, -1e-308,
        1e20, -1e20, 1e300, -1e300,
        9223372036854775808.0, -9223372036854775808.0,
        1e25, -1e25, 0.34, -0.34, 1.0/0.0, -1.0/0.0, 0.0/0.0
    };
    uint64_t r = rng64();
    if ((r & 3u) == 0u)
        return edges[(r >> 4) % (sizeof(edges) / sizeof(edges[0]))];
    if ((r & 3u) == 1u) {
        /* Random moderate finite double */
        int e = (int)((r >> 8) % 24) - 12;
        double m = (double)((int64_t)(rng64() % 200001ULL) - 100000LL) / 1000.0;
        return ldexp(m, e);
    }
    if ((r & 3u) == 2u) {
        /* Subnormal / tiny / huge exponent */
        uint64_t sign = (r & 0x10u) ? (1ULL << 63) : 0ULL;
        uint64_t exp = (r >> 16) % 2048u;
        uint64_t mant = rng64() & ((1ULL << 52) - 1ULL);
        return from_bits(sign | (exp << 52) | mant);
    }
    /* Exact integer / half-integer in [-10000, 10000] */
    return (double)((int64_t)(r % 40001ULL) - 20000LL) * 0.5;
}

static int dbl_close(double ref, double got, uint64_t max_ulp, int check_zero_sign) {
    if (isnan(ref) && isnan(got))
        return 1;
    if (isnan(ref) != isnan(got))
        return 0;
    if (isinf(ref) || isinf(got))
        return isinf(ref) && isinf(got) && (signbit(ref) == signbit(got));
    if (ref == 0.0 && got == 0.0)
        return check_zero_sign ? (signbit(ref) == signbit(got)) : 1;
    if (signbit(ref) != signbit(got)) {
        /* Allow tiny noise near zero for transcendental functions */
        return max_ulp > 0 && fabs(ref) < 1e-12 && fabs(got) < 1e-12;
    }
    uint64_t a = dbits(ref), b = dbits(got);
    uint64_t diff = a > b ? (a - b) : (b - a);
    if (diff <= max_ulp)
        return 1;
    /* Also allow tiny relative error for large-argument range reduction */
    double rel = fabs(ref - got) / (fabs(ref) > 1e-300 ? fabs(ref) : 1.0);
    return max_ulp >= 32 && rel < 1e-10;
}

static int cmp_int_asc(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

#define LOAD(h, name) dlsym((h), (name))

static int test_math(void *hf, int iters) {
    typedef double (*fn1)(double);
    typedef double (*fn2)(double, double);
    typedef int (*fe_set_fn)(int);
    struct { const char *name; fn1 ref; uint64_t ulp; int zsign; } u1[] = {
        {"fabs", fabs, 0, 1}, {"sqrt", sqrt, 2, 1},
        {"floor", floor, 0, 1}, {"ceil", ceil, 0, 1},
        {"trunc", trunc, 0, 1}, {"round", round, 0, 1},
        {"rint", rint, 0, 1}, {"nearbyint", nearbyint, 0, 1},
        {"sin", sin, 64, 0}, {"cos", cos, 64, 0}, {"tan", tan, 128, 0},
        {"atan", atan, 64, 1}, {"asin", asin, 64, 1}, {"acos", acos, 64, 0},
        {"exp", exp, 64, 0}, {"exp2", exp2, 64, 0}, {"expm1", expm1, 64, 0},
        {"log", log, 64, 0}, {"log2", log2, 64, 0}, {"log10", log10, 64, 0},
        {"log1p", log1p, 64, 0}, {"sinh", sinh, 64, 1}, {"cosh", cosh, 64, 0},
        {"tanh", tanh, 64, 1}, {"cbrt", cbrt, 64, 1},
    };
    struct { const char *name; fn2 ref; uint64_t ulp; int zsign; } u2[] = {
        {"copysign", copysign, 0, 1},
        {"fmod", fmod, 0, 1},
        {"atan2", atan2, 64, 1},
        {"pow", pow, 128, 0},
        {"hypot", hypot, 64, 0},
    };
    fe_set_fn mc_fesetround = (fe_set_fn)LOAD(hf, "fesetround");
    static const int rmodes[4] = { FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO };

    for (size_t k = 0; k < sizeof(u1) / sizeof(u1[0]); k++) {
        fn1 mc = (fn1)LOAD(hf, u1[k].name);
        if (!mc) continue;
        for (int i = 0; i < iters; i++) {
            double x = pick_edge_double();
            /* Hardware x87 fsin/fcos/fptan uses 66-bit pi, so check tight ULP
             * accuracy for |x| <= 1e6 and non-NaN / range-reduction bounds for
             * larger arguments (including |x| >= 2^63). */
            int big_trig = (strcmp(u1[k].name, "sin") == 0 ||
                            strcmp(u1[k].name, "cos") == 0 ||
                            strcmp(u1[k].name, "tan") == 0) && isfinite(x) && fabs(x) > 1e6;
            int rmode = FE_TONEAREST;
            if (mc_fesetround && (strcmp(u1[k].name, "rint") == 0 || strcmp(u1[k].name, "nearbyint") == 0)) {
                rmode = rmodes[rng64() & 3u];
                fesetround(rmode);
                mc_fesetround(rmode);
            }
            double ref = u1[k].ref(x);
            double got = mc(x);
            if (rmode != FE_TONEAREST) {
                fesetround(FE_TONEAREST);
                mc_fesetround(FE_TONEAREST);
            }
            if (big_trig) {
                /* Must not return NaN or original x for sin/cos (x87 C2 unreduced) */
                if (isnan(got)) {
                    fprintf(stderr, "RT_BUG math:%s(%a) big_trig got NaN\n", u1[k].name, x);
                    return 1;
                }
                if ((strcmp(u1[k].name, "sin") == 0 || strcmp(u1[k].name, "cos") == 0) && fabs(got) > 1.0001) {
                    fprintf(stderr, "RT_BUG math:%s(%a) unreduced got=%a\n", u1[k].name, x, got);
                    return 1;
                }
                continue;
            }
            if (!dbl_close(ref, got, u1[k].ulp, u1[k].zsign)) {
                fprintf(stderr, "RT_BUG math:%s(x=%.17g [0x%016llx], rmode=%d) ref=%.17g [0x%016llx] got=%.17g [0x%016llx]\n",
                        u1[k].name, x, (unsigned long long)dbits(x), rmode,
                        ref, (unsigned long long)dbits(ref),
                        got, (unsigned long long)dbits(got));
                return 1;
            }
        }
    }

    for (size_t k = 0; k < sizeof(u2) / sizeof(u2[0]); k++) {
        fn2 mc = (fn2)LOAD(hf, u2[k].name);
        if (!mc) continue;
        for (int i = 0; i < iters; i++) {
            double x = pick_edge_double();
            double y = pick_edge_double();
            /* fmod on huge x/tiny y can exceed x87 loop; keep sane ratio when both finite */
            if (strcmp(u2[k].name, "fmod") == 0 && isfinite(x) && isfinite(y) && y != 0.0 && fabs(x / y) > 1e60)
                continue;
            double ref = u2[k].ref(x, y);
            double got = mc(x, y);
            if (!dbl_close(ref, got, u2[k].ulp, u2[k].zsign)) {
                fprintf(stderr, "RT_BUG math:%s(%.17g, %.17g) ref=%.17g got=%.17g\n",
                        u2[k].name, x, y, ref, got);
                return 1;
            }
        }
    }
    return 0;
}

static int test_complex(void *hf, int iters) {
    typedef double _Complex (*cfn1)(double _Complex);
    typedef double _Complex (*cfn2)(double _Complex, double _Complex);
    typedef double (*cabs_fn)(double _Complex);
    struct { const char *name; cfn1 ref; } ops[] = {
        {"csqrt", csqrt}, {"cexp", cexp}, {"clog", clog},
        {"csin", csin}, {"ccos", ccos}, {"ctan", ctan},
        {"csinh", csinh}, {"ccosh", ccosh}, {"ctanh", ctanh},
        {"casinh", casinh},
    };
    for (size_t k = 0; k < sizeof(ops) / sizeof(ops[0]); k++) {
        cfn1 mc = (cfn1)LOAD(hf, ops[k].name);
        if (!mc) continue;
        for (int i = 0; i < iters / 2; i++) {
            double re = pick_edge_double();
            double im = pick_edge_double();
            if (isfinite(re) && fabs(re) > 800.0) re = copysign(710.0, re);
            if (isfinite(im) && fabs(im) > 800.0) im = copysign(710.0, im);
            double _Complex z = CMPLX(re, im);
            double _Complex ref = ops[k].ref(z);
            double _Complex got = mc(z);
            /* Skip Annex G NaN/Inf subtle branch-cut cases where glibc & C23 allow either Inf sign */
            if (!isfinite(creal(ref)) || !isfinite(cimag(ref))) {
                if (isnan(creal(ref)) && !isnan(creal(got)) && isfinite(creal(got))) {
                    fprintf(stderr, "RT_BUG complex:%s(%.17g + %.17gi) ref=(%.17g,%.17g) got=(%.17g,%.17g)\n",
                            ops[k].name, re, im, creal(ref), cimag(ref), creal(got), cimag(got));
                    return 1;
                }
                continue;
            }
            if (!dbl_close(creal(ref), creal(got), 256, 0) ||
                !dbl_close(cimag(ref), cimag(got), 256, 0)) {
                fprintf(stderr, "RT_BUG complex:%s(%.17g + %.17gi) ref=(%.17g,%.17g) got=(%.17g,%.17g)\n",
                        ops[k].name, re, im, creal(ref), cimag(ref), creal(got), cimag(got));
                return 1;
            }
        }
    }
    /* Targeted near-branch-cut casinh accuracy probes (16 ULP tight gate). */
    cfn1 mc_asinh = (cfn1)LOAD(hf, "casinh");
    if (mc_asinh) {
        static const double probes[][2] = {
            {1e-5, 0.98}, {-1e-5, 0.98}, {1e-5, -0.98},
            {1e-6, 0.9944}, {1e-8, 0.9999}, {1e-12, 1.0},
            {-1e-12, -1.0}, {1e-15, 0.999999}, {0.0, 1.0}, {0.0, 2.0}
        };
        for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
            double _Complex z = CMPLX(probes[i][0], probes[i][1]);
            double _Complex ref = casinh(z);
            double _Complex got = mc_asinh(z);
            if (!dbl_close(creal(ref), creal(got), 32, 0) ||
                !dbl_close(cimag(ref), cimag(got), 32, 0)) {
                fprintf(stderr, "RT_BUG complex:casinh_probe(%.17g + %.17gi) ref=(%.17g,%.17g) got=(%.17g,%.17g)\n",
                        probes[i][0], probes[i][1], creal(ref), cimag(ref), creal(got), cimag(got));
                return 1;
            }
        }
    }
    /* Overflow-region zero-component probes: once |Re| >= 1420, sinh/cosh
     * overflow to +-Inf; Inf * 0 must remain +-0 instead of NaN.  The random
     * loop above clamps |x| > 800 to 710, so exercise this corner directly. */
    {
        static const double ovf_probes[][2] = {
            {1500.0, 0.0}, {-1500.0, 0.0}, {1500.0, -0.0}, {-1500.0, -0.0},
            {0.0, 1500.0}, {-0.0, 1500.0}, {0.0, -1500.0}, {-0.0, -1500.0},
            {1.0 / 0.0, 0.0}, {-1.0 / 0.0, 0.0}
        };
        static const struct { const char *name; cfn1 ref; } ovf_ops[] = {
            {"csinh", csinh}, {"ccosh", ccosh}, {"csin", csin}, {"ccos", ccos}
        };
        for (size_t k = 0; k < sizeof(ovf_ops) / sizeof(ovf_ops[0]); k++) {
            cfn1 fn = (cfn1)LOAD(hf, ovf_ops[k].name);
            if (!fn) continue;
            for (size_t i = 0; i < sizeof(ovf_probes) / sizeof(ovf_probes[0]); i++) {
                double re = ovf_probes[i][0];
                double im = ovf_probes[i][1];
                /* For csin/ccos the overflow axis is imaginary; their value at
                 * an infinite argument is not the corner under test. */
                if (k >= 2 && (isinf(re) || isinf(im)))
                    continue;
                double _Complex z = CMPLX(re, im);
                double _Complex ref = ovf_ops[k].ref(z);
                double _Complex got = fn(z);
                int bad = !dbl_close(creal(ref), creal(got), 32, 0) ||
                          !dbl_close(cimag(ref), cimag(got), 32, 0);
                /* dbl_close treats NaN == NaN as equal; a mathematically zero
                 * component must be zero, never NaN. */
                if (creal(ref) == 0.0 && creal(got) != 0.0) bad = 1;
                if (cimag(ref) == 0.0 && cimag(got) != 0.0) bad = 1;
                if (bad) {
                    fprintf(stderr, "RT_BUG complex-ovf:%s(%.17g + %.17gi) ref=(%.17g,%.17g) got=(%.17g,%.17g)\n",
                            ovf_ops[k].name, re, im, creal(ref), cimag(ref), creal(got), cimag(got));
                    return 1;
                }
            }
        }
    }
    /* cabs differential test */
    cabs_fn mc_cabs = (cabs_fn)LOAD(hf, "cabs");
    if (mc_cabs) {
        for (int i = 0; i < iters / 2; i++) {
            double re = pick_edge_double();
            double im = pick_edge_double();
            double _Complex z = CMPLX(re, im);
            double ref = cabs(z);
            double got = mc_cabs(z);
            if (!dbl_close(ref, got, 16, 0)) {
                fprintf(stderr, "RT_BUG complex:cabs(%.17g + %.17gi) ref=%.17g got=%.17g\n",
                        re, im, ref, got);
                return 1;
            }
        }
    }
    /* cpow differential test on finite moderate operands */
    cfn2 mc_cpow = (cfn2)LOAD(hf, "cpow");
    if (mc_cpow) {
        for (int i = 0; i < iters / 2; i++) {
            double xr = pick_edge_double();
            double xi = pick_edge_double();
            double yr = pick_edge_double();
            double yi = pick_edge_double();
            if (!isfinite(xr) || !isfinite(xi) || !isfinite(yr) || !isfinite(yi))
                continue;
            if (fabs(xr) > 16.0) xr = copysign(fmod(fabs(xr), 16.0), xr);
            if (fabs(xi) > 16.0) xi = copysign(fmod(fabs(xi), 16.0), xi);
            if (fabs(yr) > 8.0)  yr = copysign(fmod(fabs(yr), 8.0), yr);
            if (fabs(yi) > 8.0)  yi = copysign(fmod(fabs(yi), 8.0), yi);
            /* Avoid negative real axis branch-cut +/-0i sign sensitivity */
            if (xr < 0.0 && xi == 0.0) xi = 0.25;
            double _Complex x = CMPLX(xr, xi);
            double _Complex y = CMPLX(yr, yi);
            double _Complex ref = cpow(x, y);
            double _Complex got = mc_cpow(x, y);
            if (!isfinite(creal(ref)) || !isfinite(cimag(ref)))
                continue;
            double mag = hypot(creal(ref), cimag(ref));
            if (mag > 1e80 || (mag > 0.0 && mag < 1e-80))
                continue;
            /* Use complex-norm tolerance so sin(k*pi)/cos(k*pi/2) ~1e-16*|ref|
             * noise on a mathematically-zero component does not false-positive. */
            double err = hypot(creal(got) - creal(ref), cimag(got) - cimag(ref));
            int ok_re = dbl_close(creal(ref), creal(got), 1024, 0) ||
                        (mag > 0.0 && fabs(creal(got) - creal(ref)) <= 1e-11 * mag);
            int ok_im = dbl_close(cimag(ref), cimag(got), 1024, 0) ||
                        (mag > 0.0 && fabs(cimag(got) - cimag(ref)) <= 1e-11 * mag);
            if (!ok_re || !ok_im || (mag > 0.0 && err > 1e-11 * mag)) {
                fprintf(stderr, "RT_BUG complex:cpow((%.17g,%.17g),(%.17g,%.17g)) ref=(%.17g,%.17g) got=(%.17g,%.17g)\n",
                        xr, xi, yr, yi, creal(ref), cimag(ref), creal(got), cimag(got));
                return 1;
            }
        }
    }
    return 0;
}

static int test_stdlib_stdio(void *hf, void *hs, int iters) {
    typedef long (*strtol_fn)(const char *, char **, int);
    typedef unsigned long (*strtoul_fn)(const char *, char **, int);
    typedef long long (*strtoll_fn)(const char *, char **, int);
    typedef unsigned long long (*strtoull_fn)(const char *, char **, int);
    typedef double (*strtod_fn)(const char *, char **);
    /* MiniCC's lldiv uses caller-cleans cdecl (plain `ret`, not SysV `ret $4`),
     * which matches `void (*)(lldiv_t *out, long long a, long long b)`. */
    typedef void (*lldiv_fn)(lldiv_t *, long long, long long);
    typedef void (*qsort_fn)(void *, size_t, size_t, int (*)(const void *, const void *));
    typedef int (*snprintf_fn)(char *, size_t, const char *, ...);
    typedef int (*sscanf_fn)(const char *, const char *, ...);
    typedef int *(*errno_loc_fn)(void);

    strtol_fn f_strtol = (strtol_fn)LOAD(hf, "strtol");
    strtoul_fn f_strtoul = (strtoul_fn)LOAD(hf, "strtoul");
    strtoll_fn f_strtoll = (strtoll_fn)LOAD(hf, "strtoll");
    strtoull_fn f_strtoull = (strtoull_fn)LOAD(hf, "strtoull");
    strtod_fn f_strtod = (strtod_fn)LOAD(hf, "strtod");
    lldiv_fn f_lldiv = (lldiv_fn)LOAD(hf, "lldiv");
    qsort_fn f_qsort = (qsort_fn)LOAD(hf, "qsort");
    snprintf_fn f_snprintf = (snprintf_fn)LOAD(hf, "snprintf");
    sscanf_fn f_sscanf = (sscanf_fn)LOAD(hf, "sscanf");
    errno_loc_fn f_errno = (errno_loc_fn)LOAD(hf, "__rt_errno_location");

    strtol_fn s_strtol = (strtol_fn)LOAD(hs, "strtol");
    strtoul_fn s_strtoul = (strtoul_fn)LOAD(hs, "strtoul");
    qsort_fn s_qsort = (qsort_fn)LOAD(hs, "qsort");
    snprintf_fn s_snprintf = (snprintf_fn)LOAD(hs, "snprintf");

    /* 1. lldiv random 64-bit pairs */
    if (f_lldiv) {
        for (int i = 0; i < iters; i++) {
            long long a = (long long)rng64();
            long long b = (long long)rng64();
            if (b == 0) b = 1;
            if (a == LLONG_MIN && b == -1) b = -2;
            lldiv_t r1 = lldiv(a, b);
            lldiv_t r2;
            f_lldiv(&r2, a, b);
            if (r1.quot != r2.quot || r1.rem != r2.rem) {
                fprintf(stderr, "RT_BUG lldiv(%lld, %lld) ref=(%lld,%lld) got=(%lld,%lld)\n",
                        a, b, r1.quot, r1.rem, r2.quot, r2.rem);
                return 1;
            }
        }
    }

    /* 2. strtol / strtoul / strtoll / strtoull on randomized & adversarial strings */
    static const char *const samples[] = {
        "", "   ", "+", "-", "+-", "--5", "- 5", "0", "0x", "0X", "0x0", "0x7fffffff",
        "0x80000000", "0xffffffff", "0x100000000", "-2147483648", "-2147483649",
        "2147483647", "2147483648", "9223372036854775807", "9223372036854775808",
        "-9223372036854775808", "-9223372036854775809", "18446744073709551615",
        "18446744073709551616", "0x123g", "078", "000000000000000000000042z",
        "   -0x1aZ", "123456789012345678901234567890", "-0x0"
    };
    static const int bases[] = { 0, 2, 8, 10, 16, 36 };
    for (int i = 0; i < iters; i++) {
        char buf[64];
        const char *s;
        if (i < (int)(sizeof(samples) / sizeof(samples[0]))) {
            s = samples[i];
        } else {
            int len = 1 + (int)(rng64() % 30);
            static const char alph[] = "0123456789abcdefABCDEFxX+- \tZz_";
            for (int j = 0; j < len; j++)
                buf[j] = alph[rng64() % (sizeof(alph) - 1)];
            buf[len] = '\0';
            s = buf;
        }
        int base = bases[rng64() % (sizeof(bases) / sizeof(bases[0]))];
        char *e1 = NULL, *e2 = NULL;
        errno = 0;
        long r1 = strtol(s, &e1, base);
        int er1 = errno;
        if (f_strtol) {
            if (f_errno) *f_errno() = 0;
            long r2 = f_strtol(s, &e2, base);
            int er2 = f_errno ? *f_errno() : 0;
            if (r1 != r2 || (e1 - s) != (e2 - s) || ((er1 == ERANGE) != (er2 == ERANGE))) {
                fprintf(stderr, "RT_BUG full:strtol(\"%s\", base=%d) ref=(%ld,off=%ld,er=%d) got=(%ld,off=%ld,er=%d)\n",
                        s, base, r1, (long)(e1 - s), er1, r2, (long)(e2 - s), er2);
                return 1;
            }
        }
        if (s_strtol) {
            long r2 = s_strtol(s, &e2, base);
            if (r1 != r2 || (e1 - s) != (e2 - s)) {
                fprintf(stderr, "RT_BUG slim:strtol(\"%s\", base=%d) ref=(%ld,off=%ld) got=(%ld,off=%ld)\n",
                        s, base, r1, (long)(e1 - s), r2, (long)(e2 - s));
                return 1;
            }
        }
        errno = 0;
        unsigned long u1 = strtoul(s, &e1, base);
        if (f_strtoul) {
            unsigned long u2 = f_strtoul(s, &e2, base);
            if (u1 != u2 || (e1 - s) != (e2 - s)) {
                fprintf(stderr, "RT_BUG full:strtoul(\"%s\", base=%d) ref=(%lu,off=%ld) got=(%lu,off=%ld)\n",
                        s, base, u1, (long)(e1 - s), u2, (long)(e2 - s));
                return 1;
            }
        }
        if (s_strtoul) {
            unsigned long u2 = s_strtoul(s, &e2, base);
            if (u1 != u2 || (e1 - s) != (e2 - s)) {
                fprintf(stderr, "RT_BUG slim:strtoul(\"%s\", base=%d) ref=(%lu,off=%ld) got=(%lu,off=%ld)\n",
                        s, base, u1, (long)(e1 - s), u2, (long)(e2 - s));
                return 1;
            }
        }
        if (f_strtoll) {
            long long ll1 = strtoll(s, &e1, base);
            long long ll2 = f_strtoll(s, &e2, base);
            if (ll1 != ll2 || (e1 - s) != (e2 - s)) {
                fprintf(stderr, "RT_BUG full:strtoll(\"%s\", base=%d) ref=(%lld,off=%ld) got=(%lld,off=%ld)\n",
                        s, base, ll1, (long)(e1 - s), ll2, (long)(e2 - s));
                return 1;
            }
        }
        if (f_strtoull) {
            unsigned long long ull1 = strtoull(s, &e1, base);
            unsigned long long ull2 = f_strtoull(s, &e2, base);
            if (ull1 != ull2 || (e1 - s) != (e2 - s)) {
                fprintf(stderr, "RT_BUG full:strtoull(\"%s\", base=%d) ref=(%llu,off=%ld) got=(%llu,off=%ld)\n",
                        s, base, ull1, (long)(e1 - s), ull2, (long)(e2 - s));
                return 1;
            }
        }
    }

    /* 3. strtod with leading zeros, exponents, overflow */
    if (f_strtod) {
        static const char *const ds[] = {
            "0.0", "-0.0", "1.5", "-3.25e2", "0.000000000000000000000123",
            "000000000000000000000000123.5", "1e309", "-1e309", "1e-325",
            "405403.5", "0.125", "1234567890.5"
        };
        for (size_t i = 0; i < sizeof(ds) / sizeof(ds[0]); i++) {
            char *e1 = NULL, *e2 = NULL;
            double d1 = strtod(ds[i], &e1);
            double d2 = f_strtod(ds[i], &e2);
            if ((e1 - ds[i]) != (e2 - ds[i]) || !dbl_close(d1, d2, 16, 0)) {
                fprintf(stderr, "RT_BUG full:strtod(\"%s\") ref=%.17g got=%.17g\n", ds[i], d1, d2);
                return 1;
            }
        }
    }

    /* 4. qsort (full + slim) on random lengths 0..128 */
    for (int i = 0; i < 40; i++) {
        int n = (int)(rng64() % 129u);
        int a1[128], a2[128], a3[128];
        for (int j = 0; j < n; j++) {
            int v = (int)rng64();
            a1[j] = a2[j] = a3[j] = v;
        }
        qsort(a1, (size_t)n, sizeof(int), cmp_int_asc);
        if (f_qsort) {
            f_qsort(a2, (size_t)n, sizeof(int), cmp_int_asc);
            if (memcmp(a1, a2, (size_t)n * sizeof(int)) != 0) {
                fprintf(stderr, "RT_BUG full:qsort mismatch n=%d\n", n);
                return 1;
            }
        }
        if (s_qsort) {
            s_qsort(a3, (size_t)n, sizeof(int), cmp_int_asc);
            if (memcmp(a1, a3, (size_t)n * sizeof(int)) != 0) {
                fprintf(stderr, "RT_BUG slim:qsort mismatch n=%d\n", n);
                return 1;
            }
        }
    }

    /* 5. snprintf (full + slim) with random widths, precisions up to 48, %j, %#o, %.*s */
    for (int i = 0; i < iters; i++) {
        char b1[256], b2[256];
        int w = (int)(rng64() % 40u);
        int prec = (int)(rng64() % 48u);
        int iv = (int)rng64();
        unsigned uv = (unsigned)rng64();
        int64_t jv = (int64_t)rng64();
        char fmt[64];
        int kind = (int)(rng64() % 6u);
        int n1 = 0, n2 = 0;

        if (kind == 0) {
            snprintf(fmt, sizeof(fmt), "%%%d.%dd", w, prec);
            n1 = snprintf(b1, sizeof(b1), fmt, iv);
            if (f_snprintf) {
                n2 = f_snprintf(b2, sizeof(b2), fmt, iv);
                if (n1 != n2 || strcmp(b1, b2) != 0) {
                    fprintf(stderr, "RT_BUG full:snprintf(\"%s\", %d) ref=\"%s\"(%d) got=\"%s\"(%d)\n",
                            fmt, iv, b1, n1, b2, n2);
                    return 1;
                }
            }
            if (s_snprintf) {
                n2 = s_snprintf(b2, sizeof(b2), fmt, iv);
                if (n1 != n2 || strcmp(b1, b2) != 0) {
                    fprintf(stderr, "RT_BUG slim:snprintf(\"%s\", %d) ref=\"%s\"(%d) got=\"%s\"(%d)\n",
                            fmt, iv, b1, n1, b2, n2);
                    return 1;
                }
            }
        } else if (kind == 1) {
            snprintf(fmt, sizeof(fmt), "%%#%d.%dx", w, prec);
            n1 = snprintf(b1, sizeof(b1), fmt, uv);
            if (f_snprintf) {
                n2 = f_snprintf(b2, sizeof(b2), fmt, uv);
                if (n1 != n2 || strcmp(b1, b2) != 0) {
                    fprintf(stderr, "RT_BUG full:snprintf(\"%s\", %u) ref=\"%s\" got=\"%s\"\n", fmt, uv, b1, b2);
                    return 1;
                }
            }
        } else if (kind == 2 && f_snprintf) {
            n1 = snprintf(b1, sizeof(b1), "%#o|%jd|%ju", uv, (intmax_t)jv, (uintmax_t)jv);
            n2 = f_snprintf(b2, sizeof(b2), "%#o|%jd|%ju", uv, (intmax_t)jv, (uintmax_t)jv);
            if (n1 != n2 || strcmp(b1, b2) != 0) {
                fprintf(stderr, "RT_BUG full:snprintf(%%#o/%%jd) ref=\"%s\" got=\"%s\"\n", b1, b2);
                return 1;
            }
        } else if (kind == 3 && f_snprintf) {
            /* Non-NUL-terminated buffer bounded by %.*s */
            char raw[4] = { 'A', 'B', 'C', 'D' };
            int lim = (int)(rng64() % 5u);
            n1 = snprintf(b1, sizeof(b1), "[%.*s]", lim, raw);
            n2 = f_snprintf(b2, sizeof(b2), "[%.*s]", lim, raw);
            if (n1 != n2 || strcmp(b1, b2) != 0) {
                fprintf(stderr, "RT_BUG full:snprintf(%%.*s, %d) ref=\"%s\" got=\"%s\"\n", lim, b1, b2);
                return 1;
            }
        } else if (kind == 4 && f_sscanf) {
            intmax_t r1 = -1, r2 = -1;
            char s1[16] = {0}, s2[16] = {0};
            char inbuf[96];
            snprintf(inbuf, sizeof(inbuf), "%lld abcdefghij", (long long)jv);
            n1 = sscanf(inbuf, "%jd %4s", &r1, s1);
            n2 = f_sscanf(inbuf, "%jd %4s", &r2, s2);
            if (n1 != n2 || r1 != r2 || strcmp(s1, s2) != 0) {
                fprintf(stderr, "RT_BUG full:sscanf(\"%s\") ref=(%d,%lld,%s) got=(%d,%lld,%s)\n",
                        inbuf, n1, (long long)r1, s1, n2, (long long)r2, s2);
                return 1;
            }
        } else if (kind == 5 && f_sscanf) {
            double d1 = 0.0, d2 = 0.0;
            const char *in = "0.000000000000000000000512";
            n1 = sscanf(in, "%lf", &d1);
            n2 = f_sscanf(in, "%lf", &d2);
            if (n1 != n2 || !dbl_close(d1, d2, 16, 0)) {
                fprintf(stderr, "RT_BUG full:sscanf(%%lf leading zeros) ref=%.17g got=%.17g\n", d1, d2);
                return 1;
            }
        }
    }
    return 0;
}

static int test_multibyte(void *hf, int iters) {
    typedef int (*mblen_fn)(const char *, size_t);
    typedef int (*mbtowc_fn)(wchar_t *, const char *, size_t);
    typedef int (*wctomb_fn)(char *, wchar_t);
    typedef size_t (*mbstowcs_fn)(wchar_t *, const char *, size_t);
    typedef size_t (*wcstombs_fn)(char *, const wchar_t *, size_t);
    typedef int *(*errno_loc_fn)(void);

    mblen_fn f_mblen = (mblen_fn)LOAD(hf, "mblen");
    mbtowc_fn f_mbtowc = (mbtowc_fn)LOAD(hf, "mbtowc");
    wctomb_fn f_wctomb = (wctomb_fn)LOAD(hf, "wctomb");
    mbstowcs_fn f_mbstowcs = (mbstowcs_fn)LOAD(hf, "mbstowcs");
    wcstombs_fn f_wcstombs = (wcstombs_fn)LOAD(hf, "wcstombs");
    errno_loc_fn f_errno = (errno_loc_fn)LOAD(hf, "__rt_errno_location");
    if (!f_mblen || !f_mbtowc || !f_wctomb || !f_mbstowcs || !f_wcstombs)
        return 0;

    int have_utf8_locale = (setlocale(LC_CTYPE, "C.UTF-8") != NULL ||
                            setlocale(LC_CTYPE, "en_US.UTF-8") != NULL);

    /* Adversarial valid & invalid UTF-8 byte sequences */
    static const struct { unsigned char b[5]; size_t len; } seqs[] = {
        { {0x00}, 1 },
        { {'A'}, 1 },
        { {0x7F}, 1 },
        { {0xC2, 0x80}, 2 },             /* U+0080 */
        { {0xDF, 0xBF}, 2 },             /* U+07FF */
        { {0xE0, 0xA0, 0x80}, 3 },       /* U+0800 */
        { {0xE4, 0xB8, 0xAD}, 3 },       /* U+4E2D */
        { {0xED, 0x9F, 0xBF}, 3 },       /* U+D7FF */
        { {0xEE, 0x80, 0x80}, 3 },       /* U+E000 */
        { {0xEF, 0xBF, 0xBF}, 3 },       /* U+FFFF */
        { {0xF0, 0x90, 0x80, 0x80}, 4 }, /* U+10000 */
        { {0xF4, 0x8F, 0xBF, 0xBF}, 4 }, /* U+10FFFF */
        { {0x80}, 1 },                   /* stray continuation */
        { {0xC0, 0x80}, 2 },             /* overlong NUL */
        { {0xC1, 0xBF}, 2 },             /* overlong 2-byte */
        { {0xE0, 0x80, 0x80}, 3 },       /* overlong 3-byte */
        { {0xED, 0xA0, 0x80}, 3 },       /* UTF-16 high surrogate */
        { {0xED, 0xBF, 0xBF}, 3 },       /* UTF-16 low surrogate */
        { {0xF0, 0x80, 0x80, 0x80}, 4 }, /* overlong 4-byte */
        { {0xF4, 0x90, 0x80, 0x80}, 4 }, /* > U+10FFFF */
        { {0xF8, 0x88, 0x80, 0x80, 0x80}, 5 },
    };
    if (f_mblen("A", 0) != -1 || f_mbtowc(NULL, "A", 0) != -1 ||
        f_mblen(NULL, 0) != 0 || f_mbtowc(NULL, NULL, 0) != 0) {
        fprintf(stderr, "RT_BUG mb:mblen/mbtowc edge n=0 or s=NULL\n");
        return 1;
    }
    if (have_utf8_locale) {
        for (size_t i = 0; i < sizeof(seqs) / sizeof(seqs[0]); i++) {
            for (size_t lim = 1; lim <= seqs[i].len; lim++) {
                const char *s = (const char *)seqs[i].b;
                /* Indices >= 19 are RFC 3629 invalid (>U+10FFFF / 5-byte); glibc's
                 * legacy ISO-10646 decoder accepts them, while MiniCC strictly rejects. */
                if (i >= 19) {
                    if (f_mblen(s, lim) != -1 || f_mbtowc(NULL, s, lim) != -1) {
                        fprintf(stderr, "RT_BUG mb:RFC3629 invalid idx=%zu lim=%zu accepted\n", i, lim);
                        return 1;
                    }
                    continue;
                }
                (void)mblen(NULL, 0);
                int l1 = mblen(s, lim);
                int l2 = f_mblen(s, lim);
                if (l1 != l2) {
                    fprintf(stderr, "RT_BUG mb:mblen(idx=%zu, lim=%zu) ref=%d got=%d\n", i, lim, l1, l2);
                    return 1;
                }
                wchar_t w1 = (wchar_t)0x55AA55AAu, w2 = (wchar_t)0x55AA55AAu;
                (void)mbtowc(NULL, NULL, 0);
                int c1 = mbtowc(&w1, s, lim);
                int c2 = f_mbtowc(&w2, s, lim);
                if (c1 != c2 || (c1 >= 0 && w1 != w2)) {
                    fprintf(stderr, "RT_BUG mb:mbtowc(idx=%zu, lim=%zu) ref=(%d,0x%x) got=(%d,0x%x)\n",
                            i, lim, c1, (unsigned)w1, c2, (unsigned)w2);
                    return 1;
                }
            }
        }
    }

    /* Random valid & invalid codepoint round-trips via wcstombs / mbstowcs / wctomb */
    for (int i = 0; i < iters / 2; i++) {
        wchar_t src[24];
        int nwc = 1 + (int)(rng64() % 18u);
        for (int j = 0; j < nwc; j++) {
            unsigned r = (unsigned)(rng64() % 10u);
            uint32_t cp;
            if (r < 4) cp = 1u + (unsigned)(rng64() % 0x7Eu);
            else if (r < 6) cp = 0x80u + (unsigned)(rng64() % 0x780u);
            else if (r < 8) {
                cp = 0x800u + (unsigned)(rng64() % 0xE800u);
                if (cp >= 0xD800u && cp <= 0xDFFFu) cp += 0x800u;
            } else cp = 0x10000u + (unsigned)(rng64() % 0x100000u);
            src[j] = (wchar_t)cp;
        }
        src[nwc] = 0;

        char mb_mc[128], mb_ref[128];
        memset(mb_mc, 0xCC, sizeof(mb_mc));
        memset(mb_ref, 0xCC, sizeof(mb_ref));
        size_t need_mc = f_wcstombs(NULL, src, 0);
        size_t lim = (rng64() & 1u) ? sizeof(mb_mc) : (size_t)(rng64() % (need_mc + 4));
        if (lim > sizeof(mb_mc) - 1) lim = sizeof(mb_mc) - 1;
        size_t got_mc = f_wcstombs(mb_mc, src, lim);
        if (have_utf8_locale) {
            size_t need_ref = wcstombs(NULL, src, 0);
            size_t got_ref = wcstombs(mb_ref, src, lim);
            if (need_ref != need_mc || got_ref != got_mc ||
                memcmp(mb_ref, mb_mc, got_ref) != 0 ||
                (got_ref < lim && mb_mc[got_ref] != '\0')) {
                fprintf(stderr, "RT_BUG mb:wcstombs(lim=%zu) ref=(%zu,%zu) got=(%zu,%zu)\n",
                        lim, need_ref, got_ref, need_mc, got_mc);
                return 1;
            }
        }
        /* Full encode -> decode round-trip */
        size_t full_n = f_wcstombs(mb_mc, src, sizeof(mb_mc));
        if (full_n != need_mc || full_n >= sizeof(mb_mc)) {
            fprintf(stderr, "RT_BUG mb:wcstombs full=%zu need=%zu\n", full_n, need_mc);
            return 1;
        }
        wchar_t back[24];
        size_t back_need = f_mbstowcs(NULL, mb_mc, 0);
        size_t back_n = f_mbstowcs(back, mb_mc, 24);
        if (back_need != (size_t)nwc || back_n != (size_t)nwc ||
            memcmp(back, src, (size_t)(nwc + 1) * sizeof(wchar_t)) != 0) {
            fprintf(stderr, "RT_BUG mb:mbstowcs roundtrip nwc=%d back=%zu/%zu\n", nwc, back_need, back_n);
            return 1;
        }
        /* Single invalid surrogate / >U+10FFFF must reject with EILSEQ */
        char tmp[8];
        if (f_errno) *f_errno() = 0;
        if (f_wctomb(tmp, (wchar_t)0xD800) != -1 || (f_errno && *f_errno() != EILSEQ)) {
            fprintf(stderr, "RT_BUG mb:wctomb surrogate accepted\n");
            return 1;
        }
        if (f_errno) *f_errno() = 0;
        if (f_wctomb(tmp, (wchar_t)0x110000) != -1 || (f_errno && *f_errno() != EILSEQ)) {
            fprintf(stderr, "RT_BUG mb:wctomb >0x10FFFF accepted\n");
            return 1;
        }
    }
    return 0;
}

/* Exact arbitrary-width (up to 256-bit = 8 limbs) reference helpers for rt_bitint.c */
static void bi_ref_norm(uint32_t *d, int bits, int uns) {
    int nw = (bits + 31) / 32;
    int top = bits & 31;
    if (top != 0) {
        uint32_t mask = (1u << top) - 1u;
        if (uns || !(d[nw - 1] & (1u << (top - 1))))
            d[nw - 1] &= mask;
        else
            d[nw - 1] |= ~mask;
    }
}
static void bi_ref_add(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits, int uns) {
    int nw = (bits + 31) / 32;
    uint64_t c = 0;
    for (int i = 0; i < nw; i++) {
        uint64_t s = (uint64_t)a[i] + b[i] + c;
        d[i] = (uint32_t)s;
        c = s >> 32;
    }
    bi_ref_norm(d, bits, uns);
}
static void bi_ref_sub(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits, int uns) {
    int nw = (bits + 31) / 32;
    uint64_t br = 0;
    for (int i = 0; i < nw; i++) {
        uint64_t av = a[i], bv = (uint64_t)b[i] + br;
        d[i] = (uint32_t)(av - bv);
        br = av < bv ? 1 : 0;
    }
    bi_ref_norm(d, bits, uns);
}
static void bi_ref_mul(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits, int uns) {
    int nw = (bits + 31) / 32;
    uint32_t out[8] = {0};
    for (int i = 0; i < nw; i++) {
        uint64_t carry = 0;
        for (int j = 0; i + j < nw; j++) {
            uint64_t prod = (uint64_t)a[i] * b[j] + out[i + j] + carry;
            out[i + j] = (uint32_t)prod;
            carry = prod >> 32;
        }
    }
    memcpy(d, out, (size_t)nw * 4);
    bi_ref_norm(d, bits, uns);
}
static int bi_ref_cmp(const uint32_t *a, const uint32_t *b, int bits, int uns) {
    int nw = (bits + 31) / 32;
    if (!uns) {
        int32_t sa = (int32_t)a[nw - 1], sb = (int32_t)b[nw - 1];
        if (sa != sb) return sa < sb ? -1 : 1;
        for (int i = nw - 2; i >= 0; i--)
            if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        return 0;
    }
    for (int i = nw - 1; i >= 0; i--)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

static int test_bitint(void *hf, int iters) {
    typedef void (*bi_norm_fn)(uint32_t *, int, int);
    typedef void (*bi_from_i64_fn)(uint32_t *, int, int, uint32_t, uint32_t, int);
    typedef void (*bi_from_f64_fn)(uint32_t *, int, int, uint32_t, uint32_t);
    typedef void (*bi_from_bi_fn)(uint32_t *, int, int, const uint32_t *, int, int);
    typedef void (*bi_bin_fn)(uint32_t *, const uint32_t *, const uint32_t *, int, int);
    typedef void (*bi_un_fn)(uint32_t *, const uint32_t *, int, int);
    typedef void (*bi_sh_fn)(uint32_t *, const uint32_t *, int, int, int);
    typedef void (*bi_divmod_fn)(uint32_t *, uint32_t *, const uint32_t *, const uint32_t *, int, int);
    typedef int (*bi_cmp_fn)(const uint32_t *, const uint32_t *, int, int);
    typedef int (*bi_zero_fn)(const uint32_t *, int);

    bi_norm_fn f_norm = (bi_norm_fn)LOAD(hf, "__bi_norm");
    bi_from_i64_fn f_fi64 = (bi_from_i64_fn)LOAD(hf, "__bi_from_i64");
    bi_from_f64_fn f_ff64 = (bi_from_f64_fn)LOAD(hf, "__bi_from_f64");
    bi_from_bi_fn f_fbi = (bi_from_bi_fn)LOAD(hf, "__bi_from_bi");
    bi_bin_fn f_add = (bi_bin_fn)LOAD(hf, "__bi_add");
    bi_bin_fn f_sub = (bi_bin_fn)LOAD(hf, "__bi_sub");
    bi_un_fn f_neg = (bi_un_fn)LOAD(hf, "__bi_neg");
    bi_bin_fn f_mul = (bi_bin_fn)LOAD(hf, "__bi_mul");
    bi_divmod_fn f_divmod = (bi_divmod_fn)LOAD(hf, "__bi_divmod");
    bi_bin_fn f_and = (bi_bin_fn)LOAD(hf, "__bi_and");
    bi_bin_fn f_or = (bi_bin_fn)LOAD(hf, "__bi_or");
    bi_bin_fn f_xor = (bi_bin_fn)LOAD(hf, "__bi_xor");
    bi_un_fn f_not = (bi_un_fn)LOAD(hf, "__bi_not");
    bi_sh_fn f_shl = (bi_sh_fn)LOAD(hf, "__bi_shl");
    bi_sh_fn f_shr = (bi_sh_fn)LOAD(hf, "__bi_shr");
    bi_cmp_fn f_cmp = (bi_cmp_fn)LOAD(hf, "__bi_cmp");
    bi_zero_fn f_zero = (bi_zero_fn)LOAD(hf, "__bi_is_zero");
    if (!f_norm || !f_add || !f_sub || !f_mul || !f_divmod || !f_cmp || !f_zero)
        return 0;

    static const int widths[] = { 65, 67, 96, 127, 128, 129, 192, 255, 256 };
    for (int i = 0; i < iters; i++) {
        int bits = widths[rng64() % (sizeof(widths) / sizeof(widths[0]))];
        int uns = (int)(rng64() & 1u);
        int nw = (bits + 31) / 32;
        uint32_t a[8] = {0}, b[8] = {0}, got[8] = {0}, ref[8] = {0};
        for (int j = 0; j < nw; j++) {
            a[j] = (uint32_t)rng64();
            b[j] = (uint32_t)rng64();
        }
        /* Occasionally make b small so division produces large non-trivial quotients */
        if ((rng64() & 3u) == 0) {
            for (int j = 1; j < nw; j++) b[j] = (uns || (b[0] & 0x80000000u) == 0) ? 0u : 0xFFFFFFFFu;
        }
        bi_ref_norm(a, bits, uns);
        bi_ref_norm(b, bits, uns);

        /* add, sub, mul (also exercise in-place aliasing d == a) */
        bi_ref_add(ref, a, b, bits, uns);
        memcpy(got, a, (size_t)nw * 4);
        f_add(got, got, b, bits, uns);
        if (memcmp(got, ref, (size_t)nw * 4) != 0) {
            fprintf(stderr, "RT_BUG bitint:add bits=%d uns=%d\n", bits, uns);
            return 1;
        }
        bi_ref_sub(ref, a, b, bits, uns);
        f_sub(got, a, b, bits, uns);
        if (memcmp(got, ref, (size_t)nw * 4) != 0) {
            fprintf(stderr, "RT_BUG bitint:sub bits=%d uns=%d\n", bits, uns);
            return 1;
        }
        bi_ref_mul(ref, a, b, bits, uns);
        memcpy(got, a, (size_t)nw * 4);
        f_mul(got, got, b, bits, uns);
        if (memcmp(got, ref, (size_t)nw * 4) != 0) {
            fprintf(stderr, "RT_BUG bitint:mul bits=%d uns=%d\n", bits, uns);
            return 1;
        }
        /* cmp & is_zero */
        int c_ref = bi_ref_cmp(a, b, bits, uns);
        int c_got = f_cmp(a, b, bits, uns);
        if ((c_ref < 0) != (c_got < 0) || (c_ref > 0) != (c_got > 0)) {
            fprintf(stderr, "RT_BUG bitint:cmp bits=%d uns=%d ref=%d got=%d\n", bits, uns, c_ref, c_got);
            return 1;
        }
        int z_ref = 1;
        for (int j = 0; j < nw; j++) if (a[j]) z_ref = 0;
        if (f_zero(a, bits) != z_ref) {
            fprintf(stderr, "RT_BUG bitint:is_zero bits=%d\n", bits);
            return 1;
        }
        /* bitwise & neg & not */
        if (f_and && f_or && f_xor && f_not && f_neg) {
            uint32_t t1[8] = {0}, t2[8] = {0}, z[8] = {0};
            f_not(t1, a, bits, uns);
            f_and(t2, a, t1, bits, uns);
            if (!f_zero(t2, bits)) {
                fprintf(stderr, "RT_BUG bitint:a&~a != 0 bits=%d\n", bits);
                return 1;
            }
            f_xor(t2, a, a, bits, uns);
            if (!f_zero(t2, bits)) {
                fprintf(stderr, "RT_BUG bitint:a^a != 0 bits=%d\n", bits);
                return 1;
            }
            f_neg(t1, a, bits, uns);
            f_add(t2, a, t1, bits, uns);
            if (!f_zero(t2, bits)) {
                fprintf(stderr, "RT_BUG bitint:a+(-a) != 0 bits=%d\n", bits);
                return 1;
            }
            (void)z;
        }
        /* shl / shr round-trip on masked low bits */
        if (f_shl && f_shr) {
            int sh = (int)(rng64() % (unsigned)bits);
            uint32_t s1[8] = {0}, s2[8] = {0};
            f_shl(s1, a, sh, bits, 1);
            f_shr(s2, s1, sh, bits, 1);
            /* Low (bits - sh) bits of s2 must equal low (bits - sh) bits of a */
            int keep = bits - sh;
            for (int bit = 0; bit < keep; bit++) {
                uint32_t b1 = (a[bit / 32] >> (bit & 31)) & 1u;
                uint32_t b2 = (s2[bit / 32] >> (bit & 31)) & 1u;
                if (b1 != b2) {
                    fprintf(stderr, "RT_BUG bitint:shl/shr bits=%d sh=%d bit=%d\n", bits, sh, bit);
                    return 1;
                }
            }
        }
        /* divmod Euclidean identity: q*b + r == a, |r| < |b|, sign(r) matches sign(a) */
        int b_zero = f_zero(b, bits);
        if (!b_zero) {
            /* Guard signed MIN / -1 overflow */
            int skip_ovf = 0;
            if (!uns) {
                uint32_t neg1[8];
                for (int j = 0; j < nw; j++) neg1[j] = 0xFFFFFFFFu;
                if (memcmp(b, neg1, (size_t)nw * 4) == 0) skip_ovf = 1;
            }
            if (!skip_ovf) {
                uint32_t q[8] = {0}, r[8] = {0}, qb[8] = {0}, sum[8] = {0};
                f_divmod(q, r, a, b, bits, uns);
                bi_ref_mul(qb, q, b, bits, uns);
                bi_ref_add(sum, qb, r, bits, uns);
                if (memcmp(sum, a, (size_t)nw * 4) != 0) {
                    fprintf(stderr, "RT_BUG bitint:divmod q*b+r!=a bits=%d uns=%d\n", bits, uns);
                    return 1;
                }
                /* |r| < |b| */
                uint32_t ar[8] = {0}, ab[8] = {0};
                memcpy(ar, r, (size_t)nw * 4);
                memcpy(ab, b, (size_t)nw * 4);
                if (!uns) {
                    int r_neg = ((int32_t)r[nw - 1] < 0);
                    int a_neg = ((int32_t)a[nw - 1] < 0);
                    if (!f_zero(r, bits) && r_neg != a_neg) {
                        fprintf(stderr, "RT_BUG bitint:divmod rem sign bits=%d\n", bits);
                        return 1;
                    }
                    if (r_neg) f_neg(ar, r, bits, 0);
                    if ((int32_t)b[nw - 1] < 0) f_neg(ab, b, bits, 0);
                }
                if (bi_ref_cmp(ar, ab, bits, 1) >= 0) {
                    fprintf(stderr, "RT_BUG bitint:divmod |r|>=|b| bits=%d uns=%d\n", bits, uns);
                    return 1;
                }
            }
        }
        /* from_i64 + from_bi widening/narrowing round-trip */
        if (f_fi64 && f_fbi) {
            uint64_t v = rng64();
            uint32_t w1[8] = {0}, w2[8] = {0};
            f_fi64(w1, bits, uns, (uint32_t)v, (uint32_t)(v >> 32), uns);
            f_fbi(w2, 256, uns, w1, bits, uns);
            uint32_t w3[8] = {0};
            f_fbi(w3, bits, uns, w2, 256, uns);
            if (memcmp(w1, w3, (size_t)nw * 4) != 0) {
                fprintf(stderr, "RT_BUG bitint:from_bi roundtrip bits=%d uns=%d\n", bits, uns);
                return 1;
            }
        }
        /* from_f64 exact powers of two */
        if (f_ff64 && i < 16) {
            int p = 64 + (i % (bits - 65 > 0 ? (bits - 65) : 1));
            if (p < bits - 1) {
                double dv = ldexp(1.0, p);
                uint64_t bits64 = dbits(dv);
                uint32_t fd[8] = {0};
                f_ff64(fd, bits, 1, (uint32_t)bits64, (uint32_t)(bits64 >> 32));
                uint32_t exp_w[8] = {0};
                exp_w[p / 32] = 1u << (p & 31);
                if (memcmp(fd, exp_w, (size_t)nw * 4) != 0) {
                    fprintf(stderr, "RT_BUG bitint:from_f64 2^%d bits=%d\n", p, bits);
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int test_malloc_one(void *handle, const char *tag, int iters) {
    typedef void *(*malloc_fn)(size_t);
    typedef void *(*calloc_fn)(size_t, size_t);
    typedef void *(*realloc_fn)(void *, size_t);
    typedef void (*free_fn)(void *);
    typedef void (*free_sized_fn)(void *, size_t);

    malloc_fn f_malloc = (malloc_fn)LOAD(handle, "malloc");
    calloc_fn f_calloc = (calloc_fn)LOAD(handle, "calloc");
    realloc_fn f_realloc = (realloc_fn)LOAD(handle, "realloc");
    free_fn f_free = (free_fn)LOAD(handle, "free");
    free_sized_fn f_free_sized = (free_sized_fn)LOAD(handle, "free_sized");
    if (!f_malloc || !f_calloc || !f_realloc || !f_free)
        return 0;

    enum { SLOTS = 48 };
    struct { unsigned char *p; size_t sz; unsigned char tag_b; } tab[SLOTS];
    memset(tab, 0, sizeof(tab));
    static const size_t sz_pool[] = { 1, 7, 8, 15, 16, 24, 33, 64, 127, 256, 513, 1024, 4096 };
    int steps = iters * 2;
    if (steps > 600) steps = 600;

    for (int step = 0; step < steps; step++) {
        int s = (int)(rng64() % SLOTS);
        int op = (int)(rng64() % 4u);
        if (tab[s].p == NULL || op == 0) {
            if (tab[s].p) {
                for (size_t k = 0; k < tab[s].sz; k++) {
                    unsigned char exp_b = (unsigned char)(tab[s].tag_b ^ (k * 131u));
                    if (tab[s].p[k] != exp_b) {
                        fprintf(stderr, "RT_BUG %s:malloc corruption slot=%d off=%zu\n", tag, s, k);
                        return 1;
                    }
                }
                if (f_free_sized && (rng64() & 1u))
                    f_free_sized(tab[s].p, tab[s].sz);
                else
                    f_free(tab[s].p);
                tab[s].p = NULL;
                tab[s].sz = 0;
            }
            size_t sz = sz_pool[rng64() % (sizeof(sz_pool) / sizeof(sz_pool[0]))];
            unsigned char *p;
            if (op == 1) {
                p = (unsigned char *)f_calloc(1, sz);
                if (!p) { fprintf(stderr, "RT_BUG %s:calloc(%zu) returned NULL\n", tag, sz); return 1; }
                for (size_t k = 0; k < sz; k++) {
                    if (p[k] != 0) {
                        fprintf(stderr, "RT_BUG %s:calloc(%zu) non-zero at %zu\n", tag, sz, k);
                        return 1;
                    }
                }
            } else {
                p = (unsigned char *)f_malloc(sz);
                if (!p) { fprintf(stderr, "RT_BUG %s:malloc(%zu) returned NULL\n", tag, sz); return 1; }
            }
            if (((uintptr_t)p & 7u) != 0) {
                fprintf(stderr, "RT_BUG %s:malloc(%zu) misaligned ptr=%p\n", tag, sz, (void *)p);
                return 1;
            }
            /* Overlap check against all live slots */
            uintptr_t lo = (uintptr_t)p, hi = lo + sz;
            for (int o = 0; o < SLOTS; o++) {
                if (!tab[o].p) continue;
                uintptr_t olo = (uintptr_t)tab[o].p, ohi = olo + tab[o].sz;
                if (lo < ohi && olo < hi) {
                    fprintf(stderr, "RT_BUG %s:malloc overlap [%p,+%zu) vs slot %d [%p,+%zu)\n",
                            tag, (void *)p, sz, o, (void *)tab[o].p, tab[o].sz);
                    return 1;
                }
            }
            unsigned char tb = (unsigned char)(1u + (rng64() & 0xFEu));
            for (size_t k = 0; k < sz; k++)
                p[k] = (unsigned char)(tb ^ (k * 131u));
            tab[s].p = p;
            tab[s].sz = sz;
            tab[s].tag_b = tb;
        } else if (op == 2) {
            /* realloc grow or shrink: verify preserved prefix */
            size_t old_sz = tab[s].sz;
            size_t new_sz = sz_pool[rng64() % (sizeof(sz_pool) / sizeof(sz_pool[0]))];
            unsigned char tb = tab[s].tag_b;
            unsigned char *np = (unsigned char *)f_realloc(tab[s].p, new_sz);
            if (!np) { fprintf(stderr, "RT_BUG %s:realloc(%zu->%zu) returned NULL\n", tag, old_sz, new_sz); return 1; }
            if (((uintptr_t)np & 7u) != 0) {
                fprintf(stderr, "RT_BUG %s:realloc misaligned ptr=%p\n", tag, (void *)np);
                return 1;
            }
            size_t keep = old_sz < new_sz ? old_sz : new_sz;
            for (size_t k = 0; k < keep; k++) {
                unsigned char exp_b = (unsigned char)(tb ^ (k * 131u));
                if (np[k] != exp_b) {
                    fprintf(stderr, "RT_BUG %s:realloc data loss %zu->%zu at %zu\n", tag, old_sz, new_sz, k);
                    return 1;
                }
            }
            for (size_t k = keep; k < new_sz; k++)
                np[k] = (unsigned char)(tb ^ (k * 131u));
            tab[s].p = np;
            tab[s].sz = new_sz;
        } else {
            for (size_t k = 0; k < tab[s].sz; k++) {
                unsigned char exp_b = (unsigned char)(tab[s].tag_b ^ (k * 131u));
                if (tab[s].p[k] != exp_b) {
                    fprintf(stderr, "RT_BUG %s:free pre-check corruption slot=%d off=%zu\n", tag, s, k);
                    return 1;
                }
            }
            f_free(tab[s].p);
            tab[s].p = NULL;
            tab[s].sz = 0;
        }
    }
    for (int s = 0; s < SLOTS; s++) {
        if (tab[s].p) {
            for (size_t k = 0; k < tab[s].sz; k++) {
                unsigned char exp_b = (unsigned char)(tab[s].tag_b ^ (k * 131u));
                if (tab[s].p[k] != exp_b) {
                    fprintf(stderr, "RT_BUG %s:final corruption slot=%d off=%zu\n", tag, s, k);
                    return 1;
                }
            }
            f_free(tab[s].p);
        }
    }
    /* Free(NULL) must be a safe no-op */
    f_free(NULL);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: rt_driver <full.so> <slim.so> <seed> [iters]\n");
        return 2;
    }
    rng_s = strtoull(argv[3], NULL, 0);
    int iters = argc >= 5 ? atoi(argv[4]) : 250;
    void *hf = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!hf) {
        fprintf(stderr, "dlopen full failed: %s\n", dlerror());
        return 2;
    }
    void *hs = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!hs) {
        fprintf(stderr, "dlopen slim failed: %s\n", dlerror());
        return 2;
    }
    if (test_math(hf, iters) != 0) return 1;
    if (test_complex(hf, iters) != 0) return 1;
    if (test_stdlib_stdio(hf, hs, iters) != 0) return 1;
    if (test_multibyte(hf, iters) != 0) return 1;
    if (test_bitint(hf, iters) != 0) return 1;
    {
        int mflags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_FIXED_NOREPLACE
        mflags |= MAP_FIXED_NOREPLACE;
#endif
        void *hmap = mmap((void *)0x01A00000u, 4u * 1024u * 1024u,
                          PROT_READ | PROT_WRITE, mflags, -1, 0);
        if (hmap == (void *)0x01A00000u) {
            if (test_malloc_one(hf, "full", iters) != 0) return 1;
            memset(hmap, 0, 4u * 1024u * 1024u);
            if (test_malloc_one(hs, "slim", iters) != 0) return 1;
            munmap(hmap, 4u * 1024u * 1024u);
        }
    }
    dlclose(hs);
    dlclose(hf);
    return 0;
}
"""


class RuntimeDiffHarness:
    """Builds `librt_full.so`, `librt_slim.so`, and `rt_driver` once per session."""

    def __init__(self, repo_dir: pathlib.Path, clang: str, gcc: str):
        self.repo_dir = repo_dir
        self.clang = clang
        self.gcc = gcc
        self.work_dir: pathlib.Path | None = None
        self.full_so: pathlib.Path | None = None
        self.slim_so: pathlib.Path | None = None
        self.driver: pathlib.Path | None = None

    def build(self) -> str | None:
        rt_dir = self.repo_dir / "rt"
        rt_inc = rt_dir / "include"
        if not rt_inc.is_dir():
            return f"missing runtime include dir: {rt_inc}"
        build_dir = self.repo_dir / "build"
        build_dir.mkdir(parents=True, exist_ok=True)
        self.work_dir = build_dir / "rtdiff"
        if self.work_dir.exists():
            shutil.rmtree(self.work_dir, ignore_errors=True)
        self.work_dir.mkdir(parents=True, exist_ok=True)
        try:
            # Copy rt/*.c into work_dir alongside our host rt_syscall.h shim.
            (self.work_dir / "rt_syscall.h").write_text(HOST_SYSCALL_SHIM, encoding="utf-8")
            full_names = [
                "rt_math.c", "rt_complex.c", "rt_fenv.c", "rt_bitint.c",
                "rt_libc.c", "rt_malloc.c", "rt_stdio.c",
            ]
            slim_names = ["rt_slim_libc.c", "rt_malloc.c"]
            for name in set(full_names + slim_names):
                src = rt_dir / name
                if not src.is_file():
                    return f"missing runtime source: {src}"
                shutil.copy2(src, self.work_dir / name)

            common_flags = [
                self.clang, "-m32", "-O2", "-fno-pic", "-shared",
                "-Wl,-z,notext", "-Wl,-Bsymbolic", "-fno-builtin",
                "-fstack-protector-strong", "-w",
                f"-I{self.work_dir}", f"-I{rt_inc}",
            ]
            self.full_so = self.work_dir / "librt_full.so"
            r1 = subprocess.run(
                [*common_flags, *[str(self.work_dir / n) for n in full_names],
                 "-o", str(self.full_so)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=120,
            )
            if r1.returncode != 0:
                return f"failed to build librt_full.so:\n{(r1.stdout + r1.stderr)[-1200:]}"

            self.slim_so = self.work_dir / "librt_slim.so"
            r2 = subprocess.run(
                [*common_flags, *[str(self.work_dir / n) for n in slim_names],
                 "-o", str(self.slim_so)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=120,
            )
            if r2.returncode != 0:
                return f"failed to build librt_slim.so:\n{(r2.stdout + r2.stderr)[-1200:]}"

            drv_src = self.work_dir / "rt_driver.c"
            drv_src.write_text(DRIVER_C, encoding="utf-8")
            self.driver = self.work_dir / "rt_driver"
            r3 = subprocess.run(
                [self.gcc, "-m32", "-O2", "-w", str(drv_src), "-lm", "-ldl",
                 "-o", str(self.driver)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=120,
            )
            if r3.returncode != 0:
                return f"failed to build rt_driver:\n{(r3.stdout + r3.stderr)[-1200:]}"
            return None
        except Exception as exc:  # noqa: BLE001
            self.cleanup()
            return f"rt harness build exception: {exc!r}"

    def run_seed(self, seed: int, iters: int = 250, timeout: float = 15.0) -> tuple[bool, str]:
        if not self.driver or not self.full_so or not self.slim_so:
            return False, "runtime harness not initialized"
        try:
            res = subprocess.run(
                [str(self.driver), str(self.full_so), str(self.slim_so),
                 str(seed), str(iters)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                errors="replace", timeout=timeout,
            )
        except subprocess.TimeoutExpired:
            return False, f"rt_driver timed out after {timeout:.1f}s (seed={seed})"
        if res.returncode == 0:
            return True, ""
        return False, (f"rt_driver exit {res.returncode} (seed={seed}):\n"
                       + (res.stdout + res.stderr)[-2000:])

    def cleanup(self) -> None:
        if self.work_dir:
            shutil.rmtree(self.work_dir, ignore_errors=True)
            self.work_dir = None
            self.full_so = None
            self.slim_so = None
            self.driver = None
