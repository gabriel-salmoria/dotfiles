#define _GNU_SOURCE
#include "wl_win.h"
#include "cursor-shape-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-compose.h>

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width;
    int height;
    bool busy;
} ShmBuf;

typedef struct {
    struct wl_data_offer *offer;
    bool has_text;
} OfferState;

#define MAX_WL_OUTPUTS 8
typedef struct {
    uint32_t name;
    struct wl_output *output;
    WlWin *win;
} TrackedOutput;

struct WlWin {
    WlWinCallbacks cb;
    void *ud;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_data_device_manager *data_mgr;
    struct wl_data_device *data_dev;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *deco_mgr;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;
    struct wp_cursor_shape_manager_v1 *cursor_mgr;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surf;
    struct xdg_toplevel *toplevel;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    struct wp_cursor_shape_device_v1 *cursor_dev;

    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;
    struct xkb_compose_table *compose_tbl;
    struct xkb_compose_state *compose_st;
    uint32_t cur_kbd_group;
    char cur_kbd_name[64];

    TrackedOutput outputs[MAX_WL_OUTPUTS];
    int n_outputs;
    bool ready;

    int repeat_fd;
    int repeat_rate;
    int repeat_delay;
    uint32_t repeat_keycode;
    bool repeat_active;

    ShmBuf bufs[2];
    int logical_w;
    int logical_h;
    int pending_w;
    int pending_h;
    uint32_t pending_serial;
    bool has_pending_serial;
    uint32_t scale_num; /* 120 = 1.0x */
    bool configured;
    bool open;
    bool needs_redraw;
    bool animating;
    double last_frame_sec;
    struct wl_callback *frame_cb;

    double ptr_x, ptr_y;
    double pending_axis_y;
    bool has_pending_axis;
    uint32_t pending_axis_source;
    uint32_t ptr_enter_serial;
    uint32_t last_input_serial;
    uint32_t last_btn;
    uint32_t last_click_ms;
    double last_click_x, last_click_y;
    WlCursorKind cur_cursor;

    struct wl_data_source *clip_src;
    char *clip_text;
    OfferState *sel_offer;
};

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}

static bool mod_active(WlWin *w, const char *name) {
    return w->xkb_state && xkb_state_mod_name_is_active(w->xkb_state, name, XKB_STATE_MODS_EFFECTIVE) > 0;
}

static void shm_buf_free(ShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static void on_buf_release(void *data, struct wl_buffer *wl_buf) {
    (void)wl_buf;
    ((ShmBuf *)data)->busy = false;
}

static const struct wl_buffer_listener buf_listener = { .release = on_buf_release };

static bool shm_buf_ensure(WlWin *w, ShmBuf *b, int pw, int ph) {
    if (b->wl_buf && b->width == pw && b->height == ph) return true;
    shm_buf_free(b);

    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("wlset-shm", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return false; }

    void *ptr = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) { close(fd); return false; }

    struct wl_shm_pool *pool = wl_shm_create_pool(w->shm, fd, (int)sz);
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

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t t) {
    (void)t;
    WlWin *w = data;
    wl_callback_destroy(cb);
    if (w->frame_cb == cb) w->frame_cb = NULL;
    if (w->animating && w->cb.on_frame) {
        double now = now_sec();
        double dt = (w->last_frame_sec > 0.0) ? (now - w->last_frame_sec) : (1.0 / 60.0);
        if (dt < 0.001) dt = 0.001;
        if (dt > 0.05) dt = 0.05;
        w->last_frame_sec = now;
        if (w->cb.on_frame(w, dt, w->ud)) {
            w->needs_redraw = true;
        } else {
            w->animating = false;
            w->last_frame_sec = 0.0;
        }
    }
    if (w->needs_redraw) wl_win_maybe_render(w);
}

static const struct wl_callback_listener frame_listener = { .done = on_frame_done };

void wl_win_set_animating(WlWin *w, bool animating) {
    if (!w) return;
    if (animating && !w->animating) {
        w->last_frame_sec = now_sec();
        w->needs_redraw = true;
    }
    w->animating = animating;
    if (!animating) w->last_frame_sec = 0.0;
}

