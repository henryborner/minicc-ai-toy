/* MiniOS MiniCC shared runtime - freestanding <stdbit.h> (ISO C23 7.18).
 * 100% original MIT code.
 *
 * Pure header-only implementation: every function is `static inline`, so the
 * runtime blob exports nothing.  The `_Generic` macros dispatch on the five
 * unsigned integer types.  On ILP32 `unsigned int` and `unsigned long` are
 * distinct types, so all five associations remain distinct.
 *
 * Every core helper is width aware and bounds each shift by the original
 * type's bit width, so no shift count ever reaches the type width (which
 * would be undefined behaviour).
 */
#ifndef MINICC_RT_STDBIT_H
#define MINICC_RT_STDBIT_H

#define __STDC_VERSION_STDBIT_H__ 202311L

#define __STDC_ENDIAN_LITTLE__ 1234
#define __STDC_ENDIAN_BIG__    4321
#define __STDC_ENDIAN_NATIVE__ __STDC_ENDIAN_LITTLE__

#include <stdbool.h>

/* ------------------------------------------------------------------ */
/* Width-aware cores                                                   */
/* ------------------------------------------------------------------ */

static inline unsigned long long __stdbit_mask(unsigned int w)
{
    if (w >= 64u)
        return ~0ULL;
    return ((unsigned long long)1 << w) - 1ULL;
}

static inline unsigned long long __stdbit_notw(unsigned long long x,
                                               unsigned int w)
{
    return (~x) & __stdbit_mask(w);
}

static inline unsigned int __stdbit_lz(unsigned long long x, unsigned int w)
{
    unsigned int n = 0;

    while (n < w && ((x >> (w - 1u - n)) & 1ULL) == 0)
        n++;
    return n;
}

static inline unsigned int __stdbit_tz(unsigned long long x, unsigned int w)
{
    unsigned int n = 0;

    if (x == 0)
        return w;
    while (n < w && ((x >> n) & 1ULL) == 0)
        n++;
    return n;
}

static inline unsigned int __stdbit_pop(unsigned long long x)
{
    unsigned int n = 0;

    while (x) {
        n += (unsigned int)(x & 1ULL);
        x >>= 1;
    }
    return n;
}

static inline unsigned int __stdbit_width(unsigned long long x, unsigned int w)
{
    if (x == 0)
        return 0;
    return w - __stdbit_lz(x, w);
}

static inline unsigned int __stdbit_first_lz(unsigned long long x,
                                             unsigned int w)
{
    unsigned int n = __stdbit_lz(__stdbit_notw(x, w), w);

    return n >= w ? 0u : n + 1u;
}

static inline unsigned int __stdbit_first_lo(unsigned long long x,
                                             unsigned int w)
{
    unsigned int n = __stdbit_lz(x, w);

    return n >= w ? 0u : n + 1u;
}

static inline unsigned int __stdbit_first_tz(unsigned long long x,
                                             unsigned int w)
{
    unsigned int n = __stdbit_tz(__stdbit_notw(x, w), w);

    return n >= w ? 0u : n + 1u;
}

static inline unsigned int __stdbit_first_to(unsigned long long x,
                                             unsigned int w)
{
    unsigned int n = __stdbit_tz(x, w);

    return n >= w ? 0u : n + 1u;
}

static inline int __stdbit_hsb(unsigned long long x)
{
    return x != 0 && (x & (x - 1ULL)) == 0;
}

static inline unsigned long long __stdbit_floor(unsigned long long x,
                                                unsigned int w)
{
    unsigned int bw;

    if (x == 0)
        return 0;
    bw = __stdbit_width(x, w);
    return (unsigned long long)1 << (bw - 1u);
}

static inline unsigned long long __stdbit_ceil(unsigned long long x,
                                               unsigned int w)
{
    unsigned long long h;

    if (x <= 1)
        return 1;
    h = __stdbit_floor(x, w);
    if (h == x)
        return x;
    return h << 1;
}

/* ------------------------------------------------------------------ */
/* 1. stdc_leading_zeros                                               */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_leading_zeros_uc(unsigned char x) { return __stdbit_lz((unsigned long long)x, 8u); }
static inline unsigned int stdc_leading_zeros_us(unsigned short x) { return __stdbit_lz((unsigned long long)x, 16u); }
static inline unsigned int stdc_leading_zeros_ui(unsigned int x) { return __stdbit_lz((unsigned long long)x, 32u); }
static inline unsigned int stdc_leading_zeros_ul(unsigned long x) { return __stdbit_lz((unsigned long long)x, 32u); }
static inline unsigned int stdc_leading_zeros_ull(unsigned long long x) { return __stdbit_lz(x, 64u); }

