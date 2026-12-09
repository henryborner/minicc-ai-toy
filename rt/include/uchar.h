/* MiniOS MiniCC shared runtime - freestanding <uchar.h>
 * 100% original MIT code.
 *
 * ISO C23 7.30: UTF-8 / UTF-16 / UTF-32 conversion functions.  The MiniOS
 * execution multibyte encoding is UTF-8, MAX_CUR_MAX == 4, and the shared
 * mbstate_t also holds a pending UTF-16 surrogate or code point.
 */
#ifndef MINICC_RT_UCHAR_H
#define MINICC_RT_UCHAR_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_UCHAR_H__ 202311L

#include <stddef.h>

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

/* C11 7.28 / C23 <uchar.h>: UTF-8, UTF-16 and UTF-32 character types. */
typedef unsigned char char8_t;
typedef unsigned short char16_t;
typedef unsigned int char32_t;

/* Shared with <wchar.h> so both headers agree on the conversion state. */
#ifndef MINICC_MBSTATE_T_DEFINED
#define MINICC_MBSTATE_T_DEFINED
typedef struct {
    unsigned int __state;  /* pending UTF-16 high surrogate / UTF-8 lead  */
    unsigned int __value;  /* partially accumulated code point            */
} mbstate_t;
#endif

size_t mbrtoc8(char8_t *pc8, const char *s, size_t n, mbstate_t *ps);
size_t c8rtomb(char *pc, char8_t c8, mbstate_t *ps);
size_t mbrtoc16(char16_t *pc16, const char *s, size_t n, mbstate_t *ps);
size_t c16rtomb(char *pc, char16_t c16, mbstate_t *ps);
size_t mbrtoc32(char32_t *pc32, const char *s, size_t n, mbstate_t *ps);
size_t c32rtomb(char *pc, char32_t c32, mbstate_t *ps);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_UCHAR_H */