void wl_win_maybe_render(WlWin *w) {
    if (!w || !w->configured || !w->open) return;
    bool must_commit_cfg = w->has_pending_serial;
    if (!must_commit_cfg && ((!w->needs_redraw && !w->animating) || w->frame_cb)) return;
    if (w->logical_w <= 0 || w->logical_h <= 0) return;

    if (must_commit_cfg && w->frame_cb) {
        wl_callback_destroy(w->frame_cb);
        w->frame_cb = NULL;
    }

    double scale = (double)w->scale_num / 120.0;
    int pw = (int)lround((double)w->logical_w * scale);
    int ph = (int)lround((double)w->logical_h * scale);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;

    ShmBuf *b = NULL;
    for (int i = 0; i < 2; i++) {
        if (!w->bufs[i].busy) { b = &w->bufs[i]; break; }
    }
    if (!b) return;
    if (!shm_buf_ensure(w, b, pw, ph)) return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);

    if (w->cb.on_draw) {
        w->cb.on_draw(w, cr, w->logical_w, w->logical_h, scale, w->ud);
    }

    cairo_destroy(cr);
    cairo_surface_flush(surf);
    cairo_surface_destroy(surf);

    if (w->has_pending_serial) {
        xdg_surface_ack_configure(w->xdg_surf, w->pending_serial);
        xdg_surface_set_window_geometry(w->xdg_surf, 0, 0, w->logical_w, w->logical_h);
        w->has_pending_serial = false;
    }

    if (w->viewport) {
        wp_viewport_set_source(w->viewport, wl_fixed_from_int(0), wl_fixed_from_int(0),
                               wl_fixed_from_int(pw), wl_fixed_from_int(ph));
        wp_viewport_set_destination(w->viewport, w->logical_w, w->logical_h);
    }

    struct wl_region *opaque = wl_compositor_create_region(w->compositor);
    wl_region_add(opaque, 0, 0, w->logical_w, w->logical_h);
    wl_surface_set_opaque_region(w->surface, opaque);
    wl_region_destroy(opaque);

    b->busy = true;
    w->needs_redraw = false;
    w->frame_cb = wl_surface_frame(w->surface);
    wl_callback_add_listener(w->frame_cb, &frame_listener, w);

    wl_surface_attach(w->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(w->surface, 0, 0, pw, ph);
    wl_surface_commit(w->surface);
}

void wl_win_set_cursor(WlWin *w, WlCursorKind kind) {
    if (!w || !w->cursor_dev || w->ptr_enter_serial == 0) return;
    if (w->cur_cursor == kind) return;
    w->cur_cursor = kind;
    enum wp_cursor_shape_device_v1_shape shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    switch (kind) {
    case CURSOR_DEFAULT:    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT; break;
    case CURSOR_POINTER:    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER; break;
    case CURSOR_TEXT:       shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT; break;
    case CURSOR_COL_RESIZE: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COL_RESIZE; break;
    case CURSOR_GRAB:       shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB; break;
    case CURSOR_GRABBING:   shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING; break;
    }
    wp_cursor_shape_device_v1_set_shape(w->cursor_dev, w->ptr_enter_serial, shape);
}

static void ptr_enter(void *data, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)surf;
    WlWin *w = data;
    w->ptr_enter_serial = serial;
    w->ptr_x = wl_fixed_to_double(sx);
    w->ptr_y = wl_fixed_to_double(sy);
    w->cur_cursor = (WlCursorKind)-1;
    wl_win_set_cursor(w, CURSOR_DEFAULT);
    if (w->cb.on_motion) {
        w->cb.on_motion(w, w->ptr_x, w->ptr_y,
                        mod_active(w, XKB_MOD_NAME_CTRL), mod_active(w, XKB_MOD_NAME_SHIFT), w->ud);
    }
}

static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surf) {
    (void)p; (void)serial; (void)surf;
    WlWin *w = data;
    if (w->cb.on_leave) w->cb.on_leave(w, w->ud);
}

static void ptr_motion(void *data, struct wl_pointer *p, uint32_t t, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)t;
    WlWin *w = data;
    w->ptr_x = wl_fixed_to_double(sx);
    w->ptr_y = wl_fixed_to_double(sy);
    if (w->cb.on_motion) {
        w->cb.on_motion(w, w->ptr_x, w->ptr_y,
                        mod_active(w, XKB_MOD_NAME_CTRL), mod_active(w, XKB_MOD_NAME_SHIFT), w->ud);
    }
}

