/*
 * wl_card.h — Shared pure-Wayland layer-shell card engine for zero-overhead desktop widgets.
 *
 * Stack: wayland-client + wayland-cursor + wlr-layer-shell + wp-viewporter +
 *        wp-fractional-scale + Cairo + FreeType + xkbcommon.
 * ZERO GTK, ZERO GLib, ZERO Pango, ZERO Fontconfig, 0 MB idle.
 *
 * Features:
 *   - Semantic colors & geometry loaded at runtime from ~/.config/wl-widgets/theme.conf
 *   - 100% opaque OLED surfaces, half-pixel-aligned hairline borders, cap-height optical centering
 *   - Shared single-popover PID lockfile ($XDG_RUNTIME_DIR/wl-popover.pid):
 *       re-clicking same pill+mode toggles closed; clicking any other pill switches in 1 click
 *   - Live cursor-X pill anchoring via 1-frame transparent probe + Waybar click-through input region
 *   - Unified quiet surface_hover row/button fills, UTF-8 ellipsis truncation, inset knob sliders
 */

#ifndef WL_CARD_H
#define WL_CARD_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <cairo-ft.h>
#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define WL_BAR_HEIGHT 30.0

typedef struct {
    double r, g, b, a;
} WlColor;

typedef enum {
    WL_ANCHOR_CENTER = 0,
    WL_ANCHOR_TOP_CENTER,
    WL_ANCHOR_TOP_RIGHT,
    WL_ANCHOR_TOP_CURSOR, /* centers horizontally under the Waybar click X, clamped to screen */
    WL_ANCHOR_BOTTOM_CENTER, /* stateless OSD pill near bottom center */
} WlAnchorMode;

typedef enum {
    WL_ALIGN_LEFT = 0,
    WL_ALIGN_CENTER,
    WL_ALIGN_RIGHT,
} WlTextAlign;

typedef struct {
    WlColor bg;
    WlColor surface;
    WlColor surface_hover;
    WlColor border;
    WlColor border_hover;
    WlColor fg;
    WlColor fg_bright;
    WlColor muted;
    WlColor accent;
    WlColor accent_fg;
    WlColor warn;
    WlColor backdrop;

    double radius;
    double popover_radius;
    double inner_radius;
    double border_width;

    char font_regular[PATH_MAX];
    char font_bold[PATH_MAX];
} WlTheme;

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width;
    int height;
    bool busy;
} WlShmBuf;

typedef struct WlCard WlCard;

typedef struct {
    void (*on_draw)(WlCard *card, cairo_t *cr, void *ud);
    void (*on_click)(WlCard *card, double cx, double cy, uint32_t button, void *ud);
    void (*on_release)(WlCard *card, double cx, double cy, uint32_t button, void *ud);
    bool (*on_motion)(WlCard *card, double cx, double cy, void *ud);
    void (*on_scroll)(WlCard *card, double cx, double cy, double delta_y, void *ud);
    void (*on_key)(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud);
    void (*on_before_loop)(WlCard *card, void *ud);
    void (*on_tick)(WlCard *card, void *ud);
    void (*on_extra_fd)(WlCard *card, void *ud);
} WlCardCallbacks;

struct WlCard {
    const char *app_name;
    const char *mode_tag;   /* e.g. "compact", "full", "power" for smart single-popover toggle */
    WlAnchorMode anchor;
    WlAnchorMode last_rendered_anchor;
    bool has_rendered;
    double top_offset;      /* logical px from top edge (default 36.0 — 4px under bar, above window) */
    double right_offset;    /* logical px edge margin (default 6.0) */
    bool has_cursor_anchor;
    double cursor_anchor_x;
    bool bar_passthrough_applied;
    bool passive_osd;        /* click-through, no keyboard grab, separate wl-osd.pid lock */
    bool fullscreen_overlay; /* full-monitor interactive overlay (e.g. shotpick); keeps bar clickable */
    bool no_outside_dismiss; /* keep open on outside clicks (e.g. shotdraw editor) */
    bool use_crosshair;      /* use crosshair as default cursor when not hovering buttons */

    double card_w;
    double card_h;
    double card_x;
    double card_y;

    WlTheme theme;
    WlCardCallbacks cb;
    void *ud;

    /* Wayland state */
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;

    struct wl_surface *cursor_surface;
    struct wl_cursor_theme *cursor_theme;
    struct wl_cursor *cursor_default;
    struct wl_cursor *cursor_pointer;
    struct wl_cursor *cursor_crosshair;
    bool cursor_is_pointer;
    uint32_t pointer_enter_serial;

    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;

    WlShmBuf bufs[2];
    int logical_w;
    int logical_h;
    uint32_t scale_num; /* 120 = 1.0x, 150 = 1.25x */
    bool configured;
    bool needs_redraw;
    double pointer_x;
    double pointer_y;
    bool pointer_down;
    uint32_t pointer_btn;

    /* FreeType + Cairo fonts */
    FT_Library ft_lib;
    FT_Face ft_bold;
    FT_Face ft_reg;
    cairo_font_face_t *font_bold;
    cairo_font_face_t *font_reg;

    char pid_file[PATH_MAX];
    bool own_pid;
    bool bench_mode;
    double t_start_ms;
    int tick_ms;
    bool has_extra_fd;
    int extra_fd;
};

static volatile sig_atomic_t wl_card_running = 1;

static void wl_card_handle_sig(int sig) {
    (void)sig;
    wl_card_running = 0;
}

static inline double wl_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static inline void wl_card_quit(WlCard *card) {
    (void)card;
    wl_card_running = 0;
}

static inline void wl_card_redraw(WlCard *card) {
    card->needs_redraw = true;
}

static inline void wl_card_compute_pos(WlCard *card) {
    double margin = card->right_offset > 0 ? card->right_offset : 6.0;
    if (card->anchor == WL_ANCHOR_TOP_CENTER) {
        card->card_x = floor(((double)card->logical_w - card->card_w) * 0.5);
        card->card_y = floor(card->top_offset);
    } else if (card->anchor == WL_ANCHOR_TOP_CURSOR && card->has_cursor_anchor) {
        double cx = floor(card->cursor_anchor_x - card->card_w * 0.5);
        double max_x = (double)card->logical_w - card->card_w - margin;
        if (cx > max_x) cx = max_x;
        if (cx < margin) cx = margin;
        card->card_x = floor(cx);
        card->card_y = floor(card->top_offset);
    } else if (card->anchor == WL_ANCHOR_TOP_RIGHT || card->anchor == WL_ANCHOR_TOP_CURSOR) {
        card->card_x = floor((double)card->logical_w - card->card_w - margin);
        card->card_y = floor(card->top_offset);
    } else if (card->anchor == WL_ANCHOR_BOTTOM_CENTER) {
        card->card_x = floor(((double)card->logical_w - card->card_w) * 0.5);
        card->card_y = floor((double)card->logical_h - card->card_h - 56.0);
    } else {
        card->card_x = floor(((double)card->logical_w - card->card_w) * 0.5);
        card->card_y = floor(((double)card->logical_h - card->card_h) * 0.5);
    }
    if (card->card_x < margin) card->card_x = margin;
    if (card->card_y < margin) card->card_y = margin;
}

