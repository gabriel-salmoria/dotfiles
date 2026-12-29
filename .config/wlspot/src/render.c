#define _GNU_SOURCE
#include "render.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Color hex_col(unsigned int rgb) {
    return (Color){
        ((rgb >> 16) & 0xff) / 255.0,
        ((rgb >> 8) & 0xff) / 255.0,
        (rgb & 0xff) / 255.0,
        1.0
    };
}

static bool parse_hex(const char *s, Color *out) {
    if (!s || s[0] != '#') return false;
    size_t len = strlen(s + 1);
    if (len != 6 && len != 8) return false;
    unsigned int v = (unsigned int)strtoul(s + 1, NULL, 16);
    if (len == 6) {
        *out = hex_col(v);
    } else {
        out->r = ((v >> 24) & 0xff) / 255.0;
        out->g = ((v >> 16) & 0xff) / 255.0;
        out->b = ((v >> 8) & 0xff) / 255.0;
        out->a = (v & 0xff) / 255.0;
    }
    return true;
}

void theme_load(Theme *t) {
    memset(t, 0, sizeof(*t));
    t->bg            = hex_col(0x09090b);
    t->surface       = hex_col(0x141417);
    t->surface_hover = hex_col(0x1c1c22);
    t->border        = hex_col(0x27272a);
    t->border_strong = hex_col(0x3f3f46);
    t->border_hover  = hex_col(0xe4e4e7);
    t->fg            = hex_col(0xe4e4e7);
    t->fg_bright     = hex_col(0xfafafa);
    t->muted         = hex_col(0x71717a);
    t->dim           = hex_col(0x3f3f46);
    t->accent        = hex_col(0xf472b6);
    t->accent_fg     = hex_col(0x09090b);
    t->warn          = hex_col(0xfde68a);
    t->danger        = hex_col(0xf87171);

    t->radius         = 12.0;
    t->popover_radius = 10.0;
    t->inner_radius   = 6.0;
    t->border_width   = 1.0;

    const char *home = getenv("HOME");
    if (!home) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/.config/wl-widgets/theme.conf", home);
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '\0') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p;
        char *v = eq + 1;
        char *ke = eq;
        while (ke > k && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*v && isspace((unsigned char)*v)) v++;
        char *ve = v + strlen(v);
        while (ve > v && isspace((unsigned char)ve[-1])) *--ve = '\0';

        if (strcmp(k, "bg") == 0) parse_hex(v, &t->bg);
        else if (strcmp(k, "surface") == 0) parse_hex(v, &t->surface);
        else if (strcmp(k, "surface_hover") == 0) parse_hex(v, &t->surface_hover);
        else if (strcmp(k, "border") == 0) parse_hex(v, &t->border);
        else if (strcmp(k, "border_hover") == 0) parse_hex(v, &t->border_hover);
        else if (strcmp(k, "fg") == 0) parse_hex(v, &t->fg);
        else if (strcmp(k, "fg_bright") == 0) parse_hex(v, &t->fg_bright);
        else if (strcmp(k, "muted") == 0) parse_hex(v, &t->muted);
        else if (strcmp(k, "accent") == 0) parse_hex(v, &t->accent);
        else if (strcmp(k, "accent_fg") == 0) parse_hex(v, &t->accent_fg);
        else if (strcmp(k, "warn") == 0) parse_hex(v, &t->warn);
        else if (strcmp(k, "radius") == 0) t->radius = atof(v);
        else if (strcmp(k, "popover_radius") == 0) t->popover_radius = atof(v);
        else if (strcmp(k, "inner_radius") == 0) t->inner_radius = atof(v);
        else if (strcmp(k, "border_width") == 0) t->border_width = atof(v);
    }
    fclose(f);
}

