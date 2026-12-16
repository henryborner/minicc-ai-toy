/* MiniOS UI Runtime v2.1 FileDialog v2 (sdk/include/ui_file_dialog.h)
 * 100% original MIT code. Header-only, MiniCC --slim -O1 safe.
 *
 * A file dialog is a real modal UiWindow, not an overlay inside the owner.
 * Directory enumeration is incremental: ui_file_dialog_frame() reads a small
 * budget of entries per frame, so a large FAT32 directory does not freeze the
 * UI.  The owner app polls ui_file_dialog_result() and destroys the dialog.
 */
#ifndef MINIOS_SDK_UI_FILE_DIALOG_H
#define MINIOS_SDK_UI_FILE_DIALOG_H

#include <minios.h>
#include <ui_app.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_FDLG2_MAX 64

typedef struct UiFileDialog {
    int mode;                 /* 0 = open, 1 = save */
    int compact;
    char cwd[256];
    char name[128];
    char out_path[256];
    struct UiFileEntry {
        char name[128];
        uint32_t kind;
        uint32_t size;
    } entries[UI_FDLG2_MAX];
    int count, sel, scroll;
    int loading;
    uint32_t scan_index;
    int truncated;
    int done, result;
    UiWindow *win;
    UiApp *app;
} UiFileDialog;

static inline int ui_fdlg2_is_dir(const struct UiFileEntry *e) {
    return e->kind == MINIOS_FS_FAT32_DIR;
}

static inline void ui_fdlg2_set_cwd(UiFileDialog *d, const char *path) {
    if (!d || !path)
        return;
    int n = (int)strlen(path);
    if (n >= (int)sizeof(d->cwd))
        n = (int)sizeof(d->cwd) - 1;
    memcpy(d->cwd, path, (size_t)n);
    d->cwd[n] = 0;
    for (int i = 0; i < n; i++)
        if (d->cwd[i] == '\\')
            d->cwd[i] = '/';
    if (d->cwd[0] >= 'a' && d->cwd[0] <= 'z')
        d->cwd[0] = (char)(d->cwd[0] - 32);
}

static inline void ui_fdlg2_rescan(UiFileDialog *d) {
    if (!d)
        return;
    d->count = 0;
    d->sel = -1;
    d->scroll = 0;
    d->loading = 1;
    d->truncated = 0;
    d->scan_index = 0;
}

static inline void ui_fdlg2_sort(UiFileDialog *d) {
    for (int i = 0; i < d->count - 1; i++) {
        for (int j = i + 1; j < d->count; j++) {
            int di = ui_fdlg2_is_dir(&d->entries[i]);
            int dj = ui_fdlg2_is_dir(&d->entries[j]);
            if (dj > di || (dj == di &&
                            strcmp(d->entries[i].name, d->entries[j].name) > 0)) {
                struct UiFileEntry tmp = d->entries[i];
                d->entries[i] = d->entries[j];
                d->entries[j] = tmp;
            }
        }
    }
}

