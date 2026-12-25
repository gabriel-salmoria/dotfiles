/*
 * syspick — Pure-Wayland System, Power Profile & Brightness popovers built on wl_card.h
 *
 * Modes:
 *   syspick              — System power menu (Lock / Suspend / Displays / Logout / Reboot / Shutdown)
 *   syspick --power      — Battery telemetry + AMD P-State EPP profile selector
 *   syspick --brightness — Display brightness slider
 *   --center             — Force centered modal anchor (for keyboard/fuzzel invocation)
 *
 * Zero footers, pure sysfs reads (0 popen on startup), quiet #1c1c22 hover/selection, 0 MB idle.
 */

#include "wl_card.h"
#include <dirent.h>
#include <sys/wait.h>

#define PAD_X   14.0
#define PAD_TOP 12.0
#define PAD_BOT 12.0
#define HDR_H   24.0
#define ROW_H   32.0

typedef enum {
    MODE_SYSTEM = 0,
    MODE_POWER,
    MODE_BRIGHTNESS,
} SysMode;

typedef struct {
    const char *icon;
    const char *label;
    const char *arg;
    bool sep_before;
} SysItem;

static const SysItem SYS_ITEMS[] = {
    { "󰌾", "Lock",     "lock",     false },
    { "󰤄", "Suspend",  "suspend",  false },
    { "󰍹", "Displays", "displays", false },
    { "󰍃", "Logout",   "logout",   true  },
    { "󰜉", "Reboot",   "reboot",   false },
    { "󰐥", "Shutdown", "shutdown", false },
};
#define NSYS_ITEMS 6

static const SysItem PWR_ITEMS[] = {
    { "󰓦", "Auto",        "auto",                false },
    { "󰾆", "Saver",       "power",               false },
    { "󰾅", "Balanced",    "balance_performance", false },
    { "󰓅", "Performance", "performance",         false },
};
#define NPWR_ITEMS 4

typedef struct {
    SysMode mode;
    bool center;

    /* Power telemetry (sysfs) */
    char bat_meta[48];
    char cur_epp[32];
    bool gamemode_locked;

    /* Brightness (sysfs) */
    double bright; /* 0.01 .. 1.0 */
    double sl_x, sl_y, sl_w, sl_h;
    bool hov_sl;
    bool dragging;
    double last_cmd_ms;

    /* List interaction */
    double row_y[8];
    int hov_idx;
    int kb_idx;
} SysState;

static void launch_detached(char *const argv[]) {
    pid_t p1 = fork();
    if (p1 == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) { execvp(argv[0], argv); _exit(127); }
        _exit(0);
    } else if (p1 > 0) {
        waitpid(p1, NULL, WNOHANG);
    }
}

static void run_bg(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execvp(argv[0], argv);
        _exit(127);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

static bool read_line_file(const char *path, char *buf, size_t sz) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = (fgets(buf, (int)sz, f) != NULL);
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = '\0';
    return ok;
}

static void read_power_state(SysState *s) {
    char gov[32] = {0}, epp[32] = {0}, ac_s[8] = {0};
    read_line_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", gov, sizeof(gov));
    read_line_file("/sys/devices/system/cpu/cpufreq/policy0/energy_performance_preference", epp, sizeof(epp));
    read_line_file("/sys/class/power_supply/ACAD/online", ac_s, sizeof(ac_s));
    s->gamemode_locked = (strcmp(gov, "performance") == 0);
    snprintf(s->cur_epp, sizeof(s->cur_epp), "%s", epp[0] ? epp : "balance_performance");

    int cap = -1;
    double watts = -1.0;
    DIR *d = opendir("/sys/class/power_supply");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, "BAT", 3) != 0) continue;
            char p[PATH_MAX], v[32];
            snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", e->d_name);
            if (read_line_file(p, v, sizeof(v))) cap = atoi(v);
            snprintf(p, sizeof(p), "/sys/class/power_supply/%s/power_now", e->d_name);
            if (read_line_file(p, v, sizeof(v))) {
                long uw = atol(v);
                if (uw > 0) watts = (double)uw / 1e6;
            } else {
                char c_s[32], u_s[32];
                snprintf(p, sizeof(p), "/sys/class/power_supply/%s/current_now", e->d_name);
                bool hc = read_line_file(p, c_s, sizeof(c_s));
                snprintf(p, sizeof(p), "/sys/class/power_supply/%s/voltage_now", e->d_name);
                bool hu = read_line_file(p, u_s, sizeof(u_s));
                if (hc && hu) {
                    double w = ((double)atol(c_s) / 1e6) * ((double)atol(u_s) / 1e6);
                    if (w > 0.1) watts = w;
                }
            }
            break;
        }
        closedir(d);
    }

    bool on_ac = (ac_s[0] == '1');
    if (cap >= 0 && watts > 0.2) {
        snprintf(s->bat_meta, sizeof(s->bat_meta), "%d%% · %.1fW", cap, watts);
    } else if (cap >= 0) {
        snprintf(s->bat_meta, sizeof(s->bat_meta), "%d%% · %s", cap, on_ac ? "AC" : "Bat");
    } else {
        snprintf(s->bat_meta, sizeof(s->bat_meta), "%s", on_ac ? "AC" : "Battery");
    }
}

