/* MiniOS UI Runtime v2.1 layout engine (sdk/include/ui_layout.h)
 * 100% original MIT code. Header-only, integer-only, MiniCC --slim -O1 safe.
 *
 * This file deliberately has no font/CJK dependency.  It provides:
 *   - UiRect / UiSize / UiItem
 *   - Row / Column with fixed, percent, flex and content sizes
 *   - cross-axis START/CENTER/END/STRETCH
 *   - main-axis START/CENTER/END/SPACE_BETWEEN/SPACE_AROUND
 *   - Grid with per-column/per-row tracks
 *   - 8x8 ASCII measurement helpers (replaced by ui_font in Phase F)
 *
 * A container is measured in two simple steps:
 *   1. build a UiItem[] (main/cross sizes);
 *   2. call ui_layout_row/col/grid and use the returned UiRect[].
 *
 * `overflow` is set when min/max/clamp had to truncate an item; callers should
 * show a scrollbar/wrap instead of silently losing controls.
 */
#ifndef MINIOS_SDK_UI_LAYOUT_H
#define MINIOS_SDK_UI_LAYOUT_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UiRect { int x, y, w, h; } UiRect;

enum {
    UI_ROW = 0,
    UI_COL = 1
};

enum {
    UI_ALIGN_START = 0,
    UI_ALIGN_CENTER,
    UI_ALIGN_END,
    UI_ALIGN_STRETCH
};

enum {
    UI_JUSTIFY_START = 0,
    UI_JUSTIFY_CENTER,
    UI_JUSTIFY_END,
    UI_JUSTIFY_SPACE_BETWEEN,
    UI_JUSTIFY_SPACE_AROUND
};

enum {
    UI_SIZE_FIXED = 0,
    UI_SIZE_PCT,     /* value = percent * 100, 5000 = 50% */
    UI_SIZE_FLEX,    /* value = weight */
    UI_SIZE_CONTENT  /* value = caller-measured pixels */
};

typedef struct UiSize {
    uint8_t kind;
    int16_t value;
    int16_t min_px;  /* 0 = no bound */
    int16_t max_px;  /* 0 = no bound */
} UiSize;

typedef struct UiItem {
    UiSize main;   /* main-axis size */
    UiSize cross;  /* cross-axis size; FLEX means stretch */
} UiItem;

static inline UiSize ui_fixed(int px) {
    UiSize s = { UI_SIZE_FIXED, (int16_t)px, 0, 0 };
    return s;
}
static inline UiSize ui_pct(int pct100) {
    UiSize s = { UI_SIZE_PCT, (int16_t)pct100, 0, 0 };
    return s;
}
static inline UiSize ui_flex(int weight) {
    UiSize s = { UI_SIZE_FLEX, (int16_t)weight, 0, 0 };
    return s;
}
static inline UiSize ui_content(int px) {
    UiSize s = { UI_SIZE_CONTENT, (int16_t)px, 0, 0 };
    return s;
}
static inline UiSize ui_size_bound(UiSize s, int min_px, int max_px) {
    s.min_px = (int16_t)min_px;
    s.max_px = (int16_t)max_px;
    return s;
}
static inline UiItem ui_item(UiSize main, UiSize cross) {
    UiItem it;
    it.main = main;
    it.cross = cross;
    return it;
}

