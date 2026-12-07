/* MiniOS MiniCC shared runtime - freestanding <signal.h> (ISO C23 7.14).
 * 100% original MIT code.
 *
 * MiniOS delivers no asynchronous signals to Ring 3, so raise() is the only
 * signal source.  ISO C 7.14.1.1p3 requires the handler to be reset to
 * SIG_DFL before it is invoked; a handler that calls longjmp() therefore
 * unwinds out of raise() exactly like any other nested call.
 */
#include <errno.h>
#include <signal.h>
#include <stdint.h>

#include "rt_syscall.h"

#define RT_NSIG 32

/* Zero-initialised, and SIG_DFL is ((void (*)(int))0), so the whole table
 * starts out as the default action. */
static void (*rt_signal_handlers[RT_NSIG])(int);

void (*signal(int sig, void (*func)(int)))(int) {
    void (*prev)(int);

    if (sig <= 0 || sig >= RT_NSIG || func == SIG_ERR) {
        errno = EINVAL;
        return SIG_ERR;
    }
    prev = rt_signal_handlers[sig];
    rt_signal_handlers[sig] = func;
    return prev;
}

int raise(int sig) {
    void (*handler)(int);

    if (sig <= 0 || sig >= RT_NSIG)
        return -1;
    handler = rt_signal_handlers[sig];
    if (handler == SIG_IGN)
        return 0;
    if (handler == SIG_DFL) {
        /* Default action: abnormal termination, as a Shell child would see
         * for a real signal. */
        sys_exit_status(128u + (uint32_t)sig);
    }
    /* ISO C 7.14.1.1p3: the handler is reset before it runs. */
    rt_signal_handlers[sig] = SIG_DFL;
    handler(sig);
    return 0;
}
