#ifndef WLPLAY_RENDER_H
#define WLPLAY_RENDER_H

#include <cairo.h>
#include <limits.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stdint.h>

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
    GLYPH_BACK = 0,
    GLYPH_FORWARD,
    GLYPH_SEARCH,
    GLYPH_HEART,
    GLYPH_HEART_FILLED,
    GLYPH_GAMEPAD,
    GLYPH_CLOCK,
    GLYPH_LIBRARY,
    GLYPH_DOWNLOAD,
    GLYPH_FOLDER,
    GLYPH_PLAY,
    GLYPH_STOP,
    GLYPH_PLUS,
    GLYPH_DOTS,
    GLYPH_GRID,
    GLYPH_LIST,
    GLYPH_CLOSE,
    GLYPH_REFRESH,
    GLYPH_GEAR,
    GLYPH_TROPHY,
    GLYPH_TRASH,
    GLYPH_EXTERNAL,
    GLYPH_CHECK,
    GLYPH_POWER,
    GLYPH_USER,
    GLYPH_CHEVRON_RIGHT,
    GLYPH_CHEVRON_DOWN,
    GLYPH_CHEVRON_UP,
    GLYPH_STORE,
    GLYPH_BOOKMARK,
} VecGlyph;

bool renderer_init(Renderer *r);
void renderer_destroy(Renderer *r);
void theme_load(Theme *t);

void cr_set_color(cairo_t *cr, Color c);
void cr_set_color_alpha(cairo_t *cr, Color c, double alpha);
void cr_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double rad);
void cr_fill_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, Color c);
void cr_stroke_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, double lw, Color c);
void cr_hline(cairo_t *cr, double x1, double x2, double y, Color c);
void cr_vline(cairo_t *cr, double x, double y1, double y2, Color c);

double cr_text_width_n(Renderer *r, cairo_t *cr, double size, bool bold, const char *text, size_t nbytes);
double cr_text_width(Renderer *r, cairo_t *cr, double size, bool bold, const char *text);
void cr_draw_text(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                  bool bold, Color c, TextAlign align, const char *text);
void cr_draw_text_mid(Renderer *r, cairo_t *cr, double x, double cy, double max_w, double size,
                      bool bold, Color c, TextAlign align, const char *text);
double cr_draw_text_wrap(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                         Color c, TextAlign align, const char *text, int max_lines);
void cr_draw_glyph(cairo_t *cr, VecGlyph g, double cx, double cy, double sz, Color c);

void cr_draw_switch(Renderer *r, cairo_t *cr, double x, double y, bool on, bool hovered);
void cr_draw_poster(Renderer *r, cairo_t *cr, cairo_surface_t *surf,
                    double x, double y, double w, double h, double rad, double scale,
                    const char *fallback_title);
void cr_draw_avatar(Renderer *r, cairo_t *cr, cairo_surface_t *surf,
                    double cx, double cy, double radius, double scale);

#endif
