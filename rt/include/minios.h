/* MiniOS MiniCC shared runtime - freestanding <minios.h>
 * 100% original MIT code.
 *
 * Complete MiniOS SDK v1 surface over the `int 0x80` syscalls.
 */
#ifndef MINIOS_RT_MINIOS_H
#define MINIOS_RT_MINIOS_H

#ifdef __cplusplus
extern "C" {
#endif


#include <stdint.h>

#define MINIOS_SDK_VERSION 1
#define MINIOS_ABI_VERSION 1

/* ---- Event types (match gui.c GUI_EV_*) ---- */
#define MINIOS_EV_MOUSE_DOWN 1
#define MINIOS_EV_MOUSE_UP   2
#define MINIOS_EV_MOUSE_MOVE 3
#define MINIOS_EV_KEY        4
#define MINIOS_EV_CLOSE      5
#define MINIOS_EV_RESIZE     6
#define MINIOS_EV_WHEEL      7
#define MINIOS_EV_KEY_UP     8
#define MINIOS_EV_CAPTURE_LOST 9
#define MINIOS_EV_FOCUS      10

#define MINIOS_CANVAS_FIXED_SIZE    1u
#define MINIOS_CANVAS_CLOSE_CONFIRM 2u
#define MINIOS_CANVAS_DESKTOP       4u
#define MINIOS_CANVAS_FULLSCREEN    8u

/* ---- minios_canvas_capture() flags ---- */
#define MINIOS_CAPTURE_KEYBOARD 1
#define MINIOS_CAPTURE_MOUSE    2

/* GUI_EV_MOUSE_MOVE buttons bit: x/y are relative deltas, not canvas coords. */
#define MINIOS_MOUSE_RELATIVE 0x80000000u

/* ---- Special key codes (match gui.c special-key encoding) ---- */
#define MINIOS_KEY_ESC    27
#define MINIOS_KEY_SHIFT  0xF0
#define MINIOS_KEY_CTRL   0xF1
#define MINIOS_KEY_ALT    0xF2
#define MINIOS_KEY_UP     0xF7
#define MINIOS_KEY_DOWN   0xF8
#define MINIOS_KEY_LEFT   0xF9
#define MINIOS_KEY_RIGHT  0xFA
#define MINIOS_KEY_HOME   0xFB
#define MINIOS_KEY_END    0xFC
#define MINIOS_KEY_DEL    0xFD
#define MINIOS_KEY_PGUP   0xFE
#define MINIOS_KEY_PGDN   0xFF
#define MINIOS_KEY_F1     0xE1
#define MINIOS_KEY_F2     0xE2
#define MINIOS_KEY_F3     0xE3
#define MINIOS_KEY_F4     0xE4
#define MINIOS_KEY_F5     0xE5
#define MINIOS_KEY_F6     0xE6
#define MINIOS_KEY_F7     0xE7
#define MINIOS_KEY_F8     0xE8
#define MINIOS_KEY_F9     0xE9
#define MINIOS_KEY_F10    0xEA
#define MINIOS_KEY_F11    0xEB
#define MINIOS_KEY_F12    0xEC

#define MINIOS_MOD_SHIFT  1u
#define MINIOS_MOD_CTRL   2u
#define MINIOS_MOD_ALT    4u

/* ---- Standard 16-colour VGA palette ---- */
#define MINIOS_COL_BLACK        0
#define MINIOS_COL_BLUE         1
#define MINIOS_COL_GREEN        2
#define MINIOS_COL_CYAN         3
#define MINIOS_COL_RED          4
#define MINIOS_COL_MAGENTA      5
#define MINIOS_COL_BROWN        6
#define MINIOS_COL_LIGHTGRAY    7
#define MINIOS_COL_DARKGRAY     8
#define MINIOS_COL_LIGHTBLUE    9
#define MINIOS_COL_LIGHTGREEN   10
#define MINIOS_COL_LIGHTCYAN    11
#define MINIOS_COL_LIGHTRED     12
#define MINIOS_COL_LIGHTMAGENTA 13
#define MINIOS_COL_YELLOW       14
#define MINIOS_COL_WHITE        15

/* ---- Pipe operations (kernel SYS_PIPE op numbers) ---- */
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

/* ---- Data structures ---- */
#define MINIOS_FS_MINIFS     1u
#define MINIOS_FS_RAMFS      2u
#define MINIOS_FS_FAT32_FILE 3u
#define MINIOS_FS_FAT32_DIR  4u

#ifndef MINIOS_STAT_DEFINED
#define MINIOS_STAT_DEFINED
struct minios_stat {
    uint32_t size;
    uint32_t kind; /* MINIOS_FS_* */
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

#define MINIOS_SPAWN_BG 1u

#ifndef MINIOS_SPAWN_REQ_DEFINED
#define MINIOS_SPAWN_REQ_DEFINED
struct minios_spawn_req {
    const char *name;
    const char **argv;
    uint32_t argc;
    int32_t console_id; /* -1 = inherit caller's console */
    int32_t pipe_in;    /* -1 = none, 0..3 = pipe id */
    int32_t pipe_out;   /* -1 = none, 0..3 = pipe id */
    uint32_t flags;     /* bit 0 = MINIOS_SPAWN_BG */
};
#endif

/* ---- 256-colour palette helpers matching gui.c set_palette() ---- */
static inline uint8_t minios_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint8_t)(16u + ((r * 5u + 127u) / 255u) * 36u +
                     ((g * 5u + 127u) / 255u) * 6u +
                     ((b * 5u + 127u) / 255u));
}

