/* MiniOS MiniCC shared runtime - MiniOS-specific C API.
 * 100% original MIT code.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <minios.h>
#include "rt_syscall.h"

uint32_t minios_ticks_ms(void) {
    return sys_ticks_ms();
}

void minios_sleep_ms(uint32_t ms) {
    sys_sleep_ms(ms);
}

int minios_spawn(const char *name) {
    if (!name)
        return -1;
    return sys_spawn(name);
}

int minios_spawn_args(const char *name, const char **argv, int argc) {
    if (!name || !argv)
        return -1;
    if (argc < 0)
        argc = 0;
    if (argc > MINIOS_SPAWN_ARGS_MAX)
        argc = MINIOS_SPAWN_ARGS_MAX;
    return sys_spawn_args(name, argv, (uint32_t)argc);
}

int minios_wait(int pid, int nohang) {
    return sys_wait(pid, nohang);
}

int minios_serial_write(const void *buf, uint32_t len) {
    if (!buf)
        return -1;
    return sys_serial_write(buf, len);
}

int minios_serial_read(void *buf, uint32_t max) {
    if (!buf)
        return -1;
    return sys_serial_read(buf, max);
}

void minios_beep(uint32_t freq, uint32_t ms) {
    sys_beep(freq, ms);
}

int minios_sync(void) {
    return sys_sync_fs();
}

int minios_getchar_nb(void) {
    return sys_getchar_nb();
}

static void rt_canvas_cmd(struct minios_canvas_cmd *cmd) {
    (void)sys_canvas_draw(cmd);
}

int minios_canvas_open(const char *title) {
    if (!title)
        title = "Canvas";
    return sys_canvas_ctl(1, title);
}

minios_win_t minios_win_create_ex(const struct minios_win_create_req *req) {
    if (!req)
        return 0;
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(0u), "c"((uint32_t)req)
                         : "memory", "cc");
    return (minios_win_t)ret;
}

int minios_win_close(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(5u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}

int minios_win_hide(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(6u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}

int minios_win_show(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(7u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}

int minios_win_destroy(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(1u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}

int minios_win_focus(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(2u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}

int minios_win_get_info(minios_win_t win, struct minios_win_info *out) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(4u), "c"((uint32_t)win),
                           "d"((uint32_t)out)
                         : "memory", "cc");
    return (int)ret;
}

int minios_win_wait_any(uint32_t timeout_ms) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(8u), "c"(timeout_ms)
                         : "memory", "cc");
    return (int)ret;
}

int minios_canvas_bind(minios_win_t win) {
    uint32_t ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(46u), "b"(3u), "c"((uint32_t)win)
                         : "memory", "cc");
    return (int)ret;
}

int minios_canvas_close(void) {
    return sys_canvas_ctl(0, NULL);
}

void minios_canvas_clear(uint32_t color) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 0;
    cmd.color = color;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_pixel(int x, int y, uint32_t color) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 1;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.color = color;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_rect(int x, int y, int w, int h, uint32_t color) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 2;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.w = (uint32_t)w;
    cmd.h = (uint32_t)h;
    cmd.color = color;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_line(int x0, int y0, int x1, int y1, uint32_t color) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 3;
    cmd.x = (uint32_t)x0;
    cmd.y = (uint32_t)y0;
    cmd.w = (uint32_t)x1;
    cmd.h = (uint32_t)y1;
    cmd.color = color;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_box(int x, int y, int w, int h, uint32_t color) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 5;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.w = (uint32_t)w;
    cmd.h = (uint32_t)h;
    cmd.color = color;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_circle(int x, int y, int r, uint32_t color, int fill) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 6;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.w = (uint32_t)r;
    cmd.h = (uint32_t)fill;
    cmd.color = color;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_text(int x, int y, const char *text, uint32_t color) {
    struct minios_canvas_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 4;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.color = color;
    cmd.text = text ? text : "";
    cmd.len = (uint32_t)strlen(cmd.text);
    rt_canvas_cmd(&cmd);
}

void minios_canvas_batch(int on) {
    (void)sys_canvas_ctl(6, (const char *)(uintptr_t)(on ? 1u : 0u));
}

void minios_canvas_present(void) {
    (void)sys_canvas_ctl(7, NULL);
}

int minios_canvas_event(struct minios_canvas_event *ev) {
    if (!ev)
        return 0;
    return sys_canvas_event(ev);
}

void minios_canvas_size(int *w, int *h) {
    int r = sys_canvas_ctl(2, NULL);
    if (r < 0) {
        if (w)
            *w = 0;
        if (h)
            *h = 0;
        return;
    }
    uint32_t packed = (uint32_t)r;
    if (w)
        *w = (int)(packed >> 16);
    if (h)
        *h = (int)(packed & 0xFFFFu);
}

void minios_screen_size(int *w, int *h) {
    int r = sys_canvas_ctl(3, NULL);
    if (r < 0) {
        if (w)
            *w = 0;
        if (h)
            *h = 0;
        return;
    }
    uint32_t packed = (uint32_t)r;
    if (w)
        *w = (int)(packed >> 16);
    if (h)
        *h = (int)(packed & 0xFFFFu);
}

void minios_canvas_blit(int x, int y, int w, int h, const uint8_t *pixels) {
    struct minios_canvas_cmd cmd;
    if (!pixels || w <= 0 || h <= 0)
        return;
    if ((uint32_t)w > 0x7FFFFFFFu / (uint32_t)h)
        return;
    memset(&cmd, 0, sizeof(cmd));
    cmd.op = 7;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.w = (uint32_t)w;
    cmd.h = (uint32_t)h;
    cmd.text = (const char *)pixels;
    cmd.len = (uint32_t)w * (uint32_t)h;
    rt_canvas_cmd(&cmd);
}

void minios_canvas_blit32(int x, int y, int w, int h, const uint32_t *pixels) {
    struct minios_canvas_cmd cmd;
    if (!pixels || w <= 0 || h <= 0)
        return;
    if ((uint32_t)w > 0x1FFFFFFFu / (uint32_t)h)
        return;
    cmd.op = 10;
    cmd.x = (uint32_t)x;
    cmd.y = (uint32_t)y;
    cmd.w = (uint32_t)w;
    cmd.h = (uint32_t)h;
    cmd.color = 0;
    cmd.text = (const char *)pixels;
    cmd.len = (uint32_t)w * (uint32_t)h * 4u;
    rt_canvas_cmd(&cmd);
}

int minios_canvas_capture(int flags) {
    return sys_canvas_ctl(8, (const char *)(uintptr_t)(uint32_t)flags);
}

int minios_canvas_capture_state(void) {
    return sys_canvas_ctl(14, 0);
}

int minios_canvas_config(int w, int h, int min_w, int min_h, uint32_t flags) {
    struct { uint32_t w, h, min_w, min_h, flags; } cfg;
    cfg.w = (w > 0) ? (uint32_t)w : 0u;
    cfg.h = (h > 0) ? (uint32_t)h : 0u;
    cfg.min_w = (min_w > 0) ? (uint32_t)min_w : 0u;
    cfg.min_h = (min_h > 0) ? (uint32_t)min_h : 0u;
    cfg.flags = flags;
    return sys_canvas_ctl(9, (const char *)&cfg);
}

int minios_canvas_set_title(const char *title) {
    if (!title)
        return -1;
    return sys_canvas_ctl(10, title);
}

int minios_clip_set(const char *buf, uint32_t len) {
    struct { const char *buf; uint32_t len; } req;
    if (!buf)
        return -1;
    req.buf = buf;
    req.len = len;
    return sys_canvas_ctl(11, (const char *)&req);
}

int minios_clip_get(char *buf, uint32_t max) {
    struct { char *buf; uint32_t max; } req;
    if (!buf || max == 0)
        return -1;
    req.buf = buf;
    req.max = max;
    return sys_canvas_ctl(12, (const char *)&req);
}

void minios_yield(void) {
    sys_yield();
}

uint32_t minios_abi_version(void) {
    return (uint32_t)sys_sys_ctl(0, 0, 0);
}

int minios_getpid(void) {
    return sys_proc_ctl(3, 0, 0);
}

int minios_get_console(void) {
    return sys_proc_ctl(4, 0, 0);
}

int minios_kill(int pid) {
    return sys_proc_ctl(0, (uint32_t)pid, 0);
}

int minios_stop(int pid) {
    return sys_proc_ctl(1, (uint32_t)pid, 0);
}

int minios_cont(int pid) {
    return sys_proc_ctl(2, (uint32_t)pid, 0);
}

void minios_reboot(void) {
    (void)sys_sys_ctl(1, 0, 0);
}

void minios_halt(void) {
    (void)sys_sys_ctl(2, 0, 0);
}

void minios_shutdown(void) {
    (void)sys_sys_ctl(8, 0, 0);
}

int minios_theme(int dark) {
    return sys_sys_ctl(3, (uint32_t)dark, 0);
}

int minios_get_theme(void) {
    return sys_sys_ctl(9, 0, 0);
}

int minios_open_win(int which) {
    return sys_sys_ctl(4, (uint32_t)which, 0);
}

int minios_new_console(void) {
    return sys_sys_ctl(5, 0, 0);
}

int minios_console_size(int *cols, int *rows) {
    int packed = sys_sys_ctl(6, 0, 0);
    if (packed < 0)
        return -1;
    if (cols)
        *cols = (packed >> 16) & 0xFFFF;
    if (rows)
        *rows = packed & 0xFFFF;
    return 0;
}

int minios_kdiag(const char *cmd) {
    if (!cmd)
        return -1;
    return sys_sys_ctl(7, (uint32_t)(uintptr_t)cmd, 0);
}

int minios_rtc_get(struct minios_rtc *out) {
    if (!out)
        return -1;
    return sys_rtc_get(out);
}

int minios_spawn_ex(const struct minios_spawn_req *req) {
    if (!req)
        return -1;
    return sys_spawn_ex(req);
}

int minios_stat(const char *name, struct minios_stat *st) {
    if (!name || !st)
        return -1;
    return sys_stat_file(name, st);
}

int minios_readdir(uint32_t index, struct minios_dirent *de) {
    if (!de)
        return 0;
    return sys_readdir_idx(index, de);
}

int minios_mkdir(const char *path) {
    if (!path)
        return -1;
    return sys_mkdir(path);
}

int minios_rmdir(const char *path) {
    if (!path)
        return -1;
    return sys_rmdir(path);
}

int minios_readdir_path(const char *path, uint32_t index, struct minios_dirent *de) {
    if (!de)
        return 0;
    return sys_readdir_path(path, index, de);
}

int minios_disk_info(struct minios_diskinfo *out) {
    if (!out)
        return -1;
    return sys_disk_info(out);
}

int minios_sysinfo(struct minios_sysinfo *si) {
    if (!si)
        return -1;
    return sys_sysinfo(si);
}

int minios_task_list(struct minios_taskinfo *out, uint32_t max) {
    if (!out || max == 0)
        return 0;
    return sys_task_info(out, max);
}

int minios_pipe(int op, int id, void *buf, uint32_t len) {
    return sys_pipe(op, id, buf, len);
}

int minios_poll_ctrl_c(void) {
    return sys_poll_ctrl_c();
}
