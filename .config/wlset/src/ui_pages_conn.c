#define _GNU_SOURCE
#include "ui_internal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int find_wg_autoconnect_idx(const AppsState *as) {
    if (!as) return -1;
    for (int i = 0; i < as->n_autostart; i++) {
        if (strstr(as->autostart[i].cmd, "wg-autoconnect")) return i;
    }
    return -1;
}

/* ---------- PAGE 8: NETWORK (Wi-Fi + WireGuard VPN) ---------- */

void draw_page_network(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    NetBtState *nb = ui->d.net_bt;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    const char *tabs[] = { "Wi-Fi", "WireGuard VPN" };
    draw_flat_tabs(ui, cr, mx + pad, sy, tabs, 2);

    if (!nb) return;
    double top_y = my + strip_h;
    double mid_x = mx + floor(mw * 0.42);
    cr_vline(cr, mid_x, top_y, H, t->border);

    if (ui->subtab == 0) {
        /* Top strip right: + Hidden, Scan | Wi-Fi [switch] */
        cr_draw_text_mid(ui->d.r, cr, ui->lw - pad - 42.0, sy, 0, 11.5, false, t->muted, ALIGN_RIGHT, "Wi-Fi");
        hit_add(ui, HIT_SW_WIFI, ui->lw - pad - 32.0, sy - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_switch(ui->d.r, cr, ui->lw - pad - 30.0, sy, sn->wifi_powered, is_hov(ui, HIT_SW_WIFI, 0, 0));

        if (nb->wifi_powered) {
            double lbl_w = cr_text_width(ui->d.r, cr, 11.5, false, "Wi-Fi");
            double sep_x = ui->lw - pad - 42.0 - lbl_w - 16.0;
            cr_vline(cr, sep_x, sy - 7.0, sy + 7.0, t->border_strong);
            const char *sc_lbl = nb->wifi_scanning ? "Scanning..." : "Scan";
            double sc_rx = sep_x - 16.0;
            draw_link(ui, cr, sc_rx, sy, sc_lbl, HIT_WIFI_SCAN, 0, 0);
            double sc_w = cr_text_width(ui->d.r, cr, 11.5, false, sc_lbl);
            draw_link(ui, cr, sc_rx - sc_w - 20.0, sy, "+ Hidden", HIT_WIFI_HIDDEN_OPEN, 0, 0);
        }

        /* Left: Current Connection */
        double lx = mx + pad, lrx = mid_x - pad;
        double ly = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Connection");
        if (nb->wifi_powered && nb->wifi_connected) {
            draw_link(ui, cr, lrx, ly, "Disconnect", HIT_WIFI_DISCONNECT, 0, 0);
        }

        ly += 42.0;
        if (!nb->wifi_powered) {
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "Wi-Fi is turned off");
        } else if (!nb->wifi_connected) {
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "Not connected");
        } else {
            cr_dot(cr, lx + 3.0, ly, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, lx + 15.0, ly, (lrx - lx) - 20.0, 13.0, true,
                             t->fg_bright, ALIGN_LEFT, nb->wifi_ssid[0] ? nb->wifi_ssid : "Connected");
            ly += 38.0;
            char sig_s[32] = "";
            if (nb->wifi_rssi < 0) snprintf(sig_s, sizeof(sig_s), "%d dBm", nb->wifi_rssi);
            const struct { const char *k; const char *v; } rows[] = {
                { "IPv4",     nb->wifi_ipv4 },
                { "Band",     nb->wifi_freq },
                { "Signal",   sig_s },
                { "Security", nb->wifi_security },
                { "Bitrate",  nb->wifi_bitrate },
            };
            for (int i = 0; i < (int)(sizeof(rows)/sizeof(rows[0])); i++) {
                if (!rows[i].v || !rows[i].v[0]) continue;
                cr_draw_text_mid(ui->d.r, cr, lx, ly, 92.0, 12.0, false, t->muted, ALIGN_LEFT, rows[i].k);
                cr_draw_text_mid(ui->d.r, cr, lx + 96.0, ly, (lrx - lx) - 96.0, 12.0, false,
                                 t->fg, ALIGN_RIGHT, rows[i].v);
                ly += 36.0;
            }
        }

        if (nb->wifi_busy_ssid[0]) {
            ly += 12.0;
            char bmsg[96];
            snprintf(bmsg, sizeof(bmsg), "Connecting to %.56s...", nb->wifi_busy_ssid);
            cr_draw_text_mid(ui->d.r, cr, lx, ly, lrx - lx, 11.5, false, t->muted_hi, ALIGN_LEFT, bmsg);
        } else if (nb->wifi_err[0]) {
            ly += 12.0;
            cr_draw_text_mid(ui->d.r, cr, lx, ly, lrx - lx, 11.5, false, t->danger, ALIGN_LEFT, nb->wifi_err);
        }

        /* Right: Networks list with vector signal bars + lock icon */
        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Networks");
        if (nb->n_nets > 0) {
            char ns[16];
            snprintf(ns, sizeof(ns), "%d", nb->n_nets);
            cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, ns);
        }

        double list_top = top_y + 52.0;
        cr_hline(cr, mid_x, ui->lw, list_top, t->border);
        double view_h = H - list_top - 1.0;

        if (!nb->wifi_powered || nb->n_nets == 0) {
            cr_draw_text_mid(ui->d.r, cr, rx, list_top + 36.0, 0, 12.0, false, t->muted, ALIGN_LEFT,
                             nb->wifi_powered ? "No networks found" : "Turn on Wi-Fi to scan");
        } else {
            double rh = 44.0;
            ui->net_max_scroll = fmax(0.0, nb->n_nets * rh + 16.0 - view_h);
            if (ui->net_scroll > ui->net_max_scroll) ui->net_scroll = ui->net_max_scroll;
            if (ui->net_scroll < 0.0) ui->net_scroll = 0.0;

            cairo_save(cr);
            cairo_rectangle(cr, mid_x + 1.0, list_top + 1.0, (ui->lw - mid_x) - 1.0, view_h);
            cairo_clip(cr);

            for (int i = 0; i < nb->n_nets; i++) {
                const WifiNet *w = &nb->nets[i];
                double y = list_top + 8.0 + i * rh - ui->net_scroll;
                if (y + rh < list_top || y > H) continue;
                double cy = y + rh * 0.5;
                double row_x = rx - 10.0, row_w = (rrx - rx) + 20.0;
                double act_reserve = w->known ? 96.0 : 12.0;

                hit_add(ui, HIT_WIFI_ROW, row_x, y + 3.0, row_w - act_reserve, rh - 6.0, i, 0, CURSOR_POINTER);
                bool hrow = is_hov(ui, HIT_WIFI_ROW, i, 0) || is_hov(ui, HIT_WIFI_AUTOCONN, i, 0) ||
                            is_hov(ui, HIT_WIFI_FORGET, i, 0);
                if (w->connected) cr_fill_rounded(cr, row_x, y + 3.0, row_w, rh - 6.0, t->inner_radius, t->surface);
                else if (hrow) cr_fill_rounded(cr, row_x, y + 3.0, row_w, rh - 6.0, t->inner_radius, cr_hex(0x0f0f13));

                if (w->connected) cr_dot(cr, rx + 2.0, cy, 2.8, t->fg_bright);
                bool is_busy = (nb->wifi_busy_ssid[0] && strcmp(nb->wifi_busy_ssid, w->ssid) == 0);
                double text_max = (rrx - rx) - (w->known ? 148.0 : 66.0);
                cr_draw_text_mid(ui->d.r, cr, rx + 16.0, cy, text_max, 12.0, w->connected,
                                 w->connected ? t->fg_bright : (hrow ? t->fg_bright : t->fg), ALIGN_LEFT, w->ssid);

                double bars_cx = w->known ? (rrx - 94.0) : (rrx - 8.0);
                if (is_busy) {
                    cr_draw_text_mid(ui->d.r, cr, bars_cx + 8.0, cy, 0, 10.5, false, t->muted_hi, ALIGN_RIGHT, "Connecting...");
                } else {
                    cr_draw_wifi_bars(cr, bars_cx, cy, w->bars,
                                      w->connected ? t->fg_bright : t->fg, t->border_strong);
                    if (w->secured) {
                        cr_draw_glyph(cr, GLYPH_LOCK, bars_cx - 20.0, cy, 10.0, t->muted);
                    }
                }

                if (w->known) {
                    double aw = 42.0, ax = rrx - 74.0;
                    hit_add(ui, HIT_WIFI_AUTOCONN, ax, cy - 11.0, aw, 22.0, i, 0, CURSOR_POINTER);
                    bool ha = is_hov(ui, HIT_WIFI_AUTOCONN, i, 0);
                    if (ha) cr_fill_rounded(cr, ax, cy - 11.0, aw, 22.0, 4.0, t->surface_hover);
                    else if (w->autoconnect) cr_fill_rounded(cr, ax, cy - 11.0, aw, 22.0, 4.0,
                                                             w->connected ? t->surface_hover : cr_hex(0x16161a));
                    cr_draw_text_mid(ui->d.r, cr, ax, cy, aw, 10.5, false,
                                     ha ? t->fg_bright : (w->autoconnect ? t->muted_hi : t->muted), ALIGN_CENTER, "Auto");

                    bool conf = (ui->wifi_forget_confirm == i);
                    double fw = conf ? 46.0 : 20.0;
                    hit_add(ui, HIT_WIFI_FORGET, rrx - fw, cy - 11.0, fw, 22.0, i, 0, CURSOR_POINTER);
                    bool hf = is_hov(ui, HIT_WIFI_FORGET, i, 0);
                    if (conf) {
                        cr_fill_rounded(cr, rrx - fw, cy - 10.0, fw, 20.0, 4.0, t->surface_hover);
                        cr_draw_text_mid(ui->d.r, cr, rrx - fw, cy, fw, 10.5, true, t->danger, ALIGN_CENTER, "Forget");
                    } else {
                        cr_draw_glyph(cr, GLYPH_CLOSE, rrx - 8.0, cy, 8.5, hf ? t->danger : t->dim);
                    }
                }
            }
            cairo_restore(cr);
            cr_draw_scrollbar(cr, ui->lw - 7.0, list_top + 6.0, view_h - 12.0, ui->net_scroll, ui->net_max_scroll, t->border_strong);
        }
    } else {
        /* Tab 1: WireGuard VPN */
        cr_draw_text_mid(ui->d.r, cr, ui->lw - pad - 42.0, sy, 0, 11.5, false, t->muted, ALIGN_RIGHT, "VPN");
        hit_add(ui, HIT_SW_VPN, ui->lw - pad - 32.0, sy - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_switch(ui->d.r, cr, ui->lw - pad - 30.0, sy, nb->vpn_connected, is_hov(ui, HIT_SW_VPN, 0, 0));
        {
            double lbl_w = cr_text_width(ui->d.r, cr, 11.5, false, "VPN");
            double sep_x = ui->lw - pad - 42.0 - lbl_w - 16.0;
            cr_vline(cr, sep_x, sy - 7.0, sy + 7.0, t->border_strong);
            draw_link(ui, cr, sep_x - 16.0, sy, "Fastest", HIT_VPN_FASTEST, 0, 0);
        }

        double lx = mx + pad, lrx = mid_x - pad;
        double ly = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Tunnel");
        if (nb->vpn_connected) {
            draw_link(ui, cr, lrx, ly, "Disconnect", HIT_VPN_DISCONNECT, 0, 0);
        }

        ly += 42.0;
        if (nb->vpn_connected) {
            cr_dot(cr, lx + 3.0, ly, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, lx + 15.0, ly, (lrx - lx) - 20.0, 13.0, true, t->fg_bright, ALIGN_LEFT,
                             nb->vpn_label[0] ? nb->vpn_label : nb->vpn_cc);
            ly += 38.0;
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 92.0, 12.0, false, t->muted, ALIGN_LEFT, "Interface");
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, nb->vpn_iface);
            ly += 36.0;
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 92.0, 12.0, false, t->muted, ALIGN_LEFT, "Region");
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, nb->vpn_cc);
        } else {
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "Disconnected");
        }

        ly += 36.0;
        cr_hline(cr, mx, mid_x, ly, t->border);
        ly += 28.0;
        int wg_auto_idx = find_wg_autoconnect_idx(ui->d.apps);
        bool wg_auto_on = (wg_auto_idx >= 0) ? ui->d.apps->autostart[wg_auto_idx].enabled : false;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->fg, ALIGN_LEFT, "Auto-connect on Login");
        if (wg_auto_idx >= 0) {
            hit_add(ui, HIT_VPN_AUTOCONN, lrx - 32.0, ly - 12.0, 34.0, 24.0, wg_auto_idx, 0, CURSOR_POINTER);
            cr_draw_switch(ui->d.r, cr, lrx - 30.0, ly, wg_auto_on, is_hov(ui, HIT_VPN_AUTOCONN, wg_auto_idx, 0));
        } else {
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 11.5, false, t->muted, ALIGN_RIGHT, "Unavailable");
        }

        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Profiles");
        char cnt_s[16];
        snprintf(cnt_s, sizeof(cnt_s), "%d", nb->n_vpns);
        cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 11.5, false, t->muted, ALIGN_RIGHT, cnt_s);

        double list_top = top_y + 52.0;
        cr_hline(cr, mid_x, ui->lw, list_top, t->border);
        double view_h = H - list_top - 1.0;

        if (nb->n_vpns == 0) {
            cr_draw_text_mid(ui->d.r, cr, rx, list_top + 36.0, 0, 12.0, false, t->muted, ALIGN_LEFT, "No WireGuard profiles");
        } else {
            double rh = 44.0;
            ui->net_max_scroll = fmax(0.0, nb->n_vpns * rh + 16.0 - view_h);
            if (ui->net_scroll > ui->net_max_scroll) ui->net_scroll = ui->net_max_scroll;
            if (ui->net_scroll < 0.0) ui->net_scroll = 0.0;

            cairo_save(cr);
            cairo_rectangle(cr, mid_x + 1.0, list_top + 1.0, (ui->lw - mid_x) - 1.0, view_h);
            cairo_clip(cr);

            for (int i = 0; i < nb->n_vpns; i++) {
                const VpnProf *v = &nb->vpns[i];
                double y = list_top + 8.0 + i * rh - ui->net_scroll;
                if (y + rh < list_top || y > H) continue;
                double cy = y + rh * 0.5;
                double row_x = rx - 10.0, row_w = (rrx - rx) + 20.0;

                hit_add(ui, HIT_VPN_ROW, row_x, y + 3.0, row_w - 48.0, rh - 6.0, i, 0, CURSOR_POINTER);
                bool hrow = is_hov(ui, HIT_VPN_ROW, i, 0) || is_hov(ui, HIT_VPN_REMOVE, i, 0);
                if (v->active) cr_fill_rounded(cr, row_x, y + 3.0, row_w, rh - 6.0, t->inner_radius, t->surface);
                else if (hrow) cr_fill_rounded(cr, row_x, y + 3.0, row_w, rh - 6.0, t->inner_radius, cr_hex(0x0f0f13));

                if (v->active) cr_dot(cr, rx + 2.0, cy, 2.8, t->fg_bright);
                cr_draw_text_mid(ui->d.r, cr, rx + 16.0, cy, (rrx - rx) - 156.0, 12.0, v->active,
                                 v->active ? t->fg_bright : (hrow ? t->fg_bright : t->fg), ALIGN_LEFT,
                                 v->label[0] ? v->label : v->name);
                cr_draw_text_mid(ui->d.r, cr, rrx - 52.0, cy, 0, 10.5, false, t->muted, ALIGN_RIGHT, v->ip);

                bool conf = (ui->vpn_del_confirm == i);
                double fw = conf ? 48.0 : 20.0;
                hit_add(ui, HIT_VPN_REMOVE, rrx - fw, cy - 11.0, fw, 22.0, i, 0, CURSOR_POINTER);
                bool hf = is_hov(ui, HIT_VPN_REMOVE, i, 0);
                if (conf) {
                    cr_fill_rounded(cr, rrx - fw, cy - 10.0, fw, 20.0, 4.0, t->surface_hover);
                    cr_draw_text_mid(ui->d.r, cr, rrx - fw, cy, fw, 10.5, true, t->danger, ALIGN_CENTER, "Remove");
                } else {
                    cr_draw_glyph(cr, GLYPH_CLOSE, rrx - 8.0, cy, 8.5, hf ? t->danger : t->dim);
                }
            }
            cairo_restore(cr);
            cr_draw_scrollbar(cr, ui->lw - 7.0, list_top + 6.0, view_h - 12.0, ui->net_scroll, ui->net_max_scroll, t->border_strong);
        }
    }
}

