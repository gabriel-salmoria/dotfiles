#define _GNU_SOURCE
#include "wl_bar.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_OUTPUTS   8
#define MAX_WS_GROUPS 16
#define MAX_WS_OBJS   64

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width;
    int height;
    bool busy;
} ShmBuf;

typedef struct BarOutput {
    WlBar *bar;
    bool in_use;
    uint32_t global_name;
    struct wl_output *wl_out;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surf;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;

    ShmBuf bufs[2];
    int logical_w;
    int logical_h;
    uint32_t scale_num; /* 120 = 1.0x */
    bool configured;
    bool dirty;

    BarLayout layout;
    PillKind hov_kind;
    int hov_sub;
} BarOutput;

typedef struct {
    bool in_use;
    struct ext_workspace_handle_v1 *handle;
    char id[64];
    char name[32];
    uint32_t state;
    int32_t coord0;
    bool has_coord;
    WlBar *bar;
} WsObj;

typedef struct {
    bool in_use;
    struct ext_workspace_group_handle_v1 *handle;
    struct wl_output *outputs[MAX_OUTPUTS];
    int output_count;
    struct ext_workspace_handle_v1 *members[MAX_WS_OBJS];
    int member_count;
    WlBar *bar;
} WsGroup;

typedef struct {
    bool open;
    int tray_idx;
    double anchor_x;
    double px, py; /* logical menu top-left on overlay */
    MenuView mv;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surf;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    ShmBuf bufs[2];
    int logical_w;
    int logical_h;
    uint32_t scale_num;
    bool configured;
    bool dirty;
} MenuPopup;

struct WlBar {
    const Renderer *renderer;
    WlBarCallbacks cb;
    void *ud;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;
    struct wp_cursor_shape_manager_v1 *cursor_mgr;
    struct ext_workspace_manager_v1 *ws_mgr;

    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wp_cursor_shape_device_v1 *cursor_dev;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;

    BarOutput outputs[MAX_OUTPUTS];
    WsGroup groups[MAX_WS_GROUPS];
    WsObj ws_objs[MAX_WS_OBJS];

    MenuPopup popup;

    /* Pointer tracking */
    struct wl_surface *ptr_surf;
    BarOutput *ptr_out;
    uint32_t ptr_enter_serial;
    double ptr_x, ptr_y;
    double scroll_accum;
    bool cursor_is_hand;
    bool open;
};

/* ---------- Pure Workspace Sort Helper ---------- */

static int cmp_ws_snap(const void *a, const void *b) {
    const WsSnap *wa = a, *wb = b;
    if (wa->sort_key != wb->sort_key) return (wa->sort_key < wb->sort_key) ? -1 : 1;
    return strcmp(wa->name, wb->name);
}

void wl_bar_sort_ws_snaps(WsSnap *arr, int count) {
    if (arr && count > 1) qsort(arr, (size_t)count, sizeof(WsSnap), cmp_ws_snap);
}

/* ---------- SHM Helpers ---------- */

static void shm_buf_free(ShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static void on_buf_release(void *data, struct wl_buffer *wl_buf) {
    (void)wl_buf;
    ShmBuf *b = data;
    b->busy = false;
}

static const struct wl_buffer_listener buf_listener = { .release = on_buf_release };

static bool shm_buf_ensure(WlBar *bar, ShmBuf *b, int pw, int ph) {
    if (b->wl_buf && b->width == pw && b->height == ph) return true;
    shm_buf_free(b);
    if (pw < 1 || ph < 1) return false;

    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("wlbar-shm", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return false; }

    void *ptr = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) { close(fd); return false; }

    struct wl_shm_pool *pool = wl_shm_create_pool(bar->shm, fd, (int)sz);
    close(fd);
    if (!pool) { munmap(ptr, sz); return false; }

    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!b->wl_buf) { munmap(ptr, sz); return false; }

    wl_buffer_add_listener(b->wl_buf, &buf_listener, b);
    b->data = ptr;
    b->size = sz;
    b->width = pw;
    b->height = ph;
    b->busy = false;
    return true;
}

