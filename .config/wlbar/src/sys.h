#ifndef WLBAR_SYS_H
#define WLBAR_SYS_H

#include "render.h"
#include <stdbool.h>
#include <stddef.h>
#include <systemd/sd-bus.h>

typedef struct SysMon SysMon;

SysMon *sys_create(sd_bus *sess_bus);
void sys_destroy(SysMon *s);

/* Native poll() FDs (all non-blocking, -1 if unavailable) */
int sys_get_sysbus_fd(const SysMon *s);
int sys_get_udev_fd(const SysMon *s);
int sys_get_netlink_fd(const SysMon *s);
int sys_get_clock_fd(const SysMon *s);

/* Event handlers called from main poll() loop; return true if bar needs redraw */
bool sys_on_sysbus(SysMon *s);
bool sys_consume_dirty(SysMon *s);
bool sys_on_udev(SysMon *s);
bool sys_on_netlink(SysMon *s);
bool sys_on_clock(SysMon *s);

/* Explicit refresh hooks (called on SIGRTMIN+8/9/10/11) */
bool sys_refresh_power_profile(SysMon *s);
bool sys_refresh_status(SysMon *s);
bool sys_refresh_vpn(SysMon *s);
bool sys_refresh_phone(SysMon *s);

/* In-process click action for conditional Status pill (stop recording or exit DND) */
bool sys_click_status(SysMon *s);

/* Snapshot current system monitor fields into BarSnap */
void sys_fill_snap(const SysMon *s, BarSnap *snap);

/* Pure testable helpers */
bool sys_lookup_vpn_cc(const char *tsv_path, const char *iface, char *out_cc, size_t out_sz);
PowerProfile sys_classify_power_profile(const char *governor, const char *epp);

#endif
