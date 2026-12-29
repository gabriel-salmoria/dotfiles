#define _GNU_SOURCE
#include "render.h"
#include "icons.h"

#include <cairo-ft.h>
#include <ctype.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    double r, g, b, a;
} RColor;

typedef struct {
    RColor bg;
    RColor bg_hover;
    RColor surface;
    RColor surface_hover;
    RColor border;
    RColor border_hover;
    RColor fg;
    RColor fg_bright;
    RColor body;
    RColor muted;
    RColor accent;
    double radius;
    double inner_radius;
    char font_regular[PATH_MAX];
    char font_bold[PATH_MAX];
} RTheme;

struct WlnRender {
    RTheme theme;
    FT_Library ft_lib;
    FT_Face ft_reg;
    FT_Face ft_bold;
    cairo_font_face_t *font_reg;
    cairo_font_face_t *font_bold;
    /* Tiny 1x1 measurement surface for hit-testing action chip widths cleanly */
    cairo_surface_t *meas_surf;
    cairo_t *meas_cr;
};

static bool parse_hex(const char *s, RColor *out) {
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

static void theme_defaults(RTheme *t) {
    parse_hex("#09090b", &t->bg);
    parse_hex("#111115", &t->bg_hover);
    parse_hex("#141417", &t->surface);
    parse_hex("#1c1c22", &t->surface_hover);
    parse_hex("#27272a", &t->border);
    parse_hex("#3f3f46", &t->border_hover);
    parse_hex("#e4e4e7", &t->fg);
    parse_hex("#fafafa", &t->fg_bright);
    parse_hex("#a1a1aa", &t->body);
    parse_hex("#71717a", &t->muted);
    parse_hex("#f472b6", &t->accent);
    t->radius = 10.0;
    t->inner_radius = 6.0;
    snprintf(t->font_regular, sizeof(t->font_regular),
             "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf");
    snprintf(t->font_bold, sizeof(t->font_bold),
             "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf");
}

static void theme_load(RTheme *t) {
    theme_defaults(t);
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
        if (!*p || *p == '#' || *p == ';') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p, *val = eq + 1;
        char *ke = key + strlen(key);
        while (ke > key && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*val && isspace((unsigned char)*val)) val++;
        char *ve = val + strlen(val);
        while (ve > val && isspace((unsigned char)ve[-1])) *--ve = '\0';

        if (strcmp(key, "bg") == 0)                 parse_hex(val, &t->bg);
        else if (strcmp(key, "surface") == 0)       parse_hex(val, &t->surface);
        else if (strcmp(key, "surface_hover") == 0) parse_hex(val, &t->surface_hover);
        else if (strcmp(key, "border") == 0)        parse_hex(val, &t->border);
        else if (strcmp(key, "fg") == 0)            parse_hex(val, &t->fg);
        else if (strcmp(key, "fg_bright") == 0)     parse_hex(val, &t->fg_bright);
        else if (strcmp(key, "muted") == 0)         parse_hex(val, &t->muted);
        else if (strcmp(key, "accent") == 0)        parse_hex(val, &t->accent);
        else if (strcmp(key, "popover_radius") == 0) t->radius = atof(val);
        else if (strcmp(key, "inner_radius") == 0)  t->inner_radius = atof(val);
        else if (strcmp(key, "font_regular") == 0)  snprintf(t->font_regular, sizeof(t->font_regular), "%s", val);
        else if (strcmp(key, "font_bold") == 0)     snprintf(t->font_bold, sizeof(t->font_bold), "%s", val);
    }
    fclose(f);
}

static void fonts_free(WlnRender *r) {
    if (r->font_reg)  { cairo_font_face_destroy(r->font_reg);  r->font_reg = NULL; }
    if (r->font_bold) { cairo_font_face_destroy(r->font_bold); r->font_bold = NULL; }
    if (r->ft_reg)    { FT_Done_Face(r->ft_reg);   r->ft_reg = NULL; }
    if (r->ft_bold)   { FT_Done_Face(r->ft_bold);  r->ft_bold = NULL; }
}

static void fonts_load(WlnRender *r) {
    fonts_free(r);
    if (!r->ft_lib) return;
    if (FT_New_Face(r->ft_lib, r->theme.font_regular, 0, &r->ft_reg) == 0)
        r->font_reg = cairo_ft_font_face_create_for_ft_face(r->ft_reg, 0);
    if (FT_New_Face(r->ft_lib, r->theme.font_bold, 0, &r->ft_bold) == 0)
        r->font_bold = cairo_ft_font_face_create_for_ft_face(r->ft_bold, 0);
}