static inline uint8_t minios_gray(uint8_t level) {
    return (uint8_t)(232u + (level * 23u + 127u) / 255u);
}

#define MINIOS_COLOR_RGB32 0x01000000u
static inline uint32_t minios_rgb32(uint8_t r, uint8_t g, uint8_t b) {
    return MINIOS_COLOR_RGB32 | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* ---- Process / system control ---- */
uint32_t minios_ticks_ms(void);
void minios_sleep_ms(uint32_t ms);
void minios_yield(void);
uint32_t minios_abi_version(void);
int minios_getpid(void);
int minios_get_console(void);
int minios_kill(int pid);
int minios_stop(int pid);
int minios_cont(int pid);
void minios_reboot(void);
void minios_halt(void);
void minios_shutdown(void);
int minios_theme(int dark);
int minios_get_theme(void);
int minios_open_win(int which);
int minios_new_console(void);
int minios_console_size(int *cols, int *rows);
int minios_kdiag(const char *cmd);
int minios_rtc_get(struct minios_rtc *out);

/* ---- Process spawning ---- */
int minios_spawn(const char *name);
#define MINIOS_SPAWN_ARGS_MAX 32
int minios_spawn_args(const char *name, const char **argv, int argc);
int minios_spawn_ex(const struct minios_spawn_req *req);
int minios_wait(int pid, int nohang);

/* ---- Serial / misc hardware ---- */
int minios_serial_write(const void *buf, uint32_t len);
int minios_serial_read(void *buf, uint32_t max);
void minios_beep(uint32_t freq, uint32_t ms);
int minios_sync(void);
int minios_getchar_nb(void);
int minios_poll_ctrl_c(void);

/* ---- Filesystem ---- */
int minios_stat(const char *name, struct minios_stat *st);
int minios_readdir(uint32_t index, struct minios_dirent *de);
int minios_mkdir(const char *path);
int minios_rmdir(const char *path);
int minios_readdir_path(const char *path, uint32_t index, struct minios_dirent *de);
int minios_disk_info(struct minios_diskinfo *out);

/* ---- System information ---- */
int minios_sysinfo(struct minios_sysinfo *si);
int minios_task_list(struct minios_taskinfo *out, uint32_t max);

/* ---- Pipes ---- */
int minios_pipe(int op, int id, void *buf, uint32_t len);

/* ---- Canvas ---- */
int minios_canvas_open(const char *title);
int minios_canvas_close(void);
void minios_canvas_clear(uint32_t color);
void minios_canvas_pixel(int x, int y, uint32_t color);
void minios_canvas_rect(int x, int y, int w, int h, uint32_t color);
void minios_canvas_line(int x0, int y0, int x1, int y1, uint32_t color);
void minios_canvas_box(int x, int y, int w, int h, uint32_t color);
void minios_canvas_circle(int x, int y, int r, uint32_t color, int fill);
void minios_canvas_text(int x, int y, const char *text, uint32_t color);
void minios_canvas_blit(int x, int y, int w, int h, const uint8_t *pixels);
void minios_canvas_blit32(int x, int y, int w, int h, const uint32_t *pixels);
void minios_canvas_batch(int on);
void minios_canvas_present(void);
int minios_canvas_event(struct minios_canvas_event *ev);
void minios_canvas_size(int *w, int *h);
void minios_screen_size(int *w, int *h);
int minios_canvas_capture(int flags); /* MINIOS_CAPTURE_* */
int minios_canvas_capture_state(void);
int minios_canvas_config(int w, int h, int min_w, int min_h, uint32_t flags);
int minios_canvas_set_title(const char *title);
int minios_clip_set(const char *buf, uint32_t len);
int minios_clip_get(char *buf, uint32_t max);
static inline int minios_canvas_wait(uint32_t timeout_ms) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(25u), "b"(13u), "c"(timeout_ms)
                         : "memory", "cc");
    return (int)ret;
}

