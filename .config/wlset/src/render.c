#define _GNU_SOURCE
#include "render.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Color cr_hex(unsigned int rgb) {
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
        *out = cr_hex(v);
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
    t->bg            = cr_hex(0x09090b);
    t->surface       = cr_hex(0x141417);
    t->surface_hover = cr_hex(0x1c1c22);
    t->border        = cr_hex(0x27272a);
    t->border_strong = cr_hex(0x3f3f46);
    t->border_hover  = cr_hex(0xe4e4e7);
    t->fg            = cr_hex(0xe4e4e7);
    t->fg_bright     = cr_hex(0xfafafa);
    t->muted         = cr_hex(0x71717a);
    t->muted_hi      = cr_hex(0x94949e);
    t->dim           = cr_hex(0x52525b);
    t->accent        = cr_hex(0xf472b6);
    t->accent_fg     = cr_hex(0x09090b);
    t->warn          = cr_hex(0xfde68a);
    t->danger        = cr_hex(0xf87171);

    t->radius         = 12.0;
    t->popover_radius = 10.0;
    t->inner_radius   = 6.0;
    t->border_width   = 1.0;

    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    if (xdg && xdg[0]) snprintf(path, sizeof(path), "%s/wl-widgets/theme.conf", xdg);
    else if (home && home[0]) snprintf(path, sizeof(path), "%s/.config/wl-widgets/theme.conf", home);
    else return;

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
        char *k = p, *v = eq + 1;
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

void renderer_reload_theme(Renderer *r) {
    if (!r) return;
    theme_load(&r->theme);
}

void renderer_destroy(Renderer *r) {
    if (!r) return;
    if (r->desc_reg) pango_font_description_free(r->desc_reg);
    if (r->desc_bold) pango_font_description_free(r->desc_bold);
    if (r->font_opts) cairo_font_options_destroy(r->font_opts);
    memset(r, 0, sizeof(*r));
}

void cr_set_color(cairo_t *cr, Color c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }
void cr_set_color_alpha(cairo_t *cr, Color c, double a) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * a); }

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
    cairo_new_path(cr);
    cr_rounded_rect(cr, x, y, w, h, rad);
    cr_set_color(cr, c);
    cairo_fill(cr);
}

void cr_stroke_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, double lw, Color c) {
    double half = lw * 0.5;
    cairo_new_path(cr);
    cr_rounded_rect(cr, x + half, y + half, w - lw, h - lw, rad);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, lw);
    cairo_stroke(cr);
}

void cr_hline(cairo_t *cr, double x1, double x2, double y, Color c) {
    cairo_new_path(cr);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.0);
    double py = floor(y) + 0.5;
    cairo_move_to(cr, x1, py);
    cairo_line_to(cr, x2, py);
    cairo_stroke(cr);
}

void cr_vline(cairo_t *cr, double x, double y1, double y2, Color c) {
    cairo_new_path(cr);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.0);
    double px = floor(x) + 0.5;
    cairo_move_to(cr, px, y1);
    cairo_line_to(cr, px, y2);
    cairo_stroke(cr);
}

void cr_dot(cairo_t *cr, double cx, double cy, double rad, Color c) {
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, rad, 0, 2 * M_PI);
    cr_set_color(cr, c);
    cairo_fill(cr);
}

double cr_text_width_n(Renderer *r, cairo_t *cr, double size, bool bold, const char *text, size_t n) {
    if (!text || n == 0) return 0.0;
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), r->font_opts);
    PangoFontDescription *desc = bold ? r->desc_bold : r->desc_reg;
    pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text, (int)n);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    g_object_unref(layout);
    return (double)pw;
}

double cr_text_width(Renderer *r, cairo_t *cr, double size, bool bold, const char *text) {
    if (!text || !*text) return 0.0;
    return cr_text_width_n(r, cr, size, bold, text, strlen(text));
}

