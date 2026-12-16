/* MiniOS UI Runtime v2.1 compound widgets (sdk/include/ui_widgets_extra.h)
 * Header-only, integer-only, MiniCC --slim -O1 safe.
 *
 * TreeView / Toast / PropertyGrid.  These are deliberately small and
 * font-independent: they use the existing 8x8 ui_kit primitives.
 */
#ifndef MINIOS_SDK_UI_WIDGETS_EXTRA_H
#define MINIOS_SDK_UI_WIDGETS_EXTRA_H

#include <minios.h>
#include <ui_layout.h>
#include <ui_kit.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- TreeView ---- */
#define UI_TREE_MAX 64
#define UI_TREE_EXPANDED 1u
#define UI_TREE_HAS_CHILDREN 2u

typedef struct UiTreeNode {
    const char *label;
    uint32_t id;
    uint16_t depth;
    uint8_t flags;
    struct UiTreeNode *parent;
    struct UiTreeNode *first;
    struct UiTreeNode *next;
    void *user;
} UiTreeNode;

typedef struct UiTreeView {
    UiTreeNode *root;
    UiTreeNode *flat[UI_TREE_MAX];
    int count;
    int sel;
    int scroll;
    int row_h;
    int indent;
} UiTreeView;

static inline void ui_tree_init(UiTreeView *tv, UiTreeNode *root, int row_h) {
    memset(tv, 0, sizeof(*tv));
    tv->root = root;
    tv->row_h = row_h > 0 ? row_h : 18;
    tv->indent = 14;
    tv->sel = 0;
}

static inline void ui_tree_flatten_node(UiTreeView *tv, UiTreeNode *n) {
    while (n && tv->count < UI_TREE_MAX) {
        tv->flat[tv->count++] = n;
        if ((n->flags & UI_TREE_EXPANDED) && n->first)
            ui_tree_flatten_node(tv, n->first);
        n = n->next;
    }
}

static inline void ui_tree_refresh(UiTreeView *tv) {
    tv->count = 0;
    if (tv->root)
        ui_tree_flatten_node(tv, tv->root);
    if (tv->sel >= tv->count)
        tv->sel = tv->count > 0 ? tv->count - 1 : 0;
}

static inline void ui_tree_draw(UiTreeView *tv, UiCtx *u, UiRect r) {
    if (!tv || !u)
        return;
    ui_tree_refresh(tv);
    ui_well(r.x, r.y, r.w, r.h);
    int rows = (r.h - 4) / tv->row_h;
    if (rows < 1) rows = 1;
    if (tv->sel < tv->scroll)
        tv->scroll = tv->sel;
    if (tv->sel >= tv->scroll + rows)
        tv->scroll = tv->sel - rows + 1;
    if (tv->scroll < 0) tv->scroll = 0;

    if (u->wheel_dy && ui_hit(u->mx, u->my, r.x, r.y, r.w, r.h)) {
        tv->scroll -= u->wheel_dy * 2;
        if (tv->scroll < 0) tv->scroll = 0;
        if (tv->scroll > tv->count - rows) tv->scroll = tv->count - rows;
        if (tv->scroll < 0) tv->scroll = 0;
    }

    for (int i = 0; i < rows; i++) {
        int idx = tv->scroll + i;
        if (idx >= tv->count) break;
        UiTreeNode *n = tv->flat[idx];
        int y = r.y + 2 + i * tv->row_h;
        int hov = ui_hit(u->mx, u->my, r.x + 2, y, r.w - 4, tv->row_h);
        if (idx == tv->sel)
            minios_canvas_rect(r.x + 2, y, r.w - 4, tv->row_h, ui_sel_bg());
        else if (hov)
            minios_canvas_rect(r.x + 2, y, r.w - 4, tv->row_h, ui_hov());
        int x = r.x + 6 + (int)n->depth * tv->indent;
        int has = (n->flags & UI_TREE_HAS_CHILDREN) || n->first;
        if (has)
            ui_arrow(x + 3, y + tv->row_h / 2, (n->flags & UI_TREE_EXPANDED) ? 1 : 3,
                     idx == tv->sel ? ui_sel_fg() : ui_sec());
        x += 12;
        ui_text_clip(x, y + (tv->row_h - UI_CHAR_H) / 2, n->label ? n->label : "",
                     r.x + r.w - x - 4,
                     idx == tv->sel ? ui_sel_fg() : ui_pri());
        if (hov && u->mouse_pressed) {
            tv->sel = idx;
            if (has && ui_hit(u->mx, u->my, r.x + 2 + (int)n->depth * tv->indent,
                              y, 16, tv->row_h)) {
                if (n->flags & UI_TREE_EXPANDED)
                    n->flags &= (uint8_t)~UI_TREE_EXPANDED;
                else
                    n->flags |= UI_TREE_EXPANDED;
            }
        }
    }
    if (tv->count == 0)
        ui_text_clip(r.x + 8, r.y + 6, "(empty)", r.w - 16, ui_sec());
    if (tv->count > rows) {
        int bar_h = r.h * rows / tv->count;
        if (bar_h < 12) bar_h = 12;
        int bar_y = r.y + (r.h - bar_h) * tv->scroll /
                    (tv->count - rows > 0 ? tv->count - rows : 1);
        minios_canvas_rect(r.x + r.w - 5, bar_y, 3, bar_h, ui_sec());
    }
}