static inline void wl_card_set_size(WlCard *card, double w, double h) {
    card->card_w = w;
    card->card_h = h;
    if (card->configured) wl_card_compute_pos(card);
    card->needs_redraw = true;
}

static inline double wl_card_radius(const WlCard *card) {
    return (card->anchor == WL_ANCHOR_CENTER) ? card->theme.radius : card->theme.popover_radius;
}

static inline void wl_card_apply_bar_passthrough(WlCard *card) {
    if (!card->compositor || !card->surface || card->logical_w <= 0 || card->logical_h <= 0) return;
    if (card->fullscreen_overlay) {
        wl_surface_set_input_region(card->surface, NULL); /* full screen incl. Waybar */
        card->bar_passthrough_applied = true;
        return;
    }
    struct wl_region *reg = wl_compositor_create_region(card->compositor);
    if (!card->passive_osd) {
        int bar_h = (int)WL_BAR_HEIGHT;
        if (card->logical_h > bar_h) {
            wl_region_add(reg, 0, bar_h, card->logical_w, card->logical_h - bar_h);
        }
    }
    wl_surface_set_input_region(card->surface, reg);
    wl_region_destroy(reg);
    card->bar_passthrough_applied = true;
}

/* ---------- Theme loader ---------- */

static inline bool wl_parse_hex_color(const char *s, WlColor *out) {
    if (!s) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    size_t len = 0;
    while (s[len] && isxdigit((unsigned char)s[len])) len++;
    if (len != 6 && len != 8) return false;

    unsigned int v = (unsigned int)strtoul(s, NULL, 16);
    if (len == 6) {
        out->r = ((v >> 16) & 0xff) / 255.0;
        out->g = ((v >> 8) & 0xff) / 255.0;
        out->b = (v & 0xff) / 255.0;
        out->a = 1.0;
    } else {
        out->r = ((v >> 24) & 0xff) / 255.0;
        out->g = ((v >> 16) & 0xff) / 255.0;
        out->b = ((v >> 8) & 0xff) / 255.0;
        out->a = (v & 0xff) / 255.0;
    }
    return true;
}

static inline void wl_theme_defaults(WlTheme *t) {
    wl_parse_hex_color("#09090b",   &t->bg);
    wl_parse_hex_color("#141417",   &t->surface);
    wl_parse_hex_color("#1c1c22",   &t->surface_hover);
    wl_parse_hex_color("#27272a",   &t->border);
    wl_parse_hex_color("#e4e4e7",   &t->border_hover);
    wl_parse_hex_color("#e4e4e7",   &t->fg);
    wl_parse_hex_color("#fafafa",   &t->fg_bright);
    wl_parse_hex_color("#71717a",   &t->muted);
    wl_parse_hex_color("#f472b6",   &t->accent);
    wl_parse_hex_color("#09090b",   &t->accent_fg);
    wl_parse_hex_color("#fde68a",   &t->warn);
    wl_parse_hex_color("#00000000", &t->backdrop);
    t->radius = 12.0;
    t->popover_radius = 10.0;
    t->inner_radius = 6.0;
    t->border_width = 1.0;
    snprintf(t->font_regular, sizeof(t->font_regular),
             "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf");
    snprintf(t->font_bold, sizeof(t->font_bold),
             "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf");
}

static inline void wl_theme_load(WlTheme *t) {
    wl_theme_defaults(t);
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    if (xdg && xdg[0]) {
        snprintf(path, sizeof(path), "%s/wl-widgets/theme.conf", xdg);
    } else if (home && home[0]) {
        snprintf(path, sizeof(path), "%s/.config/wl-widgets/theme.conf", home);
    } else {
        return;
    }
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#' || *p == ';') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;

        char *ke = key + strlen(key);
        while (ke > key && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*val && isspace((unsigned char)*val)) val++;
        char *ve = val + strlen(val);
        while (ve > val && isspace((unsigned char)ve[-1])) *--ve = '\0';

        if (strcmp(key, "bg") == 0)                 wl_parse_hex_color(val, &t->bg);
        else if (strcmp(key, "surface") == 0)       wl_parse_hex_color(val, &t->surface);
        else if (strcmp(key, "surface_hover") == 0) wl_parse_hex_color(val, &t->surface_hover);
        else if (strcmp(key, "border") == 0)        wl_parse_hex_color(val, &t->border);
        else if (strcmp(key, "border_hover") == 0)  wl_parse_hex_color(val, &t->border_hover);
        else if (strcmp(key, "fg") == 0)            wl_parse_hex_color(val, &t->fg);
        else if (strcmp(key, "fg_bright") == 0)     wl_parse_hex_color(val, &t->fg_bright);
        else if (strcmp(key, "muted") == 0)         wl_parse_hex_color(val, &t->muted);
        else if (strcmp(key, "accent") == 0)        wl_parse_hex_color(val, &t->accent);
        else if (strcmp(key, "accent_fg") == 0)     wl_parse_hex_color(val, &t->accent_fg);
        else if (strcmp(key, "warn") == 0)          wl_parse_hex_color(val, &t->warn);
        else if (strcmp(key, "backdrop") == 0)      wl_parse_hex_color(val, &t->backdrop);
        else if (strcmp(key, "radius") == 0)        t->radius = atof(val);
        else if (strcmp(key, "popover_radius") == 0) t->popover_radius = atof(val);
        else if (strcmp(key, "inner_radius") == 0)  t->inner_radius = atof(val);
        else if (strcmp(key, "border_width") == 0)  t->border_width = atof(val);
        else if (strcmp(key, "font_regular") == 0)  snprintf(t->font_regular, sizeof(t->font_regular), "%s", val);
        else if (strcmp(key, "font_bold") == 0)     snprintf(t->font_bold, sizeof(t->font_bold), "%s", val);
    }
    fclose(f);
}

/* ---------- Drawing helpers ---------- */

static inline void wl_set_color(cairo_t *cr, WlColor c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static inline void wl_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (w < 0.0) w = 0.0;
    if (h < 0.0) h = 0.0;
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    if (r < 0.0) r = 0.0;
    double deg = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * deg, 0 * deg);
    cairo_arc(cr, x + w - r, y + h - r, r, 0 * deg, 90 * deg);
    cairo_arc(cr, x + r, y + h - r, r, 90 * deg, 180 * deg);
    cairo_arc(cr, x + r, y + r, r, 180 * deg, 270 * deg);
    cairo_close_path(cr);
}

