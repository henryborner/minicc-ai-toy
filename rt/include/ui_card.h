/* MiniOS 2.0 Theme-Aware UI Toolkit (sdk/include/ui_card.h)
 * 100% original MIT code. Header-only, integer-only, MiniCC --slim -O1 safe.
 *
 * Automatically adapts buttons, panels, wells, dividers, nav items, badges,
 * and progress bars to the active system theme returned by minios_get_theme():
 *   0 = Slate (Modern Light)   1 = Midnight (Global Dark)
 *   2 = Light (Modern Light)   3 = Classic (1995 4-tone 3D Bevel Chrome)
 */
#ifndef MINIOS_SDK_UI_CARD_H
#define MINIOS_SDK_UI_CARD_H

#include <stdint.h>
#include <string.h>
#include <minios.h>

/* ---- Truecolor 32bpp MiniOS palette constants (8bpp auto-quantized) ---- */
#define UI_COL_RGB(r, g, b) minios_rgb32((r), (g), (b))
#define UI_COL_BG          (MINIOS_COLOR_RGB32 | 0xF3F5F8u)
#define UI_COL_SURF        (MINIOS_COLOR_RGB32 | 0xFFFFFFu)
#define UI_COL_HOV         (MINIOS_COLOR_RGB32 | 0xE8EDF3u)
#define UI_COL_BDR         (MINIOS_COLOR_RGB32 | 0xCFD6DFu)
#define UI_COL_DIV         (MINIOS_COLOR_RGB32 | 0xE3E8EEu)
#define UI_COL_PRI         (MINIOS_COLOR_RGB32 | 0x1D232Au)
#define UI_COL_SEC         (MINIOS_COLOR_RGB32 | 0x5C6672u)
#define UI_COL_DARK_WIN    (MINIOS_COLOR_RGB32 | 0x1C2028u)
#define UI_COL_DARK_CARD   (MINIOS_COLOR_RGB32 | 0x252A34u)
#define UI_COL_DARK_BDR    (MINIOS_COLOR_RGB32 | 0x373E4Cu)
#define UI_COL_ACCENT      (MINIOS_COLOR_RGB32 | 0x0078D4u)
#define UI_COL_ACCENT_SOFT (MINIOS_COLOR_RGB32 | 0xDCEBFBu)
#define UI_COL_ACCENT_HOV  (MINIOS_COLOR_RGB32 | 0x1B8AE0u)

/* Semantic status tones */
#define UI_COL_OK          (MINIOS_COLOR_RGB32 | 0x107C10u)
#define UI_COL_TEAL        (MINIOS_COLOR_RGB32 | 0x008B94u)
#define UI_COL_ERR         (MINIOS_COLOR_RGB32 | 0xC42B1Cu)
#define UI_COL_WARN        (MINIOS_COLOR_RGB32 | 0x9D5D00u)
#define UI_COL_WHITE       (MINIOS_COLOR_RGB32 | 0xFFFFFFu)

/* Classic 1995 3D bevel tones */
#define UI_COL_CL_FACE     (MINIOS_COLOR_RGB32 | 0xC0C0C0u)
#define UI_COL_CL_LIGHT    (MINIOS_COLOR_RGB32 | 0xDFDFDFu)
#define UI_COL_CL_SHADOW   (MINIOS_COLOR_RGB32 | 0x808080u)
#define UI_COL_CL_DARK     (MINIOS_COLOR_RGB32 | 0x000000u)
#define UI_COL_CL_NAVY     (MINIOS_COLOR_RGB32 | 0x000080u)

#define UI_CHAR_W          8
#define UI_CHAR_H          8

/* Cached active system theme (updated via ui_theme_sync() / ui_begin_frame()) */
static int g_ui_theme = 0;

static inline int ui_theme_sync(void) {
    int t = minios_get_theme();
    if (t < 0 || t > 3) t = 0;
    g_ui_theme = t;
    return t;
}

static inline int ui_is_dark(void)    { return g_ui_theme == 1; }
static inline int ui_is_classic(void) { return g_ui_theme == 3; }

