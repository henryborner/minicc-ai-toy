/* MiniOS MiniCC shared runtime - printf family, POSIX I/O and FILE streams.
 * 100% original MIT code.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include "rt_syscall.h"

static void rt_norm_path(const char *in, char *out, size_t cap);

#define RT_FD_BASE 3

#define RT_F_READ    0x01u
#define RT_F_WRITE   0x02u
#define RT_F_EOF     0x04u
#define RT_F_ERR     0x08u
#define RT_F_LINEBUF 0x10u
#define RT_F_UNBUF   0x20u
#define RT_F_HEAP    0x40u
#define RT_F_STATIC  0x80u

#define RT_STREAM_BUF 128u
#define RT_FILE_PUSH  16u

struct rt_file {
    int fd; /* -1 stdin, -2 stdout, -3 stderr, >=RT_FD_BASE POSIX fd */
    unsigned flags;
    unsigned upush_n;                  /* pending ungetc() bytes */
    unsigned char upush[RT_FILE_PUSH]; /* LIFO pushback stack, top last */
    unsigned blen;
    unsigned char buf[RT_STREAM_BUF];
    struct rt_file *next;
};

static struct rt_file rt_stdin_file = {
    .fd = -1, .flags = RT_F_READ | RT_F_STATIC
};
static struct rt_file rt_stdout_file = {
    .fd = -2, .flags = RT_F_WRITE | RT_F_STATIC | RT_F_LINEBUF
};
static struct rt_file rt_stderr_file = {
    .fd = -3, .flags = RT_F_WRITE | RT_F_STATIC | RT_F_UNBUF
};
FILE *stdin = &rt_stdin_file;
FILE *stdout = &rt_stdout_file;
FILE *stderr = &rt_stderr_file;
static struct rt_file *rt_streams;
static int rt_streams_ready;

static void rt_streams_init(void) {
    if (rt_streams_ready)
        return;
    rt_streams_ready = 1;
    rt_stdin_file.next = &rt_stdout_file;
    rt_stdout_file.next = &rt_stderr_file;
    rt_stderr_file.next = NULL;
    rt_streams = &rt_stdin_file;
}

FILE *rt_stdin(void) {
    rt_streams_init();
    return stdin;
}

FILE *rt_stdout(void) {
    rt_streams_init();
    return stdout;
}

FILE *rt_stderr(void) {
    rt_streams_init();
    return stderr;
}

static int rt_raw_fd(FILE *fp) {
    if (!fp || fp->fd < RT_FD_BASE)
        return -1;
    return fp->fd - RT_FD_BASE;
}

static int rt_in_char(FILE *fp) {
    if (fp->fd == -1) {
        int c = sys_getchar();
        if (c < 0)
            return -1;
        return c & 0xFF;
    }
    unsigned char ch = 0;
    int n = sys_read(rt_raw_fd(fp), &ch, 1);
    if (n <= 0)
        return -1;
    return (int)ch;
}

static int rt_out_raw(FILE *fp, const void *buf, unsigned len) {
    if (fp->fd == -2 || fp->fd == -3)
        return sys_write_bytes(buf, len);
    return sys_write(rt_raw_fd(fp), buf, len);
}

static int rt_flush(FILE *fp) {
    if (!fp || !(fp->flags & RT_F_WRITE) || fp->blen == 0)
        return 0;

    unsigned done = 0;
    while (done < fp->blen) {
        int n = rt_out_raw(fp, fp->buf + done, fp->blen - done);
        if (n <= 0) {
            /* Keep only the bytes that were never accepted, so a retry does
             * not re-emit data that already reached the device. */
            if (done > 0) {
                memmove(fp->buf, fp->buf + done, fp->blen - done);
                fp->blen -= done;
            }
            fp->flags |= RT_F_ERR;
            return -1;
        }
        done += (unsigned)n;
    }
    fp->blen = 0;
    return 0;
}

int fputc(int c, FILE *fp) {
    if (!fp || !(fp->flags & RT_F_WRITE))
        return EOF;

    if (fp->blen >= RT_STREAM_BUF) {
        if (rt_flush(fp) < 0)
            return EOF;
    }
    fp->buf[fp->blen++] = (unsigned char)c;
    if (fp->blen >= RT_STREAM_BUF || (fp->flags & RT_F_UNBUF) ||
        ((fp->flags & RT_F_LINEBUF) && c == '\n')) {
        if (rt_flush(fp) < 0)
            return EOF;
    }
    return (int)(unsigned char)c;
}