static inline void wl_select_font(WlCard *card, cairo_t *cr, double size, bool bold) {
    cairo_font_face_t *ff = bold ? card->font_bold : card->font_reg;
    if (!ff) ff = card->font_bold;
    if (ff) {
        cairo_set_font_face(cr, ff);
    } else {
        cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                               bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    }
    cairo_set_font_size(cr, size);
}

static inline double wl_snap_px(const WlCard *card, double v) {
    double s = (card->scale_num > 0) ? ((double)card->scale_num / 120.0) : 1.0;
    return round(v * s) / s;
}

/* Cap-height optically centered text */
static inline double wl_draw_text(WlCard *card, cairo_t *cr, const char *text,
                                  double x, double y, double size, bool bold,
                                  WlColor col, WlTextAlign align) {
    wl_select_font(card, cr, size, bold);
    cairo_text_extents_t ext, cap;
    cairo_text_extents(cr, text, &ext);
    cairo_text_extents(cr, "H", &cap);

    double dx = x;
    if (align == WL_ALIGN_CENTER) dx = x - ext.x_advance * 0.5;
    else if (align == WL_ALIGN_RIGHT) dx = x - ext.x_advance;
    double cap_h = (-cap.y_bearing > 1.0) ? -cap.y_bearing : size * 0.72;
    double dy = y + cap_h * 0.5;

    wl_set_color(cr, col);
    cairo_move_to(cr, wl_snap_px(card, dx), wl_snap_px(card, dy));
    cairo_show_text(cr, text);
    return ext.x_advance;
}

/* Glyph-ink optically centered single icon (Nerd Font / symbol) */
static inline void wl_draw_icon(WlCard *card, cairo_t *cr, const char *glyph,
                                double cx, double cy, double size, bool bold, WlColor col) {
    wl_select_font(card, cr, size, bold);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, glyph, &ext);
    double dx = cx - (ext.x_bearing + ext.width * 0.5);
    double dy = cy - (ext.y_bearing + ext.height * 0.5);
    wl_set_color(cr, col);
    cairo_move_to(cr, wl_snap_px(card, dx), wl_snap_px(card, dy));
    cairo_show_text(cr, glyph);
}

/* UTF-8 safe ellipsis truncation (no mid-glyph slicing) */
static inline void wl_draw_text_ellipsis(WlCard *card, cairo_t *cr, const char *text,
                                         double x, double y, double max_w, double size,
                                         bool bold, WlColor col) {
    if (!text || !text[0] || max_w <= 6.0) return;
    wl_select_font(card, cr, size, bold);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    if (ext.x_advance <= max_w) {
        wl_draw_text(card, cr, text, x, y, size, bold, col, WL_ALIGN_LEFT);
        return;
    }

    char buf[256];
    size_t len = strlen(text);
    if (len > sizeof(buf) - 5) len = sizeof(buf) - 5;
    while (len > 0) {
        /* Step back over UTF-8 continuation bytes */
        len--;
        while (len > 0 && (((unsigned char)text[len] & 0xc0) == 0x80)) len--;
        memcpy(buf, text, len);
        /* Trim trailing space before ellipsis */
        size_t tlen = len;
        while (tlen > 0 && buf[tlen - 1] == ' ') tlen--;
        memcpy(buf + tlen, "…", 4); /* 3 UTF-8 bytes + NUL */
        cairo_text_extents(cr, buf, &ext);
        if (ext.x_advance <= max_w || len == 0) {
            wl_draw_text(card, cr, buf, x, y, size, bold, col, WL_ALIGN_LEFT);
            return;
        }
    }
}

static inline void wl_draw_divider(WlCard *card, cairo_t *cr, double x, double y, double w) {
    (void)x; (void)w;
    wl_set_color(cr, card->theme.border);
    cairo_set_line_width(cr, 1.0);
    double py = floor(y) + 0.5;
    cairo_move_to(cr, 1.0, py);
    cairo_line_to(cr, card->card_w - 1.0, py);
    cairo_stroke(cr);
}

static inline void wl_draw_dot(cairo_t *cr, double cx, double cy, double r, WlColor col) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, r, 0, 2.0 * M_PI);
    wl_set_color(cr, col);
    cairo_fill(cr);
}

/* Unified quiet hover/selection fill (matches fuzzel & Waybar #workspaces) */
static inline void wl_draw_row_bg(WlCard *card, cairo_t *cr, double x, double y,
                                  double w, double h, bool hot) {
    if (!hot) return;
    wl_rounded_rect(cr, x, y, w, h, card->theme.inner_radius);
    wl_set_color(cr, card->theme.surface_hover);
    cairo_fill(cr);
}