static void set_cursor_hand(WlBar *b, bool hand) {
    if (!b->cursor_dev || b->ptr_enter_serial == 0) return;
    if (b->cursor_is_hand == hand) return;
    b->cursor_is_hand = hand;
    wp_cursor_shape_device_v1_set_shape(
        b->cursor_dev, b->ptr_enter_serial,
        hand ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER
             : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
}

/* ---------- Workspace Snapshots per Output ---------- */

static int parse_sort_key(const WsObj *w, int fallback) {
    const char *s = w->id[0] ? w->id : w->name;
    if (s && isdigit((unsigned char)s[0])) return atoi(s);
    if (w->name[0] && isdigit((unsigned char)w->name[0])) return atoi(w->name);
    if (w->has_coord) return w->coord0;
    return 1000 + fallback;
}

static void populate_output_workspaces(const WlBar *b, const BarOutput *out, BarSnap *snap) {
    snap->ws_count = 0;

    /* Check if any workspace group explicitly references this wl_output */
    bool any_group_for_out = false;
    for (int g = 0; g < MAX_WS_GROUPS; g++) {
        if (!b->groups[g].in_use) continue;
        for (int o = 0; o < b->groups[g].output_count; o++) {
            if (b->groups[g].outputs[o] == out->wl_out) {
                any_group_for_out = true;
                break;
            }
        }
        if (any_group_for_out) break;
    }

    for (int i = 0; i < MAX_WS_OBJS && snap->ws_count < MAX_WS_ITEMS; i++) {
        const WsObj *wo = &b->ws_objs[i];
        if (!wo->in_use) continue;

        if (any_group_for_out) {
            bool in_out_group = false;
            for (int g = 0; g < MAX_WS_GROUPS && !in_out_group; g++) {
                if (!b->groups[g].in_use) continue;
                bool has_out = false;
                for (int o = 0; o < b->groups[g].output_count; o++) {
                    if (b->groups[g].outputs[o] == out->wl_out) { has_out = true; break; }
                }
                if (!has_out) continue;
                for (int m = 0; m < b->groups[g].member_count; m++) {
                    if (b->groups[g].members[m] == wo->handle) { in_out_group = true; break; }
                }
            }
            if (!in_out_group) continue;
        }

        WsSnap *ws = &snap->ws[snap->ws_count++];
        memset(ws, 0, sizeof(*ws));
        ws->sort_key = parse_sort_key(wo, i);
        snprintf(ws->id, sizeof(ws->id), "%s", wo->id);
        snprintf(ws->name, sizeof(ws->name), "%s", wo->name[0] ? wo->name : wo->id);
        ws->active = (wo->state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE) != 0;
        ws->urgent = (wo->state & EXT_WORKSPACE_HANDLE_V1_STATE_URGENT) != 0;
        ws->hidden = (wo->state & EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN) != 0;
        ws->handle = wo->handle;
    }
    wl_bar_sort_ws_snaps(snap->ws, snap->ws_count);
}

/* ---------- ext-workspace-v1 Listeners ---------- */

static void ws_on_id(void *ud, struct ext_workspace_handle_v1 *h, const char *id) {
    (void)h;
    WsObj *wo = ud;
    snprintf(wo->id, sizeof(wo->id), "%s", id ? id : "");
}

static void ws_on_name(void *ud, struct ext_workspace_handle_v1 *h, const char *name) {
    (void)h;
    WsObj *wo = ud;
    snprintf(wo->name, sizeof(wo->name), "%s", name ? name : "");
}

static void ws_on_coords(void *ud, struct ext_workspace_handle_v1 *h, struct wl_array *coords) {
    (void)h;
    WsObj *wo = ud;
    if (coords && coords->size >= sizeof(uint32_t)) {
        uint32_t *c = coords->data;
        wo->coord0 = (int32_t)c[0];
        wo->has_coord = true;
    }
}

static void ws_on_state(void *ud, struct ext_workspace_handle_v1 *h, uint32_t state) {
    (void)h;
    WsObj *wo = ud;
    wo->state = state;
}

static void ws_on_caps(void *ud, struct ext_workspace_handle_v1 *h, uint32_t caps) {
    (void)ud; (void)h; (void)caps;
}

static void ws_on_removed(void *ud, struct ext_workspace_handle_v1 *h) {
    WsObj *wo = ud;
    WlBar *b = wo->bar;
    for (int g = 0; g < MAX_WS_GROUPS; g++) {
        if (!b->groups[g].in_use) continue;
        for (int m = 0; m < b->groups[g].member_count; m++) {
            if (b->groups[g].members[m] == h) {
                memmove(&b->groups[g].members[m], &b->groups[g].members[m + 1],
                        (size_t)(b->groups[g].member_count - m - 1) * sizeof(void *));
                b->groups[g].member_count--;
                break;
            }
        }
    }
    ext_workspace_handle_v1_destroy(h);
    memset(wo, 0, sizeof(*wo));
    wl_bar_mark_dirty(b);
}

static const struct ext_workspace_handle_v1_listener ws_handle_listener = {
    .id = ws_on_id,
    .name = ws_on_name,
    .coordinates = ws_on_coords,
    .state = ws_on_state,
    .capabilities = ws_on_caps,
    .removed = ws_on_removed,
};

static void grp_on_caps(void *ud, struct ext_workspace_group_handle_v1 *g, uint32_t caps) {
    (void)ud; (void)g; (void)caps;
}

static void grp_on_output_enter(void *ud, struct ext_workspace_group_handle_v1 *g, struct wl_output *o) {
    (void)g;
    WsGroup *wg = ud;
    for (int i = 0; i < wg->output_count; i++) if (wg->outputs[i] == o) return;
    if (wg->output_count < MAX_OUTPUTS) wg->outputs[wg->output_count++] = o;
}

static void grp_on_output_leave(void *ud, struct ext_workspace_group_handle_v1 *g, struct wl_output *o) {
    (void)g;
    WsGroup *wg = ud;
    for (int i = 0; i < wg->output_count; i++) {
        if (wg->outputs[i] == o) {
            memmove(&wg->outputs[i], &wg->outputs[i + 1],
                    (size_t)(wg->output_count - i - 1) * sizeof(void *));
            wg->output_count--;
            return;
        }
    }
}

static void grp_on_ws_enter(void *ud, struct ext_workspace_group_handle_v1 *g, struct ext_workspace_handle_v1 *w) {
    (void)g;
    WsGroup *wg = ud;
    for (int i = 0; i < wg->member_count; i++) if (wg->members[i] == w) return;
    if (wg->member_count < MAX_WS_OBJS) wg->members[wg->member_count++] = w;
}

static void grp_on_ws_leave(void *ud, struct ext_workspace_group_handle_v1 *g, struct ext_workspace_handle_v1 *w) {
    (void)g;
    WsGroup *wg = ud;
    for (int i = 0; i < wg->member_count; i++) {
        if (wg->members[i] == w) {
            memmove(&wg->members[i], &wg->members[i + 1],
                    (size_t)(wg->member_count - i - 1) * sizeof(void *));
            wg->member_count--;
            return;
        }
    }
}

static void grp_on_removed(void *ud, struct ext_workspace_group_handle_v1 *g) {
    WsGroup *wg = ud;
    WlBar *b = wg->bar;
    ext_workspace_group_handle_v1_destroy(g);
    memset(wg, 0, sizeof(*wg));
    wl_bar_mark_dirty(b);
}

static const struct ext_workspace_group_handle_v1_listener ws_group_listener = {
    .capabilities = grp_on_caps,
    .output_enter = grp_on_output_enter,
    .output_leave = grp_on_output_leave,
    .workspace_enter = grp_on_ws_enter,
    .workspace_leave = grp_on_ws_leave,
    .removed = grp_on_removed,
};

static void wsmgr_on_group(void *ud, struct ext_workspace_manager_v1 *m,
                           struct ext_workspace_group_handle_v1 *g) {
    (void)m;
    WlBar *b = ud;
    for (int i = 0; i < MAX_WS_GROUPS; i++) {
        if (!b->groups[i].in_use) {
            memset(&b->groups[i], 0, sizeof(b->groups[i]));
            b->groups[i].in_use = true;
            b->groups[i].handle = g;
            b->groups[i].bar = b;
            ext_workspace_group_handle_v1_add_listener(g, &ws_group_listener, &b->groups[i]);
            return;
        }
    }
    ext_workspace_group_handle_v1_destroy(g);
}

static void wsmgr_on_workspace(void *ud, struct ext_workspace_manager_v1 *m,
                               struct ext_workspace_handle_v1 *h) {
    (void)m;
    WlBar *b = ud;
    for (int i = 0; i < MAX_WS_OBJS; i++) {
        if (!b->ws_objs[i].in_use) {
            memset(&b->ws_objs[i], 0, sizeof(b->ws_objs[i]));
            b->ws_objs[i].in_use = true;
            b->ws_objs[i].handle = h;
            b->ws_objs[i].bar = b;
            ext_workspace_handle_v1_add_listener(h, &ws_handle_listener, &b->ws_objs[i]);
            return;
        }
    }
    ext_workspace_handle_v1_destroy(h);
}

static void wsmgr_on_done(void *ud, struct ext_workspace_manager_v1 *m) {
    (void)m;
    wl_bar_mark_dirty((WlBar *)ud);
}

static void wsmgr_on_finished(void *ud, struct ext_workspace_manager_v1 *m) {
    WlBar *b = ud;
    if (b->ws_mgr == m) {
        ext_workspace_manager_v1_destroy(m);
        b->ws_mgr = NULL;
    }
}

static const struct ext_workspace_manager_v1_listener ws_mgr_listener = {
    .workspace_group = wsmgr_on_group,
    .workspace = wsmgr_on_workspace,
    .done = wsmgr_on_done,
    .finished = wsmgr_on_finished,
};

/* ---------- Output Surface Lifecycle ---------- */

static void out_layer_cfg(void *ud, struct zwlr_layer_surface_v1 *ls,
                          uint32_t serial, uint32_t w, uint32_t h) {
    BarOutput *out = ud;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) out->logical_w = (int)w;
    if (h > 0) out->logical_h = (int)h;
    out->configured = true;
    out->dirty = true;
}

