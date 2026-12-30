#define _GNU_SOURCE
#include "ui_internal.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------- PAGE 0: OVERVIEW ---------- */

void draw_page_overview(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    MangoCfg *mc = ui->d.mango;
    DisplayState *ds = ui->d.disp;
    StyleRegistry *sr = ui->d.style;

    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    /* Band 1: Wallpaper & Theme strip */
    double y = my + 22.0;
    cr_draw_text_mid(ui->d.r, cr, mx + pad, y, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Wallpaper");
    draw_link(ui, cr, ui->lw - pad, y, "All wallpapers →", HIT_JUMP_PAGE, PAGE_WALLPAPER, 0);

    y += 18.0;
    int n_show = 5;
    double gap = 12.0;
    double tw = (mw - pad * 2.0 - gap * (n_show - 1)) / (double)n_show;
    double th = floor(tw * 9.0 / 16.0);
    if (th > 118.0) th = 118.0;
    int total_w = wall_store_count(ui->d.walls);
    int act_w = wall_store_active_idx(ui->d.walls);
    for (int i = 0; i < n_show && i < total_w; i++) {
        double wx = mx + pad + i * (tw + gap);
        hit_add(ui, HIT_WALL_THUMB, wx, y, tw, th, i, 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_WALL_THUMB, i, 0);
        cairo_surface_t *img = wall_store_get_thumb(ui->d.walls, i);
        cr_draw_image_cover(cr, img, wx, y, tw, th, t->inner_radius, t->surface);
        if (i == act_w) {
            cr_stroke_rounded(cr, wx, y, tw, th, t->inner_radius, 1.5, t->accent);
            cr_dot(cr, wx + tw - 11.0, y + 11.0, 5.5, t->bg);
            cr_dot(cr, wx + tw - 11.0, y + 11.0, 3.0, t->fg_bright);
        } else {
            cr_stroke_rounded(cr, wx, y, tw, th, t->inner_radius, 1.0, hov ? t->border_strong : t->border);
        }
    }

    y += th + 24.0;
    cr_draw_text_mid(ui->d.r, cr, mx + pad, y, 0, 12.0, false, t->muted_hi, ALIGN_LEFT, "Theme");
    cr_draw_text_mid(ui->d.r, cr, mx + pad + 62.0, y, 0, 12.0, true, t->fg_bright, ALIGN_LEFT, sr->cur.name);
    double swx = mx + pad + 62.0 + cr_text_width(ui->d.r, cr, 12.0, true, sr->cur.name) + 18.0;
    draw_swatch_dots(cr, t, swx, y, sr->cur.bg, sr->cur.surface_hover, sr->cur.fg, sr->cur.accent);
    draw_link(ui, cr, ui->lw - pad, y, "Appearance →", HIT_JUMP_PAGE, PAGE_APPEARANCE, 0);

    /* Band 2: Display (left) | Power (right) */
    double b2_top = y + 22.0;
    double rem_h = H - b2_top;
    double b2_bot = b2_top + floor(rem_h * 0.48);
    double mid_x = mx + floor(mw * 0.5);
    cr_hline(cr, mx, ui->lw, b2_top, t->border);
    cr_hline(cr, mx, ui->lw, b2_bot, t->border);
    cr_vline(cr, mid_x, b2_top, H, t->border);

    /* Left-Top: Display */
    double lx = mx + pad, lrx = mid_x - pad;
    double ly = b2_top + 26.0;
    char dinfo[64] = "";
    double cur_scale = 1.25;
    if (ds->n_outputs > 0) {
        const DisplayOut *p0 = &ds->live[0];
        cur_scale = p0->scale;
        if (p0->cur_mode_idx >= 0 && p0->cur_mode_idx < p0->n_modes) {
            snprintf(dinfo, sizeof(dinfo), "%s · %d×%d", p0->name,
                     p0->modes[p0->cur_mode_idx].width, p0->modes[p0->cur_mode_idx].height);
        } else {
            snprintf(dinfo, sizeof(dinfo), "%s", p0->name);
        }
    }
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Display");
    if (dinfo[0]) cr_draw_text_mid(ui->d.r, cr, lx + 70.0, ly, 0, 11.5, false, t->muted, ALIGN_LEFT, dinfo);
    draw_link(ui, cr, lrx, ly, "Displays →", HIT_JUMP_PAGE, PAGE_DISPLAYS, 0);

    ly += 42.0;
    double sl_x = lx + 24.0, sl_w = (lrx - lx) - 68.0;
    cr_draw_glyph(cr, GLYPH_SUN, lx + 7.0, ly, 12.5, t->fg);
    hit_add(ui, HIT_SLIDER_BRIGHT, sl_x - 6.0, ly - 12.0, sl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, sl_x, ly, sl_w, sn->brightness_pct / 100.0, false,
                   is_hov(ui, HIT_SLIDER_BRIGHT, 0, 0) || ui->drag_slider == HIT_SLIDER_BRIGHT);
    char bstr[16];
    snprintf(bstr, sizeof(bstr), "%d%%", sn->brightness_pct);
    cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, bstr);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Scale");
    const char *sc_l[] = { "1.0×", "1.25×", "1.5×" };
    int sc_act = (fabs(cur_scale - 1.0) < 0.05) ? 0 : (fabs(cur_scale - 1.25) < 0.05 ? 1 : (fabs(cur_scale - 1.5) < 0.05 ? 2 : -1));
    draw_inline_opts(ui, cr, lrx, ly, sc_l, 3, sc_act, HIT_OPT_OV_SCALE, 0);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Auto-dim");
    const char *dim_l[] = { "1m", "3m", "5m", "Off" };
    draw_inline_opts(ui, cr, lrx, ly, dim_l, 4, sn->dim_preset, HIT_OPT_OV_DIM, 0);

    /* Right-Top: Power */
    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = b2_top + 26.0;
    char pinfo[64] = "";
    if (sn->has_battery) {
        if (sn->bat_watts > 0.1) snprintf(pinfo, sizeof(pinfo), "%d%% · %.1fW", sn->bat_pct, sn->bat_watts);
        else snprintf(pinfo, sizeof(pinfo), "%d%% · %s", sn->bat_pct, sn->ac_online ? "AC" : sn->bat_status);
    }
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Power");
    if (pinfo[0]) cr_draw_text_mid(ui->d.r, cr, rx + 56.0, ry, 0, 11.5, false, t->muted, ALIGN_LEFT, pinfo);
    draw_link(ui, cr, rrx, ry, "Power & Idle →", HIT_JUMP_PAGE, PAGE_POWER, 0);

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Profile");
    if (sn->gamemode_active) {
        cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, true, t->accent, ALIGN_RIGHT, "GameMode");
    } else {
        const char *pf_l[] = { "Auto", "Saver", "Balanced", "Perf" };
        draw_inline_opts(ui, cr, rrx, ry, pf_l, 4, (int)sn->power_prof, HIT_OPT_OV_POWER, 0);
    }

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Keep Awake");
    hit_add(ui, HIT_SW_KEEP_AWAKE, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->keep_awake, is_hov(ui, HIT_SW_KEEP_AWAKE, 0, 0));

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Auto-lock");
    const char *lk_l[] = { "2m", "5m", "10m", "Off" };
    draw_inline_opts(ui, cr, rrx, ry, lk_l, 4, sn->lock_preset, HIT_OPT_OV_LOCK, 0);

    /* Left-Bottom: Input */
    ly = b2_bot + 26.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Input");
    draw_link(ui, cr, lrx, ly, "Mouse & Touchpad →", HIT_JUMP_PAGE, PAGE_INPUT, 0);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Keyboard Layout");
    const char *kb_l[MAX_KBD_LAYOUTS];
    char kb_up[MAX_KBD_LAYOUTS][8];
    int n_kb = mc->n_layouts > 4 ? 4 : mc->n_layouts;
    for (int i = 0; i < n_kb; i++) {
        size_t j = 0;
        for (; mc->layouts[i].code[j] && j < 4; j++) kb_up[i][j] = (char)toupper((unsigned char)mc->layouts[i].code[j]);
        kb_up[i][j] = '\0';
        kb_l[i] = kb_up[i];
    }
    draw_inline_opts(ui, cr, lrx, ly, kb_l, n_kb, mc->active_kbd_idx, HIT_OPT_OV_KBD, 0);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Pointer Accel");
    const char *acc_l[] = { "Flat", "Adaptive" };
    int acc_a = (mc->mouse_accel_profile == 1) ? 0 : 1;
    draw_inline_opts(ui, cr, lrx, ly, acc_l, 2, acc_a, HIT_OPT_OV_ACCEL, 0);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Natural Scroll");
    hit_add(ui, HIT_SW_OV_NATSCROLL, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->trackpad_natural_scrolling, is_hov(ui, HIT_SW_OV_NATSCROLL, 0, 0));

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Tap to Click");
    hit_add(ui, HIT_SW_OV_TAP, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->tap_to_click, is_hov(ui, HIT_SW_OV_TAP, 0, 0));

    /* Right-Bottom: Connections & Alerts */
    ry = b2_bot + 26.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Connections");
    draw_link(ui, cr, rrx, ry, "Network →", HIT_JUMP_PAGE, PAGE_NETWORK, 0);

    ry += 42.0;
    if (sn->wifi_connected) cr_dot(cr, rx + 4.0, ry, 2.8, t->fg_bright);
    cr_draw_text_mid(ui->d.r, cr, rx + 16.0, ry, (rrx - rx) - 110.0, 12.0, false,
                     sn->wifi_connected ? t->fg_bright : t->muted, ALIGN_LEFT,
                     sn->wifi_connected ? sn->wifi_ssid : (sn->wifi_powered ? "Disconnected" : "Wi-Fi Off"));
    cr_draw_text_mid(ui->d.r, cr, rrx - 44.0, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, "Wi-Fi");
    hit_add(ui, HIT_SW_WIFI, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->wifi_powered, is_hov(ui, HIT_SW_WIFI, 0, 0));

    ry += 44.0;
    if (sn->vpn_connected) cr_dot(cr, rx + 4.0, ry, 2.8, t->fg_bright);
    cr_draw_text_mid(ui->d.r, cr, rx + 16.0, ry, (rrx - rx) - 110.0, 12.0, false,
                     sn->vpn_connected ? t->fg_bright : t->muted, ALIGN_LEFT,
                     sn->vpn_connected ? sn->vpn_cc : "WireGuard");
    cr_draw_text_mid(ui->d.r, cr, rrx - 44.0, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, "VPN");
    hit_add(ui, HIT_SW_VPN, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->vpn_connected, is_hov(ui, HIT_SW_VPN, 0, 0));

    ry += 44.0;
    if (sn->bt_connected) cr_dot(cr, rx + 4.0, ry, 2.8, t->fg_bright);
    cr_draw_text_mid(ui->d.r, cr, rx + 16.0, ry, (rrx - rx) - 130.0, 12.0, false,
                     sn->bt_connected ? t->fg_bright : (sn->bt_powered ? t->fg : t->muted), ALIGN_LEFT,
                     sn->bt_connected ? sn->bt_alias : (sn->bt_powered ? "Bluetooth" : "Bluetooth Off"));
    char bt_meta[32] = "";
    if (sn->bt_connected && sn->bt_battery >= 0) snprintf(bt_meta, sizeof(bt_meta), "%d%%", sn->bt_battery);
    else if (sn->bt_connected) snprintf(bt_meta, sizeof(bt_meta), "Audio");
    if (bt_meta[0]) cr_draw_text_mid(ui->d.r, cr, rrx - 44.0, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, bt_meta);
    hit_add(ui, HIT_SW_BT, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->bt_powered, is_hov(ui, HIT_SW_BT, 0, 0));

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx + 16.0, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Do Not Disturb");
    hit_add(ui, HIT_SW_DND, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->dnd, is_hov(ui, HIT_SW_DND, 0, 0));
}