/* ---- v2.1 multi-window (MVP) ---- */
typedef uint32_t minios_win_t;
#define MINIOS_WIN_NONE 0u
#define MINIOS_WIN_ANY  0xFFFFFFFFu

struct minios_canvas_cmd; /* full definition later in this header */

/* New window bits start at 0x100 so the legacy GUI_CANVAS_* values keep
 * working; the MVP kernel currently accepts/ignores the new type bits. */
#define MINIOS_WIN_RESIZABLE  0x00000100u
#define MINIOS_WIN_TOOL       0x00000200u
#define MINIOS_WIN_MODAL      0x00000400u
#define MINIOS_WIN_POPUP      0x00000800u
#define MINIOS_WIN_NO_TASKBAR 0x00001000u
#define MINIOS_WIN_DIALOG     0x00008000u
#define MINIOS_WIN_NO_FOCUS   0x00002000u

#ifndef MINIOS_WIN_CREATE_DEFINED
#define MINIOS_WIN_CREATE_DEFINED
struct minios_win_create_req {
    const char *title;
    uint32_t w, h;
    uint32_t flags;
    uint32_t parent; /* 0 = top-level */
};
#endif

minios_win_t minios_win_create_ex(const struct minios_win_create_req *req);
static inline minios_win_t minios_win_create(const char *title, int w, int h,
                                             uint32_t flags, minios_win_t parent) {
    struct minios_win_create_req req;
    req.title = title;
    req.w = (uint32_t)w;
    req.h = (uint32_t)h;
    req.flags = flags;
    req.parent = parent;
    return minios_win_create_ex(&req);
}
int minios_win_close(minios_win_t win);   /* request; app decides destroy */
int minios_win_hide(minios_win_t win);
int minios_win_show(minios_win_t win);
int minios_win_destroy(minios_win_t win);  /* actual release */
int minios_win_focus(minios_win_t win);
struct minios_win_info {
    uint32_t w, h, flags, visible;
    char title[32];
};
int minios_win_get_info(minios_win_t win, struct minios_win_info *out);
int minios_win_wait_any(uint32_t timeout_ms);
int minios_canvas_bind(minios_win_t win);

struct minios_canvas_cfg {
    uint32_t w, h, min_w, min_h, flags;
};

static inline int minios_win_draw(minios_win_t win,
                                  const struct minios_canvas_cmd *cmd) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(10u), "c"((uint32_t)win),
                           "d"((uint32_t)cmd)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_event(minios_win_t win,
                                   struct minios_canvas_event *ev) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(11u), "c"((uint32_t)win),
                           "d"((uint32_t)ev)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_wait(minios_win_t win, uint32_t timeout_ms) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(18u), "c"((uint32_t)win),
                           "d"(timeout_ms)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_batch(minios_win_t win, int on) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(13u), "c"((uint32_t)win),
                           "d"((uint32_t)on)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_present(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(12u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_capture(minios_win_t win, int flags) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(14u), "c"((uint32_t)win),
                           "d"((uint32_t)flags)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_config(minios_win_t win, int w, int h,
                                    int min_w, int min_h, uint32_t flags) {
    struct minios_canvas_cfg cfg;
    cfg.w = (uint32_t)w;
    cfg.h = (uint32_t)h;
    cfg.min_w = (uint32_t)min_w;
    cfg.min_h = (uint32_t)min_h;
    cfg.flags = flags;
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(15u), "c"((uint32_t)win),
                           "d"((uint32_t)&cfg)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_set_title(minios_win_t win, const char *title) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(16u), "c"((uint32_t)win),
                           "d"((uint32_t)title)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_win_size(minios_win_t win, int *w, int *h) {
    int wh[2] = { 0, 0 };
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(17u), "c"((uint32_t)win),
                           "d"((uint32_t)wh)
                         : "memory", "cc");
    if ((int)ret == 0) {
        if (w) *w = wh[0];
        if (h) *h = wh[1];
    }
    return (int)ret;
}

static inline int minios_klog_read(char *buf, uint32_t cap) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(38u), "b"(11u), "c"((uint32_t)buf), "d"(cap)
                         : "memory", "cc");
    return (int)ret;
}