static void out_layer_closed(void *ud, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    BarOutput *out = ud;
    out->configured = false;
}

static const struct zwlr_layer_surface_v1_listener out_layer_listener = {
    .configure = out_layer_cfg,
    .closed = out_layer_closed,
};

static void out_frac_scale(void *ud, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    BarOutput *out = ud;
    if (scale >= 60 && scale <= 480 && out->scale_num != scale) {
        out->scale_num = scale;
        out->dirty = true;
    }
}

static const struct wp_fractional_scale_v1_listener out_frac_listener = {
    .preferred_scale = out_frac_scale,
};

static void output_create_surface(WlBar *b, BarOutput *out) {
    if (!b->compositor || !b->layer_shell || out->surface) return;
    out->surface = wl_compositor_create_surface(b->compositor);
    if (b->viewporter) out->viewport = wp_viewporter_get_viewport(b->viewporter, out->surface);
    if (b->frac_mgr) {
        out->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(b->frac_mgr, out->surface);
        wp_fractional_scale_v1_add_listener(out->frac_scale, &out_frac_listener, out);
    }
    out->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
        b->layer_shell, out->surface, out->wl_out,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP, "wlbar");
    zwlr_layer_surface_v1_set_anchor(out->layer_surf,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(out->layer_surf, 0, (uint32_t)BAR_TOTAL_H);
    zwlr_layer_surface_v1_set_exclusive_zone(out->layer_surf, (int32_t)BAR_TOTAL_H);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        out->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_add_listener(out->layer_surf, &out_layer_listener, out);
    wl_surface_commit(out->surface);
}

