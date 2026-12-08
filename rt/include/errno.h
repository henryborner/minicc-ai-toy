/* MiniOS MiniCC shared runtime - freestanding <errno.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_ERRNO_H
#define MINICC_RT_ERRNO_H

#ifdef __cplusplus
extern "C" {
#endif


/* Allocation-free errno: every use maps to a function call so MiniCC can
 * resolve the external symbol like any other runtime function. */
int *__rt_errno_location(void);
#define errno (*__rt_errno_location())

#define EPERM    1
#define ENOENT   2
#define ESRCH    3
#define EINTR    4
#define EIO      5
#define ENXIO    6
#define E2BIG    7
#define ENOEXEC  8
#define EBADF    9
#define ECHILD  10
#define EAGAIN  11
#define ENOMEM  12
#define EACCES  13
#define EFAULT  14
#define EBUSY   16
#define EEXIST  17
#define EXDEV   18
#define ENODEV  19
#define ENOTDIR 20
#define EISDIR  21
#define EINVAL  22
#define ENFILE  23
#define EMFILE  24
#define ENOSPC  28
#define ESPIPE  29
#define EROFS   30
#define EMLINK  31
#define EPIPE   32
#define EDOM    33
#define ERANGE  34
#define ENOSYS  38
#define EILSEQ  84

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_ERRNO_H */