static void read_brightness_state(SysState *s) {
    s->bright = 0.7;
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[PATH_MAX], vb[32], vm[32];
        snprintf(p, sizeof(p), "/sys/class/backlight/%s/brightness", e->d_name);
        bool hb = read_line_file(p, vb, sizeof(vb));
        snprintf(p, sizeof(p), "/sys/class/backlight/%s/max_brightness", e->d_name);
        bool hm = read_line_file(p, vm, sizeof(vm));
        if (hb && hm && atol(vm) > 0) {
            s->bright = (double)atol(vb) / (double)atol(vm);
            if (s->bright < 0.01) s->bright = 0.01;
            if (s->bright > 1.0) s->bright = 1.0;
            break;
        }
    }
    closedir(d);
}

static void apply_brightness(SysState *s, double f, bool force) {
    if (f < 0.01) f = 0.01;
    if (f > 1.0) f = 1.0;
    s->bright = f;
    double now = wl_now_ms();
    if (!force && now - s->last_cmd_ms < 25.0) return;
    s->last_cmd_ms = now;
    char pct[16];
    snprintf(pct, sizeof(pct), "%d%%", (int)llround(f * 100.0));
    char *argv[] = { "brightnessctl", "set", pct, NULL };
    run_bg(argv);
}

static bool is_power_item_active(const SysState *s, int idx) {
    if (idx == 0) return false; /* Auto is an action, active state highlights current EPP */
    if (s->gamemode_locked) return (idx == 3);
    if (idx == 1) return (strcmp(s->cur_epp, "power") == 0 || strcmp(s->cur_epp, "balance_power") == 0);
    if (idx == 2) return (strcmp(s->cur_epp, "balance_performance") == 0 || strcmp(s->cur_epp, "default") == 0);
    if (idx == 3) return (strcmp(s->cur_epp, "performance") == 0);
    return false;
}

static void activate_item(WlCard *card, SysState *s, int idx) {
    if (s->mode == MODE_SYSTEM) {
        if (idx < 0 || idx >= NSYS_ITEMS) return;
        const char *a = SYS_ITEMS[idx].arg;
        if (strcmp(a, "lock") == 0)          { char *av[] = { "swaylock", NULL }; launch_detached(av); }
        else if (strcmp(a, "suspend") == 0)  { char *av[] = { "systemctl", "suspend", NULL }; launch_detached(av); }
        else if (strcmp(a, "displays") == 0) { char *av[] = { "wdisplays", NULL }; launch_detached(av); }
        else if (strcmp(a, "logout") == 0)   { char *av[] = { "pkill", "-x", "mango", NULL }; launch_detached(av); }
        else if (strcmp(a, "reboot") == 0)   { char *av[] = { "systemctl", "reboot", NULL }; launch_detached(av); }
        else if (strcmp(a, "shutdown") == 0) { char *av[] = { "systemctl", "poweroff", NULL }; launch_detached(av); }
        wl_card_quit(card);
    } else if (s->mode == MODE_POWER) {
        if (idx < 0 || idx >= NPWR_ITEMS) return;
        if (s->gamemode_locked) {
            char *av[] = { "notify-send", "-t", "1500", "Power", "Performance locked by GameMode", NULL };
            run_bg(av);
            wl_card_quit(card);
            return;
        }
        char *av[] = { "/usr/local/bin/power-epp-sync", (char *)PWR_ITEMS[idx].arg, NULL };
        run_bg(av);
        wl_card_quit(card);
    }
}