WlnRender *wln_render_create(void) {
    WlnRender *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    FT_Init_FreeType(&r->ft_lib);
    theme_load(&r->theme);
    fonts_load(r);
    r->meas_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    r->meas_cr = cairo_create(r->meas_surf);
    return r;
}

void wln_render_destroy(WlnRender *r) {
    if (!r) return;
    if (r->meas_cr)   cairo_destroy(r->meas_cr);
    if (r->meas_surf) cairo_surface_destroy(r->meas_surf);
    fonts_free(r);
    if (r->ft_lib) FT_Done_FreeType(r->ft_lib);
    free(r);
}

void wln_render_reload_theme(WlnRender *r) {
    if (!r) return;
    theme_load(&r->theme);
    fonts_load(r);
}

int wln_render_stack_height(int nvis) {
    if (nvis <= 0) return 0;
    return nvis * WLN_TOAST_H + (nvis - 1) * WLN_STACK_GAP;
}

/* ---------- Drawing Primitives ---------- */

static void set_col(cairo_t *cr, RColor c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double rad) {
    if (w < 0.0) w = 0.0;
    if (h < 0.0) h = 0.0;
    if (rad > w * 0.5) rad = w * 0.5;
    if (rad > h * 0.5) rad = h * 0.5;
    if (rad < 0.0) rad = 0.0;
    double deg = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -90.0 * deg, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, 90.0 * deg);
    cairo_arc(cr, x + rad, y + h - rad, rad, 90.0 * deg, 180.0 * deg);
    cairo_arc(cr, x + rad, y + rad, rad, 180.0 * deg, 270.0 * deg);
    cairo_close_path(cr);
}

static void select_font(WlnRender *r, cairo_t *cr, double sz, bool bold) {
    cairo_font_face_t *ff = bold ? r->font_bold : r->font_reg;
    if (!ff) ff = r->font_bold ? r->font_bold : r->font_reg;
    if (ff) cairo_set_font_face(cr, ff);
    else cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                                bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, sz);
}

static double snap_px(uint32_t scale_num, double v) {
    double s = (scale_num > 0) ? ((double)scale_num / 120.0) : 1.0;
    return round(v * s) / s;
}

static void draw_text_cap(WlnRender *r, cairo_t *cr, uint32_t scale_num,
                          const char *text, double x, double cy, double sz,
                          bool bold, RColor col, bool center_x) {
    select_font(r, cr, sz, bold);
    cairo_text_extents_t ext, cap;
    cairo_text_extents(cr, text, &ext);
    cairo_text_extents(cr, "H", &cap);
    double dx = center_x ? (x - ext.x_advance * 0.5) : x;
    double cap_h = (-cap.y_bearing > 1.0) ? -cap.y_bearing : sz * 0.72;
    double dy = cy + cap_h * 0.5;
    set_col(cr, col);
    cairo_move_to(cr, snap_px(scale_num, dx), snap_px(scale_num, dy));
    cairo_show_text(cr, text);
}

static void draw_text_ellipsis(WlnRender *r, cairo_t *cr, uint32_t scale_num,
                               const char *text, double x, double cy, double max_w,
                               double sz, bool bold, RColor col) {
    if (!text || !text[0] || max_w <= 6.0) return;
    select_font(r, cr, sz, bold);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    if (ext.x_advance <= max_w) {
        draw_text_cap(r, cr, scale_num, text, x, cy, sz, bold, col, false);
        return;
    }
    char buf[264];
    size_t len = strlen(text);
    if (len > sizeof(buf) - 5) len = sizeof(buf) - 5;
    while (len > 0) {
        len--;
        while (len > 0 && (((unsigned char)text[len] & 0xc0) == 0x80)) len--;
        memcpy(buf, text, len);
        size_t tlen = len;
        while (tlen > 0 && buf[tlen - 1] == ' ') tlen--;
        memcpy(buf + tlen, "\xe2\x80\xa6", 4); /* … + NUL */
        cairo_text_extents(cr, buf, &ext);
        if (ext.x_advance <= max_w || len == 0) {
            draw_text_cap(r, cr, scale_num, buf, x, cy, sz, bold, col, false);
            return;
        }
    }
}

static void draw_icon(WlnRender *r, cairo_t *cr, uint32_t scale_num,
                      const char *glyph, double cx, double cy, double sz, RColor col) {
    select_font(r, cr, sz, false);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, glyph, &ext);
    double dx = cx - (ext.x_bearing + ext.width * 0.5);
    double dy = cy - (ext.y_bearing + ext.height * 0.5);
    set_col(cr, col);
    cairo_move_to(cr, snap_px(scale_num, dx), snap_px(scale_num, dy));
    cairo_show_text(cr, glyph);
}