/* Quiet compact icon button (24x24 default) */
static inline void wl_draw_icon_btn(WlCard *card, cairo_t *cr, const char *glyph,
                                    double x, double y, double sz, double gsize,
                                    bool hovered, bool active) {
    const WlTheme *t = &card->theme;
    if (hovered) {
        wl_rounded_rect(cr, x, y, sz, sz, card->theme.inner_radius);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    WlColor col = active ? t->accent : (hovered ? t->fg_bright : t->muted);
    wl_draw_icon(card, cr, glyph, x + sz * 0.5, y + sz * 0.5, gsize, false, col);
}

/* Calm active indicator: solid white dot ONLY when active (zero hollow fake-radio rings) */
static inline void wl_draw_status_dot(WlCard *card, cairo_t *cr, double cx, double cy, bool active) {
    if (!active) return;
    wl_draw_dot(cr, cx, cy, 3.0, card->theme.fg_bright);
}

/* Knob slider with inset knob travel so the knob never overhangs track ends */
static inline void wl_draw_slider(WlCard *card, cairo_t *cr, double x, double y,
                                  double w, double h, double frac, bool muted, bool hot) {
    const WlTheme *t = &card->theme;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double cy = y + h * 0.5;
    double draw_f = muted ? 0.0 : frac;
    double kr = hot ? 5.5 : 4.8;
    double pad = 5.5;
    double tx = x + pad;
    double tw = w - 2.0 * pad;
    if (tw < 10.0) { tx = x; tw = w; }

    wl_rounded_rect(cr, tx, cy - 2.0, tw, 4.0, 2.0);
    wl_set_color(cr, t->surface_hover);
    cairo_fill(cr);

    if (draw_f > 0.005) {
        wl_rounded_rect(cr, tx, cy - 2.0, tw * draw_f, 4.0, 2.0);
        wl_set_color(cr, t->accent);
        cairo_fill(cr);
    }

    double kx = tx + tw * draw_f;
    wl_draw_dot(cr, kx, cy, kr + 1.5, t->bg);
    wl_draw_dot(cr, kx, cy, kr, muted ? t->muted : t->fg_bright);
}

static inline double wl_slider_frac_from_x(double cx, double x, double w) {
    double pad = 5.5;
    double tx = x + pad;
    double tw = w - 2.0 * pad;
    if (tw < 10.0) { tx = x; tw = w; }
    double f = (cx - tx) / tw;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    return f;
}

static inline void wl_draw_switch(WlCard *card, cairo_t *cr, double x, double y, bool on, bool hovered) {
    const WlTheme *t = &card->theme;
    wl_rounded_rect(cr, x, y, 28.0, 15.0, 7.5);
    wl_set_color(cr, on ? t->accent : (hovered ? t->border : t->surface_hover));
    cairo_fill(cr);
    double kx = on ? (x + 20.5) : (x + 7.5);
    wl_draw_dot(cr, kx, y + 7.5, 4.8, on ? t->accent_fg : (hovered ? t->fg : t->muted));
}

static inline void wl_draw_signal_bars(WlCard *card, cairo_t *cr, double x, double cy, int bars) {
    const WlTheme *t = &card->theme;
    double bw = 2.4, gap = 2.0;
    double max_h = 4.0 + 3 * 2.4; /* 11.2 */
    double base_y = cy + max_h * 0.5;
    for (int i = 0; i < 4; i++) {
        double bh = 4.0 + i * 2.4;
        double bx = x + i * (bw + gap);
        double by = base_y - bh;
        wl_rounded_rect(cr, bx, by, bw, bh, 1.0);
        wl_set_color(cr, (i < bars) ? t->fg : t->border);
        cairo_fill(cr);
    }
}

static inline void wl_draw_scrollbar(WlCard *card, cairo_t *cr, double x, double y,
                                     double track_h, double scroll_y, double max_scroll) {
    if (max_scroll <= 0.5) return;
    double total_h = track_h + max_scroll;
    double bar_h = track_h * (track_h / total_h);
    if (bar_h < 24.0) bar_h = 24.0;
    double bar_y = y + (scroll_y / max_scroll) * (track_h - bar_h);
    wl_rounded_rect(cr, x, bar_y, 2.5, bar_h, 1.25);
    WlColor sb = card->theme.muted;
    sb.a = 0.55;
    wl_set_color(cr, sb);
    cairo_fill(cr);
}

/* ---------- Shared single-popover PID lock ---------- */

static inline bool wl_pid_matches_app(long pid, const char *app_name) {
    if (pid <= 1) return false;
    char cpath[64];
    snprintf(cpath, sizeof(cpath), "/proc/%ld/comm", pid);
    FILE *cf = fopen(cpath, "r");
    if (!cf) return false;
    char comm[32] = {0};
    bool ok = false;
    if (fgets(comm, sizeof(comm), cf)) {
        comm[strcspn(comm, "\r\n")] = '\0';
        ok = (strncmp(comm, app_name, 15) == 0);
    }
    fclose(cf);
    return ok;
}

static inline bool wl_card_try_toggle(WlCard *card) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || !runtime[0]) runtime = "/tmp";
    snprintf(card->pid_file, sizeof(card->pid_file), "%s/%s",
             runtime, card->passive_osd ? "wl-osd.pid" : "wl-popover.pid");
    const char *my_mode = (card->mode_tag && card->mode_tag[0]) ? card->mode_tag : "default";

    FILE *f = fopen(card->pid_file, "r");
    if (f) {
        long pid = 0;
        char prev_app[64] = {0}, prev_mode[64] = {0};
        int n = fscanf(f, "%ld %63s %63s", &pid, prev_app, prev_mode);
        fclose(f);
        if (n >= 2 && pid > 1 && pid != (long)getpid() && wl_pid_matches_app(pid, prev_app)) {
            bool same = (!card->passive_osd &&
                         strcmp(prev_app, card->app_name) == 0 &&
                         strcmp(prev_mode[0] ? prev_mode : "default", my_mode) == 0);
            if (kill((pid_t)pid, SIGTERM) == 0) {
                if (same) {
                    /* Same pill + same mode -> toggle closed */
                    return true;
                }
                /* Different widget or different mode -> wait briefly for old popover to exit, then open */
                for (int i = 0; i < 20; i++) {
                    if (kill((pid_t)pid, 0) != 0) break;
                    struct timespec ts = { .tv_sec = 0, .tv_nsec = 3000000L };
                    nanosleep(&ts, NULL);
                }
            }
        }
    }

    FILE *wf = fopen(card->pid_file, "w");
    if (wf) {
        fprintf(wf, "%d %s %s\n", (int)getpid(), card->app_name, my_mode);
        fclose(wf);
        card->own_pid = true;
    }
    return false;
}

static inline void wl_card_cleanup_pid(WlCard *card) {
    if (!card->own_pid) return;
    /* Only unlink if the lockfile still belongs to our PID (avoid erasing a replacement widget's PID!) */
    FILE *f = fopen(card->pid_file, "r");
    if (f) {
        long pid = 0;
        if (fscanf(f, "%ld", &pid) == 1 && pid == (long)getpid()) {
            fclose(f);
            unlink(card->pid_file);
            return;
        }
        fclose(f);
    }
}

/* ---------- SHM buffers ---------- */

static void wl_shm_buf_release(void *data, struct wl_buffer *wb) {
    (void)wb;
    ((WlShmBuf *)data)->busy = false;
}

static const struct wl_buffer_listener wl_shm_buf_listener = {
    .release = wl_shm_buf_release,
};

static inline void wl_shm_buf_destroy(WlShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static inline WlShmBuf *wl_shm_acquire(WlCard *card, int pw, int ph) {
    WlShmBuf *b = !card->bufs[0].busy ? &card->bufs[0]
                : !card->bufs[1].busy ? &card->bufs[1]
                : &card->bufs[0];
    if (b->wl_buf && b->width == pw && b->height == ph) return b;
    wl_shm_buf_destroy(b);

    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("wlcard-shm", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return NULL; }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) { close(fd); return NULL; }

    struct wl_shm_pool *pool = wl_shm_create_pool(card->shm, fd, (int32_t)sz);
    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    wl_buffer_add_listener(b->wl_buf, &wl_shm_buf_listener, b);
    b->data = mem;
    b->size = sz;
    b->width = pw;
    b->height = ph;
    b->busy = false;
    return b;
}

/* ---------- Cursor ---------- */

static inline void wl_card_set_cursor(WlCard *card, bool hand) {
    if (!card->pointer || !card->cursor_surface) return;
    struct wl_cursor *def = (card->use_crosshair && card->cursor_crosshair)
                          ? card->cursor_crosshair : card->cursor_default;
    struct wl_cursor *cur = (hand && card->cursor_pointer) ? card->cursor_pointer : def;
    if (!cur || cur->image_count == 0) return;
    struct wl_cursor_image *img = cur->images[0];
    struct wl_buffer *cbuf = wl_cursor_image_get_buffer(img);
    if (!cbuf) return;
    wl_pointer_set_cursor(card->pointer, card->pointer_enter_serial, card->cursor_surface,
                          (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl_surface_attach(card->cursor_surface, cbuf, 0, 0);
    wl_surface_damage_buffer(card->cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(card->cursor_surface);
    card->cursor_is_pointer = hand;
}

/* ---------- MangoWM IPC cursorpos query (~0.08 ms, immune to Wayland implicit click grab) ---------- */

static inline bool wl_mango_ipc_cmd(const char *sock_path, const char *cmd, char *buf, size_t bsz) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 80000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return false;
    }
    size_t clen = strlen(cmd);
    if (write(fd, cmd, clen) != (ssize_t)clen) {
        close(fd);
        return false;
    }
    ssize_t n = read(fd, buf, bsz - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    return true;
}

static inline bool wl_json_get_num(const char *json, const char *key, double *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ') p++;
    char *endp = NULL;
    double v = strtod(p, &endp);
    if (endp == p) return false;
    *out = v;
    return true;
}

static inline bool wl_json_get_str(const char *json, const char *key, char *out, size_t osz) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < osz) out[i++] = *p++;
    out[i] = '\0';
    return i > 0;
}