/* ---------- PAGE 1: DISPLAYS ---------- */

void draw_page_displays(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    DisplayState *ds = ui->d.disp;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    MangoCfg *mc = ui->d.mango;

    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    /* Top Mode / Confirmation Strip (44px) */
    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;

    if (ds->confirm_pending) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Keep display settings? Reverting in %ds", ds->confirm_sec_left);
        cr_draw_text_mid(ui->d.r, cr, mx + pad, sy, 0, 12.0, true, t->warn, ALIGN_LEFT, msg);

        double kw = 112.0, rw = 74.0;
        hit_add(ui, HIT_DISP_REVERT, ui->lw - pad - rw, sy - 13.0, rw, 26.0, 0, 0, CURSOR_POINTER);
        bool hrv = is_hov(ui, HIT_DISP_REVERT, 0, 0);
        if (hrv) cr_fill_rounded(cr, ui->lw - pad - rw, sy - 13.0, rw, 26.0, t->inner_radius, t->surface_hover);
        cr_draw_text_mid(ui->d.r, cr, ui->lw - pad - rw, sy, rw, 12.0, false, hrv ? t->fg_bright : t->muted_hi, ALIGN_CENTER, "Revert");

        double kx = ui->lw - pad - rw - 8.0 - kw;
        hit_add(ui, HIT_DISP_KEEP, kx, sy - 13.0, kw, 26.0, 0, 0, CURSOR_POINTER);
        bool hkp = is_hov(ui, HIT_DISP_KEEP, 0, 0);
        cr_fill_rounded(cr, kx, sy - 13.0, kw, 26.0, t->inner_radius, hkp ? t->fg_bright : t->surface_hover);
        cr_stroke_rounded(cr, kx, sy - 13.0, kw, 26.0, t->inner_radius, 1.0, t->border_strong);
        cr_draw_text_mid(ui->d.r, cr, kx, sy, kw, 12.0, true, hkp ? t->bg : t->fg_bright, ALIGN_CENTER, "Keep Changes");
    } else {
        if (ds->n_outputs >= 2) {
            const char *modes[] = { "Extend", "Mirror", "External Only", "Laptop Only" };
            double ox = mx + pad;
            for (int i = 0; i < 4; i++) {
                double bw = cr_text_width(ui->d.r, cr, 12.0, false, modes[i]) + 18.0;
                hit_add(ui, HIT_DISP_PRESET, ox, sy - 12.5, bw, 25.0, i, 0, CURSOR_POINTER);
                bool hov = is_hov(ui, HIT_DISP_PRESET, i, 0);
                if (hov) cr_fill_rounded(cr, ox, sy - 12.5, bw, 25.0, t->inner_radius, t->surface_hover);
                cr_draw_text_mid(ui->d.r, cr, ox, sy, bw, 12.0, false, hov ? t->fg_bright : t->fg, ALIGN_CENTER, modes[i]);
                ox += bw + 4.0;
            }
        }
        if (ds->dirty) {
            draw_link(ui, cr, ui->lw - pad - 82.0, sy, "Discard", HIT_DISP_DISCARD, 0, 0);
        }
        double aw = 68.0;
        hit_add(ui, HIT_DISP_APPLY, ui->lw - pad - aw, sy - 13.0, aw, 26.0, 0, 0,
                ds->dirty ? CURSOR_POINTER : CURSOR_DEFAULT);
        bool ha = ds->dirty && is_hov(ui, HIT_DISP_APPLY, 0, 0);
        cr_fill_rounded(cr, ui->lw - pad - aw, sy - 13.0, aw, 26.0, t->inner_radius,
                        ds->dirty ? (ha ? t->fg_bright : t->surface_hover) : t->surface);
        cr_stroke_rounded(cr, ui->lw - pad - aw, sy - 13.0, aw, 26.0, t->inner_radius, 1.0,
                          ds->dirty ? t->border_strong : t->border);
        cr_draw_text_mid(ui->d.r, cr, ui->lw - pad - aw, sy, aw, 12.0, ds->dirty,
                         ds->dirty ? (ha ? t->bg : t->fg_bright) : t->dim, ALIGN_CENTER, "Apply");
    }

    /* Arrangement Canvas (232px) */
    double cv_y = my + strip_h, cv_h = 232.0;
    cr_set_color(cr, cr_hex(0x1d1d22));
    for (double gx = mx + 24.0; gx < ui->lw - 16.0; gx += 24.0) {
        for (double gy = cv_y + 20.0; gy < cv_y + cv_h - 16.0; gy += 24.0) {
            cairo_rectangle(cr, gx, gy, 1.5, 1.5);
        }
    }
    cairo_fill(cr);

    int min_x = 0, min_y = 0, max_x = 1536, max_y = 864;
    displays_virtual_bounds(ds->draft, ds->n_outputs, &min_x, &min_y, &max_x, &max_y);
    double span_w = fmax(800.0, (double)(max_x - min_x));
    double span_h = fmax(500.0, (double)(max_y - min_y));
    double sc = fmin((mw - 120.0) / span_w, (cv_h - 68.0) / span_h);
    if (sc > 0.13) sc = 0.13;
    ui->canvas_scale = sc;
    ui->canvas_ox = mx + (mw - span_w * sc) * 0.5 - min_x * sc;
    ui->canvas_oy = cv_y + (cv_h - span_h * sc) * 0.5 - min_y * sc;

    for (int i = 0; i < ds->n_outputs; i++) {
        const DisplayOut *o = &ds->draft[i];
        int lw_o, lh_o;
        display_logical_size(o, &lw_o, &lh_o);
        double bx = floor(ui->canvas_ox + o->pos_x * sc);
        double by = floor(ui->canvas_oy + o->pos_y * sc);
        double bw = floor(lw_o * sc);
        double bh = floor(lh_o * sc);
        if (bw < 130.0) bw = 130.0;
        if (bh < 82.0) bh = 82.0;

        bool sel = (i == ds->selected_idx);
        hit_add(ui, HIT_DISP_MONITOR, bx, by, bw, bh, i, 0,
                ui->drag_mon_idx == i ? CURSOR_GRABBING : CURSOR_GRAB);
        cr_fill_rounded(cr, bx, by, bw, bh, t->inner_radius, sel ? t->surface : cr_hex(0x0f0f12));
        cr_stroke_rounded(cr, bx, by, bw, bh, t->inner_radius, sel ? 1.5 : 1.0,
                          sel ? t->fg : (o->enabled ? t->border_strong : t->border));

        if (sel) cr_dot(cr, bx + 14.0, by + 18.0, 2.8, t->fg_bright);
        cr_draw_text_mid(ui->d.r, cr, bx + 24.0, by + 18.0, bw - 34.0, 12.0, true,
                         o->enabled ? (sel ? t->fg_bright : t->fg) : t->dim, ALIGN_LEFT, o->name);

        char mline[64], bline[64];
        if (o->cur_mode_idx >= 0 && o->cur_mode_idx < o->n_modes) {
            snprintf(mline, sizeof(mline), "%d×%d · %.0f Hz",
                     o->modes[o->cur_mode_idx].width, o->modes[o->cur_mode_idx].height,
                     o->modes[o->cur_mode_idx].refresh);
        } else {
            snprintf(mline, sizeof(mline), "%s", o->enabled ? "Enabled" : "Disabled");
        }
        char sc_s[16];
        if (fabs(o->scale - round(o->scale)) < 0.01) snprintf(sc_s, sizeof(sc_s), "%.1f×", o->scale);
        else snprintf(sc_s, sizeof(sc_s), "%.3g×", o->scale);
        snprintf(bline, sizeof(bline), "%s · %d, %d", sc_s, o->pos_x, o->pos_y);
        cr_draw_text_mid(ui->d.r, cr, bx + 12.0, by + 40.0, bw - 24.0, 10.5, false, t->muted_hi, ALIGN_LEFT, mline);
        cr_draw_text_mid(ui->d.r, cr, bx + 12.0, by + bh - 16.0, bw - 24.0, 10.5, false, t->muted, ALIGN_LEFT, bline);
    }

    char vdim[48];
    snprintf(vdim, sizeof(vdim), "%d × %d", max_x - min_x, max_y - min_y);
    cr_draw_text_mid(ui->d.r, cr, ui->lw - pad, cv_y + cv_h - 16.0, 0, 10.5, false, t->dim, ALIGN_RIGHT, vdim);

    /* Lower 2-column configuration plane */
    double cfg_y = cv_y + cv_h;
    double mid_x = mx + floor(mw * 0.5);
    cr_hline(cr, mx, ui->lw, cfg_y, t->border);
    cr_vline(cr, mid_x, cfg_y, H, t->border);

    if (ds->n_outputs > 0 && ds->selected_idx >= 0 && ds->selected_idx < ds->n_outputs) {
        const DisplayOut *sel = &ds->draft[ds->selected_idx];
        double lx = mx + pad, lrx = mid_x - pad;
        double ly = cfg_y + 26.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, sel->name);
        char hw[96];
        snprintf(hw, sizeof(hw), "%s %s", sel->make, sel->model);
        cr_draw_text_mid(ui->d.r, cr, lx + cr_text_width(ui->d.r, cr, 13.0, true, sel->name) + 12.0,
                         ly, lrx - lx - 100.0, 11.5, false, t->muted, ALIGN_LEFT, hw);

        ly += 44.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Enabled");
        hit_add(ui, HIT_SW_DISP_ENABLED, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, sel->enabled, is_hov(ui, HIT_SW_DISP_ENABLED, 0, 0));

        char res_s[32] = "—", hz_s[32] = "—";
        if (sel->cur_mode_idx >= 0 && sel->cur_mode_idx < sel->n_modes) {
            snprintf(res_s, sizeof(res_s), "%d × %d",
                     sel->modes[sel->cur_mode_idx].width, sel->modes[sel->cur_mode_idx].height);
            snprintf(hz_s, sizeof(hz_s), "%.2f Hz", sel->modes[sel->cur_mode_idx].refresh);
        }
        ly += 44.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Resolution");
        draw_picker_trigger(ui, cr, lrx, ly, res_s, HIT_PICK_DISP_RES, PICK_DISP_RES);

        ly += 44.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Refresh Rate");
        draw_picker_trigger(ui, cr, lrx, ly, hz_s, HIT_PICK_DISP_HZ, PICK_DISP_HZ);

        ly += 44.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Scale");
        const char *sc_o[] = { "1.0×", "1.25×", "1.5×", "1.75×", "2.0×" };
        const double sc_v[] = { 1.0, 1.25, 1.5, 1.75, 2.0 };
        int sa = -1;
        for (int i = 0; i < 5; i++) if (fabs(sel->scale - sc_v[i]) < 0.04) { sa = i; break; }
        draw_inline_opts(ui, cr, lrx, ly, sc_o, 5, sa, HIT_OPT_DISP_SCALE, 0);

        ly += 44.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Orientation");
        const char *ori_o[] = { "Normal", "90°", "180°", "270°" };
        draw_inline_opts(ui, cr, lrx, ly, ori_o, 4, sel->transform, HIT_OPT_DISP_ORIENT, 0);
    }

    /* Right Column: Panel & Sync + Clickable Kanshi Profiles */
    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = cfg_y + 26.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Panel & Sync");

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Brightness");
    double bsl_x = rx + 100.0, bsl_w = (rrx - rx) - 144.0;
    hit_add(ui, HIT_SLIDER_BRIGHT, bsl_x - 6.0, ry - 12.0, bsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, bsl_x, ry, bsl_w, sn->brightness_pct / 100.0, false,
                   is_hov(ui, HIT_SLIDER_BRIGHT, 0, 0) || ui->drag_slider == HIT_SLIDER_BRIGHT);
    char bs[16];
    snprintf(bs, sizeof(bs), "%d%%", sn->brightness_pct);
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, bs);

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Adaptive Sync");
    const char *vrr_o[] = { "Off", "On" };
    int vrr_a = (ds->n_outputs > 0 && ds->draft[ds->selected_idx].adaptive_sync) ? 1 : 0;
    draw_inline_opts(ui, cr, rrx, ry, vrr_o, 2, vrr_a, HIT_OPT_DISP_VRR, 0);

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "XWayland Scale");
    const char *xwl_o[] = { "Native 1×", "Scaled" };
    draw_inline_opts(ui, cr, rrx, ry, xwl_o, 2, mc->xwayland_ignore_scale ? 0 : 1, HIT_OPT_DISP_XWL, 0);

    ry += 30.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);
    ry += 26.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Hotplug Profiles");
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, "kanshi");

    ry += 36.0;
    for (int i = 0; i < ds->n_kanshi && i < 4; i++) {
        double row_x = rx - 10.0, row_w = (rrx - rx) + 20.0;
        hit_add(ui, HIT_DISP_KANSHI, row_x, ry - 15.0, row_w, 30.0, i, 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_DISP_KANSHI, i, 0);
        if (ds->kanshi[i].active) {
            cr_fill_rounded(cr, row_x, ry - 15.0, row_w, 30.0, t->inner_radius, t->surface);
            cr_dot(cr, rx + 2.0, ry, 2.8, t->fg_bright);
        } else if (hov) {
            cr_fill_rounded(cr, row_x, ry - 15.0, row_w, 30.0, t->inner_radius, cr_hex(0x0f0f13));
        }
        cr_draw_text_mid(ui->d.r, cr, rx + 14.0, ry, 0, 12.0, ds->kanshi[i].active,
                         (ds->kanshi[i].active || hov) ? t->fg_bright : t->fg, ALIGN_LEFT, ds->kanshi[i].name);
        cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, ds->kanshi[i].summary);
        ry += 34.0;
    }
}

