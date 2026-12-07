/* MiniOS MiniCC shared runtime - string, memory, ctype, conversion, sort.
 * 100% original MIT code.
 */
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <signal.h>
#include <inttypes.h>
#include <locale.h>
#include <wctype.h>
#include <uchar.h>
#include <wchar.h>

#include "rt_syscall.h"

void rt_fini(void);

/* ------------------------------------------------------------------------- */
/* string / memory                                                           */
/* ------------------------------------------------------------------------- */

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

size_t strnlen(const char *s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n])
        n++;
    return n;
}

char *strcpy(char *dst, const char *src) {
    char *d = dst;
    while ((*d++ = *src++) != 0)
        ;
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    while (i < n && src[i]) {
        dst[i] = src[i];
        i++;
    }
    while (i < n)
        dst[i++] = 0;
    return dst;
}

char *strcat(char *dst, const char *src) {
    char *d = dst + strlen(dst);
    while ((*d++ = *src++) != 0)
        ;
    return dst;
}

char *strncat(char *dst, const char *src, size_t n) {
    char *d = dst + strlen(dst);
    size_t i = 0;
    while (i < n && src[i]) {
        d[i] = src[i];
        i++;
    }
    d[i] = 0;
    return dst;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (n == 0)
        return 0;
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;
    for (;;) {
        if (*s == ch)
            return (char *)s;
        if (!*s)
            return NULL;
        s++;
    }
}

char *strrchr(const char *s, int c) {
    char ch = (char)c;
    const char *last = NULL;
    for (;;) {
        if (*s == ch)
            last = s;
        if (!*s)
            break;
        s++;
    }
    return (char *)last;
}

char *strstr(const char *haystack, const char *needle) {
    if (!*needle)
        return (char *)haystack;
    for (; *haystack; haystack++) {
        const char *h = haystack;
        const char *n = needle;
        while (*h && *n && *h == *n) {
            h++;
            n++;
        }
        if (!*n)
            return (char *)haystack;
    }
    return NULL;
}

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0)
        return dst;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    while (n--)
        *d++ = (unsigned char)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (n--) {
        if (*pa != *pb)
            return (int)*pa - (int)*pb;
        pa++;
        pb++;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char want = (unsigned char)c;
    while (n--) {
        if (*p == want)
            return (void *)p;
        p++;
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* C23 <string.h> additions (M11a)                                           */
/* ------------------------------------------------------------------------- */

char *strpbrk(const char *s, const char *accept) {
    for (; *s; s++) {
        if (strchr(accept, (unsigned char)*s))
            return (char *)s;
    }
    return NULL;
}

size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    while (s[n] && strchr(accept, (unsigned char)s[n]))
        n++;
    return n;
}

size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    while (s[n] && !strchr(reject, (unsigned char)s[n]))
        n++;
    return n;
}

static char *rt_strtok_next;

char *strtok(char *s, const char *delim) {
    if (!s)
        s = rt_strtok_next;
    if (!s)
        return NULL;

    while (*s && strchr(delim, (unsigned char)*s))
        s++;
    if (!*s) {
        rt_strtok_next = s;
        return NULL;
    }

    char *start = s;
    while (*s && !strchr(delim, (unsigned char)*s))
        s++;
    if (*s) {
        *s = 0;
        rt_strtok_next = s + 1;
    } else {
        rt_strtok_next = s;
    }
    return start;
}

