/* MiniOS MiniCC shared runtime - freestanding <assert.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_ASSERT_H
#define MINICC_RT_ASSERT_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_ASSERT_H__ 202311L

#ifndef NULL
#define NULL ((void *)0)
#endif

void abort(void) __attribute__((noreturn));

#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
#define assert(expr) ((expr) ? (void)0 : abort())
#endif

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_ASSERT_H */
