/* MiniOS MiniCC shared runtime - freestanding <stdarg.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_STDARG_H
#define MINICC_RT_STDARG_H

#define __STDC_VERSION_STDARG_H__ 202311L

#ifdef __MINICC__
/* MiniCC's own cdecl varargs: the one-argument C23 builtin computes the
 * address of the first variadic argument from the function's fixed
 * parameters.  The historical two-argument form is also accepted. */
typedef char *va_list;
typedef char *__gnuc_va_list;

#define va_start(ap, ...)  __builtin_va_start(ap)
#define va_end(ap)         ((void)0)
#define va_arg(ap, type)   (*(type *)((ap) += ((sizeof(type) + 3u) & ~3u), (ap) - ((sizeof(type) + 3u) & ~3u)))
#define va_copy(dst, src)  ((dst) = (src))
#else
/* Host Clang compiling the runtime sources with -std=c11: keep the standard
 * compiler builtins and the two-argument va_start spelling. */
typedef __builtin_va_list va_list;
typedef __builtin_va_list __gnuc_va_list;

#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap)         __builtin_va_end(ap)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_copy(dst, src)  __builtin_va_copy(dst, src)
#endif

#endif /* MINICC_RT_STDARG_H */