static inline int ui_rect_contains(UiRect r, int x, int y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* 8x8 ASCII metrics; Phase F replaces these with the font metrics provider. */
#define UI_LAYOUT_CHAR_W 8
#define UI_LAYOUT_CHAR_H 8

static inline int ui_text_measure8(const char *s, int len, int max_w,
                                   int *out_w, int *out_h, int *out_lines) {
    if (!s)
        len = 0;
    if (len < 0)
        len = 0;
    int cols = (max_w > 0) ? (max_w / UI_LAYOUT_CHAR_W) : 0x7FFFFFFF;
    if (cols < 1)
        cols = 1;
    int line = 0, lines = 1, widest = 0;
    for (int i = 0; i < len; i++) {
        char c = s[i];
        if (c == '\n') {
            if (line > widest) widest = line;
            line = 0;
            lines++;
            continue;
        }
        if (c == '\r')
            continue;
        if (line >= cols) {
            if (line > widest) widest = line;
            line = 0;
            lines++;
        }
        line++;
    }
    if (line > widest) widest = line;
    if (out_w) *out_w = widest * UI_LAYOUT_CHAR_W;
    if (out_h) *out_h = lines * UI_LAYOUT_CHAR_H;
    if (out_lines) *out_lines = lines;
    return widest * UI_LAYOUT_CHAR_W;
}

static inline int ui_text_width8(const char *s) {
    int w = 0, h = 0, lines = 0;
    int len = s ? (int)strlen(s) : 0;
    ui_text_measure8(s, len, -1, &w, &h, &lines);
    return w;
}

static inline void ui_btn_measure8(const char *label, int *w, int *h) {
    int tw = label ? (int)strlen(label) * UI_LAYOUT_CHAR_W : 0;
    if (w) *w = tw + 16;
    if (h) *h = UI_LAYOUT_CHAR_H + 10;
}

/* Internal: resolve a non-flex base size in pixels. */
static inline int ui_size_base(int usable, UiSize s) {
    int v = 0;
    if (s.kind == UI_SIZE_FIXED || s.kind == UI_SIZE_CONTENT)
        v = s.value;
    else if (s.kind == UI_SIZE_PCT)
        v = (int)(((long)usable * (long)s.value) / 10000L);
    if (v < s.min_px && s.min_px > 0)
        v = s.min_px;
    if (s.max_px > 0 && v > s.max_px)
        v = s.max_px;
    if (v < 0)
        v = 0;
    return v;
}

static inline int ui_size_weight(UiSize s) {
    if (s.kind != UI_SIZE_FLEX || s.value <= 0)
        return 0;
    return s.value;
}

/* Distribute one axis.  `vertical` selects row/column.  Output rectangles are
 * absolute; the unused axis is filled according to `align`. */
static inline void ui_layout_axis(const UiRect *frame, const UiItem *items,
                                  int n, int vertical, int gap, int pad,
                                  int align, int justify, UiRect *out,
                                  int *overflow) {
    if (!frame || !items || n <= 0 || !out)
        return;
    if (gap < 0) gap = 0;
    if (pad < 0) pad = 0;
    int main_total = vertical ? frame->h : frame->w;
    int cross_total = vertical ? frame->w : frame->h;
    int usable = main_total - pad * 2;
    int cross_usable = cross_total - pad * 2;
    if (usable < 0) usable = 0;
    if (cross_usable < 0) cross_usable = 0;
    if (overflow) *overflow = 0;

    int sizes[32];
    int total_weight = 0;
    int fixed_sum = 0;
    if (n > 32)
        n = 32;
    for (int i = 0; i < n; i++) {
        int w = ui_size_weight(items[i].main);
        total_weight += w;
        if (w == 0) {
            sizes[i] = ui_size_base(usable, items[i].main);
            fixed_sum += sizes[i];
        } else {
            sizes[i] = 0;
        }
    }
    int gaps = (n > 1) ? gap * (n - 1) : 0;
    int remaining = usable - fixed_sum - gaps;
    if (remaining < 0)
        remaining = 0;

    if (total_weight > 0) {
        int used = 0;
        int last = -1;
        for (int i = 0; i < n; i++) {
            int w = ui_size_weight(items[i].main);
            if (w <= 0)
                continue;
            int share = (int)(((long)remaining * (long)w) / (long)total_weight);
            if (share < items[i].main.min_px && items[i].main.min_px > 0)
                share = items[i].main.min_px;
            if (items[i].main.max_px > 0 && share > items[i].main.max_px)
                share = items[i].main.max_px;
            sizes[i] = share;
            used += share;
            last = i;
        }
        /* Give the rounding remainder to the last flex item. */
        if (last >= 0 && used < remaining) {
            int extra = remaining - used;
            if (items[last].main.max_px > 0 &&
                sizes[last] + extra > items[last].main.max_px)
                extra = items[last].main.max_px - sizes[last];
            if (extra > 0)
                sizes[last] += extra;
        }
    }

    int used_main = gaps;
    for (int i = 0; i < n; i++)
        used_main += sizes[i];
    if (used_main > usable && overflow)
        *overflow = 1;

    int leftover = usable - used_main;
    int extra_gap = 0;
    int start = 0;
    if (leftover > 0) {
        if (justify == UI_JUSTIFY_CENTER) {
            start = leftover / 2;
        } else if (justify == UI_JUSTIFY_END) {
            start = leftover;
        } else if (justify == UI_JUSTIFY_SPACE_BETWEEN && n > 1) {
            extra_gap = leftover / (n - 1);
        } else if (justify == UI_JUSTIFY_SPACE_AROUND) {
            int unit = leftover / n;
            start = unit / 2;
            extra_gap = unit;
        }
    }

    int cursor = (vertical ? frame->y : frame->x) + pad + start;
    for (int i = 0; i < n; i++) {
        int cross_size = cross_usable;
        if (items[i].cross.kind != UI_SIZE_FLEX) {
            int c = ui_size_base(cross_usable, items[i].cross);
            if (c < cross_usable)
                cross_size = c;
        }
        int cross_pos = (vertical ? frame->x : frame->y) + pad;
        if (align == UI_ALIGN_CENTER)
            cross_pos += (cross_usable - cross_size) / 2;
        else if (align == UI_ALIGN_END)
            cross_pos += cross_usable - cross_size;
        else if (align == UI_ALIGN_STRETCH)
            cross_size = cross_usable;

        if (vertical) {
            out[i].x = cross_pos;
            out[i].y = cursor;
            out[i].w = cross_size;
            out[i].h = sizes[i];
        } else {
            out[i].x = cursor;
            out[i].y = cross_pos;
            out[i].w = sizes[i];
            out[i].h = cross_size;
        }
        cursor += sizes[i] + gap + extra_gap;
    }
}

static inline void ui_layout_row(const UiRect *frame, const UiItem *items,
                                 int n, int gap, int pad, int align, int justify,
                                 UiRect *out, int *overflow) {
    ui_layout_axis(frame, items, n, 0, gap, pad, align, justify, out, overflow);
}

static inline void ui_layout_col(const UiRect *frame, const UiItem *items,
                                 int n, int gap, int pad, int align, int justify,
                                 UiRect *out, int *overflow) {
    ui_layout_axis(frame, items, n, 1, gap, pad, align, justify, out, overflow);
}

/* Grid: columns/rows are main-axis tracks; each cell uses the column width and
 * row height.  `out` must hold ncols*nrows rectangles (row-major). */
static inline void ui_layout_grid(const UiRect *frame,
                                  const UiSize *cols, int ncols,
                                  const UiSize *rows, int nrows,
                                  int gap_x, int gap_y, int pad,
                                  UiRect *out, int *overflow) {
    if (!frame || !cols || !rows || ncols <= 0 || nrows <= 0 || !out)
        return;
    if (ncols > 16) ncols = 16;
    if (nrows > 16) nrows = 16;
    UiItem col_items[16];
    UiItem row_items[16];
    UiRect col_rects[16];
    UiRect row_rects[16];
    for (int i = 0; i < ncols; i++) {
        col_items[i].main = cols[i];
        col_items[i].cross = ui_flex(1);
    }
    for (int i = 0; i < nrows; i++) {
        row_items[i].main = rows[i];
        row_items[i].cross = ui_flex(1);
    }
    UiRect col_frame = { frame->x, frame->y, frame->w, 0 };
    UiRect row_frame = { frame->x, frame->y, 0, frame->h };
    int of1 = 0, of2 = 0;
    ui_layout_row(&col_frame, col_items, ncols, gap_x, pad,
                  UI_ALIGN_STRETCH, UI_JUSTIFY_START, col_rects, &of1);
    ui_layout_col(&row_frame, row_items, nrows, gap_y, pad,
                  UI_ALIGN_STRETCH, UI_JUSTIFY_START, row_rects, &of2);
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; c < ncols; c++) {
            UiRect cell;
            cell.x = col_rects[c].x;
            cell.y = row_rects[r].y;
            cell.w = col_rects[c].w;
            cell.h = row_rects[r].h;
            out[r * ncols + c] = cell;
        }
    }
    if (overflow)
        *overflow = (of1 || of2);
}

#ifdef __cplusplus
}
#endif

#endif /* MINIOS_SDK_UI_LAYOUT_H */
