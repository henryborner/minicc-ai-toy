/* MiniOS 2.0 Interactive UI Toolkit (sdk/include/ui_kit.h)
 * 100% original MIT code. Header-only, integer-only, MiniCC --slim -O1 safe.
 *
 * Built on top of <ui_card.h>, providing an immediate-mode UI context (UiCtx)
 * and a complete theme-aware interactive widget suite:
 *   - Layout & chrome: ui_toolbar, ui_groupbox, ui_label, ui_label_sec
 *   - Buttons:         ui_btn, ui_btn_ex, ui_tool_btn (with press-down feedback)
 *   - Choices:         ui_checkbox, ui_radio, ui_toggle, ui_tabs
 *   - Ranges & scroll: ui_slider, ui_scrollbar_v
 *   - Text & lists:    ui_textbox, ui_list_row (single + double-click)
 *   - Overlays:        ui_dropdown / ui_dropdown_popup, ui_modal_confirm
 */
#ifndef MINIOS_SDK_UI_KIT_H
#define MINIOS_SDK_UI_KIT_H

#include <ui_card.h>

/* Thin 2-tone bevel (1px edges) for compact buttons / scrollbar arrows */
static inline void ui_bevel_thin(int x, int y, int w, int h, int sunken, uint32_t face) {
    if (w < 3 || h < 3)
        return;
    uint32_t tl = sunken ? UI_COL_CL_SHADOW : UI_COL_WHITE;
    uint32_t br = sunken ? UI_COL_WHITE     : UI_COL_CL_SHADOW;
    minios_canvas_rect(x, y, w, h, face);
    minios_canvas_rect(x, y, w, 1, tl);
    minios_canvas_rect(x, y, 1, h, tl);
    minios_canvas_rect(x, y + h - 1, w, 1, br);
    minios_canvas_rect(x + w - 1, y, 1, h, br);
}

/* Crisp pixel arrows (dir: 0=up, 1=down, 2=left, 3=right) */
static inline void ui_arrow(int cx, int cy, int dir, uint32_t col) {
    if (dir == 0) {
        minios_canvas_rect(cx, cy - 2, 1, 1, col);
        minios_canvas_rect(cx - 1, cy - 1, 3, 1, col);
        minios_canvas_rect(cx - 2, cy, 5, 1, col);
        minios_canvas_rect(cx - 3, cy + 1, 7, 1, col);
    } else if (dir == 1) {
        minios_canvas_rect(cx - 3, cy - 1, 7, 1, col);
        minios_canvas_rect(cx - 2, cy, 5, 1, col);
        minios_canvas_rect(cx - 1, cy + 1, 3, 1, col);
        minios_canvas_rect(cx, cy + 2, 1, 1, col);
    } else if (dir == 2) {
        minios_canvas_rect(cx - 2, cy, 1, 1, col);
        minios_canvas_rect(cx - 1, cy - 1, 1, 3, col);
        minios_canvas_rect(cx, cy - 2, 1, 5, col);
        minios_canvas_rect(cx + 1, cy - 3, 1, 7, col);
    } else {
        minios_canvas_rect(cx - 1, cy - 3, 1, 7, col);
        minios_canvas_rect(cx, cy - 2, 1, 5, col);
        minios_canvas_rect(cx + 1, cy - 1, 1, 3, col);
        minios_canvas_rect(cx + 2, cy, 1, 1, col);
    }
}

/* Crisp 7x7 checkmark glyph */
static inline void ui_checkmark(int x, int y, uint32_t col) {
    minios_canvas_rect(x,     y + 3, 1, 2, col);
    minios_canvas_rect(x + 1, y + 4, 1, 2, col);
    minios_canvas_rect(x + 2, y + 5, 1, 2, col);
    minios_canvas_rect(x + 3, y + 4, 1, 2, col);
    minios_canvas_rect(x + 4, y + 3, 1, 2, col);
    minios_canvas_rect(x + 5, y + 2, 1, 2, col);
    minios_canvas_rect(x + 6, y + 1, 1, 2, col);
}

/* Theme-aware titled groupbox (Classic etched border with title cutout!) */
static inline void ui_groupbox(int x, int y, int w, int h, const char *title) {
    if (w <= 8 || h <= 16)
        return;
    if (g_ui_theme == 3) {
        int gy = y + 4;
        int gh = h - 4;
        minios_canvas_rect(x, gy, w, gh, UI_COL_CL_FACE);
        minios_canvas_box(x + 1, gy + 1, w - 1, gh - 1, UI_COL_WHITE);
        minios_canvas_box(x, gy, w - 1, gh - 1, UI_COL_CL_SHADOW);
        if (title && title[0]) {
            int tw = (int)strlen(title) * UI_CHAR_W + 8;
            if (tw > w - 16) tw = w - 16;
            minios_canvas_rect(x + 8, y, tw, 10, UI_COL_CL_FACE);
            ui_text_clip(x + 12, y + 1, title, tw - 8, UI_COL_CL_DARK);
        }
    } else {
        ui_card(x, y, w, h, ui_surf(), ui_bdr());
        if (title && title[0]) {
            ui_text_clip(x + 10, y + 7, title, w - 20, ui_accent());
            ui_divider(x + 10, y + 19, w - 20);
        }
    }
}

/* Theme-aware top toolbar strip */
static inline void ui_toolbar(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0)
        return;
    if (g_ui_theme == 3) {
        minios_canvas_rect(x, y, w, h, UI_COL_CL_FACE);
        minios_canvas_rect(x, y + h - 2, w, 1, UI_COL_CL_SHADOW);
        minios_canvas_rect(x, y + h - 1, w, 1, UI_COL_WHITE);
    } else {
        minios_canvas_rect(x, y, w, h, ui_surf());
        minios_canvas_rect(x, y + h - 1, w, 1, ui_bdr());
    }
}

static inline void ui_label(int x, int y, const char *s, int max_px) {
    ui_text_clip(x, y, s, max_px, ui_pri());
}

static inline void ui_label_sec(int x, int y, const char *s, int max_px) {
    ui_text_clip(x, y, s, max_px, ui_sec());
}

/* Theme-aware stateless button (with optional pressed state) */
static inline void ui_button_state(int x, int y, int w, int h,
                                   const char *label, int primary,
                                   int hovered, int pressed) {
    if (g_ui_theme == 3) {
        ui_bevel(x, y, w, h, pressed ? 1 : 0,
                 (!pressed && hovered) ? UI_COL_CL_LIGHT : UI_COL_CL_FACE);
        if (primary && !pressed && w > 8 && h > 8)
            minios_canvas_box(x + 3, y + 3, w - 6, h - 6, UI_COL_CL_DARK);
        if (label) {
            int len = (int)strlen(label);
            int tx = x + (w - len * UI_CHAR_W) / 2 + (pressed ? 1 : 0);
            int ty = y + (h - UI_CHAR_H) / 2 + (pressed ? 1 : 0);
            if (tx < x + 4) tx = x + 4;
            ui_text_clip(tx, ty, label, w - 8, UI_COL_CL_DARK);
        }
        return;
    }
    uint32_t bg, bdr, fg;
    if (primary) {
        bg = pressed ? UI_COL_ACCENT : (hovered ? UI_COL_ACCENT_HOV : ui_accent());
        bdr = bg;
        fg = UI_COL_WHITE;
    } else {
        bg = pressed ? ui_sel_bg() : (hovered ? ui_hov() : ui_surf());
        bdr = (hovered || pressed) ? ui_accent() : ui_bdr();
        fg = pressed ? ui_sel_fg() : ui_pri();
    }
    ui_button_ex(x, y, w, h, label, bg, bdr, fg);
}

/* ============================================================================
 * Immediate-Mode Interactive UI Context & Complete Widget API
 * ============================================================================ */

typedef struct UiCtx {
    int w, h;
    int mx, my;
    int mouse_down;
    int mouse_pressed;
    int mouse_rpressed;
    int mouse_released;
    int key;
    int key_mods;
    int key_q[16];
    int key_mods_q[16];
    int key_qhead;
    int key_qtail;
    int closed;
    int close_requested;
    int wheel_dy;
    int dirty;
    int hot_id;
    int active_id;
    int focus_id;
    int cursor_pos;
    int sel_anchor;
    int scroll_x;
    int open_popup_id;
    int modal_active;
    int last_click_id;
    uint32_t last_click_ms;
    int drag_anchor;
    uint32_t frame_ms;
} UiCtx;

static inline void ui_ctx_init(UiCtx *u) {
    memset(u, 0, sizeof(UiCtx));
    u->mx = -1;
    u->my = -1;
    u->dirty = 1;
    minios_canvas_size(&u->w, &u->h);
}

static inline int ui_ctx_next_key(UiCtx *u) {
    if (!u)
        return 0;
    if (u->key_qtail != u->key_qhead) {
        u->key = u->key_q[u->key_qtail];
        u->key_mods = u->key_mods_q[u->key_qtail];
        u->key_qtail = (u->key_qtail + 1) & 15;
        return 1;
    }
    u->key = 0;
    u->key_mods = 0;
    return 0;
}

