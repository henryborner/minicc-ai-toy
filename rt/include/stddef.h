/* MiniOS MiniCC shared runtime - freestanding <stddef.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_STDDEF_H
#define MINICC_RT_STDDEF_H

#define __STDC_VERSION_STDDEF_H__ 202311L

typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
#ifndef __cplusplus
/* i386 MiniCC data model: wchar_t is a 4-byte signed UTF-32 code unit.
 * C++ has a built-in wchar_t; redefining it is an error. */
typedef int wchar_t;
#endif

/* ISO C23 7.21.1: the most restrictive fundamental alignment type. */
typedef union {
    long long __ll;
    double __d;
    void *__p;
} max_align_t;

/* C23 7.21: nullptr_t.  MiniCC exposes the underlying type keyword; host
 * C11 compilers that only use this header at build time do not need it. */
#ifdef __MINICC__
typedef __minicc_nullptr_t nullptr_t;
#endif

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

#define offsetof(type, member) __builtin_offsetof(type, member)

/* ISO C23 7.21.1: the `unreachable` macro.  MiniCC lowers the builtin to a
 * single i386 `ud2`; host/freestanding clang uses its own builtin. */
#ifdef __MINICC__
#define unreachable() (__minicc_unreachable())
#else
#define unreachable() (__builtin_unreachable())
#endif

#endif /* MINICC_RT_STDDEF_H */
