#define _GNU_SOURCE
#include "wl_layer.h"

#include "cursor-shape-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width;
    int height;
    bool busy;
} ShmBuf;

struct WlnLayer {
    WlnStore *store;
    WlnRender *render;
    WlnLayerCallbacks cb;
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

    struct wl_pointer *pointer;
    struct wp_cursor_shape_device_v1 *cursor_dev;

    /* Lazily created ONLY while n_visible > 0; destroyed immediately when idle! */
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surf;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    ShmBuf bufs[2];

    int logical_w;
    int logical_h;
    int target_w;
    int target_h;
    uint32_t scale_num; /* 120 = 1.0x, 150 = 1.25x */
    bool configured;
    bool dirty;
    bool alive;

    bool ptr_inside;
    uint32_t ptr_enter_serial;
    double ptr_x, ptr_y;
    bool cursor_is_hand;
    WlnHit cur_hover;
};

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

static bool shm_buf_ensure(WlnLayer *l, ShmBuf *b, int pw, int ph) {
    if (b->wl_buf && b->width == pw && b->height == ph) return true;
    shm_buf_free(b);
    if (pw < 1 || ph < 1 || !l->shm) return false;

    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("wlnotify-shm", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return false; }

    void *ptr = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) { close(fd); return false; }

    struct wl_shm_pool *pool = wl_shm_create_pool(l->shm, fd, (int)sz);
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

static void set_cursor_hand(WlnLayer *l, bool hand) {
    if (!l->cursor_dev || !l->ptr_inside || l->ptr_enter_serial == 0) return;
    if (l->cursor_is_hand == hand) return;
    l->cursor_is_hand = hand;
    wp_cursor_shape_device_v1_set_shape(
        l->cursor_dev, l->ptr_enter_serial,
        hand ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER
             : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
}

static bool hit_is_clickable(WlnLayer *l, WlnHit h) {
    if (h.kind == WLN_HIT_ACTION || h.kind == WLN_HIT_CLOSE) return true;
    if (h.kind == WLN_HIT_BODY) {
        WlnNotif *n = wln_store_visible_at(l->store, h.vis_idx);
        if (n && (n->has_default_action || n->usb_dev[0])) return true;
    }
    return false;
}

/* ---------- Frame Rendering ---------- */

static void render_frame(WlnLayer *l) {
    if (!l->surface || !l->configured || l->logical_w < 1 || l->logical_h < 1) return;

    int idx = !l->bufs[0].busy ? 0 : (!l->bufs[1].busy ? 1 : 0);
    ShmBuf *b = &l->bufs[idx];

    double scale = (l->scale_num > 0) ? ((double)l->scale_num / 120.0) : 1.0;
    int pw = (int)lround((double)l->logical_w * scale);
    int ph = (int)lround((double)l->logical_h * scale);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;

    if (!shm_buf_ensure(l, b, pw, ph)) return;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, (double)pw / (double)l->logical_w,
                    (double)ph / (double)l->logical_h);

    wln_render_draw(l->render, cr, l->store, l->scale_num, l->cur_hover);

    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    if (l->viewport) {
        wp_viewport_set_destination(l->viewport, l->logical_w, l->logical_h);
    } else {
        wl_surface_set_buffer_scale(l->surface, (int)lround(scale));
    }

    b->busy = true;
    wl_surface_attach(l->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(l->surface, 0, 0, pw, ph);
    wl_surface_commit(l->surface);
    l->dirty = false;
}

/* ---------- Surface Lazy Create / Destroy (0 KB Idle) ---------- */

static void surface_destroy(WlnLayer *l) {
    if (!l->surface) return;
    if (l->ptr_inside) {
        l->ptr_inside = false;
        l->ptr_enter_serial = 0;
        l->cursor_is_hand = false;
        l->cur_hover.kind = WLN_HIT_NONE;
        l->cur_hover.vis_idx = -1;
        l->cur_hover.action_idx = -1;
        if (l->cb.on_hover) l->cb.on_hover(l->ud, l->cur_hover);
    }
    if (l->layer_surf) { zwlr_layer_surface_v1_destroy(l->layer_surf); l->layer_surf = NULL; }
    if (l->viewport)   { wp_viewport_destroy(l->viewport);             l->viewport = NULL; }
    if (l->frac_scale) { wp_fractional_scale_v1_destroy(l->frac_scale); l->frac_scale = NULL; }
    wl_surface_destroy(l->surface);
    l->surface = NULL;

    shm_buf_free(&l->bufs[0]);
    shm_buf_free(&l->bufs[1]);
    l->logical_w = 0;
    l->logical_h = 0;
    l->target_w = 0;
    l->target_h = 0;
    l->configured = false;
    l->dirty = false;
}

static void on_frac_scale(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    WlnLayer *l = data;
    if (scale == 0 || scale == l->scale_num) return;
    l->scale_num = scale;
    if (l->configured && l->surface) render_frame(l);
}

static const struct wp_fractional_scale_v1_listener frac_listener = {
    .preferred_scale = on_frac_scale,
};

static void on_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                               uint32_t serial, uint32_t w, uint32_t h) {
    WlnLayer *l = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    l->logical_w = (w > 0) ? (int)w : l->target_w;
    l->logical_h = (h > 0) ? (int)h : l->target_h;
    l->configured = true;
    render_frame(l);
}