/* ---------- PAGE 9: BLUETOOTH ---------- */

void draw_page_bluetooth(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    NetBtState *nb = ui->d.net_bt;
    AudioCfgState *as = ui->d.audio;
    const SysSnapshot *sn = sys_sync_snap(ui->d.sys);
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    if (!nb) return;

    if (nb->bt_err[0]) {
        cr_draw_text_mid(ui->d.r, cr, mx + pad, sy, 360.0, 11.5, false, t->danger, ALIGN_LEFT, nb->bt_err);
    } else if (!nb->bt_powered) {
        cr_draw_text_mid(ui->d.r, cr, mx + pad, sy, 0, 12.0, false, t->muted, ALIGN_LEFT, "Bluetooth Off");
    } else if (nb->bt_discovering) {
        cr_draw_text_mid(ui->d.r, cr, mx + pad, sy, 0, 12.0, false, t->muted_hi, ALIGN_LEFT, "Scanning for devices...");
    }

    cr_draw_text_mid(ui->d.r, cr, ui->lw - pad - 42.0, sy, 0, 11.5, false, t->muted, ALIGN_RIGHT, "Bluetooth");
    hit_add(ui, HIT_SW_BT, ui->lw - pad - 32.0, sy - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, ui->lw - pad - 30.0, sy, sn->bt_powered, is_hov(ui, HIT_SW_BT, 0, 0));

    if (nb->bt_powered) {
        double lbl_w = cr_text_width(ui->d.r, cr, 11.5, false, "Bluetooth");
        double sep_x = ui->lw - pad - 42.0 - lbl_w - 16.0;
        cr_vline(cr, sep_x, sy - 7.0, sy + 7.0, t->border_strong);
        draw_link(ui, cr, sep_x - 16.0, sy, nb->bt_discovering ? "Stop Scan" : "Scan",
                  HIT_BT_SCAN, 0, 0);
    }

    double top_y = my + strip_h;
    double mid_x = mx + floor(mw * 0.54);
    cr_vline(cr, mid_x, top_y, H, t->border);

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = top_y + 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Devices");
    char cnt_s[16];
    snprintf(cnt_s, sizeof(cnt_s), "%d", nb->n_bt_devs);
    cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 11.5, false, t->muted, ALIGN_RIGHT, cnt_s);

    double list_top = top_y + 52.0;
    cr_hline(cr, mx, mid_x, list_top, t->border);
    double view_h = H - list_top - 1.0;

    if (!nb->bt_powered || nb->n_bt_devs == 0) {
        cr_draw_text_mid(ui->d.r, cr, lx, list_top + 36.0, 0, 12.0, false, t->muted, ALIGN_LEFT,
                         nb->bt_powered ? "No Bluetooth devices found" : "Turn on Bluetooth to connect");
    } else {
        double rh = 52.0;
        ui->bt_max_scroll = fmax(0.0, nb->n_bt_devs * rh + 16.0 - view_h);
        if (ui->bt_scroll > ui->bt_max_scroll) ui->bt_scroll = ui->bt_max_scroll;
        if (ui->bt_scroll < 0.0) ui->bt_scroll = 0.0;

        cairo_save(cr);
        cairo_rectangle(cr, mx, list_top + 1.0, (mid_x - mx) - 1.0, view_h);
        cairo_clip(cr);

        for (int i = 0; i < nb->n_bt_devs; i++) {
            const BtDev *d = &nb->bt_devs[i];
            double y = list_top + 8.0 + i * rh - ui->bt_scroll;
            if (y + rh < list_top || y > H) continue;
            double row_x = lx - 10.0, row_w = (lrx - lx) + 20.0;
            double act_reserve = d->paired ? 96.0 : 12.0;

            hit_add(ui, HIT_BT_ROW, row_x, y + 3.0, row_w - act_reserve, rh - 6.0, i, 0, CURSOR_POINTER);
            bool hrow = is_hov(ui, HIT_BT_ROW, i, 0) || is_hov(ui, HIT_BT_TRUST, i, 0) ||
                        is_hov(ui, HIT_BT_UNPAIR, i, 0);
            if (d->connected) cr_fill_rounded(cr, row_x, y + 3.0, row_w, rh - 6.0, t->inner_radius, t->surface);
            else if (hrow) cr_fill_rounded(cr, row_x, y + 3.0, row_w, rh - 6.0, t->inner_radius, cr_hex(0x0f0f13));

            if (d->connected) cr_dot(cr, lx + 2.0, y + 19.0, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, lx + 16.0, y + 19.0, (lrx - lx) - (d->paired ? 116.0 : 30.0), 12.0, d->connected,
                             d->connected ? t->fg_bright : (hrow ? t->fg_bright : t->fg), ALIGN_LEFT, d->alias);

            bool busy = (nb->bt_busy_addr[0] && strcmp(nb->bt_busy_addr, d->addr) == 0);
            char sub[64];
            if (busy) snprintf(sub, sizeof(sub), "%s", d->connected ? "Disconnecting..." : (d->paired ? "Connecting..." : "Pairing..."));
            else if (d->connected && d->battery >= 0) snprintf(sub, sizeof(sub), "Connected · %d%%", d->battery);
            else if (d->connected) snprintf(sub, sizeof(sub), "Connected");
            else if (d->paired) snprintf(sub, sizeof(sub), "Paired · %s", d->addr);
            else snprintf(sub, sizeof(sub), "%s", d->addr);
            cr_draw_text_mid(ui->d.r, cr, lx + 16.0, y + 36.0, (lrx - lx) - (d->paired ? 116.0 : 30.0), 10.5, false,
                             busy ? t->muted_hi : t->muted, ALIGN_LEFT, sub);

            if (d->paired) {
                double cy = y + rh * 0.5;
                double tw = 44.0, tx = lrx - 74.0;
                hit_add(ui, HIT_BT_TRUST, tx, cy - 11.0, tw, 22.0, i, 0, CURSOR_POINTER);
                bool ht = is_hov(ui, HIT_BT_TRUST, i, 0);
                if (ht) cr_fill_rounded(cr, tx, cy - 11.0, tw, 22.0, 4.0, t->surface_hover);
                else if (d->trusted) cr_fill_rounded(cr, tx, cy - 11.0, tw, 22.0, 4.0, cr_hex(0x16161a));
                cr_draw_text_mid(ui->d.r, cr, tx, cy, tw, 10.5, false,
                                 ht ? t->fg_bright : (d->trusted ? t->muted_hi : t->muted), ALIGN_CENTER, "Trust");

                bool conf = (ui->bt_unpair_confirm == i);
                double fw = conf ? 48.0 : 20.0;
                hit_add(ui, HIT_BT_UNPAIR, lrx - fw, cy - 11.0, fw, 22.0, i, 0, CURSOR_POINTER);
                bool hu = is_hov(ui, HIT_BT_UNPAIR, i, 0);
                if (conf) {
                    cr_fill_rounded(cr, lrx - fw, cy - 10.0, fw, 20.0, 4.0, t->surface_hover);
                    cr_draw_text_mid(ui->d.r, cr, lrx - fw, cy, fw, 10.5, true, t->danger, ALIGN_CENTER, "Unpair");
                } else {
                    cr_draw_glyph(cr, GLYPH_CLOSE, lrx - 8.0, cy, 8.5, hu ? t->danger : t->dim);
                }
            }
        }
        cairo_restore(cr);
        cr_draw_scrollbar(cr, mid_x - 7.0, list_top + 6.0, view_h - 12.0, ui->bt_scroll, ui->bt_max_scroll, t->border_strong);
    }

    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = top_y + 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Adapter");

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Discoverable");
    hit_add(ui, HIT_SW_BT_DISCOV, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, nb->bt_discoverable, is_hov(ui, HIT_SW_BT_DISCOV, 0, 0));

    ry += 32.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);
    ry += 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Bluetooth Audio");

    int bt_card = -1;
    if (as) {
        for (int i = 0; i < as->n_cards; i++) {
            if (as->cards[i].is_bt) { bt_card = i; break; }
        }
    }
    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Active Codec");
    if (bt_card >= 0) {
        draw_picker_trigger_arg(ui, cr, rrx, ry, as->cards[bt_card].active_prof_label,
                                HIT_PICK_AUDIO_CARD_PROF, PICK_AUDIO_CARD_PROF, bt_card);
    } else {
        cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, t->muted, ALIGN_RIGHT, "No audio device");
    }

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "LHDC Quality");
    const char *lq_l[] = { "Auto", "High", "Mid", "Low" };
    draw_inline_opts(ui, cr, rrx, ry, lq_l, 4, nb->lhdc_quality, HIT_OPT_BT_LHDC, 0);

    ry += 44.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "AVRCP Hardware Volume");
    hit_add(ui, HIT_SW_BT_AVRCP, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, nb->avrcp_hw_vol, is_hov(ui, HIT_SW_BT_AVRCP, 0, 0));
}

