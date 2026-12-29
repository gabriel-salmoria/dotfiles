#ifndef WLSPOT_WL_WIN_H
#define WLSPOT_WL_WIN_H

#include <cairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

typedef enum {
    CURSOR_DEFAULT = 0,
    CURSOR_POINTER,
    CURSOR_TEXT,
    CURSOR_COL_RESIZE,
    CURSOR_GRABBING,
} WlCursorKind;

typedef struct WlWin WlWin;

typedef struct {
    void (*on_draw)(WlWin *win, cairo_t *cr, int lw, int lh, double scale, void *ud);
    bool (*on_frame)(WlWin *win, double dt_sec, void *ud); /* VSync step; return true to continue */
    void (*on_resize)(WlWin *win, int lw, int lh, double scale, void *ud);
    void (*on_button)(WlWin *win, double x, double y, uint32_t button, bool pressed,
                      bool is_dblclick, bool ctrl, bool shift, bool alt, void *ud);
    void (*on_motion)(WlWin *win, double x, double y, bool ctrl, bool shift, void *ud);
    void (*on_leave)(WlWin *win, void *ud);
    void (*on_scroll)(WlWin *win, double x, double y, double dy, bool is_touchpad, bool ctrl, void *ud);
    void (*on_key)(WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt, void *ud);
    bool (*on_close)(WlWin *win, void *ud); /* return false to cancel close */
} WlWinCallbacks;

WlWin *wl_win_create(const char *app_id, const char *title, int init_w, int init_h,
                     const WlWinCallbacks *cb, void *ud);
void wl_win_destroy(WlWin *win);

int wl_win_get_fd(const WlWin *win);
int wl_win_get_repeat_fd(const WlWin *win);
bool wl_win_dispatch(WlWin *win);
void wl_win_handle_repeat(WlWin *win);
void wl_win_flush(WlWin *win);

void wl_win_set_title(WlWin *win, const char *title);
void wl_win_set_cursor(WlWin *win, WlCursorKind kind);
void wl_win_request_redraw(WlWin *win);
void wl_win_set_animating(WlWin *win, bool animating);
void wl_win_maybe_render(WlWin *win);
bool wl_win_is_open(const WlWin *win);
void wl_win_close(WlWin *win);

int wl_win_width(const WlWin *win);
int wl_win_height(const WlWin *win);
double wl_win_scale(const WlWin *win);

/* Wayland Text Clipboard */
void wl_win_set_clipboard_text(WlWin *win, const char *text);
char *wl_win_get_clipboard_text(WlWin *win);

#endif