static void output_destroy(BarOutput *out) {
    if (!out->in_use) return;
    WlBar *b = out->bar;
    if (b->ptr_out == out) { b->ptr_out = NULL; b->ptr_surf = NULL; }
    for (int g = 0; g < MAX_WS_GROUPS; g++) {
        if (b->groups[g].in_use) grp_on_output_leave(&b->groups[g], b->groups[g].handle, out->wl_out);
    }
    shm_buf_free(&out->bufs[0]);
    shm_buf_free(&out->bufs[1]);
    if (out->frac_scale) wp_fractional_scale_v1_destroy(out->frac_scale);
    if (out->viewport) wp_viewport_destroy(out->viewport);
    if (out->layer_surf) zwlr_layer_surface_v1_destroy(out->layer_surf);
    if (out->surface) wl_surface_destroy(out->surface);
    if (out->wl_out) wl_output_destroy(out->wl_out);
    memset(out, 0, sizeof(*out));
}

static void render_output(WlBar *b, BarOutput *out) {
    if (!out->in_use || !out->configured || !out->dirty) return;
    if (out->logical_w <= 0 || out->logical_h <= 0) return;

    double scale = (double)out->scale_num / 120.0;
    int pw = (int)lround((double)out->logical_w * scale);
    int ph = (int)lround((double)out->logical_h * scale);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;

    ShmBuf *buf = !out->bufs[0].busy ? &out->bufs[0]
                : (!out->bufs[1].busy ? &out->bufs[1] : NULL);
    if (!buf || !shm_buf_ensure(b, buf, pw, ph)) return;

    BarSnap snap;
    memset(&snap, 0, sizeof(snap));
    snap.bt_battery = -1;
    if (b->cb.on_fill_snap) b->cb.on_fill_snap(b->ud, &snap);
    populate_output_workspaces(b, out, &snap);

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        buf->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    render_bar(b->renderer, cr, out->logical_w, out->logical_h, &snap,
               out->hov_kind, out->hov_sub, &out->layout);
    cairo_destroy(cr);
    cairo_surface_flush(surf);
    cairo_surface_destroy(surf);

    if (out->viewport) {
        wp_viewport_set_source(out->viewport, wl_fixed_from_int(0), wl_fixed_from_int(0),
                               wl_fixed_from_int(pw), wl_fixed_from_int(ph));
        wp_viewport_set_destination(out->viewport, out->logical_w, out->logical_h);
    }

    buf->busy = true;
    out->dirty = false;
    wl_surface_attach(out->surface, buf->wl_buf, 0, 0);
    wl_surface_damage_buffer(out->surface, 0, 0, pw, ph);
    wl_surface_commit(out->surface);
}

/* ---------- Floating DBusMenu Popup Overlay ---------- */

static void popup_layer_cfg(void *ud, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
    WlBar *b = ud;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) b->popup.logical_w = (int)w;
    if (h > 0) b->popup.logical_h = (int)h;
    b->popup.configured = true;
    b->popup.dirty = true;
}

static void popup_layer_closed(void *ud, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    wl_bar_hide_menu((WlBar *)ud);
}

static const struct zwlr_layer_surface_v1_listener popup_layer_listener = {
    .configure = popup_layer_cfg,
    .closed = popup_layer_closed,
};

static void popup_frac_scale(void *ud, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    WlBar *b = ud;
    if (scale >= 60 && scale <= 480 && b->popup.scale_num != scale) {
        b->popup.scale_num = scale;
        b->popup.dirty = true;
    }
}

static const struct wp_fractional_scale_v1_listener popup_frac_listener = {
    .preferred_scale = popup_frac_scale,
};