/* ---------- PAGE 10: SOUND (Devices | App Routing | Interactive 20-Band Equalizer) ---------- */

static void fmt_eq_freq(float f, char *out, size_t sz) {
    if (f >= 9950.0f) snprintf(out, sz, "%.0fk", f / 1000.0f);
    else if (f >= 995.0f) {
        float k = f / 1000.0f;
        if (fabsf(k - roundf(k)) < 0.08f) snprintf(out, sz, "%.0fk", roundf(k));
        else snprintf(out, sz, "%.1fk", k);
    } else {
        snprintf(out, sz, "%.0f", f);
    }
}

static void draw_eq_response_graph(UiState *ui, cairo_t *cr, const EqProfView *pv, int cur_idx,
                                   double x, double y, double w, double h) {
    Theme *t = &ui->d.r->theme;
    cr_fill_rounded(cr, x, y, w, h, t->inner_radius, cr_hex(0x0c0c0f));
    cr_stroke_rounded(cr, x, y, w, h, t->inner_radius, 1.0, t->border);

    double px = x + 36.0, py = y + 16.0, pw = w - 50.0, ph = h - 38.0;
    const double max_db = 15.0;
    const double dbs[5] = { 12.0, 6.0, 0.0, -6.0, -12.0 };
    const char *dbl[5] = { "+12", "+6", "0", "-6", "-12" };
    for (int i = 0; i < 5; i++) {
        double gy = py + (max_db - dbs[i]) / (max_db * 2.0) * ph;
        cr_hline(cr, px, px + pw, gy, dbs[i] == 0.0 ? t->border_strong : t->border);
        cr_draw_text_mid(ui->d.r, cr, px - 8.0, gy, 0, 9.5, false, t->dim, ALIGN_RIGHT, dbl[i]);
    }

    const double lmin = log(20.0), lmax = log(20000.0);
    static const struct { double f; const char *lbl; } ticks[] = {
        { 31.0, "31" }, { 63.0, "63" }, { 125.0, "125" }, { 250.0, "250" }, { 500.0, "500" },
        { 1000.0, "1k" }, { 2000.0, "2k" }, { 4000.0, "4k" }, { 8000.0, "8k" }, { 16000.0, "16k" }
    };
    for (int i = 0; i < (int)(sizeof(ticks)/sizeof(ticks[0])); i++) {
        double frac = (log(ticks[i].f) - lmin) / (lmax - lmin);
        double gx = px + frac * pw;
        cr_draw_text_mid(ui->d.r, cr, gx, py + ph + 13.0, 0, 9.5, false, t->dim, ALIGN_CENTER, ticks[i].lbl);
    }

    if (!pv || !ui->d.eq) return;
    bool live_on = !pv->bypassed;
    enum { N_PTS = 160 };
    double curve[N_PTS];
    eq_ctrl_eval_curve(ui->d.eq, cur_idx, curve, N_PTS);

    double zero_y = py + ph * 0.5;
    Color line_c = eq_ctrl_is_ab(ui->d.eq) ? t->warn : (live_on ? t->accent : t->muted);

    cairo_save(cr);
    cairo_rectangle(cr, px, py - 2.0, pw, ph + 4.0);
    cairo_clip(cr);

    cairo_new_path(cr);
    cairo_move_to(cr, px, zero_y);
    for (int k = 0; k < N_PTS; k++) {
        double cx = px + ((double)k / (double)(N_PTS - 1)) * pw;
        double g = curve[k];
        if (g > max_db) g = max_db;
        if (g < -max_db) g = -max_db;
        double cy = py + (max_db - g) / (max_db * 2.0) * ph;
        cairo_line_to(cr, cx, cy);
    }
    cairo_line_to(cr, px + pw, zero_y);
    cairo_close_path(cr);
    cr_set_color_alpha(cr, line_c, live_on ? 0.14 : 0.06);
    cairo_fill(cr);

    cairo_new_path(cr);
    for (int k = 0; k < N_PTS; k++) {
        double cx = px + ((double)k / (double)(N_PTS - 1)) * pw;
        double g = curve[k];
        if (g > max_db) g = max_db;
        if (g < -max_db) g = -max_db;
        double cy = py + (max_db - g) / (max_db * 2.0) * ph;
        if (k == 0) cairo_move_to(cr, cx, cy);
        else cairo_line_to(cr, cx, cy);
    }
    cr_set_color(cr, line_c);
    cairo_set_line_width(cr, 1.8);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    /* Band control points — highlight active/hovered fader band */
    int hi_band = -1;
    if (ui->drag_slider == HIT_EQ_FADER) hi_band = ui->drag_slider_arg;
    else if (ui->hov_kind == HIT_EQ_FADER) hi_band = ui->hov_a;

    for (int b = 0; b < WLSET_EQ_BANDS; b++) {
        double f = pv->freqs[b];
        if (f < 20.0) f = 20.0;
        if (f > 20000.0) f = 20000.0;
        double bx = px + (log(f) - lmin) / (lmax - lmin) * pw;
        double g = pv->gains[b];
        if (g > max_db) g = max_db;
        if (g < -max_db) g = -max_db;
        double by = py + (max_db - g) / (max_db * 2.0) * ph;
        bool focus_b = (b == hi_band);
        if (focus_b) {
            cr_dot(cr, bx, by, 4.5, t->accent);
            cr_dot(cr, bx, by, 2.2, t->fg_bright);
        } else if (fabs(g) > 0.05) {
            cr_dot(cr, bx, by, 2.2, live_on ? t->fg_bright : t->muted_hi);
        }
    }
    cairo_restore(cr);
}

