#ifndef WLPLAY_UI_H
#define WLPLAY_UI_H

#include "covers.h"
#include "render.h"
#include "steam.h"
#include "store.h"
#include "tray.h"
#include "wl_win.h"

#include <cairo.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct UiApp UiApp;

UiApp *ui_create(SteamState *st, StoreClient *sc, Renderer *r, CoverCache *cc);
void ui_destroy(UiApp *ui);

void ui_attach_window(UiApp *ui, WlWin *win, Tray *tray);
const WlWinCallbacks *ui_get_callbacks(void);

/* Triggered on live Steam state change (inotify), Store async completion, or cover decode */
void ui_on_live_update(UiApp *ui);
void ui_on_store_update(UiApp *ui, const char *toast_msg);
void ui_toast(UiApp *ui, const char *msg);
bool ui_should_quit(const UiApp *ui);
void ui_request_quit(UiApp *ui);
bool ui_launch_appid(UiApp *ui, uint32_t appid);

/* Timer maintenance (toast dismissal & active download poll cadence): returns ms until next needed wakeup, or -1 */
int ui_next_timeout_ms(const UiApp *ui);
bool ui_tick_timers(UiApp *ui);

/* Offscreen visual audit shot: views = library | list | detail | downloads | profile | settings | add-nonsteam */
bool ui_render_shot(UiApp *ui, const char *out_png, const char *view_name, int w, int h, double scale);

#endif