static void ptr_button(void *data, struct wl_pointer *p, uint32_t serial,
                       uint32_t t, uint32_t button, uint32_t state) {
    (void)p; (void)t;
    WlWin *w = data;
    w->last_input_serial = serial;
    bool pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
    bool is_dbl = false;
    if (pressed) {
        uint32_t ms = now_ms();
        if (button == w->last_btn && (ms - w->last_click_ms) <= 380 &&
            fabs(w->ptr_x - w->last_click_x) <= 6.0 && fabs(w->ptr_y - w->last_click_y) <= 6.0) {
            is_dbl = true;
            w->last_click_ms = 0;
        } else {
            w->last_btn = button;
            w->last_click_ms = ms;
            w->last_click_x = w->ptr_x;
            w->last_click_y = w->ptr_y;
        }
    }
    if (w->cb.on_button) {
        w->cb.on_button(w, w->ptr_x, w->ptr_y, button, pressed, is_dbl,
                        mod_active(w, XKB_MOD_NAME_CTRL),
                        mod_active(w, XKB_MOD_NAME_SHIFT),
                        mod_active(w, XKB_MOD_NAME_ALT), w->ud);
    }
}

static void ptr_axis(void *data, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t val) {
    (void)p; (void)t;
    WlWin *w = data;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        w->pending_axis_y += wl_fixed_to_double(val);
        w->has_pending_axis = true;
    }
}

static void ptr_frame(void *data, struct wl_pointer *p) {
    (void)p;
    WlWin *w = data;
    if (w->has_pending_axis && w->cb.on_scroll) {
        bool is_touchpad = (w->pending_axis_source == WL_POINTER_AXIS_SOURCE_FINGER ||
                            w->pending_axis_source == WL_POINTER_AXIS_SOURCE_CONTINUOUS);
        double dy = w->pending_axis_y;
        w->pending_axis_y = 0.0;
        w->has_pending_axis = false;
        w->pending_axis_source = WL_POINTER_AXIS_SOURCE_WHEEL;
        w->cb.on_scroll(w, w->ptr_x, w->ptr_y, dy, is_touchpad,
                        mod_active(w, XKB_MOD_NAME_CTRL), w->ud);
    }
}

static void ptr_axis_source(void *data, struct wl_pointer *p, uint32_t s) {
    (void)p;
    ((WlWin *)data)->pending_axis_source = s;
}
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t s) { (void)d; (void)p; (void)a; (void)s; }
static void ptr_axis_v120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_rel_dir(void *d, struct wl_pointer *p, uint32_t a, uint32_t dir) { (void)d; (void)p; (void)a; (void)dir; }

static const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_source,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
    .axis_value120 = ptr_axis_v120,
    .axis_relative_direction = ptr_axis_rel_dir,
};

static void stop_repeat(WlWin *w) {
    if (!w->repeat_active) return;
    w->repeat_active = false;
    struct itimerspec its = {0};
    timerfd_settime(w->repeat_fd, 0, &its, NULL);
}

static void dispatch_keycode(WlWin *w, uint32_t xkb_code) {
    if (!w->xkb_state || !w->cb.on_key) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(w->xkb_state, xkb_code);
    char utf8[32] = {0};

    bool ctrl = mod_active(w, XKB_MOD_NAME_CTRL);
    bool shift = mod_active(w, XKB_MOD_NAME_SHIFT);
    bool alt = mod_active(w, XKB_MOD_NAME_ALT);

    if (w->compose_st && !ctrl && !alt) {
        enum xkb_compose_feed_result fr = xkb_compose_state_feed(w->compose_st, sym);
        if (fr == XKB_COMPOSE_FEED_ACCEPTED) {
            enum xkb_compose_status st = xkb_compose_state_get_status(w->compose_st);
            if (st == XKB_COMPOSE_COMPOSING) {
                return; /* dead key waiting for next key */
            } else if (st == XKB_COMPOSE_COMPOSED) {
                sym = xkb_compose_state_get_one_sym(w->compose_st);
                xkb_compose_state_get_utf8(w->compose_st, utf8, sizeof(utf8));
                xkb_compose_state_reset(w->compose_st);
                w->cb.on_key(w, sym, utf8, ctrl, shift, alt, w->ud);
                return;
            } else if (st == XKB_COMPOSE_CANCELLED) {
                xkb_compose_state_reset(w->compose_st);
                return;
            }
        }
    }

    xkb_state_key_get_utf8(w->xkb_state, xkb_code, utf8, sizeof(utf8));
    w->cb.on_key(w, sym, utf8, ctrl, shift, alt, w->ud);
}

