#define _GNU_SOURCE
#include "render.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool parse_hex(const char *s, Color *out) {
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

static void theme_defaults(Theme *t) {
    parse_hex("#09090b", &t->bg);
    parse_hex("#141417", &t->surface);
    parse_hex("#1c1c22", &t->surface_hover);
    parse_hex("#27272a", &t->border);
    parse_hex("#52525b", &t->border_strong);
    parse_hex("#e4e4e7", &t->border_hover);
    parse_hex("#e4e4e7", &t->fg);
    parse_hex("#fafafa", &t->fg_bright);
    parse_hex("#71717a", &t->muted);
    parse_hex("#f472b6", &t->accent);
    parse_hex("#09090b", &t->accent_fg);
    parse_hex("#fde68a", &t->warn);
    parse_hex("#f87171", &t->danger);

    t->radius = 12.0;
    t->popover_radius = 10.0;
    t->inner_radius = 6.0;
    t->border_width = 1.0;

    snprintf(t->font_regular, sizeof(t->font_regular),
             "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf");
    snprintf(t->font_bold, sizeof(t->font_bold),
             "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf");
}

void theme_load(Theme *t) {
    theme_defaults(t);
    const char *home = getenv("HOME");
    if (!home) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/.config/wl-widgets/theme.conf", home);
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '\0') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;
        char *ke = eq - 1;
        while (ke >= key && isspace((unsigned char)*ke)) *ke-- = '\0';
        while (*val && isspace((unsigned char)*val)) val++;
        size_t vl = strlen(val);
        while (vl > 0 && isspace((unsigned char)val[vl - 1])) val[--vl] = '\0';

        if (!strcmp(key, "bg")) parse_hex(val, &t->bg);
        else if (!strcmp(key, "surface")) parse_hex(val, &t->surface);
        else if (!strcmp(key, "surface_hover")) parse_hex(val, &t->surface_hover);
        else if (!strcmp(key, "border")) parse_hex(val, &t->border);
        else if (!strcmp(key, "border_strong")) parse_hex(val, &t->border_strong);
        else if (!strcmp(key, "border_hover")) parse_hex(val, &t->border_hover);
        else if (!strcmp(key, "fg")) parse_hex(val, &t->fg);
        else if (!strcmp(key, "fg_bright")) parse_hex(val, &t->fg_bright);
        else if (!strcmp(key, "muted")) parse_hex(val, &t->muted);
        else if (!strcmp(key, "accent")) parse_hex(val, &t->accent);
        else if (!strcmp(key, "accent_fg")) parse_hex(val, &t->accent_fg);
        else if (!strcmp(key, "warn")) parse_hex(val, &t->warn);
        else if (!strcmp(key, "radius")) t->radius = atof(val);
        else if (!strcmp(key, "popover_radius")) t->popover_radius = atof(val);
        else if (!strcmp(key, "inner_radius")) t->inner_radius = atof(val);
        else if (!strcmp(key, "border_width")) t->border_width = atof(val);
        else if (!strcmp(key, "font_regular")) snprintf(t->font_regular, sizeof(t->font_regular), "%s", val);
        else if (!strcmp(key, "font_bold")) snprintf(t->font_bold, sizeof(t->font_bold), "%s", val);
    }
    fclose(f);
}

