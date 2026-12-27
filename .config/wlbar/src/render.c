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
    parse_hex("#e4e4e7", &t->border_hover);
    parse_hex("#e4e4e7", &t->fg);
    parse_hex("#fafafa", &t->fg_bright);
    parse_hex("#a1a1aa", &t->fg_dim);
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

static void theme_load(Theme *t) {
    theme_defaults(t);
    const char *home = getenv("HOME");
    if (!home) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%.3900s/.config/wl-widgets/theme.conf", home);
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
        char *key = p, *val = eq + 1;
        char *ke = eq;
        while (ke > key && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*val && isspace((unsigned char)*val)) val++;
        char *ve = val + strlen(val);
        while (ve > val && isspace((unsigned char)ve[-1])) *--ve = '\0';

        if (!strcmp(key, "bg")) parse_hex(val, &t->bg);
        else if (!strcmp(key, "surface")) parse_hex(val, &t->surface);
        else if (!strcmp(key, "surface_hover")) parse_hex(val, &t->surface_hover);
        else if (!strcmp(key, "border")) parse_hex(val, &t->border);
        else if (!strcmp(key, "border_hover")) parse_hex(val, &t->border_hover);
        else if (!strcmp(key, "fg")) parse_hex(val, &t->fg);
        else if (!strcmp(key, "fg_bright")) parse_hex(val, &t->fg_bright);
        else if (!strcmp(key, "fg_dim")) parse_hex(val, &t->fg_dim);
        else if (!strcmp(key, "muted")) parse_hex(val, &t->muted);
        else if (!strcmp(key, "accent")) parse_hex(val, &t->accent);
        else if (!strcmp(key, "accent_fg")) parse_hex(val, &t->accent_fg);
        else if (!strcmp(key, "warn")) parse_hex(val, &t->warn);
        else if (!strcmp(key, "danger")) parse_hex(val, &t->danger);
        else if (!strcmp(key, "radius")) t->radius = strtod(val, NULL);
        else if (!strcmp(key, "popover_radius")) t->popover_radius = strtod(val, NULL);
        else if (!strcmp(key, "inner_radius")) t->inner_radius = strtod(val, NULL);
        else if (!strcmp(key, "border_width")) t->border_width = strtod(val, NULL);
        else if (!strcmp(key, "font_regular")) snprintf(t->font_regular, sizeof(t->font_regular), "%s", val);
        else if (!strcmp(key, "font_bold")) snprintf(t->font_bold, sizeof(t->font_bold), "%s", val);
    }
    fclose(f);
}

static void load_fonts(Renderer *r) {
    if (r->font_reg)  { cairo_font_face_destroy(r->font_reg);  r->font_reg = NULL; }
    if (r->font_bold) { cairo_font_face_destroy(r->font_bold); r->font_bold = NULL; }
    if (r->ft_reg)    { FT_Done_Face(r->ft_reg);   r->ft_reg = NULL; }
    if (r->ft_bold)   { FT_Done_Face(r->ft_bold);  r->ft_bold = NULL; }
    if (!r->ft_lib) return;

    if (FT_New_Face(r->ft_lib, r->theme.font_regular, 0, &r->ft_reg) == 0) {
        r->font_reg = cairo_ft_font_face_create_for_ft_face(r->ft_reg, 0);
    }
    if (FT_New_Face(r->ft_lib, r->theme.font_bold, 0, &r->ft_bold) == 0) {
        r->font_bold = cairo_ft_font_face_create_for_ft_face(r->ft_bold, 0);
    }
}

bool render_init(Renderer *r) {
    memset(r, 0, sizeof(*r));
    theme_load(&r->theme);
    if (FT_Init_FreeType(&r->ft_lib) != 0) r->ft_lib = NULL;
    load_fonts(r);
    return true;
}

void render_reload_theme(Renderer *r) {
    if (!r) return;
    theme_load(&r->theme);
    load_fonts(r);
}