static inline int ui_fdlg2_scan(UiFileDialog *d, int budget) {
    if (!d || !d->loading)
        return 0;
    int did = 0;
    while (budget-- > 0) {
        struct minios_dirent de;
        memset(&de, 0, sizeof(de));
        int r;
        if (d->cwd[0] == 'C' && d->cwd[1] == ':' && d->cwd[2] == '/' &&
            d->cwd[3] == 0)
            r = minios_readdir(d->scan_index, &de);
        else
            r = minios_readdir_path(d->cwd, d->scan_index, &de);
        if (r <= 0 || de.name[0] == 0) {
            d->loading = 0;
            ui_fdlg2_sort(d);
            break;
        }
        d->scan_index++;
        did = 1;
        if (strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
            continue;
        if (d->count >= UI_FDLG2_MAX) {
            d->truncated = 1;
            d->loading = 0;
            ui_fdlg2_sort(d);
            break;
        }
        struct UiFileEntry *e = &d->entries[d->count++];
        int n = (int)strlen(de.name);
        if (n >= (int)sizeof(e->name))
            n = (int)sizeof(e->name) - 1;
        memcpy(e->name, de.name, (size_t)n);
        e->name[n] = 0;
        e->kind = de.kind;
        e->size = de.size;
    }
    return did;
}

static inline void ui_fdlg2_up(UiFileDialog *d) {
    int n = (int)strlen(d->cwd);
    if (n <= 3)
        return;
    if (d->cwd[n - 1] == '/')
        n--;
    while (n > 3 && d->cwd[n - 1] != '/')
        n--;
    d->cwd[n] = 0;
    ui_fdlg2_rescan(d);
}

static inline void ui_fdlg2_enter_dir(UiFileDialog *d, const char *name) {
    int n = (int)strlen(d->cwd);
    int nl = (int)strlen(name);
    if (n + nl + 2 >= (int)sizeof(d->cwd))
        return;
    if (n > 0 && d->cwd[n - 1] != '/')
        d->cwd[n++] = '/';
    memcpy(d->cwd + n, name, (size_t)nl);
    d->cwd[n + nl] = '/';
    d->cwd[n + nl + 1] = 0;
    ui_fdlg2_rescan(d);
}

static inline void ui_fdlg2_build_out(UiFileDialog *d) {
    if (!d)
        return;
    int n = 0;
    int nl = (int)strlen(d->name);
    if (nl >= (int)sizeof(d->out_path))
        nl = (int)sizeof(d->out_path) - 1;
    if (d->name[0] && d->name[1] == ':') {
        memcpy(d->out_path, d->name, (size_t)nl);
        d->out_path[nl] = 0;
        return;
    }
    int cl = (int)strlen(d->cwd);
    if (cl >= (int)sizeof(d->out_path) - 1)
        cl = (int)sizeof(d->out_path) - 2;
    memcpy(d->out_path, d->cwd, (size_t)cl);
    n = cl;
    if (n > 0 && d->out_path[n - 1] != '/' && nl > 0)
        d->out_path[n++] = '/';
    if (n + nl >= (int)sizeof(d->out_path))
        nl = (int)sizeof(d->out_path) - n - 1;
    if (nl > 0)
        memcpy(d->out_path + n, d->name, (size_t)nl);
    d->out_path[n + nl] = 0;
}

/* Draw/step one frame.  Returns 1=confirmed, -1=cancelled, 0=open. */
static inline int ui_file_dialog_frame(UiFileDialog *d, UiWindow *w) {
    if (!d || !w)
        return -1;
    (void)ui_fdlg2_scan(d, 8);
    UiCtx *u = &w->ui;
    int W = u->w, H = u->h;
    if (W <= 0 || H <= 0)
        return 0;
    d->compact = (W < 420 || H < 240);
    int pad = d->compact ? 6 : 10;
    int row_h = d->compact ? 16 : 18;
    int list_y = pad + (d->compact ? 46 : 54);
    int btn_h = d->compact ? 20 : 24;
    int list_h = H - list_y - btn_h - pad * 2;
    if (list_h < row_h)
        list_h = row_h;

    minios_canvas_clear(ui_bg());
    ui_card(0, 0, W, H, ui_surf(), ui_bdr());
    ui_text_clip(pad, pad, d->mode ? "Save File As" : "Open File",
                 W - pad * 2, ui_pri());
    int by = pad + 18;
    if (ui_btn(u, 1001, pad, by, 30, 20, "C:", d->cwd[0] == 'C')) {
        ui_fdlg2_set_cwd(d, "C:/");
        ui_fdlg2_rescan(d);
    }
    if (ui_btn(u, 1002, pad + 34, by, 30, 20, "D:", d->cwd[0] == 'D')) {
        ui_fdlg2_set_cwd(d, "D:/");
        ui_fdlg2_rescan(d);
    }
    if (ui_btn(u, 1003, pad + 68, by, 40, 20, "Up", 0))
        ui_fdlg2_up(d);
    ui_text_clip(pad + 112, by + 4, d->cwd, W - pad - 112, ui_sec());

    ui_well(pad, list_y, W - pad * 2, list_h);
    int vis = (list_h - 4) / row_h;
    if (vis < 1) vis = 1;
    if (u->wheel_dy && ui_hit(u->mx, u->my, pad, list_y, W - pad * 2, list_h)) {
        d->scroll -= u->wheel_dy * 2;
        if (d->scroll < 0) d->scroll = 0;
        if (d->scroll > d->count - vis) d->scroll = d->count - vis;
        if (d->scroll < 0) d->scroll = 0;
    }
    for (int r = 0; r < vis; r++) {
        int idx = d->scroll + r;
        if (idx >= d->count)
            break;
        int ry = list_y + 2 + r * row_h;
        char left[140];
        int is_dir = ui_fdlg2_is_dir(&d->entries[idx]);
        if (is_dir) {
            int n = (int)strlen(d->entries[idx].name);
            if (n > 126) n = 126;
            memcpy(left, "[DIR] ", 6);
            memcpy(left + 6, d->entries[idx].name, (size_t)n);
            left[6 + n] = 0;
        } else {
            strcpy(left, d->entries[idx].name);
        }
        int sel = (d->sel == idx);
        int res = ui_list_row(u, 2000 + idx, pad + 2, ry,
                              W - pad * 2 - 4, row_h, left, NULL, sel);
        if (res) {
            d->sel = idx;
            if (ui_fdlg2_is_dir(&d->entries[idx])) {
                if (res == 2)
                    ui_fdlg2_enter_dir(d, d->entries[idx].name);
            } else {
                strcpy(d->name, d->entries[idx].name);
                if (res == 2)
                    d->done = 1;
            }
        }
    }
    if (d->count == 0 && !d->loading)
        ui_text_clip(pad + 8, list_y + 8, "(empty directory)", W - pad * 2 - 16, ui_sec());
    if (d->loading)
        ui_text_clip(pad + 8, list_y + list_h - 16, "Loading...", 120, ui_sec());
    if (d->truncated)
        ui_text_clip(pad + 8, list_y + list_h - 16, "More files (filter not shown)", 220, ui_sec());

    int fy = H - btn_h - pad;
    if (ui_textbox(u, 3000, pad, fy, W - pad * 2 - (d->compact ? 100 : 180),
                   btn_h, d->name, (int)sizeof(d->name), "Filename") == 1)
        d->done = 1;
    int bx = W - pad - (d->compact ? 92 : 170);
    if (ui_btn(u, 3001, bx, fy, d->compact ? 40 : 78, btn_h,
               d->mode ? "Save" : "Open", 1)) {
        d->done = 1;
    }
    if (ui_btn(u, 3002, bx + (d->compact ? 46 : 86), fy,
               d->compact ? 46 : 78, btn_h, "Cancel", 0)) {
        d->done = 1;
        d->result = -1;
    }
    if (u->key == MINIOS_KEY_ESC) {
        d->done = 1;
        d->result = -1;
    }
    if (d->done) {
        if (d->result == 0) {
            ui_fdlg2_build_out(d);
            if (d->out_path[0])
                d->result = 1;
            else
                d->result = 0;
        }
        if (d->result != 0)
            return d->result;
        d->done = 0;
    }
    if (d->loading)
        w->dirty = 1; /* keep pumping the incremental directory scan */
    return 0;
}

static inline void ui_fdlg2_draw_cb(UiWindow *w) {
    UiFileDialog *d = (UiFileDialog *)w->user;
    (void)ui_file_dialog_frame(d, w);
}

static inline int ui_fdlg2_close_cb(UiWindow *w) {
    UiFileDialog *d = (UiFileDialog *)w->user;
    if (d) {
        d->done = 1;
        d->result = -1;
    }
    return 0;
}

static inline UiWindow *ui_file_dialog_open(UiApp *app, UiWindow *owner,
                                            UiFileDialog *d, int save_mode,
                                            const char *initial_path) {
    if (!app || !d || !owner)
        return NULL;
    memset(d, 0, sizeof(*d));
    d->app = app;
    d->mode = save_mode ? 1 : 0;
    d->sel = -1;
    ui_fdlg2_set_cwd(d, initial_path && initial_path[0] ? initial_path : "C:/");
    d->win = ui_app_create(app, save_mode ? "Save File As" : "Open File",
                           save_mode ? 520 : 520, 360,
                           MINIOS_WIN_MODAL | MINIOS_WIN_DIALOG, owner, d,
                           NULL, ui_fdlg2_draw_cb, ui_fdlg2_close_cb);
    if (d->win)
        ui_fdlg2_rescan(d);
    return d->win;
}

static inline int ui_file_dialog_result(UiFileDialog *d) {
    return d ? d->result : -1;
}

static inline void ui_file_dialog_destroy(UiFileDialog *d) {
    if (!d)
        return;
    if (d->win && d->app) {
        ui_app_destroy(d->app, d->win);
        d->win = NULL;
    }
}

#ifdef __cplusplus
}
#endif

#endif /* MINIOS_SDK_UI_FILE_DIALOG_H */
