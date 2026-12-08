/* MiniOS MiniCC shared runtime - freestanding <fcntl.h>
 * 100% original MIT code.
 *
 * The flag values deliberately equal the MiniOS SYS_OPEN_EX bits:
 *   O_CREAT=1, O_TRUNC=2, O_WRITE=4, O_APPEND=8.
 */
#ifndef MINICC_RT_FCNTL_H
#define MINICC_RT_FCNTL_H

#ifdef __cplusplus
extern "C" {
#endif


#define O_RDONLY 0
#define O_WRONLY 4
#define O_RDWR   4
#define O_WRITE  4
#define O_CREAT  1
#define O_TRUNC  2
#define O_APPEND 8

int open(const char *path, int flags, ...);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_FCNTL_H */