static void on_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    WlnLayer *l = data;
    surface_destroy(l);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = on_layer_configure,
    .closed    = on_layer_closed,
};

static bool surface_create(WlnLayer *l, int w, int h) {
    if (!l->compositor || !l->layer_shell) return false;
    l->surface = wl_compositor_create_surface(l->compositor);
    if (!l->surface) return false;

    if (l->viewporter) {
        l->viewport = wp_viewporter_get_viewport(l->viewporter, l->surface);
    }
    if (l->frac_mgr) {
        l->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(l->frac_mgr, l->surface);
        wp_fractional_scale_v1_add_listener(l->frac_scale, &frac_listener, l);
    }

    l->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
        l->layer_shell, l->surface, NULL,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP, "wlnotify");
    if (!l->layer_surf) {
        surface_destroy(l);
        return false;
    }

    zwlr_layer_surface_v1_set_anchor(
        l->layer_surf,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(l->layer_surf, 0, WLN_MARGIN_R, WLN_MARGIN_B, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(l->layer_surf, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        l->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_size(l->layer_surf, (uint32_t)w, (uint32_t)h);
    zwlr_layer_surface_v1_add_listener(l->layer_surf, &layer_listener, l);

    l->target_w = w;
    l->target_h = h;
    l->configured = false;
    l->dirty = true;
    wl_surface_commit(l->surface);
    return true;
}

/* ---------- Pointer Events ---------- */

static void update_hover_at(WlnLayer *l, double px, double py) {
    l->ptr_x = px;
    l->ptr_y = py;
    WlnHit h = wln_render_hit_test(l->render, l->store, px, py);
    set_cursor_hand(l, hit_is_clickable(l, h));
    if (h.kind != l->cur_hover.kind || h.vis_idx != l->cur_hover.vis_idx ||
        h.action_idx != l->cur_hover.action_idx) {
        l->cur_hover = h;
        if (l->cb.on_hover) l->cb.on_hover(l->ud, h);
    }
}

static void on_ptr_enter(void *data, struct wl_pointer *p, uint32_t serial,
                         struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p;
    WlnLayer *l = data;
    if (surf != l->surface) return;
    l->ptr_inside = true;
    l->ptr_enter_serial = serial;
    l->cursor_is_hand = false;
    update_hover_at(l, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}

static void on_ptr_leave(void *data, struct wl_pointer *p, uint32_t serial,
                         struct wl_surface *surf) {
    (void)p; (void)serial; (void)surf;
    WlnLayer *l = data;
    if (!l->ptr_inside) return;
    l->ptr_inside = false;
    l->ptr_enter_serial = 0;
    l->cursor_is_hand = false;
    WlnHit none = { WLN_HIT_NONE, -1, -1 };
    l->cur_hover = none;
    if (l->cb.on_hover) l->cb.on_hover(l->ud, none);
}

static void on_ptr_motion(void *data, struct wl_pointer *p, uint32_t time,
                          wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)time;
    WlnLayer *l = data;
    if (!l->ptr_inside) return;
    update_hover_at(l, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}

static void on_ptr_button(void *data, struct wl_pointer *p, uint32_t serial,
                          uint32_t time, uint32_t button, uint32_t state) {
    (void)p; (void)serial; (void)time;
    WlnLayer *l = data;
    if (!l->ptr_inside || state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    WlnHit h = wln_render_hit_test(l->render, l->store, l->ptr_x, l->ptr_y);
    if (h.kind != WLN_HIT_NONE && l->cb.on_click) {
        l->cb.on_click(l->ud, h, button);
    }
}

static void on_ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t; (void)a; (void)v;
}
static void on_ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void on_ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void on_ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void on_ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t dsc) { (void)d; (void)p; (void)a; (void)dsc; }
static void on_ptr_axis_v120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void on_ptr_axis_rel_dir(void *d, struct wl_pointer *p, uint32_t a, uint32_t dir) { (void)d; (void)p; (void)a; (void)dir; }

static const struct wl_pointer_listener ptr_listener = {
    .enter                   = on_ptr_enter,
    .leave                   = on_ptr_leave,
    .motion                  = on_ptr_motion,
    .button                  = on_ptr_button,
    .axis                    = on_ptr_axis,
    .frame                   = on_ptr_frame,
    .axis_source             = on_ptr_axis_source,
    .axis_stop               = on_ptr_axis_stop,
    .axis_discrete           = on_ptr_axis_discrete,
    .axis_value120           = on_ptr_axis_v120,
    .axis_relative_direction = on_ptr_axis_rel_dir,
};

/* ---------- Seat & Registry ---------- */

static void on_seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    WlnLayer *l = data;
    bool has_ptr = (caps & WL_SEAT_CAPABILITY_POINTER) != 0;
    if (has_ptr && !l->pointer) {
        l->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(l->pointer, &ptr_listener, l);
        if (l->cursor_mgr && !l->cursor_dev) {
            l->cursor_dev = wp_cursor_shape_manager_v1_get_pointer(l->cursor_mgr, l->pointer);
        }
    } else if (!has_ptr && l->pointer) {
        if (l->cursor_dev) { wp_cursor_shape_device_v1_destroy(l->cursor_dev); l->cursor_dev = NULL; }
        wl_pointer_release(l->pointer);
        l->pointer = NULL;
    }
}

static void on_seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }

