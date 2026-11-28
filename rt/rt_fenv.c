/* MiniOS MiniCC shared runtime - real x87 hardware <fenv.h> (ISO C23 7.6).
 * 100% original MIT code.
 *
 * Every entry point drives the i586 x87 FPU directly:
 *   fnstenv / fldenv  save and restore the full 28-byte protected-mode
 *                     environment image (control, status, tag, pointers),
 *   fnstcw / fldcw    control word (rounding + precision + exception masks),
 *   fnstsw            status word (sticky exception flags),
 *   fnclex / fninit   clear exceptions / reset to the default environment.
 *
 * The control word always keeps the six exception masks (0x003F) set, so an
 * arithmetic exception only sets its sticky status bit.  Note that `fnstenv`
 * itself sets those mask bits as a side effect, which is harmless here.
 */
#include <fenv.h>

#if defined(__i386__) && !defined(__MINICC__)

#define RT_FENV_MASKS 0x003Fu
#define RT_FENV_ROUND 0x0C00u
#define RT_FENV_DEFAULT_CW 0x027Fu

static void rt_fenv_get(fenv_t *env)
{
    __asm__ __volatile__("fnstenv (%0)" : : "r"(env) : "memory");
}

static void rt_fenv_load(const fenv_t *env)
{
    __asm__ __volatile__("fldenv (%0)" : : "r"(env) : "memory");
}

static unsigned short rt_fenv_cw(void)
{
    unsigned short cw;

    __asm__ __volatile__("fnstcw (%0)" : : "r"(&cw) : "memory");
    return cw;
}

static void rt_fenv_set_cw(unsigned short cw)
{
    __asm__ __volatile__("fldcw (%0)" : : "r"(&cw) : "memory");
}

int feclearexcept(int excepts)
{
    fenv_t env;

    rt_fenv_get(&env);
    env.sw = (unsigned short)(env.sw & ~(unsigned short)(excepts & FE_ALL_EXCEPT));
    rt_fenv_load(&env);
    return 0;
}

int fetestexcept(int excepts)
{
    fenv_t env;

    rt_fenv_get(&env);
    return (int)(env.sw & (unsigned short)(excepts & FE_ALL_EXCEPT));
}

int feraiseexcept(int excepts)
{
    fenv_t env;

    rt_fenv_get(&env);
    env.sw = (unsigned short)(env.sw | (excepts & FE_ALL_EXCEPT));
    rt_fenv_load(&env);
    return 0;
}

int fesetexcept(int excepts)
{
    return feraiseexcept(excepts);
}

int fegetexceptflag(fexcept_t *flagp, int excepts)
{
    fenv_t env;

    if (!flagp)
        return -1;
    rt_fenv_get(&env);
    *flagp = (fexcept_t)(env.sw & (unsigned short)(excepts & FE_ALL_EXCEPT));
    return 0;
}

int fesetexceptflag(const fexcept_t *flagp, int excepts)
{
    fenv_t env;
    unsigned short mask;

    if (!flagp)
        return -1;
    mask = (unsigned short)(excepts & FE_ALL_EXCEPT);
    rt_fenv_get(&env);
    env.sw = (unsigned short)((env.sw & ~mask) | (*flagp & mask));
    rt_fenv_load(&env);
    return 0;
}

int fetestexceptflag(const fexcept_t *flagp, int excepts)
{
    if (!flagp)
        return 0;
    return (int)(*flagp & (unsigned short)(excepts & FE_ALL_EXCEPT));
}

int fegetround(void)
{
    return (int)(rt_fenv_cw() & RT_FENV_ROUND);
}

int fesetround(int round)
{
    unsigned short cw;

    if (round != FE_TONEAREST && round != FE_DOWNWARD &&
        round != FE_UPWARD && round != FE_TOWARDZERO)
        return -1;
    cw = (unsigned short)((rt_fenv_cw() & ~RT_FENV_ROUND) | (unsigned)round);
    rt_fenv_set_cw((unsigned short)(cw | RT_FENV_MASKS));
    return 0;
}

/* N3220 5.2.5.3.3: map the x87 rounding control to FLT_ROUNDS. */
int __rt_flt_rounds(void)
{
    switch (fegetround()) {
    case FE_TOWARDZERO:
        return 0;
    case FE_TONEAREST:
        return 1;
    case FE_UPWARD:
        return 2;
    case FE_DOWNWARD:
        return 3;
    default:
        return -1;
    }
}

int fegetenv(fenv_t *envp)
{
    if (!envp)
        return -1;
    rt_fenv_get(envp);
    /* fnstenv masked every exception as a side effect: load the identical
     * image back so fegetenv() leaves the environment untouched. */
    rt_fenv_load(envp);
    return 0;
}