static void draw_eq_fader(UiState *ui, cairo_t *cr, HitKind hk, int arg_a,
                          double col_x, double col_w, double top_y, double track_h,
                          double val_db, double min_db, double max_db,
                          const char *bot_lbl, bool live_on) {
    Theme *t = &ui->d.r->theme;
    bool hov = is_hov(ui, hk, arg_a, 0);
    bool dragging = (ui->drag_slider == hk && (hk != HIT_EQ_FADER || ui->drag_slider_arg == arg_a));
    bool act = hov || dragging;

    double lane_top = top_y;
    double track_y = top_y + 18.0;
    double cx = floor(col_x + col_w * 0.5) + 0.5;
    double total_h = track_h + 38.0;

    hit_add(ui, hk, col_x, track_y - 8.0, col_w, track_h + 16.0, arg_a, 0, CURSOR_POINTER);
    if (act) {
        cr_fill_rounded(cr, col_x + 1.0, lane_top, col_w - 2.0, total_h, 4.0, cr_hex(0x101014));
    }

    /* Top dB readout */
    char vbuf[16];
    if (fabs(val_db) < 0.05) snprintf(vbuf, sizeof(vbuf), "0");
    else snprintf(vbuf, sizeof(vbuf), "%+.1f", val_db);
    Color vc = act ? t->fg_bright : (fabs(val_db) > 0.05 ? t->fg : t->dim);
    cr_draw_text_mid(ui->d.r, cr, col_x, lane_top + 8.0, col_w, 9.0, act, vc, ALIGN_CENTER, vbuf);

    /* Vertical track */
    double tw = 3.0;
    cr_fill_rounded(cr, cx - tw * 0.5, track_y, tw, track_h, 1.5, t->border);

    /* 0 dB center notch */
    double norm_zero = (0.0 - min_db) / (max_db - min_db);
    double zy = track_y + (1.0 - norm_zero) * track_h;
    cr_hline(cr, cx - 5.5, cx + 5.5, zy, t->border_strong);

    /* Normalized knob position */
    double norm = (val_db - min_db) / (max_db - min_db);
    if (norm < 0.0) norm = 0.0;
    if (norm > 1.0) norm = 1.0;
    double ky = track_y + (1.0 - norm) * track_h;

    /* Fill from 0 dB baseline to knob */
    if (fabs(ky - zy) > 1.0) {
        double fy = fmin(ky, zy), fh = fabs(ky - zy);
        Color fc = live_on ? (act ? t->fg_bright : t->accent) : t->muted;
        cr_fill_rounded(cr, cx - tw * 0.5, fy, tw, fh, 1.5, fc);
    }

    /* Crisp studio fader cap */
    double cap_w = act ? 14.0 : 12.0;
    double cap_h = 5.0;
    Color cap_c = act ? t->fg_bright : (fabs(val_db) > 0.05 ? t->fg : t->muted_hi);
    cr_fill_rounded(cr, cx - cap_w * 0.5, ky - cap_h * 0.5, cap_w, cap_h, 2.5, cap_c);

    /* Bottom label */
    cr_draw_text_mid(ui->d.r, cr, col_x, track_y + track_h + 13.0, col_w, 9.0, act,
                     act ? t->fg_bright : t->muted, ALIGN_CENTER, bot_lbl);
}

