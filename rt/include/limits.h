/* MiniOS MiniCC shared runtime - freestanding <limits.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_LIMITS_H
#define MINICC_RT_LIMITS_H

#define __STDC_VERSION_LIMITS_H__ 202311L

#define CHAR_BIT   8
#define SCHAR_MIN  (-128)
#define SCHAR_MAX  127
#define UCHAR_MAX  255

#define CHAR_MIN   SCHAR_MIN
#define CHAR_MAX   SCHAR_MAX

#define SHRT_MIN   (-32767 - 1)
#define SHRT_MAX   32767
#define USHRT_MAX  65535

#define INT_MIN    (-2147483647 - 1)
#define INT_MAX    2147483647
#define UINT_MAX   4294967295u

#define LONG_MIN   (-2147483647L - 1L)
#define LONG_MAX   2147483647L
#define ULONG_MAX  4294967295uL

#define LLONG_MIN  (-9223372036854775807LL - 1LL)
#define LLONG_MAX  9223372036854775807LL
#define ULLONG_MAX 18446744073709551615ULL

/* UTF-8 multibyte encoding: at most four bytes per code point. */
#define MB_LEN_MAX 4

/* ISO C23 bit-precise integer maximum width (6.2.5). */
#define BITINT_MAXWIDTH 256

/* ISO C23 7.10.7: exact bit widths of the standard integer types. */
#define BOOL_WIDTH   1
#define BOOL_MAX     1
#define CHAR_WIDTH   8
#define SCHAR_WIDTH  8
#define UCHAR_WIDTH  8
#define SHRT_WIDTH   16
#define USHRT_WIDTH  16
#define INT_WIDTH    32
#define UINT_WIDTH   32
#define LONG_WIDTH   32
#define ULONG_WIDTH  32
#define LLONG_WIDTH  64
#define ULLONG_WIDTH 64

#endif /* MINICC_RT_LIMITS_H */