static void update_layout_name(WlWin *w, uint32_t grp, bool notify) {
    w->cur_kbd_group = grp;
    const char *ln = (w->xkb_keymap && grp < xkb_keymap_num_layouts(w->xkb_keymap))
                         ? xkb_keymap_layout_get_name(w->xkb_keymap, grp)
                         : "";
    if (!ln) ln = "";
    snprintf(w->cur_kbd_name, sizeof(w->cur_kbd_name), "%s", ln);
    if (notify && w->ready && w->cb.on_kbd_layout) {
        w->cb.on_kbd_layout(w, grp, w->cur_kbd_name, w->ud);
    }
}

static void kbd_keymap(void *data, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)k;
    WlWin *w = data;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;

    if (w->xkb_state) xkb_state_unref(w->xkb_state);
    if (w->xkb_keymap) xkb_keymap_unref(w->xkb_keymap);
    w->xkb_keymap = xkb_keymap_new_from_string(w->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
    munmap(map, sz);
    if (w->xkb_keymap) {
        w->xkb_state = xkb_state_new(w->xkb_keymap);
        update_layout_name(w, w->cur_kbd_group, true);
    }
}

static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) {
    (void)d; (void)k; (void)s; (void)sf; (void)keys;
}
static void kbd_leave(void *data, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)k; (void)s; (void)sf;
    WlWin *w = data;
    stop_repeat(w);
    if (w->compose_st) xkb_compose_state_reset(w->compose_st);
}

static void kbd_key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
    (void)k; (void)t;
    WlWin *w = data;
    w->last_input_serial = serial;
    uint32_t xkb_code = key + 8;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        dispatch_keycode(w, xkb_code);
        if (w->xkb_keymap && xkb_keymap_key_repeats(w->xkb_keymap, xkb_code) && w->repeat_rate > 0) {
            w->repeat_keycode = xkb_code;
            w->repeat_active = true;
            struct itimerspec its = {0};
            its.it_value.tv_sec = w->repeat_delay / 1000;
            its.it_value.tv_nsec = (long)(w->repeat_delay % 1000) * 1000000L;
            long period_ns = 1000000000L / w->repeat_rate;
            its.it_interval.tv_sec = period_ns / 1000000000L;
            its.it_interval.tv_nsec = period_ns % 1000000000L;
            timerfd_settime(w->repeat_fd, 0, &its, NULL);
        }
    } else {
        if (w->repeat_active && w->repeat_keycode == xkb_code) stop_repeat(w);
    }
}

static void kbd_mods(void *data, struct wl_keyboard *k, uint32_t s,
                     uint32_t dep, uint32_t lat, uint32_t loc, uint32_t grp) {
    (void)k; (void)s;
    WlWin *w = data;
    if (w->xkb_state) xkb_state_update_mask(w->xkb_state, dep, lat, loc, 0, 0, grp);
    if (grp != w->cur_kbd_group || !w->cur_kbd_name[0]) {
        update_layout_name(w, grp, true);
    }
}

static void kbd_repeat_info(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay) {
    (void)k;
    WlWin *w = data;
    w->repeat_rate = rate > 0 ? rate : 25;
    w->repeat_delay = delay > 0 ? delay : 350;
}

static const struct wl_keyboard_listener kbd_listener = {
    .keymap = kbd_keymap,
    .enter = kbd_enter,
    .leave = kbd_leave,
    .key = kbd_key,
    .modifiers = kbd_mods,
    .repeat_info = kbd_repeat_info,
};

void wl_win_handle_repeat(WlWin *w) {
    if (!w || w->repeat_fd < 0) return;
    uint64_t exp = 0;
    if (read(w->repeat_fd, &exp, sizeof(exp)) > 0 && w->repeat_active) {
        dispatch_keycode(w, w->repeat_keycode);
    }
}

