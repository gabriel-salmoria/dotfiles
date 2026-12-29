#ifndef WLSPOT_UI_H
#define WLSPOT_UI_H

#include "api.h"
#include "auth.h"
#include "covers.h"
#include "db.h"
#include "ipc.h"
#include "render.h"
#include "wl_win.h"
#include <stdbool.h>

typedef struct AppUi AppUi;

AppUi *ui_create(Auth *auth, SpotDb *db, ApiClient *api, CoverCache *covers, DaemonIpc *ipc);
void ui_destroy(AppUi *ui);

void ui_attach_win(AppUi *ui, WlWin *win);
const WlWinCallbacks *ui_callbacks(void);

/* Feed async events from main loop */
void ui_on_ipc_state(AppUi *ui);
void ui_on_ipc_meta(AppUi *ui, IpcMetaEvent *ev);
void ui_on_api_event(AppUi *ui, ApiEvent *ev);
void ui_on_covers_ready(AppUi *ui);
void ui_on_timer_tick(AppUi *ui);

/* Computes next timer interval in ms for main loop (0 = disarm timerfd for 0 wakeups). */
int ui_desired_timer_ms(const AppUi *ui);

/* Expose player state for ipc_read() */
PlayerState *ui_player_state(AppUi *ui);

#endif