char *strdup(const char *s) {
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

char *strndup(const char *s, size_t n) {
    if (!s)
        return NULL;
    size_t len = strnlen(s, n);
    char *d = (char *)malloc(len + 1);
    if (d) {
        memcpy(d, s, len);
        d[len] = 0;
    }
    return d;
}

void *memccpy(void *dst, const void *src, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    unsigned char stop = (unsigned char)c;

    while (n--) {
        *d = *s;
        if (*s == stop)
            return d + 1;
        d++;
        s++;
    }
    return NULL;
}

void *memset_explicit(void *dst, int c, size_t n) {
    volatile unsigned char *d = (volatile unsigned char *)dst;
    while (n--)
        *d++ = (unsigned char)c;
    return dst;
}

/* ISO C23 7.26.4/7.26.6/7.26.9: the "C" locale has no collation table, so
 * strcoll() is strcmp() and strxfrm() copies the string unchanged. */
int strcoll(const char *a, const char *b) {
    return strcmp(a, b);
}

size_t strxfrm(char *dst, const char *src, size_t n) {
    size_t len = strlen(src);
    if (n != 0 && dst) {
        size_t copy = (len < n - 1) ? len : n - 1;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}

char *strerror(int errnum) {
    switch (errnum) {
    case 0:      return "No error";
    case EPERM:  return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case ESRCH:  return "No such process";
    case EINTR:  return "Interrupted function call";
    case EIO:    return "Input/output error";
    case ENXIO:  return "No such device or address";
    case E2BIG:  return "Argument list too long";
    case ENOEXEC: return "Exec format error";
    case EBADF:  return "Bad file descriptor";
    case ECHILD: return "No child processes";
    case EAGAIN: return "Resource temporarily unavailable";
    case ENOMEM: return "Not enough space";
    case EACCES: return "Permission denied";
    case EFAULT: return "Bad address";
    case EBUSY:  return "Device or resource busy";
    case EEXIST: return "File exists";
    case EXDEV:  return "Improper link";
    case ENODEV: return "No such device";
    case ENOTDIR: return "Not a directory";
    case EISDIR: return "Is a directory";
    case EINVAL: return "Invalid argument";
    case ENFILE: return "Too many open files in system";
    case EMFILE: return "Too many open files";
    case ENOSPC: return "No space left on device";
    case ESPIPE: return "Illegal seek";
    case EROFS:  return "Read-only file system";
    case EMLINK: return "Too many links";
    case EPIPE:  return "Broken pipe";
    case EDOM:   return "Domain error";
    case ERANGE: return "Result too large";
    case ENOSYS: return "Function not implemented";
    case EILSEQ: return "Illegal byte sequence";
    default:     return "Unknown error";
    }
}

/* ------------------------------------------------------------------------- */
/* ctype                                                                     */
/* ------------------------------------------------------------------------- */

static int rt_is_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
           c == '\v';
}

int isspace(int c) { return rt_is_space(c); }
int isblank(int c) { return c == ' ' || c == '\t'; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isxdigit(int c) {
    return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
int isprint(int c) { return c >= 0x20 && c <= 0x7E; }
int isgraph(int c) { return c > 0x20 && c <= 0x7E; }
int iscntrl(int c) { return (c >= 0 && c < 0x20) || c == 0x7F; }
int ispunct(int c) {
    return isgraph(c) && !isalnum(c);
}
int toupper(int c) {
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 'A';
    return c;
}
int tolower(int c) {
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 'a';
    return c;
}

/* ------------------------------------------------------------------------- */
/* numeric conversion                                                        */
/* ------------------------------------------------------------------------- */

static int rt_digit_value(int c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 10;
    return -1;
}

long strtol(const char *s, char **endptr, int base) {
    const char *start = s;
    int neg = 0;
    int overflow = 0;
    unsigned long acc = 0;
    unsigned long limit;
    unsigned long cutoff;
    unsigned long cutlim;
    int any = 0;

    while (rt_is_space((unsigned char)*s))
        s++;
    if (*s == '-' || *s == '+') {
        neg = (*s == '-');
        s++;
    }

    if (base == 0) {
        if (s[0] == '0') {
            if ((s[1] == 'x' || s[1] == 'X') &&
                rt_digit_value((unsigned char)s[2]) >= 0 &&
                rt_digit_value((unsigned char)s[2]) < 16) {
                base = 16;
                s += 2;
            } else if ((s[1] == 'b' || s[1] == 'B') &&
                       (s[2] == '0' || s[2] == '1')) {
                /* ISO C23 7.24.1.7: optional binary prefix. */
                base = 2;
                s += 2;
            } else {
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
               rt_digit_value((unsigned char)s[2]) >= 0 &&
               rt_digit_value((unsigned char)s[2]) < 16) {
        s += 2;
    } else if (base == 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B') &&
               (s[2] == '0' || s[2] == '1')) {
        s += 2;
    }

    if (base < 2 || base > 36) {
        errno = EINVAL;
        if (endptr)
            *endptr = (char *)start;
        return 0;
    }

    /* Signed magnitude limit: LONG_MAX, or LONG_MAX + 1 when negative so
     * that LONG_MIN itself is representable without signed negation. */
    limit = neg ? (unsigned long)LONG_MAX + 1u : (unsigned long)LONG_MAX;
    cutoff = limit / (unsigned long)base;
    cutlim = limit % (unsigned long)base;

    for (;;) {
        int d = rt_digit_value((unsigned char)*s);
        if (d < 0 || d >= base)
            break;
        any = 1;
        if (acc > cutoff || (acc == cutoff && (unsigned long)d > cutlim)) {
            overflow = 1;
        } else {
            acc = acc * (unsigned long)base + (unsigned long)d;
        }
        s++;
    }

    if (endptr)
        *endptr = (char *)(any ? s : start);
    if (overflow) {
        errno = ERANGE;
        return neg ? LONG_MIN : LONG_MAX;
    }
    if (neg)
        return (long)(0u - acc);
    return (long)acc;
}

unsigned long strtoul(const char *s, char **endptr, int base) {
    const char *start = s;
    int neg = 0;
    int overflow = 0;
    unsigned long acc = 0;
    unsigned long cutoff;
    unsigned long cutlim;
    int any = 0;

    while (rt_is_space((unsigned char)*s))
        s++;
    if (*s == '-' || *s == '+') {
        neg = (*s == '-');
        s++;
    }

    if (base == 0) {
        if (s[0] == '0') {
            if ((s[1] == 'x' || s[1] == 'X') &&
                rt_digit_value((unsigned char)s[2]) >= 0 &&
                rt_digit_value((unsigned char)s[2]) < 16) {
                base = 16;
                s += 2;
            } else if ((s[1] == 'b' || s[1] == 'B') &&
                       (s[2] == '0' || s[2] == '1')) {
                /* ISO C23 7.24.1.7: optional binary prefix. */
                base = 2;
                s += 2;
            } else {
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
               rt_digit_value((unsigned char)s[2]) >= 0 &&
               rt_digit_value((unsigned char)s[2]) < 16) {
        s += 2;
    } else if (base == 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B') &&
               (s[2] == '0' || s[2] == '1')) {
        s += 2;
    }

    if (base < 2 || base > 36) {
        errno = EINVAL;
        if (endptr)
            *endptr = (char *)start;
        return 0;
    }

    cutoff = ULONG_MAX / (unsigned long)base;
    cutlim = ULONG_MAX % (unsigned long)base;

    for (;;) {
        int d = rt_digit_value((unsigned char)*s);
        if (d < 0 || d >= base)
            break;
        any = 1;
        if (acc > cutoff || (acc == cutoff && (unsigned long)d > cutlim)) {
            overflow = 1;
        } else {
            acc = acc * (unsigned long)base + (unsigned long)d;
        }
        s++;
    }

    if (endptr)
        *endptr = (char *)(any ? s : start);
    if (overflow) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    if (neg)
        return 0u - acc;
    return acc;
}

int atoi(const char *s) {
    return (int)strtol(s, NULL, 10);
}

long atol(const char *s) {
    return strtol(s, NULL, 10);
}

long long atoll(const char *s) {
    return strtoll(s, NULL, 10);
}

double atof(const char *s) {
    return strtod(s, NULL);
}

long double strtold(const char *s, char **endptr) {
    return (long double)strtod(s, endptr);
}

/* ISO C23 7.24.2.1/7.24.2.2: the portable sample LCG, seeded with 1. */
static unsigned long rt_rand_next = 1u;

int rand(void) {
    rt_rand_next = rt_rand_next * 1103515245u + 12345u;
    return (int)((rt_rand_next >> 16) & 0x7FFFu);
}

void srand(unsigned int seed) {
    rt_rand_next = seed;
}

int abs(int value) {
    return value < 0 ? -value : value;
}

long labs(long value) {
    return value < 0 ? -value : value;
}

/* ------------------------------------------------------------------------- */
/* C23 <stdlib.h> conversions (M11a)                                         */
/* ------------------------------------------------------------------------- */

static int rt_digit_in(int c, int base) {
    int d = rt_digit_value(c);
    return (d >= 0 && d < base) ? d : -1;
}

static unsigned long long rt_strtou_core(const char *s, char **endptr,
                                         int base, int *negative,
                                         int *overflow) {
    const char *start = s;
    int neg = 0;
    int ovf = 0;
    int any = 0;
    unsigned long long acc = 0;

    while (rt_is_space((unsigned char)*s))
        s++;
    if (*s == '-' || *s == '+') {
        neg = (*s == '-');
        s++;
    }

    /* ISO C23 7.24.1.7: base 0 also accepts a 0b/0B binary prefix, and an
     * explicit base 2/16 accepts its optional prefix.  A prefix without a
     * following digit is not consumed (the "0" stays a valid octal digit). */
    if (base == 0) {
        if (s[0] == '0') {
            if ((s[1] == 'x' || s[1] == 'X') &&
                rt_digit_in((unsigned char)s[2], 16) >= 0) {
                base = 16;
                s += 2;
            } else if ((s[1] == 'b' || s[1] == 'B') &&
                       rt_digit_in((unsigned char)s[2], 2) >= 0) {
                base = 2;
                s += 2;
            } else {
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
            rt_digit_in((unsigned char)s[2], 16) >= 0)
            s += 2;
    } else if (base == 2) {
        if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B') &&
            rt_digit_in((unsigned char)s[2], 2) >= 0)
            s += 2;
    }

    if (base < 2 || base > 36) {
        errno = EINVAL;
        if (endptr)
            *endptr = (char *)start;
        if (negative)
            *negative = 0;
        if (overflow)
            *overflow = 0;
        return 0;
    }

    for (;;) {
        int d = rt_digit_in((unsigned char)*s, base);
        unsigned long long ud;
        if (d < 0)
            break;
        any = 1;
        ud = (unsigned long long)d;
        if (acc > (ULLONG_MAX - ud) / (unsigned long long)base)
            ovf = 1;
        else
            acc = acc * (unsigned long long)base + ud;
        s++;
    }

    if (endptr)
        *endptr = (char *)(any ? s : start);
    if (negative)
        *negative = neg;
    if (overflow)
        *overflow = ovf;
    return acc;
}

long long strtoll(const char *s, char **endptr, int base) {
    int neg = 0;
    int ovf = 0;
    unsigned long long u;

    if (!s) {
        if (endptr)
            *endptr = (char *)s;
        return 0;
    }
    u = rt_strtou_core(s, endptr, base, &neg, &ovf);
    if (ovf || u > (unsigned long long)LLONG_MAX + (neg ? 1ULL : 0ULL)) {
        errno = ERANGE;
        return neg ? LLONG_MIN : LLONG_MAX;
    }
    return neg ? (long long)(0ULL - u) : (long long)u;
}

unsigned long long strtoull(const char *s, char **endptr, int base) {
    int neg = 0;
    int ovf = 0;
    unsigned long long u;

    if (!s) {
        if (endptr)
            *endptr = (char *)s;
        return 0;
    }
    u = rt_strtou_core(s, endptr, base, &neg, &ovf);
    if (ovf) {
        errno = ERANGE;
        return ULLONG_MAX;
    }
    return neg ? 0ULL - u : u;
}

double __rt_pow2i(int e) {
    double r = 1.0;
    double base;
    int n;

    if (e == 0)
        return 1.0;
    base = (e < 0) ? 0.5 : 2.0;
    n = (e < 0) ? -e : e;
    while (n) {
        if (n & 1)
            r *= base;
        base *= base;
        n >>= 1;
    }
    return r;
}

/* Exact decimal scaling for exponents in [-22, 22]; larger exponents are
 * applied in 1e22 steps so ordinary values never lose an exact tie. */
double __rt_scale10(double v, int e) {
    static const double pow10[23] = {
        1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10,
        1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21,
        1e22
    };

    if (e > 100000)
        e = 100000;
    if (e < -100000)
        e = -100000;
    while (e > 22) {
        v *= 1e22;
        e -= 22;
    }
    while (e < -22) {
        v /= 1e22;
        e += 22;
    }
    if (e >= 0)
        v *= pow10[e];
    else
        v /= pow10[-e];
    return v;
}

static double rt_inf_value(void) {
    union {
        uint64_t u;
        double d;
    } bits;
    bits.u = 0x7FF0000000000000ULL;
    return bits.d;
}

static double rt_nan_value(void) {
    union {
        uint64_t u;
        double d;
    } bits;
    bits.u = 0x7FF8000000000000ULL;
    return bits.d;
}

static int rt_ci_word(const char *s, const char *word) {
    while (*word) {
        int a = (unsigned char)*s++;
        int b = (unsigned char)*word++;
        if (a >= 'A' && a <= 'Z')
            a = a - 'A' + 'a';
        if (a != b)
            return 0;
    }
    return 1;
}

double strtod(const char *s, char **endptr) {
    const char *start = s;
    const char *p;
    int neg = 0;

    if (!s) {
        if (endptr)
            *endptr = (char *)s;
        return 0.0;
    }

    while (rt_is_space((unsigned char)*s))
        s++;
    p = s;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }

    if (rt_ci_word(p, "inf")) {
        p += 3;
        if (rt_ci_word(p, "inity"))
            p += 5;
        if (endptr)
            *endptr = (char *)p;
        return neg ? -rt_inf_value() : rt_inf_value();
    }
    if (rt_ci_word(p, "nan")) {
        p += 3;
        if (*p == '(') {
            const char *q = p + 1;
            while (*q && *q != ')')
                q++;
            if (*q == ')')
                p = q + 1;
        }
        if (endptr)
            *endptr = (char *)p;
        return neg ? -rt_nan_value() : rt_nan_value();
    }

    /* C99 hexadecimal floating constant: 0x<hex>[.<hex>][p<exp>]. */
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        const char *q = p + 2;
        double m = 0.0;
        int exp2 = 0;
        int any = 0;
        int d;

        while ((d = rt_digit_in((unsigned char)*q, 16)) >= 0) {
            m = m * 16.0 + (double)d;
            any = 1;
            q++;
        }
        if (*q == '.') {
            q++;
            while ((d = rt_digit_in((unsigned char)*q, 16)) >= 0) {
                m = m * 16.0 + (double)d;
                exp2 -= 4;
                any = 1;
                q++;
            }
        }
        if (any) {
            if (*q == 'p' || *q == 'P') {
                const char *r = q + 1;
                int esign = 1;
                int pexp = 0;
                int edig = 0;
                if (*r == '+' || *r == '-') {
                    esign = (*r == '-') ? -1 : 1;
                    r++;
                }
                while ((d = rt_digit_in((unsigned char)*r, 10)) >= 0) {
                    if (pexp < 100000)
                        pexp = pexp * 10 + d;
                    edig = 1;
                    r++;
                }
                if (edig) {
                    exp2 += esign * pexp;
                    q = r;
                }
            }
            m = m * __rt_pow2i(exp2);
            if (endptr)
                *endptr = (char *)q;
            return neg ? -m : m;
        }
        /* "0x" without a hexadecimal digit is not a hex float; the leading
         * "0" is still a valid decimal subject sequence. */
    }

    {
        const char *q = p;
        unsigned long long mant = 0;
        int ndig = 0;
        int exp10 = 0;
        int any = 0;
        int d;

        while ((d = rt_digit_in((unsigned char)*q, 10)) >= 0) {
            /* Leading zeros are not significant and must not consume the
             * 19-digit mantissa budget.  Once a non-zero digit is seen,
             * every following digit is significant. */
            if (!(mant == 0 && d == 0)) {
                if (ndig < 19) {
                    mant = mant * 10ULL + (unsigned long long)d;
                    ndig++;
                } else {
                    exp10++;
                }
            }
            any = 1;
            q++;
        }
        if (*q == '.') {
            q++;
            while ((d = rt_digit_in((unsigned char)*q, 10)) >= 0) {
                if (mant == 0 && d == 0) {
                    /* Leading fractional zero: not significant, but it
                     * still shifts the decimal exponent. */
                    exp10--;
                } else if (ndig < 19) {
                    mant = mant * 10ULL + (unsigned long long)d;
                    ndig++;
                    exp10--;
                }
                any = 1;
                q++;
            }
        }
        if (!any) {
            if (endptr)
                *endptr = (char *)start;
            return 0.0;
        }
        if (*q == 'e' || *q == 'E') {
            const char *r = q + 1;
            int eneg = 0;
            int e10 = 0;
            int edig = 0;
            if (*r == '+' || *r == '-') {
                eneg = (*r == '-');
                r++;
            }
            while ((d = rt_digit_in((unsigned char)*r, 10)) >= 0) {
                if (e10 < 100000)
                    e10 = e10 * 10 + d;
                edig = 1;
                r++;
            }
            if (edig) {
                exp10 += eneg ? -e10 : e10;
                q = r;
            }
        }
        {
            double v = __rt_scale10((double)mant, exp10);
            if (endptr)
                *endptr = (char *)q;
            if (mant != 0) {
                double a = (v < 0.0) ? -v : v;
                /* Overflow to infinity or underflow to zero: report ERANGE. */
                if (a > 1.7976931348623157e308 || a == 0.0)
                    errno = ERANGE;
            }
            return neg ? -v : v;
        }
    }
}

float strtof(const char *s, char **endptr) {
    return (float)strtod(s, endptr);
}

long long llabs(long long value) {
    if (value < 0)
        return (long long)(0ULL - (unsigned long long)value);
    return value;
}

/* div()/ldiv()/lldiv() return aggregates.  The i386 SysV ABI has the callee
 * pop the hidden return-slot pointer (clang emits `ret $4`), while MiniCC's
 * caller-cleans convention expects a plain `ret`.  These three entry points
 * are therefore written in assembly so that MiniCC-generated programs can
 * call them: [ebp+8] holds the hidden result pointer, the declared arguments
 * follow at [ebp+12].. (cdecl, right-to-left).  The result pointer is also
 * returned in EAX like every other i386 ABI. */
#if defined(__i386__) && !defined(__MINICC__)
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl div\n"
    ".type div, @function\n"
    "div:\n"
    "    pushl %ebp\n"
    "    movl %esp, %ebp\n"
    "    movl 8(%ebp), %ecx\n"
    "    movl 12(%ebp), %eax\n"
    "    cltd\n"
    "    idivl 16(%ebp)\n"
    "    movl %eax, (%ecx)\n"
    "    movl %edx, 4(%ecx)\n"
    "    movl %ecx, %eax\n"
    "    popl %ebp\n"
    "    ret\n"
    ".size div, .-div\n"
    "\n"
    ".p2align 4\n"
    ".globl ldiv\n"
    ".type ldiv, @function\n"
    "ldiv:\n"
    "    pushl %ebp\n"
    "    movl %esp, %ebp\n"
    "    movl 8(%ebp), %ecx\n"
    "    movl 12(%ebp), %eax\n"
    "    cltd\n"
    "    idivl 16(%ebp)\n"
    "    movl %eax, (%ecx)\n"
    "    movl %edx, 4(%ecx)\n"
    "    movl %ecx, %eax\n"
    "    popl %ebp\n"
    "    ret\n"
    ".size ldiv, .-ldiv\n"
    "\n"
    ".p2align 4\n"
    ".globl lldiv\n"
    ".type lldiv, @function\n"
    "lldiv:\n"
    "    pushl %ebp\n"
    "    movl %esp, %ebp\n"
    "    subl $8, %esp\n"
    "    leal -8(%ebp), %eax\n"
    "    pushl %eax\n"
    "    pushl 24(%ebp)\n"
    "    pushl 20(%ebp)\n"
    "    pushl 16(%ebp)\n"
    "    pushl 12(%ebp)\n"
    "    call __divmoddi4\n"
    "    addl $20, %esp\n"
    "    movl 8(%ebp), %ecx\n"
    "    movl %eax, (%ecx)\n"
    "    movl %edx, 4(%ecx)\n"
    "    movl -8(%ebp), %eax\n"
    "    movl -4(%ebp), %edx\n"
    "    movl %eax, 8(%ecx)\n"
    "    movl %edx, 12(%ecx)\n"
    "    movl %ecx, %eax\n"
    "    leave\n"
    "    ret\n"
    ".size lldiv, .-lldiv\n"
);
#else
/* Non-i386 build of this runtime (host tooling only): plain ISO C. */
div_t div(int numer, int denom) {
    div_t r;
    r.quot = numer / denom;
    r.rem = numer % denom;
    return r;
}

ldiv_t ldiv(long numer, long denom) {
    ldiv_t r;
    r.quot = numer / denom;
    r.rem = numer % denom;
    return r;
}

lldiv_t lldiv(long long numer, long long denom) {
    lldiv_t r;
    r.quot = numer / denom;
    r.rem = numer % denom;
    return r;
}
#endif

/* ------------------------------------------------------------------------- */
/* <inttypes.h> integer wide functions (ISO C23 7.8)                         */
/*                                                                           */
/* intmax_t is 64-bit on MiniCC, so imaxdiv() returns the same 16-byte       */
/* aggregate as lldiv() and needs the identical caller-cleanup cdecl shim:   */
/* [ebp+8] is the hidden result pointer and the callee must not pop it.      */
/* ------------------------------------------------------------------------- */

#if defined(__i386__) && !defined(__MINICC__)
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl imaxdiv\n"
    ".type imaxdiv, @function\n"
    "imaxdiv:\n"
    "    pushl %ebp\n"
    "    movl %esp, %ebp\n"
    "    subl $8, %esp\n"
    "    leal -8(%ebp), %eax\n"
    "    pushl %eax\n"
    "    pushl 24(%ebp)\n"
    "    pushl 20(%ebp)\n"
    "    pushl 16(%ebp)\n"
    "    pushl 12(%ebp)\n"
    "    call __divmoddi4\n"
    "    addl $20, %esp\n"
    "    movl 8(%ebp), %ecx\n"
    "    movl %eax, (%ecx)\n"
    "    movl %edx, 4(%ecx)\n"
    "    movl -8(%ebp), %eax\n"
    "    movl -4(%ebp), %edx\n"
    "    movl %eax, 8(%ecx)\n"
    "    movl %edx, 12(%ecx)\n"
    "    movl %ecx, %eax\n"
    "    leave\n"
    "    ret\n"
    ".size imaxdiv, .-imaxdiv\n"
);
#else
imaxdiv_t imaxdiv(intmax_t numer, intmax_t denom) {
    imaxdiv_t r;
    r.quot = numer / denom;
    r.rem = numer % denom;
    return r;
}
#endif

intmax_t imaxabs(intmax_t j) {
    if (j < 0)
        return (intmax_t)(0ULL - (unsigned long long)j);
    return j;
}

intmax_t strtoimax(const char *nptr, char **endptr, int base) {
    return (intmax_t)strtoll(nptr, endptr, base);
}

uintmax_t strtoumax(const char *nptr, char **endptr, int base) {
    return (uintmax_t)strtoull(nptr, endptr, base);
}

/* ------------------------------------------------------------------------- */
/* <locale.h> - the single standard "C" locale (ISO C23 7.11)                */
/* ------------------------------------------------------------------------- */

static struct lconv rt_c_locale = {
    /* decimal_point, thousands_sep, grouping, mon_decimal_point,           */
    /* mon_thousands_sep, mon_grouping, positive_sign, negative_sign,       */
    /* currency_symbol                                                     */
    ".", "", "", "", "", "", "", "", "",
    /* frac_digits, p_cs_precedes, n_cs_precedes, p_sep_by_space,           */
    /* n_sep_by_space, p_sign_posn, n_sign_posn                            */
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
    /* int_curr_symbol */
    "",
    /* int_frac_digits, int_p_cs_precedes, int_n_cs_precedes,              */
    /* int_p_sep_by_space, int_n_sep_by_space, int_p_sign_posn,            */
    /* int_n_sign_posn                                                     */
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX
};

char *setlocale(int category, const char *locale) {
    if (category < LC_ALL || category > LC_TIME)
        return NULL;
    if (locale == NULL || locale[0] == '\0')
        return "C";
    if (locale[0] == 'C' && locale[1] == '\0')
        return "C";
    return NULL;
}

struct lconv *localeconv(void) {
    return &rt_c_locale;
}

/* ------------------------------------------------------------------------- */
/* <wctype.h> - wide classification for the "C" locale (ISO C23 7.32)        */
/* ------------------------------------------------------------------------- */

#define RT_WCT_ALNUM  0x0001u
#define RT_WCT_ALPHA  0x0002u
#define RT_WCT_BLANK  0x0004u
#define RT_WCT_CNTRL  0x0008u
#define RT_WCT_DIGIT  0x0010u
#define RT_WCT_GRAPH  0x0020u
#define RT_WCT_LOWER  0x0040u
#define RT_WCT_PRINT  0x0080u
#define RT_WCT_PUNCT  0x0100u
#define RT_WCT_SPACE  0x0200u
#define RT_WCT_UPPER  0x0400u
#define RT_WCT_XDIGIT 0x0800u

static int rt_wct_test(wint_t wc, unsigned int bit) {
    int upper;
    int lower;
    int digit;

    if (wc >= 128u)
        return 0;
    upper = (wc >= 'A' && wc <= 'Z');
    lower = (wc >= 'a' && wc <= 'z');
    digit = (wc >= '0' && wc <= '9');
    switch (bit) {
    case RT_WCT_ALNUM:
        return upper || lower || digit;
    case RT_WCT_ALPHA:
        return upper || lower;
    case RT_WCT_BLANK:
        return wc == ' ' || wc == '\t';
    case RT_WCT_CNTRL:
        return wc < 0x20u || wc == 0x7Fu;
    case RT_WCT_DIGIT:
        return digit;
    case RT_WCT_GRAPH:
        return wc > 0x20u && wc < 0x7Fu;
    case RT_WCT_LOWER:
        return lower;
    case RT_WCT_PRINT:
        return wc >= 0x20u && wc < 0x7Fu;
    case RT_WCT_PUNCT:
        return wc > 0x20u && wc < 0x7Fu && !upper && !lower && !digit;
    case RT_WCT_SPACE:
        return wc == ' ' || wc == '\t' || wc == '\n' || wc == '\v' ||
               wc == '\f' || wc == '\r';
    case RT_WCT_UPPER:
        return upper;
    case RT_WCT_XDIGIT:
        return digit || (wc >= 'a' && wc <= 'f') || (wc >= 'A' && wc <= 'F');
    default:
        return 0;
    }
}

int iswalnum(wint_t wc) { return rt_wct_test(wc, RT_WCT_ALNUM); }
int iswalpha(wint_t wc) { return rt_wct_test(wc, RT_WCT_ALPHA); }
int iswblank(wint_t wc) { return rt_wct_test(wc, RT_WCT_BLANK); }
int iswcntrl(wint_t wc) { return rt_wct_test(wc, RT_WCT_CNTRL); }
int iswdigit(wint_t wc) { return rt_wct_test(wc, RT_WCT_DIGIT); }
int iswgraph(wint_t wc) { return rt_wct_test(wc, RT_WCT_GRAPH); }
int iswlower(wint_t wc) { return rt_wct_test(wc, RT_WCT_LOWER); }
int iswprint(wint_t wc) { return rt_wct_test(wc, RT_WCT_PRINT); }
int iswpunct(wint_t wc) { return rt_wct_test(wc, RT_WCT_PUNCT); }
int iswspace(wint_t wc) { return rt_wct_test(wc, RT_WCT_SPACE); }
int iswupper(wint_t wc) { return rt_wct_test(wc, RT_WCT_UPPER); }
int iswxdigit(wint_t wc) { return rt_wct_test(wc, RT_WCT_XDIGIT); }

wctype_t wctype(const char *name) {
    static const struct {
        const char *name;
        unsigned int bit;
    } table[] = {
        { "alnum",  RT_WCT_ALNUM },  { "alpha",  RT_WCT_ALPHA },
        { "blank",  RT_WCT_BLANK },  { "cntrl",  RT_WCT_CNTRL },
        { "digit",  RT_WCT_DIGIT },  { "graph",  RT_WCT_GRAPH },
        { "lower",  RT_WCT_LOWER },  { "print",  RT_WCT_PRINT },
        { "punct",  RT_WCT_PUNCT },  { "space",  RT_WCT_SPACE },
        { "upper",  RT_WCT_UPPER },  { "xdigit", RT_WCT_XDIGIT }
    };
    unsigned int i;

    if (!name)
        return 0;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (strcmp(table[i].name, name) == 0)
            return (wctype_t)table[i].bit;
    }
    return 0;
}

int iswctype(wint_t wc, wctype_t desc) {
    return rt_wct_test(wc, (unsigned int)desc);
}

wint_t towlower(wint_t wc) {
    if (wc >= 'A' && wc <= 'Z')
        return (wint_t)(wc + ('a' - 'A'));
    return wc;
}

wint_t towupper(wint_t wc) {
    if (wc >= 'a' && wc <= 'z')
        return (wint_t)(wc - ('a' - 'A'));
    return wc;
}

wctrans_t wctrans(const char *name) {
    if (!name)
        return 0;
    if (strcmp(name, "tolower") == 0)
        return 1u;
    if (strcmp(name, "toupper") == 0)
        return 2u;
    return 0;
}

wint_t towctrans(wint_t wc, wctrans_t desc) {
    if (desc == 1u)
        return towlower(wc);
    if (desc == 2u)
        return towupper(wc);
    return wc;
}

void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *)) {
    const unsigned char *b = (const unsigned char *)base;
    size_t lo = 0;
    size_t hi = nmemb;

    if (!base || !compar || size == 0)
        return NULL;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const void *elem = b + mid * size;
        int cmp = compar(key, elem);
        if (cmp < 0)
            hi = mid;
        else if (cmp > 0)
            lo = mid + 1;
        else
            return (void *)elem;
    }
    return NULL;
}

