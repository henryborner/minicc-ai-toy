/* MiniOS MiniCC shared runtime - freestanding <unistd.h>
 * 100% original MIT code.
 */
#ifndef MINICC_RT_UNISTD_H
#define MINICC_RT_UNISTD_H

#ifdef __cplusplus
extern "C" {
#endif


#include <stddef.h>

typedef int ssize_t;
typedef long off_t;

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

int close(int fd);
ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
off_t lseek(int fd, off_t offset, int whence);
int unlink(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_RT_UNISTD_H */