void render_destroy(Renderer *r) {
    if (!r) return;
    if (r->font_reg)  cairo_font_face_destroy(r->font_reg);
    if (r->font_bold) cairo_font_face_destroy(r->font_bold);
    if (r->ft_reg)    FT_Done_Face(r->ft_reg);
    if (r->ft_bold)   FT_Done_Face(r->ft_bold);
    if (r->ft_lib)    FT_Done_FreeType(r->ft_lib);
    memset(r, 0, sizeof(*r));
}

void utf8_truncate_chars(const char *src, size_t max_chars, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src || !*src || max_chars == 0) return;

    size_t chars = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p) {
        if ((*p & 0xC0) != 0x80) chars++;
        p++;
    }
    if (chars <= max_chars) {
        snprintf(dst, dst_sz, "%s", src);
        return;
    }

    size_t keep = (max_chars > 1) ? max_chars - 1 : 1;
    size_t out_i = 0, seen = 0;
    p = (const unsigned char *)src;
    while (*p) {
        size_t clen = 1;
        if ((*p & 0x80) == 0) clen = 1;
        else if ((*p & 0xE0) == 0xC0) clen = 2;
        else if ((*p & 0xF0) == 0xE0) clen = 3;
        else if ((*p & 0xF8) == 0xF0) clen = 4;

        for (size_t k = 1; k < clen; k++) {
            if (!p[k]) { clen = k; break; }
        }
        if (seen >= keep) break;
        if (out_i + clen + 4 >= dst_sz) break;
        memcpy(dst + out_i, p, clen);
        out_i += clen;
        p += clen;
        seen++;
    }
    if (out_i + 3 < dst_sz) {
        dst[out_i++] = (char)0xE2;
        dst[out_i++] = (char)0x80;
        dst[out_i++] = (char)0xA6; /* … */
    }
    dst[out_i] = '\0';
}

/* ---------- Cairo Primitives ---------- */

