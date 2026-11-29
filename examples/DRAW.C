/* MiniCC example: MiniOS Canvas API (<minios.h>) demonstration.
 * Compile in-guest with: cc DRAW.C -o DRAW.BIN
 * 100% original MIT code.
 */
#include <string.h>
#include <minios.h>

int main(void)
{
    int ok = 1;
    int w = 0;
    int h = 0;
    const char *pass = "[minicc-draw] PASS\n";

    if (minios_canvas_open("MiniCC DRAW") != 0)
        ok = 0;

    minios_canvas_size(&w, &h);
    if (w <= 0 || h <= 0)
        ok = 0;

    minios_canvas_batch(1);
    minios_canvas_clear(minios_rgb(16, 24, 32));
    minios_canvas_rect(2, 2, 60, 40, minios_rgb(192, 48, 48));
    minios_canvas_line(4, 4, 100, 60, minios_rgb(48, 192, 48));
    minios_canvas_line(4, 60, 100, 4, minios_rgb(48, 48, 192));
    minios_canvas_circle(70, 32, 20, minios_rgb(224, 192, 64), 0);
    minios_canvas_text(6, 70, "MiniCC DRAW", minios_rgb(255, 255, 255));
    minios_canvas_batch(0);
    minios_canvas_present();

    minios_sleep_ms(60);

    if (minios_canvas_close() != 0)
        ok = 0;

    if (ok) {
        minios_serial_write(pass, (unsigned int)strlen(pass));
    } else {
        const char *fail = "[minicc-draw] FAIL\n";
        minios_serial_write(fail, (unsigned int)strlen(fail));
    }
    return ok ? 0 : 1;
}
