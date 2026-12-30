#ifndef WLPLAY_TRAY_H
#define WLPLAY_TRAY_H

#include "steam.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct Tray Tray;

typedef struct {
    void (*on_open)(void *ud);
    void (*on_launch_game)(uint32_t appid, void *ud);
    void (*on_open_store)(void *ud);
    void (*on_shutdown_steam)(void *ud);
    void (*on_quit)(void *ud);
} TrayCallbacks;

/* Acquire exclusive tray lock & register StatusNotifierItem + DBusMenu.
 * Returns NULL if another wlplay process already owns the tray icon (non-fatal). */
Tray *tray_create(const SteamState *st, const TrayCallbacks *cb, void *ud);
void tray_destroy(Tray *t);

int tray_get_fd(const Tray *t);
void tray_process(Tray *t);

/* Refresh icon/status/recent-games menu when Steam state changes */
void tray_sync(Tray *t, const SteamState *st);

/* Focus an existing wlplay window via MangoWM mmsg or spawn wlplay UI */
void tray_focus_or_spawn_ui(void);

#endif