static void set_color(cairo_t *cr, Color c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static void path_rounded(cairo_t *cr, double x, double y, double w, double h, double rad) {
    if (rad > h * 0.5) rad = h * 0.5;
    if (rad > w * 0.5) rad = w * 0.5;
    if (rad < 0.0) rad = 0.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rad, y + rad, rad, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rad, y + h - rad, rad, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rad, y + h - rad, rad, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rad, y + rad, rad, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

static void fill_rounded(cairo_t *cr, double x, double y, double w, double h, double rad, Color c) {
    set_color(cr, c);
    path_rounded(cr, x, y, w, h, rad);
    cairo_fill(cr);
}

static void stroke_rounded(cairo_t *cr, double x, double y, double w, double h,
                           double rad, double lw, Color c) {
    double off = lw * 0.5;
    set_color(cr, c);
    cairo_set_line_width(cr, lw);
    path_rounded(cr, x + off, y + off, w - lw, h - lw, fmax(0.0, rad - off));
    cairo_stroke(cr);
}

static void select_font(const Renderer *r, cairo_t *cr, double size, bool bold) {
    cairo_font_face_t *ff = bold ? (r->font_bold ? r->font_bold : r->font_reg)
                                 : (r->font_reg ? r->font_reg : r->font_bold);
    if (ff) cairo_set_font_face(cr, ff);
    else cairo_select_font_face(cr, "JetBrainsMono Nerd Font",
                                CAIRO_FONT_SLANT_NORMAL,
                                bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}

static double text_width(const Renderer *r, cairo_t *cr, double size, bool bold, const char *txt) {
    if (!txt || !*txt) return 0.0;
    select_font(r, cr, size, bold);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, txt, &ext);
    return ext.x_advance;
}

static void draw_text_center_y(const Renderer *r, cairo_t *cr, double x, double cy,
                               double size, bool bold, Color c, const char *txt) {
    if (!txt || !*txt) return;
    select_font(r, cr, size, bold);
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    double baseline = cy + (fe.ascent - fe.descent) * 0.5;
    set_color(cr, c);
    cairo_move_to(cr, floor(x), round(baseline));
    cairo_show_text(cr, txt);
}

static void push_hit(BarLayout *lay, PillKind kind, int sub_idx,
                     double x, double y, double w, double h, double anchor_x) {
    if (!lay || lay->count >= MAX_BAR_HITS) return;
    BarHit *bh = &lay->hits[lay->count++];
    bh->kind = kind;
    bh->sub_idx = sub_idx;
    bh->x = x;
    bh->y = y;
    bh->w = w;
    bh->h = h;
    bh->anchor_x = anchor_x;
}

/* ---------- Helper Formatters (matching waybar/config.jsonc 1:1) ---------- */

static const char *backlight_icon(int pct) {
    if (pct < 34) return "\xf3\xb0\x83\x9e"; /* 󰃞 */
    if (pct < 67) return "\xf3\xb0\x83\x9f"; /* 󰃟 */
    return "\xf3\xb0\x83\xa0";               /* 󰃠 */
}

static const char *audio_icon(int pct) {
    if (pct < 34) return "\xf3\xb0\x95\xbf"; /* 󰕿 */
    if (pct < 67) return "\xf3\xb0\x96\x80"; /* 󰖀 */
    return "\xf3\xb0\x95\xbe";               /* 󰕾 */
}

static const char *battery_icon(int pct, BatStatus st) {
    if (st == BAT_CHARGING) return "\xf3\xb0\x82\x84"; /* 󰂄 */
    if (st == BAT_PLUGGED)  return "\xf3\xb0\x9a\xa5"; /* 󰚥 */
    if (pct <= 15) return "\xf3\xb0\x81\xba"; /* 󰁺 */
    if (pct <= 35) return "\xf3\xb0\x81\xbc"; /* 󰁼 */
    if (pct <= 60) return "\xf3\xb0\x81\xbe"; /* 󰁾 */
    if (pct <= 85) return "\xf3\xb0\x82\x80"; /* 󰂀 */
    return "\xf3\xb0\x81\xb9";                /* 󰁹 */
}

static void draw_simple_pill(const Renderer *r, cairo_t *cr, BarLayout *lay,
                             PillKind kind, double x, double y, double w, double h,
                             const char *txt, Color fg, Color border, bool hovered) {
    const Theme *th = &r->theme;
    fill_rounded(cr, x, y, w, h, BAR_PILL_RADIUS, th->bg);
    stroke_rounded(cr, x, y, w, h, BAR_PILL_RADIUS, 1.0, hovered ? th->border_hover : border);
    double tw = text_width(r, cr, BAR_FONT_SIZE, true, txt);
    double tx = x + (w - tw) * 0.5;
    draw_text_center_y(r, cr, tx, y + h * 0.5, BAR_FONT_SIZE, true,
                       hovered ? th->fg_bright : fg, txt);
    push_hit(lay, kind, -1, x, y, w, h, x + w * 0.5);
}

/* ---------- Full Bar Layout & Draw ---------- */

void render_bar(const Renderer *r, cairo_t *cr, int logical_w, int logical_h,
                const BarSnap *snap, PillKind hov_kind, int hov_sub,
                BarLayout *out_layout) {
    (void)logical_h;
    const Theme *th = &r->theme;
    if (out_layout) memset(out_layout, 0, sizeof(*out_layout));

    /* Clear entire bar surface to transparent so floating pills sit cleanly over wallpaper */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_restore(cr);

    double py = BAR_TOP_MARGIN;
    double ph = BAR_PILL_H;
    double pad_x = 10.0;

    /* 1. LEFT: Workspaces pill (ext-workspace-v1) */
    int vis_idx[MAX_WS_ITEMS];
    int nvis = 0;
    for (int i = 0; i < snap->ws_count && nvis < MAX_WS_ITEMS; i++) {
        if (!snap->ws[i].hidden) vis_idx[nvis++] = i;
    }
    if (nvis > 0) {
        double btn_w[MAX_WS_ITEMS];
        double total_w = 8.0; /* 4px left + 4px right inner padding */
        for (int i = 0; i < nvis; i++) {
            const WsSnap *ws = &snap->ws[vis_idx[i]];
            double tw = text_width(r, cr, BAR_FONT_SIZE, true, ws->name);
            btn_w[i] = ceil(tw) + 18.0; /* matches Waybar workspace pill cadence */
            if (btn_w[i] < 25.0) btn_w[i] = 25.0;
            total_w += btn_w[i];
        }
        double wx = BAR_SIDE_MARGIN;
        fill_rounded(cr, wx, py, total_w, ph, BAR_PILL_RADIUS, th->bg);
        stroke_rounded(cr, wx, py, total_w, ph, BAR_PILL_RADIUS, 1.0, th->border);

        double bx = wx + 4.0;
        for (int i = 0; i < nvis; i++) {
            int real_i = vis_idx[i];
            const WsSnap *ws = &snap->ws[real_i];
            bool hov = (hov_kind == PILL_WS_ITEM && hov_sub == real_i);
            if (ws->active || hov) {
                fill_rounded(cr, bx, py + 2.0, btn_w[i], ph - 4.0, BAR_WS_RADIUS, th->surface);
            }
            Color wc = ws->urgent ? th->accent
                                  : ((ws->active || hov) ? th->fg_bright : th->muted);
            double tw = text_width(r, cr, BAR_FONT_SIZE, true, ws->name);
            draw_text_center_y(r, cr, bx + (btn_w[i] - tw) * 0.5, py + ph * 0.5,
                               BAR_FONT_SIZE, true, wc, ws->name);
            push_hit(out_layout, PILL_WS_ITEM, real_i, bx, py, btn_w[i], ph, bx + btn_w[i] * 0.5);
            bx += btn_w[i];
        }
    }

    /* 2. CENTER: Clock pill (dead-center on logical_w) */
    if (snap->clock_str[0]) {
        double tw = text_width(r, cr, BAR_FONT_SIZE, true, snap->clock_str);
        double cw = ceil(tw) + pad_x * 2.0;
        double cx = floor(((double)logical_w - cw) * 0.5);
        bool hov = (hov_kind == PILL_CLOCK);
        draw_simple_pill(r, cr, out_layout, PILL_CLOCK, cx, py, cw, ph,
                         snap->clock_str, th->fg_bright, th->border, hov);
    }

    /* 3. RIGHT: Build right-to-left so every pill hugs BAR_SIDE_MARGIN cleanly */
    double rx = (double)logical_w - BAR_SIDE_MARGIN;

    /* 3a. Power button (󰐥) */
    {
        const char *ptxt = "\xf3\xb0\x90\xa5"; /* 󰐥 */
        double tw = text_width(r, cr, BAR_FONT_SIZE, true, ptxt);
        double pw = ceil(tw) + 18.0; /* padding: 2px 9px */
        rx -= pw;
        draw_simple_pill(r, cr, out_layout, PILL_POWER, rx, py, pw, ph,
                         ptxt, th->fg, th->border, hov_kind == PILL_POWER);
        rx -= BAR_PILL_GAP;
    }

    /* 3b. Battery + Power Profile grouped pill */
    if (snap->has_battery) {
        char btxt[32];
        snprintf(btxt, sizeof(btxt), "%s %d%%", battery_icon(snap->bat_pct, snap->bat_status), snap->bat_pct);
        bool show_boost = (snap->power_profile == PROF_PERF || snap->power_profile == PROF_GAMEMODE);
        const char *boost_ico = "\xf3\xb0\x93\x85"; /* 󰓅 */

        double bw_bat = ceil(text_width(r, cr, BAR_FONT_SIZE, true, btxt));
        double bw_boost = show_boost ? ceil(text_width(r, cr, BAR_FONT_SIZE, true, boost_ico)) : 0.0;
        double gw = pad_x * 2.0 + bw_bat + (show_boost ? (6.0 + bw_boost) : 0.0);
        rx -= gw;

        bool hov = (hov_kind == PILL_BATTERY);
        fill_rounded(cr, rx, py, gw, ph, BAR_PILL_RADIUS, th->bg);
        stroke_rounded(cr, rx, py, gw, ph, BAR_PILL_RADIUS, 1.0, hov ? th->border_hover : th->border);

        Color bcol = th->fg;
        if (snap->bat_status == BAT_DISCHARGING) {
            if (snap->bat_pct <= 3) bcol = th->accent;
            else if (snap->bat_pct <= 10) bcol = th->warn;
        }
        draw_text_center_y(r, cr, rx + pad_x, py + ph * 0.5, BAR_FONT_SIZE, true,
                           hov ? th->fg_bright : bcol, btxt);
        if (show_boost) {
            draw_text_center_y(r, cr, rx + pad_x + bw_bat + 6.0, py + ph * 0.5,
                               BAR_FONT_SIZE, true, th->accent, boost_ico);
        }
        push_hit(out_layout, PILL_BATTERY, -1, rx, py, gw, ph, rx + gw * 0.5);
        rx -= BAR_PILL_GAP;
    }

    /* 3c. Bluetooth pill */
    {
        char bt_full[96], bt_disp[96];
        Color bcol = th->fg;
        if (snap->bt_kind == BT_OFF) {
            snprintf(bt_disp, sizeof(bt_disp), "\xf3\xb0\x82\xb2"); /* 󰂲 */
            bcol = th->muted;
        } else if (snap->bt_kind == BT_CONNECTED && snap->bt_alias[0]) {
            if (snap->bt_battery >= 0) {
                snprintf(bt_full, sizeof(bt_full), "\xf3\xb0\x82\xb1 %s %d%%", snap->bt_alias, snap->bt_battery);
            } else {
                snprintf(bt_full, sizeof(bt_full), "\xf3\xb0\x82\xb1 %s", snap->bt_alias);
            }
            utf8_truncate_chars(bt_full, 18, bt_disp, sizeof(bt_disp));
        } else {
            snprintf(bt_disp, sizeof(bt_disp), "\xf3\xb0\x82\xaf"); /* 󰂯 */
        }
        double bw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, bt_disp)) + pad_x * 2.0;
        rx -= bw;
        draw_simple_pill(r, cr, out_layout, PILL_BLUETOOTH, rx, py, bw, ph,
                         bt_disp, bcol, th->border, hov_kind == PILL_BLUETOOTH);
        rx -= BAR_PILL_GAP;
    }

    /* 3d. VPN pill */
    {
        char vtxt[32];
        Color vcol = th->fg;
        double hpad = pad_x;
        if (snap->vpn_connected) {
            snprintf(vtxt, sizeof(vtxt), "\xf3\xb0\x96\x82 %s", snap->vpn_cc[0] ? snap->vpn_cc : "ON"); /* 󰖂 */
        } else {
            snprintf(vtxt, sizeof(vtxt), "\xf3\xb0\x92\x99"); /* 󰒙 */
            vcol = th->muted;
            hpad = 9.0;
        }
        double vw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, vtxt)) + hpad * 2.0;
        rx -= vw;
        draw_simple_pill(r, cr, out_layout, PILL_VPN, rx, py, vw, ph,
                         vtxt, vcol, th->border, hov_kind == PILL_VPN);
        rx -= BAR_PILL_GAP;
    }

    /* 3e. Network pill */
    {
        char nfull[96], ndisp[96];
        Color ncol = th->fg;
        if (snap->net_kind == NET_WIFI && snap->net_label[0]) {
            snprintf(nfull, sizeof(nfull), "\xf3\xb0\xa4\xa8  %s", snap->net_label); /* 󰤨  */
            utf8_truncate_chars(nfull, 18, ndisp, sizeof(ndisp));
        } else if (snap->net_kind == NET_ETH && snap->net_label[0]) {
            snprintf(nfull, sizeof(nfull), "\xf3\xb0\x88\x80 %s", snap->net_label); /* 󰈀 */
            utf8_truncate_chars(nfull, 18, ndisp, sizeof(ndisp));
        } else {
            snprintf(ndisp, sizeof(ndisp), "\xf3\xb0\xa4\xad off"); /* 󰤭 off */
            ncol = th->muted;
        }
        double nw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, ndisp)) + pad_x * 2.0;
        rx -= nw;
        draw_simple_pill(r, cr, out_layout, PILL_NETWORK, rx, py, nw, ph,
                         ndisp, ncol, th->border, hov_kind == PILL_NETWORK);
        rx -= BAR_PILL_GAP;
    }

    /* 3f. Audio pill */
    {
        char atxt[32];
        Color acol = th->fg;
        if (!snap->audio_ready) {
            snprintf(atxt, sizeof(atxt), "\xf3\xb0\x96\x81 --");
            acol = th->muted;
        } else if (snap->audio_muted) {
            snprintf(atxt, sizeof(atxt), "\xf3\xb0\x96\x81 muted"); /* 󰖁 muted */
            acol = th->muted;
        } else {
            snprintf(atxt, sizeof(atxt), "%s %d%%", audio_icon(snap->audio_pct), snap->audio_pct);
        }
        double aw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, atxt)) + pad_x * 2.0;
        rx -= aw;
        draw_simple_pill(r, cr, out_layout, PILL_AUDIO, rx, py, aw, ph,
                         atxt, acol, th->border, hov_kind == PILL_AUDIO);
        rx -= BAR_PILL_GAP;
    }

    /* 3g. Backlight pill */
    if (snap->has_backlight) {
        char ltxt[32];
        snprintf(ltxt, sizeof(ltxt), "%s %d%%", backlight_icon(snap->backlight_pct), snap->backlight_pct);
        double lw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, ltxt)) + pad_x * 2.0;
        rx -= lw;
        draw_simple_pill(r, cr, out_layout, PILL_BACKLIGHT, rx, py, lw, ph,
                         ltxt, th->fg, th->border, hov_kind == PILL_BACKLIGHT);
        rx -= BAR_PILL_GAP;
    }

    /* 3g2. Conditional Phone Link pill (completely hidden when disconnected!) */
    if (snap->phone_connected) {
        char ptxt[32];
        if (snap->phone_battery >= 0) {
            snprintf(ptxt, sizeof(ptxt), "\xf3\xb0\x84\x9c %d%%", snap->phone_battery); /* 󰄜 */
        } else {
            snprintf(ptxt, sizeof(ptxt), "\xf3\xb0\x84\x9c"); /* 󰄜 */
        }
        double pw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, ptxt)) + pad_x * 2.0;
        rx -= pw;
        draw_simple_pill(r, cr, out_layout, PILL_PHONE, rx, py, pw, ph,
                         ptxt, th->fg, th->border, hov_kind == PILL_PHONE);
        rx -= BAR_PILL_GAP;
    }

    /* 3h. Conditional Status pill (Recording / DND — completely hidden when idle!) */
    if (snap->recording || snap->dnd) {
        char stxt[32];
        if (snap->recording && snap->dnd) {
            snprintf(stxt, sizeof(stxt), "\xf3\xb0\xbb\x83  \xf3\xb0\x82\x9b"); /* 󰻃  󰂛 */
        } else if (snap->recording) {
            snprintf(stxt, sizeof(stxt), "\xf3\xb0\xbb\x83"); /* 󰻃 */
        } else {
            snprintf(stxt, sizeof(stxt), "\xf3\xb0\x82\x9b"); /* 󰂛 */
        }
        Color scol = snap->recording ? th->accent : th->fg_dim;
        Color sbrd = snap->recording ? th->accent : th->border;
        double sw = ceil(text_width(r, cr, BAR_FONT_SIZE, true, stxt)) + pad_x * 2.0;
        rx -= sw;
        draw_simple_pill(r, cr, out_layout, PILL_STATUS, rx, py, sw, ph,
                         stxt, scol, sbrd, hov_kind == PILL_STATUS);
        rx -= BAR_PILL_GAP;
    }

    /* 3i. System Tray pill (completely hidden when 0 icons registered!) */
    if (snap->tray_count > 0) {
        double icon_sz = 15.0;
        double gap = 8.0;
        double tw = pad_x * 2.0 + (double)snap->tray_count * icon_sz +
                    (double)(snap->tray_count - 1) * gap;
        rx -= tw;
        bool pill_hov = (hov_kind == PILL_TRAY_ITEM);
        fill_rounded(cr, rx, py, tw, ph, BAR_PILL_RADIUS, th->bg);
        stroke_rounded(cr, rx, py, tw, ph, BAR_PILL_RADIUS, 1.0,
                       pill_hov ? th->border_hover : th->border);
        if (out_layout) {
            out_layout->tray_x = rx;
            out_layout->tray_w = tw;
        }

        double ix = rx + pad_x;
        double iy = py + floor((ph - icon_sz) * 0.5);
        for (int i = 0; i < snap->tray_count; i++) {
            const TrayIconSnap *ti = &snap->tray[i];
            bool ihov = (hov_kind == PILL_TRAY_ITEM && hov_sub == ti->tray_idx);
            if (ihov) {
                fill_rounded(cr, ix - 3.0, py + 2.0, icon_sz + 6.0, ph - 4.0, 5.0, th->surface_hover);
            }
            if (ti->surface && ti->icon_w > 0 && ti->icon_h > 0) {
                cairo_save(cr);
                cairo_translate(cr, ix, iy);
                cairo_scale(cr, icon_sz / (double)ti->icon_w, icon_sz / (double)ti->icon_h);
                cairo_set_source_surface(cr, ti->surface, 0.0, 0.0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
                cairo_restore(cr);
            } else {
                set_color(cr, th->muted);
                cairo_arc(cr, ix + icon_sz * 0.5, py + ph * 0.5, 4.0, 0, 2.0 * M_PI);
                cairo_fill(cr);
            }
            double hit_x = (i == 0) ? rx : (ix - gap * 0.5);
            double hit_w = (i == 0 ? pad_x : gap * 0.5) + icon_sz +
                           (i + 1 == snap->tray_count ? pad_x : gap * 0.5);
            push_hit(out_layout, PILL_TRAY_ITEM, ti->tray_idx, hit_x, py, hit_w, ph, ix + icon_sz * 0.5);
            ix += icon_sz + gap;
        }
    }
}

