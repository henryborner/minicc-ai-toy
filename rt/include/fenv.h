/* MiniOS MiniCC shared runtime - freestanding <fenv.h> (ISO C23 7.6).
 * 100% original MIT code.
 *
 * Real i586 x87 floating-point environment.  The fenv_t layout is the exact
 * 28-byte protected-mode image produced by `fnstenv` / consumed by `fldenv`:
 *
 *   +0  control word (16)      +2  reserved
 *   +4  status word  (16)      +6  reserved
 *   +8  tag word     (16)      +10 reserved
 *   +12 instruction pointer (32)
 *   +16 instruction selector / opcode (32)
 *   +20 data pointer (32)
 *   +24 data selector (32)
 *
 * The x87 control word always keeps exception masks 0x003F set, so floating
 * point exceptions update the sticky status flags instead of trapping.  The
 * default environment is the MiniOS CW 0x027F: 53-bit precision, masked
 * exceptions and round-to-nearest.
 */
#ifndef MINICC_RT_FENV_H
#define MINICC_RT_FENV_H

#ifdef __cplusplus
extern "C" {
#endif


#define __STDC_VERSION_FENV_H__ 202311L

typedef unsigned short fexcept_t;
typedef unsigned short femode_t;

typedef struct {
    unsigned short cw, _p0, sw, _p1, tw, _p2;
    unsigned int ip, cs_op, dp, ds;
} fenv_t;

#define FE_INVALID   0x01
#define FE_DIVBYZERO 0x04
#define FE_OVERFLOW  0x08
#define FE_UNDERFLOW 0x10
#define FE_INEXACT   0x20
#define FE_ALL_EXCEPT 0x3D

#define FE_TONEAREST  0x0000
#define FE_DOWNWARD   0x0400
#define FE_UPWARD     0x0800
#define FE_TOWARDZERO 0x0C00

#define FE_DFL_ENV  ((const fenv_t *)(-1))
#define FE_DFL_MODE ((const femode_t *)(-1))

int feclearexcept(int excepts);
int fetestexcept(int excepts);
int feraiseexcept(int excepts);
int fesetexcept(int excepts);
int fegetexceptflag(fexcept_t *flagp, int excepts);
int fesetexceptflag(const fexcept_t *flagp, int excepts);
int fetestexceptflag(const fexcept_t *flagp, int excepts);
int fegetround(void);
int fesetround(int round);
int fegetenv(fenv_t *envp);
int feholdexcept(fenv_t *envp);
int fesetenv(const fenv_t *envp);
int feupdateenv(const fenv_t *envp);
int fegetmode(femode_t *modep);
int fesetmode(const femode_t *modep);

int __rt_flt_rounds(void);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_FENV_H */