static void draw_eq_tool_btn(UiState *ui, cairo_t *cr, double right_x, double cy,
                             const char *label, HitKind hk, bool active, bool enabled, double *out_left_x) {
    Theme *t = &ui->d.r->theme;
    double bw = cr_text_width(ui->d.r, cr, 11.0, true, label) + 16.0;
    double bx = right_x - bw;
    if (enabled) hit_add(ui, hk, bx, cy - 12.0, bw, 24.0, 0, 0, CURSOR_POINTER);
    bool hov = enabled && is_hov(ui, hk, 0, 0);
    if (active) {
        cr_fill_rounded(cr, bx, cy - 12.0, bw, 24.0, t->inner_radius, t->surface_hover);
        cr_stroke_rounded(cr, bx, cy - 12.0, bw, 24.0, t->inner_radius, 1.0, t->warn);
    } else if (hov) {
        cr_fill_rounded(cr, bx, cy - 12.0, bw, 24.0, t->inner_radius, t->surface_hover);
    }
    Color tc = !enabled ? t->dim : (active ? t->warn : (hov ? t->fg_bright : t->muted_hi));
    cr_draw_text_mid(ui->d.r, cr, bx, cy, bw, 11.0, active, tc, ALIGN_CENTER, label);
    if (out_left_x) *out_left_x = bx;
}