static inline void ui_ctx_event(UiCtx *u, const struct minios_canvas_event *ev) {
    if (!u || !ev)
        return;
    if (ev->closed) {
        u->closed = 1;
        return;
    }
    if (ev->type == MINIOS_EV_CLOSE) {
        u->close_requested = 1;
        u->dirty = 1;
        return;
    }
    if (ev->type == MINIOS_EV_RESIZE) {
        if (ev->width > 0 && ev->height > 0) {
            u->w = (int)ev->width;
            u->h = (int)ev->height;
        }
        u->dirty = 1;
    } else if (ev->type == MINIOS_EV_MOUSE_MOVE) {
        u->mx = (int)ev->x;
        u->my = (int)ev->y;
        u->dirty = 1;
    } else if (ev->type == MINIOS_EV_MOUSE_DOWN) {
        u->mx = (int)ev->x;
        u->my = (int)ev->y;
        if (ev->buttons & 2u) {
            u->mouse_rpressed = 1;
        } else {
            u->mouse_down = 1;
            u->mouse_pressed = 1;
        }
        u->dirty = 1;
    } else if (ev->type == MINIOS_EV_MOUSE_UP) {
        u->mx = (int)ev->x;
        u->my = (int)ev->y;
        if (!(ev->buttons & 1u) && u->mouse_down) {
            u->mouse_down = 0;
            u->mouse_released = 1;
        }
        u->dirty = 1;
    } else if (ev->type == MINIOS_EV_KEY) {
        if (u->key == 0) {
            u->key = (int)ev->key;
            u->key_mods = (int)ev->buttons;
        } else {
            int next = (u->key_qhead + 1) & 15;
            if (next != u->key_qtail) {
                u->key_q[u->key_qhead] = (int)ev->key;
                u->key_mods_q[u->key_qhead] = (int)ev->buttons;
                u->key_qhead = next;
            }
        }
        u->dirty = 1;
    } else if (ev->type == MINIOS_EV_WHEEL) {
        u->wheel_dy += (int)ev->y;
        u->dirty = 1;
    }
}

static inline void ui_ctx_begin_frame(UiCtx *u) {
    u->frame_ms = minios_ticks_ms();
    ui_theme_sync();
    minios_canvas_clear(ui_bg());
    u->hot_id = 0;
    u->dirty = 0;
}

static inline void ui_ctx_end_frame(UiCtx *u) {
    if (u->mouse_released)
        u->active_id = 0;
    u->mouse_pressed = 0;
    u->mouse_rpressed = 0;
    u->mouse_released = 0;
    if (ui_ctx_next_key(u))
        u->dirty = 1;
    u->wheel_dy = 0;
    u->close_requested = 0;
    minios_canvas_present();
}

static inline int ui_ctx_can_interact(const UiCtx *u, int is_overlay) {
    if (u->modal_active && !is_overlay)
        return 0;
    if (u->open_popup_id != 0 && !is_overlay)
        return 0;
    return 1;
}

/* ---- Interactive Push Button (returns 1 on click) ---- */
static inline int ui_btn_ex(UiCtx *u, int id, int x, int y, int w, int h,
                            const char *label, int primary, int is_overlay) {
    int can = ui_ctx_can_interact(u, is_overlay);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int clicked = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            u->active_id = id;
            u->focus_id = id;
        }
    }
    if (u->active_id == id && u->mouse_released) {
        if (hov) clicked = 1;
    }
    int pressed = (u->active_id == id && hov && u->mouse_down);
    ui_button_state(x, y, w, h, label, primary, hov, pressed);
    return clicked;
}

static inline int ui_btn(UiCtx *u, int id, int x, int y, int w, int h,
                         const char *label, int primary) {
    return ui_btn_ex(u, id, x, y, w, h, label, primary, 0);
}

/* ---- Interactive Toolbar Button (flat until hovered or toggled) ---- */
static inline int ui_tool_btn(UiCtx *u, int id, int x, int y, int w, int h,
                              const char *label, int toggled) {
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int clicked = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) u->active_id = id;
    }
    if (u->active_id == id && u->mouse_released && hov)
        clicked = 1;
    int pressed = (u->active_id == id && hov && u->mouse_down);
    int sunken = pressed || toggled;

    if (g_ui_theme == 3) {
        if (sunken)
            ui_bevel_thin(x, y, w, h, 1, UI_COL_CL_LIGHT);
        else if (hov)
            ui_bevel_thin(x, y, w, h, 0, UI_COL_CL_FACE);
        if (label) {
            int len = (int)strlen(label);
            int tx = x + (w - len * UI_CHAR_W) / 2 + (sunken ? 1 : 0);
            int ty = y + (h - UI_CHAR_H) / 2 + (sunken ? 1 : 0);
            ui_text_clip(tx, ty, label, w - 6, UI_COL_CL_DARK);
        }
    } else {
        if (sunken)
            ui_card(x, y, w, h, ui_sel_bg(), ui_accent());
        else if (hov)
            ui_card(x, y, w, h, ui_hov(), ui_bdr());
        if (label) {
            int len = (int)strlen(label);
            int tx = x + (w - len * UI_CHAR_W) / 2;
            int ty = y + (h - UI_CHAR_H) / 2;
            ui_text_clip(tx, ty, label, w - 6, sunken ? ui_sel_fg() : ui_pri());
        }
    }
    return clicked;
}

/* ---- Interactive Checkbox (returns 1 when toggled) ---- */
static inline int ui_checkbox(UiCtx *u, int id, int x, int y,
                              const char *label, int *checked) {
    int lw = label ? ((int)strlen(label) * UI_CHAR_W) : 0;
    int hit_w = 18 + lw;
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, hit_w, 16);
    int changed = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            u->active_id = id;
            u->focus_id = id;
        }
    }
    if (u->active_id == id && u->mouse_released && hov) {
        *checked = !(*checked);
        changed = 1;
    }

    int bx = x, by = y + 1;
    if (g_ui_theme == 3) {
        ui_bevel(bx, by, 14, 14, 1, UI_COL_WHITE);
        if (*checked)
            ui_checkmark(bx + 4, by + 3, UI_COL_CL_DARK);
    } else {
        if (*checked) {
            ui_card(bx, by, 14, 14, ui_accent(), ui_accent());
            ui_checkmark(bx + 4, by + 3, UI_COL_WHITE);
        } else {
            ui_card(bx, by, 14, 14, ui_surf_well(), hov ? ui_accent() : ui_bdr());
        }
    }
    if (label)
        minios_canvas_text(x + 20, y + 4, label, ui_pri());
    return changed;
}

/* ---- Interactive Radio Button (returns 1 when selected) ---- */
static inline int ui_radio(UiCtx *u, int id, int x, int y,
                           const char *label, int *value, int option_val) {
    int lw = label ? ((int)strlen(label) * UI_CHAR_W) : 0;
    int hit_w = 18 + lw;
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, hit_w, 16);
    int changed = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            u->active_id = id;
            u->focus_id = id;
        }
    }
    if (u->active_id == id && u->mouse_released && hov) {
        if (*value != option_val) {
            *value = option_val;
            changed = 1;
        }
    }

    int sel = (*value == option_val);
    int cx = x + 7, cy = y + 8;
    if (g_ui_theme == 3) {
        minios_canvas_circle(cx, cy, 6, UI_COL_WHITE, 1);
        minios_canvas_circle(cx, cy, 6, UI_COL_CL_SHADOW, 0);
        if (sel)
            minios_canvas_circle(cx, cy, 2, UI_COL_CL_DARK, 1);
    } else {
        minios_canvas_circle(cx, cy, 6, ui_surf_well(), 1);
        minios_canvas_circle(cx, cy, 6, (sel || hov) ? ui_accent() : ui_bdr(), 0);
        if (sel)
            minios_canvas_circle(cx, cy, 3, ui_accent(), 1);
    }
    if (label)
        minios_canvas_text(x + 20, y + 4, label, ui_pri());
    return changed;
}

/* ---- Interactive Toggle Switch (returns 1 when toggled) ---- */
static inline int ui_toggle(UiCtx *u, int id, int x, int y,
                            const char *label, int *on) {
    int lw = label ? ((int)strlen(label) * UI_CHAR_W) : 0;
    int hit_w = 36 + (lw ? (8 + lw) : 0);
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, hit_w, 18);
    int changed = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            u->active_id = id;
            u->focus_id = id;
        }
    }
    if (u->active_id == id && u->mouse_released && hov) {
        *on = !(*on);
        changed = 1;
    }

    if (g_ui_theme == 3) {
        ui_bevel(x, y + 1, 34, 16, 1, *on ? UI_COL_CL_NAVY : UI_COL_CL_SHADOW);
        int kx = *on ? (x + 18) : (x + 2);
        ui_bevel(kx, y + 3, 14, 12, 0, UI_COL_CL_FACE);
    } else {
        uint32_t track = *on ? ui_accent() : ui_hov();
        uint32_t tbdr = *on ? ui_accent() : (hov ? ui_accent() : ui_bdr());
        ui_card(x, y + 1, 34, 16, track, tbdr);
        int kx = *on ? (x + 19) : (x + 3);
        uint32_t knob = *on ? UI_COL_WHITE : ui_sec();
        minios_canvas_rect(kx, y + 4, 12, 10, knob);
    }
    if (label)
        minios_canvas_text(x + 42, y + 5, label, ui_pri());
    return changed;
}