static void render_popup(WlBar *b) {
    MenuPopup *p = &b->popup;
    if (!p->open || !p->configured || !p->dirty) return;
    if (p->logical_w <= 0 || p->logical_h <= 0) return;

    render_menu_measure(b->renderer, &p->mv);
    double px = floor(p->anchor_x - p->mv.w * 0.5);
    if (px + p->mv.w > (double)p->logical_w - 6.0) px = (double)p->logical_w - p->mv.w - 6.0;
    if (px < 6.0) px = 6.0;
    double py = BAR_TOTAL_H + 6.0;
    if (py + p->mv.h > (double)p->logical_h - 6.0) py = fmax(6.0, (double)p->logical_h - p->mv.h - 6.0);
    p->px = px;
    p->py = py;

    double scale = (double)p->scale_num / 120.0;
    int pw = (int)lround((double)p->logical_w * scale);
    int ph = (int)lround((double)p->logical_h * scale);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;

    ShmBuf *buf = !p->bufs[0].busy ? &p->bufs[0]
                : (!p->bufs[1].busy ? &p->bufs[1] : NULL);
    if (!buf || !shm_buf_ensure(b, buf, pw, ph)) return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        buf->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_translate(cr, p->px, p->py);
    render_menu_draw(b->renderer, cr, &p->mv);
    cairo_destroy(cr);
    cairo_surface_flush(surf);
    cairo_surface_destroy(surf);

    if (p->viewport) {
        wp_viewport_set_source(p->viewport, wl_fixed_from_int(0), wl_fixed_from_int(0),
                               wl_fixed_from_int(pw), wl_fixed_from_int(ph));
        wp_viewport_set_destination(p->viewport, p->logical_w, p->logical_h);
    }

    buf->busy = true;
    p->dirty = false;
    wl_surface_attach(p->surface, buf->wl_buf, 0, 0);
    wl_surface_damage_buffer(p->surface, 0, 0, pw, ph);
    wl_surface_commit(p->surface);
}

void wl_bar_show_menu(WlBar *b, int tray_idx, double anchor_x, const MenuView *mv) {
    if (!b || !mv || mv->count <= 0 || !b->compositor || !b->layer_shell) return;
    wl_bar_hide_menu(b);

    MenuPopup *p = &b->popup;
    memset(p, 0, sizeof(*p));
    p->open = true;
    p->tray_idx = tray_idx;
    p->anchor_x = anchor_x;
    p->mv = *mv;
    p->scale_num = b->ptr_out ? b->ptr_out->scale_num : 120;
    p->dirty = true;

    struct wl_output *target_out = b->ptr_out ? b->ptr_out->wl_out : NULL;
    p->surface = wl_compositor_create_surface(b->compositor);
    if (b->viewporter) p->viewport = wp_viewporter_get_viewport(b->viewporter, p->surface);
    if (b->frac_mgr) {
        p->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(b->frac_mgr, p->surface);
        wp_fractional_scale_v1_add_listener(p->frac_scale, &popup_frac_listener, b);
    }
    p->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
        b->layer_shell, p->surface, target_out,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "wlbar-menu");
    zwlr_layer_surface_v1_set_anchor(p->layer_surf,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(p->layer_surf, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        p->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(p->layer_surf, &popup_layer_listener, b);
    wl_surface_commit(p->surface);
}

void wl_bar_update_menu(WlBar *b, const MenuView *mv) {
    if (!b || !b->popup.open || !mv) return;
    b->popup.mv = *mv;
    b->popup.dirty = true;
}

void wl_bar_hide_menu(WlBar *b) {
    if (!b || !b->popup.open) return;
    MenuPopup *p = &b->popup;
    if (b->ptr_surf == p->surface) b->ptr_surf = NULL;
    shm_buf_free(&p->bufs[0]);
    shm_buf_free(&p->bufs[1]);
    if (p->frac_scale) wp_fractional_scale_v1_destroy(p->frac_scale);
    if (p->viewport) wp_viewport_destroy(p->viewport);
    if (p->layer_surf) zwlr_layer_surface_v1_destroy(p->layer_surf);
    if (p->surface) wl_surface_destroy(p->surface);
    memset(p, 0, sizeof(*p));
}

bool wl_bar_menu_is_open(const WlBar *b) { return b && b->popup.open; }
MenuView *wl_bar_menu_view(WlBar *b) { return (b && b->popup.open) ? &b->popup.mv : NULL; }

/* ---------- Pointer & Keyboard ---------- */

static BarOutput *find_output_by_surface(WlBar *b, struct wl_surface *s) {
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (b->outputs[i].in_use && b->outputs[i].surface == s) return &b->outputs[i];
    }
    return NULL;
}

