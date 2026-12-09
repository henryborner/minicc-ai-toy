/* MiniOS MiniCC shared runtime - freestanding <wchar.h> (ISO C23 7.31).
 * 100% original MIT code.
 *
 * MiniCC uses a 4-byte signed UTF-32 wchar_t (see <stddef.h>) and supports
 * L"..." / L'x' literals in the lexer.  The wide string/memory functions are
 * implemented in rt_libc.c and exported from the shared runtime blob.
 */
#ifndef MINICC_RT_WCHAR_H
#define MINICC_RT_WCHAR_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_WCHAR_H__ 202311L

#include <stddef.h>

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

#ifndef __MINICC_WINT_T_DEFINED
#define __MINICC_WINT_T_DEFINED
typedef unsigned int wint_t;
#endif

#ifndef WEOF
#define WEOF ((wint_t)-1)
#endif

#ifndef WCHAR_MIN
#define WCHAR_MIN (-2147483647 - 1)
#endif
#ifndef WCHAR_MAX
#define WCHAR_MAX 2147483647
#endif

/* Shared with <uchar.h> so both headers agree on the conversion state. */
#ifndef MINICC_MBSTATE_T_DEFINED
#define MINICC_MBSTATE_T_DEFINED
typedef struct {
    unsigned int __state;
    unsigned int __value;
} mbstate_t;
#endif

size_t wcslen(const wchar_t *s);
wchar_t *wcscpy(wchar_t *dst, const wchar_t *src);
wchar_t *wcsncpy(wchar_t *dst, const wchar_t *src, size_t n);
wchar_t *wcscat(wchar_t *dst, const wchar_t *src);
wchar_t *wcsncat(wchar_t *dst, const wchar_t *src, size_t n);
int wcscmp(const wchar_t *a, const wchar_t *b);
int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n);
wchar_t *wcschr(const wchar_t *s, wchar_t c);
wchar_t *wcsrchr(const wchar_t *s, wchar_t c);
wchar_t *wcsstr(const wchar_t *haystack, const wchar_t *needle);
wchar_t *wcspbrk(const wchar_t *s, const wchar_t *accept);
size_t wcsspn(const wchar_t *s, const wchar_t *accept);
size_t wcscspn(const wchar_t *s, const wchar_t *reject);

wchar_t *wmemcpy(wchar_t *dst, const wchar_t *src, size_t n);
wchar_t *wmemmove(wchar_t *dst, const wchar_t *src, size_t n);
wchar_t *wmemset(wchar_t *dst, wchar_t c, size_t n);
int wmemcmp(const wchar_t *a, const wchar_t *b, size_t n);
wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_WCHAR_H */
