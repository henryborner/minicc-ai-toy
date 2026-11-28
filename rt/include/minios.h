/* MiniOS MiniCC shared runtime - freestanding <minios.h>
 * 100% original MIT code.
 *
 * Thin, stable C surface over the MiniOS `int 0x80` syscalls.
 */
#ifndef MINIOS_RT_MINIOS_H
#define MINIOS_RT_MINIOS_H

#include <stdint.h>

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

uint32_t minios_ticks_ms(void);
void minios_sleep_ms(uint32_t ms);
int minios_spawn(const char *name);
/* M11c: spawn a module with own argv; argc is clamped to 0..32. */
#define MINIOS_SPAWN_ARGS_MAX 32
int minios_spawn_args(const char *name, const char **argv, int argc);
int minios_wait(int pid, int nohang);
int minios_serial_write(const void *buf, uint32_t len);
int minios_serial_read(void *buf, uint32_t max);
void minios_beep(uint32_t freq, uint32_t ms);
int minios_sync(void);
int minios_getchar_nb(void);

int minios_canvas_open(const char *title);
int minios_canvas_close(void);
void minios_canvas_clear(uint32_t color);
void minios_canvas_pixel(int x, int y, uint32_t color);
void minios_canvas_rect(int x, int y, int w, int h, uint32_t color);
void minios_canvas_line(int x0, int y0, int x1, int y1, uint32_t color);
void minios_canvas_box(int x, int y, int w, int h, uint32_t color);
void minios_canvas_circle(int x, int y, int r, uint32_t color, int fill);
void minios_canvas_text(int x, int y, const char *text, uint32_t color);
void minios_canvas_batch(int on);
void minios_canvas_present(void);
int minios_canvas_event(struct minios_canvas_event *ev);
void minios_canvas_size(int *w, int *h);

#endif /* MINIOS_RT_MINIOS_H */