bool renderer_init(Renderer *r) {
    memset(r, 0, sizeof(*r));
    theme_load(&r->theme);
    if (FT_Init_FreeType(&r->ft_lib) != 0) return false;
    if (FT_New_Face(r->ft_lib, r->theme.font_regular, 0, &r->ft_reg) != 0) return false;
    if (FT_New_Face(r->ft_lib, r->theme.font_bold, 0, &r->ft_bold) != 0) {
        r->ft_bold = r->ft_reg;
    }
    r->font_reg = cairo_ft_font_face_create_for_ft_face(r->ft_reg, 0);
    r->font_bold = (r->ft_bold == r->ft_reg)
                       ? cairo_font_face_reference(r->font_reg)
                       : cairo_ft_font_face_create_for_ft_face(r->ft_bold, 0);
    r->font_opts = cairo_font_options_create();
    cairo_font_options_set_antialias(r->font_opts, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(r->font_opts, CAIRO_HINT_STYLE_SLIGHT);
    return true;
}

void renderer_destroy(Renderer *r) {
    if (r->font_opts) cairo_font_options_destroy(r->font_opts);
    if (r->font_bold) cairo_font_face_destroy(r->font_bold);
    if (r->font_reg) cairo_font_face_destroy(r->font_reg);
    if (r->ft_bold && r->ft_bold != r->ft_reg) FT_Done_Face(r->ft_bold);
    if (r->ft_reg) FT_Done_Face(r->ft_reg);
    if (r->ft_lib) FT_Done_FreeType(r->ft_lib);
    memset(r, 0, sizeof(*r));
}

void cr_set_color(cairo_t *cr, Color c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

void cr_set_color_alpha(cairo_t *cr, Color c, double alpha) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * alpha);
}

void cr_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double rad) {
    if (rad < 0.0) rad = 0.0;
    if (rad > w * 0.5) rad = w * 0.5;
    if (rad > h * 0.5) rad = h * 0.5;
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
    cr_rounded_rect(cr, floor(x) + half, floor(y) + half, floor(w) - lw, floor(h) - lw, rad);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, lw);
    cairo_stroke(cr);
}

void cr_hline(cairo_t *cr, double x1, double x2, double y, Color c) {
    double yy = floor(y) + 0.5;
    cairo_move_to(cr, floor(x1), yy);
    cairo_line_to(cr, floor(x2), yy);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

void cr_vline(cairo_t *cr, double x, double y1, double y2, Color c) {
    double xx = floor(x) + 0.5;
    cairo_move_to(cr, xx, floor(y1));
    cairo_line_to(cr, xx, floor(y2));
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

static void apply_font(Renderer *r, cairo_t *cr, double size, bool bold) {
    cairo_set_font_face(cr, bold ? r->font_bold : r->font_reg);
    cairo_set_font_size(cr, size);
    if (r->font_opts) cairo_set_font_options(cr, r->font_opts);
}

static const FontMetricCache *get_font_metrics(Renderer *r, cairo_t *cr, double size, bool bold) {
    for (int i = 0; i < r->metric_count; i++) {
        if (r->metrics[i].bold == bold && fabs(r->metrics[i].size - size) < 0.05) {
            return &r->metrics[i];
        }
    }
    cairo_text_extents_t cap;
    cairo_text_extents(cr, "H", &cap);
    int slot = (r->metric_count < 16) ? r->metric_count++ : 15;
    FontMetricCache *fm = &r->metrics[slot];
    fm->size = size;
    fm->bold = bold;
    fm->char_w = cap.x_advance > 1.0 ? cap.x_advance : size * 0.6;
    fm->cap_y_bearing = cap.y_bearing;
    fm->cap_height = cap.height;
    return fm;
}

static bool is_pure_ascii(const char *s, size_t *len_out) {
    size_t n = 0;
    bool ascii = true;
    while (s[n]) {
        if ((unsigned char)s[n] >= 0x80) ascii = false;
        n++;
    }
    if (len_out) *len_out = n;
    return ascii;
}

double cr_text_width(Renderer *r, cairo_t *cr, double size, bool bold, const char *text) {
    if (!text || !*text) return 0.0;
    apply_font(r, cr, size, bold);
    size_t n = 0;
    if (is_pure_ascii(text, &n)) {
        const FontMetricCache *fm = get_font_metrics(r, cr, size, bold);
        return (double)n * fm->char_w;
    }
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    return ext.x_advance;
}

double cr_text_width_n(Renderer *r, cairo_t *cr, double size, bool bold, const char *text, size_t nbytes) {
    if (!text || nbytes == 0) return 0.0;
    char tmp[1024];
    if (nbytes >= sizeof(tmp)) nbytes = sizeof(tmp) - 1;
    memcpy(tmp, text, nbytes);
    tmp[nbytes] = '\0';
    return cr_text_width(r, cr, size, bold, tmp);
}

static size_t utf8_prev_boundary(const char *s, size_t pos) {
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && (((unsigned char)s[pos]) & 0xC0) == 0x80) pos--;
    return pos;
}

static size_t utf8_next_boundary(const char *s, size_t len, size_t pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && (((unsigned char)s[pos]) & 0xC0) == 0x80) pos++;
    return pos;
}