/* ---- Dynamic semantic colors for the active theme ---- */
static inline uint32_t ui_bg(void) {
    if (g_ui_theme == 3) return UI_COL_CL_FACE;
    if (g_ui_theme == 1) return UI_COL_DARK_WIN;
    return UI_COL_BG;
}
static inline uint32_t ui_surf(void) {
    if (g_ui_theme == 3) return UI_COL_CL_FACE;
    if (g_ui_theme == 1) return UI_COL_DARK_CARD;
    return UI_COL_SURF;
}
static inline uint32_t ui_surf_well(void) {
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0x1A1E26u);
    return UI_COL_WHITE;
}
static inline uint32_t ui_bdr(void) {
    if (g_ui_theme == 3) return UI_COL_CL_SHADOW;
    if (g_ui_theme == 1) return UI_COL_DARK_BDR;
    return UI_COL_BDR;
}
static inline uint32_t ui_div(void) {
    if (g_ui_theme == 3) return UI_COL_CL_SHADOW;
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0x303744u);
    return UI_COL_DIV;
}
static inline uint32_t ui_hov(void) {
    if (g_ui_theme == 3) return (MINIOS_COLOR_RGB32 | 0xD4D4D4u);
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0x2F3644u);
    return UI_COL_HOV;
}
static inline uint32_t ui_pri(void) {
    if (g_ui_theme == 3) return UI_COL_CL_DARK;
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0xECEFF4u);
    return UI_COL_PRI;
}
static inline uint32_t ui_sec(void) {
    if (g_ui_theme == 3) return (MINIOS_COLOR_RGB32 | 0x404040u);
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0x9AA4B2u);
    return UI_COL_SEC;
}
static inline uint32_t ui_accent(void) {
    if (g_ui_theme == 3) return UI_COL_CL_NAVY;
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0x3B9EFFu);
    return UI_COL_ACCENT;
}
static inline uint32_t ui_sel_bg(void) {
    if (g_ui_theme == 3) return UI_COL_CL_NAVY;
    if (g_ui_theme == 1) return (MINIOS_COLOR_RGB32 | 0x1E3A5Fu);
    return UI_COL_ACCENT_SOFT;
}
static inline uint32_t ui_sel_fg(void) {
    if (g_ui_theme == 3 || g_ui_theme == 1) return UI_COL_WHITE;
    return UI_COL_ACCENT;
}

