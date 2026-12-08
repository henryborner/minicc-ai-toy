/* MiniOS MiniCC shared runtime - lightweight `--slim` libc.
 *
 * 100% original MIT code.
 *
 * This is a deliberately small subset of the full ISO C23 runtime: memory and
 * string primitives, ctype, integer conversion, a compact integer-only printf
 * family, plain unbuffered FILE streams and POSIX-style I/O.  Floating point,
 * scanf, wide characters, locale, time, signal, setjmp, math and complex are
 * not part of the slim profile; drop `--slim` for the full runtime.
 *
 * The slim blob links exactly rt_start.asm + rt_minios.c + rt_malloc.c + this
 * file, so it must not duplicate any symbol from rt_libc.c / rt_stdio.c.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include "rt_syscall.h"

/* ------------------------------------------------------------------------- */
/* Memory and string helpers                                                 */
/* ------------------------------------------------------------------------- */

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

    while (n--) {
        if (*p == (unsigned char)c)
            return (void *)p;
        p++;
    }
    return NULL;
}

size_t strlen(const char *s) {
    size_t n = 0;

    if (!s)
        return 0;
    while (s[n])
        n++;
    return n;
}

size_t strnlen(const char *s, size_t maxlen) {
    size_t n = 0;

    if (!s)
        return 0;
    while (n < maxlen && s[n])
        n++;
    return n;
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

char *strcpy(char *dst, const char *src) {
    char *d = dst;

    while ((*d++ = *src++) != 0) {
    }
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n) {
    char *d = dst;

    while (n && *src) {
        *d++ = *src++;
        n--;
    }
    while (n--)
        *d++ = 0;
    return dst;
}

char *strcat(char *dst, const char *src) {
    char *d = dst + strlen(dst);

    while ((*d++ = *src++) != 0) {
    }
    return dst;
}

char *strncat(char *dst, const char *src, size_t n) {
    char *d = dst + strlen(dst);

    while (n && *src) {
        *d++ = *src++;
        n--;
    }
    *d = 0;
    return dst;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;

    for (;; s++) {
        if (*s == ch)
            return (char *)s;
        if (*s == 0)
            return NULL;
    }
}

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    char ch = (char)c;

    for (;; s++) {
        if (*s == ch)
            last = s;
        if (*s == 0)
            return (char *)last;
    }
}

char *strstr(const char *haystack, const char *needle) {
    size_t n;

    if (!haystack || !needle)
        return NULL;
    if (*needle == 0)
        return (char *)haystack;
    n = strlen(needle);
    while (*haystack) {
        if (*haystack == *needle && strncmp(haystack, needle, n) == 0)
            return (char *)haystack;
        haystack++;
    }
    return NULL;
}

