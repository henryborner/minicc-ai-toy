/* MiniOS MiniCC shared runtime - standalone MIT syscall layer.
 *
 * This header intentionally mirrors the public ABI described by
 * c/mpy_port/syscall.h, but is self-contained so the shared runtime can be
 * built with nothing except c/minicc/rt/include and this file.
 */
#ifndef MINICC_RT_SYSCALL_H
#define MINICC_RT_SYSCALL_H

#include <stdint.h>

#define SYS_WRITE_CSTR    1
#define SYS_EXIT          2
#define SYS_YIELD         3
#define SYS_WRITE_BYTES   4
#define SYS_GETCHAR       5
#define SYS_TICKS_MS      6
#define SYS_READ_FILE     7
#define SYS_SPAWN         8
#define SYS_WAIT          9
#define SYS_SLEEP_MS     10
#define SYS_EXIT_STATUS  11
#define SYS_OPEN_RO      12
#define SYS_READ         13
#define SYS_CLOSE        14
#define SYS_SEEK         15
#define SYS_OPEN_EX      16
#define SYS_WRITE        17
#define SYS_UNLINK       18
#define SYS_SPAWN_ARGS   19
#define SYS_BRK          20
#define SYS_STAT         21
#define SYS_READDIR      22
#define SYS_SYNC         23
#define SYS_SYSINFO      24
#define SYS_CANVAS_CTL   25
#define SYS_CANVAS_DRAW  26
#define SYS_CANVAS_EVENT 27
#define SYS_HW_IO        28
#define SYS_POLL_CTRL_C  29
#define SYS_RUN_PY       30
#define SYS_GETCHAR_NB   31
#define SYS_TASK_INFO    32
#define SYS_PIPE         33
#define SYS_SIGNAL       34
#define SYS_FDC_TEST     35
#define SYS_FDC_LOCK_TEST 36
#define SYS_PROC_CTL     37
#define SYS_SYS_CTL      38
#define SYS_SPAWN_EX     39
#define SYS_RENAME       40
#define SYS_MKDIR        41
#define SYS_RMDIR        42
#define SYS_READDIR_PATH 43
#define SYS_DISK_INFO    44
#define SYS_NET          45

#define MINIOS_PIPE_RESET       0
#define MINIOS_PIPE_WRITE       1
#define MINIOS_PIPE_READ        2
#define MINIOS_PIPE_CLOSE       3
#define MINIOS_PIPE_CLOSE_WRITE 3
#define MINIOS_PIPE_CLOSE_READ  4
#define MINIOS_PIPE_WRITE_NB    5
#define MINIOS_PIPE_READ_NB     6
#define MINIOS_PIPE_DUP_READ    7
#define MINIOS_PIPE_DUP_WRITE   8

#define MINIOS_O_CREAT   1u
#define MINIOS_O_TRUNC   2u
#define MINIOS_O_WRITE   4u
#define MINIOS_O_APPEND  8u

#ifndef MINIOS_TASKINFO_DEFINED
#define MINIOS_TASKINFO_DEFINED
struct minios_taskinfo {
    uint32_t pid;
    uint32_t state;
    uint32_t pages;
    uint32_t console;
    char name[16];
};
#endif

#ifndef MINIOS_STAT_DEFINED
#define MINIOS_STAT_DEFINED
struct minios_stat {
    uint32_t size;
    uint32_t kind; /* 1 = MiniFS, 2 = RAMFS, 3 = FAT32 file, 4 = FAT32 dir */
};
#endif

#ifndef MINIOS_DISKINFO_DEFINED
#define MINIOS_DISKINFO_DEFINED
struct minios_diskinfo {
    uint32_t present;
    uint32_t mounted;
    uint32_t total_sectors;
    uint32_t total_kb;
    uint32_t free_kb;
    uint32_t cluster_bytes;
    char model[44];
    char label[16];
};
#endif

#ifndef MINIOS_DIRENT_DEFINED
#define MINIOS_DIRENT_DEFINED
#ifndef MINIOS_NAME_MAX
#define MINIOS_NAME_MAX 128
#endif
#ifndef MINIOS_PATH_MAX
#define MINIOS_PATH_MAX 256
#endif
struct minios_dirent {
    char name[128];
    uint32_t size;
    uint32_t kind;
};
#endif

#ifndef MINIOS_SYSINFO_DEFINED
#define MINIOS_SYSINFO_DEFINED
struct minios_sysinfo {
    uint32_t ticks, uptime_s, free_frames, total_frames;
    uint32_t heap_used, tasks, last_module_ticks;
};
#endif

#ifndef MINIOS_RTC_DEFINED
#define MINIOS_RTC_DEFINED
struct minios_rtc {
    uint16_t year;   /* full year, e.g. 2026 */
    uint8_t month;   /* 1..12 */
    uint8_t day;     /* 1..31 */
    uint8_t hour;    /* 0..23 */
    uint8_t minute;  /* 0..59 */
    uint8_t second;  /* 0..59 */
    uint8_t wday;    /* 0=Sun..6=Sat */
    uint8_t _pad;
};
#endif

