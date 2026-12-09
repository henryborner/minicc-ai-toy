/* MiniOS MiniCC shared runtime - freestanding <stdlib.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_STDLIB_H
#define MINICC_RT_STDLIB_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_STDLIB_H__ 202311L

#include <stddef.h>

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 32767

/* ISO C23 7.24.1: the multibyte encoding is UTF-8. */
#define MB_CUR_MAX ((size_t)4)

/* ISO C 7.22.6: integer division result types. */
typedef struct {
    int quot;
    int rem;
} div_t;

typedef struct {
    long quot;
    long rem;
} ldiv_t;

typedef struct {
    long long quot;
    long long rem;
} lldiv_t;

/* ISO C23 7.24.5: one-time initialization flag. */
typedef int once_flag;
#define ONCE_FLAG_INIT 0

void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);

/* ISO C23 7.24.3.1/7.24.3.2: sized and aligned deallocation. */
void *aligned_alloc(size_t alignment, size_t size);
void free_sized(void *ptr, size_t size);
void free_aligned_sized(void *ptr, size_t alignment, size_t size);

int atoi(const char *s);
long atol(const char *s);
long long atoll(const char *s);
double atof(const char *s);
long strtol(const char *s, char **endptr, int base);
unsigned long strtoul(const char *s, char **endptr, int base);
long long strtoll(const char *s, char **endptr, int base);
unsigned long long strtoull(const char *s, char **endptr, int base);
double strtod(const char *s, char **endptr);
float strtof(const char *s, char **endptr);
long double strtold(const char *s, char **endptr);
int abs(int value);
long labs(long value);
long long llabs(long long value);
div_t div(int numer, int denom);
ldiv_t ldiv(long numer, long denom);
lldiv_t lldiv(long long numer, long long denom);

/* ISO C23 7.24.2.1/7.24.2.2: pseudo-random numbers. */
int rand(void);
void srand(unsigned int seed);

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *));

/* ISO C23 7.24.8: largest power of two dividing the pointer value, or 0. */
size_t memalignment(const void *p);

int atexit(void (*fn)(void));

void exit(int status) __attribute__((noreturn));
void abort(void) __attribute__((noreturn));

/* ISO C23 7.24.4.2/7.24.4.3: quick exit handler stack. */
int at_quick_exit(void (*fn)(void));
void quick_exit(int status) __attribute__((noreturn));
void _Exit(int status) __attribute__((noreturn));

/* ISO C23 7.24.5: run func() exactly once for the given flag. */
void call_once(once_flag *flag, void (*func)(void));

/* ISO C23 7.24.6: environment and host-command hooks.  MiniOS has no
 * environment block and no child shell, so getenv() returns NULL and
 * system(NULL) returns 0 (no command processor). */
char *getenv(const char *name);
int system(const char *cmd);

/* ISO C23 7.24.7: UTF-8 multibyte / wide character conversions. */
int mblen(const char *s, size_t n);
int mbtowc(wchar_t *pwc, const char *s, size_t n);
int wctomb(char *s, wchar_t wc);
size_t mbstowcs(wchar_t *dst, const char *src, size_t n);
size_t wcstombs(char *dst, const wchar_t *src, size_t n);

/* ISO C23 7.26.5: const-preserving bsearch().  A `const void *`/`const T *`
 * table keeps its constness; every other table yields a mutable pointer. */
#ifdef __MINICC__
#define bsearch(key, base, nmemb, size, compar) \
    _Generic((1 ? (base) : (void *)1), \
        const void *: (const void *)bsearch((key), (base), (nmemb), (size), \
                                            (compar)), \
        default: bsearch((key), (base), (nmemb), (size), (compar)))
#endif

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_STDLIB_H */
