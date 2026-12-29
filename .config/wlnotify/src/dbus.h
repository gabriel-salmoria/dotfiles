#ifndef WLNOTIFY_DBUS_H
#define WLNOTIFY_DBUS_H

#include "store.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct WlnDbus WlnDbus;

typedef struct {
    void (*on_store_changed)(void *ud);
    void (*on_dnd_changed)(void *ud, bool dnd);
    void (*on_reload)(void *ud);
    void (*on_open_usb)(void *ud, const char *devname);
} WlnDbusCallbacks;

WlnDbus *wln_dbus_create(WlnStore *store, WlnDbusCallbacks cb, void *ud);
void     wln_dbus_destroy(WlnDbus *db);

int  wln_dbus_get_fd(WlnDbus *db);
int  wln_dbus_get_events(WlnDbus *db);
void wln_dbus_dispatch(WlnDbus *db);

void wln_dbus_emit_closed(WlnDbus *db, uint32_t id, WlnCloseReason reason);
void wln_dbus_emit_action(WlnDbus *db, uint32_t id, const char *action_key);
void wln_dbus_emit_dnd(WlnDbus *db, bool dnd);

#endif