/* ---- Interactive Tab Bar (returns 1 on tab switch) ---- */
static inline int ui_tabs(UiCtx *u, int id, int x, int y, int w, int h,
                          const char *const *labels, int count,
                          int *active, int tab_w) {
    int can = ui_ctx_can_interact(u, 0);
    int hov = -1;
    int changed = 0;
    if (can && ui_hit(u->mx, u->my, x, y, w, h)) {
        int rel = u->mx - (x + 10);
        if (rel >= 0 && tab_w > 0) {
            int idx = rel / tab_w;
            if (idx >= 0 && idx < count) {
                hov = idx;
                u->hot_id = id;
                if (u->mouse_pressed && *active != idx) {
                    *active = idx;
                    changed = 1;
                }
            }
        }
    }
    ui_tab_bar(x, y, w, h, labels, count, *active, hov, tab_w);
    return changed;
}

/* ---- Interactive Horizontal Slider (returns 1 when value changes) ---- */
static inline int ui_slider(UiCtx *u, int id, int x, int y, int w,
                            int min_v, int max_v, int *val) {
    if (w < 24 || max_v <= min_v)
        return 0;
    int h = 18;
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int changed = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            u->active_id = id;
            u->focus_id = id;
        }
    }
    if (u->active_id == id && u->mouse_down) {
        int usable = w - 12;
        int rel = u->mx - (x + 6);
        if (rel < 0) rel = 0;
        if (rel > usable) rel = usable;
        int nv = min_v + (rel * (max_v - min_v) + usable / 2) / usable;
        if (nv < min_v) nv = min_v;
        if (nv > max_v) nv = max_v;
        if (nv != *val) {
            *val = nv;
            changed = 1;
        }
    }

    int cur = *val;
    if (cur < min_v) cur = min_v;
    if (cur > max_v) cur = max_v;
    int usable = w - 12;
    int thumb_x = x + ((cur - min_v) * usable) / (max_v - min_v);
    int track_y = y + 7;

    if (g_ui_theme == 3) {
        ui_bevel(x, track_y, w, 4, 1, UI_COL_CL_FACE);
        ui_bevel(thumb_x, y + 1, 12, 16, 0,
                 (hov || u->active_id == id) ? UI_COL_CL_LIGHT : UI_COL_CL_FACE);
    } else {
        minios_canvas_rect(x, track_y, w, 4, ui_hov());
        minios_canvas_box(x, track_y, w, 4, ui_bdr());
        int fill_w = thumb_x - x + 6;
        if (fill_w > 2)
            minios_canvas_rect(x + 1, track_y + 1, fill_w - 1, 2, ui_accent());
        uint32_t tcol = (u->active_id == id || hov) ? UI_COL_ACCENT_HOV : ui_accent();
        ui_card(thumb_x, y + 2, 12, 14, tcol, UI_COL_WHITE);
    }
    return changed;
}

/* ---- Interactive Vertical Scrollbar (returns 1 when *scroll changes) ---- */
static inline int ui_scrollbar_v(UiCtx *u, int id, int x, int y, int h,
                                 int total, int visible, int *scroll) {
    int w = 16;
    if (h < 48)
        return 0;
    int max_scroll = total - visible;
    if (max_scroll < 0) max_scroll = 0;
    if (*scroll < 0) *scroll = 0;
    if (*scroll > max_scroll) *scroll = max_scroll;

    int btn_h = 16;
    int track_y = y + btn_h;
    int track_h = h - btn_h * 2;
    int thumb_h = track_h;
    if (total > visible && total > 0) {
        thumb_h = (track_h * visible) / total;
        if (thumb_h < 18) thumb_h = 18;
        if (thumb_h > track_h) thumb_h = track_h;
    }
    int thumb_y = track_y;
    if (max_scroll > 0)
        thumb_y = track_y + ((*scroll) * (track_h - thumb_h)) / max_scroll;

    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int changed = 0;
    int up_pressed = 0, dn_pressed = 0;

    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            if (u->my < track_y) {
                if (*scroll > 0) { (*scroll)--; changed = 1; }
                up_pressed = 1;
            } else if (u->my >= y + h - btn_h) {
                if (*scroll < max_scroll) { (*scroll)++; changed = 1; }
                dn_pressed = 1;
            } else if (u->my >= thumb_y && u->my < thumb_y + thumb_h) {
                u->active_id = id;
                u->drag_anchor = u->my - thumb_y;
            } else if (u->my < thumb_y) {
                int ns = *scroll - (visible > 1 ? visible - 1 : 1);
                if (ns < 0) ns = 0;
                if (ns != *scroll) { *scroll = ns; changed = 1; }
            } else {
                int ns = *scroll + (visible > 1 ? visible - 1 : 1);
                if (ns > max_scroll) ns = max_scroll;
                if (ns != *scroll) { *scroll = ns; changed = 1; }
            }
        }
    }
    if (u->active_id == id && u->mouse_down && max_scroll > 0 && track_h > thumb_h) {
        int ny = u->my - u->drag_anchor - track_y;
        int span = track_h - thumb_h;
        if (ny < 0) ny = 0;
        if (ny > span) ny = span;
        int ns = (ny * max_scroll + span / 2) / span;
        if (ns < 0) ns = 0;
        if (ns > max_scroll) ns = max_scroll;
        if (ns != *scroll) {
            *scroll = ns;
            changed = 1;
            thumb_y = track_y + ((*scroll) * span) / max_scroll;
        }
    }

    if (g_ui_theme == 3) {
        minios_canvas_rect(x, track_y, w, track_h, UI_COL_CL_LIGHT);
        ui_bevel(x, y, w, btn_h, up_pressed, UI_COL_CL_FACE);
        ui_arrow(x + 8, y + 8, 0, UI_COL_CL_DARK);
        ui_bevel(x, y + h - btn_h, w, btn_h, dn_pressed, UI_COL_CL_FACE);
        ui_arrow(x + 8, y + h - btn_h + 8, 1, UI_COL_CL_DARK);
        if (max_scroll > 0)
            ui_bevel(x, thumb_y, w, thumb_h, 0, UI_COL_CL_FACE);
    } else {
        minios_canvas_rect(x, y, w, h, ui_bg());
        minios_canvas_rect(x, y, 1, h, ui_div());
        ui_arrow(x + 8, y + 8, 0, ui_sec());
        ui_arrow(x + 8, y + h - btn_h + 8, 1, ui_sec());
        if (max_scroll > 0) {
            uint32_t tcol = (u->active_id == id || hov) ? ui_accent() : ui_bdr();
            minios_canvas_rect(x + 3, thumb_y, w - 6, thumb_h, tcol);
        }
    }
    return changed;
}

