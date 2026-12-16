/* MiniOS UI Runtime v2.1 multi-window app framework (sdk/include/ui_app.h)
 * 100% original MIT code. Header-only, MiniCC --slim -O1 safe.
 *
 * One process, one UI thread, N windows.  Each window owns its own UiCtx and
 * is drawn only after minios_canvas_bind(win), so the legacy minios_canvas_*
 * primitives (and therefore ui_kit widgets) follow the correct window.
 */
#ifndef MINIOS_SDK_UI_APP_H
#define MINIOS_SDK_UI_APP_H

#include <minios.h>
#include <ui_kit.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_APP_MAX_WIN 8

typedef struct UiWindow UiWindow;

struct UiWindow {
    minios_win_t win;
    UiCtx ui;
    uint32_t flags;
    int dirty;
    int close_requested;
    void *user;
    int  (*on_event)(UiWindow *, const struct minios_canvas_event *);
    void (*on_draw)(UiWindow *);
    int  (*on_close)(UiWindow *); /* return 1 = allow destroy, 0 = keep open */
    UiWindow *owner;
    minios_win_t owner_win;
};

typedef struct UiApp {
    UiWindow wins[UI_APP_MAX_WIN];
    int nwin;
    UiWindow *focus;
    UiWindow *modal;
    int quit;
} UiApp;

static inline void ui_app_init(UiApp *app) {
    if (!app)
        return;
    memset(app, 0, sizeof(*app));
}

static inline void ui_ctx_init_win(UiCtx *u, minios_win_t win) {
    if (!u)
        return;
    memset(u, 0, sizeof(*u));
    u->mx = -1;
    u->my = -1;
    u->dirty = 1;
    (void)minios_canvas_bind(win);
    minios_canvas_size(&u->w, &u->h);
}

static inline UiWindow *ui_app_find(UiApp *app, minios_win_t win) {
    if (!app)
        return NULL;
    for (int i = 0; i < app->nwin; i++)
        if (app->wins[i].win == win)
            return &app->wins[i];
    return NULL;
}

static inline UiWindow *ui_app_create(UiApp *app, const char *title,
                                      int w, int h, uint32_t flags,
                                      UiWindow *owner, void *user,
                                      int (*on_event)(UiWindow *, const struct minios_canvas_event *),
                                      void (*on_draw)(UiWindow *),
                                      int (*on_close)(UiWindow *)) {
    if (!app || app->nwin >= UI_APP_MAX_WIN)
        return NULL;
    minios_win_t parent = owner ? owner->win : 0;
    minios_win_t win = minios_win_create(title, w, h, flags, parent);
    if (win == 0)
        return NULL;
    UiWindow *uw = &app->wins[app->nwin++];
    memset(uw, 0, sizeof(*uw));
    uw->win = win;
    uw->flags = flags;
    uw->dirty = 1;
    uw->user = user;
    uw->on_event = on_event;
    uw->on_draw = on_draw;
    uw->on_close = on_close;
    uw->owner = owner;
    uw->owner_win = parent;
    ui_ctx_init_win(&uw->ui, win);
    if (flags & MINIOS_WIN_MODAL)
        app->modal = uw;
    if (!app->focus)
        app->focus = uw;
    return uw;
}

static inline void ui_app_destroy(UiApp *app, UiWindow *uw) {
    if (!app || !uw)
        return;
    minios_win_t target = uw->win;
    minios_win_t owner_win = uw->owner_win;
    /* Owner close is two-phase at app level: ask/destroy children first. */
    if (target) {
        for (int i = app->nwin - 1; i >= 0; i--) {
            UiWindow *child = &app->wins[i];
            if (child->win && child->win != target && child->owner_win == target)
                ui_app_destroy(app, child);
        }
    }
    int idx = -1;
    for (int i = 0; i < app->nwin; i++) {
        if ((target && app->wins[i].win == target) ||
            (!target && &app->wins[i] == uw)) {
            idx = i;
            uw = &app->wins[i];
            break;
        }
    }
    if (idx < 0)
        return;
    if (uw->win)
        (void)minios_win_destroy(uw->win);
    UiWindow *last = &app->wins[app->nwin - 1];
    if (app->modal == uw)
        app->modal = NULL;
    if (app->focus == uw)
        app->focus = NULL;
    else if (app->focus == last && idx != app->nwin - 1)
        app->focus = &app->wins[idx];
    app->wins[idx] = *last;
    app->nwin--;
    memset(&app->wins[app->nwin], 0, sizeof(app->wins[0]));
    if (!app->focus) {
        if (owner_win) {
            for (int i = 0; i < app->nwin; i++)
                if (app->wins[i].win == owner_win) {
                    app->focus = &app->wins[i];
                    break;
                }
        }
        if (!app->focus && app->nwin > 0)
            app->focus = &app->wins[0];
    }
}

static inline void ui_app_invalidate(UiWindow *uw) {
    if (uw)
        uw->dirty = 1;
}

static inline void ui_app_focus(UiWindow *uw) {
    if (!uw)
        return;
    (void)minios_win_focus(uw->win);
    uw->dirty = 1;
}

/* Drain one window's event queue.  Returns number of events consumed. */
static inline int ui_app_drain_window(UiWindow *uw) {
    int n = 0;
    struct minios_canvas_event ev;
    while (n < 16 && minios_win_event(uw->win, &ev)) {
        n++;
        if (ev.type == MINIOS_EV_CLOSE || ev.closed) {
            uw->close_requested = 1;
            int allow = uw->on_close ? uw->on_close(uw) : 1;
            if (allow) {
                (void)minios_win_destroy(uw->win);
                uw->win = 0; /* caller removes the UiWindow */
            }
            return n;
        }
        ui_ctx_event(&uw->ui, &ev);
        uw->dirty = 1;
        if (uw->on_event)
            (void)uw->on_event(uw, &ev);
    }
    return n;
}

/* Pump: drain all windows, then redraw dirty ones.  Returns event count.
 * Idle path blocks in the kernel on "any window of this process has an event"
 * instead of a 16 ms userspace poll. */
static inline int ui_app_pump(UiApp *app, uint32_t timeout_ms) {
    if (!app)
        return 0;
    int events = 0;
    for (;;) {
        int drew = 0;
        for (int i = 0; i < app->nwin; ) {
            UiWindow *uw = &app->wins[i];
            int n = ui_app_drain_window(uw);
            events += n;
            if (uw->win == 0) {
                ui_app_destroy(app, uw);
                continue; /* swap-in at i */
            }
            i++;
        }
        for (int i = 0; i < app->nwin; i++) {
            UiWindow *uw = &app->wins[i];
            if (!uw->dirty)
                continue;
            if (minios_canvas_bind(uw->win) < 0)
                continue;
            uw->dirty = 0;
            ui_ctx_begin_frame(&uw->ui);
            if (uw->on_draw)
                uw->on_draw(uw); /* may set dirty again (e.g. incremental scan) */
            ui_ctx_end_frame(&uw->ui);
            drew = 1;
        }
        if (events > 0 || drew || timeout_ms == 0)
            break;
        if (minios_win_wait_any(timeout_ms) <= 0)
            break;
    }
    return events;
}

static inline int ui_app_run(UiApp *app) {
    if (!app)
        return -1;
    while (!app->quit && app->nwin > 0)
        (void)ui_app_pump(app, 16);
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* MINIOS_SDK_UI_APP_H */
