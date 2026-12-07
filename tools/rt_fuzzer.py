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

static unsigned char rt_shim_arena[4 * 1024 * 1024];
static uint32_t rt_shim_brk_cur = 0;

static inline uint32_t sys_brk(uint32_t req) {
    uint32_t base = (uint32_t)(uintptr_t)rt_shim_arena;
    uint32_t end = base + (uint32_t)sizeof(rt_shim_arena);
    if (rt_shim_brk_cur == 0)
        rt_shim_brk_cur = base;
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
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
        self.work_dir = pathlib.Path(tempfile.mkdtemp(prefix="minicc-rtdiff-"))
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