static void update_hover(WlBar *b) {
    if (b->popup.open && b->ptr_surf == b->popup.surface) {
        int hi = render_menu_hit(&b->popup.mv, b->ptr_x - b->popup.px, b->ptr_y - b->popup.py);
        if (hi != b->popup.mv.hover_idx) {
            b->popup.mv.hover_idx = hi;
            b->popup.dirty = true;
        }
        set_cursor_hand(b, hi >= 0);
        return;
    }
    if (b->ptr_out) {
        BarHit hit;
        PillKind nk = PILL_NONE;
        int nsub = -1;
        if (bar_layout_hit(&b->ptr_out->layout, b->ptr_x, b->ptr_y, &hit)) {
            nk = hit.kind;
            nsub = hit.sub_idx;
        }
        if (nk != b->ptr_out->hov_kind || nsub != b->ptr_out->hov_sub) {
            b->ptr_out->hov_kind = nk;
            b->ptr_out->hov_sub = nsub;
            b->ptr_out->dirty = true;
        }
        set_cursor_hand(b, nk != PILL_NONE);
    }
}

static void ptr_enter(void *ud, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p;
    WlBar *b = ud;
    b->ptr_surf = surf;
    b->ptr_out = find_output_by_surface(b, surf);
    b->ptr_enter_serial = serial;
    b->ptr_x = wl_fixed_to_double(sx);
    b->ptr_y = wl_fixed_to_double(sy);
    b->scroll_accum = 0.0;
    b->cursor_is_hand = true; /* force initial set */
    set_cursor_hand(b, false);
    update_hover(b);
}

static void ptr_leave(void *ud, struct wl_pointer *p, uint32_t serial, struct wl_surface *surf) {
    (void)p; (void)serial;
    WlBar *b = ud;
    BarOutput *out = find_output_by_surface(b, surf);
    if (out && (out->hov_kind != PILL_NONE || out->hov_sub != -1)) {
        out->hov_kind = PILL_NONE;
        out->hov_sub = -1;
        out->dirty = true;
    }
    if (b->popup.open && surf == b->popup.surface && b->popup.mv.hover_idx != -1) {
        b->popup.mv.hover_idx = -1;
        b->popup.dirty = true;
    }
    if (b->ptr_surf == surf) { b->ptr_surf = NULL; b->ptr_out = NULL; }
}

static void ptr_motion(void *ud, struct wl_pointer *p, uint32_t t, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)t;
    WlBar *b = ud;
    b->ptr_x = wl_fixed_to_double(sx);
    b->ptr_y = wl_fixed_to_double(sy);
    update_hover(b);
}

static void ptr_button(void *ud, struct wl_pointer *p, uint32_t serial,
                       uint32_t t, uint32_t button, uint32_t state) {
    (void)p; (void)serial; (void)t;
    WlBar *b = ud;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;

    if (b->popup.open && b->ptr_surf == b->popup.surface) {
        int hi = render_menu_hit(&b->popup.mv, b->ptr_x - b->popup.px, b->ptr_y - b->popup.py);
        if (hi >= 0 && button == BTN_LEFT) {
            if (b->cb.on_menu_activate) b->cb.on_menu_activate(b->ud, b->popup.tray_idx, hi);
        } else {
            wl_bar_hide_menu(b);
        }
        return;
    }

    if (b->popup.open) wl_bar_hide_menu(b);
    if (!b->ptr_out) return;

    BarHit hit;
    if (!bar_layout_hit(&b->ptr_out->layout, b->ptr_x, b->ptr_y, &hit)) return;

    int btn_idx = (button == BTN_LEFT) ? 0 : (button == BTN_MIDDLE ? 1 : (button == BTN_RIGHT ? 2 : -1));
    if (btn_idx < 0) return;

    if (hit.kind == PILL_WS_ITEM && btn_idx == 0) {
        BarSnap snap;
        memset(&snap, 0, sizeof(snap));
        populate_output_workspaces(b, b->ptr_out, &snap);
        if (hit.sub_idx >= 0 && hit.sub_idx < snap.ws_count && snap.ws[hit.sub_idx].handle) {
            wl_bar_activate_ws(b, snap.ws[hit.sub_idx].handle);
        }
        return;
    }

    if (b->cb.on_pill_click) b->cb.on_pill_click(b->ud, &hit, btn_idx, b->ptr_out->logical_w);
}

static void ptr_axis(void *ud, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t val) {
    (void)p; (void)t;
    WlBar *b = ud;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || !b->ptr_out) return;
    b->scroll_accum += wl_fixed_to_double(val);
    int dir = 0;
    if (b->scroll_accum <= -12.0) { dir = -1; b->scroll_accum = 0.0; }
    else if (b->scroll_accum >= 12.0) { dir = 1; b->scroll_accum = 0.0; }
    if (dir == 0) return;

    BarHit hit;
    if (!bar_layout_hit(&b->ptr_out->layout, b->ptr_x, b->ptr_y, &hit)) return;
    if (hit.kind == PILL_WS_ITEM) {
        int out_idx = (int)(b->ptr_out - b->outputs);
        wl_bar_cycle_ws(b, out_idx, dir);
        return;
    }
    if (b->cb.on_pill_scroll) b->cb.on_pill_scroll(b->ud, &hit, dir);
}