static void truncate_utf8(cairo_t *cr, const char *src, double max_w, char *out, size_t out_sz) {
    size_t len = strlen(src);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, src, len);
    out[len] = '\0';

    cairo_text_extents_t ext;
    cairo_text_extents(cr, out, &ext);
    if (max_w <= 0.0 || ext.x_advance <= max_w) return;

    const char *ell = "\xe2\x80\xa6"; /* … */
    size_t ell_len = 3;
    size_t lo = 0, hi = len;
    /* Binary search byte-step snapped to UTF-8 boundaries */
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        while (mid > lo && (((unsigned char)src[mid]) & 0xC0) == 0x80) mid--;
        if (mid == lo) {
            mid = utf8_next_boundary(src, len, lo);
            if (mid > hi) break;
        }
        size_t copy = mid;
        if (copy + ell_len >= out_sz) copy = out_sz - 1 - ell_len;
        memcpy(out, src, copy);
        memcpy(out + copy, ell, ell_len);
        out[copy + ell_len] = '\0';
        cairo_text_extents(cr, out, &ext);
        if (ext.x_advance <= max_w) {
            lo = mid;
        } else {
            hi = utf8_prev_boundary(src, mid);
        }
    }
    if (lo + ell_len >= out_sz) lo = out_sz - 1 - ell_len;
    memcpy(out, src, lo);
    memcpy(out + lo, ell, ell_len);
    out[lo + ell_len] = '\0';
}

void cr_draw_text(Renderer *r, cairo_t *cr, double x, double y, double max_w, double size,
                  bool bold, Color c, TextAlign align, const char *text) {
    if (!text || !*text) return;
    apply_font(r, cr, size, bold);
    const FontMetricCache *fm = get_font_metrics(r, cr, size, bold);

    char buf[1024];
    double adv = 0.0;
    size_t n = 0;
    if (is_pure_ascii(text, &n)) {
        /* O(1) monospace path: zero cairo_text_extents calls! */
        size_t max_chars = (max_w > 0.0) ? (size_t)floor(max_w / fm->char_w) : n;
        if (max_w <= 0.0 || n <= max_chars) {
            size_t cp = n < sizeof(buf) - 1 ? n : sizeof(buf) - 1;
            memcpy(buf, text, cp);
            buf[cp] = '\0';
            adv = (double)cp * fm->char_w;
        } else {
            size_t keep = (max_chars > 1) ? max_chars - 1 : 0;
            if (keep > sizeof(buf) - 5) keep = sizeof(buf) - 5;
            memcpy(buf, text, keep);
            memcpy(buf + keep, "\xe2\x80\xa6", 4);
            adv = (double)(keep + 1) * fm->char_w;
        }
    } else {
        truncate_utf8(cr, text, max_w, buf, sizeof(buf));
        cairo_text_extents_t ext;
        cairo_text_extents(cr, buf, &ext);
        adv = ext.x_advance;
    }

    double draw_x = x;
    if (align == ALIGN_CENTER && max_w > 0.0) {
        draw_x = x + (max_w - adv) * 0.5;
    } else if (align == ALIGN_RIGHT && max_w > 0.0) {
        draw_x = x + (max_w - adv);
    }
    double base_y = round(y - (fm->cap_y_bearing + fm->cap_height * 0.5));

    cr_set_color(cr, c);
    cairo_move_to(cr, round(draw_x), base_y);
    cairo_show_text(cr, buf);
}