static inline bool wl_px_is_bg(const unsigned char *rgb, int br, int bg, int bb) {
    return abs((int)rgb[0] - br) <= 7 && abs((int)rgb[1] - bg) <= 7 && abs((int)rgb[2] - bb) <= 7;
}

static inline void wl_snap_anchor_to_bar_pill(WlCard *card, double mx, double my, double mw, double lx) {
    if (mw < 64.0) mw = 1536.0;
    double sx_loc = floor(lx - 180.0);
    if (sx_loc < 0.0) sx_loc = 0.0;
    double ex_loc = ceil(lx + 180.0);
    if (ex_loc > mw) ex_loc = mw;
    double sw = ex_loc - sx_loc;
    if (sw < 24.0) return;

    char cmd[192];
    snprintf(cmd, sizeof(cmd), "grim -g \"%d,%d %dx1\" -t ppm - 2>/dev/null",
             (int)llround(mx + sx_loc), (int)llround(my + 7.0), (int)llround(sw));
    FILE *fp = popen(cmd, "r");
    if (!fp) return;

    unsigned char buf[16384];
    size_t n = 0;
    while (n < sizeof(buf)) {
        size_t r = fread(buf + n, 1, sizeof(buf) - n, fp);
        if (r == 0) break;
        n += r;
    }
    pclose(fp);
    if (n < 16 || buf[0] != 'P' || buf[1] != '6') return;

    /* Parse P6 header: magic, width, height, maxval */
    size_t pos = 2;
    int hdr[3] = {0, 0, 0};
    for (int t = 0; t < 3; t++) {
        while (pos < n && (buf[pos] == ' ' || buf[pos] == '\n' || buf[pos] == '\r' || buf[pos] == '\t' || buf[pos] == '#')) {
            if (buf[pos] == '#') { while (pos < n && buf[pos] != '\n') pos++; }
            else pos++;
        }
        int v = 0;
        while (pos < n && isdigit(buf[pos])) { v = v * 10 + (buf[pos] - '0'); pos++; }
        hdr[t] = v;
    }
    if (pos >= n) return;
    pos++; /* single whitespace byte after maxval */
    int pw = hdr[0], ph = hdr[1];
    if (pw < 16 || ph != 1 || pos + (size_t)pw * 3 > n) return;

    const unsigned char *px = buf + pos;
    int br = (int)llround(card->theme.bg.r * 255.0);
    int bg = (int)llround(card->theme.bg.g * 255.0);
    int bb = (int)llround(card->theme.bg.b * 255.0);

    double scale = (double)pw / sw;
    int ci = (int)llround((lx - sx_loc) * scale);
    if (ci < 0) ci = 0;
    if (ci >= pw) ci = pw - 1;

    /* If cursor clicked right on the 1px pill border, nudge inward by up to 8 phys px */
    if (!wl_px_is_bg(px + ci * 3, br, bg, bb)) {
        int found = -1;
        for (int d = 1; d <= 8; d++) {
            if (ci - d >= 0 && wl_px_is_bg(px + (ci - d) * 3, br, bg, bb)) { found = ci - d; break; }
            if (ci + d < pw && wl_px_is_bg(px + (ci + d) * 3, br, bg, bb)) { found = ci + d; break; }
        }
        if (found < 0) return;
        ci = found;
    }

    int l = ci, r = ci;
    while (l > 0 && wl_px_is_bg(px + (l - 1) * 3, br, bg, bb)) l--;
    while (r + 1 < pw && wl_px_is_bg(px + (r + 1) * 3, br, bg, bb)) r++;

    double span_log = (double)(r - l + 1) / scale;
    if (span_log >= 14.0 && span_log <= 260.0) {
        card->cursor_anchor_x = sx_loc + ((double)(l + r) * 0.5) / scale;
    }
}

static inline void wl_card_query_mango_cursor(WlCard *card) {
    char sock_path[PATH_MAX] = {0};
    const char *env_sock = getenv("MANGO_INSTANCE_SIGNATURE");
    if (env_sock && env_sock[0]) {
        snprintf(sock_path, sizeof(sock_path), "%s", env_sock);
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || !rt[0]) return;
        DIR *d = opendir(rt);
        if (!d) return;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, "mango-", 6) == 0 && strstr(e->d_name, ".sock")) {
                snprintf(sock_path, sizeof(sock_path), "%s/%s", rt, e->d_name);
                break;
            }
        }
        closedir(d);
    }
    if (!sock_path[0]) return;

    char reply[1024];
    if (!wl_mango_ipc_cmd(sock_path, "get cursorpos\n", reply, sizeof(reply))) return;
    double cx = 0.0, cy = 0.0;
    if (!wl_json_get_num(reply, "x", &cx) || !wl_json_get_num(reply, "y", &cy)) return;

    /* Subtract monitor origin for multi-monitor layouts */
    char mon[64] = {0};
    double mx = 0.0, my = 0.0, mw = 1536.0;
    if (wl_json_get_str(reply, "monitor", mon, sizeof(mon))) {
        char mcmd[96], mrep[2048];
        snprintf(mcmd, sizeof(mcmd), "get monitor %s\n", mon);
        if (wl_mango_ipc_cmd(sock_path, mcmd, mrep, sizeof(mrep))) {
            wl_json_get_num(mrep, "x", &mx);
            wl_json_get_num(mrep, "y", &my);
            wl_json_get_num(mrep, "width", &mw);
        }
    }

    double lx = cx - mx;
    double ly = cy - my;
    if (ly <= WL_BAR_HEIGHT + 14.0) {
        card->cursor_anchor_x = lx;
        card->has_cursor_anchor = true;
        wl_snap_anchor_to_bar_pill(card, mx, my, mw, lx);
    }
}

/* ---------- Frame render ---------- */

static void wl_card_layer_cfg(void *data, struct zwlr_layer_surface_v1 *ls,
                              uint32_t serial, uint32_t w, uint32_t h);
static void wl_card_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls);
static const struct zwlr_layer_surface_v1_listener wl_card_layer_listener;
static const struct wp_fractional_scale_v1_listener wl_card_frac_listener;