static void write_fd_str(int fd, const char *s) {
    if (!s) { close(fd); return; }
    size_t len = strlen(s), off = 0;
    while (off < len) {
        ssize_t w = write(fd, s + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += (size_t)w;
    }
    close(fd);
}

static void clip_src_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void clip_src_send(void *data, struct wl_data_source *src, const char *mime, int32_t fd) {
    (void)src; (void)mime;
    write_fd_str(fd, ((WlWin *)data)->clip_text);
}
static void clip_src_cancelled(void *data, struct wl_data_source *src) {
    WlWin *w = data;
    wl_data_source_destroy(src);
    if (w->clip_src == src) w->clip_src = NULL;
}
static void src_noop_drop(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void src_noop_fin(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void src_noop_act(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }

static const struct wl_data_source_listener clip_src_listener = {
    .target = clip_src_target,
    .send = clip_src_send,
    .cancelled = clip_src_cancelled,
    .dnd_drop_performed = src_noop_drop,
    .dnd_finished = src_noop_fin,
    .action = src_noop_act,
};

static void offer_on_offer(void *data, struct wl_data_offer *o, const char *mime) {
    (void)o;
    OfferState *os = data;
    if (strcmp(mime, "text/plain;charset=utf-8") == 0 || strcmp(mime, "text/plain") == 0)
        os->has_text = true;
}
static void offer_src_actions(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static void offer_action(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }

static const struct wl_data_offer_listener offer_listener = {
    .offer = offer_on_offer,
    .source_actions = offer_src_actions,
    .action = offer_action,
};

static void destroy_offer(OfferState **slot) {
    if (*slot) {
        if ((*slot)->offer) wl_data_offer_destroy((*slot)->offer);
        free(*slot);
        *slot = NULL;
    }
}

static char *read_offer_mime(WlWin *w, struct wl_data_offer *offer, const char *mime) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return NULL;
    wl_data_offer_receive(offer, mime, pfd[1]);
    close(pfd[1]);
    wl_display_flush(w->display);

    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) { close(pfd[0]); return NULL; }

    struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
    while (poll(&pf, 1, 400) > 0) {
        if (len + 1024 >= cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
        ssize_t n = read(pfd[0], buf + len, cap - len - 1);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(pfd[0]);
    buf[len] = '\0';
    return buf;
}

static void dd_data_offer(void *data, struct wl_data_device *dd, struct wl_data_offer *id) {
    (void)data; (void)dd;
    OfferState *os = calloc(1, sizeof(*os));
    if (!os) return;
    os->offer = id;
    wl_data_offer_add_listener(id, &offer_listener, os);
}
static void dd_enter(void *data, struct wl_data_device *dd, uint32_t serial,
                     struct wl_surface *surf, wl_fixed_t x, wl_fixed_t y,
                     struct wl_data_offer *id) {
    (void)data; (void)dd; (void)surf; (void)x; (void)y;
    if (id) {
        wl_data_offer_accept(id, serial, NULL);
        OfferState *os = wl_data_offer_get_user_data(id);
        destroy_offer(&os);
    }
}
static void dd_leave(void *d, struct wl_data_device *dd) { (void)d; (void)dd; }
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)dd; (void)t; (void)x; (void)y;
}
static void dd_drop(void *d, struct wl_data_device *dd) { (void)d; (void)dd; }
static void dd_selection(void *data, struct wl_data_device *dd, struct wl_data_offer *id) {
    (void)dd;
    WlWin *w = data;
    destroy_offer(&w->sel_offer);
    if (id) w->sel_offer = wl_data_offer_get_user_data(id);
}

static const struct wl_data_device_listener dd_listener = {
    .data_offer = dd_data_offer,
    .enter = dd_enter,
    .leave = dd_leave,
    .motion = dd_motion,
    .drop = dd_drop,
    .selection = dd_selection,
};

void wl_win_set_clipboard_text(WlWin *w, const char *text) {
    if (!w || !w->data_mgr || !w->data_dev || !text) return;
    if (w->clip_src) { wl_data_source_destroy(w->clip_src); w->clip_src = NULL; }
    free(w->clip_text);
    w->clip_text = strdup(text);

    w->clip_src = wl_data_device_manager_create_data_source(w->data_mgr);
    wl_data_source_add_listener(w->clip_src, &clip_src_listener, w);
    wl_data_source_offer(w->clip_src, "text/plain;charset=utf-8");
    wl_data_source_offer(w->clip_src, "text/plain");
    wl_data_device_set_selection(w->data_dev, w->clip_src, w->last_input_serial);
}

char *wl_win_get_clipboard_text(WlWin *w) {
    if (!w) return NULL;
    if (w->clip_src && w->clip_text) return strdup(w->clip_text);
    if (!w->sel_offer || !w->sel_offer->has_text) return NULL;
    return read_offer_mime(w, w->sel_offer->offer, "text/plain;charset=utf-8");
}

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    WlWin *w = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !w->pointer) {
        w->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(w->pointer, &ptr_listener, w);
        if (w->cursor_mgr && !w->cursor_dev) {
            w->cursor_dev = wp_cursor_shape_manager_v1_get_pointer(w->cursor_mgr, w->pointer);
        }
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !w->keyboard) {
        w->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(w->keyboard, &kbd_listener, w);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

static void out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                     int32_t sub, const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)mk; (void)md; (void)tr;
}
static void out_mode(void *d, struct wl_output *o, uint32_t fl, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)fl; (void)w; (void)h; (void)r;
}
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static void out_name(void *d, struct wl_output *o, const char *n) { (void)d; (void)o; (void)n; }
static void out_desc(void *d, struct wl_output *o, const char *desc) { (void)d; (void)o; (void)desc; }
static void out_done(void *data, struct wl_output *o) {
    (void)o;
    TrackedOutput *to = data;
    if (to && to->win && to->win->ready && to->win->cb.on_outputs_changed) {
        to->win->cb.on_outputs_changed(to->win, to->win->ud);
    }
}
static const struct wl_output_listener output_listener = {
    .geometry = out_geom, .mode = out_mode, .done = out_done,
    .scale = out_scale, .name = out_name, .description = out_desc,
};

