/* MiniOS MiniCC shared runtime - freestanding <setjmp.h> (ISO C23 7.13).
 * 100% original MIT code.
 *
 * jmp_buf stores the i386 callee-saved register set plus the caller's stack
 * pointer and the return address of the setjmp() call (see rt_setjmp.asm).
 */
#ifndef MINICC_RT_SETJMP_H
#define MINICC_RT_SETJMP_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_SETJMP_H__ 202311L

#ifndef NULL
#ifdef __cplusplus
#define NULL 0 /* C++: void* does not convert to T* implicitly */
#else
#define NULL ((void *)0)
#endif
#endif

typedef unsigned int jmp_buf[6];

int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int val);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_SETJMP_H */