static inline void wl_card_recreate_surface(WlCard *c) {
    if (!c->compositor || !c->layer_shell) return;
    if (c->frac_scale) { wp_fractional_scale_v1_destroy(c->frac_scale); c->frac_scale = NULL; }
    if (c->viewport) { wp_viewport_destroy(c->viewport); c->viewport = NULL; }
    if (c->layer_surface) { zwlr_layer_surface_v1_destroy(c->layer_surface); c->layer_surface = NULL; }
    if (c->surface) { wl_surface_destroy(c->surface); c->surface = NULL; }
    c->configured = false;
    c->bar_passthrough_applied = false;
    c->bufs[0].busy = false;
    c->bufs[1].busy = false;

    c->surface = wl_compositor_create_surface(c->compositor);
    if (c->viewporter) {
        c->viewport = wp_viewporter_get_viewport(c->viewporter, c->surface);
    }
    if (c->frac_mgr) {
        c->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(c->frac_mgr, c->surface);
        wp_fractional_scale_v1_add_listener(c->frac_scale, &wl_card_frac_listener, c);
    }
    c->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        c->layer_shell, c->surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, c->app_name);
    zwlr_layer_surface_v1_set_anchor(c->layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(c->layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        c->layer_surface,
        c->passive_osd ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
                       : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(c->layer_surface, &wl_card_layer_listener, c);
    wl_surface_commit(c->surface);
    wl_display_flush(c->display);
}

static inline void wl_card_render_frame(WlCard *card) {
    if (!card->configured || card->logical_w <= 0 || card->logical_h <= 0) return;
    if (card->has_rendered && card->anchor != card->last_rendered_anchor) {
        card->last_rendered_anchor = card->anchor;
        wl_card_recreate_surface(card);
        return;
    }
    wl_card_compute_pos(card);

    if (!card->bar_passthrough_applied) {
        wl_card_apply_bar_passthrough(card);
    }

    int pw = card->viewport ? (int)((card->logical_w * (int)card->scale_num + 60) / 120) : card->logical_w;
    int ph = card->viewport ? (int)((card->logical_h * (int)card->scale_num + 60) / 120) : card->logical_h;
    WlShmBuf *b = wl_shm_acquire(card, pw, ph);
    if (!b) return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)b->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, (double)pw / (double)card->logical_w, (double)ph / (double)card->logical_h);

    /* Backdrop */
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    if (card->theme.backdrop.a > 0.001) {
        wl_set_color(cr, card->theme.backdrop);
    } else {
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
    }
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Card surface & crisp half-pixel hairline border (skipped for fullscreen overlays) */
    if (card->fullscreen_overlay) {
        if (card->cb.on_draw) card->cb.on_draw(card, cr, card->ud);
    } else {
        double rad = wl_card_radius(card);
        wl_rounded_rect(cr, card->card_x, card->card_y, card->card_w, card->card_h, rad);
        wl_set_color(cr, card->theme.bg);
        cairo_fill(cr);

        wl_rounded_rect(cr, card->card_x + 0.5, card->card_y + 0.5,
                        card->card_w - 1.0, card->card_h - 1.0, rad > 0.5 ? rad - 0.5 : rad);
        wl_set_color(cr, card->theme.border);
        cairo_set_line_width(cr, card->theme.border_width);
        cairo_stroke(cr);

        /* Card interior in card-local coordinates */
        if (card->cb.on_draw) {
            cairo_save(cr);
            cairo_translate(cr, card->card_x, card->card_y);
            card->cb.on_draw(card, cr, card->ud);
            cairo_restore(cr);
        }
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    if (card->viewport) {
        wp_viewport_set_destination(card->viewport, card->logical_w, card->logical_h);
    }
    wl_surface_attach(card->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(card->surface, 0, 0, pw, ph);
    b->busy = true;
    wl_surface_commit(card->surface);
    card->has_rendered = true;
    card->last_rendered_anchor = card->anchor;
    card->needs_redraw = false;

    if (card->bench_mode) {
        wl_display_roundtrip(card->display);
        fprintf(stderr, "%s: first_frame_committed=%.1f ms (phys %dx%d, scale %.2fx)\n",
                card->app_name, wl_now_ms() - card->t_start_ms,
                pw, ph, (double)card->scale_num / 120.0);
        wl_card_running = 0;
    }
}

/* ---------- Wayland listeners ---------- */

static void wl_card_layer_cfg(void *data, struct zwlr_layer_surface_v1 *ls,
                              uint32_t serial, uint32_t w, uint32_t h) {
    WlCard *c = (WlCard *)data;
    if (ls != c->layer_surface) return;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    c->logical_w = (int)w;
    c->logical_h = (int)h;
    c->configured = true;
    wl_card_compute_pos(c);
    c->needs_redraw = true;
}

static void wl_card_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    WlCard *c = (WlCard *)data;
    if (ls != c->layer_surface) return;
    wl_card_running = 0;
}

static const struct zwlr_layer_surface_v1_listener wl_card_layer_listener = {
    .configure = wl_card_layer_cfg,
    .closed = wl_card_layer_closed,
};

static void wl_card_frac_scale(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    WlCard *c = (WlCard *)data;
    if (scale > 0 && scale != c->scale_num) {
        c->scale_num = scale;
        c->needs_redraw = true;
    }
}

static const struct wp_fractional_scale_v1_listener wl_card_frac_listener = {
    .preferred_scale = wl_card_frac_scale,
};

static void wl_card_ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial,
                              struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy) {
    (void)ptr; (void)surf;
    WlCard *c = (WlCard *)data;
    c->pointer_enter_serial = serial;
    c->pointer_x = wl_fixed_to_double(sx);
    c->pointer_y = wl_fixed_to_double(sy);

    bool hand = false;
    if (c->cb.on_motion) {
        double lx = c->fullscreen_overlay ? c->pointer_x : (c->pointer_x - c->card_x);
        double ly = c->fullscreen_overlay ? c->pointer_y : (c->pointer_y - c->card_y);
        hand = c->cb.on_motion(c, lx, ly, c->ud);
    }
    wl_card_set_cursor(c, hand);
}

static void wl_card_ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf) {
    (void)ptr; (void)serial; (void)surf;
    WlCard *c = (WlCard *)data;
    if (c->cb.on_motion) c->cb.on_motion(c, -1e6, -1e6, c->ud);
}

static void wl_card_ptr_motion(void *data, struct wl_pointer *ptr, uint32_t t, wl_fixed_t sx, wl_fixed_t sy) {
    (void)ptr; (void)t;
    WlCard *c = (WlCard *)data;
    c->pointer_x = wl_fixed_to_double(sx);
    c->pointer_y = wl_fixed_to_double(sy);
    bool hand = false;
    if (c->cb.on_motion) {
        double lx = c->fullscreen_overlay ? c->pointer_x : (c->pointer_x - c->card_x);
        double ly = c->fullscreen_overlay ? c->pointer_y : (c->pointer_y - c->card_y);
        hand = c->cb.on_motion(c, lx, ly, c->ud);
    }
    if (hand != c->cursor_is_pointer) wl_card_set_cursor(c, hand);
}