#ifndef MINIOS_SPAWN_REQ_DEFINED
#define MINIOS_SPAWN_REQ_DEFINED
struct minios_spawn_req {
    const char *name;
    const char **argv;
    uint32_t argc;
    int32_t console_id; /* -1 = inherit caller's console */
    int32_t pipe_in;    /* -1 = none, 0..3 = pipe id */
    int32_t pipe_out;   /* -1 = none, 0..3 = pipe id */
    uint32_t flags;     /* reserved, 0 */
};
#endif

struct minios_canvas_cmd {
    uint32_t op;
    uint32_t x, y, w, h;
    uint32_t color;
    const char *text;
    uint32_t len;
};

#ifndef MINIOS_CANVAS_EVENT_DEFINED
#define MINIOS_CANVAS_EVENT_DEFINED
struct minios_canvas_event {
    uint32_t type;
    int32_t x, y;
    uint32_t buttons;
    uint32_t key;
    uint32_t closed;
    uint32_t width, height;
};
#endif

static inline uint32_t minios_syscall0(uint32_t num) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(num) : "memory", "cc");
    return ret;
}

static inline uint32_t minios_syscall1(uint32_t num, uint32_t a1) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(num), "b"(a1)
                         : "memory", "cc");
    return ret;
}

static inline uint32_t minios_syscall2(uint32_t num, uint32_t a1, uint32_t a2) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(num), "b"(a1), "c"(a2)
                         : "memory", "cc");
    return ret;
}

static inline uint32_t minios_syscall3(uint32_t num, uint32_t a1, uint32_t a2,
                                       uint32_t a3) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(num), "b"(a1), "c"(a2), "d"(a3)
                         : "memory", "cc");
    return ret;
}

static inline int32_t sys_write_bytes(const void *buf, uint32_t len) {
    return (int32_t)minios_syscall2(SYS_WRITE_BYTES, (uint32_t)buf, len);
}

static inline int sys_getchar(void) {
    return (int)minios_syscall0(SYS_GETCHAR);
}

static inline uint32_t sys_ticks_ms(void) {
    return minios_syscall0(SYS_TICKS_MS);
}

static inline int sys_read_file(const char *name, void *buf, uint32_t max) {
    return (int)(int32_t)minios_syscall3(SYS_READ_FILE, (uint32_t)name,
                                         (uint32_t)buf, max);
}

static inline int sys_spawn(const char *name) {
    return (int)(int32_t)minios_syscall1(SYS_SPAWN, (uint32_t)name);
}

/* SYS_SPAWN_ARGS (19): EBX = module name, ECX = user argv array,
 * EDX = argc.  The kernel validates argc <= 32 and requires the argv array
 * itself to live inside the user window [0x400000, 0x800000). */
static inline int sys_spawn_args(const char *name, const char **argv,
                                 uint32_t argc) {
    return (int)(int32_t)minios_syscall3(SYS_SPAWN_ARGS, (uint32_t)name,
                                         (uint32_t)argv, argc);
}

static inline int sys_wait(int pid, int nohang) {
    return (int)(int32_t)minios_syscall2(SYS_WAIT, (uint32_t)pid,
                                        nohang ? 1u : 0u);
}

static inline void sys_sleep_ms(uint32_t ms) {
    (void)minios_syscall1(SYS_SLEEP_MS, ms);
}

static inline void sys_yield(void) {
    (void)minios_syscall0(SYS_YIELD);
}

static inline void sys_exit_status(uint32_t code) __attribute__((noreturn));
static inline void sys_exit_status(uint32_t code) {
    (void)minios_syscall1(SYS_EXIT_STATUS, code);
    for (;;)
        __asm__ __volatile__("pause");
}

static inline int sys_open_ex(const char *name, uint32_t flags) {
    return (int)(int32_t)minios_syscall2(SYS_OPEN_EX, (uint32_t)name, flags);
}

static inline int sys_read(int fd, void *buf, uint32_t len) {
    return (int)(int32_t)minios_syscall3(SYS_READ, (uint32_t)fd,
                                         (uint32_t)buf, len);
}

static inline int sys_write(int fd, const void *buf, uint32_t len) {
    return (int)(int32_t)minios_syscall3(SYS_WRITE, (uint32_t)fd,
                                         (uint32_t)buf, len);
}

static inline int sys_seek(int fd, int32_t offset, int whence) {
    return (int)(int32_t)minios_syscall3(SYS_SEEK, (uint32_t)fd,
                                         (uint32_t)offset, (uint32_t)whence);
}

static inline int sys_close(int fd) {
    return (int)(int32_t)minios_syscall1(SYS_CLOSE, (uint32_t)fd);
}

