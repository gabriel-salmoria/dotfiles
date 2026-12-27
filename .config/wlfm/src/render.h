#ifndef WLFM_RENDER_H
#define WLFM_RENDER_H

#include <cairo-ft.h>
#include <cairo.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <limits.h>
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
    Color accent;
    Color accent_fg;
    Color warn;
    Color danger;

    double radius;
    double popover_radius;
    double inner_radius;
    double border_width;

    char font_regular[PATH_MAX];
    char font_bold[PATH_MAX];
} Theme;

typedef struct {
    double size;
    bool bold;
    double char_w;
    double cap_y_bearing;
    double cap_height;
} FontMetricCache;

typedef struct {
    Theme theme;
    FT_Library ft_lib;
    FT_Face ft_reg;
    FT_Face ft_bold;
    cairo_font_face_t *font_reg;
    cairo_font_face_t *font_bold;
    cairo_font_options_t *font_opts;
    FontMetricCache metrics[16];
    int metric_count;
} Renderer;

typedef enum {
    ALIGN_LEFT = 0,
    ALIGN_CENTER,
    ALIGN_RIGHT,
} TextAlign;

typedef enum {
    GLYPH_BACK = 0,
    GLYPH_FORWARD,
    GLYPH_UP,
    GLYPH_GRID,
    GLYPH_LIST,
    GLYPH_CHEVRON_DOWN,
    GLYPH_CHEVRON_RIGHT,
    GLYPH_EJECT,
    GLYPH_LOCK,
    GLYPH_SEARCH,
    GLYPH_CLOSE,
    GLYPH_HOME,
    GLYPH_DESKTOP,
    GLYPH_FOLDER,
    GLYPH_DOCUMENTS,
    GLYPH_DOWNLOADS,
    GLYPH_MUSIC,
    GLYPH_PICTURES,
    GLYPH_VIDEOS,
    GLYPH_GAMES,
    GLYPH_TRASH,
    GLYPH_DRIVE,
    GLYPH_PLUS,
    GLYPH_EYE,
    GLYPH_EYE_OFF,
    GLYPH_TERMINAL,
    GLYPH_PIN,
    GLYPH_SYMLINK,
    GLYPH_GEAR,
    GLYPH_ARCHIVE,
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

double cr_text_width(Renderer *r, cairo_t *cr, double size, bool bold, const char *text);
double cr_text_width_n(Renderer *r, cairo_t *cr, double size, bool bold, const char *text, size_t nbytes);
void cr_draw_text(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                  bool bold, Color c, TextAlign align, const char *text);
/* Draws up to 2 centered/left lines with clean UTF-8 ellipsis on line 2. */
void cr_draw_text_2line(Renderer *r, cairo_t *cr, double x, double y, double max_w,
                        double size, double line_h, bool bold, Color c, TextAlign align,
                        const char *text);

/* Pixel-snapped geometric vector icons drawn directly with Cairo (zero font baseline drift). */
void cr_draw_glyph(cairo_t *cr, VecGlyph g, double cx, double cy, double sz, Color c);

/* Integer-physical-pixel 1:1 surface blit bypassing fractional Pixman bilinear resampling. */
void cr_blit_surface_exact(cairo_t *cr, cairo_surface_t *surf, double lx, double ly,
                           double scale, double alpha);

#endif