static inline int ui_hit(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static inline void ui_text_clip(int x, int y, const char *s, int max_px,
                                uint32_t color) {
    if (!s || max_px < UI_CHAR_W)
        return;
    int max_chars = max_px / UI_CHAR_W;
    if (max_chars > 95)
        max_chars = 95;
    int len = (int)strlen(s);
    if (len <= max_chars) {
        minios_canvas_text(x, y, s, color);
        return;
    }
    char buf[96];
    if (max_chars >= 3) {
        memcpy(buf, s, (size_t)(max_chars - 2));
        buf[max_chars - 2] = '.';
        buf[max_chars - 1] = '.';
        buf[max_chars] = '\0';
    } else {
        memcpy(buf, s, (size_t)max_chars);
        buf[max_chars] = '\0';
    }
    minios_canvas_text(x, y, buf, color);
}

/* ---- Authentic 4-tone 1995 3D bevel ---- */
static inline void ui_bevel(int x, int y, int w, int h, int sunken, uint32_t face) {
    if (w < 4 || h < 4)
        return;
    uint32_t tl1 = sunken ? UI_COL_CL_SHADOW : UI_COL_WHITE;
    uint32_t tl2 = sunken ? UI_COL_CL_DARK   : UI_COL_CL_LIGHT;
    uint32_t br1 = sunken ? UI_COL_WHITE     : UI_COL_CL_DARK;
    uint32_t br2 = sunken ? UI_COL_CL_LIGHT  : UI_COL_CL_SHADOW;
    minios_canvas_rect(x, y, w, h, face);
    minios_canvas_rect(x, y, w, 1, tl1);
    minios_canvas_rect(x, y, 1, h, tl1);
    minios_canvas_rect(x + 1, y + 1, w - 2, 1, tl2);
    minios_canvas_rect(x + 1, y + 1, 1, h - 2, tl2);
    minios_canvas_rect(x, y + h - 1, w, 1, br1);
    minios_canvas_rect(x + w - 1, y, 1, h, br1);
    minios_canvas_rect(x + 1, y + h - 2, w - 2, 1, br2);
    minios_canvas_rect(x + w - 2, y + 1, 1, h - 2, br2);
}

static inline void ui_begin_frame(void) {
    ui_theme_sync();
    minios_canvas_clear(ui_bg());
}

static inline void ui_divider(int x, int y, int w) {
    if (w <= 0)
        return;
    if (g_ui_theme == 3) {
        minios_canvas_rect(x, y, w, 1, UI_COL_CL_SHADOW);
        minios_canvas_rect(x, y + 1, w, 1, UI_COL_WHITE);
    } else {
        minios_canvas_rect(x, y, w, 1, ui_div());
    }
}

static inline void ui_card(int x, int y, int w, int h,
                           uint32_t fill, uint32_t border) {
    if (w <= 0 || h <= 0)
        return;
    minios_canvas_rect(x, y, w, h, fill);
    minios_canvas_box(x, y, w, h, border);
}

/* Theme-aware panel/groupbox */
static inline void ui_panel(int x, int y, int w, int h) {
    if (w <= 2 || h <= 2)
        return;
    if (g_ui_theme == 3) {
        /* Classic etched 3D groupbox */
        minios_canvas_rect(x, y, w, h, UI_COL_CL_FACE);
        minios_canvas_box(x + 1, y + 1, w - 1, h - 1, UI_COL_WHITE);
        minios_canvas_box(x, y, w - 1, h - 1, UI_COL_CL_SHADOW);
    } else {
        ui_card(x, y, w, h, ui_surf(), ui_bdr());
    }
}

static inline void ui_card_header(int x, int y, int w,
                                  const char *title, uint32_t accent) {
    ui_text_clip(x + 10, y + 8, title, w - 20, accent);
    ui_divider(x + 10, y + 21, w - 20);
}

static inline void ui_panel_header(int x, int y, int w, const char *title) {
    ui_card_header(x, y, w, title, ui_accent());
}

/* Theme-aware sunken content well (for file lists, editors, tables) */
static inline void ui_well(int x, int y, int w, int h) {
    if (w < 4 || h < 4)
        return;
    if (g_ui_theme == 3)
        ui_bevel(x, y, w, h, 1, UI_COL_WHITE);
    else
        ui_card(x, y, w, h, ui_surf_well(), ui_bdr());
}

static inline void ui_progress_bar(int x, int y, int w, int h,
                                   uint32_t num, uint32_t den, uint32_t fg) {
    if (w < 4 || h < 4)
        return;
    if (g_ui_theme == 3) {
        ui_bevel(x, y, w, h, 1, UI_COL_CL_FACE);
    } else {
        minios_canvas_rect(x, y, w, h, ui_hov());
        minios_canvas_box(x, y, w, h, ui_bdr());
    }
    if (den == 0)
        return;
    if (num > den)
        num = den;
    int pad = (g_ui_theme == 3) ? 2 : 1;
    int inner_w = w - pad * 2;
    if (inner_w <= 0)
        return;
    uint32_t max_den = 0xFFFFFFFFu / (uint32_t)inner_w;
    while (den > max_den && den > 1u) {
        num >>= 1;
        den >>= 1;
    }
    int fill_w = (int)((num * (uint32_t)inner_w) / den);
    if (num > 0 && fill_w < 2)
        fill_w = 2;
    if (fill_w > inner_w)
        fill_w = inner_w;
    if (fill_w <= 0)
        return;
    if (g_ui_theme == 3) {
        /* Classic segmented navy blocks */
        int bx = x + pad;
        int end = bx + fill_w;
        while (bx < end) {
            int bw = 8;
            if (bx + bw > end) bw = end - bx;
            minios_canvas_rect(bx, y + pad, bw, h - pad * 2, UI_COL_CL_NAVY);
            bx += 10;
        }
    } else {
        minios_canvas_rect(x + pad, y + pad, fill_w, h - pad * 2, fg);
    }
}

static inline void ui_button_ex(int x, int y, int w, int h,
                                const char *label, uint32_t bg,
                                uint32_t bdr, uint32_t fg) {
    ui_card(x, y, w, h, bg, bdr);
    if (!label)
        return;
    int len = (int)strlen(label);
    int tx = x + (w - len * UI_CHAR_W) / 2;
    int ty = y + (h - UI_CHAR_H) / 2;
    if (tx < x + 4)
        tx = x + 4;
    ui_text_clip(tx, ty, label, w - 8, fg);
}

/* Theme-aware button: 4-tone 3D bevel in Classic, Dark/Light flat in Modern */
static inline void ui_button(int x, int y, int w, int h,
                             const char *label, int primary, int hovered) {
    if (g_ui_theme == 3) {
        ui_bevel(x, y, w, h, 0, hovered ? UI_COL_CL_LIGHT : UI_COL_CL_FACE);
        if (primary && w > 8 && h > 8)
            minios_canvas_box(x + 3, y + 3, w - 6, h - 6, UI_COL_CL_DARK);
        if (label) {
            int len = (int)strlen(label);
            int tx = x + (w - len * UI_CHAR_W) / 2;
            int ty = y + (h - UI_CHAR_H) / 2;
            if (tx < x + 4) tx = x + 4;
            ui_text_clip(tx, ty, label, w - 8, UI_COL_CL_DARK);
        }
        return;
    }
    uint32_t bg, bdr, fg;
    if (primary) {
        bg = hovered ? UI_COL_ACCENT_HOV : ui_accent();
        bdr = bg;
        fg = UI_COL_WHITE;
    } else {
        bg = hovered ? ui_hov() : ui_surf();
        bdr = hovered ? ui_accent() : ui_bdr();
        fg = ui_pri();
    }
    ui_button_ex(x, y, w, h, label, bg, bdr, fg);
}

/* Theme-aware sidebar navigation item */
static inline void ui_nav_item(int x, int y, int w, int h,
                               const char *label, int active, int hovered) {
    if (active) {
        minios_canvas_rect(x, y, w, h, ui_sel_bg());
        if (g_ui_theme != 3)
            minios_canvas_rect(x, y + 4, 3, h - 8, ui_accent());
        ui_text_clip(x + 10, y + (h - UI_CHAR_H) / 2, label, w - 14, ui_sel_fg());
    } else {
        if (hovered)
            minios_canvas_rect(x, y, w, h, ui_hov());
        ui_text_clip(x + 10, y + (h - UI_CHAR_H) / 2, label, w - 14, ui_pri());
    }
}

/* Theme-aware bottom status bar */
static inline void ui_statusbar(int x, int y, int w, int h, const char *text) {
    if (g_ui_theme == 3) {
        minios_canvas_rect(x, y, w, h, UI_COL_CL_FACE);
        ui_bevel(x + 2, y + 2, w - 4, h - 4, 1, UI_COL_CL_FACE);
        ui_text_clip(x + 8, y + (h - UI_CHAR_H) / 2, text, w - 16, UI_COL_CL_DARK);
    } else {
        minios_canvas_rect(x, y, w, h, ui_surf());
        minios_canvas_rect(x, y, w, 1, ui_bdr());
        ui_text_clip(x + 10, y + (h - UI_CHAR_H) / 2, text, w - 20, ui_sec());
    }
}

static inline void ui_tab_bar(int x, int y, int w, int h,
                              const char *const *labels, int count,
                              int active, int hover, int tab_w) {
    minios_canvas_rect(x, y, w, h, ui_surf());
    minios_canvas_rect(x, y + h - 1, w, 1, ui_bdr());
    for (int i = 0; i < count; i++) {
        int tx = x + 10 + i * tab_w;
        int is_act = (i == active);
        if (g_ui_theme == 3) {
            ui_bevel(tx, y + 3, tab_w - 4, h - 4, is_act,
                     is_act ? UI_COL_CL_LIGHT : UI_COL_CL_FACE);
            ui_text_clip(tx + 8, y + (h - UI_CHAR_H) / 2, labels[i],
                         tab_w - 16, UI_COL_CL_DARK);
        } else {
            if (!is_act && i == hover)
                minios_canvas_rect(tx, y + 2, tab_w - 6, h - 4, ui_hov());
            uint32_t col = is_act ? ui_accent() : ui_sec();
            ui_text_clip(tx + 6, y + (h - UI_CHAR_H) / 2, labels[i],
                         tab_w - 12, col);
            if (is_act)
                minios_canvas_rect(tx + 4, y + h - 3, tab_w - 14, 2, ui_accent());
        }
    }
}


static inline void ui_badge(int x, int y, const char *label,
                            uint32_t bg, uint32_t fg) {
    int len = (int)strlen(label);
    int bw = len * UI_CHAR_W + 8;
    minios_canvas_rect(x, y, bw, 12, bg);
    minios_canvas_text(x + 4, y + 2, label, fg);
}

#endif /* MINIOS_SDK_UI_CARD_H */
