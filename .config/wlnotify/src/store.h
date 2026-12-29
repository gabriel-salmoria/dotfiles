#ifndef WLNOTIFY_STORE_H
#define WLNOTIFY_STORE_H

#include <cairo/cairo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WLN_MAX_ACTIVE   16
#define WLN_MAX_VISIBLE  4
#define WLN_MAX_HISTORY  32
#define WLN_MAX_ACTIONS  4
#define WLN_THUMB_PX     72 /* 2x HiDPI square thumbnail (36 logical px @ 2x) */

typedef enum {
    WLN_URG_LOW      = 0,
    WLN_URG_NORMAL   = 1,
    WLN_URG_CRITICAL = 2,
} WlnUrgency;

typedef enum {
    WLN_CLOSE_EXPIRED   = 1,
    WLN_CLOSE_DISMISSED = 2,
    WLN_CLOSE_CALL      = 3,
    WLN_CLOSE_UNDEFINED = 4,
} WlnCloseReason;

typedef struct {
    char key[48];
    char label[48];
} WlnAction;

typedef struct {
    uint32_t id;
    char app_name[64];
    char summary[160];
    char body[256];
    char icon_name[128];
    char sync_tag[96];
    char usb_dev[64];      /* non-empty for internal USB Open action (e.g. "sda1") */
    WlnUrgency urgency;
    bool transient;
    bool resident;
    int progress;          /* -1 = none, 0..100 */
    int64_t created_wall;  /* CLOCK_REALTIME seconds */
    int64_t created_mono;  /* CLOCK_MONOTONIC ms */
    int64_t expire_mono;   /* 0 = never expires (critical / sticky) */
    int64_t remain_ms;     /* frozen remaining ms while hovered */
    bool hover_paused;

    bool has_default_action;
    WlnAction actions[WLN_MAX_ACTIONS]; /* named non-default action chips */
    int nactions;

    cairo_surface_t *thumb; /* optional 72x72 ARGB32 square cropped thumbnail */
} WlnNotif;

typedef struct {
    uint32_t id;
    char app_name[64];
    char summary[160];
    char body[256];
    char icon_name[128];
    char usb_dev[64];
    WlnUrgency urgency;
    int64_t created_wall;
} WlnHistEntry;

typedef struct {
    const char *app_name;
    const char *summary;
    const char *body;
    const char *icon_name;
    const char *sync_tag;
    const char *usb_dev;
    uint32_t replaces_id;
    WlnUrgency urgency;
    int32_t timeout_ms; /* -1 = server default, 0 = never expire, >0 = ms */
    bool transient;
    bool resident;
    int progress;       /* -1 = none, 0..100 */
    bool has_default_action;
    WlnAction actions[WLN_MAX_ACTIONS];
    int nactions;
    cairo_surface_t *thumb; /* ownership transferred on store_push! */
} WlnIncoming;

typedef void (*WlnClosedCb)(void *ud, uint32_t id, WlnCloseReason reason);

typedef struct WlnStore {
    WlnNotif active[WLN_MAX_ACTIVE];
    int nactive;

    WlnHistEntry history[WLN_MAX_HISTORY]; /* index 0 = newest */
    int nhistory;

    uint32_t next_id;
    bool dnd;
    int default_timeout_low_ms;
    int default_timeout_norm_ms;

    WlnClosedCb closed_cb;
    void *closed_ud;
} WlnStore;

int64_t wln_now_mono_ms(void);
int64_t wln_now_wall_sec(void);

/* Clean Pango/HTML markup + collapse newlines into crisp single-line UTF-8 */
void wln_clean_text(const char *src, char *dst, size_t dsz);

/* Image decoding helpers -> 72x72 ARGB32 square center-cropped Cairo surface (caller owns) */
cairo_surface_t *wln_thumb_from_rgba(const uint8_t *data, int w, int h, int stride,
                                     bool has_alpha, int channels);
cairo_surface_t *wln_thumb_from_path(const char *path);

void wln_store_init(WlnStore *st, WlnClosedCb closed_cb, void *ud);
void wln_store_free(WlnStore *st);

uint32_t wln_store_push(WlnStore *st, WlnIncoming *in, bool *out_visible_changed);
bool     wln_store_close_id(WlnStore *st, uint32_t id, WlnCloseReason reason);
bool     wln_store_dismiss_idx(WlnStore *st, int idx, WlnCloseReason reason);
bool     wln_store_dismiss_all(WlnStore *st, WlnCloseReason reason);
bool     wln_store_restore_latest(WlnStore *st);

bool     wln_store_remove_history(WlnStore *st, uint32_t id);
void     wln_store_clear_history(WlnStore *st);

void     wln_store_set_hover(WlnStore *st, int visible_idx, int64_t now_ms);
/* Expire due active notifications; returns true if anything changed */
bool     wln_store_expire(WlnStore *st, int64_t now_ms);
/* Returns ms until next expiry, or -1 if no expiring toasts are active */
int64_t  wln_store_next_timeout_ms(const WlnStore *st, int64_t now_ms);

/* Map visible slot index (0..min(nactive, WLN_MAX_VISIBLE)-1) -> active[] pointer */
int      wln_store_visible_count(const WlnStore *st);
WlnNotif *wln_store_visible_at(WlnStore *st, int vis_idx);

#endif