/* ---- Interactive Single-Line Textbox (returns 1=Enter, 2=Edited, 0=None) ---- */
static inline int ui_textbox(UiCtx *u, int id, int x, int y, int w, int h,
                             char *buf, int cap, const char *placeholder) {
    if (!buf || cap < 2 || w < 24 || h < 16)
        return 0;
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int len = (int)strlen(buf);
    int res = 0;

    if (hov) u->hot_id = id;
    if (can && u->mouse_pressed) {
        if (hov) {
            if (u->focus_id != id)
                u->scroll_x = 0;
            u->focus_id = id;
            u->active_id = id;
            int click_col = (u->mx - (x + 6)) / UI_CHAR_W + u->scroll_x;
            if (click_col < 0) click_col = 0;
            if (click_col > len) click_col = len;
            if (u->last_click_id == id && (u->frame_ms - u->last_click_ms) < 400u) {
                u->sel_anchor = 0;
                u->cursor_pos = len;
                u->last_click_id = 0;
            } else {
                u->cursor_pos = click_col;
                u->sel_anchor = click_col;
                u->last_click_id = id;
                u->last_click_ms = u->frame_ms;
            }
        } else if (u->focus_id == id) {
            u->focus_id = 0;
        }
    }
    if (can && u->active_id == id && u->mouse_down && !u->mouse_pressed) {
        int drag_col = (u->mx - (x + 6)) / UI_CHAR_W + u->scroll_x;
        if (drag_col < 0) drag_col = 0;
        if (drag_col > len) drag_col = len;
        u->cursor_pos = drag_col;
    }

    int focused = (u->focus_id == id);
    if (focused) {
        if (u->cursor_pos > len) u->cursor_pos = len;
        if (u->cursor_pos < 0) u->cursor_pos = 0;
        if (u->sel_anchor > len) u->sel_anchor = len;
        if (u->sel_anchor < 0) u->sel_anchor = 0;
        int s0 = (u->sel_anchor < u->cursor_pos) ? u->sel_anchor : u->cursor_pos;
        int s1 = (u->sel_anchor > u->cursor_pos) ? u->sel_anchor : u->cursor_pos;
        if (can && u->key != 0) {
            int k = u->key;
            if (k == '\r' || k == '\n') {
                res = 1;
            } else if (k == 1) {
                u->sel_anchor = 0;
                u->cursor_pos = len;
            } else if (k == 3) {
                if (s1 > s0) minios_clip_set(buf + s0, (uint32_t)(s1 - s0));
                else minios_clip_set(buf, (uint32_t)len);
            } else if (k == '\b' || k == 127) {
                if (s1 > s0) {
                    memmove(buf + s0, buf + s1, (size_t)(len - s1 + 1));
                    len -= (s1 - s0);
                    u->cursor_pos = u->sel_anchor = s0;
                    res = 2;
                } else if (u->cursor_pos > 0) {
                    memmove(buf + u->cursor_pos - 1, buf + u->cursor_pos,
                            (size_t)(len - u->cursor_pos + 1));
                    u->cursor_pos--;
                    u->sel_anchor = u->cursor_pos;
                    len--;
                    res = 2;
                }
            } else if (k == MINIOS_KEY_DEL) {
                if (s1 > s0) {
                    memmove(buf + s0, buf + s1, (size_t)(len - s1 + 1));
                    len -= (s1 - s0);
                    u->cursor_pos = u->sel_anchor = s0;
                    res = 2;
                } else if (u->cursor_pos < len) {
                    memmove(buf + u->cursor_pos, buf + u->cursor_pos + 1,
                            (size_t)(len - u->cursor_pos));
                    len--;
                    res = 2;
                }
            } else if (k == MINIOS_KEY_LEFT) {
                if (s1 > s0) u->cursor_pos = s0;
                else if (u->cursor_pos > 0) u->cursor_pos--;
                u->sel_anchor = u->cursor_pos;
            } else if (k == MINIOS_KEY_RIGHT) {
                if (s1 > s0) u->cursor_pos = s1;
                else if (u->cursor_pos < len) u->cursor_pos++;
                u->sel_anchor = u->cursor_pos;
            } else if (k == MINIOS_KEY_HOME) {
                u->cursor_pos = u->sel_anchor = 0;
            } else if (k == MINIOS_KEY_END) {
                u->cursor_pos = u->sel_anchor = len;
            } else if (k == 22) {
                if (s1 > s0) {
                    memmove(buf + s0, buf + s1, (size_t)(len - s1 + 1));
                    len -= (s1 - s0);
                    u->cursor_pos = u->sel_anchor = s0;
                    res = 2;
                }
                char cbuf[96];
                int cn = minios_clip_get(cbuf, sizeof(cbuf));
                for (int ci = 0; ci < cn && len + 1 < cap; ci++) {
                    char ch = cbuf[ci];
                    if (ch >= 32 && ch < 127) {
                        memmove(buf + u->cursor_pos + 1, buf + u->cursor_pos,
                                (size_t)(len - u->cursor_pos + 1));
                        buf[u->cursor_pos++] = ch;
                        u->sel_anchor = u->cursor_pos;
                        len++;
                        res = 2;
                    }
                }
            } else if (k >= 32 && k < 127) {
                if (s1 > s0) {
                    memmove(buf + s0, buf + s1, (size_t)(len - s1 + 1));
                    len -= (s1 - s0);
                    u->cursor_pos = u->sel_anchor = s0;
                }
                if (len + 1 < cap) {
                    memmove(buf + u->cursor_pos + 1, buf + u->cursor_pos,
                            (size_t)(len - u->cursor_pos + 1));
                    buf[u->cursor_pos] = (char)k;
                    u->cursor_pos++;
                    u->sel_anchor = u->cursor_pos;
                    len++;
                    res = 2;
                }
            }
        }
    }

    /* Draw frame */
    if (g_ui_theme == 3) {
        ui_bevel(x, y, w, h, 1, UI_COL_WHITE);
    } else {
        uint32_t bdr = focused ? ui_accent() : (hov ? ui_sec() : ui_bdr());
        ui_card(x, y, w, h, ui_surf_well(), bdr);
        if (focused)
            minios_canvas_rect(x + 1, y + h - 2, w - 2, 1, ui_accent());
    }

    int vis_chars = (w - 12) / UI_CHAR_W;
    if (vis_chars < 1) vis_chars = 1;
    int sx = 0;
    if (focused) {
        if (u->scroll_x < 0)
            u->scroll_x = 0;
        if (u->cursor_pos < u->scroll_x)
            u->scroll_x = u->cursor_pos;
        if (u->cursor_pos > u->scroll_x + vis_chars)
            u->scroll_x = u->cursor_pos - vis_chars;
        if (u->scroll_x > len - vis_chars)
            u->scroll_x = len - vis_chars;
        if (u->scroll_x < 0)
            u->scroll_x = 0;
        sx = u->scroll_x;
    }

    int ty = y + (h - UI_CHAR_H) / 2;
    if (focused && u->sel_anchor != u->cursor_pos) {
        int s0 = (u->sel_anchor < u->cursor_pos) ? u->sel_anchor : u->cursor_pos;
        int s1 = (u->sel_anchor > u->cursor_pos) ? u->sel_anchor : u->cursor_pos;
        int vs0 = s0 - sx, vs1 = s1 - sx;
        if (vs0 < 0) vs0 = 0;
        if (vs1 > vis_chars) vs1 = vis_chars;
        if (vs1 > vs0)
            minios_canvas_rect(x + 6 + vs0 * UI_CHAR_W, y + 3, (vs1 - vs0) * UI_CHAR_W, h - 6, ui_sel_bg());
    }
    if (len == 0 && !focused && placeholder) {
        ui_text_clip(x + 6, ty, placeholder, w - 12, ui_sec());
    } else if (len > sx) {
        char tmp[96];
        int n = len - sx;
        if (n > vis_chars) n = vis_chars;
        if (n > 95) n = 95;
        memcpy(tmp, buf + sx, (size_t)n);
        tmp[n] = '\0';
        minios_canvas_text(x + 6, ty, tmp, ui_pri());
    }

    if (focused) {
        int cx = x + 6 + (u->cursor_pos - sx) * UI_CHAR_W;
        if (cx >= x + 4 && cx <= x + w - 4)
            minios_canvas_rect(cx, y + 4, 1, h - 8, ui_pri());
    }
    return res;
}

/* ---- Interactive List Row (returns 1=click, 2=double-click, 0=none) ---- */
static inline int ui_list_row(UiCtx *u, int id, int x, int y, int w, int h,
                              const char *left, const char *right, int selected) {
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int res = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            if (u->last_click_id == id && (u->frame_ms - u->last_click_ms) < 400u) {
                res = 2;
                u->last_click_id = 0;
            } else {
                res = 1;
                u->last_click_id = id;
                u->last_click_ms = u->frame_ms;
            }
        }
    }

    if (selected)
        minios_canvas_rect(x, y, w, h, ui_sel_bg());
    else if (hov)
        minios_canvas_rect(x, y, w, h, ui_hov());

    int ty = y + (h - UI_CHAR_H) / 2;
    int rw = 0;
    if (right && right[0]) {
        rw = (int)strlen(right) * UI_CHAR_W + 10;
        minios_canvas_text(x + w - rw + 4, ty, right,
                           selected ? ui_sel_fg() : ui_sec());
    }
    if (left)
        ui_text_clip(x + 8, ty, left, w - rw - 14,
                     selected ? ui_sel_fg() : ui_pri());
    return res;
}

/* ---- Interactive Dropdown (Combo Box) ----
 * Call ui_dropdown() in layout order, then call ui_dropdown_popup() at the end
 * of the frame (before ui_ctx_end_frame) so the menu renders on top.
 */
static inline void ui_dropdown(UiCtx *u, int id, int x, int y, int w, int h,
                               const char *const *items, int count, int *selected) {
    int open = (u->open_popup_id == id);
    int can = (!u->modal_active && (u->open_popup_id == 0 || open));
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            u->open_popup_id = open ? 0 : id;
            u->focus_id = id;
        }
    }

    int btn_w = 18;
    if (g_ui_theme == 3) {
        ui_bevel(x, y, w, h, 1, UI_COL_WHITE);
        ui_bevel(x + w - btn_w - 2, y + 2, btn_w, h - 4, open ? 1 : 0, UI_COL_CL_FACE);
        ui_arrow(x + w - btn_w / 2 - 2, y + h / 2, 1, UI_COL_CL_DARK);
    } else {
        ui_card(x, y, w, h, ui_surf_well(), (open || hov) ? ui_accent() : ui_bdr());
        ui_arrow(x + w - 10, y + h / 2, 1, ui_sec());
    }
    if (items && *selected >= 0 && *selected < count)
        ui_text_clip(x + 6, y + (h - UI_CHAR_H) / 2, items[*selected],
                     w - btn_w - 12, ui_pri());
}