static inline int minios_uptime_us(uint64_t *out_us) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(38u), "b"(12u), "c"((uint32_t)out_us)
                         : "memory", "cc");
    return (int)ret;
}

static inline uint32_t minios_tsc_khz(void) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(38u), "b"(13u)
                         : "memory", "cc");
    return ret;
}

static inline int minios_disk_info_vol(uint32_t vol_idx, struct minios_diskinfo *out) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(38u), "b"(14u), "c"(vol_idx), "d"((uint32_t)out)
                         : "memory", "cc");
    return (int)ret;
}

static inline int minios_last_errno(void) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(38u), "b"(15u)
                         : "memory", "cc");
    return (int)ret;
}

/* ---- Network (SYS_NET) ---- */
#define MINIOS_SYS_NET 45u
#define MINIOS_NET_OP_INFO        (0u)
#define MINIOS_NET_OP_PING        (1u)
#define MINIOS_NET_OP_SET_CFG     (2u)
#define MINIOS_NET_OP_UDP         (3u)
#define MINIOS_NET_OP_DNS         (4u)
#define MINIOS_NET_OP_TCP_CONNECT (5u)
#define MINIOS_NET_OP_TCP_SEND    (6u)
#define MINIOS_NET_OP_TCP_RECV    (7u)
#define MINIOS_NET_OP_TCP_CLOSE   (8u)

#ifndef MINIOS_NET_DEFINED
#define MINIOS_NET_DEFINED
struct minios_netinfo {
    uint32_t present;
    uint32_t link_up;
    uint32_t ip;        /* host order: (a<<24)|(b<<16)|(c<<8)|d */
    uint32_t gateway;
    uint32_t netmask;
    uint32_t tx_pkts;
    uint32_t rx_pkts;
    uint8_t  mac[6];
    uint8_t  pad[2];
    uint32_t reserved;  /* keep sizeof == 40 */
};

struct minios_udp_req {
    uint32_t dst_ip;
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t tx_ptr;
    uint32_t tx_len;
    uint32_t rx_ptr;
    uint32_t rx_cap;
    uint32_t timeout_ms;
    uint32_t pad;       /* keep sizeof == 32 */
};

struct minios_dns_req {
    char     host[128];
    uint32_t dns_ip;
    uint32_t timeout_ms;
    uint32_t out_ip;
    uint16_t dns_port;  /* 0 = default 53 */
    uint16_t pad;       /* keep sizeof == 144 */
};

struct minios_tcp_req {
    uint32_t dst_ip;
    uint16_t dst_port;
    uint16_t handle;
    uint32_t buf_ptr;
    uint32_t len;
    uint32_t timeout_ms;
    uint32_t pad;       /* keep sizeof == 24 */
};
#endif


/* ---- Audio (SYS_HW_IO ops 3..6, Sound Blaster 16 PCM) ---- */
#ifndef MINIOS_AUDIO_DEFINED
#define MINIOS_AUDIO_DEFINED
struct minios_audio_info {
    uint32_t present;
    uint32_t dsp_major;
    uint32_t dsp_minor;
    uint32_t playing;
    uint32_t rate;
    uint32_t bits;
    uint32_t channels;
    uint32_t volume;
    uint32_t queued_bytes;
    uint32_t buf_cap;
    uint32_t irq_count;
    uint32_t muted;
};
static inline int minios_audio_info(struct minios_audio_info *out) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(28u), "b"(3u), "c"((uint32_t)out), "d"(0u)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_audio_config(uint32_t rate, uint32_t bits, uint32_t channels) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(28u), "b"(4u), "c"(rate), "d"(((channels & 0xFFu) << 8) | (bits & 0xFFu))
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_audio_write(const void *pcm, uint32_t len) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(28u), "b"(5u), "c"((uint32_t)pcm), "d"(len)
                         : "memory", "cc");
    return (int)ret;
}
static inline int minios_audio_ctl(uint32_t cmd, uint32_t val) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret)
                         : "a"(28u), "b"(6u), "c"(cmd), "d"(val)
                         : "memory", "cc");
    return (int)ret;
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* MINIOS_RT_MINIOS_H */