/* ---------- PAGE 2: WALLPAPER ---------- */

void draw_page_wallpaper(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    int n = wall_store_count(ui->d.walls);
    char cnt_s[48];
    snprintf(cnt_s, sizeof(cnt_s), "%d wallpaper%s", n, n == 1 ? "" : "s");
    cr_draw_text_mid(ui->d.r, cr, mx + pad, sy, 0, 12.0, false, t->muted, ALIGN_LEFT, cnt_s);
    draw_inline_opts(ui, cr, ui->lw - pad, sy, WALL_FIT_LABELS, 4, ui->wall_fit_idx, HIT_WALL_FIT, 0);

    double top_y = my + strip_h + 1.0;
    double view_h = H - top_y;
    int cols = mw >= 860.0 ? 4 : 3;
    double gap = 14.0;
    double cw = floor((mw - pad * 2.0 - gap * (cols - 1)) / (double)cols);
    double ch = floor(cw * 9.0 / 16.0);
    int rows = (n + cols - 1) / cols;
    double content_h = pad + rows * (ch + 26.0 + gap);
    ui->wall_max_scroll = fmax(0.0, content_h - view_h);
    if (ui->wall_scroll > ui->wall_max_scroll) ui->wall_scroll = ui->wall_max_scroll;
    if (ui->wall_scroll < 0.0) ui->wall_scroll = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, mx, top_y, mw, view_h);
    cairo_clip(cr);

    int act = wall_store_active_idx(ui->d.walls);
    for (int i = 0; i < n; i++) {
        int r = i / cols, c = i % cols;
        double x = mx + pad + c * (cw + gap);
        double y = top_y + 20.0 + r * (ch + 26.0 + gap) - ui->wall_scroll;
        if (y + ch + 30.0 < top_y || y > H) continue;

        const WallItem *it = wall_store_item(ui->d.walls, i);
        hit_add(ui, HIT_WALL_THUMB, x, y, cw, ch, i, 0, CURSOR_POINTER);
        bool hov = is_hov(ui, HIT_WALL_THUMB, i, 0) || is_hov(ui, HIT_WALL_DEL, i, 0);
        cairo_surface_t *img = wall_store_get_thumb(ui->d.walls, i);
        cr_draw_image_cover(cr, img, x, y, cw, ch, t->inner_radius, t->surface);

        if (i == act) {
            cr_stroke_rounded(cr, x, y, cw, ch, t->inner_radius, 1.5, t->accent);
            cr_dot(cr, x + cw - 11.0, y + 11.0, 5.5, t->bg);
            cr_dot(cr, x + cw - 11.0, y + 11.0, 3.0, t->fg_bright);
        } else {
            cr_stroke_rounded(cr, x, y, cw, ch, t->inner_radius, 1.0, hov ? t->border_strong : t->border);
        }

        cr_draw_text_mid(ui->d.r, cr, x + 2.0, y + ch + 13.0, cw - 34.0, 11.0, i == act,
                         i == act ? t->fg_bright : t->muted_hi, ALIGN_LEFT, it->name);
        if (hov || ui->wall_del_confirm_idx == i) {
            bool conf = (ui->wall_del_confirm_idx == i);
            double dw = conf ? 52.0 : 20.0;
            hit_add(ui, HIT_WALL_DEL, x + cw - dw, y + ch + 2.0, dw, 22.0, i, 0, CURSOR_POINTER);
            bool hdel = is_hov(ui, HIT_WALL_DEL, i, 0);
            if (conf) {
                cr_fill_rounded(cr, x + cw - dw, y + ch + 3.0, dw, 20.0, 4.0, t->surface_hover);
                cr_draw_text_mid(ui->d.r, cr, x + cw - dw, y + ch + 13.0, dw, 10.5, true, t->danger, ALIGN_CENTER, "Delete");
            } else {
                cr_draw_glyph(cr, GLYPH_CLOSE, x + cw - 10.0, y + ch + 13.0, 9.0, hdel ? t->danger : t->muted);
            }
        }
    }
    cairo_restore(cr);
    cr_draw_scrollbar(cr, ui->lw - 7.0, top_y + 6.0, view_h - 12.0, ui->wall_scroll, ui->wall_max_scroll, t->border_strong);
}

/* ---------- PAGE 3: APPEARANCE ---------- */

static void draw_surface_schematic(UiState *ui, cairo_t *cr, StyleSchematic sch,
                                   double x, double y, double cw, double ch, bool solid_bg) {
    Theme *t = &ui->d.r->theme;
    cr_fill_rounded(cr, x, y, cw, ch, t->inner_radius, solid_bg ? t->bg : cr_hex(0x0f0f13));
    if (sch == SCHEM_LOCK_CENTER) {
        cr_draw_text_mid(ui->d.r, cr, x, y + ch * 0.38, cw, 22.0, true, t->fg_bright, ALIGN_CENTER, "19:39");
        cr_fill_rounded(cr, x + cw * 0.25, y + ch * 0.62, cw * 0.50, 14.0, 4.0, t->surface);
        cr_stroke_rounded(cr, x + cw * 0.25, y + ch * 0.62, cw * 0.50, 14.0, 4.0, 1.0, t->border);
    } else if (sch == SCHEM_LOCK_SWISS) {
        cr_draw_text_mid(ui->d.r, cr, x + 22.0, y + ch * 0.38, 0, 22.0, true, t->fg_bright, ALIGN_LEFT, "19:39");
        cr_fill_rounded(cr, x + 22.0, y + ch * 0.60, cw * 0.44, 13.0, 4.0, t->surface);
        cr_stroke_rounded(cr, x + 22.0, y + ch * 0.60, cw * 0.44, 13.0, 4.0, 1.0, t->border);
        cr_fill_rounded(cr, x + 22.0, y + ch * 0.74, cw * 0.44, 11.0, 4.0, t->surface);
    } else if (sch == SCHEM_LOCK_OBSIDIAN) {
        double kw = cw * 0.54, kh = ch * 0.62;
        double kx = x + (cw - kw) * 0.5, ky = y + (ch - kh) * 0.5;
        cr_fill_rounded(cr, kx, ky, kw, kh, 6.0, t->bg);
        cr_stroke_rounded(cr, kx, ky, kw, kh, 6.0, 1.0, t->border_strong);
        cr_draw_text_mid(ui->d.r, cr, kx, ky + kh * 0.36, kw, 18.0, true, t->fg_bright, ALIGN_CENTER, "19:39");
        cr_fill_rounded(cr, kx + 12.0, ky + kh * 0.64, kw - 24.0, 13.0, 4.0, t->surface);
    } else {
        cr_fill_rounded(cr, x + 14.0, y + 14.0, cw - 28.0, 14.0, 4.0, t->surface);
        cr_stroke_rounded(cr, x + 14.0, y + 14.0, cw - 28.0, 14.0, 4.0, 1.0, t->border);
    }
}