static void wm_base_ping(void *d, struct xdg_wm_base *wm, uint32_t serial) {
    (void)d;
    xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener wm_base_listener = { .ping = wm_base_ping };

static void xdg_surf_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    (void)xs;
    WlWin *w = data;
    w->pending_serial = serial;
    w->has_pending_serial = true;
    bool changed = false;
    if (w->pending_w > 0 && w->pending_h > 0 &&
        (w->pending_w != w->logical_w || w->pending_h != w->logical_h)) {
        w->logical_w = w->pending_w;
        w->logical_h = w->pending_h;
        changed = true;
    }
    w->configured = true;
    w->needs_redraw = true;
    if (changed && w->cb.on_resize) {
        w->cb.on_resize(w, w->logical_w, w->logical_h, (double)w->scale_num / 120.0, w->ud);
    }
}
static const struct xdg_surface_listener xdg_surf_listener = { .configure = xdg_surf_configure };

static void toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t width, int32_t height, struct wl_array *states) {
    (void)tl; (void)states;
    WlWin *w = data;
    if (width > 0 && height > 0) {
        w->pending_w = width;
        w->pending_h = height;
    }
}
static void toplevel_close(void *data, struct xdg_toplevel *tl) {
    (void)tl;
    WlWin *w = data;
    if (w->cb.on_close && !w->cb.on_close(w, w->ud)) return;
    w->open = false;
}
static void toplevel_configure_bounds(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h) { (void)d; (void)tl; (void)w; (void)h; }
static void toplevel_wm_caps(void *d, struct xdg_toplevel *tl, struct wl_array *c) { (void)d; (void)tl; (void)c; }

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
    .configure_bounds = toplevel_configure_bounds,
    .wm_capabilities = toplevel_wm_caps,
};

static void frac_preferred_scale(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    WlWin *w = data;
    if (scale >= 60 && scale <= 480 && w->scale_num != scale) {
        w->scale_num = scale;
        w->needs_redraw = true;
        if (w->cb.on_resize) {
            w->cb.on_resize(w, w->logical_w, w->logical_h, (double)w->scale_num / 120.0, w->ud);
        }
    }
}
static const struct wp_fractional_scale_v1_listener frac_listener = { .preferred_scale = frac_preferred_scale };

static void deco_configure(void *d, struct zxdg_toplevel_decoration_v1 *deco, uint32_t mode) {
    (void)d; (void)deco; (void)mode;
}
static const struct zxdg_toplevel_decoration_v1_listener deco_listener = { .configure = deco_configure };

static void reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    WlWin *w = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        w->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 5 ? ver : 5);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        w->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        w->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7);
        wl_seat_add_listener(w->seat, &seat_listener, w);
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        if (w->n_outputs < MAX_WL_OUTPUTS) {
            TrackedOutput *to = &w->outputs[w->n_outputs++];
            to->name = name;
            to->win = w;
            to->output = wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4);
            wl_output_add_listener(to->output, &output_listener, to);
        }
    } else if (strcmp(iface, wl_data_device_manager_interface.name) == 0) {
        w->data_mgr = wl_registry_bind(reg, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        w->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 5 ? ver : 5);
        xdg_wm_base_add_listener(w->wm_base, &wm_base_listener, w);
    } else if (strcmp(iface, zxdg_decoration_manager_v1_interface.name) == 0) {
        w->deco_mgr = wl_registry_bind(reg, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        w->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        w->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
        w->cursor_mgr = wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1);
    }
}