static inline int ui_tree_key(UiTreeView *tv, int key) {
    if (!tv || tv->count <= 0)
        return 0;
    int old = tv->sel;
    if (key == MINIOS_KEY_UP)
        tv->sel--;
    else if (key == MINIOS_KEY_DOWN)
        tv->sel++;
    else if (key == MINIOS_KEY_LEFT) {
        UiTreeNode *n = tv->flat[tv->sel];
        if (n && (n->flags & UI_TREE_EXPANDED))
            n->flags &= (uint8_t)~UI_TREE_EXPANDED;
        else if (n && n->parent) {
            for (int i = 0; i < tv->count; i++)
                if (tv->flat[i] == n->parent) { tv->sel = i; break; }
        }
    } else if (key == MINIOS_KEY_RIGHT) {
        UiTreeNode *n = tv->flat[tv->sel];
        if (n && (n->first))
            n->flags |= UI_TREE_EXPANDED;
    } else {
        return 0;
    }
    if (tv->sel < 0) tv->sel = 0;
    if (tv->sel >= tv->count) tv->sel = tv->count - 1;
    return tv->sel != old;
}

/* ---- Toast (per-window overlay; compositor-top overlay is Phase F) ---- */
#define UI_TOAST_MAX 3
typedef struct UiToast {
    char text[96];
    uint8_t kind;      /* 0=info 1=ok 2=warn 3=error */
    uint32_t expire;
    uint8_t used;
} UiToast;

typedef struct UiToasts {
    UiToast items[UI_TOAST_MAX];
} UiToasts;

static inline void ui_toasts_init(UiToasts *ts) {
    if (ts) memset(ts, 0, sizeof(*ts));
}

static inline void ui_toast_push(UiToasts *ts, const char *text, int kind,
                                 uint32_t ttl_ms) {
    if (!ts || !text)
        return;
    int slot = -1;
    for (int i = 0; i < UI_TOAST_MAX; i++)
        if (!ts->items[i].used) { slot = i; break; }
    if (slot < 0) slot = 0;
    UiToast *t = &ts->items[slot];
    memset(t, 0, sizeof(*t));
    int n = (int)strlen(text);
    if (n >= (int)sizeof(t->text)) n = (int)sizeof(t->text) - 1;
    memcpy(t->text, text, (size_t)n);
    t->text[n] = 0;
    t->kind = (uint8_t)kind;
    t->expire = minios_ticks_ms() + (ttl_ms ? ttl_ms : 2500u);
    t->used = 1;
}

static inline void ui_toast_draw(UiCtx *u, UiToasts *ts) {
    if (!u || !ts)
        return;
    uint32_t now = minios_ticks_ms();
    int y = 8;
    for (int i = 0; i < UI_TOAST_MAX; i++) {
        UiToast *t = &ts->items[i];
        if (!t->used) continue;
        if ((int32_t)(now - t->expire) >= 0) { t->used = 0; continue; }
        uint32_t fg = t->kind == 3 ? UI_COL_ERR :
                      (t->kind == 2 ? UI_COL_WARN :
                       (t->kind == 1 ? UI_COL_OK : ui_pri()));
        int w = 220;
        int x = u->w - w - 8;
        if (x < 4) x = 4;
        ui_card(x + 2, y + 2, w, 26, UI_COL_CL_DARK, UI_COL_CL_DARK);
        ui_card(x, y, w, 26, ui_surf(), ui_bdr());
        minios_canvas_rect(x, y, 4, 26, fg);
        ui_text_clip(x + 10, y + 9, t->text, w - 16, fg);
        y += 30;
    }
}

/* ---- PropertyGrid ---- */
typedef struct UiProp {
    const char *label;
    char value[64];
    int editable;
} UiProp;

static inline int ui_property_grid(UiCtx *u, int id, UiRect r, UiProp *props,
                                   int n, int *sel) {
    if (!u || !props || n <= 0)
        return 0;
    int row_h = 22;
    int changed = 0;
    ui_well(r.x, r.y, r.w, r.h);
    int rows = (r.h - 4) / row_h;
    if (rows > n) rows = n;
    for (int i = 0; i < rows; i++) {
        int y = r.y + 2 + i * row_h;
        int hov = ui_hit(u->mx, u->my, r.x + 2, y, r.w - 4, row_h);
        int is_sel = (sel && *sel == i);
        if (is_sel)
            minios_canvas_rect(r.x + 2, y, r.w - 4, row_h, ui_hov());
        else if (hov)
            minios_canvas_rect(r.x + 2, y, r.w - 4, row_h, ui_hov());
        int lw = r.w * 40 / 100;
        ui_text_clip(r.x + 8, y + (row_h - UI_CHAR_H) / 2,
                     props[i].label ? props[i].label : "", lw - 10, ui_sec());
        int vx = r.x + lw + 6;
        int vw = r.x + r.w - vx - 6;
        if (is_sel && props[i].editable) {
            int res = ui_textbox(u, id + 1 + i, vx, y + 1, vw, row_h - 2,
                                 props[i].value, (int)sizeof(props[i].value), "");
            if (res == 2) changed = 1;
        } else {
            ui_text_clip(vx, y + (row_h - UI_CHAR_H) / 2, props[i].value, vw,
                         is_sel ? ui_pri() : ui_sec());
        }
        if (hov && u->mouse_pressed && sel) *sel = i;
    }
    return changed;
}

#ifdef __cplusplus
}
#endif

#endif /* MINIOS_SDK_UI_WIDGETS_EXTRA_H */