void draw_page_appearance(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    StyleRegistry *sr = ui->d.style;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    const char *tabs[] = { "Theme", "Desktop Style" };
    draw_flat_tabs(ui, cr, mx + pad, sy, tabs, 2);

    if (ui->subtab == 0) {
        double top_y = my + strip_h;
        double mid_x = mx + floor(mw * 0.5);
        cr_vline(cr, mid_x, top_y, H, t->border);

        double lx = mx + pad, lrx = mid_x - pad;
        double ly = top_y + 26.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Theme");

        ly += 34.0;
        for (int i = 0; i < sr->n_presets && i < 6; i++) {
            const ThemeTokens *pt = &sr->presets[i];
            bool act = (strcmp(sr->cur.id, pt->id) == 0);
            hit_add(ui, HIT_THEME_PRESET, lx - 10.0, ly - 16.0, (lrx - lx) + 20.0, 32.0, i, 0, CURSOR_POINTER);
            bool hov = is_hov(ui, HIT_THEME_PRESET, i, 0);
            if (act) cr_fill_rounded(cr, lx - 10.0, ly - 16.0, (lrx - lx) + 20.0, 32.0, t->inner_radius, t->surface);
            else if (hov) cr_fill_rounded(cr, lx - 10.0, ly - 16.0, (lrx - lx) + 20.0, 32.0, t->inner_radius, cr_hex(0x0f0f13));
            if (act) cr_dot(cr, lx + 2.0, ly, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, lx + 16.0, ly, 0, 12.0, act, act ? t->fg_bright : t->fg, ALIGN_LEFT, pt->name);
            draw_swatch_dots(cr, t, lrx - 52.0, ly, pt->bg, pt->surface_hover, pt->fg, pt->accent);
            ly += 36.0;
        }

        ly += 8.0;
        cr_hline(cr, mx, mid_x, ly, t->border);
        ly += 26.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Surface & Accent");

        ly += 40.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Accent");
        double sw_x = lrx - (ACCENT_SWATCHES_N - 1) * 24.0 - 8.0;
        for (int i = 0; i < ACCENT_SWATCHES_N; i++) {
            double cx = sw_x + i * 24.0;
            hit_add(ui, HIT_ACCENT_SWATCH, cx - 9.0, ly - 9.0, 18.0, 18.0, i, 0, CURSOR_POINTER);
            bool sel = (strcasecmp(sr->cur.accent, ACCENT_SWATCHES[i]) == 0);
            unsigned int rgb = (unsigned int)strtoul(ACCENT_SWATCHES[i] + 1, NULL, 16);
            if (sel) {
                cairo_new_path(cr);
                cairo_arc(cr, cx, ly, 9.0, 0, 2 * M_PI);
                cr_set_color(cr, t->fg_bright);
                cairo_set_line_width(cr, 1.5);
                cairo_stroke(cr);
            }
            cr_dot(cr, cx, ly, 6.0, cr_hex(rgb));
        }

        ly += 42.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Corner Radius");
        const char *rad_l[] = { "0", "6", "10", "12", "16" };
        const int rad_v[] = { 0, 6, 10, 12, 16 };
        int ra = -1;
        for (int i = 0; i < 5; i++) if (sr->cur.radius == rad_v[i]) { ra = i; break; }
        draw_inline_opts(ui, cr, lrx, ly, rad_l, 5, ra, HIT_OPT_RADIUS, 0);

        ly += 42.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "UI Border");
        const char *bw_l[] = { "1 px", "2 px" };
        draw_inline_opts(ui, cr, lrx, ly, bw_l, 2, sr->cur.border_width >= 2 ? 1 : 0, HIT_OPT_BORDER_W, 0);

        /* Right Column: Cursor & Icons + Toolkits */
        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = top_y + 26.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Cursor & Icons");

        ry += 42.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Cursor Theme");
        draw_picker_trigger(ui, cr, rrx, ry, sr->cur_cursor_theme, HIT_PICK_CURSOR_THEME, PICK_CURSOR_THEME);

        ry += 42.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Cursor Size");
        const char *csz_l[] = { "16", "20", "24", "32" };
        const int csz_v[] = { 16, 20, 24, 32 };
        int csa = 2;
        for (int i = 0; i < 4; i++) if (sr->cur_cursor_size == csz_v[i]) { csa = i; break; }
        draw_inline_opts(ui, cr, rrx, ry, csz_l, 4, csa, HIT_OPT_CURSOR_SIZE, 0);

        ry += 42.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Icon Theme");
        draw_picker_trigger(ui, cr, rrx, ry, sr->cur_icon_theme, HIT_PICK_ICON_THEME, PICK_ICON_THEME);

        ry += 30.0;
        cr_hline(cr, mid_x, ui->lw, ry, t->border);
        ry += 26.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Toolkits");

        ry += 42.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "GTK Theme");
        draw_picker_trigger(ui, cr, rrx, ry, sr->gtk_theme, HIT_PICK_GTK_THEME, PICK_GTK_THEME);
    } else {
        double top_y = my + strip_h + 1.0;
        double view_h = H - top_y;
        double gap = 16.0;
        double cw = floor((mw - pad * 2.0 - gap * 2.0) / 3.0);
        double ch = floor(cw * 9.0 / 16.0);

        double total_h = 20.0;
        for (int s = 0; s < sr->n_surfaces; s++) {
            const StyleSurface *sf = &sr->surfaces[s];
            int vrows = (sf->n_variants + 2) / 3;
            total_h += 32.0 + vrows * (ch + 44.0) + sf->n_opts * 44.0 + 28.0;
        }
        ui->style_max_scroll = fmax(0.0, total_h - view_h);
        if (ui->style_scroll > ui->style_max_scroll) ui->style_scroll = ui->style_max_scroll;
        if (ui->style_scroll < 0.0) ui->style_scroll = 0.0;

        cairo_save(cr);
        cairo_rectangle(cr, mx, top_y, mw, view_h);
        cairo_clip(cr);

        double y = top_y + 26.0 - ui->style_scroll;
        for (int s = 0; s < sr->n_surfaces; s++) {
            const StyleSurface *sf = &sr->surfaces[s];
            if (s > 0) {
                cr_hline(cr, mx, ui->lw, y - 16.0, t->border);
                y += 12.0;
            }
            cr_draw_text_mid(ui->d.r, cr, mx + pad, y, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, sf->name);
            if (sf->preview_label && sf->preview_label[0]) {
                double pbw = cr_text_width(ui->d.r, cr, 11.5, false, sf->preview_label) + 26.0;
                double pbx = ui->lw - pad - pbw;
                hit_add(ui, HIT_SURF_PREVIEW, pbx, y - 13.0, pbw, 26.0, s, 0, CURSOR_POINTER);
                bool hpr = is_hov(ui, HIT_SURF_PREVIEW, s, 0);
                cr_fill_rounded(cr, pbx, y - 13.0, pbw, 26.0, t->inner_radius, hpr ? t->surface_hover : t->surface);
                cr_stroke_rounded(cr, pbx, y - 13.0, pbw, 26.0, t->inner_radius, 1.0, hpr ? t->border_strong : t->border);
                cr_draw_text_mid(ui->d.r, cr, pbx, y, pbw, 11.5, false, hpr ? t->fg_bright : t->fg, ALIGN_CENTER, sf->preview_label);
            }

            y += 24.0;
            bool solid_bg = (strcmp(sf->id, "lockwl") == 0) ? sr->lock_solid_bg : false;
            int vrows = (sf->n_variants + 2) / 3;
            for (int v = 0; v < sf->n_variants; v++) {
                int vr = v / 3, vc = v % 3;
                double x = mx + pad + vc * (cw + gap);
                double cy_card = y + vr * (ch + 44.0);
                bool sel = (sf->active_variant == v);
                hit_add(ui, HIT_SURF_VARIANT, x, cy_card, cw, ch + 30.0, s, v, CURSOR_POINTER);
                bool hov = is_hov(ui, HIT_SURF_VARIANT, s, v);

                draw_surface_schematic(ui, cr, sf->variants[v].schematic, x, cy_card, cw, ch, solid_bg);
                cr_stroke_rounded(cr, x, cy_card, cw, ch, t->inner_radius, sel ? 1.5 : 1.0,
                                  sel ? t->fg : (hov ? t->border_strong : t->border));

                if (sel) cr_dot(cr, x + 5.0, cy_card + ch + 16.0, 2.8, t->fg_bright);
                cr_draw_text_mid(ui->d.r, cr, x + 15.0, cy_card + ch + 16.0, cw - 18.0, 12.0, sel,
                                 sel ? t->fg_bright : (hov ? t->fg_bright : t->fg), ALIGN_LEFT, sf->variants[v].label);
            }

            y += vrows * (ch + 44.0) + 6.0;
            if (sf->n_opts > 0) {
                cr_hline(cr, mx + pad, ui->lw - pad, y, t->border);
                y += 28.0;
                for (int o = 0; o < sf->n_opts; o++) {
                    const SurfaceOption *opt = &sf->opts[o];
                    cr_draw_text_mid(ui->d.r, cr, mx + pad, y, 0, 12.0, false, t->fg, ALIGN_LEFT, opt->label);
                    draw_inline_opts(ui, cr, ui->lw - pad, y, opt->opt_labels, opt->n_opts,
                                     opt->active_opt, HIT_SURF_OPT, (s << 8) | o);
                    y += 42.0;
                }
            }
            y += 12.0;
        }
        cairo_restore(cr);
        cr_draw_scrollbar(cr, ui->lw - 7.0, top_y + 6.0, view_h - 12.0, ui->style_scroll, ui->style_max_scroll, t->border_strong);
    }
}

/* ---------- PAGE 4: WINDOW MANAGER ---------- */