bool renderer_init(Renderer *r) {
    memset(r, 0, sizeof(*r));
    theme_load(&r->theme);

    r->desc_reg  = pango_font_description_from_string("JetBrainsMono Nerd Font Medium 10");
    r->desc_bold = pango_font_description_from_string("JetBrainsMono Nerd Font SemiBold 10");
    r->font_opts = cairo_font_options_create();
    cairo_font_options_set_antialias(r->font_opts, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(r->font_opts, CAIRO_HINT_STYLE_SLIGHT);
    cairo_font_options_set_hint_metrics(r->font_opts, CAIRO_HINT_METRICS_ON);
    return r->desc_reg && r->desc_bold;
}

void renderer_destroy(Renderer *r) {
    if (!r) return;
    if (r->desc_reg) pango_font_description_free(r->desc_reg);
    if (r->desc_bold) pango_font_description_free(r->desc_bold);
    if (r->font_opts) cairo_font_options_destroy(r->font_opts);
    memset(r, 0, sizeof(*r));
}

void cr_set_color(cairo_t *cr, Color c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

void cr_set_color_alpha(cairo_t *cr, Color c, double alpha) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * alpha);
}

void cr_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double rad) {
    if (w <= 0 || h <= 0) return;
    if (rad > w * 0.5) rad = w * 0.5;
    if (rad > h * 0.5) rad = h * 0.5;
    if (rad < 0.0) rad = 0.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rad, y + rad, rad, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

void cr_fill_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, Color c) {
    cr_rounded_rect(cr, x, y, w, h, rad);
    cr_set_color(cr, c);
    cairo_fill(cr);
}

void cr_stroke_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, double lw, Color c) {
    double half = lw * 0.5;
    cr_rounded_rect(cr, x + half, y + half, w - lw, h - lw, rad);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, lw);
    cairo_stroke(cr);
}

void cr_hline(cairo_t *cr, double x1, double x2, double y, Color c) {
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.0);
    double py = floor(y) + 0.5;
    cairo_move_to(cr, x1, py);
    cairo_line_to(cr, x2, py);
    cairo_stroke(cr);
}

void cr_vline(cairo_t *cr, double x, double y1, double y2, Color c) {
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.0);
    double px = floor(x) + 0.5;
    cairo_move_to(cr, px, y1);
    cairo_line_to(cr, px, y2);
    cairo_stroke(cr);
}

static PangoLayout *make_layout(Renderer *r, cairo_t *cr, double size, bool bold,
                                const char *text, int len_bytes) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoContext *ctx = pango_layout_get_context(layout);
    pango_cairo_context_set_font_options(ctx, r->font_opts);

    PangoFontDescription *desc = bold ? r->desc_bold : r->desc_reg;
    /* Pango absolute size in Pango units matches Cairo logical px size identically */
    pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_text(layout, text ? text : "", len_bytes);
    return layout;
}

double cr_text_width_n(Renderer *r, cairo_t *cr, double size, bool bold,
                       const char *text, size_t nbytes) {
    if (!text || nbytes == 0) return 0.0;
    PangoLayout *layout = make_layout(r, cr, size, bold, text, (int)nbytes);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(layout, &w, &h);
    g_object_unref(layout);
    return (double)w;
}

double cr_text_width(Renderer *r, cairo_t *cr, double size, bool bold, const char *text) {
    if (!text || !*text) return 0.0;
    return cr_text_width_n(r, cr, size, bold, text, strlen(text));
}