void cr_draw_text_2line(Renderer *r, cairo_t *cr, double x, double y, double max_w,
                        double size, double line_h, bool bold, Color c, TextAlign align,
                        const char *text) {
    if (!text || !*text) return;
    apply_font(r, cr, size, bold);
    const FontMetricCache *fm = get_font_metrics(r, cr, size, bold);

    size_t len = 0;
    if (is_pure_ascii(text, &len)) {
        /* O(1) monospace 2-line wrap — eliminates ~40 cairo_text_extents calls per filename! */
        size_t max_chars = (max_w > 0.0) ? (size_t)floor(max_w / fm->char_w) : len;
        if (max_chars < 1) max_chars = 1;
        if (len <= max_chars) {
            cr_draw_text(r, cr, x, y, max_w, size, bold, c, align, text);
            return;
        }
        size_t split = max_chars;
        size_t last_break = 0;
        for (size_t i = 0; i < split; i++) {
            char ch = text[i];
            if (ch == ' ' || ch == '_' || ch == '-' || ch == '.') last_break = i + 1;
        }
        if (last_break > 0 && last_break * 2 >= split) split = last_break;

        char line1[512];
        size_t l1 = split < sizeof(line1) - 1 ? split : sizeof(line1) - 1;
        memcpy(line1, text, l1);
        while (l1 > 0 && line1[l1 - 1] == ' ') l1--;
        line1[l1] = '\0';

        const char *rest = text + split;
        while (*rest == ' ') rest++;

        cr_draw_text(r, cr, x, y, max_w, size, bold, c, align, line1);
        if (*rest) cr_draw_text(r, cr, x, y + line_h, max_w, size, bold, c, align, rest);
        return;
    }

    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    if (ext.x_advance <= max_w) {
        cr_draw_text(r, cr, x, y, max_w, size, bold, c, align, text);
        return;
    }

    size_t split = 0;
    size_t last_break = 0;
    char tmp[512];

    for (size_t pos = 0; pos < len;) {
        size_t next = utf8_next_boundary(text, len, pos);
        if (next >= sizeof(tmp)) break;
        memcpy(tmp, text, next);
        tmp[next] = '\0';
        cairo_text_extents(cr, tmp, &ext);
        if (ext.x_advance > max_w) break;
        split = next;
        char ch = text[pos];
        if (ch == ' ' || ch == '_' || ch == '-' || ch == '.') last_break = next;
        pos = next;
    }
    if (split == 0) split = utf8_next_boundary(text, len, 0);
    if (last_break > 0 && last_break * 2 >= split) split = last_break;

    char line1[512];
    size_t l1 = split;
    if (l1 >= sizeof(line1)) l1 = sizeof(line1) - 1;
    memcpy(line1, text, l1);
    while (l1 > 0 && line1[l1 - 1] == ' ') l1--;
    line1[l1] = '\0';

    const char *rest = text + split;
    while (*rest == ' ') rest++;

    cr_draw_text(r, cr, x, y, max_w, size, bold, c, align, line1);
    if (*rest) {
        cr_draw_text(r, cr, x, y + line_h, max_w, size, bold, c, align, rest);
    }
}

