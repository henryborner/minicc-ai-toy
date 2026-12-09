/* MiniOS MiniCC shared runtime - freestanding <stdio.h>
 * 100% original MIT code.
 *
 * stdio uses an opaque FILE and accessor functions for the three standard
 * streams.  Keeping every external symbol a function makes the same headers
 * usable by MiniCC, which resolves runtime symbols through rt_exports[].
 */
#ifndef MINICC_RT_STDIO_H
#define MINICC_RT_STDIO_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_STDIO_H__ 202311L

#include <stddef.h>
#include <stdarg.h>

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

typedef struct rt_file FILE;

#define EOF        (-1)
#define BUFSIZ     128
#define FILENAME_MAX 16

#define FOPEN_MAX  16
#define L_tmpnam   16
#define TMP_MAX    256

/* ISO C 7.21.2/7.21.5.6: buffering modes and the file position type. */
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2

typedef long fpos_t;

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

FILE *rt_stdin(void);
FILE *rt_stdout(void);
FILE *rt_stderr(void);

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

int printf(const char *fmt, ...);
int vprintf(const char *fmt, va_list ap);
int fprintf(FILE *fp, const char *fmt, ...);
int vfprintf(FILE *fp, const char *fmt, va_list ap);
int sprintf(char *buf, const char *fmt, ...);
int snprintf(char *buf, size_t size, const char *fmt, ...);
int vsprintf(char *buf, const char *fmt, va_list ap);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

int scanf(const char *fmt, ...);
int fscanf(FILE *fp, const char *fmt, ...);
int sscanf(const char *s, const char *fmt, ...);
int vfscanf(FILE *fp, const char *fmt, va_list ap);
int vsscanf(const char *s, const char *fmt, va_list ap);
int vscanf(const char *fmt, va_list ap);

int puts(const char *s);
int putchar(int c);
int getchar(void);

FILE *fopen(const char *path, const char *mode);
int fclose(FILE *fp);
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *fp);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp);
int fgetc(FILE *fp);
int getc(FILE *fp);
int ungetc(int c, FILE *fp);
char *fgets(char *s, int size, FILE *fp);
int fputc(int c, FILE *fp);
int putc(int c, FILE *fp);
int fputs(const char *s, FILE *fp);
int fseek(FILE *fp, long offset, int whence);
long ftell(FILE *fp);
void rewind(FILE *fp);
int fgetpos(FILE *fp, fpos_t *pos);
int fsetpos(FILE *fp, const fpos_t *pos);
int fflush(FILE *fp);
int feof(FILE *fp);
int ferror(FILE *fp);
void clearerr(FILE *fp);
int fileno(FILE *fp);

FILE *freopen(const char *path, const char *mode, FILE *fp);
int setvbuf(FILE *fp, char *buf, int mode, size_t size);
void setbuf(FILE *fp, char *buf);

void perror(const char *s);
int remove(const char *path);
int rename(const char *oldpath, const char *newpath);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_STDIO_H */