static void sync_size(WlCard *card, SysState *s) {
    card->anchor = s->center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    if (s->mode == MODE_SYSTEM) {
        double h = PAD_TOP + NSYS_ITEMS * (ROW_H + 2.0) + 12.0 + PAD_BOT;
        wl_card_set_size(card, 196.0, h);
    } else if (s->mode == MODE_POWER) {
        double h = PAD_TOP + HDR_H + 6.0 + NPWR_ITEMS * (ROW_H + 2.0) + PAD_BOT;
        wl_card_set_size(card, 260.0, h);
    } else {
        double h = PAD_TOP + HDR_H + 6.0 + 26.0 + PAD_BOT;
        wl_card_set_size(card, 264.0, h);
    }
}

static void cb_before_loop(WlCard *card, void *ud) {
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_POWER) read_power_state(s);
    else if (s->mode == MODE_BRIGHTNESS) read_brightness_state(s);
    sync_size(card, s);
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    SysState *s = (SysState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double y = PAD_TOP;

    if (s->mode == MODE_SYSTEM) {
        for (int i = 0; i < NSYS_ITEMS; i++) {
            if (SYS_ITEMS[i].sep_before) {
                y += 4.0;
                wl_draw_divider(card, cr, x, y, w);
                y += 8.0;
            }
            s->row_y[i] = y;
            bool hot = (s->hov_idx == i || s->kb_idx == i);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;
            bool danger = (i >= 4);
            WlColor ic = (hot && danger) ? t->accent : (hot ? t->fg_bright : t->muted);
            wl_draw_icon(card, cr, SYS_ITEMS[i].icon, x + 16.0, cy, 13.0, false, ic);
            wl_draw_text(card, cr, SYS_ITEMS[i].label, x + 34.0, cy, 12.0, hot,
                         hot ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
            y += ROW_H + 2.0;
        }
    } else if (s->mode == MODE_POWER) {
        double hy = y + HDR_H * 0.5 - 1.0;
        wl_draw_text(card, cr, "Power", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        wl_draw_text(card, cr, s->gamemode_locked ? "GameMode" : s->bat_meta,
                     x + w - 2.0, hy, 11.0, s->gamemode_locked,
                     s->gamemode_locked ? t->accent : t->muted, WL_ALIGN_RIGHT);
        y += HDR_H + 6.0;

        for (int i = 0; i < NPWR_ITEMS; i++) {
            s->row_y[i] = y;
            bool active = is_power_item_active(s, i);
            bool hot = (s->hov_idx == i || s->kb_idx == i);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;
            wl_draw_status_dot(card, cr, x + 11.0, cy, active);
            WlColor ic = (active && i == 3) ? t->accent : ((active || hot) ? t->fg_bright : t->muted);
            wl_draw_icon(card, cr, PWR_ITEMS[i].icon, x + 28.0, cy, 13.0, false, ic);
            wl_draw_text(card, cr, PWR_ITEMS[i].label, x + 44.0, cy, 12.0, active,
                         (active || hot) ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
            y += ROW_H + 2.0;
        }
    } else {
        double hy = y + HDR_H * 0.5 - 1.0;
        wl_draw_text(card, cr, "Brightness", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->bright * 100.0));
        wl_draw_text(card, cr, pct, x + w - 2.0, hy, 12.0, true, t->fg, WL_ALIGN_RIGHT);
        y += HDR_H + 6.0;

        const char *ic = s->bright > 0.66 ? "󰃠" : (s->bright > 0.33 ? "󰃟" : "󰃞");
        wl_draw_icon(card, cr, ic, x + 10.0, y + 12.0, 13.5, false, t->fg_bright);
        s->sl_x = x + 26.0; s->sl_y = y; s->sl_w = w - 26.0; s->sl_h = 24.0;
        wl_draw_slider(card, cr, s->sl_x, s->sl_y, s->sl_w, s->sl_h,
                       s->bright, false, s->hov_sl || s->dragging);
    }
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_BRIGHTNESS) {
        if (s->dragging) {
            apply_brightness(s, wl_slider_frac_from_x(cx, s->sl_x, s->sl_w), false);
            wl_card_redraw(card);
            return true;
        }
        bool oh = s->hov_sl;
        s->hov_sl = (cx >= s->sl_x - 4 && cx <= s->sl_x + s->sl_w + 4 &&
                     cy >= s->sl_y && cy <= s->sl_y + s->sl_h);
        if (oh != s->hov_sl) wl_card_redraw(card);
        return s->hov_sl;
    }

    int n = (s->mode == MODE_SYSTEM) ? NSYS_ITEMS : NPWR_ITEMS;
    int oh = s->hov_idx;
    s->hov_idx = -1;
    if (cx >= PAD_X && cx <= card->card_w - PAD_X) {
        for (int i = 0; i < n; i++) {
            if (cy >= s->row_y[i] && cy <= s->row_y[i] + ROW_H) { s->hov_idx = i; break; }
        }
    }
    if (s->hov_idx >= 0) s->kb_idx = -1;
    if (oh != s->hov_idx) wl_card_redraw(card);
    return s->hov_idx >= 0;
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cy;
    SysState *s = (SysState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->mode == MODE_BRIGHTNESS) {
        if (s->hov_sl) {
            s->dragging = true;
            apply_brightness(s, wl_slider_frac_from_x(cx, s->sl_x, s->sl_w), true);
            wl_card_redraw(card);
        }
        return;
    }
    if (s->hov_idx >= 0) activate_item(card, s, s->hov_idx);
}

static void cb_release(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cy; (void)btn;
    SysState *s = (SysState *)ud;
    if (s->dragging) {
        apply_brightness(s, wl_slider_frac_from_x(cx, s->sl_x, s->sl_w), true);
        s->dragging = false;
        wl_card_redraw(card);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_BRIGHTNESS) {
        double delta = (dy < 0) ? 0.05 : -0.05;
        apply_brightness(s, s->bright + delta, true);
        wl_card_redraw(card);
    }
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    SysState *s = (SysState *)ud;
    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) { wl_card_quit(card); return; }

    if (s->mode == MODE_BRIGHTNESS) {
        if (sym == XKB_KEY_Left || sym == XKB_KEY_minus) {
            apply_brightness(s, s->bright - 0.05, true);
            wl_card_redraw(card);
        } else if (sym == XKB_KEY_Right || sym == XKB_KEY_plus || sym == XKB_KEY_equal) {
            apply_brightness(s, s->bright + 0.05, true);
            wl_card_redraw(card);
        }
        return;
    }

    int n = (s->mode == MODE_SYSTEM) ? NSYS_ITEMS : NPWR_ITEMS;
    if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
        s->kb_idx = (s->kb_idx + 1) % n;
        s->hov_idx = -1;
        wl_card_redraw(card);
    } else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
        s->kb_idx = (s->kb_idx <= 0) ? (n - 1) : (s->kb_idx - 1);
        s->hov_idx = -1;
        wl_card_redraw(card);
    } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
        if (s->kb_idx >= 0) activate_item(card, s, s->kb_idx);
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    SysMode mode = MODE_SYSTEM;
    bool center = false, bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--power") == 0)           mode = MODE_POWER;
        else if (strcmp(argv[i], "--brightness") == 0) mode = MODE_BRIGHTNESS;
        else if (strcmp(argv[i], "--center") == 0)     center = true;
        else if (strcmp(argv[i], "--bench") == 0)      bench = true;
    }

    SysState s;
    memset(&s, 0, sizeof(s));
    s.mode = mode;
    s.center = center;
    s.hov_idx = -1;
    s.kb_idx = center ? 0 : -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "syspick";
    card.mode_tag   = (mode == MODE_POWER) ? "power" : (mode == MODE_BRIGHTNESS ? "brightness" : "system");
    card.anchor     = center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    card.top_offset = 32.0;
    card.bench_mode = bench;
    card.t_start_ms = t0;
    card.ud = &s;
    card.cb = (WlCardCallbacks){
        .on_before_loop = cb_before_loop,
        .on_draw        = cb_draw,
        .on_motion      = cb_motion,
        .on_click       = cb_click,
        .on_release     = cb_release,
        .on_scroll      = cb_scroll,
        .on_key         = cb_key,
    };
    return wl_card_run(&card);
}