static inline int ui_dropdown_popup(UiCtx *u, int id, int x, int y, int w,
                                    int item_h, const char *const *items,
                                    int count, int *selected) {
    if (u->open_popup_id != id || !items || count <= 0)
        return 0;
    int ph = count * item_h + 4;
    int py = y;
    if (py + ph > u->h - 4 && y - ph > 4)
        py = y - ph;

    if (g_ui_theme == 3) {
        minios_canvas_rect(x, py, w, ph, UI_COL_WHITE);
        minios_canvas_box(x, py, w, ph, UI_COL_CL_DARK);
    } else {
        ui_card(x, py, w, ph, ui_surf_well(), ui_accent());
    }

    int changed = 0;
    int in_popup = ui_hit(u->mx, u->my, x, py, w, ph);
    for (int i = 0; i < count; i++) {
        int iy = py + 2 + i * item_h;
        int ihov = ui_hit(u->mx, u->my, x + 2, iy, w - 4, item_h);
        int isel = (i == *selected);
        if (ihov) {
            minios_canvas_rect(x + 2, iy, w - 4, item_h, ui_sel_bg());
            ui_text_clip(x + 8, iy + (item_h - UI_CHAR_H) / 2, items[i],
                         w - 14, ui_sel_fg());
            if (u->mouse_pressed) {
                if (*selected != i) {
                    *selected = i;
                    changed = 1;
                }
                u->open_popup_id = 0;
            }
        } else {
            if (isel)
                minios_canvas_rect(x + 2, iy, w - 4, item_h, ui_hov());
            ui_text_clip(x + 8, iy + (item_h - UI_CHAR_H) / 2, items[i],
                         w - 14, ui_pri());
        }
    }
    if (u->mouse_pressed && !in_popup && u->hot_id != id)
        u->open_popup_id = 0;
    if (u->key == MINIOS_KEY_ESC)
        u->open_popup_id = 0;
    return changed;
}

/* ---- Modal Confirm / Alert Dialog ----
 * Call at the end of frame when active. Sets u->modal_active = 1.
 * Returns: 1 = OK/Enter, -1 = Cancel/Esc, 0 = still open.
 */
static inline int ui_modal_confirm(UiCtx *u, int id, const char *title,
                                   const char *line1, const char *line2,
                                   const char *ok_label, const char *cancel_label) {
    u->modal_active = 1;
    int mw = 344;
    int mh = (line2 && line2[0]) ? 122 : 106;
    if (mw > u->w - 24) mw = u->w - 24;
    int mx = (u->w - mw) / 2;
    int my = (u->h - mh) / 2;

    /* Drop shadow */
    minios_canvas_rect(mx + 4, my + 4, mw, mh, UI_COL_CL_DARK);

    if (g_ui_theme == 3) {
        ui_bevel(mx, my, mw, mh, 0, UI_COL_CL_FACE);
        minios_canvas_rect(mx + 3, my + 3, mw - 6, 20, UI_COL_CL_NAVY);
        ui_text_clip(mx + 8, my + 9, title ? title : "Dialog", mw - 20, UI_COL_WHITE);
    } else {
        ui_card(mx, my, mw, mh, ui_surf(), ui_accent());
        minios_canvas_rect(mx, my, mw, 3, ui_accent());
        ui_text_clip(mx + 14, my + 10, title ? title : "Dialog", mw - 28, ui_pri());
        ui_divider(mx + 12, my + 25, mw - 24);
    }

    int ty = my + 34;
    if (line1 && line1[0])
        ui_text_clip(mx + 14, ty, line1, mw - 28, ui_pri());
    if (line2 && line2[0])
        ui_text_clip(mx + 14, ty + 16, line2, mw - 28, ui_sec());

    int by = my + mh - 34;
    int res = 0;
    if (cancel_label && cancel_label[0]) {
        if (ui_btn_ex(u, id + 1, mx + mw - 176, by, 78, 24, ok_label ? ok_label : "OK", 1, 1))
            res = 1;
        if (ui_btn_ex(u, id + 2, mx + mw - 90, by, 78, 24, cancel_label, 0, 1))
            res = -1;
    } else {
        if (ui_btn_ex(u, id + 1, mx + mw - 90, by, 78, 24, ok_label ? ok_label : "OK", 1, 1))
            res = 1;
    }
    if (u->key == '\r' || u->key == '\n') res = 1;
    if (u->key == MINIOS_KEY_ESC) res = -1;
    return res;
}


/* ---- Tiny integer formatter (no sprintf needed) ---- */
static inline void ui_fmt_i32(char *out, int v) {
    char tmp[16];
    int n = 0, neg = 0, p = 0;
    if (v < 0) { neg = 1; v = -v; }
    if (v == 0) { out[0] = '0'; out[1] = '\0'; return; }
    while (v > 0 && n < 14) {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    if (neg) out[p++] = '-';
    while (n > 0) out[p++] = tmp[--n];
    out[p] = '\0';
}

/* ---- Interactive Numeric SpinBox (returns 1 when *val changes) ---- */
static inline int ui_spinbox(UiCtx *u, int id, int x, int y, int w, int h,
                             int min_v, int max_v, int step, int *val) {
    if (w < 48 || h < 18 || step <= 0)
        return 0;
    if (*val < min_v) *val = min_v;
    if (*val > max_v) *val = max_v;

    int bw = 18;
    int can = ui_ctx_can_interact(u, 0);
    int dec_x = x + w - bw * 2;
    int inc_x = x + w - bw;
    int hov_dec = can && ui_hit(u->mx, u->my, dec_x, y, bw, h);
    int hov_inc = can && ui_hit(u->mx, u->my, inc_x, y, bw, h);
    int changed = 0;

    int dec_id = 0x40000000 | (id << 1);
    int inc_id = dec_id | 1;

    if (hov_dec) {
        u->hot_id = id;
        if (u->mouse_pressed) u->active_id = dec_id;
    } else if (hov_inc) {
        u->hot_id = id;
        if (u->mouse_pressed) u->active_id = inc_id;
    }

    int prs_dec = (u->active_id == dec_id && hov_dec && u->mouse_down);
    int prs_inc = (u->active_id == inc_id && hov_inc && u->mouse_down);

    if (u->active_id == dec_id && u->mouse_released && hov_dec) {
        int nv = *val - step;
        if (nv < min_v) nv = min_v;
        if (nv != *val) { *val = nv; changed = 1; }
    }
    if (u->active_id == inc_id && u->mouse_released && hov_inc) {
        int nv = *val + step;
        if (nv > max_v) nv = max_v;
        if (nv != *val) { *val = nv; changed = 1; }
    }

    int field_w = w - bw * 2;
    if (g_ui_theme == 3) {
        ui_bevel(x, y, field_w, h, 1, UI_COL_WHITE);
        ui_bevel(dec_x, y, bw, h, prs_dec, hov_dec ? UI_COL_CL_LIGHT : UI_COL_CL_FACE);
        ui_bevel(inc_x, y, bw, h, prs_inc, hov_inc ? UI_COL_CL_LIGHT : UI_COL_CL_FACE);
        minios_canvas_text(dec_x + 5 + (prs_dec ? 1 : 0), y + (h - UI_CHAR_H) / 2 + (prs_dec ? 1 : 0), "-", UI_COL_CL_DARK);
        minios_canvas_text(inc_x + 5 + (prs_inc ? 1 : 0), y + (h - UI_CHAR_H) / 2 + (prs_inc ? 1 : 0), "+", UI_COL_CL_DARK);
    } else {
        ui_card(x, y, w, h, ui_surf_well(), (hov_dec || hov_inc) ? ui_accent() : ui_bdr());
        minios_canvas_rect(dec_x, y + 1, 1, h - 2, ui_div());
        minios_canvas_rect(inc_x, y + 1, 1, h - 2, ui_div());
        if (prs_dec) minios_canvas_rect(dec_x + 1, y + 1, bw - 1, h - 2, ui_sel_bg());
        else if (hov_dec) minios_canvas_rect(dec_x + 1, y + 1, bw - 1, h - 2, ui_hov());
        if (prs_inc) minios_canvas_rect(inc_x + 1, y + 1, bw - 2, h - 2, ui_sel_bg());
        else if (hov_inc) minios_canvas_rect(inc_x + 1, y + 1, bw - 2, h - 2, ui_hov());
        minios_canvas_text(dec_x + 5, y + (h - UI_CHAR_H) / 2, "-", ui_pri());
        minios_canvas_text(inc_x + 5, y + (h - UI_CHAR_H) / 2, "+", ui_pri());
    }

    char nbuf[16];
    ui_fmt_i32(nbuf, *val);
    ui_text_clip(x + 6, y + (h - UI_CHAR_H) / 2, nbuf, field_w - 10, ui_pri());
    return changed;
}

/* ---- Interactive Horizontal Scrollbar (returns 1 when *scroll changes) ---- */
static inline int ui_scrollbar_h(UiCtx *u, int id, int x, int y, int w,
                                 int total, int visible, int *scroll) {
    int h = 16;
    if (w < 48)
        return 0;
    int max_scroll = total - visible;
    if (max_scroll < 0) max_scroll = 0;
    if (*scroll < 0) *scroll = 0;
    if (*scroll > max_scroll) *scroll = max_scroll;

    int btn_w = 16;
    int track_x = x + btn_w;
    int track_w = w - btn_w * 2;
    int thumb_w = track_w;
    if (total > visible && total > 0) {
        thumb_w = (track_w * visible) / total;
        if (thumb_w < 18) thumb_w = 18;
        if (thumb_w > track_w) thumb_w = track_w;
    }
    int thumb_x = track_x;
    if (max_scroll > 0)
        thumb_x = track_x + ((*scroll) * (track_w - thumb_w)) / max_scroll;

    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int changed = 0;
    int lf_pressed = 0, rt_pressed = 0;

    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            if (u->mx < track_x) {
                if (*scroll > 0) { (*scroll)--; changed = 1; }
                lf_pressed = 1;
            } else if (u->mx >= x + w - btn_w) {
                if (*scroll < max_scroll) { (*scroll)++; changed = 1; }
                rt_pressed = 1;
            } else if (u->mx >= thumb_x && u->mx < thumb_x + thumb_w) {
                u->active_id = id;
                u->drag_anchor = u->mx - thumb_x;
            } else if (u->mx < thumb_x) {
                int ns = *scroll - (visible > 1 ? visible - 1 : 1);
                if (ns < 0) ns = 0;
                if (ns != *scroll) { *scroll = ns; changed = 1; }
            } else {
                int ns = *scroll + (visible > 1 ? visible - 1 : 1);
                if (ns > max_scroll) ns = max_scroll;
                if (ns != *scroll) { *scroll = ns; changed = 1; }
            }
        }
    }
    if (u->active_id == id && u->mouse_down && max_scroll > 0 && track_w > thumb_w) {
        int nx = u->mx - u->drag_anchor - track_x;
        int span = track_w - thumb_w;
        if (nx < 0) nx = 0;
        if (nx > span) nx = span;
        int ns = (nx * max_scroll + span / 2) / span;
        if (ns < 0) ns = 0;
        if (ns > max_scroll) ns = max_scroll;
        if (ns != *scroll) {
            *scroll = ns;
            changed = 1;
            thumb_x = track_x + ((*scroll) * span) / max_scroll;
        }
    }

    if (g_ui_theme == 3) {
        minios_canvas_rect(track_x, y, track_w, h, UI_COL_CL_LIGHT);
        ui_bevel(x, y, btn_w, h, lf_pressed, UI_COL_CL_FACE);
        ui_arrow(x + 8, y + 8, 2, UI_COL_CL_DARK);
        ui_bevel(x + w - btn_w, y, btn_w, h, rt_pressed, UI_COL_CL_FACE);
        ui_arrow(x + w - btn_w + 8, y + 8, 3, UI_COL_CL_DARK);
        if (max_scroll > 0)
            ui_bevel(thumb_x, y, thumb_w, h, 0, UI_COL_CL_FACE);
    } else {
        minios_canvas_rect(x, y, w, h, ui_bg());
        minios_canvas_rect(x, y, w, 1, ui_div());
        ui_arrow(x + 8, y + 8, 2, ui_sec());
        ui_arrow(x + w - btn_w + 8, y + 8, 3, ui_sec());
        if (max_scroll > 0) {
            uint32_t tcol = (u->active_id == id || hov) ? ui_accent() : ui_bdr();
            minios_canvas_rect(thumb_x, y + 3, thumb_w, h - 6, tcol);
        }
    }
    return changed;
}