void cr_draw_glyph(cairo_t *cr, VecGlyph g, double cx, double cy, double sz, Color c) {
    cairo_save(cr);
    cr_set_color(cr, c);
    cairo_set_line_width(cr, 1.35);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double h = sz * 0.5;

    switch (g) {
    case GLYPH_BACK:
        cairo_move_to(cr, cx + h * 0.75, cy);
        cairo_line_to(cr, cx - h * 0.7, cy);
        cairo_move_to(cr, cx - h * 0.15, cy - h * 0.55);
        cairo_line_to(cr, cx - h * 0.75, cy);
        cairo_line_to(cr, cx - h * 0.15, cy + h * 0.55);
        cairo_stroke(cr);
        break;
    case GLYPH_FORWARD:
        cairo_move_to(cr, cx - h * 0.75, cy);
        cairo_line_to(cr, cx + h * 0.7, cy);
        cairo_move_to(cr, cx + h * 0.15, cy - h * 0.55);
        cairo_line_to(cr, cx + h * 0.75, cy);
        cairo_line_to(cr, cx + h * 0.15, cy + h * 0.55);
        cairo_stroke(cr);
        break;
    case GLYPH_UP:
        cairo_move_to(cr, cx, cy + h * 0.75);
        cairo_line_to(cr, cx, cy - h * 0.7);
        cairo_move_to(cr, cx - h * 0.55, cy - h * 0.15);
        cairo_line_to(cr, cx, cy - h * 0.75);
        cairo_line_to(cr, cx + h * 0.55, cy - h * 0.15);
        cairo_stroke(cr);
        break;
    case GLYPH_GRID: {
        double gap = 2.0;
        double box = floor((sz - gap) * 0.5);
        double x0 = floor(cx - sz * 0.5);
        double y0 = floor(cy - sz * 0.5);
        cr_rounded_rect(cr, x0, y0, box, box, 1.5);
        cr_rounded_rect(cr, x0 + box + gap, y0, box, box, 1.5);
        cr_rounded_rect(cr, x0, y0 + box + gap, box, box, 1.5);
        cr_rounded_rect(cr, x0 + box + gap, y0 + box + gap, box, box, 1.5);
        cairo_fill(cr);
        break;
    }
    case GLYPH_LIST: {
        /* Symmetric 3-row bulleted list icon snapped cleanly to integer spacing */
        double step = 4.0;
        double dot_x = round(cx - 5.0);
        double bar_x0 = round(cx - 2.0);
        double bar_x1 = round(cx + 6.0);
        double mid_y = round(cy);
        cairo_set_line_width(cr, 1.4);
        for (int i = -1; i <= 1; i++) {
            double yy = mid_y + (double)i * step;
            cairo_arc(cr, dot_x, yy, 1.0, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_move_to(cr, bar_x0, yy);
            cairo_line_to(cr, bar_x1, yy);
            cairo_stroke(cr);
        }
        break;
    }
    case GLYPH_CHEVRON_DOWN:
        cairo_move_to(cr, cx - h * 0.55, cy - h * 0.22);
        cairo_line_to(cr, cx, cy + h * 0.35);
        cairo_line_to(cr, cx + h * 0.55, cy - h * 0.22);
        cairo_stroke(cr);
        break;
    case GLYPH_CHEVRON_RIGHT:
        cairo_move_to(cr, cx - h * 0.22, cy - h * 0.5);
        cairo_line_to(cr, cx + h * 0.32, cy);
        cairo_line_to(cr, cx - h * 0.22, cy + h * 0.5);
        cairo_stroke(cr);
        break;
    case GLYPH_EJECT:
        cairo_move_to(cr, cx, cy - h * 0.65);
        cairo_line_to(cr, cx + h * 0.72, cy + h * 0.12);
        cairo_line_to(cr, cx - h * 0.72, cy + h * 0.12);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_rectangle(cr, floor(cx - h * 0.72), floor(cy + h * 0.36), ceil(sz * 0.72), 1.8);
        cairo_fill(cr);
        break;
    case GLYPH_LOCK: {
        double bw = sz * 0.72, bh = sz * 0.52;
        cr_rounded_rect(cr, cx - bw * 0.5, cy - bh * 0.12, bw, bh, 1.5);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy - bh * 0.15, bw * 0.28, M_PI, 0.0);
        cairo_stroke(cr);
        break;
    }
    case GLYPH_SEARCH:
        cairo_arc(cr, cx - h * 0.18, cy - h * 0.18, h * 0.56, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx + h * 0.24, cy + h * 0.24);
        cairo_line_to(cr, cx + h * 0.78, cy + h * 0.78);
        cairo_stroke(cr);
        break;
    case GLYPH_CLOSE:
        cairo_move_to(cr, cx - h * 0.55, cy - h * 0.55);
        cairo_line_to(cr, cx + h * 0.55, cy + h * 0.55);
        cairo_move_to(cr, cx + h * 0.55, cy - h * 0.55);
        cairo_line_to(cr, cx - h * 0.55, cy + h * 0.55);
        cairo_stroke(cr);
        break;
    case GLYPH_HOME:
        cairo_move_to(cr, cx - h * 0.8, cy - h * 0.05);
        cairo_line_to(cr, cx, cy - h * 0.78);
        cairo_line_to(cr, cx + h * 0.8, cy - h * 0.05);
        cairo_move_to(cr, cx - h * 0.55, cy - h * 0.15);
        cairo_line_to(cr, cx - h * 0.55, cy + h * 0.72);
        cairo_line_to(cr, cx + h * 0.55, cy + h * 0.72);
        cairo_line_to(cr, cx + h * 0.55, cy - h * 0.15);
        cairo_stroke(cr);
        break;
    case GLYPH_DESKTOP:
        cr_rounded_rect(cr, cx - h * 0.8, cy - h * 0.65, sz * 0.8, sz * 0.58, 1.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.35, cy + h * 0.72);
        cairo_line_to(cr, cx + h * 0.35, cy + h * 0.72);
        cairo_move_to(cr, cx, cy + h * 0.51);
        cairo_line_to(cr, cx, cy + h * 0.72);
        cairo_stroke(cr);
        break;
    case GLYPH_FOLDER:
        cairo_move_to(cr, cx - h * 0.8, cy - h * 0.58);
        cairo_line_to(cr, cx - h * 0.18, cy - h * 0.58);
        cairo_line_to(cr, cx + h * 0.02, cy - h * 0.34);
        cairo_line_to(cr, cx + h * 0.8, cy - h * 0.34);
        cairo_line_to(cr, cx + h * 0.8, cy + h * 0.64);
        cairo_line_to(cr, cx - h * 0.8, cy + h * 0.64);
        cairo_close_path(cr);
        cairo_stroke(cr);
        break;
    case GLYPH_DOCUMENTS:
        cairo_move_to(cr, cx - h * 0.58, cy - h * 0.76);
        cairo_line_to(cr, cx + h * 0.18, cy - h * 0.76);
        cairo_line_to(cr, cx + h * 0.58, cy - h * 0.34);
        cairo_line_to(cr, cx + h * 0.58, cy + h * 0.76);
        cairo_line_to(cr, cx - h * 0.58, cy + h * 0.76);
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.28, cy + h * 0.08);
        cairo_line_to(cr, cx + h * 0.28, cy + h * 0.08);
        cairo_move_to(cr, cx - h * 0.28, cy + h * 0.38);
        cairo_line_to(cr, cx + h * 0.16, cy + h * 0.38);
        cairo_stroke(cr);
        break;
    case GLYPH_DOWNLOADS:
        cairo_move_to(cr, cx, cy - h * 0.75);
        cairo_line_to(cr, cx, cy + h * 0.28);
        cairo_move_to(cr, cx - h * 0.45, cy - h * 0.12);
        cairo_line_to(cr, cx, cy + h * 0.32);
        cairo_line_to(cr, cx + h * 0.45, cy - h * 0.12);
        cairo_move_to(cr, cx - h * 0.7, cy + h * 0.68);
        cairo_line_to(cr, cx + h * 0.7, cy + h * 0.68);
        cairo_stroke(cr);
        break;
    case GLYPH_MUSIC:
        cairo_move_to(cr, cx - h * 0.25, cy + h * 0.48);
        cairo_line_to(cr, cx - h * 0.25, cy - h * 0.56);
        cairo_line_to(cr, cx + h * 0.6, cy - h * 0.72);
        cairo_line_to(cr, cx + h * 0.6, cy + h * 0.34);
        cairo_stroke(cr);
        cairo_arc(cr, cx - h * 0.45, cy + h * 0.52, h * 0.24, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_arc(cr, cx + h * 0.4, cy + h * 0.38, h * 0.24, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_PICTURES:
        cr_rounded_rect(cr, cx - h * 0.78, cy - h * 0.62, sz * 0.78, sz * 0.62, 1.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.62, cy + h * 0.44);
        cairo_line_to(cr, cx - h * 0.16, cy - h * 0.02);
        cairo_line_to(cr, cx + h * 0.16, cy + h * 0.26);
        cairo_line_to(cr, cx + h * 0.42, cy + h * 0.04);
        cairo_line_to(cr, cx + h * 0.66, cy + h * 0.44);
        cairo_stroke(cr);
        cairo_arc(cr, cx + h * 0.32, cy - h * 0.25, 1.3, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_VIDEOS:
        cr_rounded_rect(cr, cx - h * 0.78, cy - h * 0.58, sz * 0.78, sz * 0.58, 1.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.18, cy - h * 0.26);
        cairo_line_to(cr, cx + h * 0.34, cy);
        cairo_line_to(cr, cx - h * 0.18, cy + h * 0.26);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
    case GLYPH_GAMES:
        cr_rounded_rect(cr, cx - h * 0.82, cy - h * 0.48, sz * 0.82, sz * 0.48, 3.0);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.46, cy);
        cairo_line_to(cr, cx - h * 0.16, cy);
        cairo_move_to(cr, cx - h * 0.31, cy - h * 0.15);
        cairo_line_to(cr, cx - h * 0.31, cy + h * 0.15);
        cairo_stroke(cr);
        cairo_arc(cr, cx + h * 0.36, cy - h * 0.08, 1.1, 0, 2 * M_PI);
        cairo_arc(cr, cx + h * 0.18, cy + h * 0.1, 1.1, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_TRASH:
        cairo_move_to(cr, cx - h * 0.72, cy - h * 0.48);
        cairo_line_to(cr, cx + h * 0.72, cy - h * 0.48);
        cairo_move_to(cr, cx - h * 0.26, cy - h * 0.72);
        cairo_line_to(cr, cx + h * 0.26, cy - h * 0.72);
        cairo_move_to(cr, cx - h * 0.54, cy - h * 0.46);
        cairo_line_to(cr, cx - h * 0.44, cy + h * 0.72);
        cairo_line_to(cr, cx + h * 0.44, cy + h * 0.72);
        cairo_line_to(cr, cx + h * 0.54, cy - h * 0.46);
        cairo_stroke(cr);
        break;
    case GLYPH_DRIVE:
        cr_rounded_rect(cr, cx - h * 0.78, cy - h * 0.52, sz * 0.78, sz * 0.52, 2.0);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.78, cy + h * 0.12);
        cairo_line_to(cr, cx + h * 0.78, cy + h * 0.12);
        cairo_stroke(cr);
        cairo_arc(cr, cx + h * 0.42, cy + h * 0.32, 1.1, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_PLUS:
        cairo_move_to(cr, cx - h * 0.6, cy);
        cairo_line_to(cr, cx + h * 0.6, cy);
        cairo_move_to(cr, cx, cy - h * 0.6);
        cairo_line_to(cr, cx, cy + h * 0.6);
        cairo_stroke(cr);
        break;
    case GLYPH_EYE:
        cairo_move_to(cr, cx - h * 0.85, cy);
        cairo_curve_to(cr, cx - h * 0.35, cy - h * 0.65, cx + h * 0.35, cy - h * 0.65, cx + h * 0.85, cy);
        cairo_curve_to(cr, cx + h * 0.35, cy + h * 0.65, cx - h * 0.35, cy + h * 0.65, cx - h * 0.85, cy);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy, h * 0.24, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case GLYPH_EYE_OFF:
        cairo_move_to(cr, cx - h * 0.85, cy);
        cairo_curve_to(cr, cx - h * 0.35, cy - h * 0.65, cx + h * 0.35, cy - h * 0.65, cx + h * 0.85, cy);
        cairo_curve_to(cr, cx + h * 0.35, cy + h * 0.65, cx - h * 0.35, cy + h * 0.65, cx - h * 0.85, cy);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.7, cy + h * 0.65);
        cairo_line_to(cr, cx + h * 0.7, cy - h * 0.65);
        cairo_stroke(cr);
        break;
    case GLYPH_TERMINAL:
        cr_rounded_rect(cr, cx - h * 0.8, cy - h * 0.62, sz * 0.8, sz * 0.62, 1.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.46, cy - h * 0.22);
        cairo_line_to(cr, cx - h * 0.16, cy + h * 0.04);
        cairo_line_to(cr, cx - h * 0.46, cy + h * 0.3);
        cairo_move_to(cr, cx + h * 0.04, cy + h * 0.3);
        cairo_line_to(cr, cx + h * 0.46, cy + h * 0.3);
        cairo_stroke(cr);
        break;
    case GLYPH_PIN:
        /* Quiet vertical pushpin matching DESIGN.md Specimen 02 */
        cairo_move_to(cr, cx - h * 0.48, cy - h * 0.68);
        cairo_line_to(cr, cx + h * 0.48, cy - h * 0.68);
        cairo_move_to(cr, cx - h * 0.32, cy - h * 0.68);
        cairo_line_to(cr, cx - h * 0.38, cy + h * 0.05);
        cairo_line_to(cr, cx + h * 0.38, cy + h * 0.05);
        cairo_line_to(cr, cx + h * 0.32, cy - h * 0.68);
        cairo_move_to(cr, cx - h * 0.58, cy + h * 0.08);
        cairo_line_to(cr, cx + h * 0.58, cy + h * 0.08);
        cairo_move_to(cr, cx, cy + h * 0.08);
        cairo_line_to(cr, cx, cy + h * 0.78);
        cairo_stroke(cr);
        break;
    case GLYPH_SYMLINK:
        /* Crisp diagonal north-east arrow */
        cairo_move_to(cr, cx - h * 0.55, cy + h * 0.55);
        cairo_line_to(cr, cx + h * 0.55, cy - h * 0.55);
        cairo_move_to(cr, cx - h * 0.05, cy - h * 0.55);
        cairo_line_to(cr, cx + h * 0.55, cy - h * 0.55);
        cairo_line_to(cr, cx + h * 0.55, cy + h * 0.05);
        cairo_stroke(cr);
        break;
    case GLYPH_GEAR: {
        double r_in = h * 0.34, r_out = h * 0.66;
        cairo_arc(cr, cx, cy, r_in, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy, r_out * 0.86, 0, 2 * M_PI);
        cairo_stroke(cr);
        for (int k = 0; k < 6; k++) {
            double ang = (double)k * (M_PI / 3.0);
            cairo_move_to(cr, cx + cos(ang) * (r_out * 0.85), cy + sin(ang) * (r_out * 0.85));
            cairo_line_to(cr, cx + cos(ang) * (h * 0.88), cy + sin(ang) * (h * 0.88));
        }
        cairo_stroke(cr);
        break;
    }
    case GLYPH_ARCHIVE:
        cr_rounded_rect(cr, cx - h * 0.76, cy - h * 0.68, sz * 0.76, sz * 0.68, 1.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - h * 0.76, cy - h * 0.24);
        cairo_line_to(cr, cx + h * 0.76, cy - h * 0.24);
        cairo_move_to(cr, cx - h * 0.24, cy + h * 0.14);
        cairo_line_to(cr, cx + h * 0.24, cy + h * 0.14);
        cairo_stroke(cr);
        break;
    }
    cairo_restore(cr);
}

void cr_blit_surface_exact(cairo_t *cr, cairo_surface_t *surf, double lx, double ly,
                           double scale, double alpha) {
    if (!surf) return;
    cairo_save(cr);
    cairo_identity_matrix(cr);
    double px = round(lx * scale);
    double py = round(ly * scale);
    cairo_set_source_surface(cr, surf, px, py);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
    if (alpha < 0.99) cairo_paint_with_alpha(cr, alpha);
    else cairo_paint(cr);
    cairo_restore(cr);
}
