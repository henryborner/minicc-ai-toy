/* MiniOS MiniCC shared runtime - freestanding <signal.h> (ISO C23 7.14).
 * 100% original MIT code.
 *
 * MiniOS exposes no asynchronous signal delivery to Ring 3, so raise() is
 * the only source of signals.  The handler table lives in the runtime blob
 * and is shared by every program that uses the MiniCC runtime.
 */
#ifndef MINICC_RT_SIGNAL_H
#define MINICC_RT_SIGNAL_H

#ifdef __cplusplus
extern "C" {
#endif


typedef volatile int sig_atomic_t;

#define SIG_DFL ((void (*)(int))0)
#define SIG_IGN ((void (*)(int))1)
#define SIG_ERR ((void (*)(int))-1)

#define SIGINT  2
#define SIGILL  4
#define SIGABRT 6
#define SIGFPE  8
#define SIGSEGV 11
#define SIGTERM 15

void (*signal(int sig, void (*func)(int)))(int);
int raise(int sig);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_SIGNAL_H */