static void wl_card_ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial,
                               uint32_t t, uint32_t btn, uint32_t state) {
    (void)ptr; (void)serial; (void)t;
    WlCard *c = (WlCard *)data;
    double cx = c->fullscreen_overlay ? c->pointer_x : (c->pointer_x - c->card_x);
    double cy = c->fullscreen_overlay ? c->pointer_y : (c->pointer_y - c->card_y);

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        c->pointer_down = false;
        if (c->cb.on_release) c->cb.on_release(c, cx, cy, btn, c->ud);
        return;
    }
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;

    if (!c->fullscreen_overlay && !c->no_outside_dismiss && (cx < 0.0 || cx > c->card_w || cy < 0.0 || cy > c->card_h)) {
        wl_card_running = 0;
        return;
    }
    c->pointer_down = true;
    c->pointer_btn = btn;
    if (c->cb.on_click) c->cb.on_click(c, cx, cy, btn, c->ud);
}

static void wl_card_ptr_axis(void *data, struct wl_pointer *ptr, uint32_t t, uint32_t axis, wl_fixed_t val) {
    (void)ptr; (void)t;
    WlCard *c = (WlCard *)data;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    if (c->cb.on_scroll) {
        c->cb.on_scroll(c, c->pointer_x - c->card_x, c->pointer_y - c->card_y,
                        wl_fixed_to_double(val), c->ud);
    }
}

static void wl_card_ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void wl_card_ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void wl_card_ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void wl_card_ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t disc) { (void)d; (void)p; (void)a; (void)disc; }

static const struct wl_pointer_listener wl_card_pointer_listener = {
    .enter = wl_card_ptr_enter,
    .leave = wl_card_ptr_leave,
    .motion = wl_card_ptr_motion,
    .button = wl_card_ptr_button,
    .axis = wl_card_ptr_axis,
    .frame = wl_card_ptr_frame,
    .axis_source = wl_card_ptr_axis_src,
    .axis_stop = wl_card_ptr_axis_stop,
    .axis_discrete = wl_card_ptr_axis_disc,
};

static void wl_card_kb_keymap(void *data, struct wl_keyboard *kb, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)kb;
    WlCard *c = (WlCard *)data;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    struct xkb_keymap *km = xkb_keymap_new_from_string(
        c->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, sz);
    if (!km) return;
    if (c->xkb_state) xkb_state_unref(c->xkb_state);
    if (c->xkb_keymap) xkb_keymap_unref(c->xkb_keymap);
    c->xkb_keymap = km;
    c->xkb_state = xkb_state_new(km);
}

static void wl_card_kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *ks) {
    (void)d; (void)k; (void)s; (void)sf; (void)ks;
}
static void wl_card_kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)k; (void)s; (void)sf;
}
static void wl_card_kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) {
    (void)d; (void)k; (void)r; (void)dl;
}

static void wl_card_kb_key(void *data, struct wl_keyboard *kb, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)kb; (void)s; (void)t;
    WlCard *c = (WlCard *)data;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !c->xkb_state) return;
    xkb_keycode_t kc = key + 8;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(c->xkb_state, kc);
    bool ctrl = xkb_state_mod_name_is_active(c->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    bool shift = xkb_state_mod_name_is_active(c->xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
    char utf8[16] = {0};
    xkb_state_key_get_utf8(c->xkb_state, kc, utf8, sizeof(utf8));
    if (c->cb.on_key) {
        c->cb.on_key(c, sym, utf8, ctrl, shift, c->ud);
    } else if (sym == XKB_KEY_Escape) {
        wl_card_running = 0;
    }
}

static void wl_card_kb_mods(void *data, struct wl_keyboard *kb, uint32_t s,
                            uint32_t dep, uint32_t lat, uint32_t loc, uint32_t grp) {
    (void)kb; (void)s;
    WlCard *c = (WlCard *)data;
    if (c->xkb_state) xkb_state_update_mask(c->xkb_state, dep, lat, loc, 0, 0, grp);
}

static const struct wl_keyboard_listener wl_card_kb_listener = {
    .keymap = wl_card_kb_keymap,
    .enter = wl_card_kb_enter,
    .leave = wl_card_kb_leave,
    .key = wl_card_kb_key,
    .modifiers = wl_card_kb_mods,
    .repeat_info = wl_card_kb_repeat,
};

static void wl_card_seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    WlCard *c = (WlCard *)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !c->pointer) {
        c->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(c->pointer, &wl_card_pointer_listener, c);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !c->keyboard) {
        c->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(c->keyboard, &wl_card_kb_listener, c);
    }
}

static void wl_card_seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }

static const struct wl_seat_listener wl_card_seat_listener = {
    .capabilities = wl_card_seat_caps,
    .name = wl_card_seat_name,
};

static void wl_card_reg_global(void *data, struct wl_registry *reg, uint32_t name,
                               const char *iface, uint32_t ver) {
    WlCard *c = (WlCard *)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        c->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        c->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        c->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(c->seat, &wl_card_seat_listener, c);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        c->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        c->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        c->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    }
}

static void wl_card_reg_rem(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }

static const struct wl_registry_listener wl_card_reg_listener = {
    .global = wl_card_reg_global,
    .global_remove = wl_card_reg_rem,
};

/* ---------- Main lifecycle ---------- */