static const struct wl_seat_listener seat_listener = {
    .capabilities = on_seat_caps,
    .name         = on_seat_name,
};

static void on_reg_global(void *data, struct wl_registry *reg, uint32_t name,
                          const char *iface, uint32_t ver) {
    WlnLayer *l = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        l->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        l->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        l->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7);
        wl_seat_add_listener(l->seat, &seat_listener, l);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        l->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        l->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        l->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
        l->cursor_mgr = wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1);
        if (l->pointer && !l->cursor_dev) {
            l->cursor_dev = wp_cursor_shape_manager_v1_get_pointer(l->cursor_mgr, l->pointer);
        }
    }
}

static void on_reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }

static const struct wl_registry_listener reg_listener = {
    .global        = on_reg_global,
    .global_remove = on_reg_remove,
};

/* ---------- Public API ---------- */

WlnLayer *wln_layer_create(WlnStore *store, WlnRender *render,
                           WlnLayerCallbacks cb, void *ud) {
    WlnLayer *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    l->store = store;
    l->render = render;
    l->cb = cb;
    l->ud = ud;
    l->scale_num = 120;
    l->cur_hover.vis_idx = -1;
    l->cur_hover.action_idx = -1;

    l->display = wl_display_connect(NULL);
    if (!l->display) {
        fprintf(stderr, "wlnotify: failed to connect to Wayland display\n");
        free(l);
        return NULL;
    }
    l->registry = wl_display_get_registry(l->display);
    wl_registry_add_listener(l->registry, &reg_listener, l);
    wl_display_roundtrip(l->display);
    wl_display_roundtrip(l->display);

    if (!l->compositor || !l->shm || !l->layer_shell) {
        fprintf(stderr, "wlnotify: missing required Wayland globals (compositor/shm/wlr-layer-shell)\n");
        wln_layer_destroy(l);
        return NULL;
    }
    l->alive = true;
    return l;
}