/* ------------------------------------------------------------------ */
/* 2. stdc_leading_ones                                                */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_leading_ones_uc(unsigned char x) { return __stdbit_lz(__stdbit_notw((unsigned long long)x, 8u), 8u); }
static inline unsigned int stdc_leading_ones_us(unsigned short x) { return __stdbit_lz(__stdbit_notw((unsigned long long)x, 16u), 16u); }
static inline unsigned int stdc_leading_ones_ui(unsigned int x) { return __stdbit_lz(__stdbit_notw((unsigned long long)x, 32u), 32u); }
static inline unsigned int stdc_leading_ones_ul(unsigned long x) { return __stdbit_lz(__stdbit_notw((unsigned long long)x, 32u), 32u); }
static inline unsigned int stdc_leading_ones_ull(unsigned long long x) { return __stdbit_lz(__stdbit_notw(x, 64u), 64u); }

/* ------------------------------------------------------------------ */
/* 3. stdc_trailing_zeros                                              */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_trailing_zeros_uc(unsigned char x) { return __stdbit_tz((unsigned long long)x, 8u); }
static inline unsigned int stdc_trailing_zeros_us(unsigned short x) { return __stdbit_tz((unsigned long long)x, 16u); }
static inline unsigned int stdc_trailing_zeros_ui(unsigned int x) { return __stdbit_tz((unsigned long long)x, 32u); }
static inline unsigned int stdc_trailing_zeros_ul(unsigned long x) { return __stdbit_tz((unsigned long long)x, 32u); }
static inline unsigned int stdc_trailing_zeros_ull(unsigned long long x) { return __stdbit_tz(x, 64u); }

/* ------------------------------------------------------------------ */
/* 4. stdc_trailing_ones                                               */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_trailing_ones_uc(unsigned char x) { return __stdbit_tz(__stdbit_notw((unsigned long long)x, 8u), 8u); }
static inline unsigned int stdc_trailing_ones_us(unsigned short x) { return __stdbit_tz(__stdbit_notw((unsigned long long)x, 16u), 16u); }
static inline unsigned int stdc_trailing_ones_ui(unsigned int x) { return __stdbit_tz(__stdbit_notw((unsigned long long)x, 32u), 32u); }
static inline unsigned int stdc_trailing_ones_ul(unsigned long x) { return __stdbit_tz(__stdbit_notw((unsigned long long)x, 32u), 32u); }
static inline unsigned int stdc_trailing_ones_ull(unsigned long long x) { return __stdbit_tz(__stdbit_notw(x, 64u), 64u); }

