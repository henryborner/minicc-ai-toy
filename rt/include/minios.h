/* MiniOS MiniCC shared runtime - freestanding <minios.h>
 * 100% original MIT code.
 *
 * Complete MiniOS SDK v1 surface over the `int 0x80` syscalls.
 */
#ifndef MINIOS_RT_MINIOS_H
#define MINIOS_RT_MINIOS_H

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

/* ---- Special key codes (match gui.c special-key encoding) ---- */
#define MINIOS_KEY_ESC    27
#define MINIOS_KEY_UP     0xF7
#define MINIOS_KEY_DOWN   0xF8
#define MINIOS_KEY_LEFT   0xF9
#define MINIOS_KEY_RIGHT  0xFA
#define MINIOS_KEY_HOME   0xFB
#define MINIOS_KEY_END    0xFC
#define MINIOS_KEY_DEL    0xFD
#define MINIOS_KEY_PGUP   0xFE
#define MINIOS_KEY_PGDN   0xFF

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

/* ---- Data structures ---- */
#ifndef MINIOS_STAT_DEFINED
#define MINIOS_STAT_DEFINED
struct minios_stat {
    uint32_t size;
    uint32_t kind; /* 1 = MiniFS, 2 = RAMFS */
};
#endif

#ifndef MINIOS_DIRENT_DEFINED
#define MINIOS_DIRENT_DEFINED
struct minios_dirent {
    char name[16];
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
int minios_theme(int dark);
int minios_open_win(int which);
int minios_new_console(void);
int minios_console_size(int *cols, int *rows);
int minios_kdiag(const char *cmd);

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
void minios_canvas_batch(int on);
void minios_canvas_present(void);
int minios_canvas_event(struct minios_canvas_event *ev);
void minios_canvas_size(int *w, int *h);
void minios_screen_size(int *w, int *h);
int minios_canvas_capture(int on);

#endif /* MINIOS_RT_MINIOS_H */