char *strdup(const char *s) {
    size_t n;
    char *p;

    if (!s)
        return NULL;
    n = strlen(s) + 1;
    p = (char *)malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

/* ------------------------------------------------------------------------- */
/* Ctype helpers                                                             */
/* ------------------------------------------------------------------------- */

int isdigit(int c) {
    return c >= '0' && c <= '9';
}

int isxdigit(int c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

int isalpha(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

int isalnum(int c) {
    return isdigit(c) || isalpha(c);
}

int isspace(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' ||
           c == '\r';
}

int isprint(int c) {
    return c >= 0x20 && c <= 0x7E;
}

int isupper(int c) {
    return c >= 'A' && c <= 'Z';
}

int islower(int c) {
    return c >= 'a' && c <= 'z';
}

int toupper(int c) {
    return islower(c) ? c - 'a' + 'A' : c;
}

int tolower(int c) {
    return isupper(c) ? c - 'A' + 'a' : c;
}

/* ------------------------------------------------------------------------- */
/* Integer conversions and utility                                           */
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

/* True when c is a valid (case-insensitive) hexadecimal digit.  Used to
 * decide whether a "0x"/"0X" prefix is really a prefix: "0x" followed by a
 * non-hex character must parse as the digit '0' with endptr at the 'x'. */
static int rt_is_hex_digit(int c) {
    int d = rt_digit_value(c);
    return d >= 0 && d < 16;
}

/* ISO C23 7.24.1.7: an optional 0b/0B prefix is only consumed when at least
 * one binary digit follows it (otherwise the '0' stays a valid digit). */
static int rt_is_bin_digit(int c) {
    int d = rt_digit_value(c);
    return d >= 0 && d < 2;
}

static unsigned long rt_parse_ulong(const char *s, char **endptr, int base,
                                    int *negative, int *any, int *overflow) {
    unsigned long value = 0;
    unsigned long cutoff;
    unsigned long cutlim;
    int digit;

    *negative = 0;
    *any = 0;
    *overflow = 0;
    if (endptr)
        *endptr = (char *)s;
    if (!s)
        return 0;
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        return 0;
    }
    while (isspace((unsigned char)*s))
        s++;
    if (*s == '+' || *s == '-') {
        *negative = (*s == '-');
        s++;
    }
    if (base == 0) {
        if (s[0] == '0') {
            if ((s[1] == 'x' || s[1] == 'X') &&
                rt_is_hex_digit((unsigned char)s[2])) {
                base = 16;
                s += 2;
            } else if ((s[1] == 'b' || s[1] == 'B') &&
                       rt_is_bin_digit((unsigned char)s[2])) {
                base = 2;
                s += 2;
            } else {
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
               rt_is_hex_digit((unsigned char)s[2])) {
        s += 2;
    } else if (base == 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B') &&
               rt_is_bin_digit((unsigned char)s[2])) {
        s += 2;
    }

    cutoff = ULONG_MAX / (unsigned long)base;
    cutlim = ULONG_MAX % (unsigned long)base;
    while ((digit = rt_digit_value((unsigned char)*s)) >= 0 && digit < base) {
        if (!*overflow) {
            if (value > cutoff ||
                (value == cutoff && (unsigned long)digit > cutlim)) {
                *overflow = 1;
                errno = ERANGE;
                value = ULONG_MAX;
            } else {
                value = value * (unsigned long)base + (unsigned long)digit;
            }
        }
        *any = 1;
        s++;
    }
    if (endptr)
        *endptr = (char *)s;
    return value;
}

unsigned long strtoul(const char *s, char **endptr, int base) {
    int negative;
    int any;
    int overflow;
    unsigned long value =
        rt_parse_ulong(s, endptr, base, &negative, &any, &overflow);

    if (!any) {
        if (endptr)
            *endptr = (char *)s;
        return 0;
    }
    if (overflow) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    return negative ? (unsigned long)(0ul - value) : value;
}

long strtol(const char *s, char **endptr, int base) {
    int negative;
    int any;
    int overflow;
    unsigned long value =
        rt_parse_ulong(s, endptr, base, &negative, &any, &overflow);

    if (!any) {
        if (endptr)
            *endptr = (char *)s;
        return 0;
    }
    if (!negative) {
        if (overflow || value > (unsigned long)LONG_MAX) {
            errno = ERANGE;
            return LONG_MAX;
        }
        return (long)value;
    }
    if (overflow || value > (unsigned long)LONG_MAX + 1ul) {
        errno = ERANGE;
        return LONG_MIN;
    }
    if (value == (unsigned long)LONG_MAX + 1ul)
        return LONG_MIN;
    return -(long)value;
}

int atoi(const char *s) {
    return (int)strtol(s, NULL, 10);
}

long atol(const char *s) {
    return strtol(s, NULL, 10);
}

int abs(int v) {
    return v < 0 ? -v : v;
}

long labs(long v) {
    return v < 0 ? -v : v;
}

/* Swap two elements of arbitrary size without touching the heap.  The 64-byte
 * stack chunk keeps the copy loop short even for large elements. */
static void rt_swap_bytes(unsigned char *a, unsigned char *b, size_t n) {
    unsigned char tmp[64];

    while (n > 0) {
        size_t chunk = (n > sizeof(tmp)) ? sizeof(tmp) : n;
        memcpy(tmp, a, chunk);
        memcpy(a, b, chunk);
        memcpy(b, tmp, chunk);
        a += chunk;
        b += chunk;
        n -= chunk;
    }
}

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *)) {
    unsigned char *a = (unsigned char *)base;
    size_t gap;
    size_t i;
    size_t j;

    if (!base || !compar || size == 0 || nmemb < 2)
        return;
    /* Shell sort with in-place byte swaps: no allocation, so it can never
     * silently skip sorting because malloc() failed. */
    for (gap = nmemb / 2; gap > 0; gap /= 2) {
        for (i = gap; i < nmemb; i++) {
            j = i;
            while (j >= gap &&
                   compar(a + (j - gap) * size, a + j * size) > 0) {
                rt_swap_bytes(a + (j - gap) * size, a + j * size, size);
                j -= gap;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* FILE streams                                                              */
/* ------------------------------------------------------------------------- */

#define RT_FD_BASE   3
#define RT_F_READ    0x01u
#define RT_F_WRITE   0x02u
#define RT_F_EOF     0x04u
#define RT_F_ERR     0x08u
#define RT_F_STATIC  0x10u

struct rt_file {
    int fd; /* -1 stdin, -2 stdout, -3 stderr, >=RT_FD_BASE POSIX fd */
    unsigned flags;
    int has_unget;
    int unget_ch;
    struct rt_file *next;
};

static struct rt_file rt_stdin_file = { -1, RT_F_READ | RT_F_STATIC, 0, 0, NULL };
static struct rt_file rt_stdout_file = { -2, RT_F_WRITE | RT_F_STATIC, 0, 0, NULL };
static struct rt_file rt_stderr_file = { -3, RT_F_WRITE | RT_F_STATIC, 0, 0, NULL };

FILE *stdin = &rt_stdin_file;
FILE *stdout = &rt_stdout_file;
FILE *stderr = &rt_stderr_file;

static struct rt_file *rt_streams = &rt_stdin_file;

static void rt_streams_init(void) {
    rt_stdin_file.next = &rt_stdout_file;
    rt_stdout_file.next = &rt_stderr_file;
    rt_stderr_file.next = NULL;
}

FILE *rt_stdin(void) {
    return stdin;
}

FILE *rt_stdout(void) {
    return stdout;
}

FILE *rt_stderr(void) {
    return stderr;
}

static int rt_raw_fd(FILE *fp) {
    if (!fp || fp->fd < RT_FD_BASE)
        return -1;
    return fp->fd - RT_FD_BASE;
}

static int rt_in_char(FILE *fp) {
    unsigned char ch = 0;
    int n;

    if (fp->fd == -1) {
        int c = sys_getchar();
        return c < 0 ? -1 : (c & 0xFF);
    }
    n = sys_read(rt_raw_fd(fp), &ch, 1);
    if (n <= 0)
        return -1;
    return (int)ch;
}

static int rt_out_raw(FILE *fp, const void *buf, unsigned len) {
    if (fp->fd == -2 || fp->fd == -3)
        return sys_write_bytes(buf, len);
    return sys_write(rt_raw_fd(fp), buf, len);
}

int fputc(int c, FILE *fp) {
    unsigned char ch = (unsigned char)c;

    if (!fp || !(fp->flags & RT_F_WRITE))
        return EOF;
    if (rt_out_raw(fp, &ch, 1) <= 0) {
        fp->flags |= RT_F_ERR;
        return EOF;
    }
    return (int)ch;
}

int fputs(const char *s, FILE *fp) {
    if (!s || !fp)
        return EOF;
    while (*s) {
        if (fputc((unsigned char)*s++, fp) == EOF)
            return EOF;
    }
    return 0;
}

int putchar(int c) {
    return fputc(c, rt_stdout());
}

int puts(const char *s) {
    if (fputs(s ? s : "", rt_stdout()) == EOF)
        return EOF;
    return fputc('\n', rt_stdout()) == EOF ? EOF : 0;
}

static int rt_getc(FILE *fp) {
    if (!fp || !(fp->flags & RT_F_READ))
        return EOF;
    if (fp->has_unget) {
        fp->has_unget = 0;
        return fp->unget_ch;
    }
    {
        int c = rt_in_char(fp);
        if (c < 0) {
            fp->flags |= RT_F_EOF;
            return EOF;
        }
        return c;
    }
}

int getchar(void) {
    return rt_getc(rt_stdin());
}

char *fgets(char *s, int size, FILE *fp) {
    int i = 0;

    if (!s || size <= 0 || !fp)
        return NULL;
    while (i < size - 1) {
        int c = rt_getc(fp);
        if (c == EOF) {
            if (i == 0)
                return NULL;
            break;
        }
        s[i++] = (char)c;
        if (c == '\n')
            break;
    }
    s[i] = 0;
    return s;
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *fp) {
    unsigned char *dst = (unsigned char *)ptr;
    size_t total;
    size_t got = 0;

    if (!ptr || !fp || !(fp->flags & RT_F_READ) || size == 0 || nmemb == 0)
        return 0;
    if (nmemb > (size_t)0xFFFFFFFFu / size)
        return 0;
    total = size * nmemb;
    if (fp->has_unget) {
        dst[got++] = (unsigned char)fp->unget_ch;
        fp->has_unget = 0;
    }
    if (rt_raw_fd(fp) >= 0) {
        int raw = rt_raw_fd(fp);
        while (got < total) {
            size_t chunk = total - got;
            int r;
            if (chunk > 4096u)
                chunk = 4096u;
            r = sys_read(raw, dst + got, chunk);
            if (r < 0) {
                fp->flags |= RT_F_ERR;
                break;
            }
            if (r == 0) {
                fp->flags |= RT_F_EOF;
                break;
            }
            got += (size_t)r;
        }
    } else {
        while (got < total) {
            int c = rt_getc(fp);
            if (c == EOF)
                break;
            dst[got++] = (unsigned char)c;
        }
    }
    return got / size;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp) {
    const unsigned char *src = (const unsigned char *)ptr;
    size_t total;
    size_t done = 0;

    if (!ptr || !fp || !(fp->flags & RT_F_WRITE) || size == 0 || nmemb == 0)
        return 0;
    if (nmemb > (size_t)0xFFFFFFFFu / size)
        return 0;
    total = size * nmemb;
    while (done < total) {
        size_t chunk = total - done;
        int r;
        if (chunk > 4096u)
            chunk = 4096u;
        r = rt_out_raw(fp, src + done, chunk);
        if (r <= 0) {
            fp->flags |= RT_F_ERR;
            return done / size;
        }
        done += (size_t)r;
    }
    return nmemb;
}

int fflush(FILE *fp) {
    if (fp)
        fp->has_unget = 0;
    return 0;
}

int feof(FILE *fp) {
    return fp ? (int)((fp->flags & RT_F_EOF) != 0) : 0;
}

int ferror(FILE *fp) {
    return fp ? (int)((fp->flags & RT_F_ERR) != 0) : 0;
}

int fseek(FILE *fp, long offset, int whence) {
    if (!fp || rt_raw_fd(fp) < 0)
        return -1;
    fp->flags &= ~RT_F_EOF;
    fp->has_unget = 0;
    return sys_seek(rt_raw_fd(fp), (int32_t)offset, whence) < 0 ? -1 : 0;
}

long ftell(FILE *fp) {
    int r;

    if (!fp || rt_raw_fd(fp) < 0)
        return -1;
    r = sys_seek(rt_raw_fd(fp), 0, SEEK_CUR);
    return r < 0 ? -1 : (long)r;
}

static void rt_norm_path(const char *in, char *out, size_t cap);

FILE *fopen(const char *path, const char *mode) {
    FILE *fp;
    int mflags;
    unsigned fflags;
    int fd;

    if (!path || !mode)
        return NULL;
    if (mode[0] == 'r') {
        mflags = 0;
        fflags = RT_F_READ;
    } else if (mode[0] == 'w') {
        mflags = O_CREAT | O_TRUNC | O_WRITE;
        fflags = RT_F_WRITE;
    } else if (mode[0] == 'a') {
        mflags = O_CREAT | O_WRITE | O_APPEND;
        fflags = RT_F_WRITE;
    } else {
        return NULL;
    }
    {
        const char *p;
        int excl = 0;
        for (p = mode + 1; *p; p++) {
            if (*p == '+') {
                fflags |= RT_F_READ | RT_F_WRITE;
                mflags |= O_WRITE;
            } else if (*p == 'x') {
                excl = 1;
            }
        }
        if (excl) {
            char norm[256];
            struct minios_stat st;
            rt_norm_path(path, norm, sizeof(norm));
            if (norm[0] && sys_stat_file(norm, &st) == 0) {
                errno = EEXIST;
                return NULL;
            }
        }
    }

    fd = open(path, mflags);
    if (fd < 0)
        return NULL;
    fp = (FILE *)malloc(sizeof(*fp));
    if (!fp) {
        (void)close(fd);
        return NULL;
    }
    fp->fd = fd;
    fp->flags = fflags;
    fp->has_unget = 0;
    fp->unget_ch = 0;
    rt_streams_init();
    fp->next = rt_streams;
    rt_streams = fp;
    return fp;
}

int fclose(FILE *fp) {
    FILE **pp;
    int rc = 0;

    if (!fp)
        return EOF;
    if (fp->flags & RT_F_STATIC)
        return 0;
    if (rt_raw_fd(fp) >= 0) {
        if (sys_close(rt_raw_fd(fp)) < 0)
            rc = EOF;
    }
    for (pp = &rt_streams; *pp; pp = &(*pp)->next) {
        if (*pp == fp) {
            *pp = fp->next;
            break;
        }
    }
    free(fp);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Minimal formatted output (integer / string / char / hex / pointer)        */
/* ------------------------------------------------------------------------- */

struct rt_out {
    char *buf;
    size_t cap;
    size_t len;
    FILE *fp;
};

static void rt_emit(struct rt_out *o, char c) {
    if (o->buf) {
        if (o->cap > 0 && o->len < o->cap - 1)
            o->buf[o->len] = c;
    } else if (o->fp) {
        (void)fputc((unsigned char)c, o->fp);
    }
    o->len++;
}

static void rt_emit_repeat(struct rt_out *o, char c, int n) {
    while (n-- > 0)
        rt_emit(o, c);
}

static void rt_emit_str(struct rt_out *o, const char *s, int len) {
    while (len-- > 0 && *s)
        rt_emit(o, *s++);
}

static void rt_put_unsigned(struct rt_out *o, uint64_t value, unsigned base,
                            int upper, int width, int prec, int zero,
                            int left, int plus, int negative) {
    char digits[24];
    char prefix;
    const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    int plen = 0;
    int zpad;
    int total_len;
    int pad;

    if (prec == 0 && value == 0)
        n = 0;
    else {
        do {
            digits[n++] = alphabet[(unsigned)(value % base)];
            value /= base;
        } while (value != 0);
    }
    zpad = (prec > n) ? (prec - n) : 0;
    prefix = negative ? '-' : (plus ? '+' : 0);
    plen = prefix ? 1 : 0;
    total_len = n + zpad + plen;

    pad = width - total_len;
    if (pad < 0)
        pad = 0;
    if (left) {
        if (plen)
            rt_emit(o, prefix);
        rt_emit_repeat(o, '0', zpad);
        while (n > 0)
            rt_emit(o, digits[--n]);
        rt_emit_repeat(o, ' ', pad);
        return;
    }
    if (zero && prec < 0) {
        if (plen)
            rt_emit(o, prefix);
        rt_emit_repeat(o, '0', pad);
        while (n > 0)
            rt_emit(o, digits[--n]);
        return;
    }
    rt_emit_repeat(o, ' ', pad);
    if (plen)
        rt_emit(o, prefix);
    rt_emit_repeat(o, '0', zpad);
    while (n > 0)
        rt_emit(o, digits[--n]);
}

static void rt_put_pointer(struct rt_out *o, const void *p, int width, int left)
{
    char digits[24];
    const char *alphabet = "0123456789abcdef";
    uintptr_t value = (uintptr_t)p;
    int n = 0;
    int pad;

    do {
        digits[n++] = alphabet[(unsigned)(value % 16u)];
        value /= 16u;
    } while (value != 0);
    pad = width - (n + 2);
    if (pad < 0)
        pad = 0;
    if (!left)
        rt_emit_repeat(o, ' ', pad);
    rt_emit(o, '0');
    rt_emit(o, 'x');
    while (n > 0)
        rt_emit(o, digits[--n]);
    if (left)
        rt_emit_repeat(o, ' ', pad);
}

static int rt_vformat(struct rt_out *o, const char *fmt, va_list ap) {
    while (fmt && *fmt) {
        int left;
        int zero;
        int plus;
        int width;
        int prec;
        int lenmod;
        char c = *fmt++;

        if (c != '%') {
            rt_emit(o, c);
            continue;
        }
        if (*fmt == '%') {
            rt_emit(o, '%');
            fmt++;
            continue;
        }

        left = 0;
        zero = 0;
        plus = 0;
        while (*fmt == '-' || *fmt == '0' || *fmt == '+') {
            if (*fmt == '-')
                left = 1;
            else if (*fmt == '0')
                zero = 1;
            else
                plus = 1;
            fmt++;
        }
        width = 0;
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9')
                prec = prec * 10 + (*fmt++ - '0');
        }
        lenmod = 0;
        if (*fmt == 'l') {
            lenmod = 1;
            fmt++;
            if (*fmt == 'l') {
                lenmod = 2;
                fmt++;
            }
        } else if (*fmt == 'z') {
            lenmod = 3;
            fmt++;
        }

        c = *fmt ? *fmt++ : 0;
        switch (c) {
        case 'd':
        case 'i': {
            int64_t sv;
            if (lenmod == 2)
                sv = va_arg(ap, long long);
            else if (lenmod == 1)
                sv = va_arg(ap, long);
            else
                sv = va_arg(ap, int);
            if (sv < 0)
                rt_put_unsigned(o, (uint64_t)(0u - (uint64_t)sv), 10, 0,
                                width, prec, zero, left, 0, 1);
            else
                rt_put_unsigned(o, (uint64_t)sv, 10, 0, width, prec, zero,
                                left, plus, 0);
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            uint64_t uv;
            unsigned base = (c == 'o') ? 8u : ((c == 'u') ? 10u : 16u);
            if (lenmod == 2)
                uv = va_arg(ap, unsigned long long);
            else if (lenmod == 1)
                uv = va_arg(ap, unsigned long);
            else
                uv = va_arg(ap, unsigned int);
            rt_put_unsigned(o, uv, base, c == 'X', width, prec, zero, left,
                            0, 0);
            break;
        }
        case 'p':
            rt_put_pointer(o, va_arg(ap, void *), width, left);
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            int n;
            int pad;
            if (!s)
                s = "(null)";
            n = prec >= 0 ? (int)strnlen(s, (size_t)prec) : (int)strlen(s);
            pad = width > n ? width - n : 0;
            if (!left)
                rt_emit_repeat(o, ' ', pad);
            rt_emit_str(o, s, n);
            if (left)
                rt_emit_repeat(o, ' ', pad);
            break;
        }
        case 'c': {
            char ch = (char)va_arg(ap, int);
            int pad = width > 1 ? width - 1 : 0;
            if (!left)
                rt_emit_repeat(o, ' ', pad);
            rt_emit(o, ch);
            if (left)
                rt_emit_repeat(o, ' ', pad);
            break;
        }
        default:
            break;
        }
    }
    return (int)o->len;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct rt_out o;

    o.buf = buf;
    o.cap = size;
    o.len = 0;
    o.fp = NULL;
    {
        int n = rt_vformat(&o, fmt, ap);
        if (buf && size > 0) {
            size_t k = o.len < size ? o.len : size - 1;
            buf[k] = 0;
        }
        return n;
    }
}

int vsprintf(char *buf, const char *fmt, va_list ap) {
    return vsnprintf(buf, (size_t)-1, fmt, ap);
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, (size_t)-1, fmt, ap);
    va_end(ap);
    return n;
}

int vfprintf(FILE *fp, const char *fmt, va_list ap) {
    struct rt_out o;

    if (!fp)
        return -1;
    o.buf = NULL;
    o.cap = 0;
    o.len = 0;
    o.fp = fp;
    return rt_vformat(&o, fmt, ap);
}

int vprintf(const char *fmt, va_list ap) {
    return vfprintf(rt_stdout(), fmt, ap);
}

int fprintf(FILE *fp, const char *fmt, ...) {
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vfprintf(fp, fmt, ap);
    va_end(ap);
    return n;
}

int printf(const char *fmt, ...) {
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vfprintf(rt_stdout(), fmt, ap);
    va_end(ap);
    return n;
}

/* ------------------------------------------------------------------------- */
/* POSIX low-level I/O                                                       */
/* ------------------------------------------------------------------------- */

static void rt_norm_path(const char *in, char *out, size_t cap) {
    const char *base;
    const char *p;
    size_t n = 0;

    if (!in || cap == 0) {
        if (cap)
            out[0] = 0;
        return;
    }
    if (((in[0] >= 'D' && in[0] <= 'G') || (in[0] >= 'd' && in[0] <= 'g')) && in[1] == ':') {
        char drv = in[0];
        if (drv >= 'a' && drv <= 'z')
            drv = (char)(drv - 'a' + 'A');
        p = in + 2;
        while (*p == '/' || *p == '\\')
            p++;
        if (cap < 4) {
            out[0] = 0;
            return;
        }
        out[n++] = drv;
        out[n++] = ':';
        out[n++] = '/';
        while (*p && n + 1 < cap) {
            char c = *p++;
            if (c == '\\')
                c = '/';
            if (c == '/' && n > 3 && out[n - 1] == '/')
                continue;
            out[n++] = c;
        }
        while (n > 3 && out[n - 1] == '/')
            n--;
        out[n] = 0;
        return;
    }
    if ((in[0] == 'C' || in[0] == 'c') && in[1] == ':') {
        in += 2;
        while (*in == '/' || *in == '\\')
            in++;
    }
    base = in;
    for (p = in; *p; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    while (base[0] == '.' && base[1] == '/')
        base += 2;
    while (*base && n < 15 && n + 1 < cap) {
        char c = *base++;
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        out[n++] = c;
    }
    out[n] = 0;
}

static void rt_sync_errno(int fallback) {
    int ke = sys_last_errno();
    errno = (ke > 0) ? ke : fallback;
}

int open(const char *path, int flags, ...) {
    char name[256];
    int fd;

    rt_norm_path(path, name, sizeof(name));
    if (!name[0]) {
        errno = EINVAL;
        return -1;
    }
    fd = sys_open_ex(name, (uint32_t)flags);
    if (fd < 0) {
        rt_sync_errno(ENOENT);
        return -1;
    }
    return fd + RT_FD_BASE;
}

int close(int fd) {
    if (fd < RT_FD_BASE)
        return 0;
    return sys_close(fd - RT_FD_BASE) < 0 ? -1 : 0;
}

ssize_t read(int fd, void *buf, size_t count) {
    if (count == 0)
        return 0;
    if (!buf) {
        errno = EFAULT;
        return -1;
    }
    if (fd == 0) {
        int c = sys_getchar();
        if (c < 0)
            return -1;
        *(unsigned char *)buf = (unsigned char)c;
        return 1;
    }
    if (fd < RT_FD_BASE) {
        errno = EBADF;
        return -1;
    }
    if (count > 0xFFFFu)
        count = 0xFFFFu;
    int r = sys_read(fd - RT_FD_BASE, buf, (uint32_t)count);
    if (r < 0)
        rt_sync_errno(EBADF);
    return (ssize_t)r;
}

ssize_t write(int fd, const void *buf, size_t count) {
    if (!buf)
        return -1;
    if (fd == STDOUT_FILENO || fd == STDERR_FILENO) {
        if (count > 0x10000u)
            count = 0x10000u;
        return (ssize_t)sys_write_bytes(buf, (uint32_t)count);
    }
    if (fd < RT_FD_BASE)
        return -1;
    if (count > 0xFFFFu)
        count = 0xFFFFu;
    int wr = sys_write(fd - RT_FD_BASE, buf, (uint32_t)count);
    if (wr < 0)
        rt_sync_errno(EIO);
    return (ssize_t)wr;
}

off_t lseek(int fd, off_t offset, int whence) {
    int r;

    if (fd < RT_FD_BASE)
        return -1;
    r = sys_seek(fd - RT_FD_BASE, (int32_t)offset, whence);
    return r < 0 ? -1 : (off_t)r;
}

int unlink(const char *path) {
    char name[256];

    rt_norm_path(path, name, sizeof(name));
    if (!name[0])
        return -1;
    if (sys_unlink(name) < 0) {
        rt_sync_errno(ENOENT);
        return -1;
    }
    return 0;
}

int remove(const char *path) {
    if (unlink(path) == 0)
        return 0;
    char name[256];
    rt_norm_path(path, name, sizeof(name));
    if (name[0] && sys_rmdir(name) == 0)
        return 0;
    return -1;
}

int rename(const char *oldpath, const char *newpath) {
    char on[256], nn[256];
    struct minios_stat st;
    char buf[128];
    int in, out;
    long left;

    if (!oldpath || !newpath) {
        errno = EINVAL;
        return -1;
    }
    rt_norm_path(oldpath, on, sizeof(on));
    rt_norm_path(newpath, nn, sizeof(nn));
    if (!on[0] || !nn[0]) {
        errno = EINVAL;
        return -1;
    }
    if (sys_rename(on, nn) == 0)
        return 0;
    char od = (on[1] == ':' && on[0] >= 'D' && on[0] <= 'G') ? on[0] : 'C';
    char nd = (nn[1] == ':' && nn[0] >= 'D' && nn[0] <= 'G') ? nn[0] : 'C';
    if (od == nd) {
        /* Same mount: the syscall failed for its own reason (ENOENT,
         * ENOTDIR, EBUSY...), so take the kernel's code. */
        rt_sync_errno(EIO);
        return -1;
    }
    if (sys_stat_file(on, &st) < 0) {
        rt_sync_errno(ENOENT);
        return -1;
    }
    if (st.kind == 4u) {
        errno = EISDIR;
        return -1;
    }
    in = sys_open_ex(on, 0);
    if (in < 0) {
        rt_sync_errno(ENOENT);
        return -1;
    }
    out = sys_open_ex(nn, MINIOS_O_CREAT | MINIOS_O_TRUNC | MINIOS_O_WRITE);
    if (out < 0) {
        rt_sync_errno(EIO);
        (void)sys_close(in);
        return -1;
    }
    left = (long)st.size;
    while (left > 0) {
        uint32_t chunk = (left > (long)sizeof(buf)) ? (uint32_t)sizeof(buf)
                                                    : (uint32_t)left;
        int n = sys_read(in, buf, chunk);
        int off = 0;
        if (n <= 0)
            break;
        while (off < n) {
            int w = sys_write(out, buf + off, (uint32_t)(n - off));
            if (w <= 0)
                break;
            off += w;
        }
        if (off < n) {
            left = -1;
            break;
        }
        left -= n;
    }
    (void)sys_close(in);
    (void)sys_close(out);
    if (left != 0) {
        rt_sync_errno(EIO);
        (void)sys_unlink(nn);
        return -1;
    }
    if (sys_unlink(on) < 0) {
        rt_sync_errno(EACCES);
        (void)sys_unlink(nn);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Program lifecycle                                                         */
/* ------------------------------------------------------------------------- */

static int rt_errno_value;

int *__rt_errno_location(void) {
    return &rt_errno_value;
}

int __rt_errno(void) {
    return rt_errno_value;
}

void rt_init(void) {
    rt_streams_init();
}

void rt_fini(void) {
    (void)fflush(NULL);
}

void exit(int status) {
    rt_fini();
    sys_exit_status((uint32_t)status);
}

void _Exit(int status) {
    sys_exit_status((uint32_t)status);
}

void abort(void) {
    sys_exit_status(134u);
}

/* ------------------------------------------------------------------------- */
/* 64-bit compiler helpers (kept out of the optimizer)                       */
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

uint64_t __ashldi3(uint64_t a, int b) {
    union { uint64_t u; struct { uint32_t lo, hi; } p; } v, r;
    v.u = a;
    if (b <= 0)
        return a;
    if (b >= 64)
        return 0;
    if (b >= 32) {
        r.p.lo = 0;
        r.p.hi = v.p.lo << (unsigned)(b - 32);
    } else {
        r.p.lo = v.p.lo << (unsigned)b;
        r.p.hi = (v.p.hi << (unsigned)b) | (v.p.lo >> (unsigned)(32 - b));
    }
    return r.u;
}

uint64_t __lshrdi3(uint64_t a, int b) {
    union { uint64_t u; struct { uint32_t lo, hi; } p; } v, r;
    v.u = a;
    if (b <= 0)
        return a;
    if (b >= 64)
        return 0;
    if (b >= 32) {
        r.p.hi = 0;
        r.p.lo = v.p.hi >> (unsigned)(b - 32);
    } else {
        r.p.hi = v.p.hi >> (unsigned)b;
        r.p.lo = (v.p.lo >> (unsigned)b) | (v.p.hi << (unsigned)(32 - b));
    }
    return r.u;
}

int64_t __ashrdi3(int64_t a, int b) {
    union { int64_t s; uint64_t u; struct { uint32_t lo; int32_t hi; } p; } v, r;
    v.s = a;
    if (b <= 0)
        return a;
    if (b >= 64) {
        uint32_t fill = (v.p.hi < 0) ? 0xFFFFFFFFu : 0u;
        r.p.lo = fill;
        r.p.hi = (int32_t)fill;
        return r.s;
    }
    if (b >= 32) {
        r.p.hi = (v.p.hi < 0) ? -1 : 0;
        r.p.lo = (uint32_t)(v.p.hi >> (b - 32));
    } else {
        r.p.hi = v.p.hi >> b;
        r.p.lo = (v.p.lo >> (unsigned)b) | ((uint32_t)v.p.hi << (unsigned)(32 - b));
    }
    return r.s;
}

#if defined(__clang__)
#pragma clang optimize on
#endif
