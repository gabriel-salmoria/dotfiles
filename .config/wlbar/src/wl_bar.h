#ifndef WLBAR_WL_BAR_H
#define WLBAR_WL_BAR_H

#include "render.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct WlBar WlBar;

typedef struct {
    void (*on_fill_snap)(void *ud, BarSnap *snap);
    void (*on_pill_click)(void *ud, const BarHit *hit, int button, int output_w);
    void (*on_pill_scroll)(void *ud, const BarHit *hit, int dir); /* -1=up, +1=down */
    void (*on_menu_activate)(void *ud, int tray_idx, int row_idx);
} WlBarCallbacks;

WlBar *wl_bar_create(const Renderer *renderer, const WlBarCallbacks *cb, void *ud);
void wl_bar_destroy(WlBar *b);

int  wl_bar_get_fd(const WlBar *b);
bool wl_bar_dispatch(WlBar *b);
void wl_bar_mark_dirty(WlBar *b);
void wl_bar_render_if_needed(WlBar *b);
void wl_bar_flush(WlBar *b);

/* Activate / cycle MangoWM workspaces via ext-workspace-v1 */
void wl_bar_activate_ws(WlBar *b, void *ws_handle);
void wl_bar_cycle_ws(WlBar *b, int output_idx, int dir);

/* Floating Void Rose DBusMenu popup anchored under the clicked tray icon */
void wl_bar_show_menu(WlBar *b, int tray_idx, double anchor_x, const MenuView *mv);
void wl_bar_update_menu(WlBar *b, const MenuView *mv);
void wl_bar_hide_menu(WlBar *b);
bool wl_bar_menu_is_open(const WlBar *b);
MenuView *wl_bar_menu_view(WlBar *b);

/* Pure workspace sorting helper (for ASan unit tests) */
void wl_bar_sort_ws_snaps(WsSnap *arr, int count);

#endif