/* ---- Multi-Column Table Header & Interactive Row ---- */
static inline void ui_table_header(int x, int y, int w, int h,
                                   const char *const *cols, const int *col_w,
                                   int ncols) {
    if (g_ui_theme == 3) {
        minios_canvas_rect(x, y, w, h, UI_COL_CL_FACE);
        int cx = x;
        for (int i = 0; i < ncols; i++) {
            int cw = col_w[i];
            if (cx + cw > x + w) cw = x + w - cx;
            if (cw <= 2) break;
            ui_bevel_thin(cx, y, cw, h, 0, UI_COL_CL_FACE);
            ui_text_clip(cx + 6, y + (h - UI_CHAR_H) / 2, cols[i], cw - 10, UI_COL_CL_DARK);
            cx += cw;
        }
        if (cx < x + w)
            ui_bevel_thin(cx, y, x + w - cx, h, 0, UI_COL_CL_FACE);
    } else {
        minios_canvas_rect(x, y, w, h, ui_bg());
        minios_canvas_rect(x, y + h - 1, w, 1, ui_bdr());
        int cx = x;
        for (int i = 0; i < ncols; i++) {
            int cw = col_w[i];
            if (cx + cw > x + w) cw = x + w - cx;
            if (cw <= 2) break;
            ui_text_clip(cx + 6, y + (h - UI_CHAR_H) / 2, cols[i], cw - 10, ui_sec());
            if (i + 1 < ncols)
                minios_canvas_rect(cx + cw - 1, y + 4, 1, h - 8, ui_div());
            cx += cw;
        }
    }
}

static inline int ui_table_row(UiCtx *u, int id, int x, int y, int w, int h,
                               const char *const *cells, const int *col_w,
                               int ncols, int selected) {
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, x, y, w, h);
    int res = 0;
    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) {
            if (u->last_click_id == id && (u->frame_ms - u->last_click_ms) < 400u) {
                res = 2;
                u->last_click_id = 0;
            } else {
                res = 1;
                u->last_click_id = id;
                u->last_click_ms = u->frame_ms;
            }
        }
    }

    if (selected)
        minios_canvas_rect(x, y, w, h, ui_sel_bg());
    else if (hov)
        minios_canvas_rect(x, y, w, h, ui_hov());

    int cx = x;
    int ty = y + (h - UI_CHAR_H) / 2;
    for (int i = 0; i < ncols; i++) {
        int cw = col_w[i];
        if (cx + cw > x + w) cw = x + w - cx;
        if (cw <= 2) break;
        uint32_t fg = selected ? ui_sel_fg() : (i == 0 ? ui_pri() : ui_sec());
        if (cells[i])
            ui_text_clip(cx + 6, ty, cells[i], cw - 10, fg);
        cx += cw;
    }
    return res;
}

/* ---- Draggable Vertical Split-Pane Handle (returns 1 when *split_x moves) ---- */
static inline int ui_splitter_v(UiCtx *u, int id, int y, int h,
                                int min_x, int max_x, int *split_x) {
    int sx = *split_x;
    if (sx < min_x) sx = min_x;
    if (sx > max_x) sx = max_x;
    int can = ui_ctx_can_interact(u, 0);
    int hov = can && ui_hit(u->mx, u->my, sx - 2, y, 6, h);
    int changed = 0;

    if (hov) {
        u->hot_id = id;
        if (u->mouse_pressed) u->active_id = id;
    }
    if (u->active_id == id && u->mouse_down) {
        int nx = u->mx;
        if (nx < min_x) nx = min_x;
        if (nx > max_x) nx = max_x;
        if (nx != *split_x) {
            *split_x = nx;
            sx = nx;
            changed = 1;
        }
    }

    int act = (u->active_id == id);
    if (g_ui_theme == 3) {
        ui_bevel_thin(sx - 1, y, 4, h, act, UI_COL_CL_FACE);
    } else {
        uint32_t col = (act || hov) ? ui_accent() : ui_div();
        minios_canvas_rect(sx, y, (act || hov) ? 2 : 1, h, col);
        /* Center grip dots */
        int gy = y + h / 2 - 6;
        for (int i = 0; i < 3; i++)
            minios_canvas_rect(sx - 1, gy + i * 5, 3, 2, (act || hov) ? ui_accent() : ui_sec());
    }
    return changed;
}

/* ---- Top Menu Bar + Drop-down Menu Popup ----
 * Call ui_menubar() at top of window; pass base_id (uses base_id + 0..count-1).
 * Call ui_menu_popup() at the end of frame for the active menu; returns clicked
 * item index (0..item_count-1) or -1 if none clicked.
 * Items starting with "---" render as horizontal separators.
 * Items containing '\t' (e.g. "Save\tCtrl+S") right-align the shortcut hint.
 */
static inline int ui_menubar(UiCtx *u, int base_id, int x, int y, int w, int h,
                             const char *const *titles, int count, int *out_x) {
    if (g_ui_theme == 3) {
        minios_canvas_rect(x, y, w, h, UI_COL_CL_FACE);
        minios_canvas_rect(x, y + h - 1, w, 1, UI_COL_CL_SHADOW);
    } else {
        minios_canvas_rect(x, y, w, h, ui_surf());
        minios_canvas_rect(x, y + h - 1, w, 1, ui_bdr());
    }

    int any_open = (u->open_popup_id >= base_id && u->open_popup_id < base_id + count);
    int cx = x + 4;
    for (int i = 0; i < count; i++) {
        int id = base_id + i;
        int tw = (int)strlen(titles[i]) * UI_CHAR_W + 16;
        if (out_x) out_x[i] = cx;
        int open = (u->open_popup_id == id);
        int can = (!u->modal_active && (u->open_popup_id == 0 || any_open));
        int hov = can && ui_hit(u->mx, u->my, cx, y + 1, tw, h - 2);
        if (hov) {
            u->hot_id = id;
            if (u->mouse_pressed)
                u->open_popup_id = open ? 0 : id;
            else if (any_open && !open)
                u->open_popup_id = id;
        }
        open = (u->open_popup_id == id);
        if (open) {
            minios_canvas_rect(cx, y + 1, tw, h - 2, ui_sel_bg());
            minios_canvas_text(cx + 8, y + (h - UI_CHAR_H) / 2, titles[i], ui_sel_fg());
        } else if (hov) {
            if (g_ui_theme == 3)
                ui_bevel_thin(cx, y + 1, tw, h - 2, 0, UI_COL_CL_FACE);
            else
                minios_canvas_rect(cx, y + 1, tw, h - 2, ui_hov());
            minios_canvas_text(cx + 8, y + (h - UI_CHAR_H) / 2, titles[i], ui_pri());
        } else {
            minios_canvas_text(cx + 8, y + (h - UI_CHAR_H) / 2, titles[i], ui_pri());
        }
        cx += tw + 2;
    }
    if (u->open_popup_id >= base_id && u->open_popup_id < base_id + count)
        return u->open_popup_id - base_id;
    return -1;
}