bool bar_layout_hit(const BarLayout *lay, double x, double y, BarHit *out_hit) {
    if (!lay) return false;
    for (int i = 0; i < lay->count; i++) {
        const BarHit *h = &lay->hits[i];
        if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) {
            if (out_hit) *out_hit = *h;
            return true;
        }
    }
    return false;
}

/* ---------- Void Rose DBusMenu Floating Popup (Steam / OBS tray menus) ---------- */

void render_menu_measure(const Renderer *r, MenuView *mv) {
    if (!mv) return;
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t *cr = cairo_create(tmp);

    double max_w = 180.0;
    double y = 6.0;
    for (int i = 0; i < mv->count && i < MAX_MENU_ITEMS; i++) {
        const MenuRow *row = &mv->rows[i];
        mv->row_y[i] = y;
        if (row->is_separator) {
            mv->row_h[i] = 9.0;
            y += 9.0;
            continue;
        }
        mv->row_h[i] = 28.0;
        double indent = (double)row->depth * 14.0;
        double tw = ceil(text_width(r, cr, 12.0, false, row->label));
        double rw = 14.0 + indent + 16.0 + tw + (row->has_submenu ? 28.0 : 18.0);
        if (rw > max_w) max_w = rw;
        y += 28.0;
    }
    if (max_w > 340.0) max_w = 340.0;
    mv->w = ceil(max_w);
    mv->h = ceil(y + 6.0);

    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
}