void cr_draw_text_mid(Renderer *r, cairo_t *cr, double x, double cy, double max_w,
                      double size, bool bold, Color c, TextAlign align, const char *text) {
    if (!text || !*text) return;
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), r->font_opts);
    PangoFontDescription *desc = bold ? r->desc_bold : r->desc_reg;
    pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    if (max_w > 0.0) {
        pango_layout_set_width(layout, (int)(max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    if (align == ALIGN_CENTER) pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    else if (align == ALIGN_RIGHT) pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
    else pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    pango_layout_set_text(layout, text, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    cr_set_color(cr, c);
    double tx = x;
    if (max_w <= 0.0) {
        if (align == ALIGN_CENTER) tx = x - pw * 0.5;
        else if (align == ALIGN_RIGHT) tx = x - pw;
    }
    cairo_move_to(cr, floor(tx + 0.5), floor(cy - ph * 0.5 + 0.5));
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

double cr_draw_text_wrap(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                         Color c, TextAlign align, const char *text, int max_lines) {
    if (!text || !*text || max_w <= 10.0) return 0.0;
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), r->font_opts);
    pango_font_description_set_absolute_size(r->desc_reg, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, r->desc_reg);
    pango_layout_set_width(layout, (int)(max_w * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_spacing(layout, 3 * PANGO_SCALE);
    if (align == ALIGN_CENTER) pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    else if (align == ALIGN_RIGHT) pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
    else pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    if (max_lines > 0) {
        pango_layout_set_height(layout, -max_lines);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    pango_layout_set_text(layout, text, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    cr_set_color(cr, c);
    cairo_move_to(cr, floor(x + 0.5), floor(y + 0.5));
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    return (double)ph;
}

void cr_draw_switch(Renderer *r, cairo_t *cr, double x, double cy, bool on, bool hovered) {
    Theme *th = &r->theme;
    double w = 30.0, h = 16.0;
    double y = cy - h * 0.5;
    Color track = on ? th->accent : (hovered ? th->border_strong : th->border);
    cr_fill_rounded(cr, x, y, w, h, h * 0.5, track);
    double kr = 5.5;
    double kx = on ? (x + w - kr - 2.5) : (x + kr + 2.5);
    cr_dot(cr, kx, cy, kr, on ? th->accent_fg : th->fg_bright);
}

void cr_draw_slider(Renderer *r, cairo_t *cr, double x, double cy, double w,
                    double val, bool centered_zero, bool hovered) {
    Theme *th = &r->theme;
    if (val < 0.0) val = 0.0;
    if (val > 1.0) val = 1.0;
    double thk = hovered ? 4.0 : 3.5;
    cr_fill_rounded(cr, x, cy - thk * 0.5, w, thk, thk * 0.5, th->border);
    if (centered_zero) {
        double mid = x + w * 0.5;
        double kx = x + val * w;
        cr_vline(cr, mid, cy - 5.5, cy + 5.5, th->border_strong);
        double fx = fmin(mid, kx), fw = fabs(kx - mid);
        if (fw > 1.0) cr_fill_rounded(cr, fx, cy - thk * 0.5, fw, thk, thk * 0.5, th->accent);
        cr_dot(cr, kx, cy, hovered ? 6.0 : 5.5, th->fg_bright);
    } else {
        double fw = w * val;
        if (fw > 1.0) cr_fill_rounded(cr, x, cy - thk * 0.5, fw, thk, thk * 0.5, th->accent);
        cr_dot(cr, x + fw, cy, hovered ? 6.0 : 5.5, th->fg_bright);
    }
}

void cr_draw_glyph(cairo_t *cr, VecGlyph g, double cx, double cy, double sz, Color c) {
    double s = sz / 12.0;
    cairo_save(cr);
    cairo_new_path(cr);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.3);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (g) {
    case GLYPH_OVERVIEW:
        cr_rounded_rect(cr, cx-5.5*s, cy-5.5*s, 4.5*s, 4.5*s, 1.0*s); cairo_stroke(cr);
        cr_rounded_rect(cr, cx+1.0*s, cy-5.5*s, 4.5*s, 4.5*s, 1.0*s); cairo_stroke(cr);
        cr_rounded_rect(cr, cx-5.5*s, cy+1.0*s, 4.5*s, 4.5*s, 1.0*s); cairo_stroke(cr);
        cr_rounded_rect(cr, cx+1.0*s, cy+1.0*s, 4.5*s, 4.5*s, 1.0*s); cairo_stroke(cr);
        break;
    case GLYPH_DISPLAY:
        cr_rounded_rect(cr, cx-6.0*s, cy-4.5*s, 12.0*s, 7.5*s, 1.3*s); cairo_stroke(cr);
        cairo_move_to(cr, cx-2.5*s, cy+5.0*s); cairo_line_to(cr, cx+2.5*s, cy+5.0*s);
        cairo_move_to(cr, cx, cy+3.0*s); cairo_line_to(cr, cx, cy+5.0*s);
        cairo_stroke(cr);
        break;
    case GLYPH_WALLPAPER:
        cr_rounded_rect(cr, cx-5.8*s, cy-4.5*s, 11.6*s, 9.0*s, 1.4*s); cairo_stroke(cr);
        cairo_move_to(cr, cx-4.5*s, cy+3.2*s); cairo_line_to(cr, cx-1.2*s, cy-0.5*s);
        cairo_line_to(cr, cx+1.3*s, cy+1.8*s); cairo_line_to(cr, cx+3.2*s, cy-0.2*s);
        cairo_line_to(cr, cx+4.8*s, cy+3.2*s); cairo_stroke(cr);
        break;
    case GLYPH_APPEARANCE:
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, 5.5*s, 0, 2*M_PI); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx-2.0*s, cy-1.8*s, 1.0*s, 0, 2*M_PI); cairo_fill(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx+2.0*s, cy-1.8*s, 1.0*s, 0, 2*M_PI); cairo_fill(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx-1.8*s, cy+2.0*s, 1.0*s, 0, 2*M_PI); cairo_fill(cr);
        break;
    case GLYPH_WM:
        cr_rounded_rect(cr, cx-5.8*s, cy-4.8*s, 11.6*s, 9.6*s, 1.3*s); cairo_stroke(cr);
        cairo_move_to(cr, cx-0.5*s, cy-4.8*s); cairo_line_to(cr, cx-0.5*s, cy+4.8*s);
        cairo_move_to(cr, cx-0.5*s, cy); cairo_line_to(cr, cx+5.8*s, cy);
        cairo_stroke(cr);
        break;
    case GLYPH_MOUSE:
        cr_rounded_rect(cr, cx-4.0*s, cy-5.8*s, 8.0*s, 11.6*s, 4.0*s); cairo_stroke(cr);
        cairo_move_to(cr, cx, cy-3.5*s); cairo_line_to(cr, cx, cy-1.0*s); cairo_stroke(cr);
        break;
    case GLYPH_KEYBOARD:
        cr_rounded_rect(cr, cx-6.2*s, cy-4.0*s, 12.4*s, 8.0*s, 1.4*s); cairo_stroke(cr);
        cairo_move_to(cr, cx-3.8*s, cy-1.4*s); cairo_line_to(cr, cx-2.4*s, cy-1.4*s);
        cairo_move_to(cr, cx-0.7*s, cy-1.4*s); cairo_line_to(cr, cx+0.7*s, cy-1.4*s);
        cairo_move_to(cr, cx+2.4*s, cy-1.4*s); cairo_line_to(cr, cx+3.8*s, cy-1.4*s);
        cairo_move_to(cr, cx-3.2*s, cy+1.6*s); cairo_line_to(cr, cx+3.2*s, cy+1.6*s);
        cairo_stroke(cr);
        break;
    case GLYPH_SHORTCUTS:
        cairo_move_to(cr, cx-4.5*s, cy-2.5*s); cairo_line_to(cr, cx-1.5*s, cy); cairo_line_to(cr, cx-4.5*s, cy+2.5*s);
        cairo_move_to(cr, cx+0.5*s, cy+2.5*s); cairo_line_to(cr, cx+4.8*s, cy+2.5*s);
        cairo_stroke(cr);
        break;
    case GLYPH_NETWORK:
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy+3.5*s, 1.1*s, 0, 2*M_PI); cairo_fill(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy+3.5*s, 3.8*s, -M_PI*0.78, -M_PI*0.22); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy+3.5*s, 6.8*s, -M_PI*0.78, -M_PI*0.22); cairo_stroke(cr);
        break;
    case GLYPH_BLUETOOTH:
        cairo_move_to(cr, cx-2.5*s, cy-2.5*s); cairo_line_to(cr, cx+2.8*s, cy+2.5*s);
        cairo_line_to(cr, cx, cy+5.2*s); cairo_line_to(cr, cx, cy-5.2*s);
        cairo_line_to(cr, cx+2.8*s, cy-2.5*s); cairo_line_to(cr, cx-2.5*s, cy+2.5*s);
        cairo_stroke(cr);
        break;
    case GLYPH_SOUND:
        cairo_move_to(cr, cx-5.2*s, cy-1.8*s); cairo_line_to(cr, cx-2.8*s, cy-1.8*s);
        cairo_line_to(cr, cx+0.5*s, cy-4.5*s); cairo_line_to(cr, cx+0.5*s, cy+4.5*s);
        cairo_line_to(cr, cx-2.8*s, cy+1.8*s); cairo_line_to(cr, cx-5.2*s, cy+1.8*s);
        cairo_close_path(cr); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx+1.5*s, cy, 3.4*s, -0.75, 0.75); cairo_stroke(cr);
        break;
    case GLYPH_PHONE:
        cr_rounded_rect(cr, cx-3.6*s, cy-5.6*s, 7.2*s, 11.2*s, 1.4*s); cairo_stroke(cr);
        cairo_move_to(cr, cx-1.0*s, cy+3.6*s); cairo_line_to(cr, cx+1.0*s, cy+3.6*s); cairo_stroke(cr);
        break;
    case GLYPH_POWER:
        cairo_move_to(cr, cx+0.8*s, cy-5.5*s); cairo_line_to(cr, cx-3.2*s, cy+0.4*s);
        cairo_line_to(cr, cx+0.2*s, cy+0.4*s); cairo_line_to(cr, cx-0.8*s, cy+5.5*s);
        cairo_line_to(cr, cx+3.2*s, cy-0.4*s); cairo_line_to(cr, cx-0.2*s, cy-0.4*s);
        cairo_close_path(cr); cairo_stroke(cr);
        break;
    case GLYPH_NOTIFY:
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy-1.2*s, 3.6*s, M_PI, 2*M_PI);
        cairo_line_to(cr, cx+4.4*s, cy+3.0*s); cairo_line_to(cr, cx-4.4*s, cy+3.0*s);
        cairo_close_path(cr); cairo_stroke(cr);
        cairo_move_to(cr, cx-1.2*s, cy+4.8*s); cairo_line_to(cr, cx+1.2*s, cy+4.8*s); cairo_stroke(cr);
        break;
    case GLYPH_APPS:
        cairo_new_sub_path(cr); cairo_arc(cr, cx-3.0*s, cy-3.0*s, 1.5*s, 0, 2*M_PI); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx+3.0*s, cy-3.0*s, 1.5*s, 0, 2*M_PI); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx-3.0*s, cy+3.0*s, 1.5*s, 0, 2*M_PI); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx+3.0*s, cy+3.0*s, 1.5*s, 0, 2*M_PI); cairo_stroke(cr);
        break;
    case GLYPH_SYSTEM:
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, 5.2*s, 0, 2*M_PI); cairo_stroke(cr);
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy-2.1*s, 0.7*s, 0, 2*M_PI); cairo_fill(cr);
        cairo_move_to(cr, cx, cy-0.2*s); cairo_line_to(cr, cx, cy+2.8*s); cairo_stroke(cr);
        break;
    case GLYPH_SEARCH:
        cairo_new_sub_path(cr); cairo_arc(cr, cx-1.2*s, cy-1.2*s, 4.0*s, 0, 2*M_PI); cairo_stroke(cr);
        cairo_move_to(cr, cx+1.8*s, cy+1.8*s); cairo_line_to(cr, cx+4.8*s, cy+4.8*s); cairo_stroke(cr);
        break;
    case GLYPH_SUN:
        cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, 2.8*s, 0, 2*M_PI); cairo_stroke(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * M_PI * 0.25;
            cairo_move_to(cr, cx + cos(a)*4.6*s, cy + sin(a)*4.6*s);
            cairo_line_to(cr, cx + cos(a)*6.0*s, cy + sin(a)*6.0*s);
        }
        cairo_stroke(cr);
        break;
    case GLYPH_BACK:
        cairo_set_line_width(cr, 1.45);
        cairo_move_to(cr, cx + sz*0.22, cy - sz*0.42);
        cairo_line_to(cr, cx - sz*0.22, cy);
        cairo_line_to(cr, cx + sz*0.22, cy + sz*0.42);
        cairo_stroke(cr);
        break;
    case GLYPH_FORWARD:
        cairo_set_line_width(cr, 1.45);
        cairo_move_to(cr, cx - sz*0.22, cy - sz*0.42);
        cairo_line_to(cr, cx + sz*0.22, cy);
        cairo_line_to(cr, cx - sz*0.22, cy + sz*0.42);
        cairo_stroke(cr);
        break;
    case GLYPH_CHEVRON_DOWN:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - sz*0.38, cy - sz*0.18);
        cairo_line_to(cr, cx, cy + sz*0.22);
        cairo_line_to(cr, cx + sz*0.38, cy - sz*0.18);
        cairo_stroke(cr);
        break;
    case GLYPH_CHEVRON_UP:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - sz*0.38, cy + sz*0.18);
        cairo_line_to(cr, cx, cy - sz*0.22);
        cairo_line_to(cr, cx + sz*0.38, cy + sz*0.18);
        cairo_stroke(cr);
        break;
    case GLYPH_CLOSE:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - sz*0.36, cy - sz*0.36);
        cairo_line_to(cr, cx + sz*0.36, cy + sz*0.36);
        cairo_move_to(cr, cx + sz*0.36, cy - sz*0.36);
        cairo_line_to(cr, cx - sz*0.36, cy + sz*0.36);
        cairo_stroke(cr);
        break;
    case GLYPH_PLUS:
        cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, cx - sz*0.42, cy); cairo_line_to(cr, cx + sz*0.42, cy);
        cairo_move_to(cr, cx, cy - sz*0.42); cairo_line_to(cr, cx, cy + sz*0.42);
        cairo_stroke(cr);
        break;
    case GLYPH_CHECK:
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, cx - sz*0.38, cy + sz*0.02);
        cairo_line_to(cr, cx - sz*0.10, cy + sz*0.32);
        cairo_line_to(cr, cx + sz*0.42, cy - sz*0.30);
        cairo_stroke(cr);
        break;
    case GLYPH_COPY:
        cr_rounded_rect(cr, cx-1.5*s, cy-3.5*s, 6.0*s, 7.5*s, 1.0*s); cairo_stroke(cr);
        cairo_move_to(cr, cx-1.5*s, cy+2.5*s);
        cairo_line_to(cr, cx-4.2*s, cy+2.5*s);
        cairo_line_to(cr, cx-4.2*s, cy-5.0*s);
        cairo_line_to(cr, cx+1.8*s, cy-5.0*s);
        cairo_line_to(cr, cx+1.8*s, cy-3.5*s);
        cairo_stroke(cr);
        break;
    case GLYPH_PIN:
        cairo_move_to(cr, cx-3.2*s, cy-4.5*s); cairo_line_to(cr, cx+3.2*s, cy-4.5*s);
        cairo_move_to(cr, cx-2.2*s, cy-4.5*s); cairo_line_to(cr, cx-2.8*s, cy+0.5*s);
        cairo_line_to(cr, cx+2.8*s, cy+0.5*s); cairo_line_to(cr, cx+2.2*s, cy-4.5*s);
        cairo_move_to(cr, cx, cy+0.5*s); cairo_line_to(cr, cx, cy+5.2*s);
        cairo_stroke(cr);
        break;
    case GLYPH_MUTE:
        cairo_move_to(cr, cx-5.4*s, cy-1.8*s); cairo_line_to(cr, cx-3.0*s, cy-1.8*s);
        cairo_line_to(cr, cx+0.2*s, cy-4.5*s); cairo_line_to(cr, cx+0.2*s, cy+4.5*s);
        cairo_line_to(cr, cx-3.0*s, cy+1.8*s); cairo_line_to(cr, cx-5.4*s, cy+1.8*s);
        cairo_close_path(cr); cairo_stroke(cr);
        cairo_move_to(cr, cx+2.2*s, cy-2.2*s); cairo_line_to(cr, cx+5.6*s, cy+2.2*s);
        cairo_move_to(cr, cx+5.6*s, cy-2.2*s); cairo_line_to(cr, cx+2.2*s, cy+2.2*s);
        cairo_stroke(cr);
        break;
    case GLYPH_LOCK:
        cr_rounded_rect(cr, cx-4.0*s, cy-0.5*s, 8.0*s, 5.5*s, 1.2*s); cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy-1.2*s, 2.5*s, M_PI, 2.0*M_PI);
        cairo_line_to(cr, cx+2.5*s, cy-0.5*s);
        cairo_move_to(cr, cx-2.5*s, cy-1.2*s);
        cairo_line_to(cr, cx-2.5*s, cy-0.5*s);
        cairo_stroke(cr);
        break;
    case GLYPH_EYE:
        cairo_move_to(cr, cx-5.5*s, cy);
        cairo_curve_to(cr, cx-2.5*s, cy-4.2*s, cx+2.5*s, cy-4.2*s, cx+5.5*s, cy);
        cairo_curve_to(cr, cx+2.5*s, cy+4.2*s, cx-2.5*s, cy+4.2*s, cx-5.5*s, cy);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, 1.6*s, 0, 2.0*M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_EYE_OFF:
        cairo_move_to(cr, cx-5.5*s, cy);
        cairo_curve_to(cr, cx-2.5*s, cy-4.2*s, cx+2.5*s, cy-4.2*s, cx+5.5*s, cy);
        cairo_curve_to(cr, cx+2.5*s, cy+4.2*s, cx-2.5*s, cy+4.2*s, cx-5.5*s, cy);
        cairo_stroke(cr);
        cairo_move_to(cr, cx-4.8*s, cy-4.2*s);
        cairo_line_to(cr, cx+4.8*s, cy+4.2*s);
        cairo_stroke(cr);
        break;
    }
    cairo_restore(cr);
}

