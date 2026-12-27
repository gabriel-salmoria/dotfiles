#ifndef WLBAR_TRAY_H
#define WLBAR_TRAY_H

#include "render.h"
#include <stdbool.h>
#include <stdint.h>
#include <systemd/sd-bus.h>

typedef struct TrayMon TrayMon;

TrayMon *tray_create(sd_bus *sess_bus);
void tray_destroy(TrayMon *t);

/* Returns true if tray icons changed since last check */
bool tray_consume_dirty(TrayMon *t);

/* Populate active tray icons into BarSnap */
void tray_fill_snap(const TrayMon *t, BarSnap *snap);

/* Click handling:
 *   button == 0 -> left-click (Activate, or opens menu if ItemIsMenu)
 *   button == 1 -> middle-click (SecondaryActivate)
 *   button == 2 -> right-click (opens DBusMenu if exported, else ContextMenu)
 * Returns true if out_menu was populated and caller should show the Void Rose popup. */
bool tray_click_item(TrayMon *t, int tray_idx, int button, int sx, int sy,
                     MenuView *out_menu, int *out_item_idx);

/* Trigger a DBusMenu row click (or expand/collapse submenu); returns:
 *   0 = menu should stay open (submenu toggled -> out_menu refreshed)
 *   1 = leaf action sent -> caller should close popup */
int tray_activate_menu_row(TrayMon *t, int tray_idx, int row_idx, MenuView *inout_menu);

/* Pure testable helpers */
cairo_surface_t *tray_decode_argb_pixmap(const uint8_t *argb, int w, int h);
void tray_strip_mnemonic(const char *src, char *dst, size_t dst_sz);

#endif
