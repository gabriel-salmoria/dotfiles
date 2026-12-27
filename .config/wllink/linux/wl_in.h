#ifndef WLLINK_WL_IN_H
#define WLLINK_WL_IN_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct WlInput WlInput;

typedef bool (*WlClipChangedCb)(void *ud, ClipKind kind, const uint8_t sha256[32],
                                const uint8_t *data, size_t len);

WlInput *wl_in_create(WlClipChangedCb on_clip, void *ud);
void wl_in_destroy(WlInput *w);

int  wl_in_get_fd(const WlInput *w);
bool wl_in_prepare_read(WlInput *w);
bool wl_in_read_events(WlInput *w);
void wl_in_cancel_read(WlInput *w);
void wl_in_flush(WlInput *w);
void wl_in_reset_clip_dedup(WlInput *w);
bool wl_in_push_current_clipboard(WlInput *w);

/* Virtual pointer & keyboard injection (pure unprivileged Wayland into MangoWM) */
void wl_in_pointer_move(WlInput *w, double dx, double dy);
void wl_in_pointer_button(WlInput *w, uint32_t linux_btn, bool pressed);
void wl_in_pointer_scroll(WlInput *w, double dx, double dy);
void wl_in_key_evdev(WlInput *w, uint32_t evdev_key, bool pressed);
void wl_in_key_utf8(WlInput *w, const char *utf8, size_t len);

/* Set PC clipboard from phone (suppresses echo back via sha256 loop guard) */
void wl_in_set_clipboard(WlInput *w, ClipKind kind, const uint8_t sha256[32],
                         const uint8_t *data, size_t len);

#endif
