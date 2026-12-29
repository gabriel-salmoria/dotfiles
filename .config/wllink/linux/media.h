#ifndef WLLINK_MEDIA_H
#define WLLINK_MEDIA_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct MediaMgr MediaMgr;
typedef bool (*MediaSendCb)(void *ud, const uint8_t *pkt, size_t len);

/* Strictly zero-idle-overhead: holds no D-Bus/PipeWire FDs until watch=true */
MediaMgr *media_create(MediaSendCb send_cb, void *ud);
void      media_destroy(MediaMgr *m);

void      media_set_watch(MediaMgr *m, bool enable);
bool      media_watching(const MediaMgr *m);
int       media_get_bus_fd(const MediaMgr *m);

/* Called when sd-bus FD is readable (MPRIS PropertiesChanged / NameOwnerChanged) */
void      media_on_bus_event(MediaMgr *m);
/* Called periodically (~1.5 s) ONLY while watching, to catch external volume/sink changes */
void      media_tick(MediaMgr *m);
/* Handles incoming CH_MEDIA packets from phone */
void      media_on_packet(MediaMgr *m, const uint8_t *pkt, size_t len);

#endif