static void reg_remove(void *data, struct wl_registry *r, uint32_t name) {
    (void)r;
    WlWin *w = data;
    for (int i = 0; i < w->n_outputs; i++) {
        if (w->outputs[i].name == name) {
            if (w->outputs[i].output) wl_output_destroy(w->outputs[i].output);
            for (int j = i; j < w->n_outputs - 1; j++) {
                w->outputs[j] = w->outputs[j + 1];
                if (w->outputs[j].output) wl_output_set_user_data(w->outputs[j].output, &w->outputs[j]);
            }
            w->n_outputs--;
            if (w->ready && w->cb.on_outputs_changed) {
                w->cb.on_outputs_changed(w, w->ud);
            }
            break;
        }
    }
}
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

WlWin *wl_win_create(const char *app_id, const char *title, int init_w, int init_h,
                     const WlWinCallbacks *cb, void *ud) {
    WlWin *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    if (cb) w->cb = *cb;
    w->ud = ud;
    w->logical_w = init_w;
    w->logical_h = init_h;
    w->scale_num = 120;
    w->open = true;
    w->repeat_rate = 33;
    w->repeat_delay = 250;
    w->repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    w->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (w->xkb_ctx) {
        const char *loc = getenv("LC_ALL");
        if (!loc || !*loc) loc = getenv("LC_CTYPE");
        if (!loc || !*loc) loc = getenv("LANG");
        if (!loc || !*loc) loc = "en_US.UTF-8";
        w->compose_tbl = xkb_compose_table_new_from_locale(w->xkb_ctx, loc, XKB_COMPOSE_COMPILE_NO_FLAGS);
        if (w->compose_tbl) {
            w->compose_st = xkb_compose_state_new(w->compose_tbl, XKB_COMPOSE_STATE_NO_FLAGS);
        }
    }

    w->display = wl_display_connect(NULL);
    if (!w->display) { wl_win_destroy(w); return NULL; }

    w->registry = wl_display_get_registry(w->display);
    wl_registry_add_listener(w->registry, &reg_listener, w);
    wl_display_roundtrip(w->display);

    if (!w->compositor || !w->shm || !w->wm_base) { wl_win_destroy(w); return NULL; }

    if (w->data_mgr && w->seat) {
        w->data_dev = wl_data_device_manager_get_data_device(w->data_mgr, w->seat);
        wl_data_device_add_listener(w->data_dev, &dd_listener, w);
    }
    if (w->cursor_mgr && w->pointer && !w->cursor_dev) {
        w->cursor_dev = wp_cursor_shape_manager_v1_get_pointer(w->cursor_mgr, w->pointer);
    }

    w->surface = wl_compositor_create_surface(w->compositor);
    if (w->viewporter) w->viewport = wp_viewporter_get_viewport(w->viewporter, w->surface);
    if (w->frac_mgr) {
        w->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(w->frac_mgr, w->surface);
        wp_fractional_scale_v1_add_listener(w->frac_scale, &frac_listener, w);
    }

    w->xdg_surf = xdg_wm_base_get_xdg_surface(w->wm_base, w->surface);
    xdg_surface_add_listener(w->xdg_surf, &xdg_surf_listener, w);
    w->toplevel = xdg_surface_get_toplevel(w->xdg_surf);
    xdg_toplevel_add_listener(w->toplevel, &toplevel_listener, w);
    xdg_toplevel_set_app_id(w->toplevel, app_id ? app_id : "wlset");
    xdg_toplevel_set_title(w->toplevel, title ? title : "Settings");
    xdg_toplevel_set_min_size(w->toplevel, 720, 480);

    if (w->deco_mgr) {
        w->deco = zxdg_decoration_manager_v1_get_toplevel_decoration(w->deco_mgr, w->toplevel);
        zxdg_toplevel_decoration_v1_add_listener(w->deco, &deco_listener, w);
        zxdg_toplevel_decoration_v1_set_mode(w->deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }

    wl_surface_commit(w->surface);
    wl_display_roundtrip(w->display);
    w->ready = true;
    return w;
}

void wl_win_destroy(WlWin *w) {
    if (!w) return;
    if (w->frame_cb) wl_callback_destroy(w->frame_cb);
    shm_buf_free(&w->bufs[0]);
    shm_buf_free(&w->bufs[1]);
    if (w->clip_src) wl_data_source_destroy(w->clip_src);
    destroy_offer(&w->sel_offer);
    free(w->clip_text);

    for (int i = 0; i < w->n_outputs; i++) {
        if (w->outputs[i].output) wl_output_destroy(w->outputs[i].output);
    }
    if (w->deco) zxdg_toplevel_decoration_v1_destroy(w->deco);
    if (w->toplevel) xdg_toplevel_destroy(w->toplevel);
    if (w->xdg_surf) xdg_surface_destroy(w->xdg_surf);
    if (w->frac_scale) wp_fractional_scale_v1_destroy(w->frac_scale);
    if (w->viewport) wp_viewport_destroy(w->viewport);
    if (w->surface) wl_surface_destroy(w->surface);
    if (w->cursor_dev) wp_cursor_shape_device_v1_destroy(w->cursor_dev);
    if (w->data_dev) wl_data_device_destroy(w->data_dev);
    if (w->pointer) wl_pointer_destroy(w->pointer);
    if (w->keyboard) wl_keyboard_destroy(w->keyboard);
    if (w->cursor_mgr) wp_cursor_shape_manager_v1_destroy(w->cursor_mgr);
    if (w->frac_mgr) wp_fractional_scale_manager_v1_destroy(w->frac_mgr);
    if (w->viewporter) wp_viewporter_destroy(w->viewporter);
    if (w->deco_mgr) zxdg_decoration_manager_v1_destroy(w->deco_mgr);
    if (w->wm_base) xdg_wm_base_destroy(w->wm_base);
    if (w->data_mgr) wl_data_device_manager_destroy(w->data_mgr);
    if (w->seat) wl_seat_destroy(w->seat);
    if (w->shm) wl_shm_destroy(w->shm);
    if (w->compositor) wl_compositor_destroy(w->compositor);
    if (w->registry) wl_registry_destroy(w->registry);
    if (w->display) wl_display_disconnect(w->display);

    if (w->compose_st) xkb_compose_state_unref(w->compose_st);
    if (w->compose_tbl) xkb_compose_table_unref(w->compose_tbl);
    if (w->xkb_state) xkb_state_unref(w->xkb_state);
    if (w->xkb_keymap) xkb_keymap_unref(w->xkb_keymap);
    if (w->xkb_ctx) xkb_context_unref(w->xkb_ctx);
    if (w->repeat_fd >= 0) close(w->repeat_fd);
    free(w);
}

int wl_win_get_fd(const WlWin *w) { return (w && w->display) ? wl_display_get_fd(w->display) : -1; }
int wl_win_get_repeat_fd(const WlWin *w) { return w ? w->repeat_fd : -1; }
bool wl_win_is_open(const WlWin *w) { return w && w->open; }
void wl_win_close(WlWin *w) { if (w) w->open = false; }
int wl_win_width(const WlWin *w) { return w ? w->logical_w : 0; }
int wl_win_height(const WlWin *w) { return w ? w->logical_h : 0; }
double wl_win_scale(const WlWin *w) { return w ? (double)w->scale_num / 120.0 : 1.0; }
uint32_t wl_win_kbd_group(const WlWin *w) { return w ? w->cur_kbd_group : 0; }
const char *wl_win_kbd_layout_name(const WlWin *w) { return w ? w->cur_kbd_name : ""; }
bool wl_win_mod_super(const WlWin *w) {
    return w && w->xkb_state && xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0;
}

void wl_win_set_title(WlWin *w, const char *title) {
    if (w && w->toplevel && title) xdg_toplevel_set_title(w->toplevel, title);
}
void wl_win_request_redraw(WlWin *w) { if (w) w->needs_redraw = true; }

void wl_win_flush(WlWin *w) {
    if (!w || !w->display) return;
    while (wl_display_flush(w->display) == -1 && errno == EAGAIN) {
        struct pollfd p = { .fd = wl_display_get_fd(w->display), .events = POLLOUT };
        poll(&p, 1, 50);
    }
}

bool wl_win_dispatch(WlWin *w) {
    if (!w || !w->display) return false;
    if (wl_display_dispatch(w->display) < 0) return false;
    return w->open;
}