static inline int ui_menu_popup(UiCtx *u, int id, int x, int y, int w,
                                const char *const *items, int count) {
    if (u->open_popup_id != id || !items || count <= 0)
        return -1;
    int item_h = 22;
    int sep_h = 7;
    int ph = 6;
    for (int i = 0; i < count; i++)
        ph += (items[i][0] == '-' && items[i][1] == '-' && items[i][2] == '-') ? sep_h : item_h;
    if (x + w > u->w - 4) x = u->w - w - 4;
    if (x < 4) x = 4;
    if (y + ph > u->h - 4) y = u->h - ph - 4;
    if (y < 4) y = 4;

    /* Drop shadow + frame */
    minios_canvas_rect(x + 3, y + 3, w, ph, UI_COL_CL_DARK);
    if (g_ui_theme == 3)
        ui_bevel(x, y, w, ph, 0, UI_COL_CL_FACE);
    else
        ui_card(x, y, w, ph, ui_surf(), ui_bdr());

    int clicked = -1;
    int in_popup = ui_hit(u->mx, u->my, x, y, w, ph);
    int iy = y + 3;
    for (int i = 0; i < count; i++) {
        const char *it = items[i];
        if (it[0] == '-' && it[1] == '-' && it[2] == '-') {
            ui_divider(x + 6, iy + 3, w - 12);
            iy += sep_h;
            continue;
        }
        int disabled = 0;
        int chk = -1;
        if (it[0] == '!' && it[1] == ' ') {
            disabled = 1;
            it += 2;
        }
        if (it[0] == '[' && (it[1] == 'x' || it[1] == 'X' || it[1] == ' ') &&
            it[2] == ']' && it[3] == ' ') {
            chk = (it[1] == 'x' || it[1] == 'X') ? 1 : 0;
            it += 4;
        }
        int ihov = !disabled && ui_hit(u->mx, u->my, x + 3, iy, w - 6, item_h);
        if (ihov) {
            minios_canvas_rect(x + 3, iy, w - 6, item_h, ui_sel_bg());
            if (u->mouse_pressed) {
                clicked = i;
                u->open_popup_id = 0;
            }
        }
        uint32_t lfg = disabled ? ui_sec() : (ihov ? ui_sel_fg() : ui_pri());
        uint32_t rfg = disabled ? ui_sec() : (ihov ? ui_sel_fg() : ui_sec());
        int tx = (chk >= 0) ? (x + 22) : (x + 10);
        if (chk == 1)
            ui_checkmark(x + 8, iy + (item_h - 8) / 2, lfg);
        const char *tab = strchr(it, '\t');
        int ty = iy + (item_h - UI_CHAR_H) / 2;
        if (tab) {
            char lbuf[48];
            int ln = (int)(tab - it);
            if (ln > 47) ln = 47;
            memcpy(lbuf, it, (size_t)ln);
            lbuf[ln] = '\0';
            const char *hint = tab + 1;
            int rw = (int)strlen(hint) * UI_CHAR_W + 8;
            ui_text_clip(tx, ty, lbuf, w - rw - (tx - x) - 6, lfg);
            minios_canvas_text(x + w - rw - 2, ty, hint, rfg);
        } else {
            ui_text_clip(tx, ty, it, w - (tx - x) - 10, lfg);
        }
        iy += item_h;
    }
    if (u->mouse_pressed && !in_popup && u->hot_id != id)
        u->open_popup_id = 0;
    if (u->key == MINIOS_KEY_ESC)
        u->open_popup_id = 0;
    return clicked;
}

/* ---- Modal Text Prompt Dialog (Save As / Rename / New File) ----
 * Returns: 1 = OK/Enter, -1 = Cancel/Esc, 0 = still open.
 */
static inline int ui_modal_prompt(UiCtx *u, int id, const char *title,
                                  const char *prompt, char *buf, int cap,
                                  const char *ok_label, const char *cancel_label) {
    u->modal_active = 1;
    int mw = 340;
    int mh = 128;
    if (mw > u->w - 24) mw = u->w - 24;
    int mx = (u->w - mw) / 2;
    int my = (u->h - mh) / 2;

    minios_canvas_rect(mx + 4, my + 4, mw, mh, UI_COL_CL_DARK);
    if (g_ui_theme == 3) {
        ui_bevel(mx, my, mw, mh, 0, UI_COL_CL_FACE);
        minios_canvas_rect(mx + 3, my + 3, mw - 6, 20, UI_COL_CL_NAVY);
        ui_text_clip(mx + 8, my + 9, title ? title : "Input", mw - 20, UI_COL_WHITE);
    } else {
        ui_card(mx, my, mw, mh, ui_surf(), ui_accent());
        minios_canvas_rect(mx, my, mw, 3, ui_accent());
        ui_text_clip(mx + 14, my + 10, title ? title : "Input", mw - 28, ui_pri());
        ui_divider(mx + 12, my + 25, mw - 24);
    }

    if (prompt && prompt[0])
        ui_text_clip(mx + 14, my + 34, prompt, mw - 28, ui_pri());

    /* Force focus onto prompt textbox while open */
    int tb_id = id + 3;
    if (u->focus_id != tb_id) {
        u->focus_id = tb_id;
        u->cursor_pos = (int)strlen(buf);
        u->sel_anchor = 0;
    }
    /* Temporarily allow textbox to receive input inside modal */
    u->modal_active = 0;
    int tb_res = ui_textbox(u, tb_id, mx + 14, my + 50, mw - 28, 24, buf, cap, "");
    u->modal_active = 1;

    int by = my + mh - 34;
    int res = 0;
    if (ui_btn_ex(u, id + 1, mx + mw - 176, by, 78, 24, ok_label ? ok_label : "OK", 1, 1))
        res = 1;
    if (ui_btn_ex(u, id + 2, mx + mw - 90, by, 78, 24, cancel_label ? cancel_label : "Cancel", 0, 1))
        res = -1;
    if (tb_res == 1) res = 1;
    if (u->key == MINIOS_KEY_ESC) res = -1;
    return res;
}

/* ---- Modal File Open / Save Dialog (C:/ and mounted D:-G: FAT32) ----
 * Usage:
 *   ui_file_dlg_open(&dlg, 0=Open / 1=SaveAs, initial_path_or_null);
 *   int r = ui_file_dlg_draw(&ui, &dlg, 700);
 *   Returns: 1 = confirmed (dlg.out_path set), -1 = cancelled, 0 = still open.
 */
#define UI_FDLG_MAX 48
typedef struct UiFileDlg {
    int save_mode;
    int count;
    int sel;
    int scroll;
    char dir[128];
    char name[128];
    char out_path[256];
    uint8_t drv_ok[4];
    uint8_t kinds[UI_FDLG_MAX];
    char names[UI_FDLG_MAX][128];
} UiFileDlg;

static inline void ui_file_dlg_reload(UiFileDlg *d) {
    struct minios_dirent de;
    d->count = 0;
    d->sel = -1;
    d->scroll = 0;
    for (uint32_t i = 0; i < 128u && d->count < UI_FDLG_MAX; i++) {
        memset(&de, 0, sizeof(de));
        int r = (d->dir[0] == 'C' && d->dir[1] == ':' && d->dir[2] == '/' && d->dir[3] == '\0')
                ? minios_readdir(i, &de)
                : minios_readdir_path(d->dir, i, &de);
        if (r <= 0 || de.name[0] == '\0') break;
        if (strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0) continue;
        int dst = d->count++;
        size_t ln = strlen(de.name);
        if (ln > sizeof(d->names[0]) - 1u) ln = sizeof(d->names[0]) - 1u;
        memcpy(d->names[dst], de.name, ln);
        d->names[dst][ln] = '\0';
        d->kinds[dst] = (uint8_t)de.kind;
    }
    /* Sort directories first */
    for (int i = 0; i < d->count - 1; i++) {
        for (int j = i + 1; j < d->count; j++) {
            int di = (d->kinds[i] == MINIOS_FS_FAT32_DIR);
            int dj = (d->kinds[j] == MINIOS_FS_FAT32_DIR);
            if (dj > di || (dj == di && strcmp(d->names[i], d->names[j]) > 0)) {
                char tmp[128];
                uint8_t tk = d->kinds[i];
                memcpy(tmp, d->names[i], sizeof(tmp));
                memcpy(d->names[i], d->names[j], sizeof(tmp));
                memcpy(d->names[j], tmp, sizeof(tmp));
                d->kinds[i] = d->kinds[j];
                d->kinds[j] = tk;
            }
        }
    }
}