static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t s) { (void)d; (void)p; (void)a; (void)s; }
static void ptr_axis_v120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_rel(void *d, struct wl_pointer *p, uint32_t a, uint32_t dir) { (void)d; (void)p; (void)a; (void)dir; }

static const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_disc,
    .axis_value120 = ptr_axis_v120,
    .axis_relative_direction = ptr_axis_rel,
};

static void kbd_keymap(void *ud, struct wl_keyboard *k, uint32_t fmt, int fd, uint32_t sz) {
    (void)k;
    WlBar *b = ud;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    if (b->xkb_state) xkb_state_unref(b->xkb_state);
    if (b->xkb_keymap) xkb_keymap_unref(b->xkb_keymap);
    b->xkb_keymap = xkb_keymap_new_from_string(b->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
    munmap(map, sz);
    b->xkb_state = b->xkb_keymap ? xkb_state_new(b->xkb_keymap) : NULL;
}

static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *ks) {
    (void)d; (void)k; (void)s; (void)sf; (void)ks;
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)k; (void)s; (void)sf;
}
static void kbd_mods(void *ud, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp) {
    (void)k; (void)s;
    WlBar *b = ud;
    if (b->xkb_state) xkb_state_update_mask(b->xkb_state, dep, lat, lck, 0, 0, grp);
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d; (void)k; (void)r; (void)dl; }

static void kbd_key(void *ud, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)k; (void)s; (void)t;
    WlBar *b = ud;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !b->popup.open || !b->xkb_state) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(b->xkb_state, key + 8);
    if (sym == XKB_KEY_Escape) {
        wl_bar_hide_menu(b);
    } else if (sym == XKB_KEY_Down || sym == XKB_KEY_Up) {
        MenuView *mv = &b->popup.mv;
        if (mv->count <= 0) return;
        int step = (sym == XKB_KEY_Down) ? 1 : -1;
        int cur = mv->hover_idx;
        for (int tries = 0; tries < mv->count; tries++) {
            cur = (cur + step + mv->count) % mv->count;
            if (!mv->rows[cur].is_separator && mv->rows[cur].enabled) {
                mv->hover_idx = cur;
                b->popup.dirty = true;
                break;
            }
        }
    } else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && b->popup.mv.hover_idx >= 0) {
        if (b->cb.on_menu_activate) b->cb.on_menu_activate(b->ud, b->popup.tray_idx, b->popup.mv.hover_idx);
    }
}

static const struct wl_keyboard_listener kbd_listener = {
    .keymap = kbd_keymap,
    .enter = kbd_enter,
    .leave = kbd_leave,
    .key = kbd_key,
    .modifiers = kbd_mods,
    .repeat_info = kbd_repeat,
};

static void seat_caps(void *ud, struct wl_seat *seat, uint32_t caps) {
    WlBar *b = ud;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !b->pointer) {
        b->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(b->pointer, &ptr_listener, b);
        if (b->cursor_mgr && !b->cursor_dev) {
            b->cursor_dev = wp_cursor_shape_manager_v1_get_pointer(b->cursor_mgr, b->pointer);
        }
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !b->keyboard) {
        b->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(b->keyboard, &kbd_listener, b);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ---------- Registry ---------- */

static void reg_global(void *ud, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    WlBar *b = ud;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        b->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 5 ? ver : 5);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        b->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        b->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7);
        wl_seat_add_listener(b->seat, &seat_listener, b);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        b->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        b->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        b->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
        b->cursor_mgr = wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1);
    } else if (strcmp(iface, ext_workspace_manager_v1_interface.name) == 0) {
        b->ws_mgr = wl_registry_bind(reg, name, &ext_workspace_manager_v1_interface, 1);
        ext_workspace_manager_v1_add_listener(b->ws_mgr, &ws_mgr_listener, b);
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        for (int i = 0; i < MAX_OUTPUTS; i++) {
            if (!b->outputs[i].in_use) {
                BarOutput *out = &b->outputs[i];
                memset(out, 0, sizeof(*out));
                out->bar = b;
                out->in_use = true;
                out->global_name = name;
                out->scale_num = 120;
                out->hov_sub = -1;
                out->wl_out = wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4);
                /* If already initialized (monitor hotplug), create bar surface immediately */
                if (b->open && b->compositor && b->layer_shell) {
                    output_create_surface(b, out);
                }
                break;
            }
        }
    }
}

static void reg_remove(void *ud, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    WlBar *b = ud;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (b->outputs[i].in_use && b->outputs[i].global_name == name) {
            output_destroy(&b->outputs[i]);
            return;
        }
    }
}

static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

/* ---------- Public API ---------- */