static inline int wl_card_run(WlCard *c) {
    if (!c->top_offset) c->top_offset = 32.0;
    if (!c->right_offset) c->right_offset = 6.0;
    c->scale_num = 120;

    if (!c->bench_mode && wl_card_try_toggle(c)) {
        return 0;
    }

    wl_theme_load(&c->theme);

    if (c->anchor == WL_ANCHOR_TOP_CURSOR && !c->has_cursor_anchor) {
        const char *ax = getenv("WL_ANCHOR_X");
        if (ax && ax[0]) {
            c->cursor_anchor_x = strtod(ax, NULL);
            c->has_cursor_anchor = true;
        } else {
            wl_card_query_mango_cursor(c);
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = wl_card_handle_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    c->display = wl_display_connect(NULL);
    if (!c->display) {
        fprintf(stderr, "%s: failed to connect to Wayland display\n", c->app_name);
        goto done;
    }
    c->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    c->registry = wl_display_get_registry(c->display);
    wl_registry_add_listener(c->registry, &wl_card_reg_listener, c);
    wl_display_roundtrip(c->display);

    if (!c->compositor || !c->shm || !c->layer_shell) {
        fprintf(stderr, "%s: missing required Wayland globals\n", c->app_name);
        goto done;
    }

    c->surface = wl_compositor_create_surface(c->compositor);
    if (c->viewporter) {
        c->viewport = wp_viewporter_get_viewport(c->viewporter, c->surface);
    }
    if (c->frac_mgr) {
        c->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(c->frac_mgr, c->surface);
        wp_fractional_scale_v1_add_listener(c->frac_scale, &wl_card_frac_listener, c);
    }

    c->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        c->layer_shell, c->surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, c->app_name);
    zwlr_layer_surface_v1_set_anchor(c->layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(c->layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        c->layer_surface,
        c->passive_osd ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
                       : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(c->layer_surface, &wl_card_layer_listener, c);
    wl_surface_commit(c->surface);
    wl_display_flush(c->display);

    /* Load FreeType fonts + widget initial data while compositor configures */
    if (FT_Init_FreeType(&c->ft_lib) == 0) {
        if (FT_New_Face(c->ft_lib, c->theme.font_bold, 0, &c->ft_bold) == 0)
            c->font_bold = cairo_ft_font_face_create_for_ft_face(c->ft_bold, 0);
        if (FT_New_Face(c->ft_lib, c->theme.font_regular, 0, &c->ft_reg) == 0)
            c->font_reg = cairo_ft_font_face_create_for_ft_face(c->ft_reg, 0);
    }
    if (c->cb.on_before_loop) c->cb.on_before_loop(c, c->ud);

    const char *ctheme = getenv("XCURSOR_THEME");
    const char *csize_s = getenv("XCURSOR_SIZE");
    int csize = (csize_s && atoi(csize_s) > 0) ? atoi(csize_s) : 24;
    c->cursor_theme = wl_cursor_theme_load(ctheme, csize, c->shm);
    if (c->cursor_theme) {
        c->cursor_default = wl_cursor_theme_get_cursor(c->cursor_theme, "left_ptr");
        if (!c->cursor_default) c->cursor_default = wl_cursor_theme_get_cursor(c->cursor_theme, "default");
        c->cursor_pointer = wl_cursor_theme_get_cursor(c->cursor_theme, "pointer");
        if (!c->cursor_pointer) c->cursor_pointer = wl_cursor_theme_get_cursor(c->cursor_theme, "hand2");
        c->cursor_crosshair = wl_cursor_theme_get_cursor(c->cursor_theme, "crosshair");
        if (!c->cursor_crosshair) c->cursor_crosshair = wl_cursor_theme_get_cursor(c->cursor_theme, "cross");
    }
    c->cursor_surface = wl_compositor_create_surface(c->compositor);

    /* Dispatch initial configure + preferred fractional scale */
    wl_display_roundtrip(c->display);

    int wl_fd = wl_display_get_fd(c->display);
    double last_tick = wl_now_ms();
    while (wl_card_running) {
        while (wl_display_prepare_read(c->display) != 0) {
            wl_display_dispatch_pending(c->display);
        }
        if (c->needs_redraw && c->configured) {
            wl_display_cancel_read(c->display);
            wl_card_render_frame(c);
            wl_display_flush(c->display);
            continue;
        }
        if (wl_display_flush(c->display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(c->display);
            break;
        }

        int timeout = -1;
        if (c->tick_ms > 0 && c->cb.on_tick) {
            double elapsed = wl_now_ms() - last_tick;
            timeout = (elapsed >= (double)c->tick_ms) ? 0 : (int)((double)c->tick_ms - elapsed);
        }

        struct pollfd pfds[2] = {
            { .fd = wl_fd, .events = POLLIN },
            { .fd = (c->has_extra_fd && c->extra_fd >= 0 && c->cb.on_extra_fd) ? c->extra_fd : -1, .events = POLLIN },
        };
        nfds_t nfds = (pfds[1].fd >= 0) ? 2 : 1;
        int ret = poll(pfds, nfds, timeout);
        if (ret < 0) {
            wl_display_cancel_read(c->display);
            if (errno == EINTR) {
                if (c->cb.on_tick && wl_card_running) {
                    c->cb.on_tick(c, c->ud);
                    if (c->needs_redraw && c->configured && wl_card_running) {
                        wl_card_render_frame(c);
                        wl_display_flush(c->display);
                    }
                }
                continue;
            }
            break;
        }
        if (ret > 0 && (pfds[0].revents & POLLIN)) {
            if (wl_display_read_events(c->display) < 0) break;
            wl_display_dispatch_pending(c->display);
        } else {
            wl_display_cancel_read(c->display);
        }
        if (ret > 0 && nfds == 2 && (pfds[1].revents & (POLLIN | POLLERR | POLLHUP)) && c->cb.on_extra_fd) {
            c->cb.on_extra_fd(c, c->ud);
        }
        if (c->tick_ms > 0 && c->cb.on_tick && (wl_now_ms() - last_tick) >= (double)c->tick_ms) {
            last_tick = wl_now_ms();
            c->cb.on_tick(c, c->ud);
        }
        if (c->needs_redraw && c->configured && wl_card_running) {
            wl_card_render_frame(c);
            wl_display_flush(c->display);
        }
    }

done:
    wl_card_cleanup_pid(c);
    wl_shm_buf_destroy(&c->bufs[0]);
    wl_shm_buf_destroy(&c->bufs[1]);
    if (c->cursor_surface) wl_surface_destroy(c->cursor_surface);
    if (c->cursor_theme) wl_cursor_theme_destroy(c->cursor_theme);
    if (c->frac_scale) wp_fractional_scale_v1_destroy(c->frac_scale);
    if (c->viewport) wp_viewport_destroy(c->viewport);
    if (c->layer_surface) zwlr_layer_surface_v1_destroy(c->layer_surface);
    if (c->surface) wl_surface_destroy(c->surface);
    if (c->keyboard) wl_keyboard_destroy(c->keyboard);
    if (c->pointer) wl_pointer_destroy(c->pointer);
    if (c->xkb_state) xkb_state_unref(c->xkb_state);
    if (c->xkb_keymap) xkb_keymap_unref(c->xkb_keymap);
    if (c->xkb_ctx) xkb_context_unref(c->xkb_ctx);
    if (c->frac_mgr) wp_fractional_scale_manager_v1_destroy(c->frac_mgr);
    if (c->viewporter) wp_viewporter_destroy(c->viewporter);
    if (c->layer_shell) zwlr_layer_shell_v1_destroy(c->layer_shell);
    if (c->seat) wl_seat_destroy(c->seat);
    if (c->shm) wl_shm_destroy(c->shm);
    if (c->compositor) wl_compositor_destroy(c->compositor);
    if (c->registry) wl_registry_destroy(c->registry);
    if (c->display) wl_display_disconnect(c->display);
    if (c->font_bold) cairo_font_face_destroy(c->font_bold);
    if (c->font_reg) cairo_font_face_destroy(c->font_reg);
    if (c->ft_bold) FT_Done_Face(c->ft_bold);
    if (c->ft_reg) FT_Done_Face(c->ft_reg);
    if (c->ft_lib) FT_Done_FreeType(c->ft_lib);
    return 0;
}

#endif /* WL_CARD_H */
