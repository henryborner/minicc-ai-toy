/* MiniOS MiniCC shared runtime - freestanding <string.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_STRING_H
#define MINICC_RT_STRING_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_STRING_H__ 202311L

#include <stddef.h>

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

size_t strlen(const char *s);
size_t strnlen(const char *s, size_t maxlen);
char *strcpy(char *dst, const char *src);
char *strncpy(char *dst, const char *src, size_t n);
char *strcat(char *dst, const char *src);
char *strncat(char *dst, const char *src, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);
char *strpbrk(const char *s, const char *accept);
char *strtok(char *s, const char *delim);
size_t strspn(const char *s, const char *accept);
size_t strcspn(const char *s, const char *reject);
char *strdup(const char *s);
char *strndup(const char *s, size_t n);

/* ISO C23 7.26.6 / 7.26.9 / 7.26.4.  The "C" locale has no collation
 * table, so strcoll() is strcmp() and strxfrm() copies the string. */
char *strerror(int errnum);
int strcoll(const char *a, const char *b);
size_t strxfrm(char *dst, const char *src, size_t n);

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);
void *memccpy(void *dst, const void *src, int c, size_t n);
void *memset_explicit(void *dst, int c, size_t n);

/* ISO C23 7.26.5: const-preserving wrappers.  `1 ? (s) : (void *)1` has
 * type `const void *` for a pointer-to-const argument and `void *` for every
 * other (pointer or array) argument, exactly like the C23 specification.
 * The function name inside its own replacement list is not re-expanded
 * (ISO C 6.10.3.4p2), so the call still reaches the real function. */
#ifdef __MINICC__
#define memchr(s, c, n) \
    _Generic((1 ? (s) : (void *)1), \
        const void *: (const void *)memchr((s), (c), (n)), \
        default: (void *)memchr((s), (c), (n)))
#define strchr(s, c) \
    _Generic((1 ? (s) : (void *)1), \
        const void *: (const char *)strchr((s), (c)), \
        default: (char *)strchr((s), (c)))
#define strrchr(s, c) \
    _Generic((1 ? (s) : (void *)1), \
        const void *: (const char *)strrchr((s), (c)), \
        default: (char *)strrchr((s), (c)))
#define strpbrk(s, accept) \
    _Generic((1 ? (s) : (void *)1), \
        const void *: (const char *)strpbrk((s), (accept)), \
        default: (char *)strpbrk((s), (accept)))
#define strstr(haystack, needle) \
    _Generic((1 ? (haystack) : (void *)1), \
        const void *: (const char *)strstr((haystack), (needle)), \
        default: (char *)strstr((haystack), (needle)))
#endif

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_STRING_H */