void draw_page_wm(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    MangoCfg *mc = ui->d.mango;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 42.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    cr_draw_text_mid(ui->d.r, cr, mx + pad, sy, 0, 12.0, false, t->muted, ALIGN_LEFT,
                     sn->mango_ver[0] ? sn->mango_ver : "MangoWM");
    draw_link(ui, cr, ui->lw - pad, sy, "Reset Defaults", HIT_WM_RESET, 0, 0);

    double mid_x = mx + floor(mw * 0.5);
    cr_vline(cr, mid_x, my + strip_h, H, t->border);

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = my + strip_h + 26.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Tiling & Geometry");

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Default Layout");
    const char *lay_lbl = lookup_opt_label(mc->default_layout, WM_LAYOUTS, WM_LAYOUTS_N);
    draw_picker_trigger(ui, cr, lrx, ly, lay_lbl, HIT_PICK_WM_LAYOUT, PICK_WM_LAYOUT);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Inner Gaps");
    double gsl_x = lx + 116.0, gsl_w = (lrx - lx) - 172.0;
    hit_add(ui, HIT_SLIDER_WM_GAP_IN, gsl_x - 6.0, ly - 12.0, gsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, gsl_x, ly, gsl_w, (double)mc->gap_inner / 24.0, false,
                   is_hov(ui, HIT_SLIDER_WM_GAP_IN, 0, 0) || ui->drag_slider == HIT_SLIDER_WM_GAP_IN);
    char vbuf[24];
    snprintf(vbuf, sizeof(vbuf), "%d px", mc->gap_inner);
    cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, vbuf);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Outer Gaps");
    hit_add(ui, HIT_SLIDER_WM_GAP_OUT, gsl_x - 6.0, ly - 12.0, gsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, gsl_x, ly, gsl_w, (double)mc->gap_outer / 24.0, false,
                   is_hov(ui, HIT_SLIDER_WM_GAP_OUT, 0, 0) || ui->drag_slider == HIT_SLIDER_WM_GAP_OUT);
    snprintf(vbuf, sizeof(vbuf), "%d px", mc->gap_outer);
    cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, vbuf);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Smart Gaps");
    hit_add(ui, HIT_SW_WM_SMART_GAPS, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->smart_gaps, is_hov(ui, HIT_SW_WM_SMART_GAPS, 0, 0));

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Window Border");
    const char *bp_l[] = { "0", "1", "2", "3", "4" };
    int bpa = (mc->border_px >= 0 && mc->border_px <= 4) ? mc->border_px : -1;
    draw_inline_opts(ui, cr, lrx, ly, bp_l, 5, bpa, HIT_OPT_WM_BORDER_PX, 0);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "No Border When Single");
    hit_add(ui, HIT_SW_WM_NO_BORDER_SINGLE, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->no_border_when_single, is_hov(ui, HIT_SW_WM_NO_BORDER_SINGLE, 0, 0));

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "No Radius When Single");
    hit_add(ui, HIT_SW_WM_NO_RADIUS_SINGLE, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->no_radius_when_single, is_hov(ui, HIT_SW_WM_NO_RADIUS_SINGLE, 0, 0));

    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = my + strip_h + 26.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Focus & Behavior");

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Focus Follows Mouse");
    hit_add(ui, HIT_SW_WM_SLOPPY, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->sloppy_focus, is_hov(ui, HIT_SW_WM_SLOPPY, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Warp Cursor");
    hit_add(ui, HIT_SW_WM_WARP, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->warp_cursor, is_hov(ui, HIT_SW_WM_WARP, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Cross-Monitor Focus");
    hit_add(ui, HIT_SW_WM_CROSS_MON, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->focus_cross_monitor, is_hov(ui, HIT_SW_WM_CROSS_MON, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Floating Snap");
    hit_add(ui, HIT_SW_WM_SNAP, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->enable_floating_snap, is_hov(ui, HIT_SW_WM_SNAP, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Drag Tile to Tile");
    hit_add(ui, HIT_SW_WM_DRAG_TILE, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->drag_tile_to_tile, is_hov(ui, HIT_SW_WM_DRAG_TILE, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Fullscreen Idle Inhibit");
    hit_add(ui, HIT_SW_WM_IDLE_FS, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->idle_inhibit_fullscreen, is_hov(ui, HIT_SW_WM_IDLE_FS, 0, 0));

    ry += 28.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);
    ry += 26.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Animations");
    hit_add(ui, HIT_SW_WM_ANIM, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->animations, is_hov(ui, HIT_SW_WM_ANIM, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Layer Animations");
    hit_add(ui, HIT_SW_WM_LAYER_ANIM, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->layer_animations, is_hov(ui, HIT_SW_WM_LAYER_ANIM, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Window Style");
    const char *as_l[] = { "Zoom", "Slide" };
    int asa = (strcasecmp(mc->anim_type_open, "slide") == 0) ? 1 : 0;
    draw_inline_opts(ui, cr, rrx, ry, as_l, 2, asa, HIT_OPT_WM_ANIM_STYLE, 0);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Speed");
    const char *sp_l[] = { "Instant", "Snappy", "Smooth" };
    int spa = (mc->anim_dur_open <= 0) ? 0 : (mc->anim_dur_open <= 160 ? 1 : 2);
    draw_inline_opts(ui, cr, rrx, ry, sp_l, 3, spa, HIT_OPT_WM_ANIM_SPEED, 0);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Move Duration");
    double asl_x = rx + 116.0, asl_w = (rrx - rx) - 180.0;
    hit_add(ui, HIT_SLIDER_WM_ANIM_MOVE, asl_x - 6.0, ry - 12.0, asl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, asl_x, ry, asl_w, (double)mc->anim_dur_move / 300.0, false,
                   is_hov(ui, HIT_SLIDER_WM_ANIM_MOVE, 0, 0) || ui->drag_slider == HIT_SLIDER_WM_ANIM_MOVE);
    snprintf(vbuf, sizeof(vbuf), "%d ms", mc->anim_dur_move);
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, vbuf);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Tag Duration");
    hit_add(ui, HIT_SLIDER_WM_ANIM_TAG, asl_x - 6.0, ry - 12.0, asl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, asl_x, ry, asl_w, (double)mc->anim_dur_tag / 350.0, false,
                   is_hov(ui, HIT_SLIDER_WM_ANIM_TAG, 0, 0) || ui->drag_slider == HIT_SLIDER_WM_ANIM_TAG);
    snprintf(vbuf, sizeof(vbuf), "%d ms", mc->anim_dur_tag);
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, vbuf);
}

/* ---------- PAGE 5: MOUSE & TOUCHPAD ---------- */

void draw_page_input(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    MangoCfg *mc = ui->d.mango;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 42.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    double dx = mx + pad;
    if (mc->n_devices == 0) {
        cr_draw_text_mid(ui->d.r, cr, dx, sy, 0, 12.0, false, t->muted, ALIGN_LEFT, "No pointer devices detected");
    } else {
        for (int i = 0; i < mc->n_devices && i < 3 && dx < ui->lw - 180.0; i++) {
            cr_dot(cr, dx + 3.0, sy, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, dx + 14.0, sy, 260.0, 12.0, false, t->fg, ALIGN_LEFT, mc->devices[i].name);
            dx += fmin(260.0, cr_text_width(ui->d.r, cr, 12.0, false, mc->devices[i].name)) + 34.0;
        }
    }
    draw_link(ui, cr, ui->lw - pad, sy, "Reset Defaults", HIT_INPUT_RESET, 0, 0);

    double mid_x = mx + floor(mw * 0.5);
    cr_vline(cr, mid_x, my + strip_h, H, t->border);

    const char *acc_l[] = { "None", "Flat", "Adaptive" };

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = my + strip_h + 26.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Pointer");

    ly += 40.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Speed");
    double msl_x = lx + 112.0, msl_w = (lrx - lx) - 166.0;
    hit_add(ui, HIT_SLIDER_MOUSE_SPEED, msl_x - 6.0, ly - 12.0, msl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, msl_x, ly, msl_w, (mc->mouse_accel_speed + 1.0) * 0.5, true,
                   is_hov(ui, HIT_SLIDER_MOUSE_SPEED, 0, 0) || ui->drag_slider == HIT_SLIDER_MOUSE_SPEED);
    char sp_s[16];
    snprintf(sp_s, sizeof(sp_s), "%+.2f", mc->mouse_accel_speed);
    if (fabs(mc->mouse_accel_speed) < 0.005) snprintf(sp_s, sizeof(sp_s), "0.00");
    cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, sp_s);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Acceleration");
    draw_inline_opts(ui, cr, lrx, ly, acc_l, 3, mc->mouse_accel_profile, HIT_OPT_MOUSE_ACCEL, 0);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Natural Scrolling");
    hit_add(ui, HIT_SW_MOUSE_NATSCROLL, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->mouse_natural_scrolling, is_hov(ui, HIT_SW_MOUSE_NATSCROLL, 0, 0));

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Left-Handed");
    hit_add(ui, HIT_SW_MOUSE_LEFT, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->mouse_left_handed, is_hov(ui, HIT_SW_MOUSE_LEFT, 0, 0));

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Middle Emulation");
    hit_add(ui, HIT_SW_MOUSE_MID, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->mouse_middle_emulation, is_hov(ui, HIT_SW_MOUSE_MID, 0, 0));

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Scroll Method");
    int msm = (mc->mouse_scroll_method >= 0 && mc->mouse_scroll_method < 4) ? mc->mouse_scroll_method : 0;
    draw_picker_trigger(ui, cr, lrx, ly, MOUSE_SCROLL_LABELS[msm], HIT_PICK_MOUSE_SCROLL, PICK_MOUSE_SCROLL);

    ly += 30.0;
    cr_hline(cr, mx, mid_x, ly, t->border);
    ly += 26.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Cursor");
    char cur_link[96];
    snprintf(cur_link, sizeof(cur_link), "%.56s · %d px →",
             mc->cursor_theme[0] ? mc->cursor_theme : "Cursor", mc->cursor_size);
    draw_link(ui, cr, lrx, ly, cur_link, HIT_JUMP_PAGE, PAGE_APPEARANCE, 0);

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Hide While Typing");
    hit_add(ui, HIT_SW_CURSOR_HIDE_KEY, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, mc->cursor_hide_on_keypress, is_hov(ui, HIT_SW_CURSOR_HIDE_KEY, 0, 0));

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Auto-Hide");
    const char *ah_l[] = { "Off", "3s", "5s", "10s" };
    int aha = (mc->cursor_hide_timeout <= 0) ? 0 : (mc->cursor_hide_timeout <= 3 ? 1 : (mc->cursor_hide_timeout <= 5 ? 2 : 3));
    draw_inline_opts(ui, cr, lrx, ly, ah_l, 4, aha, HIT_OPT_CURSOR_AUTOHIDE, 0);

    /* Right: Touchpad */
    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = my + strip_h + 26.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Touchpad");
    hit_add(ui, HIT_SW_TP_ENABLE, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, !mc->disable_trackpad, is_hov(ui, HIT_SW_TP_ENABLE, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Speed");
    double tsl_x = rx + 112.0, tsl_w = (rrx - rx) - 166.0;
    hit_add(ui, HIT_SLIDER_TP_SPEED, tsl_x - 6.0, ry - 12.0, tsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, tsl_x, ry, tsl_w, (mc->trackpad_accel_speed + 1.0) * 0.5, true,
                   is_hov(ui, HIT_SLIDER_TP_SPEED, 0, 0) || ui->drag_slider == HIT_SLIDER_TP_SPEED);
    snprintf(sp_s, sizeof(sp_s), "%+.2f", mc->trackpad_accel_speed);
    if (fabs(mc->trackpad_accel_speed) < 0.005) snprintf(sp_s, sizeof(sp_s), "0.00");
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, sp_s);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Acceleration");
    draw_inline_opts(ui, cr, rrx, ry, acc_l, 3, mc->trackpad_accel_profile, HIT_OPT_TP_ACCEL, 0);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Scroll Speed");
    hit_add(ui, HIT_SLIDER_TP_SCROLL, tsl_x - 6.0, ry - 12.0, tsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, tsl_x, ry, tsl_w, (mc->trackpad_scroll_factor - 0.2) / 2.8, false,
                   is_hov(ui, HIT_SLIDER_TP_SCROLL, 0, 0) || ui->drag_slider == HIT_SLIDER_TP_SCROLL);
    snprintf(sp_s, sizeof(sp_s), "%.1f×", mc->trackpad_scroll_factor);
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, sp_s);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Natural Scrolling");
    hit_add(ui, HIT_SW_TP_NATSCROLL, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->trackpad_natural_scrolling, is_hov(ui, HIT_SW_TP_NATSCROLL, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Tap to Click");
    hit_add(ui, HIT_SW_TP_TAP, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->tap_to_click, is_hov(ui, HIT_SW_TP_TAP, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Tap & Drag");
    hit_add(ui, HIT_SW_TP_TAPDRAG, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->tap_and_drag, is_hov(ui, HIT_SW_TP_TAPDRAG, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Drag Lock");
    hit_add(ui, HIT_SW_TP_DRAGLOCK, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->drag_lock, is_hov(ui, HIT_SW_TP_DRAGLOCK, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Disable While Typing");
    hit_add(ui, HIT_SW_TP_DWT, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->trackpad_disable_while_typing, is_hov(ui, HIT_SW_TP_DWT, 0, 0));

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Click Method");
    int tcm = (mc->trackpad_click_method >= 0 && mc->trackpad_click_method < 3) ? mc->trackpad_click_method : 2;
    draw_picker_trigger(ui, cr, rrx, ry, TP_CLICK_LABELS[tcm], HIT_PICK_TP_CLICK, PICK_TP_CLICK);

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Scroll Method");
    int tsm = (mc->trackpad_scroll_method >= 0 && mc->trackpad_scroll_method < 3) ? mc->trackpad_scroll_method : 1;
    draw_picker_trigger(ui, cr, rrx, ry, TP_SCROLL_LABELS[tsm], HIT_PICK_TP_SCROLL, PICK_TP_SCROLL);
}

/* ---------- PAGE 6: KEYBOARD ---------- */

void draw_page_keyboard(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    MangoCfg *mc = ui->d.mango;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;
    double mid_x = mx + floor(mw * 0.5);
    cr_vline(cr, mid_x, my, H, t->border);

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Layouts");
    draw_link(ui, cr, lrx, ly, "+ Add Layout", HIT_KBD_ADD_OPEN, 0, 0);

    ly += 38.0;
    for (int i = 0; i < mc->n_layouts; i++) {
        bool act = (i == mc->active_kbd_idx);
        double row_x = lx - 10.0, row_w = (lrx - lx) + 20.0;
        hit_add(ui, HIT_KBD_ROW, row_x, ly - 17.0, row_w - 62.0, 34.0, i, 0, CURSOR_POINTER);
        bool hrow = is_hov(ui, HIT_KBD_ROW, i, 0);
        if (act) cr_fill_rounded(cr, row_x, ly - 17.0, row_w, 34.0, t->inner_radius, t->surface);
        else if (hrow) cr_fill_rounded(cr, row_x, ly - 17.0, row_w, 34.0, t->inner_radius, cr_hex(0x0f0f13));
        if (act) cr_dot(cr, lx + 2.0, ly, 2.8, t->fg_bright);

        cr_draw_text_mid(ui->d.r, cr, lx + 16.0, ly, (lrx - lx) - 110.0, 12.0, act,
                         act ? t->fg_bright : t->fg, ALIGN_LEFT, mc->layouts[i].label);
        cr_draw_text_mid(ui->d.r, cr, lrx - 52.0, ly, 0, 11.5, false, t->muted, ALIGN_RIGHT, mc->layouts[i].code);

        if (i > 0) {
            hit_add(ui, HIT_KBD_MOVE_UP, lrx - 44.0, ly - 11.0, 18.0, 22.0, i, 0, CURSOR_POINTER);
            cr_draw_glyph(cr, GLYPH_CHEVRON_UP, lrx - 35.0, ly, 8.5,
                          is_hov(ui, HIT_KBD_MOVE_UP, i, 0) ? t->fg_bright : t->muted);
        }
        if (i + 1 < mc->n_layouts) {
            hit_add(ui, HIT_KBD_MOVE_DN, lrx - 28.0, ly - 11.0, 18.0, 22.0, i, 0, CURSOR_POINTER);
            cr_draw_glyph(cr, GLYPH_CHEVRON_DOWN, lrx - 19.0, ly, 8.5,
                          is_hov(ui, HIT_KBD_MOVE_DN, i, 0) ? t->fg_bright : t->muted);
        }
        if (mc->n_layouts > 1) {
            bool conf = (ui->kbd_del_confirm == i);
            double dw = conf ? 46.0 : 18.0;
            hit_add(ui, HIT_KBD_REMOVE, lrx - dw + 4.0, ly - 11.0, dw, 22.0, i, 0, CURSOR_POINTER);
            bool hr = is_hov(ui, HIT_KBD_REMOVE, i, 0);
            if (conf) {
                cr_fill_rounded(cr, lrx - dw + 4.0, ly - 10.0, dw, 20.0, 4.0, t->surface_hover);
                cr_draw_text_mid(ui->d.r, cr, lrx - dw + 4.0, ly, dw, 10.5, true, t->danger, ALIGN_CENTER, "Remove");
            } else {
                cr_draw_glyph(cr, GLYPH_CLOSE, lrx - 2.0, ly, 8.5, hr ? t->danger : t->dim);
            }
        }
        ly += 38.0;
    }

    ly += 10.0;
    cr_hline(cr, mx, mid_x, ly, t->border);
    ly += 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Options");

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Keyboard Model");
    draw_picker_trigger(ui, cr, lrx, ly, mc->xkb_model[0] ? mc->xkb_model : "pc105", HIT_PICK_KBD_MODEL, PICK_KBD_MODEL);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Switch Shortcut");
    draw_picker_trigger(ui, cr, lrx, ly, lookup_opt_label(mc->opt_grp, GRP_OPTS, GRP_OPTS_N), HIT_PICK_KBD_GRP, PICK_KBD_GRP);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Caps Lock");
    draw_picker_trigger(ui, cr, lrx, ly, lookup_opt_label(mc->opt_caps, CAPS_OPTS, CAPS_OPTS_N), HIT_PICK_KBD_CAPS, PICK_KBD_CAPS);

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "AltGr / 3rd Level");
    draw_picker_trigger(ui, cr, lrx, ly, lookup_opt_label(mc->opt_lv3, LV3_OPTS, LV3_OPTS_N), HIT_PICK_KBD_LV3, PICK_KBD_LV3);

    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Typing & Repeat");

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Repeat Rate");
    double rsl_x = rx + 116.0, rsl_w = (rrx - rx) - 186.0;
    hit_add(ui, HIT_SLIDER_REP_RATE, rsl_x - 6.0, ry - 12.0, rsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, rsl_x, ry, rsl_w, (double)(mc->repeat_rate - 10) / 70.0, false,
                   is_hov(ui, HIT_SLIDER_REP_RATE, 0, 0) || ui->drag_slider == HIT_SLIDER_REP_RATE);
    char rr_s[24];
    snprintf(rr_s, sizeof(rr_s), "%d /s", mc->repeat_rate);
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, rr_s);

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Repeat Delay");
    hit_add(ui, HIT_SLIDER_REP_DELAY, rsl_x - 6.0, ry - 12.0, rsl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_slider(ui->d.r, cr, rsl_x, ry, rsl_w, (double)(mc->repeat_delay - 100) / 900.0, false,
                   is_hov(ui, HIT_SLIDER_REP_DELAY, 0, 0) || ui->drag_slider == HIT_SLIDER_REP_DELAY);
    snprintf(rr_s, sizeof(rr_s), "%d ms", mc->repeat_delay);
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, rr_s);

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "NumLock on Startup");
    hit_add(ui, HIT_SW_NUMLOCK, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, mc->numlock_on, is_hov(ui, HIT_SW_NUMLOCK, 0, 0));

    ry += 34.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);
    ry += 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Test Input");
    char active_badge[64] = "";
    if (mc->active_kbd_idx >= 0 && mc->active_kbd_idx < mc->n_layouts) {
        snprintf(active_badge, sizeof(active_badge), "%s · %s", mc->layouts[mc->active_kbd_idx].code, mc->xkb_model);
    }
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, active_badge);

    ry += 24.0;
    hit_add(ui, HIT_KBD_TEST_BOX, rx, ry, rrx - rx, 38.0, 0, 0, CURSOR_TEXT);
    te_draw(&ui->kbd_test_te, ui->d.r, cr, rx, ry, rrx - rx, 38.0, 12.0,
            ui->focus == FOCUS_KBD_TEST, "Type here to test repeat speed and dead keys...", 12.0);
}

/* ---------- PAGE 7: SHORTCUTS ---------- */

static void format_bind_combo(const MangoBind *b, char *out, size_t sz) {
    char key_disp[48];
    if (strlen(b->key) == 1 && islower((unsigned char)b->key[0])) {
        key_disp[0] = (char)toupper((unsigned char)b->key[0]);
        key_disp[1] = '\0';
    } else if (strcmp(b->key, "comma") == 0) {
        snprintf(key_disp, sizeof(key_disp), ",");
    } else {
        snprintf(key_disp, sizeof(key_disp), "%.47s", b->key);
    }

    if (!b->mods[0] || strcasecmp(b->mods, "NONE") == 0) {
        snprintf(out, sz, "%s", key_disp);
        return;
    }
    char mfmt[96] = {0};
    size_t j = 0;
    for (size_t i = 0; b->mods[i] && j + 4 < sizeof(mfmt); i++) {
        if (b->mods[i] == '+') {
            mfmt[j++] = ' ';
            mfmt[j++] = '+';
            mfmt[j++] = ' ';
        } else {
            mfmt[j++] = b->mods[i];
        }
    }
    mfmt[j] = '\0';
    snprintf(out, sz, "%s + %s", mfmt, key_disp);
}

/* Unify Phone Link target pill display with Compositor keybinding format */
static void format_phone_target(const char *raw, char *out, size_t sz) {
    if (strncmp(raw, "mmsg:", 5) == 0) {
        const char *d = raw + 5;
        if (strncmp(d, "tagtoleft", 9) == 0)       snprintf(out, sz, "Move Workspace ←");
        else if (strncmp(d, "tagtoright", 10) == 0) snprintf(out, sz, "Move Workspace →");
        else if (strncmp(d, "viewtoleft", 10) == 0) snprintf(out, sz, "Prev Workspace");
        else if (strncmp(d, "viewtoright", 11) == 0)snprintf(out, sz, "Next Workspace");
        else {
            char tmp[96];
            snprintf(tmp, sizeof(tmp), "%.95s", d);
            char *comma = strchr(tmp, ',');
            if (comma) *comma = '\0';
            snprintf(out, sz, "%.95s", tmp);
        }
        return;
    }
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%.95s", raw);
    char res[128] = {0};
    size_t pos = 0;
    char *save = NULL;
    for (char *tok = strtok_r(tmp, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
        if (pos > 0 && pos + 4 < sizeof(res)) {
            res[pos++] = ' '; res[pos++] = '+'; res[pos++] = ' ';
        }
        if (strlen(tok) == 1 && islower((unsigned char)tok[0])) {
            if (pos + 2 < sizeof(res)) res[pos++] = (char)toupper((unsigned char)tok[0]);
        } else {
            int wn = snprintf(res + pos, sizeof(res) - pos, "%s", tok);
            if (wn > 0) pos += (size_t)wn;
        }
    }
    res[pos] = '\0';
    snprintf(out, sz, "%s", res[0] ? res : raw);
}

void draw_page_shortcuts(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    ShortcutStore *ss = ui->d.shortcuts;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    const char *tabs[] = { "Compositor", "Phone Link" };
    draw_flat_tabs(ui, cr, mx + pad, sy, tabs, 2);

    if (ui->subtab == 0) {
        double fw = 220.0, fh = 26.0, fx = ui->lw - pad - fw, fy = sy - fh * 0.5;
        if (ui->sc_conflict_msg[0]) {
            cr_draw_text_mid(ui->d.r, cr, fx - 14.0, sy, 0, 11.5, false, t->warn, ALIGN_RIGHT, ui->sc_conflict_msg);
        }
        hit_add(ui, HIT_SC_FILTER_BOX, fx, fy, fw, fh, 0, 0, CURSOR_TEXT);
        te_draw(&ui->sc_filter_te, ui->d.r, cr, fx, fy, fw, fh, 11.5,
                ui->focus == FOCUS_SC_FILTER, "Filter shortcuts...", 10.0);
        if (ui->sc_filter_te.len > 0) {
            hit_add(ui, HIT_SC_FILTER_CLEAR, fx + fw - 22.0, fy + 2.0, 20.0, 22.0, 0, 0, CURSOR_POINTER);
            cr_draw_glyph(cr, GLYPH_CLOSE, fx + fw - 12.0, sy, 8.5,
                          is_hov(ui, HIT_SC_FILTER_CLEAR, 0, 0) ? t->fg_bright : t->muted);
        }

        double top_y = my + strip_h + 1.0;
        double view_h = H - top_y;
        int matched[MAX_MANGO_BINDS], nm = 0;
        if (ss) {
            for (int i = 0; i < ss->n_binds; i++) {
                const MangoBind *b = &ss->binds[i];
                if (ui->sc_filter_te.len == 0 ||
                    strcasestr(b->label, ui->sc_filter_te.buf) ||
                    strcasestr(b->section, ui->sc_filter_te.buf) ||
                    strcasestr(b->mods, ui->sc_filter_te.buf) ||
                    strcasestr(b->key, ui->sc_filter_te.buf)) {
                    matched[nm++] = i;
                }
            }
        }

        double total_h = 12.0;
        const char *prev_sec = NULL;
        for (int k = 0; k < nm; k++) {
            const char *sec = ss->binds[matched[k]].section;
            if (!prev_sec || strcmp(prev_sec, sec) != 0) {
                total_h += prev_sec ? 42.0 : 28.0;
                prev_sec = sec;
            }
            total_h += 36.0;
        }
        total_h += 16.0;
        ui->sc_max_scroll = fmax(0.0, total_h - view_h);
        if (ui->sc_scroll > ui->sc_max_scroll) ui->sc_scroll = ui->sc_max_scroll;
        if (ui->sc_scroll < 0.0) ui->sc_scroll = 0.0;

        cairo_save(cr);
        cairo_rectangle(cr, mx, top_y, mw, view_h);
        cairo_clip(cr);

        if (nm == 0) {
            cr_draw_text_mid(ui->d.r, cr, mx + pad, top_y + 38.0, 0, 12.0, false, t->muted, ALIGN_LEFT,
                             "No matching shortcuts");
        } else {
            double y = top_y + 12.0 - ui->sc_scroll;
            prev_sec = NULL;
            for (int k = 0; k < nm; k++) {
                int idx = matched[k];
                const MangoBind *b = &ss->binds[idx];
                if (!prev_sec || strcmp(prev_sec, b->section) != 0) {
                    if (prev_sec) {
                        y += 10.0;
                        if (y >= top_y - 20.0 && y <= H + 20.0) cr_hline(cr, mx, ui->lw, y, t->border);
                        y += 16.0;
                    } else {
                        y += 12.0;
                    }
                    if (y >= top_y - 20.0 && y <= H + 20.0) {
                        cr_draw_text_mid(ui->d.r, cr, mx + pad, y, mw - pad * 2.0, 11.0, false, t->muted, ALIGN_LEFT, b->section);
                    }
                    y += 16.0;
                    prev_sec = b->section;
                }
                double rh = 34.0;
                if (y + rh >= top_y && y <= H) {
                    bool rec = (ui->focus == FOCUS_SC_RECORD && ui->sc_record_idx == idx);
                    hit_add(ui, HIT_SC_BIND_ROW, mx + pad - 10.0, y, mw - pad * 2.0 + 20.0, rh, idx, 0, CURSOR_POINTER);
                    bool hov = is_hov(ui, HIT_SC_BIND_ROW, idx, 0);
                    if (rec) {
                        cr_fill_rounded(cr, mx + pad - 10.0, y, mw - pad * 2.0 + 20.0, rh, t->inner_radius, t->surface);
                    } else if (hov) {
                        cr_fill_rounded(cr, mx + pad - 10.0, y, mw - pad * 2.0 + 20.0, rh, t->inner_radius, cr_hex(0x0f0f13));
                    }

                    char combo[160];
                    if (rec) snprintf(combo, sizeof(combo), "Press keys...");
                    else format_bind_combo(b, combo, sizeof(combo));

                    double pw = cr_text_width(ui->d.r, cr, 11.0, rec, combo) + 20.0;
                    if (pw < 34.0) pw = 34.0;
                    double px = ui->lw - pad - pw;
                    double cy = y + rh * 0.5;

                    cr_draw_text_mid(ui->d.r, cr, mx + pad, cy, (px - (mx + pad)) - 20.0, 12.0, rec,
                                     (rec || hov) ? t->fg_bright : t->fg, ALIGN_LEFT, b->label);

                    cr_fill_rounded(cr, px, cy - 11.5, pw, 23.0, t->inner_radius,
                                    rec ? t->surface_hover : t->surface);
                    cr_stroke_rounded(cr, px, cy - 11.5, pw, 23.0, t->inner_radius, rec ? 1.5 : 1.0,
                                      rec ? t->accent : (hov ? t->border_strong : t->border));
                    cr_draw_text_mid(ui->d.r, cr, px, cy, pw, 11.0, rec,
                                     rec ? t->fg_bright : t->muted_hi, ALIGN_CENTER, combo);
                }
                y += 36.0;
            }
        }
        cairo_restore(cr);
        cr_draw_scrollbar(cr, ui->lw - 7.0, top_y + 6.0, view_h - 12.0, ui->sc_scroll, ui->sc_max_scroll, t->border_strong);
    } else {
        draw_link(ui, cr, ui->lw - pad, sy, "+ Add Shortcut", HIT_PHONE_ADD_OPEN, 0, 0);

        double y = my + strip_h + 24.0;
        if (!ss || ss->n_phone == 0) {
            cr_draw_text_mid(ui->d.r, cr, mx + pad, y + 12.0, 0, 12.0, false, t->muted, ALIGN_LEFT,
                             "No phone shortcuts configured");
            return;
        }
        for (int i = 0; i < ss->n_phone; i++) {
            const PhoneBind *pb = &ss->phone[i];
            double rh = 40.0;
            double cy = y + rh * 0.5;
            if (i > 0) cr_hline(cr, mx + pad, ui->lw - pad, y, t->border);

            cr_draw_text_mid(ui->d.r, cr, mx + pad, cy, 240.0, 12.0, true, t->fg_bright, ALIGN_LEFT, pb->label);

            char fmt[128];
            format_phone_target(pb->target, fmt, sizeof(fmt));
            double pw = cr_text_width(ui->d.r, cr, 11.0, false, fmt) + 20.0;
            double right_ctrl = ui->lw - pad - 88.0;
            double px = right_ctrl - pw;
            cr_fill_rounded(cr, px, cy - 11.5, pw, 23.0, t->inner_radius, t->surface);
            cr_stroke_rounded(cr, px, cy - 11.5, pw, 23.0, t->inner_radius, 1.0, t->border);
            cr_draw_text_mid(ui->d.r, cr, px, cy, pw, 11.0, false, t->muted_hi, ALIGN_CENTER, fmt);

            double lrx = ui->lw - pad;
            if (i > 0) {
                hit_add(ui, HIT_PHONE_MOVE_UP, lrx - 66.0, cy - 11.0, 18.0, 22.0, i, 0, CURSOR_POINTER);
                cr_draw_glyph(cr, GLYPH_CHEVRON_UP, lrx - 57.0, cy, 8.5,
                              is_hov(ui, HIT_PHONE_MOVE_UP, i, 0) ? t->fg_bright : t->muted);
            }
            if (i + 1 < ss->n_phone) {
                hit_add(ui, HIT_PHONE_MOVE_DN, lrx - 46.0, cy - 11.0, 18.0, 22.0, i, 0, CURSOR_POINTER);
                cr_draw_glyph(cr, GLYPH_CHEVRON_DOWN, lrx - 37.0, cy, 8.5,
                              is_hov(ui, HIT_PHONE_MOVE_DN, i, 0) ? t->fg_bright : t->muted);
            }
            bool conf = (ui->phone_del_confirm == i);
            double dw = conf ? 48.0 : 20.0;
            hit_add(ui, HIT_PHONE_REMOVE, lrx - dw, cy - 11.0, dw, 22.0, i, 0, CURSOR_POINTER);
            bool hr = is_hov(ui, HIT_PHONE_REMOVE, i, 0);
            if (conf) {
                cr_fill_rounded(cr, lrx - dw, cy - 10.0, dw, 20.0, 4.0, t->surface_hover);
                cr_draw_text_mid(ui->d.r, cr, lrx - dw, cy, dw, 10.5, true, t->danger, ALIGN_CENTER, "Remove");
            } else {
                cr_draw_glyph(cr, GLYPH_CLOSE, lrx - 8.0, cy, 8.5, hr ? t->danger : t->dim);
            }
            y += rh;
        }
    }
}

/* ---------- PAGE 12: POWER & IDLE ---------- */

void draw_page_power(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;
    double mid_x = mx + floor(mw * 0.5);
    cr_vline(cr, mid_x, my, H, t->border);

    /* Left: Battery & Performance */
    double lx = mx + pad, lrx = mid_x - pad;
    double ly = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Battery");

    char charge_s[64] = "AC Only", draw_s[32] = "—", health_s[64] = "—";
    if (sn->has_battery) {
        snprintf(charge_s, sizeof(charge_s), "%d%% · %s", sn->bat_pct, sn->bat_status[0] ? sn->bat_status : "Unknown");
        if (sn->bat_watts > 0.05) snprintf(draw_s, sizeof(draw_s), "%.1f W", sn->bat_watts);
        if (sn->bat_health_pct > 0 && sn->bat_cycles > 0) snprintf(health_s, sizeof(health_s), "%d%% · %d cycles", sn->bat_health_pct, sn->bat_cycles);
        else if (sn->bat_health_pct > 0) snprintf(health_s, sizeof(health_s), "%d%%", sn->bat_health_pct);
    }

    const struct { const char *k; const char *v; } rows[] = {
        { "Power Source",   sn->ac_online ? "AC Adapter" : "Battery" },
        { "Charge",         charge_s },
        { "Power Draw",     draw_s },
        { "Battery Health", health_s },
    };

    ly += 40.0;
    for (int i = 0; i < (int)(sizeof(rows)/sizeof(rows[0])); i++) {
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 120.0, 12.0, false, t->muted, ALIGN_LEFT, rows[i].k);
        cr_draw_text_mid(ui->d.r, cr, lx + 124.0, ly, (lrx - lx) - 124.0, 12.0, false, t->fg, ALIGN_RIGHT, rows[i].v);
        if (i == 1 && sn->has_battery) {
            double pct = (double)sn->bat_pct / 100.0;
            if (pct > 1.0) pct = 1.0;
            if (pct < 0.0) pct = 0.0;
            cr_fill_rounded(cr, lx + 124.0, ly + 13.0, (lrx - lx) - 124.0, 2.0, 1.0, t->border);
            cr_fill_rounded(cr, lx + 124.0, ly + 13.0, ((lrx - lx) - 124.0) * pct, 2.0, 1.0, t->accent);
        }
        ly += 40.0;
    }

    ly += 12.0;
    cr_hline(cr, mx, mid_x, ly, t->border);
    ly += 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Performance");

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Power Profile");
    if (sn->gamemode_active) {
        cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->muted_hi, ALIGN_RIGHT, "Perf · Locked");
    } else {
        const char *pf_l[] = { "Auto", "Saver", "Balanced", "Perf" };
        draw_inline_opts(ui, cr, lrx, ly, pf_l, 4, (int)sn->power_prof, HIT_OPT_OV_POWER, 0);
    }

    ly += 42.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "GameMode");
    cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, sn->gamemode_active,
                     sn->gamemode_active ? t->accent : t->muted_hi, ALIGN_RIGHT,
                     sn->gamemode_active ? "Active" : "Inactive");

    /* Right: Idle & Sleep */
    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Idle & Sleep");

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Keep Awake");
    hit_add(ui, HIT_SW_KEEP_AWAKE, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->keep_awake, is_hov(ui, HIT_SW_KEEP_AWAKE, 0, 0));

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Auto-dim");
    const char *dim_l[] = { "1m", "3m", "5m", "Off" };
    draw_inline_opts(ui, cr, rrx, ry, dim_l, 4, sn->dim_preset, HIT_OPT_OV_DIM, 0);

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Auto-lock");
    const char *lk_l[] = { "2m", "5m", "10m", "Off" };
    draw_inline_opts(ui, cr, rrx, ry, lk_l, 4, sn->lock_preset, HIT_OPT_OV_LOCK, 0);

    ry += 32.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);

    static const int lock_secs[4] = { 120, 300, 600, 0 };
    int ls = (sn->lock_preset >= 0 && sn->lock_preset < 4) ? lock_secs[sn->lock_preset] : 0;
    char off_s[32], susp_s[32];
    if (sn->keep_awake) {
        snprintf(off_s, sizeof(off_s), "Paused");
        snprintf(susp_s, sizeof(susp_s), "Paused");
    } else if (ls <= 0) {
        snprintf(off_s, sizeof(off_s), "Off");
        snprintf(susp_s, sizeof(susp_s), "Off");
    } else {
        int dpms = ls + 180;
        int susp = ls + 380;
        snprintf(off_s, sizeof(off_s), "%dm", dpms / 60);
        if (susp % 60 == 0) snprintf(susp_s, sizeof(susp_s), "%dm", susp / 60);
        else snprintf(susp_s, sizeof(susp_s), "%dm %ds", susp / 60, susp % 60);
    }

    ry += 32.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->muted, ALIGN_LEFT, "Screen Off");
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, off_s);

    ry += 38.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->muted, ALIGN_LEFT, "Auto-suspend");
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->fg, ALIGN_RIGHT, susp_s);
}

/* ---------- PAGE 13: NOTIFICATIONS ---------- */

static void format_notif_age(long long ts_sec, char *buf, size_t sz) {
    if (ts_sec <= 0) { buf[0] = '\0'; return; }
    long long d = (long long)time(NULL) - ts_sec;
    if (d < 0) d = 0;
    if (d < 60) snprintf(buf, sz, "now");
    else if (d < 3600) snprintf(buf, sz, "%lldm", d / 60);
    else if (d < 86400) snprintf(buf, sz, "%lldh", d / 3600);
    else snprintf(buf, sz, "%lldd", d / 86400);
}

void draw_page_notifications(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;
    double mid_x = mx + floor(mw * 0.38);
    cr_vline(cr, mid_x, my, H, t->border);

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Controls");

    ly += 44.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Do Not Disturb");
    hit_add(ui, HIT_SW_DND, lrx - 32.0, ly - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, sn->dnd, is_hov(ui, HIT_SW_DND, 0, 0));

    ly += 34.0;
    cr_hline(cr, mx, mid_x, ly, t->border);
    ly += 32.0;

    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Test Notification");
    draw_link(ui, cr, lrx, ly, "Send", HIT_NOTIF_TEST, 0, 0);

    ly += 42.0;
    bool has_h = (sn->n_notif_hist > 0);
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, has_h ? t->fg : t->muted, ALIGN_LEFT, "Clear History");
    if (has_h) {
        const char *cl = ui->notif_clear_confirm ? "Confirm Clear" : "Clear";
        double tw = cr_text_width(ui->d.r, cr, 11.5, ui->notif_clear_confirm, cl) + 14.0;
        hit_add(ui, HIT_NOTIF_CLEAR, lrx - tw, ly - 12.0, tw, 24.0, 0, 0, CURSOR_POINTER);
        bool hc = is_hov(ui, HIT_NOTIF_CLEAR, 0, 0);
        if (ui->notif_clear_confirm) {
            cr_fill_rounded(cr, lrx - tw, ly - 11.0, tw, 22.0, 4.0, t->surface_hover);
            cr_draw_text_mid(ui->d.r, cr, lrx - tw, ly, tw, 11.0, true, t->danger, ALIGN_CENTER, cl);
        } else {
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 11.5, false, hc ? t->danger : t->muted, ALIGN_RIGHT, cl);
        }
    } else {
        cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 11.5, false, t->dim, ALIGN_RIGHT, "Empty");
    }

    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Recent History");
    if (sn->n_notif_hist > 0) {
        char cnt_s[16];
        snprintf(cnt_s, sizeof(cnt_s), "%d", sn->n_notif_hist);
        double hdr_w = cr_text_width(ui->d.r, cr, 13.0, true, "Recent History");
        cr_draw_text_mid(ui->d.r, cr, rx + hdr_w + 10.0, ry, 0, 11.5, false, t->muted, ALIGN_LEFT, cnt_s);
    }
    draw_link(ui, cr, rrx, ry, "Refresh", HIT_NOTIF_REFRESH, 0, 0);

    double list_top = my + 54.0;
    cr_hline(cr, mid_x, ui->lw, list_top, t->border);
    double view_h = H - list_top - 1.0;

    if (sn->n_notif_hist == 0) {
        cr_draw_text_mid(ui->d.r, cr, rx, list_top + 38.0, 0, 12.0, false, t->muted, ALIGN_LEFT, "No notifications");
        return;
    }

    double rh = 58.0;
    double content_h = sn->n_notif_hist * rh + 12.0;
    ui->notif_max_scroll = fmax(0.0, content_h - view_h);
    if (ui->notif_scroll > ui->notif_max_scroll) ui->notif_scroll = ui->notif_max_scroll;
    if (ui->notif_scroll < 0.0) ui->notif_scroll = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, mid_x + 1.0, list_top + 1.0, (ui->lw - mid_x) - 1.0, view_h);
    cairo_clip(cr);

    for (int i = 0; i < sn->n_notif_hist; i++) {
        const NotifHistItem *it = &sn->notif_hist[i];
        double y = list_top + 1.0 + i * rh - ui->notif_scroll;
        if (y + rh < list_top || y > H) continue;
        if (i > 0) cr_hline(cr, rx, rrx, y, t->border);

        hit_add(ui, HIT_NOTIF_ROW, mid_x + 6.0, y, (ui->lw - mid_x) - 12.0, rh, i, 0, CURSOR_DEFAULT);
        bool hrow = is_hov(ui, HIT_NOTIF_ROW, i, 0) || is_hov(ui, HIT_NOTIF_ITEM_DEL, (int)it->id, i);
        if (hrow) {
            cr_fill_rounded(cr, rx - 10.0, y + 3.0, (rrx - rx) + 20.0, rh - 6.0, t->inner_radius, cr_hex(0x0f0f13));
        }

        bool crit = (it->urgency >= 2);
        if (crit) cr_dot(cr, rx + 3.0, y + 20.0, 2.8, t->accent);
        double tx = crit ? rx + 14.0 : rx;

        char meta[112], age[24];
        format_notif_age(it->ts_ms, age, sizeof(age));
        if (it->app[0] && age[0]) snprintf(meta, sizeof(meta), "%s · %s", it->app, age);
        else if (it->app[0]) snprintf(meta, sizeof(meta), "%s", it->app);
        else snprintf(meta, sizeof(meta), "%s", age);

        double meta_rx = hrow ? rrx - 24.0 : rrx;
        double meta_w = cr_text_width(ui->d.r, cr, 10.5, false, meta);
        cr_draw_text_mid(ui->d.r, cr, tx, y + 20.0, fmax(60.0, (meta_rx - tx) - meta_w - 14.0), 12.0, true,
                         t->fg_bright, ALIGN_LEFT, it->summary[0] ? it->summary : it->app);
        cr_draw_text_mid(ui->d.r, cr, meta_rx, y + 20.0, 0, 10.5, false, t->muted, ALIGN_RIGHT, meta);

        if (it->body[0]) {
            cr_draw_text_mid(ui->d.r, cr, tx, y + 40.0, (meta_rx - tx) - 8.0, 11.5, false,
                             t->muted_hi, ALIGN_LEFT, it->body);
        }

        if (hrow) {
            hit_add(ui, HIT_NOTIF_ITEM_DEL, rrx - 18.0, y + 10.0, 22.0, 22.0, (int)it->id, i, CURSOR_POINTER);
            bool hdel = is_hov(ui, HIT_NOTIF_ITEM_DEL, (int)it->id, i);
            cr_draw_glyph(cr, GLYPH_CLOSE, rrx - 7.0, y + 21.0, 8.5, hdel ? t->danger : t->muted);
        }
    }
    cairo_restore(cr);
    cr_draw_scrollbar(cr, ui->lw - 7.0, list_top + 6.0, view_h - 12.0, ui->notif_scroll, ui->notif_max_scroll, t->border_strong);
}