void cr_draw_text(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                  bool bold, Color c, TextAlign align, const char *text) {
    if (!text || !*text) return;
    PangoLayout *layout = make_layout(r, cr, size, bold, text, -1);
    if (max_w > 0.0) {
        pango_layout_set_width(layout, (int)(max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    PangoRectangle ink, log;
    pango_layout_get_extents(layout, &ink, &log);
    double lw = (double)log.width / PANGO_SCALE;
    double lh = (double)log.height / PANGO_SCALE;

    double dx = x;
    if (align == ALIGN_CENTER) dx = x - lw * 0.5;
    else if (align == ALIGN_RIGHT) dx = x - lw;
    double dy = y - lh * 0.5;

    cr_set_color(cr, c);
    cairo_move_to(cr, floor(dx + 0.5), floor(dy + 0.5));
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

static PangoLayout *make_wrapped_layout(Renderer *r, cairo_t *cr, double max_w, double size,
                                        bool bold, const char *text) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoContext *ctx = pango_layout_get_context(layout);
    pango_cairo_context_set_font_options(ctx, r->font_opts);
    PangoFontDescription *desc = bold ? r->desc_bold : r->desc_reg;
    pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_width(layout, (int)(fmax(60.0, max_w) * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_spacing(layout, (int)(4.0 * PANGO_SCALE));
    pango_layout_set_text(layout, text ? text : "", -1);
    return layout;
}

double cr_measure_wrapped(Renderer *r, cairo_t *cr, double max_w, double size, bool bold, const char *text) {
    if (!text || !*text) return size * 1.25;
    PangoLayout *layout = make_wrapped_layout(r, cr, max_w, size, bold, text);
    PangoRectangle ink, log;
    pango_layout_get_extents(layout, &ink, &log);
    double lh = (double)log.height / PANGO_SCALE;
    g_object_unref(layout);
    return lh;
}

double cr_draw_wrapped(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                       bool bold, Color c, const char *text) {
    if (!text || !*text) return size * 1.25;
    PangoLayout *layout = make_wrapped_layout(r, cr, max_w, size, bold, text);
    PangoRectangle ink, log;
    pango_layout_get_extents(layout, &ink, &log);
    double lh = (double)log.height / PANGO_SCALE;
    cr_set_color(cr, c);
    cairo_move_to(cr, floor(x + 0.5), floor(y + 0.5));
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    return lh;
}

void cr_draw_glyph(cairo_t *cr, VecGlyph g, double cx, double cy, double sz, Color c) {
    cairo_save(cr);
    cr_set_color(cr, c);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double r = sz * 0.5;

    switch (g) {
    case GLYPH_BACK:
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, cx + sz * 0.22, cy - sz * 0.44);
        cairo_line_to(cr, cx - sz * 0.22, cy);
        cairo_line_to(cr, cx + sz * 0.22, cy + sz * 0.44);
        cairo_stroke(cr);
        break;
    case GLYPH_FORWARD:
    case GLYPH_CHEVRON_RIGHT:
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, cx - sz * 0.22, cy - sz * 0.44);
        cairo_line_to(cr, cx + sz * 0.22, cy);
        cairo_line_to(cr, cx - sz * 0.22, cy + sz * 0.44);
        cairo_stroke(cr);
        break;
    case GLYPH_CHEVRON_DOWN:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - sz * 0.36, cy - sz * 0.16);
        cairo_line_to(cr, cx, cy + sz * 0.22);
        cairo_line_to(cr, cx + sz * 0.36, cy - sz * 0.16);
        cairo_stroke(cr);
        break;
    case GLYPH_CHEVRON_UP:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - sz * 0.36, cy + sz * 0.16);
        cairo_line_to(cr, cx, cy - sz * 0.22);
        cairo_line_to(cr, cx + sz * 0.36, cy + sz * 0.16);
        cairo_stroke(cr);
        break;
    case GLYPH_SEARCH:
        cairo_set_line_width(cr, 1.4);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx - r * 0.2, cy - r * 0.2, r * 0.72, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx + r * 0.32, cy + r * 0.32);
        cairo_line_to(cr, cx + r * 0.92, cy + r * 0.92);
        cairo_stroke(cr);
        break;
    case GLYPH_HEART:
    case GLYPH_HEART_FILLED: {
        double w = sz * 0.52, h = sz * 0.48;
        cairo_new_sub_path(cr);
        cairo_move_to(cr, cx, cy + h * 0.88);
        cairo_curve_to(cr, cx - w * 1.15, cy + h * 0.15, cx - w * 1.05, cy - h * 0.95, cx, cy - h * 0.28);
        cairo_curve_to(cr, cx + w * 1.05, cy - h * 0.95, cx + w * 1.15, cy + h * 0.15, cx, cy + h * 0.88);
        cairo_close_path(cr);
        if (g == GLYPH_HEART_FILLED) cairo_fill(cr);
        else { cairo_set_line_width(cr, 1.3); cairo_stroke(cr); }
        break;
    }
    case GLYPH_DISC:
        cairo_set_line_width(cr, 1.35);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.92, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.28, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_USER:
        cairo_set_line_width(cr, 1.35);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy - r * 0.35, r * 0.40, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy + r * 0.92, r * 0.76, M_PI * 1.18, M_PI * 1.82);
        cairo_stroke(cr);
        break;
    case GLYPH_QUEUE:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - r, cy - sz * 0.34); cairo_line_to(cr, cx + r, cy - sz * 0.34);
        cairo_move_to(cr, cx - r, cy);            cairo_line_to(cr, cx + r, cy);
        cairo_move_to(cr, cx - r, cy + sz * 0.34); cairo_line_to(cr, cx + r * 0.45, cy + sz * 0.34);
        cairo_stroke(cr);
        break;
    case GLYPH_CLOCK:
        cairo_set_line_width(cr, 1.35);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.92, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy - r * 0.46);
        cairo_line_to(cr, cx, cy);
        cairo_line_to(cr, cx + r * 0.36, cy + r * 0.20);
        cairo_stroke(cr);
        break;
    case GLYPH_PLAY:
        cairo_move_to(cr, cx - sz * 0.36, cy - sz * 0.52);
        cairo_line_to(cr, cx + sz * 0.52, cy);
        cairo_line_to(cr, cx - sz * 0.36, cy + sz * 0.52);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    case GLYPH_PAUSE: {
        double bw = sz * 0.28, bh = sz * 0.96, gap = sz * 0.22;
        cr_rounded_rect(cr, cx - gap * 0.5 - bw, cy - bh * 0.5, bw, bh, 1.2);
        cairo_fill(cr);
        cr_rounded_rect(cr, cx + gap * 0.5, cy - bh * 0.5, bw, bh, 1.2);
        cairo_fill(cr);
        break;
    }
    case GLYPH_PREV: {
        double bw = 1.8, h = sz * 0.88;
        cairo_rectangle(cr, cx - sz * 0.48, cy - h * 0.5, bw, h);
        cairo_fill(cr);
        cairo_move_to(cr, cx + sz * 0.48, cy - h * 0.5);
        cairo_line_to(cr, cx - sz * 0.24, cy);
        cairo_line_to(cr, cx + sz * 0.48, cy + h * 0.5);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case GLYPH_NEXT: {
        double bw = 1.8, h = sz * 0.88;
        cairo_rectangle(cr, cx + sz * 0.48 - bw, cy - h * 0.5, bw, h);
        cairo_fill(cr);
        cairo_move_to(cr, cx - sz * 0.48, cy - h * 0.5);
        cairo_line_to(cr, cx + sz * 0.24, cy);
        cairo_line_to(cr, cx - sz * 0.48, cy + h * 0.5);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    }
    case GLYPH_SHUFFLE: {
        cairo_set_line_width(cr, 1.35);
        double w = sz * 0.52, h = sz * 0.34;
        cairo_move_to(cr, cx - w, cy - h); cairo_line_to(cr, cx - w * 0.25, cy - h);
        cairo_line_to(cr, cx + w * 0.25, cy + h); cairo_line_to(cr, cx + w, cy + h);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - w, cy + h); cairo_line_to(cr, cx - w * 0.25, cy + h);
        cairo_line_to(cr, cx + w * 0.25, cy - h); cairo_line_to(cr, cx + w, cy - h);
        cairo_stroke(cr);
        cairo_move_to(cr, cx + w - 2.4, cy - h - 2.2); cairo_line_to(cr, cx + w, cy - h); cairo_line_to(cr, cx + w - 2.4, cy - h + 2.2); cairo_stroke(cr);
        cairo_move_to(cr, cx + w - 2.4, cy + h - 2.2); cairo_line_to(cr, cx + w, cy + h); cairo_line_to(cr, cx + w - 2.4, cy + h + 2.2); cairo_stroke(cr);
        break;
    }
    case GLYPH_REPEAT:
    case GLYPH_REPEAT_ONE: {
        cairo_set_line_width(cr, 1.35);
        double w = sz * 0.52, h = sz * 0.34;
        cairo_move_to(cr, cx - w, cy); cairo_line_to(cr, cx - w, cy - h); cairo_line_to(cr, cx + w, cy - h); cairo_stroke(cr);
        cairo_move_to(cr, cx + w, cy); cairo_line_to(cr, cx + w, cy + h); cairo_line_to(cr, cx - w, cy + h); cairo_stroke(cr);
        cairo_move_to(cr, cx + w - 2.4, cy - h - 2.2); cairo_line_to(cr, cx + w, cy - h); cairo_line_to(cr, cx + w - 2.4, cy - h + 2.2); cairo_stroke(cr);
        cairo_move_to(cr, cx - w + 2.4, cy + h - 2.2); cairo_line_to(cr, cx - w, cy + h); cairo_line_to(cr, cx - w + 2.4, cy + h + 2.2); cairo_stroke(cr);
        if (g == GLYPH_REPEAT_ONE) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx, cy, 1.7, 0, 2 * M_PI);
            cairo_fill(cr);
        }
        break;
    }
    case GLYPH_SPEAKER:
    case GLYPH_MUTE:
        cairo_move_to(cr, cx - sz * 0.45, cy - sz * 0.22);
        cairo_line_to(cr, cx - sz * 0.16, cy - sz * 0.22);
        cairo_line_to(cr, cx + sz * 0.16, cy - sz * 0.48);
        cairo_line_to(cr, cx + sz * 0.16, cy + sz * 0.48);
        cairo_line_to(cr, cx - sz * 0.16, cy + sz * 0.22);
        cairo_line_to(cr, cx - sz * 0.45, cy + sz * 0.22);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_set_line_width(cr, 1.3);
        if (g == GLYPH_SPEAKER) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx + sz * 0.16, cy, sz * 0.32, -0.75, 0.75);
            cairo_stroke(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx + sz * 0.16, cy, sz * 0.56, -0.75, 0.75);
            cairo_stroke(cr);
        } else {
            cairo_move_to(cr, cx + sz * 0.28, cy - sz * 0.22);
            cairo_line_to(cr, cx + sz * 0.62, cy + sz * 0.22);
            cairo_move_to(cr, cx + sz * 0.62, cy - sz * 0.22);
            cairo_line_to(cr, cx + sz * 0.28, cy + sz * 0.22);
            cairo_stroke(cr);
        }
        break;
    case GLYPH_PLUS:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - r * 0.85, cy); cairo_line_to(cr, cx + r * 0.85, cy);
        cairo_move_to(cr, cx, cy - r * 0.85); cairo_line_to(cr, cx, cy + r * 0.85);
        cairo_stroke(cr);
        break;
    case GLYPH_DOTS:
        for (int i = -1; i <= 1; i++) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx + i * 4.5, cy, 1.35, 0, 2 * M_PI);
            cairo_fill(cr);
        }
        break;
    case GLYPH_GRID: {
        double b = sz * 0.38, gap = sz * 0.16;
        cr_rounded_rect(cr, cx - b - gap * 0.5, cy - b - gap * 0.5, b, b, 1.0); cairo_fill(cr);
        cr_rounded_rect(cr, cx + gap * 0.5,     cy - b - gap * 0.5, b, b, 1.0); cairo_fill(cr);
        cr_rounded_rect(cr, cx - b - gap * 0.5, cy + gap * 0.5,     b, b, 1.0); cairo_fill(cr);
        cr_rounded_rect(cr, cx + gap * 0.5,     cy + gap * 0.5,     b, b, 1.0); cairo_fill(cr);
        break;
    }
    case GLYPH_LIST:
        cairo_set_line_width(cr, 1.4);
        for (int i = -1; i <= 1; i++) {
            cairo_move_to(cr, cx - r * 0.9, cy + i * 3.8);
            cairo_line_to(cr, cx + r * 0.9, cy + i * 3.8);
        }
        cairo_stroke(cr);
        break;
    case GLYPH_CLOSE:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - r * 0.72, cy - r * 0.72); cairo_line_to(cr, cx + r * 0.72, cy + r * 0.72);
        cairo_move_to(cr, cx + r * 0.72, cy - r * 0.72); cairo_line_to(cr, cx - r * 0.72, cy + r * 0.72);
        cairo_stroke(cr);
        break;
    case GLYPH_REFRESH: {
        /* Clean Lucide-style open clockwise arc with crisp axis-aligned corner chevron */
        double rad = r * 0.80;
        double tx = cx + rad * 0.90;
        double ty = cy - rad * 0.44;
        double barb = rad * 0.56;
        cairo_set_line_width(cr, 1.35);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, rad, M_PI * 0.18, M_PI * 1.76);
        cairo_line_to(cr, tx, ty);
        cairo_stroke(cr);
        cairo_move_to(cr, tx, ty - barb);
        cairo_line_to(cr, tx, ty);
        cairo_line_to(cr, tx - barb, ty);
        cairo_stroke(cr);
        break;
    }
    case GLYPH_GEAR: {
        cairo_set_line_width(cr, 1.25);
        double ir = r * 0.28, or = r * 0.64, tr = r * 0.94;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, ir, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, or, 0, 2 * M_PI);
        cairo_stroke(cr);
        for (int i = 0; i < 6; i++) {
            double ang = i * (M_PI / 3.0) + M_PI / 6.0;
            cairo_move_to(cr, cx + cos(ang) * or, cy + sin(ang) * or);
            cairo_line_to(cr, cx + cos(ang) * tr, cy + sin(ang) * tr);
        }
        cairo_stroke(cr);
        break;
    }
    case GLYPH_RADIO:
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.24, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_set_line_width(cr, 1.3);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.56, -0.78, 0.78);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.56, M_PI - 0.78, M_PI + 0.78);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.92, -0.82, 0.82);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r * 0.92, M_PI - 0.82, M_PI + 0.82);
        cairo_stroke(cr);
        break;
    case GLYPH_LYRICS:
        /* Minimalist studio microphone glyph for Lyrics toggle */
        cairo_set_line_width(cr, 1.35);
        cr_rounded_rect(cr, cx - r * 0.35, cy - r * 0.88, r * 0.70, r * 1.02, r * 0.35);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy - r * 0.16, r * 0.64, M_PI * 0.14, M_PI * 0.86);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + r * 0.48);
        cairo_line_to(cr, cx, cy + r * 0.88);
        cairo_move_to(cr, cx - r * 0.38, cy + r * 0.88);
        cairo_line_to(cr, cx + r * 0.38, cy + r * 0.88);
        cairo_stroke(cr);
        break;
    case GLYPH_MUSIC_NOTE:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - r * 0.2, cy + r * 0.55);
        cairo_line_to(cr, cx - r * 0.2, cy - r * 0.65);
        cairo_line_to(cr, cx + r * 0.65, cy - r * 0.85);
        cairo_line_to(cr, cx + r * 0.65, cy + r * 0.35);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx - r * 0.45, cy + r * 0.55, r * 0.28, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + r * 0.40, cy + r * 0.35, r * 0.28, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    }
    cairo_restore(cr);
}