void render_menu_draw(const Renderer *r, cairo_t *cr, const MenuView *mv) {
    if (!mv || mv->count <= 0) return;
    const Theme *th = &r->theme;

    fill_rounded(cr, 0.0, 0.0, mv->w, mv->h, th->popover_radius, th->bg);
    stroke_rounded(cr, 0.0, 0.0, mv->w, mv->h, th->popover_radius, 1.0, th->border);

    for (int i = 0; i < mv->count && i < MAX_MENU_ITEMS; i++) {
        const MenuRow *row = &mv->rows[i];
        double ry = mv->row_y[i];
        double rh = mv->row_h[i];

        if (row->is_separator) {
            set_color(cr, th->border);
            cairo_set_line_width(cr, 1.0);
            cairo_move_to(cr, 1.0, floor(ry + rh * 0.5) + 0.5);
            cairo_line_to(cr, mv->w - 1.0, floor(ry + rh * 0.5) + 0.5);
            cairo_stroke(cr);
            continue;
        }

        bool hov = (i == mv->hover_idx && row->enabled);
        if (hov) {
            fill_rounded(cr, 6.0, ry, mv->w - 12.0, rh, th->inner_radius, th->surface_hover);
        }

        double indent = (double)row->depth * 14.0;
        double cy = ry + rh * 0.5;
        double lx = 14.0 + indent;

        /* Left indicator: checkmark / radio dot when toggle item is active */
        if (row->toggle_type == 1 && row->toggle_state == 1) {
            /* Crisp checkmark */
            set_color(cr, th->accent);
            cairo_set_line_width(cr, 1.6);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            cairo_move_to(cr, lx + 1.0, cy + 0.5);
            cairo_line_to(cr, lx + 4.0, cy + 3.5);
            cairo_line_to(cr, lx + 9.5, cy - 3.0);
            cairo_stroke(cr);
        } else if (row->toggle_type == 2 && row->toggle_state == 1) {
            set_color(cr, th->accent);
            cairo_arc(cr, lx + 4.5, cy, 3.0, 0.0, 2.0 * M_PI);
            cairo_fill(cr);
        }

        double tx = lx + 16.0;
        double max_tw = mv->w - tx - (row->has_submenu ? 24.0 : 12.0);
        char clipped[128];
        snprintf(clipped, sizeof(clipped), "%s", row->label);
        if (text_width(r, cr, 12.0, false, clipped) > max_tw && max_tw > 20.0) {
            size_t cap = strlen(clipped);
            while (cap > 2 && text_width(r, cr, 12.0, false, clipped) > max_tw) {
                cap--;
                utf8_truncate_chars(row->label, cap, clipped, sizeof(clipped));
            }
        }
        Color tc = !row->enabled ? th->muted : (hov ? th->fg_bright : th->fg);
        draw_text_center_y(r, cr, tx, cy, 12.0, false, tc, clipped);

        if (row->has_submenu) {
            set_color(cr, hov ? th->fg_bright : th->muted);
            cairo_set_line_width(cr, 1.4);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            double cx = mv->w - 15.0;
            cairo_move_to(cr, cx - 2.0, cy - 3.5);
            cairo_line_to(cr, cx + 2.0, cy);
            cairo_line_to(cr, cx - 2.0, cy + 3.5);
            cairo_stroke(cr);
        }
    }
}

int render_menu_hit(const MenuView *mv, double x, double y) {
    if (!mv || x < 0.0 || x >= mv->w || y < 0.0 || y >= mv->h) return -1;
    for (int i = 0; i < mv->count && i < MAX_MENU_ITEMS; i++) {
        if (mv->rows[i].is_separator || !mv->rows[i].enabled) continue;
        if (y >= mv->row_y[i] && y < mv->row_y[i] + mv->row_h[i]) return i;
    }
    return -1;
}