/* ---------- Shared Toast Geometry for Draw & Hit-Test ---------- */

typedef struct {
    double x, y, w, h;
    int action_idx;
} ChipRect;

typedef struct {
    ChipRect chips[2];
    int nchips;
    double text_max_w;
    bool has_close;
    double close_x, close_y, close_w, close_h;
} ToastLayout;

static void layout_toast(WlnRender *r, const WlnNotif *n, double ty, ToastLayout *lo) {
    memset(lo, 0, sizeof(*lo));
    double right = (double)WLN_TOAST_W - 12.0;

    select_font(r, r->meas_cr, 10.5, true);
    for (int i = 0; i < n->nactions && lo->nchips < 2; i++) {
        cairo_text_extents_t ext;
        cairo_text_extents(r->meas_cr, n->actions[i].label, &ext);
        double cw = ceil(ext.x_advance) + 20.0;
        if (cw < 44.0) cw = 44.0;
        if (cw > 104.0) cw = 104.0;
        double cx = right - cw;
        /* Always reserve >= 136px for text column (starting at x=60) */
        if (cx - 10.0 - 60.0 < 136.0) break;
        ChipRect *c = &lo->chips[lo->nchips++];
        c->x = cx;
        c->y = ty + 18.0;
        c->w = cw;
        c->h = 24.0;
        c->action_idx = i;
        right = cx - 6.0;
    }

    if (lo->nchips > 0) {
        lo->text_max_w = (right + 6.0) - 10.0 - 60.0;
        lo->has_close = false;
    } else {
        lo->text_max_w = (double)WLN_TOAST_W - 60.0 - 28.0;
        lo->has_close = true;
        lo->close_x = (double)WLN_TOAST_W - 28.0;
        lo->close_y = ty + 4.0;
        lo->close_w = 24.0;
        lo->close_h = 24.0;
    }
}

WlnHit wln_render_hit_test(WlnRender *r, WlnStore *st, double px, double py) {
    WlnHit out = { WLN_HIT_NONE, -1, -1 };
    if (!r || !st) return out;
    if (px < 0.0 || px > (double)WLN_TOAST_W || py < 0.0) return out;

    int nvis = wln_store_visible_count(st);
    for (int i = 0; i < nvis; i++) {
        double ty = (double)i * (double)(WLN_TOAST_H + WLN_STACK_GAP);
        if (py < ty || py > ty + (double)WLN_TOAST_H) continue;
        WlnNotif *n = wln_store_visible_at(st, i);
        if (!n) break;

        ToastLayout lo;
        layout_toast(r, n, ty, &lo);

        for (int c = 0; c < lo.nchips; c++) {
            const ChipRect *cr = &lo.chips[c];
            if (px >= cr->x && px <= cr->x + cr->w && py >= cr->y && py <= cr->y + cr->h) {
                out.kind = WLN_HIT_ACTION;
                out.vis_idx = i;
                out.action_idx = cr->action_idx;
                return out;
            }
        }
        if (lo.has_close && px >= lo.close_x && px <= lo.close_x + lo.close_w &&
            py >= lo.close_y && py <= lo.close_y + lo.close_h) {
            out.kind = WLN_HIT_CLOSE;
            out.vis_idx = i;
            return out;
        }
        out.kind = WLN_HIT_BODY;
        out.vis_idx = i;
        return out;
    }
    return out;
}

static void draw_close_x(cairo_t *cr, double cx, double cy, RColor col) {
    double h = 3.2;
    set_col(cr, col);
    cairo_set_line_width(cr, 1.25);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, cx - h, cy - h);
    cairo_line_to(cr, cx + h, cy + h);
    cairo_move_to(cr, cx + h, cy - h);
    cairo_line_to(cr, cx - h, cy + h);
    cairo_stroke(cr);
}