int putc(int c, FILE *fp) {
    return fputc(c, fp);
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

int puts(const char *s) {
    if (fputs(s, rt_stdout()) == EOF)
        return EOF;
    if (fputc('\n', rt_stdout()) == EOF)
        return EOF;
    return 0;
}

int putchar(int c) {
    return fputc(c, rt_stdout());
}

int fgetc(FILE *fp) {
    if (!fp || !(fp->flags & RT_F_READ))
        return EOF;
    if (fp->upush_n > 0)
        return (int)fp->upush[--fp->upush_n];
    if (fp->flags & RT_F_WRITE)
        (void)rt_flush(fp);

    int c = rt_in_char(fp);
    if (c < 0) {
        fp->flags |= RT_F_EOF;
        return EOF;
    }
    return c;
}

int getc(FILE *fp) {
    return fgetc(fp);
}

int ungetc(int c, FILE *fp) {
    if (!fp || c == EOF || !(fp->flags & RT_F_READ))
        return EOF;
    if (fp->upush_n >= RT_FILE_PUSH)
        return EOF;
    fp->upush[fp->upush_n++] = (unsigned char)c;
    fp->flags &= ~RT_F_EOF;
    return c & 0xFF;
}

int getchar(void) {
    return fgetc(rt_stdin());
}

char *fgets(char *s, int size, FILE *fp) {
    if (!s || size <= 0 || !fp)
        return NULL;
    int i = 0;
    while (i < size - 1) {
        int c = fgetc(fp);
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
    if (!ptr || !fp || !(fp->flags & RT_F_READ) || size == 0 || nmemb == 0)
        return 0;
    if (nmemb > (size_t)0xFFFFFFFFu / size)
        return 0;

    size_t total = size * nmemb;
    if (fp->flags & RT_F_WRITE)
        (void)rt_flush(fp);

    unsigned char *dst = (unsigned char *)ptr;
    size_t got = 0;

    while (fp->upush_n > 0 && got < total)
        dst[got++] = fp->upush[--fp->upush_n];

    if (fp->fd == -1) {
        /* The MiniOS console has no EOF; return a short read of one byte. */
        if (got < total) {
            int c = rt_in_char(fp);
            if (c < 0)
                fp->flags |= RT_F_EOF;
            else
                dst[got++] = (unsigned char)c;
        }
        return got / size;
    }

    while (got < total) {
        size_t chunk = total - got;
        if (chunk > 0xFFFFu)
            chunk = 0xFFFFu;
        int n = sys_read(rt_raw_fd(fp), dst + got, (uint32_t)chunk);
        if (n <= 0) {
            if (n == 0)
                fp->flags |= RT_F_EOF;
            else
                fp->flags |= RT_F_ERR;
            break;
        }
        got += (size_t)n;
    }
    return got / size;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp) {
    if (!ptr || !fp || !(fp->flags & RT_F_WRITE) || size == 0 || nmemb == 0)
        return 0;
    if (nmemb > (size_t)0xFFFFFFFFu / size)
        return 0;

    size_t total = size * nmemb;
    const unsigned char *src = (const unsigned char *)ptr;
    for (size_t i = 0; i < total; i++) {
        if (fputc(src[i], fp) == EOF)
            return i / size;
    }
    return nmemb;
}

int fflush(FILE *fp) {
    if (fp) {
        fp->upush_n = 0;
        return rt_flush(fp);
    }

    rt_streams_init();
    int rc = 0;
    for (FILE *p = rt_streams; p; p = p->next) {
        p->upush_n = 0;
        if (rt_flush(p) < 0)
            rc = EOF;
    }
    return rc;
}

int feof(FILE *fp) {
    return fp ? (int)((fp->flags & RT_F_EOF) != 0) : 0;
}

int ferror(FILE *fp) {
    return fp ? (int)((fp->flags & RT_F_ERR) != 0) : 0;
}

void clearerr(FILE *fp) {
    if (fp)
        fp->flags &= ~(RT_F_EOF | RT_F_ERR);
}

int fileno(FILE *fp) {
    if (!fp)
        return -1;
    if (fp->fd == -1)
        return STDIN_FILENO;
    if (fp->fd == -2)
        return STDOUT_FILENO;
    if (fp->fd == -3)
        return STDERR_FILENO;
    return fp->fd;
}

int fseek(FILE *fp, long offset, int whence) {
    if (!fp || rt_raw_fd(fp) < 0)
        return -1;
    if (fp->flags & RT_F_WRITE)
        (void)rt_flush(fp);
    fp->flags &= ~RT_F_EOF;
    fp->upush_n = 0;
    int r = sys_seek(rt_raw_fd(fp), (int32_t)offset, whence);
    return r < 0 ? -1 : 0;
}

long ftell(FILE *fp) {
    if (!fp || rt_raw_fd(fp) < 0)
        return -1;
    if (fp->flags & RT_F_WRITE)
        (void)rt_flush(fp);
    int r = sys_seek(rt_raw_fd(fp), 0, SEEK_CUR);
    if (r < 0)
        return -1;
    if (fp->upush_n > 0 && (long)r >= (long)fp->upush_n)
        r -= (int)fp->upush_n;
    return (long)r;
}

void rewind(FILE *fp) {
    if (!fp)
        return;
    (void)fseek(fp, 0, SEEK_SET);
    clearerr(fp);
}

int fgetpos(FILE *fp, fpos_t *pos) {
    long p;

    if (!fp || !pos)
        return -1;
    p = ftell(fp);
    if (p < 0)
        return -1;
    *pos = (fpos_t)p;
    return 0;
}

int fsetpos(FILE *fp, const fpos_t *pos) {
    if (!fp || !pos)
        return -1;
    if (fseek(fp, (long)*pos, SEEK_SET) != 0)
        return -1;
    fp->upush_n = 0;
    return 0;
}

static void rt_register(FILE *fp) {
    rt_streams_init();
    fp->next = rt_streams;
    rt_streams = fp;
}

static void rt_unregister(FILE *fp) {
    FILE **pp = &rt_streams;
    while (*pp) {
        if (*pp == fp) {
            *pp = fp->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

FILE *fopen(const char *path, const char *mode) {
    if (!path || !mode)
        return NULL;

    int mflags;
    unsigned fflags;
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

    for (const char *p = mode + 1; *p; p++) {
        if (*p == '+') {
            fflags |= RT_F_READ | RT_F_WRITE;
            mflags |= O_WRITE;
        }
    }

    /* C11 7.21.5.3: 'x' with 'w' is an exclusive create that fails if the
     * file already exists (and must not truncate it). */
    if (mode[0] == 'w') {
        for (const char *p = mode + 1; *p; p++) {
            if (*p == 'x') {
                char name[256];
                struct minios_stat st;
                rt_norm_path(path, name, sizeof(name));
                if (name[0] && sys_stat_file(name, &st) == 0) {
                    errno = EEXIST;
                    return NULL;
                }
                break;
            }
        }
    }

    int fd = open(path, mflags);
    if (fd < 0)
        return NULL;

    FILE *fp = (FILE *)malloc(sizeof(*fp));
    if (!fp) {
        (void)close(fd);
        return NULL;
    }

    memset(fp, 0, sizeof(*fp));
    fp->fd = fd;
    fp->flags = fflags | RT_F_HEAP;
    fp->upush_n = 0;
    rt_register(fp);
    return fp;
}

int fclose(FILE *fp) {
    if (!fp)
        return EOF;

    int flush_err = (rt_flush(fp) == EOF);
    int fd = rt_raw_fd(fp);
    int rc = flush_err ? EOF : 0;

    /* Console streams use fd -1/-2/-3, so rt_raw_fd() only ever reports a
     * real file descriptor here.  Close it even for RT_F_STATIC streams. */
    if (fd >= 0) {
        if (sys_close(fd) < 0)
            rc = EOF;
    }
    rt_unregister(fp);
    fp->fd = -1;
    if (!(fp->flags & RT_F_STATIC)) {
        fp->flags = 0;
        free(fp);
    } else {
        fp->flags &= ~(RT_F_READ | RT_F_WRITE);
    }
    return rc;
}

FILE *freopen(const char *path, const char *mode, FILE *fp) {
    FILE *nf;
    struct rt_file tmp;
    struct rt_file *keep_next;
    unsigned keep_flags;
    int fd;

    if (!fp || !path || !mode)
        return NULL;

    /* Flush and close the old stream before touching path: reopening the same
     * file must not truncate it while buffered data is still pending. */
    if (rt_flush(fp) == EOF)
        return NULL;
    fd = rt_raw_fd(fp);
    if (fd >= 0 && sys_close(fd) < 0)
        return NULL;
    keep_flags = fp->flags;
    fp->fd = -1;
    fp->flags = keep_flags & (RT_F_STATIC | RT_F_HEAP);
    fp->upush_n = 0;

    nf = fopen(path, mode);
    if (!nf)
        return NULL;

    rt_unregister(nf);
    tmp = *nf;
    free(nf);

    keep_next = fp->next;
    *fp = tmp;
    fp->next = keep_next;
    fp->flags = (tmp.flags & ~RT_F_STATIC) |
                (keep_flags & (RT_F_STATIC | RT_F_HEAP));
    if (!(keep_flags & RT_F_STATIC))
        fp->flags |= RT_F_HEAP;
    fp->upush_n = 0;
    return fp;
}

int setvbuf(FILE *fp, char *buf, int mode, size_t size) {
    (void)buf;
    (void)size;
    if (!fp || (mode != _IOFBF && mode != _IOLBF && mode != _IONBF))
        return -1;
    if (fp->blen)
        (void)rt_flush(fp);
    fp->flags &= ~(RT_F_LINEBUF | RT_F_UNBUF);
    if (mode == _IOLBF)
        fp->flags |= RT_F_LINEBUF;
    else if (mode == _IONBF)
        fp->flags |= RT_F_UNBUF;
    return 0;
}

void setbuf(FILE *fp, char *buf) {
    if (buf)
        (void)setvbuf(fp, buf, _IOFBF, BUFSIZ);
    else
        (void)setvbuf(fp, NULL, _IONBF, 0);
}

void perror(const char *s) {
    FILE *fp = rt_stderr();
    int e = errno;

    if (s && *s) {
        fputs(s, fp);
        fputs(": ", fp);
    }
    fputs(strerror(e), fp);
    fputc('\n', fp);
}

int remove(const char *path) {
    return unlink(path);
}

static void rt_sync_errno(int fallback);

int rename(const char *oldpath, const char *newpath) {
    char on[256];
    char nn[256];
    struct minios_stat st;
    char buf[128];
    int in;
    int out;
    long left;

    rt_norm_path(oldpath, on, sizeof(on));
    rt_norm_path(newpath, nn, sizeof(nn));
    if (!on[0] || !nn[0]) {
        errno = EINVAL;
        return -1;
    }
    if (strcmp(on, nn) == 0) {
        if (sys_stat_file(on, &st) < 0) {
            errno = ENOENT;
            return -1;
        }
        return 0;
    }
    if (sys_stat_file(on, &st) < 0) {
        rt_sync_errno(ENOENT);
        return -1;
    }

    if (sys_rename(on, nn) == 0)
        return 0;
    /* Only fall back to copy+delete across volumes.  A failure on the same
     * volume is the answer (ENOENT/EISDIR/ENOTEMPTY/ENODEV/MOVED...): copying
     * there would run the copy loop against a directory or an unmounted
     * drive and report a misleading ENOENT/ENOSPC instead. */
    {
        char od = (on[1] == ':' && on[0] >= 'D' && on[0] <= 'G') ? on[0] : 'C';
        char nd = (nn[1] == ':' && nn[0] >= 'D' && nn[0] <= 'G') ? nn[0] : 'C';
        if (od == nd) {
            rt_sync_errno(EIO);
            return -1;
        }
    }
    if (st.kind == 4u) {          /* directories cannot be copied this way */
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
        (void)sys_close(in);
        rt_sync_errno(ENOSPC);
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
        (void)sys_unlink(nn);
        rt_sync_errno(EIO);
        return -1;
    }
    if (sys_unlink(on) < 0) {
        rt_sync_errno(EIO);
        return -1;
    }
    return 0;
}

void rt_run_atexit(void);

void rt_fini(void) {
    /* atexit handlers may print, so flush the streams after they run. */
    rt_run_atexit();
    (void)fflush(NULL);
}

/* ------------------------------------------------------------------------- */
/* MiniOS path normalization: keep uppercase D:/... paths intact (up to      */
/* cap-1 bytes) while normalizing C:/ and bare paths to 15-char flat names.  */
/* ------------------------------------------------------------------------- */

static void rt_norm_path(const char *in, char *out, size_t cap) {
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
        const char *p = in + 2;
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

    while (*in == '/' || (in[0] == '.' && in[1] == '/')) {
        if (*in == '/')
            in++;
        else
            in += 2;
    }

    const char *base = in;
    for (const char *p = in; *p; p++) {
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

/* ------------------------------------------------------------------------- */
/* POSIX low-level I/O                                                       */
/* ------------------------------------------------------------------------- */

static void rt_sync_errno(int fallback) {
    int ke = sys_last_errno();
    errno = (ke > 0) ? ke : fallback;
}

int open(const char *path, int flags, ...) {
    char name[256];
    rt_norm_path(path, name, sizeof(name));
    if (!name[0]) {
        errno = EINVAL;
        return -1;
    }
    int fd = sys_open_ex(name, (uint32_t)flags);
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
    if (!buf)
        return -1;
    if (count == 0)
        return 0;
    if (fd == 0) {
        int c = sys_getchar();
        if (c < 0)
            return -1;
        *(unsigned char *)buf = (unsigned char)c;
        return 1;
    }
    if (fd < RT_FD_BASE)
        return -1;
    if (count > 0xFFFFu)
        count = 0xFFFFu;
    int rr = sys_read(fd - RT_FD_BASE, buf, (uint32_t)count);
    if (rr < 0)
        rt_sync_errno(EBADF);
    return (ssize_t)rr;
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
    if (fd < RT_FD_BASE)
        return -1;
    int r = sys_seek(fd - RT_FD_BASE, (int32_t)offset, whence);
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

/* ------------------------------------------------------------------------- */
/* printf family                                                             */
/* ------------------------------------------------------------------------- */

struct rt_out {
    char *buf;
    size_t cap;
    size_t len;
    FILE *fp;
};

static void rt_out_char(struct rt_out *o, char c) {
    if (o->fp) {
        (void)fputc((unsigned char)c, o->fp);
    } else if (o->buf) {
        if (o->len < o->cap)
            o->buf[o->len] = c;
    }
    o->len++;
}

static void rt_out_repeat(struct rt_out *o, char c, int count) {
    while (count-- > 0)
        rt_out_char(o, c);
}

static int rt_utoa64(uint64_t value, unsigned base, int upper, char *dst) {
    const char *digits = upper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                               : "0123456789abcdefghijklmnopqrstuvwxyz";
    char rev[66];
    int n = 0;
    if (value == 0) {
        dst[0] = '0';
        return 1;
    }
    while (value) {
        rev[n++] = digits[value % base];
        value /= base;
    }
    for (int i = 0; i < n; i++)
        dst[i] = rev[n - 1 - i];
    return n;
}

static void rt_emit_number(struct rt_out *o, uint64_t value, unsigned base,
                           int upper, int negative, int plus, int space,
                           int alternate, int width, int precision, int left,
                           int zero) {
    char digits[66];
    int dlen;
    if (precision == 0 && value == 0)
        dlen = 0;
    else
        dlen = rt_utoa64(value, base, upper, digits);

    int zeros = (precision > dlen) ? precision - dlen : 0;
    /* ISO C 7.23.6.1: '#' with 'o' forces a leading '0' digit (a precision
     * bump is equivalent and composes correctly with width/zero padding). */
    if (alternate && base == 8 && zeros == 0 && (dlen == 0 || digits[0] != '0'))
        zeros = 1;
    char sign = negative ? '-' : plus ? '+' : space ? ' ' : 0;
    int sign_len = sign ? 1 : 0;
    const char *prefix = "";
    int prefix_len = 0;
    if (alternate && value != 0) {
        if (base == 16) {
            prefix = upper ? "0X" : "0x";
            prefix_len = 2;
        } else if (base == 2) {
            /* ISO C23 7.23.6.1: only a nonzero binary value is prefixed. */
            prefix = upper ? "0B" : "0b";
            prefix_len = 2;
        }
    }

    int total = sign_len + prefix_len + zeros + dlen;
    int pad = (width > total) ? width - total : 0;
    int zero_flag = zero && !left && precision < 0;

    if (!left && !zero_flag)
        rt_out_repeat(o, ' ', pad);
    if (sign)
        rt_out_char(o, sign);
    for (int i = 0; i < prefix_len; i++)
        rt_out_char(o, prefix[i]);
    if (zero_flag)
        rt_out_repeat(o, '0', pad);
    rt_out_repeat(o, '0', zeros);
    for (int i = 0; i < dlen; i++)
        rt_out_char(o, digits[i]);
    if (left)
        rt_out_repeat(o, ' ', pad);
}

/* ------------------------------------------------------------------------- */
/* floating-point formatting (M6a): %f %F %e %E %g %G                       */
/* ------------------------------------------------------------------------- */

#define RT_FMT_BODY 512
#define RT_FMT_PREC_MAX 128
#define RT_NLIMB 36   /* 36 * 9 = 324 decimal digits, enough for DBL_MAX */
#define RT_DIGMAX 320 /* exact integer digits of a double: at most 309 */

/* Build base-10^9 limbs (least significant first) of a 64-bit integer.
 * Shifting the bits in one at a time uses only 32-bit arithmetic, so no
 * 64-bit division helper (__udivdi3) is required. */
static int rt_u64_limbs(uint64_t v, uint32_t *d) {
    int n = 1, b;

    d[0] = 0;
    for (b = 63; b >= 0; b--) {
        uint32_t carry = (uint32_t)((v >> b) & 1u);
        int i;

        for (i = 0; i < n; i++) {
            uint32_t cur = (d[i] << 1) + carry;
            if (cur >= 1000000000u) {
                cur -= 1000000000u;
                carry = 1;
            } else {
                carry = 0;
            }
            d[i] = cur;
        }
        if (carry)
            d[n++] = carry;
    }
    return n;
}

/* Unpack base-10^9 limbs into MSB-first decimal digits. */
static int rt_unpack(const uint32_t *d, int n, char *dig) {
    char tmp[10];
    int i, len = 0;

    for (i = n - 1; i >= 0; i--) {
        uint32_t v = d[i];
        int t = 0, j;

        if (i == n - 1) {
            do {
                tmp[t++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            } while (v);
        } else {
            for (j = 0; j < 9; j++) {
                tmp[t++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            }
        }
        while (t > 0)
            dig[len++] = tmp[--t];
    }
    return len;
}

/* Multiply base-10^9 limbs by 2 or 4 (s == 1 or 2).  Every limb stays below
 * 4 * 10^9 + 3, so plain uint32_t arithmetic is sufficient. */
static void rt_limb_mul(uint32_t *d, int *np, int s) {
    uint32_t carry = 0;
    int i, n = *np;

    for (i = 0; i < n; i++) {
        uint32_t cur = (d[i] << s) + carry;
        carry = 0;
        while (cur >= 1000000000u) {
            cur -= 1000000000u;
            carry++;
        }
        d[i] = cur;
    }
    if (carry)
        d[n++] = carry;
    *np = n;
}

/* Multiply a base-2^32 fixed-point fraction by factor; return the carry. */
static uint32_t rt_frac_mul(uint32_t *f, int w, uint32_t factor) {
    uint32_t carry = 0;
    int i;

    for (i = 0; i < w; i++) {
        uint64_t cur = (uint64_t)f[i] * factor + carry;
        f[i] = (uint32_t)cur;
        carry = (uint32_t)(cur >> 32);
    }
    return carry;
}

static int rt_frac_nz(const uint32_t *f, int w) {
    int i;

    for (i = 0; i < w; i++)
        if (f[i])
            return 1;
    return 0;
}

/* Round dig[0..n-1] up by one unit in the last place, propagating carries. */
static void rt_round_carry(char *dig, int n, int *exp10) {
    int i = n - 1;

    while (i >= 0 && dig[i] == '9') {
        dig[i] = '0';
        i--;
    }
    if (i < 0) {
        for (i = n - 1; i > 0; i--)
            dig[i] = dig[i - 1];
        dig[0] = '1';
        (*exp10)++;
    } else {
        dig[i]++;
    }
}

/* Exact IEEE-754 binary-to-decimal conversion (Dragon4-style).
 *
 * The finite value is mant * 2^e2.  e2 >= 0 turns into an exact decimal
 * integer built in base 10^9; e2 < 0 keeps the exact dyadic fraction in
 * base-2^32 limbs and emits digits by repeated multiply-by-ten.  Only
 * integer arithmetic is used, so every digit is exact.
 *
 *   sig_mode == 0: %f.  arg is the requested fraction precision; every
 *                  integer digit is emitted and the fraction is rounded.
 *   sig_mode == 1: %e/%g.  arg is the requested significant-digit count. */
static void rt_dtoa(char *dig, int *ndp, int *exp10, uint64_t mant, int e2,
                    int arg, int sig_mode) {
    uint32_t limb[RT_NLIMB];
    int nd = 0, ex = 0, i;

    if (e2 >= 0) {
        int n = rt_u64_limbs(mant, limb);
        int len;

        for (i = 0; i < e2;) {
            int s = (e2 - i >= 2) ? 2 : 1;
            rt_limb_mul(limb, &n, s);
            i += s;
        }
        len = rt_unpack(limb, n, dig);
        ex = len - 1;
        if (!sig_mode) {
            nd = len; /* every integer digit is exact */
        } else {
            int sig = (arg < 1) ? 1 : arg;

            if (sig < len) {
                int guard = dig[sig] - '0';
                int sticky = 0;

                for (i = sig + 1; i < len; i++) {
                    if (dig[i] != '0') {
                        sticky = 1;
                        break;
                    }
                }
                if (guard > 5 ||
                    (guard == 5 &&
                     (sticky || ((dig[sig - 1] - '0') & 1))))
                    rt_round_carry(dig, sig, &ex);
                nd = sig;
            } else {
                nd = len;
            }
        }
    } else {
        int k = -e2;
        int w = (k + 31) >> 5;  /* 1..34 base-2^32 fraction words */
        int pad = (w << 5) - k; /* 0..31, exact binary fractions only */
        uint32_t frac[RT_NLIMB];
        uint64_t ipart = (k < 53) ? (mant >> k) : 0;
        uint64_t fbits = (k < 53) ? (mant & (((uint64_t)1 << k) - 1u))
                                  : mant;

        if (ipart) {
            int n = rt_u64_limbs(ipart, limb);
            nd = rt_unpack(limb, n, dig);
            ex = nd - 1;
        }
        for (i = 0; i < w; i++)
            frac[i] = 0;
        frac[0] = (uint32_t)(fbits << pad);
        if (w > 1)
            frac[1] = (pad == 0) ? (uint32_t)(fbits >> 32)
                                 : (uint32_t)(fbits >> (32 - pad));
        if (w > 2)
            frac[2] = (pad == 0) ? 0u : (uint32_t)(fbits >> (64 - pad));

        if (!ipart) {
            ex = -1;
            /* Skip whole groups of nine zero digits while the fraction is
             * far below 10^-9; the top two words being zero guarantees the
             * multiply cannot overflow. */
            while (frac[w - 1] == 0 && (w < 2 || frac[w - 2] == 0)) {
                rt_frac_mul(frac, w, 1000000000u);
                ex -= 9;
            }
            for (;;) {
                uint32_t c = rt_frac_mul(frac, w, 10u);

                if (c) {
                    dig[0] = (char)('0' + (int)c);
                    nd = 1;
                    break;
                }
                ex--;
            }
        }

        if (!sig_mode) {
            int want = ex + 1 + arg;
            int guard, sticky, up;

            if (want < 0) {
                dig[0] = '0';
                *ndp = 1;
                *exp10 = 0;
                return;
            }
            if (want == 0) {
                sticky = rt_frac_nz(frac, w);
                up = dig[0] > '5' || (dig[0] == '5' && sticky);
                if (up) {
                    dig[0] = '1';
                    ex = -arg;
                } else {
                    dig[0] = '0';
                    ex = 0;
                }
                *ndp = 1;
                *exp10 = ex;
                return;
            }
            while (nd < want)
                dig[nd++] = (char)('0' + (int)rt_frac_mul(frac, w, 10u));
            guard = (int)rt_frac_mul(frac, w, 10u);
            sticky = rt_frac_nz(frac, w);
            up = guard > 5 ||
                 (guard == 5 &&
                  (sticky || ((dig[want - 1] - '0') & 1)));
            if (up)
                rt_round_carry(dig, want, &ex);
            nd = want;
        } else {
            int want = (arg < 1) ? 1 : arg;
            int guard, sticky, up;

            if (want < nd) {
                guard = dig[want] - '0';
                sticky = rt_frac_nz(frac, w);
                for (i = want + 1; i < nd; i++) {
                    if (dig[i] != '0') {
                        sticky = 1;
                        break;
                    }
                }
            } else {
                while (nd < want)
                    dig[nd++] =
                        (char)('0' + (int)rt_frac_mul(frac, w, 10u));
                guard = (int)rt_frac_mul(frac, w, 10u);
                sticky = rt_frac_nz(frac, w);
            }
            up = guard > 5 ||
                 (guard == 5 &&
                  (sticky || ((dig[want - 1] - '0') & 1)));
            if (up)
                rt_round_carry(dig, want, &ex);
            nd = want;
        }
    }
    *ndp = nd;
    *exp10 = ex;
}

static void rt_emit_float(struct rt_out *o, double value, int conv, int width,
                          int precision, int left, int zero, int plus,
                          int space, int alternate) {
    char body[RT_FMT_BODY];
    char dig[RT_DIGMAX];
    union {
        double d;
        uint64_t u;
    } bits;
    int upper = (conv == 'F' || conv == 'E' || conv == 'G');
    int neg, expbits, p, nd = 0, ex = 0, blen = 0, i, special = 0;
    char sign;
    int total, pad, zero_flag;

    bits.d = value;
    neg = (int)(bits.u >> 63);
    expbits = (int)((bits.u >> 52) & 0x7FFu);

    if (precision < 0)
        precision = 6;
    if (precision > RT_FMT_PREC_MAX)
        precision = RT_FMT_PREC_MAX;
    p = precision;

    if (expbits == 0x7FF) {
        const char *w = (bits.u & 0x000FFFFFFFFFFFFFULL)
                            ? (upper ? "NAN" : "nan")
                            : (upper ? "INF" : "inf");
        while (*w && blen < RT_FMT_BODY - 1)
            body[blen++] = *w++;
        special = 1;
    } else if ((bits.u & 0x7FFFFFFFFFFFFFFFULL) == 0) {
        dig[0] = '0';
        nd = 1;
        ex = 0;
    } else {
        int be = (int)((bits.u >> 52) & 0x7FFu);
        uint64_t mant = bits.u & 0x000FFFFFFFFFFFFFULL;
        int e2;

        if (be == 0) {
            e2 = -1074; /* subnormal */
        } else {
            mant |= 1ULL << 52;
            e2 = be - 1075;
        }
        if (conv == 'f' || conv == 'F') {
            rt_dtoa(dig, &nd, &ex, mant, e2, p, 0);
        } else {
            int P = (p > 0) ? p : 1;
            int sig = (conv == 'e' || conv == 'E') ? p + 1 : P;

            rt_dtoa(dig, &nd, &ex, mant, e2, sig, 1);
        }
    }

    if (!special) {
        if (conv == 'f' || conv == 'F') {
            if (ex >= 0) {
                for (i = 0; i <= ex; i++) {
                    if (blen < RT_FMT_BODY)
                        body[blen++] = (i < nd) ? dig[i] : '0';
                }
                if (p > 0 || alternate) {
                    if (blen < RT_FMT_BODY)
                        body[blen++] = '.';
                }
                for (i = 1; i <= p; i++) {
                    int idx = ex + i;

                    if (blen < RT_FMT_BODY)
                        body[blen++] = (idx < nd) ? dig[idx] : '0';
                }
            } else {
                int z = -ex - 1;

                if (blen < RT_FMT_BODY)
                    body[blen++] = '0';
                if (p > 0 || alternate) {
                    if (blen < RT_FMT_BODY)
                        body[blen++] = '.';
                }
                for (i = 0; i < p; i++) {
                    int idx = i - z;

                    if (blen < RT_FMT_BODY)
                        body[blen++] =
                            (idx >= 0 && idx < nd) ? dig[idx] : '0';
                }
            }
        } else {
            int P = (p > 0) ? p : 1;

            if (conv == 'e' || conv == 'E' || ex < -4 || ex >= P) {
                int eprec = (conv == 'e' || conv == 'E') ? p : P - 1;
                int has_dot = (eprec > 0 || alternate);

                if (blen < RT_FMT_BODY)
                    body[blen++] = dig[0];
                if (has_dot) {
                    if (blen < RT_FMT_BODY)
                        body[blen++] = '.';
                }
                for (i = 1; i <= eprec; i++) {
                    if (blen < RT_FMT_BODY)
                        body[blen++] = (i < nd) ? dig[i] : '0';
                }
                if (!alternate && has_dot &&
                    (conv == 'g' || conv == 'G')) {
                    while (blen > 1 && body[blen - 1] == '0')
                        blen--;
                    if (blen > 0 && body[blen - 1] == '.')
                        blen--;
                }
                if (blen < RT_FMT_BODY)
                    body[blen++] = upper ? 'E' : 'e';
                {
                    int ee = ex < 0 ? -ex : ex;

                    if (blen < RT_FMT_BODY)
                        body[blen++] = (ex < 0) ? '-' : '+';
                    if (ee >= 100) {
                        if (blen < RT_FMT_BODY)
                            body[blen++] = (char)('0' + ee / 100);
                    }
                    if (blen < RT_FMT_BODY)
                        body[blen++] = (char)('0' + (ee / 10) % 10);
                    if (blen < RT_FMT_BODY)
                        body[blen++] = (char)('0' + ee % 10);
                }
            } else {
                int fprec = P - 1 - ex;
                int has_dot;

                if (fprec < 0)
                    fprec = 0;
                has_dot = (fprec > 0 || alternate);
                if (ex >= 0) {
                    for (i = 0; i <= ex; i++) {
                        if (blen < RT_FMT_BODY)
                            body[blen++] = (i < nd) ? dig[i] : '0';
                    }
                    if (has_dot) {
                        if (blen < RT_FMT_BODY)
                            body[blen++] = '.';
                    }
                    for (i = 1; i <= fprec; i++) {
                        int idx = ex + i;

                        if (blen < RT_FMT_BODY)
                            body[blen++] = (idx < nd) ? dig[idx] : '0';
                    }
                } else {
                    int z = -ex - 1;

                    if (blen < RT_FMT_BODY)
                        body[blen++] = '0';
                    if (has_dot) {
                        if (blen < RT_FMT_BODY)
                            body[blen++] = '.';
                    }
                    for (i = 0; i < fprec; i++) {
                        int idx = i - z;

                        if (blen < RT_FMT_BODY)
                            body[blen++] =
                                (idx >= 0 && idx < nd) ? dig[idx] : '0';
                    }
                }
                if (!alternate && has_dot) {
                    while (blen > 1 && body[blen - 1] == '0')
                        blen--;
                    if (blen > 0 && body[blen - 1] == '.')
                        blen--;
                }
            }
        }
    }

    sign = neg ? '-' : plus ? '+' : space ? ' ' : 0;
    total = blen + (sign ? 1 : 0);
    pad = (width > total) ? width - total : 0;
    zero_flag = zero && !left && !special;
    if (!left && !zero_flag)
        rt_out_repeat(o, ' ', pad);
    if (sign)
        rt_out_char(o, sign);
    if (zero_flag)
        rt_out_repeat(o, '0', pad);
    for (i = 0; i < blen; i++)
        rt_out_char(o, body[i]);
    if (left)
        rt_out_repeat(o, ' ', pad);
}

static int rt_vformat(struct rt_out *o, const char *fmt, va_list ap) {
    while (*fmt) {
        char ch = *fmt++;
        if (ch != '%') {
            rt_out_char(o, ch);
            continue;
        }
        if (*fmt == '%') {
            rt_out_char(o, '%');
            fmt++;
            continue;
        }

        int left = 0, zero = 0, plus = 0, space = 0, alternate = 0;
        for (;;) {
            ch = *fmt;
            if (ch == '-')
                left = 1;
            else if (ch == '0')
                zero = 1;
            else if (ch == '+')
                plus = 1;
            else if (ch == ' ')
                space = 1;
            else if (ch == '#')
                alternate = 1;
            else
                break;
            fmt++;
        }

        int width = 0;
        if (*fmt == '*') {
            fmt++;
            int w = va_arg(ap, int);
            if (w < 0) {
                left = 1;
                w = -w;
            }
            width = w;
        } else {
            while (*fmt >= '0' && *fmt <= '9') {
                width = width * 10 + (*fmt - '0');
                fmt++;
            }
        }

        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            precision = 0;
            if (*fmt == '*') {
                fmt++;
                int p = va_arg(ap, int);
                precision = (p < 0) ? -1 : p;
            } else {
                while (*fmt >= '0' && *fmt <= '9') {
                    precision = precision * 10 + (*fmt - '0');
                    fmt++;
                }
            }
        }

        int lcount = 0;
        int hcount = 0;
        /* ISO C23 7.23.6.1: wN / wfN length modifiers.  w8 -> hh,
         * w16 -> h, w32 -> natural int/double width, w64 -> ll. */
        if (*fmt == 'w') {
            const char *save = fmt;
            int is_fast = 0;
            int w = 0;

            fmt++;
            if (*fmt == 'f') {
                is_fast = 1;
                fmt++;
            }
            if (*fmt >= '0' && *fmt <= '9') {
                while (*fmt >= '0' && *fmt <= '9') {
                    w = w * 10 + (*fmt - '0');
                    fmt++;
                }
                /* int8_t/int_fast8_t are signed char, int_fast16_t is int,
                 * int_fast32_t is int and int_fast64_t is long long on this
                 * i386 target (see include/stdint.h). */
                if (w == 8) {
                    hcount = 2;
                } else if (w == 16) {
                    if (!is_fast)
                        hcount = 1; /* int_fast16_t is a full 32-bit int */
                } else if (w == 64) {
                    lcount = 2;
                }
            } else {
                fmt = save;
            }
        }
        while (*fmt == 'l') {
            lcount++;
            fmt++;
        }
        if (*fmt == 'h') {
            hcount++;
            fmt++;
            if (*fmt == 'h') {
                hcount++;
                fmt++;
            }
        }
        if (*fmt == 'z' || *fmt == 't') {
            fmt++;
        } else if (*fmt == 'j') {
            lcount = 2; /* intmax_t / uintmax_t are 64-bit on this target */
            fmt++;
        }

        ch = *fmt;
        if (!ch)
            break;
        fmt++;

        switch (ch) {
        case 'd':
        case 'i': {
            long long sv;
            if (lcount >= 2)
                sv = va_arg(ap, long long);
            else if (lcount == 1)
                sv = (long long)va_arg(ap, long);
            else
                sv = (long long)va_arg(ap, int);
            if (hcount == 1)
                sv = (long long)(short)sv;
            else if (hcount >= 2)
                sv = (long long)(signed char)sv;
            uint64_t mag;
            if (sv < 0)
                mag = (uint64_t)(-(sv + 1)) + 1u;
            else
                mag = (uint64_t)sv;
            rt_emit_number(o, mag, 10, 0, sv < 0, plus, space, 0, width,
                           precision, left, zero);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o':
        case 'b':
        case 'B': {
            uint64_t uv;
            if (lcount >= 2)
                uv = va_arg(ap, unsigned long long);
            else if (lcount == 1)
                uv = (uint64_t)va_arg(ap, unsigned long);
            else
                uv = (uint64_t)va_arg(ap, unsigned int);
            if (hcount == 1)
                uv &= 0xFFFFu;
            else if (hcount >= 2)
                uv &= 0xFFu;
            unsigned base = (ch == 'o') ? 8u
                            : (ch == 'u') ? 10u
                            : (ch == 'b' || ch == 'B') ? 2u
                            : 16u;
            rt_emit_number(o, uv, base, ch == 'X' || ch == 'B', 0, 0, 0,
                           alternate, width, precision, left, zero);
            break;
        }
        case 'p': {
            void *p = va_arg(ap, void *);
            rt_emit_number(o, (uint64_t)(uintptr_t)p, 16, 0, 0, 0, 0, 1,
                           width, precision, left, zero);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            int pad = (width > 1) ? width - 1 : 0;
            if (!left)
                rt_out_repeat(o, ' ', pad);
            rt_out_char(o, c);
            if (left)
                rt_out_repeat(o, ' ', pad);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            int len;
            if (precision >= 0) {
                /* the argument may not be NUL-terminated that early */
                len = 0;
                while (len < precision && s[len])
                    len++;
            } else {
                len = (int)strlen(s);
            }
            int pad = (width > len) ? width - len : 0;
            if (!left)
                rt_out_repeat(o, ' ', pad);
            for (int i = 0; i < len; i++)
                rt_out_char(o, s[i]);
            if (left)
                rt_out_repeat(o, ' ', pad);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            double dv = va_arg(ap, double);
            rt_emit_float(o, dv, ch, width, precision, left, zero, plus,
                          space, alternate);
            break;
        }
        default:
            rt_out_char(o, '%');
            rt_out_char(o, ch);
            break;
        }
    }
    return (int)(o->len > (size_t)INT_MAX ? INT_MAX : o->len);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct rt_out o;
    o.buf = buf;
    o.cap = size ? size - 1 : 0;
    o.len = 0;
    o.fp = NULL;

    va_list copy;
    va_copy(copy, ap);
    int r = rt_vformat(&o, fmt, copy);
    va_end(copy);

    if (buf && size)
        buf[o.len < size ? o.len : size - 1] = 0;
    return r;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

int vsprintf(char *buf, const char *fmt, va_list ap) {
    struct rt_out o;
    o.buf = buf;
    o.cap = (size_t)-1;
    o.len = 0;
    o.fp = NULL;

    va_list copy;
    va_copy(copy, ap);
    int r = rt_vformat(&o, fmt, copy);
    va_end(copy);

    if (buf)
        buf[o.len] = 0;
    return r;
}

int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}

int vfprintf(FILE *fp, const char *fmt, va_list ap) {
    if (!fp)
        return -1;
    struct rt_out o;
    o.buf = NULL;
    o.cap = 0;
    o.len = 0;
    o.fp = fp;

    va_list copy;
    va_copy(copy, ap);
    int r = rt_vformat(&o, fmt, copy);
    va_end(copy);
    return r;
}

int fprintf(FILE *fp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(fp, fmt, ap);
    va_end(ap);
    return r;
}

int vprintf(const char *fmt, va_list ap) {
    return vfprintf(rt_stdout(), fmt, ap);
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(rt_stdout(), fmt, ap);
    va_end(ap);
    return r;
}

/* ------------------------------------------------------------------------- */
/* scanf family (M11a): vsscanf / sscanf / vfscanf / fscanf / scanf          */
/*                                                                           */
/* One clean character-level core scanner with a tiny pushback stack.  It    */
/* intentionally over-reads at most a couple of characters per conversion,   */
/* so sequential fscanf() calls on the same stream stay in sync.             */
/* ------------------------------------------------------------------------- */

#define RT_SCAN_EOF  (-1)
#define RT_SCAN_STOP (-2)
#define RT_SCAN_PUSH 16

double __rt_scale10(double v, int e);
double __rt_pow2i(int e);

struct rt_scan {
    FILE *fp;
    const char *str;
    size_t pos;
    int count;
    int npush;
    unsigned char push[RT_SCAN_PUSH];
};

enum {
    RT_LEN_NONE = 0,
    RT_LEN_HH,
    RT_LEN_H,
    RT_LEN_L,
    RT_LEN_LL,
    RT_LEN_Z,
    RT_LEN_LD
};

static void rt_scan_init_str(struct rt_scan *in, const char *s) {
    in->fp = NULL;
    in->str = s;
    in->pos = 0;
    in->count = 0;
    in->npush = 0;
}

static void rt_scan_init_file(struct rt_scan *in, FILE *fp) {
    in->fp = fp;
    in->str = NULL;
    in->pos = 0;
    in->count = 0;
    in->npush = 0;
}

static int rt_scan_get(struct rt_scan *in) {
    int c;

    if (in->npush > 0) {
        in->count++;
        return (int)in->push[--in->npush];
    }
    if (in->str) {
        if (in->str[in->pos] == 0)
            return RT_SCAN_EOF;
        c = (int)(unsigned char)in->str[in->pos++];
    } else {
        c = fgetc(in->fp);
        if (c == EOF)
            return RT_SCAN_EOF;
        c &= 0xFF;
    }
    in->count++;
    return c;
}

static void rt_scan_unget(struct rt_scan *in, int c) {
    if (c < 0 || in->npush >= RT_SCAN_PUSH)
        return;
    in->push[in->npush++] = (unsigned char)c;
    in->count--;
}

/* Field-width-limited read: RT_SCAN_STOP means the width is exhausted. */
static int rt_scan_getw(struct rt_scan *in, int *rem) {
    int c;

    if (rem && *rem == 0)
        return RT_SCAN_STOP;
    c = rt_scan_get(in);
    if (c >= 0 && rem && *rem > 0)
        (*rem)--;
    return c;
}

static void rt_scan_ungetw(struct rt_scan *in, int *rem, int c) {
    if (c < 0)
        return;
    if (rem && *rem >= 0)
        (*rem)++;
    rt_scan_unget(in, c);
}

static int rt_scan_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
           c == '\v';
}

static int rt_scan_digit(int c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 10;
    return -1;
}

/* Skip whitespace.  Returns RT_SCAN_EOF when the input ended. */
static int rt_scan_ws(struct rt_scan *in) {
    for (;;) {
        int c = rt_scan_get(in);
        if (c < 0)
            return RT_SCAN_EOF;
        if (!rt_scan_space(c)) {
            rt_scan_unget(in, c);
            return c;
        }
    }
}

/* Case-insensitive literal match; every consumed character is pushed back on
 * a mismatch so "inf" / "infinity" / "nan" detection stays lossless. */
static int rt_scan_word(struct rt_scan *in, int *rem, const char *word) {
    const char *w = word;

    while (*w) {
        int c = rt_scan_getw(in, rem);
        int a = c;
        int b = (int)(unsigned char)*w;
        if (a >= 'A' && a <= 'Z')
            a = a - 'A' + 'a';
        if (c < 0 || a != b) {
            rt_scan_ungetw(in, rem, c);
            while (w > word) {
                w--;
                rt_scan_ungetw(in, rem, (int)(unsigned char)*w);
            }
            return 0;
        }
        w++;
    }
    return 1;
}

/* 1 = converted, 0 = matching failure, RT_SCAN_EOF = input failure. */
static int rt_scan_int(struct rt_scan *in, int width, int base_req, int *negp,
                       unsigned long long *out) {
    int rem = (width > 0) ? width : -1;
    int base = base_req;
    int any = 0;
    int ovf = 0;
    int neg = 0;
    int c;
    int d;
    unsigned long long acc = 0;

    c = rt_scan_getw(in, &rem);
    if (c == RT_SCAN_EOF)
        return RT_SCAN_EOF;
    if (c == RT_SCAN_STOP)
        return 0;
    if (c == '+' || c == '-') {
        neg = (c == '-');
        c = rt_scan_getw(in, &rem);
        if (c == RT_SCAN_EOF)
            return RT_SCAN_EOF;
        if (c == RT_SCAN_STOP)
            return 0;
    }

    if (base == 0) {
        if (c == '0') {
            int c2 = rt_scan_getw(in, &rem);
            int want = 0;
            if (c2 == 'x' || c2 == 'X')
                want = 16;
            else if (c2 == 'b' || c2 == 'B')
                want = 2;
            if (want) {
                int c3 = rt_scan_getw(in, &rem);
                d = (c3 >= 0) ? rt_scan_digit(c3) : -1;
                if (d >= 0 && d < want) {
                    base = want;
                    c = c3;
                } else {
                    rt_scan_ungetw(in, &rem, c3);
                    rt_scan_ungetw(in, &rem, c2);
                    base = 8;
                }
            } else {
                rt_scan_ungetw(in, &rem, c2);
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16 || base == 2) {
        if (c == '0') {
            int c2 = rt_scan_getw(in, &rem);
            int prefix = (base == 16) ? (c2 == 'x' || c2 == 'X')
                                      : (c2 == 'b' || c2 == 'B');
            if (prefix) {
                int c3 = rt_scan_getw(in, &rem);
                d = (c3 >= 0) ? rt_scan_digit(c3) : -1;
                if (d >= 0 && d < base) {
                    c = c3;
                } else {
                    rt_scan_ungetw(in, &rem, c3);
                    rt_scan_ungetw(in, &rem, c2);
                }
            } else {
                rt_scan_ungetw(in, &rem, c2);
            }
        }
    }

    for (;;) {
        d = rt_scan_digit(c);
        if (d < 0 || d >= base) {
            rt_scan_ungetw(in, &rem, c);
            break;
        }
        any = 1;
        if (acc > (ULLONG_MAX - (unsigned long long)d) /
                      (unsigned long long)base)
            ovf = 1;
        else
            acc = acc * (unsigned long long)base + (unsigned long long)d;
        c = rt_scan_getw(in, &rem);
        if (c < 0)
            break;
    }

    if (!any)
        return 0;
    if (ovf)
        acc = ULLONG_MAX;
    *negp = neg;
    *out = acc;
    return 1;
}

static double rt_scan_inf(void) {
    union {
        uint64_t u;
        double d;
    } bits;
    bits.u = 0x7FF0000000000000ULL;
    return bits.d;
}

static double rt_scan_nan(void) {
    union {
        uint64_t u;
        double d;
    } bits;
    bits.u = 0x7FF8000000000000ULL;
    return bits.d;
}

/* 1 = converted, 0 = matching failure, RT_SCAN_EOF = input failure. */
static int rt_scan_float(struct rt_scan *in, int width, double *out) {
    int rem = (width > 0) ? width : -1;
    int neg = 0;
    int any = 0;
    int c;
    int d;

    c = rt_scan_getw(in, &rem);
    if (c == RT_SCAN_EOF)
        return RT_SCAN_EOF;
    if (c == RT_SCAN_STOP)
        return 0;
    if (c == '+' || c == '-') {
        neg = (c == '-');
        c = rt_scan_getw(in, &rem);
        if (c == RT_SCAN_EOF)
            return RT_SCAN_EOF;
        if (c == RT_SCAN_STOP)
            return 0;
    }

    if (c == 'i' || c == 'I') {
        if (rt_scan_word(in, &rem, "nf")) {
            (void)rt_scan_word(in, &rem, "inity");
            *out = neg ? -rt_scan_inf() : rt_scan_inf();
            return 1;
        }
        return 0;
    }
    if (c == 'n' || c == 'N') {
        if (rt_scan_word(in, &rem, "an")) {
            int p = rt_scan_getw(in, &rem);
            if (p == '(') {
                for (;;) {
                    p = rt_scan_getw(in, &rem);
                    if (p < 0 || p == ')')
                        break;
                }
            } else {
                rt_scan_ungetw(in, &rem, p);
            }
            *out = neg ? -rt_scan_nan() : rt_scan_nan();
            return 1;
        }
        return 0;
    }

    if (c == '0') {
        int c2 = rt_scan_getw(in, &rem);
        if (c2 == 'x' || c2 == 'X') {
            double m = 0.0;
            int exp2 = 0;
            int c3 = rt_scan_getw(in, &rem);

            for (;;) {
                d = (c3 >= 0) ? rt_scan_digit(c3) : -1;
                if (d < 0 || d >= 16)
                    break;
                m = m * 16.0 + (double)d;
                any = 1;
                c3 = rt_scan_getw(in, &rem);
            }
            if (c3 == '.') {
                c3 = rt_scan_getw(in, &rem);
                for (;;) {
                    d = (c3 >= 0) ? rt_scan_digit(c3) : -1;
                    if (d < 0 || d >= 16)
                        break;
                    m = m * 16.0 + (double)d;
                    exp2 -= 4;
                    any = 1;
                    c3 = rt_scan_getw(in, &rem);
                }
            }
            if (any) {
                if (c3 == 'p' || c3 == 'P') {
                    int esign = 1;
                    int pexp = 0;
                    int edig = 0;
                    int c4 = rt_scan_getw(in, &rem);
                    if (c4 == '+' || c4 == '-') {
                        esign = (c4 == '-') ? -1 : 1;
                        c4 = rt_scan_getw(in, &rem);
                    }
                    for (;;) {
                        d = (c4 >= 0) ? rt_scan_digit(c4) : -1;
                        if (d < 0 || d >= 10)
                            break;
                        if (pexp < 100000)
                            pexp = pexp * 10 + d;
                        edig = 1;
                        c4 = rt_scan_getw(in, &rem);
                    }
                    rt_scan_ungetw(in, &rem, c4);
                    if (edig)
                        exp2 += esign * pexp;
                } else {
                    rt_scan_ungetw(in, &rem, c3);
                }
                m = m * __rt_pow2i(exp2);
                *out = neg ? -m : m;
                return 1;
            }
            /* "0x" without any hexadecimal digit: the leading "0" is still a
             * valid decimal subject sequence. */
            rt_scan_ungetw(in, &rem, c3);
            rt_scan_ungetw(in, &rem, c2);
            c = '0';
        } else {
            rt_scan_ungetw(in, &rem, c2);
        }
    }

    {
        unsigned long long mant = 0;
        int ndig = 0;
        int exp10 = 0;
        int e10 = 0;
        int esign = 1;
        int edig = 0;
        double value;

        for (;;) {
            d = (c >= 0) ? rt_scan_digit(c) : -1;
            if (d < 0 || d >= 10)
                break;
            if (ndig < 19) {
                /* Leading zeros must not consume the 19-digit mantissa
                 * budget: "0.00000000000000000001" still needs full
                 * precision. */
                if (mant != 0 || d != 0)
                    ndig++;
                mant = mant * 10ULL + (unsigned long long)d;
            } else {
                exp10++;
            }
            any = 1;
            c = rt_scan_getw(in, &rem);
            if (c < 0)
                break;
        }
        if (c == '.') {
            c = rt_scan_getw(in, &rem);
            for (;;) {
                d = (c >= 0) ? rt_scan_digit(c) : -1;
                if (d < 0 || d >= 10)
                    break;
                if (mant == 0 && d == 0) {
                    exp10--;
                } else if (ndig < 19) {
                    mant = mant * 10ULL + (unsigned long long)d;
                    ndig++;
                    exp10--;
                }
                any = 1;
                c = rt_scan_getw(in, &rem);
                if (c < 0)
                    break;
            }
        }
        if (c == 'e' || c == 'E') {
            int c2 = rt_scan_getw(in, &rem);
            if (c2 == '+' || c2 == '-') {
                esign = (c2 == '-') ? -1 : 1;
                c2 = rt_scan_getw(in, &rem);
            }
            for (;;) {
                d = (c2 >= 0) ? rt_scan_digit(c2) : -1;
                if (d < 0 || d >= 10)
                    break;
                if (e10 < 100000)
                    e10 = e10 * 10 + d;
                edig = 1;
                c2 = rt_scan_getw(in, &rem);
                if (c2 < 0)
                    break;
            }
            if (edig)
                c = c2;
            else
                rt_scan_ungetw(in, &rem, c2);
        }
        rt_scan_ungetw(in, &rem, c);
        if (!any)
            return 0;
        value = __rt_scale10((double)mant, exp10 + (edig ? esign * e10 : 0));
        *out = neg ? -value : value;
        return 1;
    }
}

static int rt_vscan_core(struct rt_scan *in, const char *fmt, va_list ap) {
    int assigned = 0;
    int completed = 0;

    if (!fmt)
        return EOF;

    while (*fmt) {
        int ch = (int)(unsigned char)*fmt;

        if (rt_scan_space(ch)) {
            while (rt_scan_space((int)(unsigned char)*fmt))
                fmt++;
            (void)rt_scan_ws(in);
            continue;
        }

        if (ch != '%') {
            int c = rt_scan_get(in);
            if (c == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            if (c != ch) {
                rt_scan_unget(in, c);
                return assigned;
            }
            fmt++;
            continue;
        }

        fmt++;
        if (*fmt == '%') {
            int c = rt_scan_get(in);
            if (c == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            if (c != '%') {
                rt_scan_unget(in, c);
                return assigned;
            }
            fmt++;
            continue;
        }

        int suppress = 0;
        int width = 0;
        int len = RT_LEN_NONE;

        if (*fmt == '*') {
            suppress = 1;
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            if (width > 100000)
                width = 100000;
            fmt++;
        }
        if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') {
                len = RT_LEN_HH;
                fmt++;
            } else {
                len = RT_LEN_H;
            }
        } else if (*fmt == 'l') {
            fmt++;
            if (*fmt == 'l') {
                len = RT_LEN_LL;
                fmt++;
            } else {
                len = RT_LEN_L;
            }
        } else if (*fmt == 'z' || *fmt == 't') {
            len = RT_LEN_Z;
            fmt++;
        } else if (*fmt == 'j') {
            /* ISO C99: j is intmax_t/uintmax_t, which is 64-bit here. */
            len = RT_LEN_LL;
            fmt++;
        } else if (*fmt == 'L') {
            len = RT_LEN_LD;
            fmt++;
        } else if (*fmt == 'w') {
            /* ISO C23 7.23.6.2: wN / wfN input length modifiers. */
            const char *save = fmt;
            int w = 0;
            int is_float = 0;

            fmt++;
            if (*fmt == 'f') {
                is_float = 1;
                fmt++;
            }
            if (*fmt >= '0' && *fmt <= '9') {
                while (*fmt >= '0' && *fmt <= '9') {
                    w = w * 10 + (*fmt - '0');
                    fmt++;
                }
                if (w == 8)
                    len = RT_LEN_HH;
                else if (w == 16)
                    len = is_float ? RT_LEN_NONE : RT_LEN_H;
                else if (w == 32)
                    len = RT_LEN_NONE;
                else if (w == 64)
                    len = RT_LEN_LL;
            } else {
                fmt = save;
            }
        }

        ch = (int)(unsigned char)*fmt;
        if (!ch)
            break;
        fmt++;

        switch (ch) {
        case 'n':
            if (!suppress) {
                long long n = (long long)in->count;
                switch (len) {
                case RT_LEN_HH:
                    *va_arg(ap, signed char *) = (signed char)n;
                    break;
                case RT_LEN_H:
                    *va_arg(ap, short *) = (short)n;
                    break;
                case RT_LEN_L:
                    *va_arg(ap, long *) = (long)n;
                    break;
                case RT_LEN_LL:
                    *va_arg(ap, long long *) = n;
                    break;
                case RT_LEN_Z:
                    *va_arg(ap, size_t *) = (size_t)n;
                    break;
                default:
                    *va_arg(ap, int *) = (int)n;
                    break;
                }
            }
            break;

        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
        case 'b':
        case 'B':
        case 'p': {
            int base = (ch == 'd' || ch == 'u') ? 10
                       : (ch == 'o') ? 8
                       : (ch == 'b' || ch == 'B') ? 2
                       : 16;
            int neg = 0;
            unsigned long long uv = 0;
            int rc;

            if (rt_scan_ws(in) == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            rc = rt_scan_int(in, width, (ch == 'i') ? 0 : base, &neg, &uv);
            if (rc == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            if (rc == 0)
                return assigned;
            completed++;
            if (suppress)
                break;

            if (ch == 'p') {
                *va_arg(ap, void **) = (void *)(uintptr_t)uv;
            } else if (ch == 'd' || ch == 'i') {
                long long sv = neg ? (long long)(0ULL - uv) : (long long)uv;
                switch (len) {
                case RT_LEN_HH:
                    *va_arg(ap, signed char *) = (signed char)sv;
                    break;
                case RT_LEN_H:
                    *va_arg(ap, short *) = (short)sv;
                    break;
                case RT_LEN_L:
                    *va_arg(ap, long *) = (long)sv;
                    break;
                case RT_LEN_LL:
                    *va_arg(ap, long long *) = sv;
                    break;
                case RT_LEN_Z:
                    *va_arg(ap, int *) = (int)sv;
                    break;
                default:
                    *va_arg(ap, int *) = (int)sv;
                    break;
                }
            } else {
                unsigned long long v = neg ? 0ULL - uv : uv;
                switch (len) {
                case RT_LEN_HH:
                    *va_arg(ap, unsigned char *) = (unsigned char)v;
                    break;
                case RT_LEN_H:
                    *va_arg(ap, unsigned short *) = (unsigned short)v;
                    break;
                case RT_LEN_L:
                    *va_arg(ap, unsigned long *) = (unsigned long)v;
                    break;
                case RT_LEN_LL:
                    *va_arg(ap, unsigned long long *) = v;
                    break;
                case RT_LEN_Z:
                    *va_arg(ap, size_t *) = (size_t)v;
                    break;
                default:
                    *va_arg(ap, unsigned int *) = (unsigned int)v;
                    break;
                }
            }
            assigned++;
            break;
        }

        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            double dv = 0.0;
            int rc;

            if (rt_scan_ws(in) == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            rc = rt_scan_float(in, width, &dv);
            if (rc == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            if (rc == 0)
                return assigned;
            completed++;
            if (suppress)
                break;
            if (len == RT_LEN_L || len == RT_LEN_LD)
                *va_arg(ap, double *) = dv;
            else
                *va_arg(ap, float *) = (float)dv;
            assigned++;
            break;
        }

        case 'c': {
            int n = (width > 0) ? width : 1;
            char *dst = suppress ? NULL : va_arg(ap, char *);
            int i;

            for (i = 0; i < n; i++) {
                int c = rt_scan_get(in);
                if (c == RT_SCAN_EOF) {
                    if (completed == 0 && assigned == 0)
                        return EOF;
                    return assigned;
                }
                if (dst)
                    dst[i] = (char)c;
            }
            completed++;
            if (!suppress)
                assigned++;
            break;
        }

        case 's': {
            char *dst = suppress ? NULL : va_arg(ap, char *);
            int maxw = (width > 0) ? width : 0x7FFFFFF;
            int n = 0;
            int hit_eof = 0;

            if (rt_scan_ws(in) == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            for (;;) {
                if (n >= maxw)
                    break;
                int c = rt_scan_get(in);
                if (c == RT_SCAN_EOF) {
                    hit_eof = 1;
                    break;
                }
                if (rt_scan_space(c)) {
                    rt_scan_unget(in, c);
                    break;
                }
                if (dst)
                    dst[n] = (char)c;
                n++;
            }
            if (n == 0)
                return (hit_eof && completed == 0 && assigned == 0) ? EOF
                                                                  : assigned;
            if (dst)
                dst[n] = 0;
            completed++;
            if (!suppress)
                assigned++;
            break;
        }

        case '[': {
            unsigned char set[32];
            int invert = 0;
            int maxw = (width > 0) ? width : 0x7FFFFFF;
            int n = 0;
            int hit_eof = 0;
            int i;
            char *dst;

            for (i = 0; i < 32; i++)
                set[i] = 0;
            if (*fmt == '^') {
                invert = 1;
                fmt++;
            }
            if (*fmt == ']') {
                set[(int)(']' >> 3)] |= (unsigned char)(1u << (']' & 7));
                fmt++;
            }
            while (*fmt && *fmt != ']') {
                unsigned char lo = (unsigned char)*fmt++;
                unsigned char hi = lo;
                if (*fmt == '-' && fmt[1] && fmt[1] != ']') {
                    hi = (unsigned char)fmt[1];
                    fmt += 2;
                }
                for (i = (int)lo; i <= (int)hi; i++)
                    set[i >> 3] |= (unsigned char)(1u << (i & 7));
            }
            if (*fmt == ']')
                fmt++;

            dst = suppress ? NULL : va_arg(ap, char *);
            for (;;) {
                if (n >= maxw)
                    break;
                int c = rt_scan_get(in);
                int inset;
                if (c == RT_SCAN_EOF) {
                    hit_eof = 1;
                    break;
                }
                inset = (set[c >> 3] >> (c & 7)) & 1;
                if (invert)
                    inset = !inset;
                if (!inset) {
                    rt_scan_unget(in, c);
                    break;
                }
                if (dst)
                    dst[n] = (char)c;
                n++;
            }
            if (n == 0)
                return (hit_eof && completed == 0 && assigned == 0) ? EOF
                                                                  : assigned;
            if (dst)
                dst[n] = 0;
            completed++;
            if (!suppress)
                assigned++;
            break;
        }

        default: {
            int c = rt_scan_get(in);
            if (c == RT_SCAN_EOF) {
                if (completed == 0 && assigned == 0)
                    return EOF;
                return assigned;
            }
            if (c != ch) {
                rt_scan_unget(in, c);
                return assigned;
            }
            break;
        }
        }
    }
    return assigned;
}

static int rt_vscan(struct rt_scan *in, const char *fmt, va_list ap) {
    int rc = rt_vscan_core(in, fmt, ap);
    if (in->fp && in->npush > 0) {
        for (int i = 0; i < in->npush; i++)
            (void)ungetc((int)in->push[i], in->fp);
        in->npush = 0;
    }
    return rc;
}

int vsscanf(const char *s, const char *fmt, va_list ap) {
    struct rt_scan in;

    if (!s || !fmt)
        return EOF;
    rt_scan_init_str(&in, s);
    return rt_vscan(&in, fmt, ap);
}

int sscanf(const char *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(s, fmt, ap);
    va_end(ap);
    return r;
}

int vfscanf(FILE *fp, const char *fmt, va_list ap) {
    struct rt_scan in;

    if (!fp || !fmt)
        return EOF;
    rt_scan_init_file(&in, fp);
    return rt_vscan(&in, fmt, ap);
}

int fscanf(FILE *fp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(fp, fmt, ap);
    va_end(ap);
    return r;
}

int scanf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(rt_stdin(), fmt, ap);
    va_end(ap);
    return r;
}

int vscanf(const char *fmt, va_list ap) {
    return vfscanf(rt_stdin(), fmt, ap);
}

