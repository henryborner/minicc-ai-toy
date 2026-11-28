/* MiniOS MiniCC shared runtime - freestanding <stdckdint.h> (ISO C23 7.20).
 * 100% original MIT code.
 *
 * MiniCC expands the three macros to its own checked-arithmetic builtins,
 * which lower to the exact 128-bit `__ckd_op` runtime helper.  Host clang
 * uses the equivalent overflow builtins.
 */
#ifndef MINICC_RT_STDCKDINT_H
#define MINICC_RT_STDCKDINT_H

#define __STDC_VERSION_STDCKDINT_H__ 202311L

#ifdef __MINICC__
#define ckd_add(R, A, B) __c23_ckd_add((R), (A), (B))
#define ckd_sub(R, A, B) __c23_ckd_sub((R), (A), (B))
#define ckd_mul(R, A, B) __c23_ckd_mul((R), (A), (B))
#else
#define ckd_add(R, A, B) __builtin_add_overflow((A), (B), (R))
#define ckd_sub(R, A, B) __builtin_sub_overflow((A), (B), (R))
#define ckd_mul(R, A, B) __builtin_mul_overflow((A), (B), (R))
#endif

#endif /* MINICC_RT_STDCKDINT_H */