void wln_render_draw(WlnRender *r, cairo_t *cr, WlnStore *st,
                     uint32_t scale_num, WlnHit hover) {
    if (!r || !cr || !st) return;
    const RTheme *t = &r->theme;
    int nvis = wln_store_visible_count(st);

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_restore(cr);

    for (int i = 0; i < nvis; i++) {
        WlnNotif *n = wln_store_visible_at(st, i);
        if (!n) continue;

        double ty = (double)i * (double)(WLN_TOAST_H + WLN_STACK_GAP);
        bool is_crit = (n->urgency == WLN_URG_CRITICAL);
        bool is_hov  = (hover.kind != WLN_HIT_NONE && hover.vis_idx == i);

        ToastLayout lo;
        layout_toast(r, n, ty, &lo);

        /* 1. Opaque Void Rose card plane */
        rounded_rect(cr, 0.0, ty, (double)WLN_TOAST_W, (double)WLN_TOAST_H, t->radius);
        set_col(cr, is_hov ? t->bg_hover : t->bg);
        cairo_fill(cr);

        /* 2. Half-pixel aligned 1px hairline border (rose strictly on critical) */
        rounded_rect(cr, 0.5, ty + 0.5,
                     (double)WLN_TOAST_W - 1.0, (double)WLN_TOAST_H - 1.0,
                     t->radius - 0.5);
        set_col(cr, is_crit ? t->accent : t->border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        /* 3. Left 36x36 slot: cropped thumbnail OR crisp Nerd Font glyph */
        if (n->thumb) {
            cairo_save(cr);
            rounded_rect(cr, 12.0, ty + 12.0, 36.0, 36.0, t->inner_radius);
            cairo_clip(cr);
            cairo_translate(cr, 12.0, ty + 12.0);
            cairo_scale(cr, 36.0 / (double)WLN_THUMB_PX, 36.0 / (double)WLN_THUMB_PX);
            cairo_set_source_surface(cr, n->thumb, 0.0, 0.0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);

            /* Subtle inner hairline frame so dark screenshots remain legible */
            rounded_rect(cr, 12.5, ty + 12.5, 35.0, 35.0, t->inner_radius - 0.5);
            set_col(cr, t->border);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        } else {
            const char *glyph = wln_category_glyph(n->icon_name, n->app_name, n->summary, is_crit);
            draw_icon(r, cr, scale_num, glyph, 30.0, ty + 30.0, 18.0,
                      is_crit ? t->accent : t->fg_bright);
        }

        /* 4. Text column: 1-line summary + 1-line body */
        if (n->body[0]) {
            draw_text_ellipsis(r, cr, scale_num, n->summary,
                               60.0, ty + 22.0, lo.text_max_w, 11.8, true, t->fg_bright);
            draw_text_ellipsis(r, cr, scale_num, n->body,
                               60.0, ty + 39.5, lo.text_max_w, 10.5, false, t->body);
        } else {
            draw_text_ellipsis(r, cr, scale_num, n->summary,
                               60.0, ty + 30.0, lo.text_max_w, 11.8, true, t->fg_bright);
        }

        /* 5. Action chips (if any) */
        for (int c = 0; c < lo.nchips; c++) {
            const ChipRect *crct = &lo.chips[c];
            bool chov = (is_hov && hover.kind == WLN_HIT_ACTION &&
                         hover.action_idx == crct->action_idx);
            rounded_rect(cr, crct->x, crct->y, crct->w, crct->h, t->inner_radius);
            set_col(cr, chov ? t->border : t->surface_hover);
            cairo_fill(cr);

            rounded_rect(cr, crct->x + 0.5, crct->y + 0.5,
                         crct->w - 1.0, crct->h - 1.0, t->inner_radius - 0.5);
            set_col(cr, chov ? t->border_hover : t->border);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            draw_text_cap(r, cr, scale_num, n->actions[crct->action_idx].label,
                          crct->x + crct->w * 0.5, crct->y + crct->h * 0.5,
                          10.5, true, t->fg_bright, true);
        }

        /* 6. Quiet hover × dismiss button (when no action chip occupies right edge) */
        if (is_hov && lo.has_close) {
            bool xhov = (hover.kind == WLN_HIT_CLOSE);
            draw_close_x(cr, lo.close_x + lo.close_w * 0.5,
                         lo.close_y + lo.close_h * 0.5,
                         xhov ? t->fg_bright : t->muted);
        }

        /* 7. Optional 2px rose progress hairline tucked inside bottom edge */
        if (n->progress >= 0) {
            double px0 = 10.0;
            double pw = (double)WLN_TOAST_W - 20.0;
            double py0 = ty + (double)WLN_TOAST_H - 3.5;
            rounded_rect(cr, px0, py0, pw, 2.0, 1.0);
            set_col(cr, t->surface_hover);
            cairo_fill(cr);
            if (n->progress > 0) {
                double fw = pw * ((double)n->progress / 100.0);
                if (fw < 2.0) fw = 2.0;
                rounded_rect(cr, px0, py0, fw, 2.0, 1.0);
                set_col(cr, t->accent);
                cairo_fill(cr);
            }
        }
    }
}