WlBar *wl_bar_create(const Renderer *renderer, const WlBarCallbacks *cb, void *ud) {
    WlBar *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->renderer = renderer;
    if (cb) b->cb = *cb;
    b->ud = ud;
    b->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    b->display = wl_display_connect(NULL);
    if (!b->display) { wl_bar_destroy(b); return NULL; }

    b->registry = wl_display_get_registry(b->display);
    wl_registry_add_listener(b->registry, &reg_listener, b);
    wl_display_roundtrip(b->display);

    if (!b->compositor || !b->shm || !b->layer_shell) {
        wl_bar_destroy(b);
        return NULL;
    }
    if (b->cursor_mgr && b->pointer && !b->cursor_dev) {
        b->cursor_dev = wp_cursor_shape_manager_v1_get_pointer(b->cursor_mgr, b->pointer);
    }

    b->open = true;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (b->outputs[i].in_use) output_create_surface(b, &b->outputs[i]);
    }
    wl_display_roundtrip(b->display);
    return b;
}

void wl_bar_destroy(WlBar *b) {
    if (!b) return;
    wl_bar_hide_menu(b);
    for (int i = 0; i < MAX_OUTPUTS; i++) output_destroy(&b->outputs[i]);
    for (int i = 0; i < MAX_WS_OBJS; i++) {
        if (b->ws_objs[i].in_use && b->ws_objs[i].handle)
            ext_workspace_handle_v1_destroy(b->ws_objs[i].handle);
    }
    for (int i = 0; i < MAX_WS_GROUPS; i++) {
        if (b->groups[i].in_use && b->groups[i].handle)
            ext_workspace_group_handle_v1_destroy(b->groups[i].handle);
    }
    if (b->ws_mgr) ext_workspace_manager_v1_destroy(b->ws_mgr);
    if (b->cursor_dev) wp_cursor_shape_device_v1_destroy(b->cursor_dev);
    if (b->pointer) wl_pointer_destroy(b->pointer);
    if (b->keyboard) wl_keyboard_destroy(b->keyboard);
    if (b->cursor_mgr) wp_cursor_shape_manager_v1_destroy(b->cursor_mgr);
    if (b->frac_mgr) wp_fractional_scale_manager_v1_destroy(b->frac_mgr);
    if (b->viewporter) wp_viewporter_destroy(b->viewporter);
    if (b->layer_shell) zwlr_layer_shell_v1_destroy(b->layer_shell);
    if (b->seat) wl_seat_destroy(b->seat);
    if (b->shm) wl_shm_destroy(b->shm);
    if (b->compositor) wl_compositor_destroy(b->compositor);
    if (b->registry) wl_registry_destroy(b->registry);
    if (b->display) wl_display_disconnect(b->display);
    if (b->xkb_state) xkb_state_unref(b->xkb_state);
    if (b->xkb_keymap) xkb_keymap_unref(b->xkb_keymap);
    if (b->xkb_ctx) xkb_context_unref(b->xkb_ctx);
    free(b);
}

int wl_bar_get_fd(const WlBar *b) {
    return (b && b->display) ? wl_display_get_fd(b->display) : -1;
}

bool wl_bar_dispatch(WlBar *b) {
    if (!b || !b->display) return false;
    return wl_display_dispatch(b->display) >= 0;
}

void wl_bar_mark_dirty(WlBar *b) {
    if (!b) return;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (b->outputs[i].in_use) b->outputs[i].dirty = true;
    }
    if (b->popup.open) b->popup.dirty = true;
}

void wl_bar_render_if_needed(WlBar *b) {
    if (!b) return;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (b->outputs[i].in_use && b->outputs[i].dirty) render_output(b, &b->outputs[i]);
    }
    if (b->popup.open && b->popup.dirty) render_popup(b);
}

void wl_bar_flush(WlBar *b) {
    if (!b || !b->display) return;
    while (wl_display_flush(b->display) == -1 && errno == EAGAIN) {
        struct pollfd p = { .fd = wl_display_get_fd(b->display), .events = POLLOUT };
        poll(&p, 1, 50);
    }
}

void wl_bar_activate_ws(WlBar *b, void *ws_handle) {
    if (!b || !b->ws_mgr || !ws_handle) return;
    ext_workspace_handle_v1_activate((struct ext_workspace_handle_v1 *)ws_handle);
    ext_workspace_manager_v1_commit(b->ws_mgr);
}

void wl_bar_cycle_ws(WlBar *b, int output_idx, int dir) {
    if (!b || !b->ws_mgr || output_idx < 0 || output_idx >= MAX_OUTPUTS || !b->outputs[output_idx].in_use) return;
    BarSnap snap;
    memset(&snap, 0, sizeof(snap));
    populate_output_workspaces(b, &b->outputs[output_idx], &snap);

    int vis[MAX_WS_ITEMS];
    int nvis = 0, act_pos = -1;
    for (int i = 0; i < snap.ws_count; i++) {
        if (snap.ws[i].hidden) continue;
        if (snap.ws[i].active) act_pos = nvis;
        vis[nvis++] = i;
    }
    if (nvis < 2) return;
    int next = (act_pos < 0) ? 0 : (act_pos + (dir > 0 ? 1 : -1) + nvis) % nvis;
    wl_bar_activate_ws(b, snap.ws[vis[next]].handle);
}