static inline int sys_unlink(const char *name) {
    return (int)(int32_t)minios_syscall1(SYS_UNLINK, (uint32_t)name);
}

static inline uint32_t sys_brk(uint32_t addr) {
    return minios_syscall1(SYS_BRK, addr);
}

static inline int sys_stat_file(const char *name, struct minios_stat *st) {
    return (int)(int32_t)minios_syscall2(SYS_STAT, (uint32_t)name,
                                         (uint32_t)st);
}

static inline int sys_readdir_idx(uint32_t index, struct minios_dirent *de) {
    return (int)(int32_t)minios_syscall2(SYS_READDIR, index, (uint32_t)de);
}

static inline int sys_sync_fs(void) {
    return (int)(int32_t)minios_syscall0(SYS_SYNC);
}

static inline int sys_sysinfo(struct minios_sysinfo *si) {
    return (int)(int32_t)minios_syscall1(SYS_SYSINFO, (uint32_t)si);
}

static inline int sys_canvas_ctl(uint32_t op, const char *title) {
    return (int)(int32_t)minios_syscall2(SYS_CANVAS_CTL, op, (uint32_t)title);
}

static inline int sys_canvas_draw(const struct minios_canvas_cmd *cmd) {
    return (int)(int32_t)minios_syscall1(SYS_CANVAS_DRAW, (uint32_t)cmd);
}

static inline int sys_canvas_event(struct minios_canvas_event *ev) {
    return (int)(int32_t)minios_syscall1(SYS_CANVAS_EVENT, (uint32_t)ev);
}

static inline void sys_beep(uint32_t freq, uint32_t ms) {
    (void)minios_syscall3(SYS_HW_IO, 0, freq, ms);
}

static inline int sys_serial_write(const void *buf, uint32_t len) {
    return (int)(int32_t)minios_syscall3(SYS_HW_IO, 1, (uint32_t)buf, len);
}

static inline int sys_serial_read(void *buf, uint32_t max) {
    return (int)(int32_t)minios_syscall3(SYS_HW_IO, 2, (uint32_t)buf, max);
}

static inline int sys_poll_ctrl_c(void) {
    return (int)minios_syscall0(SYS_POLL_CTRL_C);
}

static inline int sys_run_py(const char *name) {
    return (int)(int32_t)minios_syscall1(SYS_RUN_PY, (uint32_t)name);
}

static inline int sys_getchar_nb(void) {
    return (int)(int32_t)minios_syscall0(SYS_GETCHAR_NB);
}

static inline int sys_task_info(struct minios_taskinfo *out, uint32_t max) {
    return (int)(int32_t)minios_syscall2(SYS_TASK_INFO, (uint32_t)out, max);
}

static inline int sys_pipe(int op, int id, void *buf, uint32_t len) {
    return (int)(int32_t)minios_syscall3(
        SYS_PIPE, (uint32_t)((id << 8) | (op & 0xFF)), (uint32_t)buf, len);
}

static inline int sys_signal(unsigned op, uint32_t mask) {
    return (int)(int32_t)minios_syscall2(SYS_SIGNAL, op, mask);
}

static inline int sys_proc_ctl(uint32_t op, uint32_t arg1, uint32_t arg2) {
    return (int)(int32_t)minios_syscall3(SYS_PROC_CTL, op, arg1, arg2);
}

static inline int sys_sys_ctl(uint32_t op, uint32_t arg1, uint32_t arg2) {
    return (int)(int32_t)minios_syscall3(SYS_SYS_CTL, op, arg1, arg2);
}

static inline int sys_rtc_get(struct minios_rtc *out) {
    return sys_sys_ctl(10, (uint32_t)out, 0);
}

static inline int sys_last_errno(void) {
    return sys_sys_ctl(15, 0, 0);
}

static inline int sys_spawn_ex(const struct minios_spawn_req *req) {
    return (int)(int32_t)minios_syscall1(SYS_SPAWN_EX, (uint32_t)req);
}

static inline int sys_rename(const char *old_name, const char *new_name) {
    return (int)(int32_t)minios_syscall2(SYS_RENAME, (uint32_t)old_name,
                                         (uint32_t)new_name);
}

static inline int sys_mkdir(const char *path) {
    return (int)(int32_t)minios_syscall1(SYS_MKDIR, (uint32_t)path);
}

static inline int sys_rmdir(const char *path) {
    return (int)(int32_t)minios_syscall1(SYS_RMDIR, (uint32_t)path);
}

static inline int sys_readdir_path(const char *path, uint32_t index,
                                   struct minios_dirent *de) {
    return (int)(int32_t)minios_syscall3(SYS_READDIR_PATH, (uint32_t)path,
                                         index, (uint32_t)de);
}

static inline int sys_disk_info(struct minios_diskinfo *out) {
    return (int)(int32_t)minios_syscall1(SYS_DISK_INFO, (uint32_t)out);
}

#endif /* MINICC_RT_SYSCALL_H */