/* ------------------------------------------------------------------ */
/* 5. stdc_first_leading_zero                                          */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_first_leading_zero_uc(unsigned char x) { return __stdbit_first_lz((unsigned long long)x, 8u); }
static inline unsigned int stdc_first_leading_zero_us(unsigned short x) { return __stdbit_first_lz((unsigned long long)x, 16u); }
static inline unsigned int stdc_first_leading_zero_ui(unsigned int x) { return __stdbit_first_lz((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_leading_zero_ul(unsigned long x) { return __stdbit_first_lz((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_leading_zero_ull(unsigned long long x) { return __stdbit_first_lz(x, 64u); }

/* ------------------------------------------------------------------ */
/* 6. stdc_first_leading_one                                           */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_first_leading_one_uc(unsigned char x) { return __stdbit_first_lo((unsigned long long)x, 8u); }
static inline unsigned int stdc_first_leading_one_us(unsigned short x) { return __stdbit_first_lo((unsigned long long)x, 16u); }
static inline unsigned int stdc_first_leading_one_ui(unsigned int x) { return __stdbit_first_lo((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_leading_one_ul(unsigned long x) { return __stdbit_first_lo((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_leading_one_ull(unsigned long long x) { return __stdbit_first_lo(x, 64u); }

/* ------------------------------------------------------------------ */
/* 7. stdc_first_trailing_zero                                         */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_first_trailing_zero_uc(unsigned char x) { return __stdbit_first_tz((unsigned long long)x, 8u); }
static inline unsigned int stdc_first_trailing_zero_us(unsigned short x) { return __stdbit_first_tz((unsigned long long)x, 16u); }
static inline unsigned int stdc_first_trailing_zero_ui(unsigned int x) { return __stdbit_first_tz((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_trailing_zero_ul(unsigned long x) { return __stdbit_first_tz((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_trailing_zero_ull(unsigned long long x) { return __stdbit_first_tz(x, 64u); }

/* ------------------------------------------------------------------ */
/* 8. stdc_first_trailing_one                                          */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_first_trailing_one_uc(unsigned char x) { return __stdbit_first_to((unsigned long long)x, 8u); }
static inline unsigned int stdc_first_trailing_one_us(unsigned short x) { return __stdbit_first_to((unsigned long long)x, 16u); }
static inline unsigned int stdc_first_trailing_one_ui(unsigned int x) { return __stdbit_first_to((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_trailing_one_ul(unsigned long x) { return __stdbit_first_to((unsigned long long)x, 32u); }
static inline unsigned int stdc_first_trailing_one_ull(unsigned long long x) { return __stdbit_first_to(x, 64u); }

/* ------------------------------------------------------------------ */
/* 9. stdc_count_zeros                                                 */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_count_zeros_uc(unsigned char x) { return 8u - __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_zeros_us(unsigned short x) { return 16u - __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_zeros_ui(unsigned int x) { return 32u - __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_zeros_ul(unsigned long x) { return 32u - __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_zeros_ull(unsigned long long x) { return 64u - __stdbit_pop(x); }

/* ------------------------------------------------------------------ */
/* 10. stdc_count_ones                                                 */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_count_ones_uc(unsigned char x) { return __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_ones_us(unsigned short x) { return __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_ones_ui(unsigned int x) { return __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_ones_ul(unsigned long x) { return __stdbit_pop((unsigned long long)x); }
static inline unsigned int stdc_count_ones_ull(unsigned long long x) { return __stdbit_pop(x); }

/* ------------------------------------------------------------------ */
/* 11. stdc_has_single_bit                                             */
/* ------------------------------------------------------------------ */

static inline bool stdc_has_single_bit_uc(unsigned char x) { return __stdbit_hsb((unsigned long long)x) != 0; }
static inline bool stdc_has_single_bit_us(unsigned short x) { return __stdbit_hsb((unsigned long long)x) != 0; }
static inline bool stdc_has_single_bit_ui(unsigned int x) { return __stdbit_hsb((unsigned long long)x) != 0; }
static inline bool stdc_has_single_bit_ul(unsigned long x) { return __stdbit_hsb((unsigned long long)x) != 0; }
static inline bool stdc_has_single_bit_ull(unsigned long long x) { return __stdbit_hsb(x) != 0; }

/* ------------------------------------------------------------------ */
/* 12. stdc_bit_width                                                  */
/* ------------------------------------------------------------------ */

static inline unsigned int stdc_bit_width_uc(unsigned char x) { return __stdbit_width((unsigned long long)x, 8u); }
static inline unsigned int stdc_bit_width_us(unsigned short x) { return __stdbit_width((unsigned long long)x, 16u); }
static inline unsigned int stdc_bit_width_ui(unsigned int x) { return __stdbit_width((unsigned long long)x, 32u); }
static inline unsigned int stdc_bit_width_ul(unsigned long x) { return __stdbit_width((unsigned long long)x, 32u); }
static inline unsigned int stdc_bit_width_ull(unsigned long long x) { return __stdbit_width(x, 64u); }

/* ------------------------------------------------------------------ */
/* 13. stdc_bit_floor                                                  */
/* ------------------------------------------------------------------ */

static inline unsigned char stdc_bit_floor_uc(unsigned char x) { return (unsigned char)__stdbit_floor((unsigned long long)x, 8u); }
static inline unsigned short stdc_bit_floor_us(unsigned short x) { return (unsigned short)__stdbit_floor((unsigned long long)x, 16u); }
static inline unsigned int stdc_bit_floor_ui(unsigned int x) { return (unsigned int)__stdbit_floor((unsigned long long)x, 32u); }
static inline unsigned long stdc_bit_floor_ul(unsigned long x) { return (unsigned long)__stdbit_floor((unsigned long long)x, 32u); }
static inline unsigned long long stdc_bit_floor_ull(unsigned long long x) { return __stdbit_floor(x, 64u); }

/* ------------------------------------------------------------------ */
/* 14. stdc_bit_ceil                                                   */
/* ------------------------------------------------------------------ */

static inline unsigned char stdc_bit_ceil_uc(unsigned char x) { return (unsigned char)__stdbit_ceil((unsigned long long)x, 8u); }
static inline unsigned short stdc_bit_ceil_us(unsigned short x) { return (unsigned short)__stdbit_ceil((unsigned long long)x, 16u); }
static inline unsigned int stdc_bit_ceil_ui(unsigned int x) { return (unsigned int)__stdbit_ceil((unsigned long long)x, 32u); }
static inline unsigned long stdc_bit_ceil_ul(unsigned long x) { return (unsigned long)__stdbit_ceil((unsigned long long)x, 32u); }
static inline unsigned long long stdc_bit_ceil_ull(unsigned long long x) { return __stdbit_ceil(x, 64u); }

/* ------------------------------------------------------------------ */
/* Type-generic macros (ISO C23 7.18.2)                                */
/* ------------------------------------------------------------------ */

#define stdc_leading_zeros(x) _Generic((x), \
    unsigned char: stdc_leading_zeros_uc, \
    unsigned short: stdc_leading_zeros_us, \
    unsigned int: stdc_leading_zeros_ui, \
    unsigned long: stdc_leading_zeros_ul, \
    unsigned long long: stdc_leading_zeros_ull)(x)

#define stdc_leading_ones(x) _Generic((x), \
    unsigned char: stdc_leading_ones_uc, \
    unsigned short: stdc_leading_ones_us, \
    unsigned int: stdc_leading_ones_ui, \
    unsigned long: stdc_leading_ones_ul, \
    unsigned long long: stdc_leading_ones_ull)(x)

#define stdc_trailing_zeros(x) _Generic((x), \
    unsigned char: stdc_trailing_zeros_uc, \
    unsigned short: stdc_trailing_zeros_us, \
    unsigned int: stdc_trailing_zeros_ui, \
    unsigned long: stdc_trailing_zeros_ul, \
    unsigned long long: stdc_trailing_zeros_ull)(x)

#define stdc_trailing_ones(x) _Generic((x), \
    unsigned char: stdc_trailing_ones_uc, \
    unsigned short: stdc_trailing_ones_us, \
    unsigned int: stdc_trailing_ones_ui, \
    unsigned long: stdc_trailing_ones_ul, \
    unsigned long long: stdc_trailing_ones_ull)(x)

#define stdc_first_leading_zero(x) _Generic((x), \
    unsigned char: stdc_first_leading_zero_uc, \
    unsigned short: stdc_first_leading_zero_us, \
    unsigned int: stdc_first_leading_zero_ui, \
    unsigned long: stdc_first_leading_zero_ul, \
    unsigned long long: stdc_first_leading_zero_ull)(x)

#define stdc_first_leading_one(x) _Generic((x), \
    unsigned char: stdc_first_leading_one_uc, \
    unsigned short: stdc_first_leading_one_us, \
    unsigned int: stdc_first_leading_one_ui, \
    unsigned long: stdc_first_leading_one_ul, \
    unsigned long long: stdc_first_leading_one_ull)(x)

#define stdc_first_trailing_zero(x) _Generic((x), \
    unsigned char: stdc_first_trailing_zero_uc, \
    unsigned short: stdc_first_trailing_zero_us, \
    unsigned int: stdc_first_trailing_zero_ui, \
    unsigned long: stdc_first_trailing_zero_ul, \
    unsigned long long: stdc_first_trailing_zero_ull)(x)

#define stdc_first_trailing_one(x) _Generic((x), \
    unsigned char: stdc_first_trailing_one_uc, \
    unsigned short: stdc_first_trailing_one_us, \
    unsigned int: stdc_first_trailing_one_ui, \
    unsigned long: stdc_first_trailing_one_ul, \
    unsigned long long: stdc_first_trailing_one_ull)(x)

#define stdc_count_zeros(x) _Generic((x), \
    unsigned char: stdc_count_zeros_uc, \
    unsigned short: stdc_count_zeros_us, \
    unsigned int: stdc_count_zeros_ui, \
    unsigned long: stdc_count_zeros_ul, \
    unsigned long long: stdc_count_zeros_ull)(x)

#define stdc_count_ones(x) _Generic((x), \
    unsigned char: stdc_count_ones_uc, \
    unsigned short: stdc_count_ones_us, \
    unsigned int: stdc_count_ones_ui, \
    unsigned long: stdc_count_ones_ul, \
    unsigned long long: stdc_count_ones_ull)(x)

#define stdc_has_single_bit(x) _Generic((x), \
    unsigned char: stdc_has_single_bit_uc, \
    unsigned short: stdc_has_single_bit_us, \
    unsigned int: stdc_has_single_bit_ui, \
    unsigned long: stdc_has_single_bit_ul, \
    unsigned long long: stdc_has_single_bit_ull)(x)

#define stdc_bit_width(x) _Generic((x), \
    unsigned char: stdc_bit_width_uc, \
    unsigned short: stdc_bit_width_us, \
    unsigned int: stdc_bit_width_ui, \
    unsigned long: stdc_bit_width_ul, \
    unsigned long long: stdc_bit_width_ull)(x)

#define stdc_bit_floor(x) _Generic((x), \
    unsigned char: stdc_bit_floor_uc, \
    unsigned short: stdc_bit_floor_us, \
    unsigned int: stdc_bit_floor_ui, \
    unsigned long: stdc_bit_floor_ul, \
    unsigned long long: stdc_bit_floor_ull)(x)

#define stdc_bit_ceil(x) _Generic((x), \
    unsigned char: stdc_bit_ceil_uc, \
    unsigned short: stdc_bit_ceil_us, \
    unsigned int: stdc_bit_ceil_ui, \
    unsigned long: stdc_bit_ceil_ul, \
    unsigned long long: stdc_bit_ceil_ull)(x)

#endif /* MINICC_RT_STDBIT_H */