size_t memalignment(const void *p) {
    uintptr_t u = (uintptr_t)p;
    return (size_t)(u & (uintptr_t)(0u - u));
}

/* ------------------------------------------------------------------------- */
/* qsort - generic shell sort; no recursion, no extra allocation             */
/* ------------------------------------------------------------------------- */

static void rt_swap_bytes(void *a, void *b, size_t size) {
    unsigned char *pa = (unsigned char *)a;
    unsigned char *pb = (unsigned char *)b;
    while (size--) {
        unsigned char t = *pa;
        *pa++ = *pb;
        *pb++ = t;
    }
}

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *)) {
    if (!base || !compar || nmemb < 2 || size == 0)
        return;

    for (size_t gap = nmemb / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < nmemb; i++) {
            size_t j = i;
            while (j >= gap &&
                   compar((char *)base + (j - gap) * size,
                          (char *)base + j * size) > 0) {
                rt_swap_bytes((char *)base + (j - gap) * size,
                              (char *)base + j * size, size);
                j -= gap;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* process control                                                           */
/* ------------------------------------------------------------------------- */

#define RT_ATEXIT_MAX 32

static void (*rt_atexit_fns[RT_ATEXIT_MAX])(void);
static int rt_atexit_count;
static int rt_atexit_running;

int atexit(void (*fn)(void)) {
    if (!fn || rt_atexit_count >= RT_ATEXIT_MAX)
        return -1;
    rt_atexit_fns[rt_atexit_count++] = fn;
    return 0;
}

/* Called from rt_fini() so handlers run for BOTH a normal `return` from main()
 * (rt_start.asm calls rt_fini) and an explicit exit().  The running guard
 * makes an exit() inside a handler terminate without re-entering the list. */
void rt_run_atexit(void) {
    if (rt_atexit_running)
        return;
    rt_atexit_running = 1;
    while (rt_atexit_count > 0) {
        void (*fn)(void) = rt_atexit_fns[--rt_atexit_count];
        rt_atexit_fns[rt_atexit_count] = NULL;
        if (fn)
            fn();
    }
    rt_atexit_running = 0;
}

void exit(int status) {
    rt_fini();
    sys_exit_status((uint32_t)status);
}

void abort(void) {
    /* ISO C 7.24.4.1: abort() raises SIGABRT first, so a handler may catch
     * it and longjmp() back into the program.  abort() never calls atexit
     * handlers; if raise() returns (SIG_IGN or a handler that returned) the
     * process terminates with the SIGABRT status. */
    (void)fflush(NULL);
    (void)raise(SIGABRT);
    sys_exit_status(134u); /* 128 + SIGABRT */
}

/* ISO C23 7.24.4.4: _Exit() skips atexit handlers and stream flushing. */
void _Exit(int status) {
    sys_exit_status((uint32_t)status);
}

/* ISO C23 7.24.4.2/7.24.4.3: a 32-slot LIFO quick-exit handler stack. */
#define RT_QUICK_EXIT_MAX 32

static void (*rt_quick_exit_fns[RT_QUICK_EXIT_MAX])(void);
static int rt_quick_exit_count;

int at_quick_exit(void (*fn)(void)) {
    if (!fn || rt_quick_exit_count >= RT_QUICK_EXIT_MAX)
        return -1;
    rt_quick_exit_fns[rt_quick_exit_count++] = fn;
    return 0;
}

void quick_exit(int status) {
    while (rt_quick_exit_count > 0) {
        void (*fn)(void) = rt_quick_exit_fns[--rt_quick_exit_count];
        rt_quick_exit_fns[rt_quick_exit_count] = NULL;
        if (fn)
            fn();
    }
    _Exit(status);
}

/* ISO C23 7.24.5.1: call_once().  MiniOS is single-threaded, but the flag
 * transition is still a single atomic exchange so the contract (func runs
 * exactly once, concurrent callers wait) holds for any future threading. */
void call_once(once_flag *flag, void (*func)(void)) {
    if (!flag || !func)
        return;
    if (__atomic_exchange_n(flag, 1, __ATOMIC_SEQ_CST) == 0)
        func();
}

/* ISO C23 7.24.6.1/7.24.6.2: no environment block, no command processor. */
char *getenv(const char *name) {
    (void)name;
    return NULL;
}

int system(const char *cmd) {
    if (cmd == NULL)
        return 0; /* no command processor available */
    return -1;
}

void rt_init(void) {
    /* The allocator initializes itself lazily through sys_brk(0). */
}

static int rt_errno_value;

int *__rt_errno_location(void) {
    return &rt_errno_value;
}

/* ------------------------------------------------------------------------- */
/* 64-bit compiler helpers                                                   */
/*                                                                           */
/* These loops must not be folded back into calls to themselves, so          */
/* optimization is disabled for this small region.                           */
/* ------------------------------------------------------------------------- */

#if defined(__clang__)
#pragma clang optimize off
#endif

static uint64_t rt_udivmod64(uint64_t num, uint64_t den, uint64_t *rem) {
    uint64_t quot = 0;
    uint64_t rest = 0;

    if (den == 0) {
        if (rem)
            *rem = 0;
        return ~(uint64_t)0;
    }

    for (int bit = 63; bit >= 0; bit--) {
        rest = (rest << 1) | ((num >> (unsigned)bit) & 1u);
        if (rest >= den) {
            rest -= den;
            quot |= ((uint64_t)1 << (unsigned)bit);
        }
    }
    if (rem)
        *rem = rest;
    return quot;
}

static uint64_t rt_abs64(int64_t v) {
    if (v < 0)
        return (uint64_t)(-(v + 1)) + 1u;
    return (uint64_t)v;
}

uint64_t __udivmoddi4(uint64_t num, uint64_t den, uint64_t *rem) {
    return rt_udivmod64(num, den, rem);
}

uint64_t __udivdi3(uint64_t num, uint64_t den) {
    return rt_udivmod64(num, den, NULL);
}

uint64_t __umoddi3(uint64_t num, uint64_t den) {
    uint64_t rem = 0;
    (void)rt_udivmod64(num, den, &rem);
    return rem;
}

int64_t __divdi3(int64_t a, int64_t b) {
    int neg = (a < 0) != (b < 0);
    uint64_t q = rt_udivmod64(rt_abs64(a), rt_abs64(b), NULL);
    return neg ? (int64_t)(0u - q) : (int64_t)q;
}

int64_t __moddi3(int64_t a, int64_t b) {
    int neg = (a < 0);
    uint64_t rem = 0;
    (void)rt_udivmod64(rt_abs64(a), rt_abs64(b), &rem);
    return neg ? (int64_t)(0u - rem) : (int64_t)rem;
}

int64_t __divmoddi4(int64_t a, int64_t b, int64_t *rem) {
    int qneg = (a < 0) != (b < 0);
    int rneg = (a < 0);
    uint64_t r = 0;
    uint64_t q = rt_udivmod64(rt_abs64(a), rt_abs64(b), &r);
    if (rem)
        *rem = rneg ? (int64_t)(0u - r) : (int64_t)r;
    return qneg ? (int64_t)(0u - q) : (int64_t)q;
}

uint64_t __ashldi3(uint64_t value, int count) {
    if (count <= 0)
        return value;
    if (count >= 64)
        return 0;
    return value << (unsigned)count;
}

int64_t __ashrdi3(int64_t value, int count) {
    uint64_t u = (uint64_t)value;
    if (count <= 0)
        return value;
    if (count >= 64)
        return (u >> 63) ? (int64_t)~(uint64_t)0 : 0;
    uint64_t shifted = u >> (unsigned)count;
    if (u >> 63)
        shifted |= ~(uint64_t)0 << (unsigned)(64 - count);
    return (int64_t)shifted;
}

uint64_t __lshrdi3(uint64_t value, int count) {
    if (count <= 0)
        return value;
    if (count >= 64)
        return 0;
    return value >> (unsigned)count;
}

#if defined(__clang__)
#pragma clang optimize on
#endif

/* ------------------------------------------------------------------------- */
/* ISO C23 7.30 multibyte / UTF-8 / UTF-16 / UTF-32 conversions              */
/*                                                                           */
/* MiniOS uses UTF-8 as its narrow execution encoding (MB_CUR_MAX == 4).     */
/* The decoder is fully validating: overlong forms, UTF-16 surrogate code    */
/* points, truncated sequences and values above U+10FFFF are rejected.       */
/* ------------------------------------------------------------------------- */

#define RT_MB_EILSEQ  (-1)
#define RT_MB_INCOMPLETE (-2)

static int rt_utf8_second_ok(unsigned char b0, unsigned char b1) {
    if ((b1 & 0xC0u) != 0x80u)
        return 0;
    if (b0 == 0xE0u && b1 < 0xA0u)   /* overlong */
        return 0;
    if (b0 == 0xEDu && b1 > 0x9Fu)   /* UTF-16 surrogate */
        return 0;
    if (b0 == 0xF0u && b1 < 0x90u)   /* overlong */
        return 0;
    if (b0 == 0xF4u && b1 > 0x8Fu)   /* above U+10FFFF */
        return 0;
    return 1;
}

static int rt_utf8_decode(const unsigned char *s, size_t n, uint32_t *cp) {
    unsigned char b0;
    unsigned char b1;
    unsigned char b2;
    unsigned char b3;

    if (n == 0)
        return RT_MB_INCOMPLETE;
    b0 = s[0];
    if (b0 < 0x80u) {
        *cp = (uint32_t)b0;
        return 1;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if (n < 2)
            return RT_MB_INCOMPLETE;
        b1 = s[1];
        if (!rt_utf8_second_ok(b0, b1))
            return RT_MB_EILSEQ;
        *cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        return 2;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        if (n >= 2) {
            b1 = s[1];
            if (!rt_utf8_second_ok(b0, b1))
                return RT_MB_EILSEQ;
            if (n >= 3 && (s[2] & 0xC0u) != 0x80u)
                return RT_MB_EILSEQ;
        }
        if (n < 3)
            return RT_MB_INCOMPLETE;
        b2 = s[2];
        *cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
              ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
        return 3;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        if (n >= 2) {
            b1 = s[1];
            if (!rt_utf8_second_ok(b0, b1))
                return RT_MB_EILSEQ;
            if (n >= 3 && (s[2] & 0xC0u) != 0x80u)
                return RT_MB_EILSEQ;
            if (n >= 4 && (s[3] & 0xC0u) != 0x80u)
                return RT_MB_EILSEQ;
        }
        if (n < 4)
            return RT_MB_INCOMPLETE;
        b2 = s[2];
        b3 = s[3];
        *cp = ((uint32_t)(b0 & 0x07u) << 18) |
              ((uint32_t)(b1 & 0x3Fu) << 12) |
              ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        return 4;
    }
    return RT_MB_EILSEQ;
}

static int rt_utf8_encode(uint32_t cp, unsigned char *out) {
    if (cp < 0x80u) {
        out[0] = (unsigned char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (unsigned char)(0xC0u | (cp >> 6));
        out[1] = (unsigned char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp >= 0xD800u && cp <= 0xDFFFu)
        return -1;
    if (cp < 0x10000u) {
        out[0] = (unsigned char)(0xE0u | (cp >> 12));
        out[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (unsigned char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (unsigned char)(0xF0u | (cp >> 18));
        out[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (unsigned char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return -1;
}

/* ISO C23 7.24.1: mblen / mbtowc / wctomb and the two length-counting
 * conversions.  All of them share the validating UTF-8 codec above. */
int mblen(const char *s, size_t n) {
    uint32_t cp;
    int r;

    if (!s)
        return 0;
    if (n == 0)
        return -1;
    if (s[0] == 0)
        return 0;
    r = rt_utf8_decode((const unsigned char *)s, n, &cp);
    if (r == RT_MB_EILSEQ) {
        errno = EILSEQ;
        return -1;
    }
    if (r < 0)
        return -1;
    return r;
}

int mbtowc(wchar_t *pwc, const char *s, size_t n) {
    uint32_t cp;
    int r;

    if (!s)
        return 0;
    if (n == 0)
        return -1;
    if (s[0] == 0) {
        if (pwc)
            *pwc = 0;
        return 0;
    }
    r = rt_utf8_decode((const unsigned char *)s, n, &cp);
    if (r == RT_MB_EILSEQ) {
        errno = EILSEQ;
        return -1;
    }
    if (r < 0)
        return -1;
    if (pwc)
        *pwc = (wchar_t)cp;
    return r;
}

int wctomb(char *s, wchar_t wc) {
    unsigned char tmp[4];
    int n;
    int i;

    if (!s)
        return 0;
    n = rt_utf8_encode((uint32_t)wc, tmp);
    if (n < 0) {
        errno = EILSEQ;
        return -1;
    }
    for (i = 0; i < n; i++)
        s[i] = (char)tmp[i];
    return n;
}

size_t mbstowcs(wchar_t *dst, const char *src, size_t n) {
    size_t len;
    size_t pos = 0;
    size_t count = 0;

    if (!src)
        return 0;
    len = strlen(src);
    while (pos < len && (!dst || count < n)) {
        uint32_t cp;
        int r = rt_utf8_decode((const unsigned char *)src + pos, len - pos,
                               &cp);
        if (r < 0) {
            errno = EILSEQ;
            return (size_t)-1;
        }
        if (dst)
            dst[count] = (wchar_t)cp;
        count++;
        pos += (size_t)r;
    }
    if (dst && count < n)
        dst[count] = 0;
    return count;
}

size_t wcstombs(char *dst, const wchar_t *src, size_t n) {
    size_t count = 0;
    size_t i;

    if (!src)
        return 0;
    for (i = 0; src[i] != 0; i++) {
        unsigned char tmp[4];
        int k = rt_utf8_encode((uint32_t)src[i], tmp);
        int j;

        if (k < 0) {
            errno = EILSEQ;
            return (size_t)-1;
        }
        if (dst && count + (size_t)k > n)
            break; /* never split a UTF-8 sequence */
        for (j = 0; j < k; j++) {
            if (dst)
                dst[count] = (char)tmp[j];
            count++;
        }
    }
    if (dst && count < n)
        dst[count] = 0;
    return count;
}

/* ISO C23 7.30: UTF-8 / UTF-16 / UTF-32 conversions. */
/* ISO C23 7.30.1.1: mbrtoc8() stores exactly ONE UTF-8 code unit per call.  A
 * multibyte character whose UTF-8 encoding has more code units leaves the
 * remaining ones pending in *ps; each following call (which does not consume
 * input, even when s is null) writes one more code unit and returns
 * (size_t)-3, until the character is fully delivered. */
#define RT_MB8_PENDING 0x8000u

size_t mbrtoc8(char8_t *pc8, const char *s, size_t n, mbstate_t *ps) {
    static mbstate_t rt_mb8_internal;
    uint32_t cp;
    unsigned char utf8[4];
    unsigned int pending;
    int r;
    int k;

    if (!ps)
        ps = &rt_mb8_internal;

    if ((ps->__state & RT_MB8_PENDING) != 0u) {
        pending = ps->__state & 0x7FFFu;
        if (pc8)
            pc8[0] = (char8_t)(unsigned char)(ps->__value & 0xFFu);
        ps->__value >>= 8;
        pending--;
        if (pending == 0u) {
            ps->__state = 0;
            ps->__value = 0;
        } else {
            ps->__state = RT_MB8_PENDING | pending;
        }
        return (size_t)-3;
    }

    if (!s) {
        ps->__state = 0;
        ps->__value = 0;
        return 0;
    }
    if (n == 0)
        return (size_t)-2;
    if (s[0] == 0) {
        if (pc8)
            pc8[0] = 0;
        return 0;
    }
    r = rt_utf8_decode((const unsigned char *)s, n, &cp);
    if (r == RT_MB_EILSEQ) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    if (r == RT_MB_INCOMPLETE)
        return (size_t)-2;
    k = rt_utf8_encode(cp, utf8);
    if (k <= 0) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    if (pc8)
        pc8[0] = (char8_t)utf8[0];
    if (k > 1) {
        unsigned int packed = 0;
        int i;

        for (i = 1; i < k; i++)
            packed |= (unsigned int)utf8[i] << (8u * (unsigned int)(i - 1));
        ps->__value = packed;
        ps->__state = RT_MB8_PENDING | (unsigned int)(k - 1);
    }
    return (size_t)r;
}

size_t c8rtomb(char *pc, char8_t c8, mbstate_t *ps) {
    static mbstate_t internal_ps;
    unsigned char b = (unsigned char)c8;
    unsigned char b0;
    uint32_t cp;

    if (!ps)
        ps = &internal_ps;
    if (!pc) {
        ps->__state = 0;
        ps->__value = 0;
        return 1;
    }
    if (ps->__state == 0) {
        if (b < 0x80u) {
            pc[0] = (char)b;
            return 1;
        }
        if ((b >= 0xC2u && b <= 0xDFu) || (b >= 0xE0u && b <= 0xEFu) ||
            (b >= 0xF0u && b <= 0xF4u)) {
            ps->__state = 1u;
            ps->__value = (unsigned int)b;
            return 0;
        }
        errno = EILSEQ;
        return (size_t)-1;
    }
    if ((b & 0xC0u) != 0x80u) {
        ps->__state = 0;
        ps->__value = 0;
        errno = EILSEQ;
        return (size_t)-1;
    }
    ps->__value = (ps->__value << 8) | (unsigned int)b;
    ps->__state = ps->__state + 1u;

    if (ps->__state == 2u) {
        b0 = (unsigned char)(ps->__value >> 8);
        if (b0 >= 0xE0u) {
            if ((b0 == 0xE0u && b < 0xA0u) ||
                (b0 == 0xEDu && b > 0x9Fu) ||
                (b0 == 0xF0u && b < 0x90u) ||
                (b0 == 0xF4u && b > 0x8Fu)) {
                ps->__state = 0;
                ps->__value = 0;
                errno = EILSEQ;
                return (size_t)-1;
            }
            return 0; /* lead of a longer sequence: keep accumulating */
        }
        pc[0] = (char)b0;
        pc[1] = (char)b;
        ps->__state = 0;
        ps->__value = 0;
        return 2;
    }
    if (ps->__state == 3u) {
        b0 = (unsigned char)(ps->__value >> 16);
        if (b0 >= 0xF0u)
            return 0; /* 4-byte sequence: keep accumulating */
        cp = (((uint32_t)b0 & 0x0Fu) << 12) |
             (((uint32_t)((ps->__value >> 8) & 0xFFu) & 0x3Fu) << 6) |
             ((uint32_t)b & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            ps->__state = 0;
            ps->__value = 0;
            errno = EILSEQ;
            return (size_t)-1;
        }
        pc[0] = (char)b0;
        pc[1] = (char)(ps->__value >> 8);
        pc[2] = (char)b;
        ps->__state = 0;
        ps->__value = 0;
        return 3;
    }
    /* Four-byte sequence complete. */
    b0 = (unsigned char)(ps->__value >> 24);
    cp = (((uint32_t)b0 & 0x07u) << 18) |
         (((uint32_t)((ps->__value >> 16) & 0xFFu) & 0x3Fu) << 12) |
         (((uint32_t)((ps->__value >> 8) & 0xFFu) & 0x3Fu) << 6) |
         ((uint32_t)b & 0x3Fu);
    if (cp < 0x10000u || cp > 0x10FFFFu) {
        ps->__state = 0;
        ps->__value = 0;
        errno = EILSEQ;
        return (size_t)-1;
    }
    pc[0] = (char)(ps->__value >> 24);
    pc[1] = (char)(ps->__value >> 16);
    pc[2] = (char)(ps->__value >> 8);
    pc[3] = (char)b;
    ps->__state = 0;
    ps->__value = 0;
    return 4;
}

size_t mbrtoc16(char16_t *pc16, const char *s, size_t n, mbstate_t *ps) {
    uint32_t cp;
    int r;

    if (ps && ps->__state == 1u) {
        if (pc16)
            *pc16 = (char16_t)ps->__value;
        ps->__state = 0;
        ps->__value = 0;
        return (size_t)-3;
    }
    if (!s) {
        if (ps) {
            ps->__state = 0;
            ps->__value = 0;
        }
        return 0;
    }
    if (n == 0)
        return (size_t)-2;
    if (s[0] == 0) {
        if (pc16)
            *pc16 = 0;
        return 0;
    }
    r = rt_utf8_decode((const unsigned char *)s, n, &cp);
    if (r == RT_MB_EILSEQ) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    if (r == RT_MB_INCOMPLETE)
        return (size_t)-2;
    if (cp <= 0xFFFFu) {
        if (pc16)
            *pc16 = (char16_t)cp;
        return (size_t)r;
    }
    cp -= 0x10000u;
    if (pc16)
        *pc16 = (char16_t)(0xD800u + (cp >> 10));
    if (ps) {
        ps->__state = 1u;
        ps->__value = 0xDC00u + (cp & 0x3FFu);
    }
    return (size_t)r;
}

size_t c16rtomb(char *pc, char16_t c16, mbstate_t *ps) {
    static mbstate_t internal_ps;
    unsigned char tmp[4];
    uint32_t cp;
    int n;

    if (!ps)
        ps = &internal_ps;
    if (!pc) {
        ps->__state = 0;
        ps->__value = 0;
        return 1;
    }
    if (ps->__state == 1u) {
        if (c16 < 0xDC00u || c16 > 0xDFFFu) {
            ps->__state = 0;
            ps->__value = 0;
            errno = EILSEQ;
            return (size_t)-1;
        }
        cp = 0x10000u + ((ps->__value - 0xD800u) << 10) +
             ((uint32_t)c16 - 0xDC00u);
        ps->__state = 0;
        ps->__value = 0;
        n = rt_utf8_encode(cp, tmp);
        if (n < 0) {
            errno = EILSEQ;
            return (size_t)-1;
        }
        pc[0] = (char)tmp[0];
        pc[1] = (char)tmp[1];
        pc[2] = (char)tmp[2];
        pc[3] = (char)tmp[3];
        return (size_t)n;
    }
    if (c16 >= 0xD800u && c16 <= 0xDBFFu) {
        ps->__state = 1u;
        ps->__value = (unsigned int)c16;
        return 0;
    }
    if (c16 >= 0xDC00u && c16 <= 0xDFFFu) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    n = rt_utf8_encode((uint32_t)c16, tmp);
    if (n < 0) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    {
        int i;
        for (i = 0; i < n; i++)
            pc[i] = (char)tmp[i];
    }
    return (size_t)n;
}

size_t mbrtoc32(char32_t *pc32, const char *s, size_t n, mbstate_t *ps) {
    uint32_t cp;
    int r;

    if (!s) {
        if (ps) {
            ps->__state = 0;
            ps->__value = 0;
        }
        return 0;
    }
    if (n == 0)
        return (size_t)-2;
    if (s[0] == 0) {
        if (pc32)
            *pc32 = 0;
        return 0;
    }
    r = rt_utf8_decode((const unsigned char *)s, n, &cp);
    if (r == RT_MB_EILSEQ) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    if (r == RT_MB_INCOMPLETE)
        return (size_t)-2;
    if (pc32)
        *pc32 = (char32_t)cp;
    return (size_t)r;
}

size_t c32rtomb(char *pc, char32_t c32, mbstate_t *ps) {
    static mbstate_t internal_ps;
    unsigned char tmp[4];
    int n;
    int i;

    if (!ps)
        ps = &internal_ps;
    if (!pc) {
        ps->__state = 0;
        ps->__value = 0;
        return 1;
    }
    n = rt_utf8_encode((uint32_t)c32, tmp);
    if (n < 0) {
        errno = EILSEQ;
        return (size_t)-1;
    }
    for (i = 0; i < n; i++)
        pc[i] = (char)tmp[i];
    return (size_t)n;
}

/* ------------------------------------------------------------------------- */
/* ISO C23 7.31 wide string and wide memory functions                        */
/* ------------------------------------------------------------------------- */

size_t wcslen(const wchar_t *s) {
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

wchar_t *wcscpy(wchar_t *dst, const wchar_t *src) {
    wchar_t *d = dst;
    while ((*d++ = *src++) != 0)
        ;
    return dst;
}

wchar_t *wcsncpy(wchar_t *dst, const wchar_t *src, size_t n) {
    size_t i = 0;
    while (i < n && src[i]) {
        dst[i] = src[i];
        i++;
    }
    while (i < n)
        dst[i++] = 0;
    return dst;
}

wchar_t *wcscat(wchar_t *dst, const wchar_t *src) {
    wchar_t *d = dst + wcslen(dst);
    while ((*d++ = *src++) != 0)
        ;
    return dst;
}

wchar_t *wcsncat(wchar_t *dst, const wchar_t *src, size_t n) {
    wchar_t *d = dst + wcslen(dst);
    size_t i = 0;
    while (i < n && src[i]) {
        d[i] = src[i];
        i++;
    }
    d[i] = 0;
    return dst;
}

int wcscmp(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (*a > *b) ? 1 : (*a < *b) ? -1 : 0;
}

int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n) {
    while (n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (n == 0)
        return 0;
    return (*a > *b) ? 1 : (*a < *b) ? -1 : 0;
}

wchar_t *wcschr(const wchar_t *s, wchar_t c) {
    for (;;) {
        if (*s == c)
            return (wchar_t *)s;
        if (!*s)
            return NULL;
        s++;
    }
}

wchar_t *wcsrchr(const wchar_t *s, wchar_t c) {
    const wchar_t *last = NULL;
    for (;;) {
        if (*s == c)
            last = s;
        if (!*s)
            break;
        s++;
    }
    return (wchar_t *)last;
}

wchar_t *wcsstr(const wchar_t *haystack, const wchar_t *needle) {
    if (!*needle)
        return (wchar_t *)haystack;
    for (; *haystack; haystack++) {
        const wchar_t *h = haystack;
        const wchar_t *n = needle;
        while (*h && *n && *h == *n) {
            h++;
            n++;
        }
        if (!*n)
            return (wchar_t *)haystack;
    }
    return NULL;
}

wchar_t *wcspbrk(const wchar_t *s, const wchar_t *accept) {
    for (; *s; s++) {
        if (wcschr(accept, *s))
            return (wchar_t *)s;
    }
    return NULL;
}

size_t wcsspn(const wchar_t *s, const wchar_t *accept) {
    size_t n = 0;
    while (s[n] && wcschr(accept, s[n]))
        n++;
    return n;
}

size_t wcscspn(const wchar_t *s, const wchar_t *reject) {
    size_t n = 0;
    while (s[n] && !wcschr(reject, s[n]))
        n++;
    return n;
}

wchar_t *wmemcpy(wchar_t *dst, const wchar_t *src, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
    return dst;
}

wchar_t *wmemmove(wchar_t *dst, const wchar_t *src, size_t n) {
    size_t i;
    if (dst == src || n == 0)
        return dst;
    if (dst < src) {
        for (i = 0; i < n; i++)
            dst[i] = src[i];
    } else {
        for (i = n; i > 0; i--)
            dst[i - 1] = src[i - 1];
    }
    return dst;
}

wchar_t *wmemset(wchar_t *dst, wchar_t c, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        dst[i] = c;
    return dst;
}

int wmemcmp(const wchar_t *a, const wchar_t *b, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i])
            return (a[i] > b[i]) ? 1 : -1;
    }
    return 0;
}

wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        if (s[i] == c)
            return (wchar_t *)(s + i);
    }
    return NULL;
}