void draw_page_sound(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    AudioCfgState *as = ui->d.audio;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    const char *tabs[] = { "Devices", "App Routing", "Equalizer" };
    draw_flat_tabs(ui, cr, mx + pad, sy, tabs, 3);

    double top_y = my + strip_h;

    if (ui->subtab == 0) {
        if (!as) return;
        double mid_x = mx + floor(mw * 0.5);
        cr_vline(cr, mid_x, top_y, H, t->border);

        double lx = mx + pad, lrx = mid_x - pad;
        double ly = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Output");

        ly += 38.0;
        int out_vol = (as->cur_sink_idx >= 0 && as->cur_sink_idx < as->n_sinks) ? as->sinks[as->cur_sink_idx].vol_pct : 0;
        bool out_mute = (as->cur_sink_idx >= 0 && as->cur_sink_idx < as->n_sinks) ? as->sinks[as->cur_sink_idx].muted : false;
        hit_add(ui, HIT_AUDIO_SINK_MUTE, lx - 4.0, ly - 12.0, 24.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_glyph(cr, out_mute ? GLYPH_MUTE : GLYPH_SOUND, lx + 7.0, ly, 12.5,
                      out_mute ? t->muted : (is_hov(ui, HIT_AUDIO_SINK_MUTE, 0, 0) ? t->fg_bright : t->fg));
        double sl_x = lx + 26.0, sl_w = (lrx - lx) - 74.0;
        hit_add(ui, HIT_SLIDER_AUDIO_SINK, sl_x - 6.0, ly - 12.0, sl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_slider(ui->d.r, cr, sl_x, ly, sl_w, (double)out_vol / 150.0, false,
                       is_hov(ui, HIT_SLIDER_AUDIO_SINK, 0, 0) || ui->drag_slider == HIT_SLIDER_AUDIO_SINK);
        char vs[16];
        snprintf(vs, sizeof(vs), "%d%%", out_vol);
        cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, out_mute ? t->muted : t->fg, ALIGN_RIGHT, vs);

        ly += 36.0;
        for (int i = 0; i < as->n_sinks && i < 6; i++) {
            const AudioDev *d = &as->sinks[i];
            double row_x = lx - 10.0, row_w = (lrx - lx) + 20.0;
            hit_add(ui, HIT_AUDIO_SINK_ROW, row_x, ly - 16.0, row_w, 32.0, i, 0, CURSOR_POINTER);
            bool hov = is_hov(ui, HIT_AUDIO_SINK_ROW, i, 0);
            if (d->is_active) cr_fill_rounded(cr, row_x, ly - 16.0, row_w, 32.0, t->inner_radius, t->surface);
            else if (hov) cr_fill_rounded(cr, row_x, ly - 16.0, row_w, 32.0, t->inner_radius, cr_hex(0x0f0f13));
            if (d->is_active) cr_dot(cr, lx + 2.0, ly, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, lx + 16.0, ly, (lrx - lx) - 42.0, 12.0, d->is_active,
                             d->is_active ? t->fg_bright : (hov ? t->fg_bright : t->fg), ALIGN_LEFT, d->label);
            if (d->is_saved_default) {
                cr_draw_glyph(cr, GLYPH_PIN, lrx - 6.0, ly, 11.0, t->fg_bright);
            } else if (hov) {
                cr_draw_glyph(cr, GLYPH_PIN, lrx - 6.0, ly, 11.0, t->dim);
            }
            ly += 36.0;
        }

        if (as->n_cards > 0) {
            ly += 10.0;
            cr_hline(cr, mx, mid_x, ly, t->border);
            ly += 26.0;
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Hardware Profiles");
            ly += 40.0;
            for (int c = 0; c < as->n_cards && c < 4 && ly < H - 16.0; c++) {
                cr_draw_text_mid(ui->d.r, cr, lx, ly, (lrx - lx) - 180.0, 12.0, false, t->fg, ALIGN_LEFT, as->cards[c].label);
                draw_picker_trigger_arg(ui, cr, lrx, ly, as->cards[c].active_prof_label,
                                        HIT_PICK_AUDIO_CARD_PROF, PICK_AUDIO_CARD_PROF, c);
                ly += 42.0;
            }
        }

        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Input");

        ry += 38.0;
        int in_vol = (as->cur_src_idx >= 0 && as->cur_src_idx < as->n_sources) ? as->sources[as->cur_src_idx].vol_pct : 0;
        bool in_mute = (as->cur_src_idx >= 0 && as->cur_src_idx < as->n_sources) ? as->sources[as->cur_src_idx].muted : false;
        hit_add(ui, HIT_AUDIO_SRC_MUTE, rx - 4.0, ry - 12.0, 24.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_glyph(cr, in_mute ? GLYPH_MUTE : GLYPH_SOUND, rx + 7.0, ry, 12.5,
                      in_mute ? t->muted : (is_hov(ui, HIT_AUDIO_SRC_MUTE, 0, 0) ? t->fg_bright : t->fg));
        double isl_x = rx + 26.0, isl_w = (rrx - rx) - 74.0;
        hit_add(ui, HIT_SLIDER_AUDIO_SRC, isl_x - 6.0, ry - 12.0, isl_w + 12.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_slider(ui->d.r, cr, isl_x, ry, isl_w, (double)in_vol / 100.0, false,
                       is_hov(ui, HIT_SLIDER_AUDIO_SRC, 0, 0) || ui->drag_slider == HIT_SLIDER_AUDIO_SRC);
        snprintf(vs, sizeof(vs), "%d%%", in_vol);
        cr_draw_text_mid(ui->d.r, cr, rrx, ry, 0, 12.0, false, in_mute ? t->muted : t->fg, ALIGN_RIGHT, vs);

        ry += 36.0;
        for (int i = 0; i < as->n_sources && i < 8; i++) {
            const AudioDev *d = &as->sources[i];
            double row_x = rx - 10.0, row_w = (rrx - rx) + 20.0;
            hit_add(ui, HIT_AUDIO_SRC_ROW, row_x, ry - 16.0, row_w, 32.0, i, 0, CURSOR_POINTER);
            bool hov = is_hov(ui, HIT_AUDIO_SRC_ROW, i, 0);
            if (d->is_active) cr_fill_rounded(cr, row_x, ry - 16.0, row_w, 32.0, t->inner_radius, t->surface);
            else if (hov) cr_fill_rounded(cr, row_x, ry - 16.0, row_w, 32.0, t->inner_radius, cr_hex(0x0f0f13));
            if (d->is_active) cr_dot(cr, rx + 2.0, ry, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, rx + 16.0, ry, (rrx - rx) - 42.0, 12.0, d->is_active,
                             d->is_active ? t->fg_bright : (hov ? t->fg_bright : t->fg), ALIGN_LEFT, d->label);
            if (d->is_saved_default) {
                cr_draw_glyph(cr, GLYPH_PIN, rrx - 6.0, ry, 11.0, t->fg_bright);
            } else if (hov) {
                cr_draw_glyph(cr, GLYPH_PIN, rrx - 6.0, ry, 11.0, t->dim);
            }
            ry += 36.0;
        }
    } else if (ui->subtab == 1) {
        if (!as) return;
        double mid_x = mx + floor(mw * 0.58);
        cr_vline(cr, mid_x, top_y, H, t->border);

        double lx = mx + pad, lrx = mid_x - pad;
        double ly = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Active Streams");
        ly += 40.0;
        if (as->n_streams == 0) {
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "No applications playing audio");
        } else {
            for (int i = 0; i < as->n_streams && ly < H - 44.0; i++) {
                const AudioAppStream *st = &as->streams[i];
                const char *route_lbl = "Default";
                if (st->pinned) {
                    for (int k = 0; k < as->n_sinks; k++) {
                        if (as->sinks[k].idx == st->sink_idx) { route_lbl = as->sinks[k].label; break; }
                    }
                }
                cr_draw_text_mid(ui->d.r, cr, lx, ly, (lrx - lx) - 180.0, 12.0, true, t->fg_bright, ALIGN_LEFT, st->app_name);
                draw_picker_trigger_arg(ui, cr, lrx, ly, route_lbl,
                                        HIT_PICK_AUDIO_STREAM_ROUTE, PICK_AUDIO_STREAM_ROUTE, i);

                ly += 28.0;
                double sl_x = lx, sl_w = (lrx - lx) - 52.0;
                hit_add(ui, HIT_SLIDER_AUDIO_STREAM, sl_x - 6.0, ly - 12.0, sl_w + 12.0, 24.0, i, 0, CURSOR_POINTER);
                cr_draw_slider(ui->d.r, cr, sl_x, ly, sl_w, (double)st->vol_pct / 150.0, false,
                               is_hov(ui, HIT_SLIDER_AUDIO_STREAM, i, 0) ||
                               (ui->drag_slider == HIT_SLIDER_AUDIO_STREAM && ui->drag_slider_arg == i));
                char vs[16];
                snprintf(vs, sizeof(vs), "%d%%", st->vol_pct);
                cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 11.5, false, t->fg, ALIGN_RIGHT, vs);
                ly += 34.0;
                if (i + 1 < as->n_streams) cr_hline(cr, lx, lrx, ly - 16.0, t->border);
            }
        }

        double rx = mid_x + pad, rrx = ui->lw - pad;
        double ry = top_y + 28.0;
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Saved Routes");
        ry += 40.0;
        if (as->n_saved_routes == 0) {
            cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->muted, ALIGN_LEFT, "No saved routes");
        } else {
            for (int i = 0; i < as->n_saved_routes && ry < H - 30.0; i++) {
                const SavedAppRoute *sr_r = &as->saved_routes[i];
                cr_draw_text_mid(ui->d.r, cr, rx, ry - 4.0, (rrx - rx) - 32.0, 12.0, true, t->fg_bright, ALIGN_LEFT, sr_r->app_key);
                cr_draw_text_mid(ui->d.r, cr, rx, ry + 13.0, (rrx - rx) - 32.0, 10.5, false, t->muted, ALIGN_LEFT, sr_r->sink_label);
                hit_add(ui, HIT_AUDIO_SAVED_ROUTE_DEL, rrx - 20.0, ry - 10.0, 22.0, 22.0, i, 0, CURSOR_POINTER);
                bool hd = is_hov(ui, HIT_AUDIO_SAVED_ROUTE_DEL, i, 0);
                cr_draw_glyph(cr, GLYPH_CLOSE, rrx - 8.0, ry + 1.0, 8.5, hd ? t->danger : t->muted);
                ry += 46.0;
            }
        }
    } else {
        /* Tab 2: Native Interactive 20-Band Parametric Equalizer (libpipewire-0.3) */
        EqCtrl *ec = ui->d.eq;
        if (!ec) return;
        if (!eq_ctrl_is_ready(ec)) eq_ctrl_ensure_ready(ec);

        int nprof = eq_ctrl_prof_count(ec);
        int cur_idx = eq_ctrl_cur_idx(ec);
        EqProfView cur_v;
        bool has_cur = eq_ctrl_get_view(ec, cur_idx, &cur_v);

        /* Top strip right: labeled master Equalizer switch */
        cr_draw_text_mid(ui->d.r, cr, ui->lw - pad - 42.0, sy, 0, 11.5, false, t->muted, ALIGN_RIGHT, "Equalizer");
        hit_add(ui, HIT_SW_EQ_ENABLE, ui->lw - pad - 32.0, sy - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
        cr_draw_switch(ui->d.r, cr, ui->lw - pad - 30.0, sy, has_cur && !cur_v.bypassed, is_hov(ui, HIT_SW_EQ_ENABLE, 0, 0));

        double side_w = 224.0;
        double mid_x = mx + side_w;
        cr_vline(cr, mid_x, top_y, H, t->border);

        /* Left Profile Column */
        double lx = mx + 20.0, lrx = mid_x - 20.0;
        double ly = top_y + 26.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Profiles");
        if (eq_ctrl_addable_sink_count(ec) > 0) {
            draw_picker_trigger(ui, cr, lrx, ly, "+ Add", HIT_PICK_EQ_ADD_PROF, PICK_EQ_ADD_PROF);
        }

        ly += 38.0;
        for (int i = 0; i < nprof; i++) {
            EqProfView pv;
            if (!eq_ctrl_get_view(ec, i, &pv)) continue;
            bool sel = (i == cur_idx);
            double row_x = lx - 8.0, row_w = (lrx - lx) + 16.0;
            hit_add(ui, HIT_EQ_PROF_ROW, row_x, ly - 16.0, row_w, 34.0, i, 0, CURSOR_POINTER);
            bool hov = is_hov(ui, HIT_EQ_PROF_ROW, i, 0);
            if (sel) cr_fill_rounded(cr, row_x, ly - 16.0, row_w, 34.0, t->inner_radius, t->surface);
            else if (hov) cr_fill_rounded(cr, row_x, ly - 16.0, row_w, 34.0, t->inner_radius, cr_hex(0x0f0f13));
            if (pv.is_active_sink && !pv.bypassed) cr_dot(cr, lx + 2.0, ly, 2.8, t->fg_bright);
            cr_draw_text_mid(ui->d.r, cr, lx + 14.0, ly, (lrx - lx) - 58.0, 12.0, sel,
                             sel ? t->fg_bright : (hov ? t->fg_bright : t->fg), ALIGN_LEFT, pv.label);
            char badge[24];
            if (pv.bypassed) snprintf(badge, sizeof(badge), "Off");
            else snprintf(badge, sizeof(badge), "%+.1f", pv.preamp_db);
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 10.5, false, pv.bypassed ? t->dim : t->muted, ALIGN_RIGHT, badge);
            ly += 38.0;
        }

        /* Right Main EQ Studio Plane */
        double rx = mid_x + 22.0, rrx = ui->lw - 22.0;
        double ry = top_y + 26.0;
        double rw = rrx - rx;

        if (!has_cur) {
            cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->muted, ALIGN_LEFT, "No EQ profile available");
            return;
        }

        /* Profile title + live status tag */
        cr_draw_text_mid(ui->d.r, cr, rx, ry, 240.0, 13.0, true, t->fg_bright, ALIGN_LEFT, cur_v.label);
        double title_w = fmin(240.0, cr_text_width(ui->d.r, cr, 13.0, true, cur_v.label));
        const char *st_lbl = eq_ctrl_is_ab(ec) ? "A/B Flat"
                           : (cur_v.bypassed ? "Bypassed" : (cur_v.is_active_sink ? "Active" : "Standby"));
        Color st_c = eq_ctrl_is_ab(ec) ? t->warn : ((cur_v.is_active_sink && !cur_v.bypassed) ? t->accent : t->muted);
        cr_draw_text_mid(ui->d.r, cr, rx + title_w + 12.0, ry, 0, 11.0, false, st_c, ALIGN_LEFT, st_lbl);

        /* Right interactive toolbar: Presets ▾ | A/B | Auto | Flat | Undo */
        double tx = rrx;
        draw_eq_tool_btn(ui, cr, tx, ry, "Undo", HIT_EQ_UNDO, false, eq_ctrl_can_undo(ec), &tx);
        tx -= 4.0;
        draw_eq_tool_btn(ui, cr, tx, ry, "Flat", HIT_EQ_FLAT, false, true, &tx);
        tx -= 4.0;
        draw_eq_tool_btn(ui, cr, tx, ry, "Auto", HIT_EQ_AUTO_PRE, false, true, &tx);
        tx -= 4.0;
        draw_eq_tool_btn(ui, cr, tx, ry, "A/B", HIT_EQ_AB, eq_ctrl_is_ab(ec), true, &tx);
        tx -= 8.0;
        draw_picker_trigger(ui, cr, tx, ry, "Presets", HIT_PICK_EQ_PRESET, PICK_EQ_PRESET);

        /* Upper Response Graph (198 px) */
        double graph_y = ry + 22.0;
        double graph_h = 198.0;
        draw_eq_response_graph(ui, cr, &cur_v, cur_idx, rx, graph_y, rw, graph_h);

        /* Lower Interactive 20-Band + Preamp Vertical Faders */
        double div_y = graph_y + graph_h + 14.0;
        cr_hline(cr, mid_x, ui->lw, div_y, t->border);

        double fad_top = div_y + 14.0;
        double fad_bot = H - 16.0;
        double track_h = fmax(120.0, (fad_bot - fad_top) - 38.0);
        bool live_on = !cur_v.bypassed;

        /* Preamp column (leftmost 48 px) + divider */
        double pre_w = 48.0;
        draw_eq_fader(ui, cr, HIT_EQ_PREAMP, 0, rx, pre_w, fad_top, track_h,
                      cur_v.preamp_db, -18.0, 18.0, "Pre", live_on);

        double band_div_x = rx + pre_w + 8.0;
        cr_vline(cr, band_div_x, fad_top + 6.0, fad_bot - 6.0, t->border);

        double bands_x = band_div_x + 8.0;
        double bands_w = rrx - bands_x;
        double col_w = bands_w / (double)WLSET_EQ_BANDS;

        for (int b = 0; b < WLSET_EQ_BANDS; b++) {
            char flbl[16];
            fmt_eq_freq(cur_v.freqs[b], flbl, sizeof(flbl));
            draw_eq_fader(ui, cr, HIT_EQ_FADER, b, bands_x + b * col_w, col_w, fad_top, track_h,
                          cur_v.gains[b], -15.0, 15.0, flbl, live_on);
        }
    }
}

