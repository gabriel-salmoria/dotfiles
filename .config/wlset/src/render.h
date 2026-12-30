#ifndef WLSET_RENDER_H
#define WLSET_RENDER_H

#include <cairo.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    double r, g, b, a;
} Color;

typedef struct {
    Color bg;
    Color surface;
    Color surface_hover;
    Color border;
    Color border_strong;
    Color border_hover;
    Color fg;
    Color fg_bright;
    Color muted;
    Color muted_hi;
    Color dim;
    Color accent;
    Color accent_fg;
    Color warn;
    Color danger;

    double radius;
    double popover_radius;
    double inner_radius;
    double border_width;
} Theme;

typedef struct {
    Theme theme;
    PangoFontDescription *desc_reg;
    PangoFontDescription *desc_bold;
    cairo_font_options_t *font_opts;
} Renderer;

typedef enum {
    ALIGN_LEFT = 0,
    ALIGN_CENTER,
    ALIGN_RIGHT,
} TextAlign;

typedef enum {
    GLYPH_OVERVIEW = 0,
    GLYPH_DISPLAY,
    GLYPH_WALLPAPER,
    GLYPH_APPEARANCE,
    GLYPH_WM,
    GLYPH_MOUSE,
    GLYPH_KEYBOARD,
    GLYPH_SHORTCUTS,
    GLYPH_NETWORK,
    GLYPH_BLUETOOTH,
    GLYPH_SOUND,
    GLYPH_PHONE,
    GLYPH_POWER,
    GLYPH_NOTIFY,
    GLYPH_APPS,
    GLYPH_SYSTEM,
    GLYPH_SEARCH,
    GLYPH_SUN,
    GLYPH_BACK,
    GLYPH_FORWARD,
    GLYPH_CHEVRON_DOWN,
    GLYPH_CHEVRON_UP,
    GLYPH_CLOSE,
    GLYPH_PLUS,
    GLYPH_CHECK,
    GLYPH_COPY,
    GLYPH_PIN,
    GLYPH_MUTE,
    GLYPH_LOCK,
    GLYPH_EYE,
    GLYPH_EYE_OFF,
} VecGlyph;

void theme_load(Theme *t);
bool renderer_init(Renderer *r);
void renderer_reload_theme(Renderer *r);
void renderer_destroy(Renderer *r);

Color cr_hex(unsigned int rgb);
void cr_set_color(cairo_t *cr, Color c);
void cr_set_color_alpha(cairo_t *cr, Color c, double a);
void cr_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double rad);
void cr_fill_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, Color c);
void cr_stroke_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, double lw, Color c);
void cr_hline(cairo_t *cr, double x1, double x2, double y, Color c);
void cr_vline(cairo_t *cr, double x, double y1, double y2, Color c);
void cr_dot(cairo_t *cr, double cx, double cy, double rad, Color c);

double cr_text_width(Renderer *r, cairo_t *cr, double size, bool bold, const char *text);
double cr_text_width_n(Renderer *r, cairo_t *cr, double size, bool bold, const char *text, size_t n);
void cr_draw_text_mid(Renderer *r, cairo_t *cr, double x, double cy, double max_w,
                      double size, bool bold, Color c, TextAlign align, const char *text);
double cr_draw_text_wrap(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                         Color c, TextAlign align, const char *text, int max_lines);

void cr_draw_switch(Renderer *r, cairo_t *cr, double x, double cy, bool on, bool hovered);
void cr_draw_slider(Renderer *r, cairo_t *cr, double x, double cy, double w,
                    double val, bool centered_zero, bool hovered);
void cr_draw_glyph(cairo_t *cr, VecGlyph g, double cx, double cy, double sz, Color c);
void cr_draw_wifi_bars(cairo_t *cr, double cx, double cy, int bars, Color active_c, Color dim_c);
void cr_draw_scrollbar(cairo_t *cr, double right_x, double top_y, double view_h,
                       double scroll, double max_scroll, Color c);
void cr_draw_image_cover(cairo_t *cr, cairo_surface_t *img, double x, double y,
                         double w, double h, double rad, Color fallback);

#endif
