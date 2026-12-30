#ifndef WLPLAY_WATCH_H
#define WLPLAY_WATCH_H

#include <stdbool.h>
#include <stdint.h>

/* Run lightweight zero-Wayland transient watcher for Steam game lifecycle:
 * isolates the game process tree into $CG/game, freezes idle steamwebhelper +
 * reclaims Steam CEF RAM into zram0 while playing, thaws immediately on exit,
 * and (when auto_close is true) waits for Steam Cloud sync + no active
 * downloads/Store window before executing `steam -shutdown` cleanly. */
int watch_run(uint32_t appid, bool auto_close);

/* Run lightweight zero-Wayland tray-only resident mode (optional keep_in_tray). */
int tray_daemon_run(void);

#endif