int feholdexcept(fenv_t *envp)
{
    unsigned short cw;

    if (!envp)
        return -1;
    rt_fenv_get(envp);
    __asm__ __volatile__("fnclex" : : : "memory");
    cw = (unsigned short)(rt_fenv_cw() | RT_FENV_MASKS);
    rt_fenv_set_cw(cw);
    return 0;
}

int fesetenv(const fenv_t *envp)
{
    if (!envp)
        return -1;
    if (envp == FE_DFL_ENV) {
        __asm__ __volatile__("fninit" : : : "memory");
        rt_fenv_set_cw(RT_FENV_DEFAULT_CW);
        return 0;
    }
    rt_fenv_load(envp);
    return 0;
}

int feupdateenv(const fenv_t *envp)
{
    fenv_t saved;
    fenv_t env;

    if (!envp)
        return -1;
    rt_fenv_get(&saved);
    if (fesetenv(envp) != 0)
        return -1;
    rt_fenv_get(&env);
    env.sw = (unsigned short)(env.sw | (saved.sw & FE_ALL_EXCEPT));
    rt_fenv_load(&env);
    return 0;
}

int fegetmode(femode_t *modep)
{
    if (!modep)
        return -1;
    *modep = rt_fenv_cw();
    return 0;
}

int fesetmode(const femode_t *modep)
{
    unsigned short cw;

    if (!modep)
        return -1;
    cw = (modep == FE_DFL_MODE) ? (unsigned short)RT_FENV_DEFAULT_CW
                                : (unsigned short)*modep;
    rt_fenv_set_cw((unsigned short)(cw | RT_FENV_MASKS));
    return 0;
}

#else /* !i386 or MiniCC-hosted build of this source file */

/* Portable fallback with the same observable "always round to nearest"
 * behaviour.  The MiniOS runtime and CC.BIN are always built for i386. */
static unsigned int rt_fenv_software_round = FE_TONEAREST;

int feclearexcept(int excepts) { (void)excepts; return 0; }
int fetestexcept(int excepts) { (void)excepts; return 0; }
int feraiseexcept(int excepts) { (void)excepts; return 0; }
int fesetexcept(int excepts) { (void)excepts; return 0; }
int fegetexceptflag(fexcept_t *flagp, int excepts)
{
    (void)excepts;
    if (!flagp)
        return -1;
    *flagp = 0;
    return 0;
}
int fesetexceptflag(const fexcept_t *flagp, int excepts)
{
    (void)flagp;
    (void)excepts;
    return 0;
}
int fetestexceptflag(const fexcept_t *flagp, int excepts)
{
    (void)flagp;
    (void)excepts;
    return 0;
}
int fegetround(void) { return (int)rt_fenv_software_round; }
int fesetround(int round)
{
    if (round != FE_TONEAREST && round != FE_DOWNWARD &&
        round != FE_UPWARD && round != FE_TOWARDZERO)
        return -1;
    rt_fenv_software_round = (unsigned int)round;
    return 0;
}
int __rt_flt_rounds(void)
{
    switch (fegetround()) {
    case FE_TOWARDZERO: return 0;
    case FE_TONEAREST: return 1;
    case FE_UPWARD: return 2;
    case FE_DOWNWARD: return 3;
    default: return -1;
    }
}
int fegetenv(fenv_t *envp)
{
    if (!envp)
        return -1;
    envp->cw = (unsigned short)(rt_fenv_software_round | 0x003Fu);
    envp->sw = 0;
    envp->tw = 0;
    envp->ip = 0;
    envp->cs_op = 0;
    envp->dp = 0;
    envp->ds = 0;
    return 0;
}
int feholdexcept(fenv_t *envp) { return fegetenv(envp); }
int fesetenv(const fenv_t *envp)
{
    if (!envp)
        return -1;
    if (envp != FE_DFL_ENV)
        rt_fenv_software_round = (unsigned int)(envp->cw & 0x0C00u);
    else
        rt_fenv_software_round = FE_TONEAREST;
    return 0;
}
int feupdateenv(const fenv_t *envp) { return fesetenv(envp); }
int fegetmode(femode_t *modep)
{
    if (!modep)
        return -1;
    *modep = (femode_t)rt_fenv_software_round;
    return 0;
}
int fesetmode(const femode_t *modep)
{
    if (!modep)
        return -1;
    rt_fenv_software_round = (modep == FE_DFL_MODE)
                                 ? FE_TONEAREST
                                 : (unsigned int)(*modep & 0x0C00u);
    return 0;
}

#endif