void wln_layer_destroy(WlnLayer *l) {
    if (!l) return;
    surface_destroy(l);
    if (l->cursor_dev)  wp_cursor_shape_device_v1_destroy(l->cursor_dev);
    if (l->pointer)     wl_pointer_release(l->pointer);
    if (l->cursor_mgr)  wp_cursor_shape_manager_v1_destroy(l->cursor_mgr);
    if (l->frac_mgr)    wp_fractional_scale_manager_v1_destroy(l->frac_mgr);
    if (l->viewporter)  wp_viewporter_destroy(l->viewporter);
    if (l->layer_shell) zwlr_layer_shell_v1_destroy(l->layer_shell);
    if (l->seat)        wl_seat_destroy(l->seat);
    if (l->shm)         wl_shm_destroy(l->shm);
    if (l->compositor)  wl_compositor_destroy(l->compositor);
    if (l->registry)    wl_registry_destroy(l->registry);
    if (l->display)     wl_display_disconnect(l->display);
    free(l);
}

int wln_layer_get_fd(WlnLayer *l) {
    return (l && l->display) ? wl_display_get_fd(l->display) : -1;
}

bool wln_layer_prepare_read(WlnLayer *l) {
    if (!l || !l->display) return false;
    while (wl_display_prepare_read(l->display) != 0) {
        if (wl_display_dispatch_pending(l->display) < 0) {
            l->alive = false;
            return false;
        }
    }
    if (wl_display_flush(l->display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(l->display);
        l->alive = false;
        return false;
    }
    return true;
}

void wln_layer_cancel_read(WlnLayer *l) {
    if (!l || !l->display) return;
    wl_display_cancel_read(l->display);
}

void wln_layer_dispatch(WlnLayer *l) {
    if (!l || !l->display) return;
    if (wl_display_read_events(l->display) < 0) {
        l->alive = false;
        return;
    }
    if (wl_display_dispatch_pending(l->display) < 0) {
        l->alive = false;
    }
}

void wln_layer_flush(WlnLayer *l) {
    if (!l || !l->display) return;
    if (wl_display_flush(l->display) < 0 && errno != EAGAIN) {
        l->alive = false;
    }
}

bool wln_layer_is_alive(const WlnLayer *l) {
    return l && l->alive;
}

void wln_layer_sync(WlnLayer *l, WlnHit hover) {
    if (!l) return;
    l->cur_hover = hover;
    int nvis = wln_store_visible_count(l->store);
    if (nvis <= 0) {
        surface_destroy(l);
        wln_layer_flush(l);
        return;
    }
    int w = WLN_TOAST_W;
    int h = wln_render_stack_height(nvis);

    if (!l->surface) {
        surface_create(l, w, h);
    } else if (w != l->target_w || h != l->target_h) {
        l->target_w = w;
        l->target_h = h;
        zwlr_layer_surface_v1_set_size(l->layer_surf, (uint32_t)w, (uint32_t)h);
        wl_surface_commit(l->surface);
    } else if (l->configured) {
        render_frame(l);
    }
    wln_layer_flush(l);
}

void wln_layer_redraw(WlnLayer *l, WlnHit hover) {
    if (!l) return;
    l->cur_hover = hover;
    if (l->surface && l->configured) {
        render_frame(l);
        wln_layer_flush(l);
    }
}