void cr_draw_wifi_bars(cairo_t *cr, double cx, double cy, int bars, Color active_c, Color dim_c) {
    if (bars < 0) bars = 0;
    if (bars > 4) bars = 4;
    double bw = 2.2, gap = 2.0, total = 4.0 * bw + 3.0 * gap;
    double x0 = cx - total * 0.5;
    double base_y = cy + 5.5;
    for (int i = 0; i < 4; i++) {
        double bh = 3.0 + i * 2.5;
        cr_fill_rounded(cr, x0 + i * (bw + gap), base_y - bh, bw, bh, 0.8,
                        (i < bars) ? active_c : dim_c);
    }
}

void cr_draw_scrollbar(cairo_t *cr, double right_x, double top_y, double view_h,
                       double scroll, double max_scroll, Color c) {
    if (max_scroll <= 1.0 || view_h <= 24.0) return;
    double total_h = view_h + max_scroll;
    double track_h = view_h - 12.0;
    double th = fmax(26.0, track_h * (view_h / total_h));
    if (th > track_h) th = track_h;
    double frac = scroll / max_scroll;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double ty = top_y + 6.0 + (track_h - th) * frac;
    cr_fill_rounded(cr, right_x - 5.0, ty, 3.0, th, 1.5, c);
}

void cr_draw_image_cover(cairo_t *cr, cairo_surface_t *img, double x, double y,
                         double w, double h, double rad, Color fallback) {
    if (!img || cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) {
        cr_fill_rounded(cr, x, y, w, h, rad, fallback);
        return;
    }
    int iw = cairo_image_surface_get_width(img);
    int ih = cairo_image_surface_get_height(img);
    if (iw <= 0 || ih <= 0) {
        cr_fill_rounded(cr, x, y, w, h, rad, fallback);
        return;
    }
    double sx = w / (double)iw, sy = h / (double)ih;
    double sc = fmax(sx, sy);
    double dw = iw * sc, dh = ih * sc;
    double ox = x + (w - dw) * 0.5;
    double oy = y + (h - dh) * 0.5;
    cairo_save(cr);
    cairo_new_path(cr);
    cr_rounded_rect(cr, x, y, w, h, rad);
    cairo_clip(cr);
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
}