void cr_draw_cover(Renderer *r, cairo_t *cr, cairo_surface_t *surf,
                   double x, double y, double sz, double rad, double scale) {
    cairo_save(cr);
    cr_rounded_rect(cr, x, y, sz, sz, rad);
    cairo_clip(cr);

    if (surf) {
        int sw = cairo_image_surface_get_width(surf);
        int sh = cairo_image_surface_get_height(surf);
        if (sw > 0 && sh > 0) {
            int p_target = (int)lround(sz * scale);
            if (sw == p_target && sh == p_target) {
                /* Exact 1:1 physical-pixel blit (zero Pixman blur!) */
                cairo_save(cr);
                cairo_identity_matrix(cr);
                double px = floor(x * scale + 0.5);
                double py = floor(y * scale + 0.5);
                cairo_set_source_surface(cr, surf, px, py);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
                cairo_paint(cr);
                cairo_restore(cr);
            } else {
                cairo_translate(cr, x, y);
                cairo_scale(cr, sz / (double)sw, sz / (double)sh);
                cairo_set_source_surface(cr, surf, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
            }
        }
    } else {
        cr_set_color(cr, r->theme.surface);
        cairo_rectangle(cr, x, y, sz, sz);
        cairo_fill(cr);
        cr_draw_glyph(cr, GLYPH_MUSIC_NOTE, x + sz * 0.5, y + sz * 0.5, sz * 0.34, r->theme.dim);
    }

    cairo_restore(cr);
    cr_stroke_rounded(cr, x, y, sz, sz, rad, 1.0, r->theme.border);
}