/* ---------- PAGE 14: APPS & STARTUP ---------- */

void draw_page_apps(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    AppsState *as = ui->d.apps;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    const char *tabs[] = { "Default Apps", "Autostart" };
    draw_flat_tabs(ui, cr, mx + pad, sy, tabs, 2);

    if (!as) return;

    if (ui->subtab == 0) {
        double mid_x = mx + floor(mw * 0.5);
        cr_vline(cr, mid_x, my + strip_h, H, t->border);

        double lx = mx + pad, lrx = mid_x - pad;
        double ly = my + strip_h + 28.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Core Applications");
        ly += 44.0;
        for (int c = 0; c < 4 && c < as->n_cats; c++) {
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, as->cats[c].label);
            draw_picker_trigger_arg(ui, cr, lrx, ly, as->cats[c].cur_name, HIT_PICK_DEFAULT_APP, PICK_DEFAULT_APP, c);
            ly += 46.0;
        }

        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = my + strip_h + 28.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Media & Files");
        ry += 44.0;
        for (int c = 4; c < as->n_cats; c++) {
            cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, as->cats[c].label);
            draw_picker_trigger_arg(ui, cr, rrx, ry, as->cats[c].cur_name, HIT_PICK_DEFAULT_APP, PICK_DEFAULT_APP, c);
            ry += 46.0;
        }
    } else {
        double mid_x = mx + floor(mw * 0.54);
        cr_vline(cr, mid_x, my + strip_h, H, t->border);

        double lx = mx + pad, lrx = mid_x - pad;
        double ly = my + strip_h + 28.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Session Autostart");

        double list_top = my + strip_h + 52.0;
        double view_h = H - list_top;
        double rh = 38.0;
        ui->apps_max_scroll = fmax(0.0, as->n_autostart * rh + 16.0 - view_h);
        if (ui->apps_scroll > ui->apps_max_scroll) ui->apps_scroll = ui->apps_max_scroll;
        if (ui->apps_scroll < 0.0) ui->apps_scroll = 0.0;

        cairo_save(cr);
        cairo_rectangle(cr, mx, list_top, mid_x - mx - 1.0, view_h);
        cairo_clip(cr);
        for (int i = 0; i < as->n_autostart; i++) {
            const AutostartEntry *ae = &as->autostart[i];
            double cy = list_top + 18.0 + i * rh - ui->apps_scroll;
            if (cy + 20.0 < list_top || cy - 20.0 > H) continue;
            cr_draw_text_mid(ui->d.r, cr, lx, cy, (lrx - lx) - 46.0, 12.0, false,
                             ae->enabled ? t->fg : t->muted, ALIGN_LEFT, ae->label);
            hit_add(ui, HIT_SW_AUTOSTART, lrx - 32.0, cy - 12.0, 34.0, 24.0, i, 0, CURSOR_POINTER);
            cr_draw_switch(ui->d.r, cr, lrx - 30.0, cy, ae->enabled, is_hov(ui, HIT_SW_AUTOSTART, i, 0));
        }
        cairo_restore(cr);
        cr_draw_scrollbar(cr, mid_x - 7.0, list_top + 6.0, view_h - 12.0, ui->apps_scroll, ui->apps_max_scroll, t->border_strong);

        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = my + strip_h + 28.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Background Services");

        ry += 44.0;
        for (int i = 0; i < as->n_units; i++) {
            const UserUnitEntry *u = &as->units[i];
            if (u->active) cr_dot(cr, rx + 3.0, ry - 5.0, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, rx + 14.0, ry - 5.0, (rrx - rx) - 60.0, 12.0, u->active,
                             u->active ? t->fg_bright : t->fg, ALIGN_LEFT, u->label);
            cr_draw_text_mid(ui->d.r, cr, rx + 14.0, ry + 12.0, (rrx - rx) - 60.0, 10.5, false,
                             t->muted, ALIGN_LEFT, u->unit);
            hit_add(ui, HIT_SW_USER_UNIT, rrx - 32.0, ry - 12.0, 34.0, 24.0, i, 0, CURSOR_POINTER);
            cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, u->active, is_hov(ui, HIT_SW_USER_UNIT, i, 0));
            ry += 50.0;
        }
    }
}