/* ---------- PAGE 11: PHONE LINK ---------- */

void draw_page_phone(UiState *ui, cairo_t *cr) {
    Theme *t = &ui->d.r->theme;
    PhoneState *ps = ui->d.phone;
    double mx = SIDEBAR_W, my = TOPBAR_H, mw = ui->lw - SIDEBAR_W, H = ui->lh;
    double pad = 28.0;

    double strip_h = 44.0;
    cr_hline(cr, mx, ui->lw, my + strip_h, t->border);
    double sy = my + strip_h * 0.5;
    if (!ps) return;

    char hdr_s[96];
    if (!ps->daemon_ok) snprintf(hdr_s, sizeof(hdr_s), "Daemon offline");
    else if (ps->connected) snprintf(hdr_s, sizeof(hdr_s), "Connected · %s", ps->peer_name[0] ? ps->peer_name : "Phone");
    else if (ps->pairing) snprintf(hdr_s, sizeof(hdr_s), "Pairing mode active (%ds)", ps->pair_ttl);
    else snprintf(hdr_s, sizeof(hdr_s), "Waiting for device");
    if (ps->connected) cr_dot(cr, mx + pad + 3.0, sy, 2.8, t->fg_bright);
    cr_draw_text_mid(ui->d.r, cr, mx + pad + (ps->connected ? 15.0 : 0.0), sy, 0, 12.0, ps->connected,
                     ps->connected ? t->fg_bright : t->muted, ALIGN_LEFT, hdr_s);

    draw_link(ui, cr, ui->lw - pad, sy, "Phone Shortcuts →", HIT_JUMP_PAGE, PAGE_SHORTCUTS, 1);

    double top_y = my + strip_h;
    double mid_x = mx + floor(mw * 0.48);
    cr_vline(cr, mid_x, top_y, H, t->border);

    double lx = mx + pad, lrx = mid_x - pad;
    double ly = top_y + 28.0;
    cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Device");

    ly += 40.0;
    if (ps->connected) {
        char bat_s[32] = "—", rtt_s[32] = "—";
        if (ps->battery >= 0) snprintf(bat_s, sizeof(bat_s), "%d%%%s", ps->battery, ps->charging ? " · Charging" : "");
        if (ps->rtt_ms >= 0) snprintf(rtt_s, sizeof(rtt_s), "%d ms", ps->rtt_ms);
        const struct { const char *k; const char *v; } rows[] = {
            { "Name",      ps->peer_name[0] ? ps->peer_name : "Android" },
            { "Transport", ps->transport[0] ? ps->transport : "LAN" },
            { "Battery",   bat_s },
            { "Latency",   rtt_s },
        };
        for (int i = 0; i < 4; i++) {
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 92.0, 12.0, false, t->muted, ALIGN_LEFT, rows[i].k);
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, rows[i].v);
            ly += 38.0;
        }
    } else {
        char paired_s[32];
        snprintf(paired_s, sizeof(paired_s), "%d device%s", ps->paired_count, ps->paired_count == 1 ? "" : "s");
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 92.0, 12.0, false, t->muted, ALIGN_LEFT, "Paired");
        cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, paired_s);
        ly += 38.0;
    }

    if (ps->pairing && ps->pair_pin[0]) {
        ly += 8.0;
        cr_hline(cr, mx, mid_x, ly, t->border);
        ly += 26.0;
        cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "Pairing PIN");
        cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 18.0, true, t->fg_bright, ALIGN_RIGHT, ps->pair_pin);
        ly += 36.0;
        if (ps->pair_host[0] && ps->pair_port > 0) {
            char addr_s[96];
            snprintf(addr_s, sizeof(addr_s), "%s:%d", ps->pair_host, ps->pair_port);
            cr_draw_text_mid(ui->d.r, cr, lx, ly, 0, 12.0, false, t->muted, ALIGN_LEFT, "Address");
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 12.0, false, t->fg, ALIGN_RIGHT, addr_s);
            ly += 34.0;
        }
    }

    ly += 8.0;
    cr_hline(cr, mx, mid_x, ly, t->border);
    ly += 28.0;
    const char *plbl = ps->pairing ? "Stop Pairing" : "Pair Phone";
    double pbw = cr_text_width(ui->d.r, cr, 12.0, true, plbl) + 24.0;
    hit_add(ui, HIT_PHONE_PAIR, lx, ly - 13.0, pbw, 26.0, 0, 0, CURSOR_POINTER);
    bool hp = is_hov(ui, HIT_PHONE_PAIR, 0, 0);
    cr_fill_rounded(cr, lx, ly - 13.0, pbw, 26.0, t->inner_radius, hp ? t->surface_hover : t->surface);
    cr_stroke_rounded(cr, lx, ly - 13.0, pbw, 26.0, t->inner_radius, 1.0, hp ? t->border_strong : t->border);
    cr_draw_text_mid(ui->d.r, cr, lx, ly, pbw, 12.0, false, hp ? t->fg_bright : t->fg, ALIGN_CENTER, plbl);

    if (ps->connected) {
        double dx = lx + pbw + 10.0, dw = 92.0;
        hit_add(ui, HIT_PHONE_DISCONNECT, dx, ly - 13.0, dw, 26.0, 0, 0, CURSOR_POINTER);
        bool hd = is_hov(ui, HIT_PHONE_DISCONNECT, 0, 0);
        if (hd) cr_fill_rounded(cr, dx, ly - 13.0, dw, 26.0, t->inner_radius, t->surface);
        cr_draw_text_mid(ui->d.r, cr, dx, ly, dw, 12.0, false, hd ? t->fg_bright : t->muted_hi, ALIGN_CENTER, "Disconnect");
    }
    if (ps->paired_count > 0) {
        const char *ul = ui->phone_unpair_confirm ? "Confirm Unpair" : "Unpair";
        double uw = cr_text_width(ui->d.r, cr, 11.5, ui->phone_unpair_confirm, ul) + 16.0;
        hit_add(ui, HIT_PHONE_UNPAIR, lrx - uw, ly - 12.0, uw, 24.0, 0, 0, CURSOR_POINTER);
        bool hu = is_hov(ui, HIT_PHONE_UNPAIR, 0, 0);
        if (ui->phone_unpair_confirm) {
            cr_fill_rounded(cr, lrx - uw, ly - 11.0, uw, 22.0, 4.0, t->surface_hover);
            cr_draw_text_mid(ui->d.r, cr, lrx - uw, ly, uw, 11.0, true, t->danger, ALIGN_CENTER, ul);
        } else {
            cr_draw_text_mid(ui->d.r, cr, lrx, ly, 0, 11.5, false, hu ? t->danger : t->muted, ALIGN_RIGHT, ul);
        }
    }

    double rx = mid_x + pad, rrx = ui->lw - pad;
    double ry = top_y + 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Audio & Mic");

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "AudioRelay Sink");
    hit_add(ui, HIT_SW_PHONE_RELAY, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, ps->relay, is_hov(ui, HIT_SW_PHONE_RELAY, 0, 0));

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Virtual Microphone");
    hit_add(ui, HIT_SW_PHONE_MIC, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, ps->mic, is_hov(ui, HIT_SW_PHONE_MIC, 0, 0));

    ry += 32.0;
    cr_hline(cr, mid_x, ui->lw, ry, t->border);
    ry += 28.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 13.0, true, t->fg_bright, ALIGN_LEFT, "Phone Camera");
    hit_add(ui, HIT_SW_PHONE_CAM, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, ps->cam, is_hov(ui, HIT_SW_PHONE_CAM, 0, 0));

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Resolution");
    const char *res_l[] = { "720p", "1080p" };
    draw_inline_opts(ui, cr, rrx, ry, res_l, 2, ps->cam_h >= 1080 ? 1 : 0, HIT_OPT_PHONE_RES, 0);

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Frame Rate");
    const char *fps_l[] = { "30 fps", "60 fps" };
    draw_inline_opts(ui, cr, rrx, ry, fps_l, 2, ps->cam_fps >= 60 ? 1 : 0, HIT_OPT_PHONE_FPS, 0);

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Lens");
    const char *lens_l[] = { "Back", "Front" };
    draw_inline_opts(ui, cr, rrx, ry, lens_l, 2, ps->cam_lens ? 1 : 0, HIT_OPT_PHONE_LENS, 0);

    ry += 42.0;
    cr_draw_text_mid(ui->d.r, cr, rx, ry, 0, 12.0, false, t->fg, ALIGN_LEFT, "Torch");
    hit_add(ui, HIT_SW_PHONE_TORCH, rrx - 32.0, ry - 12.0, 34.0, 24.0, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->d.r, cr, rrx - 30.0, ry, ps->cam_torch, is_hov(ui, HIT_SW_PHONE_TORCH, 0, 0));
}