static inline void ui_file_dlg_open(UiFileDlg *d, int save_mode, const char *init_path) {
    memset(d, 0, sizeof(*d));
    d->save_mode = save_mode ? 1 : 0;
    d->sel = -1;
    for (int i = 0; i < 4; i++) {
        struct minios_diskinfo di;
        memset(&di, 0, sizeof(di));
        d->drv_ok[i] = (minios_disk_info_vol((uint32_t)i, &di) == 0 && di.mounted) ? 1u : 0u;
    }
    strcpy(d->dir, d->drv_ok[0] ? "D:/" : "C:/");
    if (init_path && init_path[0]) {
        const char *slash = NULL;
        for (const char *p = init_path; *p; p++) {
            if (*p == '/' || *p == '\\') slash = p;
        }
        if (slash && init_path[1] == ':') {
            size_t dl = (size_t)(slash - init_path) + 1u;
            if (dl < sizeof(d->dir)) {
                memcpy(d->dir, init_path, dl);
                d->dir[dl] = '\0';
                for (size_t k = 0; k < dl; k++) {
                    if (d->dir[k] == '\\') d->dir[k] = '/';
                }
                if (d->dir[0] >= 'a' && d->dir[0] <= 'z') d->dir[0] = (char)(d->dir[0] - 32);
            }
            size_t nl = strlen(slash + 1);
            if (nl >= sizeof(d->name)) nl = sizeof(d->name) - 1u;
            memcpy(d->name, slash + 1, nl);
            d->name[nl] = '\0';
        } else {
            size_t nl = strlen(init_path);
            if (nl >= sizeof(d->name)) nl = sizeof(d->name) - 1u;
            memcpy(d->name, init_path, nl);
            d->name[nl] = '\0';
        }
    }
    ui_file_dlg_reload(d);
}

static inline void ui_file_dlg_build_path(UiFileDlg *d) {
    if (d->name[0] && d->name[1] == ':') {
        size_t n = strlen(d->name);
        if (n >= sizeof(d->out_path)) n = sizeof(d->out_path) - 1u;
        memcpy(d->out_path, d->name, n);
        d->out_path[n] = '\0';
        return;
    }
    size_t dl = strlen(d->dir);
    size_t nl = strlen(d->name);
    if (dl + nl >= sizeof(d->out_path)) nl = sizeof(d->out_path) - dl - 1u;
    memcpy(d->out_path, d->dir, dl);
    memcpy(d->out_path + dl, d->name, nl);
    d->out_path[dl + nl] = '\0';
}

static inline int ui_file_dlg_draw(UiCtx *u, UiFileDlg *d, int id) {
    u->modal_active = 1;
    int mw = 396;
    int mh = 276;
    if (mw > u->w - 16) mw = u->w - 16;
    if (mh > u->h - 16) mh = u->h - 16;
    int mx = (u->w - mw) / 2;
    int my = (u->h - mh) / 2;

    minios_canvas_rect(mx + 4, my + 4, mw, mh, UI_COL_CL_DARK);
    if (g_ui_theme == 3) {
        ui_bevel(mx, my, mw, mh, 0, UI_COL_CL_FACE);
        minios_canvas_rect(mx + 3, my + 3, mw - 6, 20, UI_COL_CL_NAVY);
        ui_text_clip(mx + 9, my + 6, d->save_mode ? "Save File As" : "Open File", mw - 18, UI_COL_WHITE);
    } else {
        ui_card(mx, my, mw, mh, ui_surf(), ui_accent());
        minios_canvas_rect(mx + 1, my + 1, mw - 2, 24, ui_bg());
        ui_text_clip(mx + 12, my + 7, d->save_mode ? "Save File As" : "Open File", mw - 24, ui_pri());
        ui_divider(mx + 10, my + 25, mw - 20);
    }

    /* Drive bar + Up button */
    int dx = mx + 12;
    int dy = my + 32;
    int is_c = (d->dir[0] == 'C');
    if (ui_btn_ex(u, id + 10, dx, dy, 30, 22, "C:", is_c, 1)) {
        strcpy(d->dir, "C:/");
        ui_file_dlg_reload(d);
    }
    dx += 34;
    for (int i = 0; i < 4; i++) {
        if (!d->drv_ok[i]) continue;
        char lbl[3];
        lbl[0] = (char)('D' + i); lbl[1] = ':'; lbl[2] = '\0';
        int active = (d->dir[0] == lbl[0]);
        if (ui_btn_ex(u, id + 11 + i, dx, dy, 30, 22, lbl, active, 1)) {
            d->dir[0] = lbl[0]; d->dir[1] = ':'; d->dir[2] = '/'; d->dir[3] = '\0';
            ui_file_dlg_reload(d);
        }
        dx += 34;
    }
    if (ui_btn_ex(u, id + 15, mx + mw - 54, dy, 42, 22, "Up", 0, 1)) {
        size_t len = strlen(d->dir);
        if (len > 3u) {
            if (d->dir[len - 1u] == '/') len--;
            while (len > 3u && d->dir[len - 1u] != '/') len--;
            d->dir[len] = '\0';
            ui_file_dlg_reload(d);
        }
    }
    ui_text_clip(dx + 4, dy + 5, d->dir, mx + mw - 60 - dx, ui_sec());

    /* File list area */
    int lx = mx + 12, ly = my + 60, lw = mw - 24, lh = mh - 134;
    int row_h = 18;
    int vis = lh / row_h;
    if (vis < 1) vis = 1;
    ui_card(lx, ly, lw, lh, ui_bg(), ui_bdr());

    if (u->wheel_dy != 0 && ui_hit(u->mx, u->my, lx, ly, lw, lh)) {
        d->scroll -= u->wheel_dy * 2;
        if (d->scroll < 0) d->scroll = 0;
        if (d->scroll > d->count - vis) d->scroll = d->count - vis;
        if (d->scroll < 0) d->scroll = 0;
    }

    int confirm = 0;
    int picked_row = 0;
    for (int r = 0; r < vis; r++) {
        int idx = d->scroll + r;
        if (idx >= d->count) break;
        int ry = ly + 2 + r * row_h;
        int hov = ui_hit(u->mx, u->my, lx + 2, ry, lw - 4, row_h);
        int is_dir = (d->kinds[idx] == MINIOS_FS_FAT32_DIR);
        if (d->sel == idx) {
            minios_canvas_rect(lx + 2, ry, lw - 4, row_h, ui_sel_bg());
        } else if (hov) {
            minios_canvas_rect(lx + 2, ry, lw - 4, row_h, ui_hov());
        }
        uint32_t fg = (d->sel == idx) ? ui_sel_fg() : (is_dir ? ui_accent() : ui_pri());
        char row_txt[140];
        size_t rn = strlen(d->names[idx]);
        if (rn > 127u) rn = 127u;
        if (is_dir) {
            memcpy(row_txt, "[DIR] ", 6u);
            memcpy(row_txt + 6u, d->names[idx], rn);
            row_txt[6u + rn] = '\0';
        } else {
            memcpy(row_txt, d->names[idx], rn);
            row_txt[rn] = '\0';
        }
        ui_text_clip(lx + 8, ry + 3, row_txt, lw - 16, fg);
        if (hov && u->mouse_pressed) {
            if (is_dir) {
                size_t dl = strlen(d->dir);
                size_t nl = strlen(d->names[idx]);
                if (dl + nl + 2u < sizeof(d->dir)) {
                    memcpy(d->dir + dl, d->names[idx], nl);
                    d->dir[dl + nl] = '/';
                    d->dir[dl + nl + 1u] = '\0';
                    ui_file_dlg_reload(d);
                }
                break;
            } else {
                int same = (d->sel == idx);
                d->sel = idx;
                size_t nl = strlen(d->names[idx]);
                if (nl >= sizeof(d->name)) nl = sizeof(d->name) - 1u;
                memcpy(d->name, d->names[idx], nl);
                d->name[nl] = '\0';
                u->cursor_pos = (int)strlen(d->name);
                u->sel_anchor = u->cursor_pos;
                u->scroll_x = 0;
                picked_row = 1;
                if (same && !d->save_mode) confirm = 1;
            }
        }
    }
    if (d->count == 0)
        ui_text_clip(lx + 10, ly + 8, "(empty directory)", lw - 20, ui_sec());

    /* Filename textbox */
    int tby = my + mh - 66;
    int tb_id = id + 3;
    if (u->focus_id != tb_id) {
        u->focus_id = tb_id;
        u->cursor_pos = (int)strlen(d->name);
        u->sel_anchor = picked_row ? u->cursor_pos : 0;
    }
    u->modal_active = 0;
    int tb_res = ui_textbox(u, tb_id, mx + 12, tby, mw - 24, 24, d->name, (int)sizeof(d->name), "Filename...");
    if (picked_row) {
        u->focus_id = tb_id;
        u->cursor_pos = (int)strlen(d->name);
        u->sel_anchor = u->cursor_pos;
    }
    u->modal_active = 1;

    int by = my + mh - 34;
    int res = 0;
    if (ui_btn_ex(u, id + 1, mx + mw - 176, by, 78, 24, d->save_mode ? "Save" : "Open", 1, 1))
        confirm = 1;
    if (ui_btn_ex(u, id + 2, mx + mw - 90, by, 78, 24, "Cancel", 0, 1))
        res = -1;
    if (tb_res == 1 || confirm) {
        if (d->name[0]) {
            ui_file_dlg_build_path(d);
            res = 1;
        }
    }
    if (u->key == MINIOS_KEY_ESC) res = -1;
    return res;
}

#endif /* MINIOS_SDK_UI_KIT_H */