/* ---------- PAGE 15: SYSTEM ---------- */

void draw_page_system(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;
    double mid_x = mx + floor(mw * 0.54);
    cr_vline(cr, mid_x, my, H, t->border);

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "About This System");
    draw_link(ui, cr, lrx, ly, ui->copied_flash ? "Copied ✓" : "Copy Info", HIT_SYS_COPY, 0, 0);

    char mem_s[64], disk_s[64], bat_s[64];
    snprintf(mem_s, sizeof(mem_s), "%.1f GiB + %.1f GiB zram", sn->ram_gib, sn->zram_gib);
    snprintf(disk_s, sizeof(disk_s), "%.1f / %.1f GiB", sn->disk_used_gib, sn->disk_total_gib);
    if (sn->bat_health_pct > 0 && sn->bat_cycles > 0) snprintf(bat_s, sizeof(bat_s), "%d%% health · %d cycles", sn->bat_health_pct, sn->bat_cycles);
    else if (sn->bat_health_pct > 0) snprintf(bat_s, sizeof(bat_s), "%d%% health", sn->bat_health_pct);
    else snprintf(bat_s, sizeof(bat_s), "%d%%", sn->bat_pct);

    const struct { const char *k; const char *v; } rows[] = {
        { "OS",         sn->os_name },
        { "Kernel",     sn->kernel },
        { "Compositor", sn->mango_ver },
        { "Hardware",   sn->host_model[0] ? sn->host_model : "Linux PC" },
        { "Processor",  sn->cpu_model },
        { "Memory",     mem_s },
        { "Storage",    disk_s },
        { "Battery",    sn->has_battery ? bat_s : "AC Power" },
    };

    ly += 40.0;
    for (int i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); i++) {
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 100.0, 12.0, false, t->muted, ALIGN_LEFT, rows[i].k);
        cr_draw_text_mid(ui->d.r, cr, lx + 112.0, ly, (lrx - lx) - 112.0, 12.0, false,
                         t->fg, ALIGN_RIGHT, rows[i].v);
        if (i == 6 && sn->disk_total_gib > 0.1) {
            double pct = sn->disk_used_gib / sn->disk_total_gib;
            if (pct > 1.0) pct = 1.0;
            cr_fill_rounded(cr, lx + 112.0, ly + 13.0, (lrx - lx) - 112.0, 2.0, 1.0, t->border);
            cr_fill_rounded(cr, lx + 112.0, ly + 13.0, ((lrx - lx) - 112.0) * pct, 2.0, 1.0, t->accent);
        }
        ly += 40.0;
    }

    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = my + 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Date & Time");

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Automatic Time (NTP)");
    hit_add(ui, HIT_SW_NTP, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, sn->ntp_enabled, is_hov(ui, HIT_SW_NTP, 0, 0));

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Timezone");
    draw_picker_trigger(ui, cr, rrx, ry, sn->timezone, HIT_PICK_TZ, PICK_TZ);

    ry += 34.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);
    ry += 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Region");

    ry += 40.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Locale");
    cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->muted_hi, ALIGN_RIGHT, sn->locale);
}
