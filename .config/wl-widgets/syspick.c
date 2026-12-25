/*
 * syspick — Unified pure-Wayland OS utility modals built on wl_card.h
 *
 * Modes:
 *   syspick                                — System menu (Lock / Suspend / DND | Logout / Reboot / Shutdown)
 *   syspick --power                        — Battery telemetry + AMD P-State EPP selector
 *   syspick --brightness                   — Display popover (brightness, keep awake, auto-dim, scale & displays)
 *   syspick --displays                     — 1-click Extend / Mirror / External Only / Laptop Only + scale
 *   syspick --askpass <msg> <user> [--retry] — Native Void Rose Polkit password prompt (outputs secret to stdout)
 *   syspick --portal-picker                — Native Void Rose xdg-desktop-portal-wlr screen-share monitor chooser
 *   syspick --osd <vol|mic|bright>         — Stateless 0 MB-idle, click-through, 950ms hardware-key OSD pill
 *   --center                               — Force centered anchor (for keyboard/fuzzel invocation)
 */

#include "wl_card.h"
#include <sys/wait.h>

#define PAD_X   14.0
#define PAD_TOP 12.0
#define PAD_BOT 12.0
#define HDR_H   24.0
#define ROW_H   32.0
#define BTN_SZ  24.0

typedef enum {
    MODE_SYSTEM = 0,
    MODE_POWER,
    MODE_BRIGHTNESS,
    MODE_DISPLAYS,
    MODE_ASKPASS,
    MODE_PORTAL,
    MODE_OSD,
} SysMode;

typedef struct {
    const char *icon;
    const char *label;
    const char *arg;
    bool sep_before;
} SysItem;

static const SysItem SYS_ITEMS[] = {
    { "󰌾", "Lock",           "lock",     false },
    { "󰤄", "Suspend",        "suspend",  false },
    { "󰂛", "Do Not Disturb", "dnd",      false },
    { "󰍃", "Logout",         "logout",   true  },
    { "󰜉", "Reboot",         "reboot",   false },
    { "󰐥", "Shutdown",       "shutdown", false },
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
    char name[32];
    char desc[96];
    int w, h;
    double hz;
    double scale;
    bool enabled;
} OutInfo;

typedef struct {
    SysMode mode;
    bool center;

    /* System DND */
    bool dnd_on;

    /* Power telemetry */
    char bat_meta[48];
    char cur_epp[32];
    bool gamemode_locked;

    /* Brightness + Display controls */
    double bright;
    double sl_x, sl_y, sl_w, sl_h;
    bool hov_sl;
    bool dragging;
    double last_cmd_ms;
    double last_user_bright_ms;
    double last_sysfs_poll_ms;
    bool bright_dirty;

    bool keep_awake;
    int dim_preset;  /* 0=1m, 1=3m, 2=5m, 3=Off */
    int lock_preset; /* 0=2m, 1=5m, 2=10m, 3=Off */
    double edp_scale;
    double awake_y, sw_x, sw_y;
    double dim_y, dim_px[4], dim_pw[4];
    double lock_y, lock_px[4], lock_pw[4];
    double scale_y, scale_px[3], scale_pw[3];
    bool hov_awake;
    int hov_dim;   /* -1 or 0..3 */
    int hov_lock;  /* -1 or 0..3 */
    int hov_scale; /* -1 or 0..2 */
    int hov_ext;   /* -1 or 0..ndisp_actions-1 */

    /* Displays */
    OutInfo outs[8];
    int nouts;
    int ext_idx; /* first non-eDP output index, or -1 */
    double disp_btn_y[6];
    int ndisp_actions;
    const char *disp_icons[6];
    const char *disp_labels[6];
    int disp_codes[6]; /* 1=extend, 2=mirror, 3=ext_only, 4=laptop_only, 10=scale_edp */

    /* Askpass (Polkit) */
    char ask_msg[256];
    char ask_user[64];
    bool ask_retry;
    bool ask_show;
    char pass_buf[256];
    size_t pass_len;
    bool pass_accepted;
    double eye_x, eye_y;
    bool hov_eye;

    /* Portal monitor picker */
    char portal_items[8][64];
    char portal_sub[8][64];
    int nportal;
    int portal_chosen;

    /* Stateless OSD */
    char osd_kind[16];
    char osd_icon[8];
    char osd_text[24];
    double osd_frac;
    bool osd_muted;
    double osd_deadline_ms;

    /* List interaction */
    double row_y[10];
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
    bool ok = false;
    for (int tries = 0; tries < 4; tries++) {
        clearerr(f);
        if (fgets(buf, (int)sz, f) != NULL) { ok = true; break; }
        if (errno != EINTR) break;
    }
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = '\0';
    return ok;
}

static bool read_mako_dnd(void) {
    FILE *fp = popen("makoctl mode 2>/dev/null", "r");
    if (!fp) return false;
    char line[128];
    bool dnd = false;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "do-not-disturb")) { dnd = true; break; }
    }
    pclose(fp);
    return dnd;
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
    if (cap >= 0 && watts > 0.2) snprintf(s->bat_meta, sizeof(s->bat_meta), "%d%% · %.1fW", cap, watts);
    else if (cap >= 0) snprintf(s->bat_meta, sizeof(s->bat_meta), "%d%% · %s", cap, on_ac ? "AC" : "Bat");
    else snprintf(s->bat_meta, sizeof(s->bat_meta), "%s", on_ac ? "AC" : "Battery");
}

static bool swayidle_running(void) {
    DIR *d = opendir("/proc");
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while ((e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char p[64], comm[32] = {0};
        snprintf(p, sizeof(p), "/proc/%.20s/comm", e->d_name);
        if (read_line_file(p, comm, sizeof(comm)) && strcmp(comm, "swayidle") == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void swayidle_conf_path(char *out, size_t sz) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(out, sz, "%s/swayidle/config", xdg);
    else snprintf(out, sz, "%s/.config/swayidle/config", home ? home : "/home/gabs");
}

static void read_swayidle_presets(SysState *s) {
    s->dim_preset = 0;
    s->lock_preset = 0;
    char path[PATH_MAX];
    swayidle_conf_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    int dim_sec = 0, lock_sec = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "timeout", 7) != 0) continue;
        int sec = 0;
        if (sscanf(p + 7, "%d", &sec) != 1) continue;
        if (strstr(p, "brightnessctl") && dim_sec == 0) dim_sec = sec;
        else if ((strstr(p, "swaylock") || strstr(p, "lockwl")) && lock_sec == 0) lock_sec = sec;
    }
    fclose(f);
    if (dim_sec <= 0) s->dim_preset = 3;
    else if (dim_sec <= 90) s->dim_preset = 0;
    else if (dim_sec <= 240) s->dim_preset = 1;
    else s->dim_preset = 2;

    if (lock_sec <= 0) s->lock_preset = 3;
    else if (lock_sec <= 180) s->lock_preset = 0;
    else if (lock_sec <= 450) s->lock_preset = 1;
    else s->lock_preset = 2;
}

static void write_swayidle_presets(SysState *s) {
    static const int DIM_SECS[4]  = { 60, 180, 300, 0 };
    static const int LOCK_SECS[4] = { 120, 300, 600, 0 };
    int dim_s  = DIM_SECS[s->dim_preset & 3];
    int lock_s = LOCK_SECS[s->lock_preset & 3];

    char path[PATH_MAX], tmp[PATH_MAX + 16];
    swayidle_conf_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;

    fprintf(f, "# Idle pipeline (managed by Display menu)\n");
    if (dim_s > 0) {
        fprintf(f, "timeout %d 'brightnessctl -s && brightnessctl s 1%%' resume 'brightnessctl -r'\n", dim_s);
    }
    if (lock_s > 0) {
        int dpms_s = lock_s + 180;
        int susp_s = lock_s + 380;
        fprintf(f, "timeout %d '/home/gabs/.local/bin/lockwl -f'\n", lock_s);
        fprintf(f, "timeout %d 'wlopm --off \"*\"' resume 'wlopm --on \"*\"'\n", dpms_s);
        fprintf(f, "timeout %d 'systemctl suspend'\n", susp_s);
    }
    fprintf(f, "before-sleep '/home/gabs/.local/bin/lockwl -f'\n");
    fclose(f);
    rename(tmp, path);

    if (!s->keep_awake) {
        char *av[] = { "sh", "-c", "pkill -x swayidle 2>/dev/null || true; sleep 0.05; setsid swayidle >/dev/null 2>&1 </dev/null &", NULL };
        launch_detached(av);
    }
}

static void toggle_keep_awake(SysState *s) {
    s->keep_awake = !s->keep_awake;
    if (s->keep_awake) {
        char *av[] = { "sh", "-c", "pkill -x swayidle 2>/dev/null || true; brightnessctl -r >/dev/null 2>&1 || true; pkill -x -RTMIN+9 waybar 2>/dev/null || true", NULL };
        launch_detached(av);
    } else {
        char *av[] = { "sh", "-c", "pkill -x swayidle 2>/dev/null || true; setsid swayidle >/dev/null 2>&1 </dev/null & sleep 0.06; pkill -x -RTMIN+9 waybar 2>/dev/null || true", NULL };
        launch_detached(av);
    }
}

static void read_brightness_state(SysState *s) {
    if (s->bright <= 0.0) s->bright = 0.7;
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

static void exec_brightness_now(SysState *s) {
    s->last_cmd_ms = wl_now_ms();
    s->bright_dirty = false;
    char pct[16];
    snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->bright * 100.0));
    char *argv[] = { "brightnessctl", "set", pct, NULL };
    run_bg(argv);
}

static void apply_brightness(SysState *s, double f, bool force) {
    if (f < 0.01) f = 0.01;
    if (f > 1.0) f = 1.0;
    s->bright = f;
    double now = wl_now_ms();
    s->last_user_bright_ms = now;
    if (!force && now - s->last_cmd_ms < 45.0) {
        s->bright_dirty = true;
        return;
    }
    exec_brightness_now(s);
}

static void read_displays(SysState *s) {
    s->nouts = 0;
    s->ext_idx = -1;
    FILE *fp = popen("wlr-randr 2>/dev/null", "r");
    if (fp) {
        char line[512];
        OutInfo *cur = NULL;
        while (fgets(line, sizeof(line), fp)) {
            if (line[0] != ' ' && line[0] != '\t' && line[0] != '\n') {
                if (s->nouts >= 8) { cur = NULL; continue; }
                cur = &s->outs[s->nouts++];
                memset(cur, 0, sizeof(*cur));
                cur->scale = 1.0;
                char *sp = strchr(line, ' ');
                if (sp) {
                    size_t nl = (size_t)(sp - line);
                    if (nl >= sizeof(cur->name)) nl = sizeof(cur->name) - 1;
                    memcpy(cur->name, line, nl);
                    char *q1 = strchr(sp, '"');
                    if (q1) {
                        q1++;
                        char *q2 = strchr(q1, '"');
                        if (q2) *q2 = '\0';
                        snprintf(cur->desc, sizeof(cur->desc), "%.95s", q1);
                    }
                } else {
                    line[strcspn(line, "\r\n")] = '\0';
                    snprintf(cur->name, sizeof(cur->name), "%.31s", line);
                }
                if (strncmp(cur->name, "eDP", 3) != 0 && s->ext_idx < 0) s->ext_idx = s->nouts - 1;
            } else if (cur) {
                if (strstr(line, "Enabled: yes")) cur->enabled = true;
                else if (strstr(line, "Enabled: no")) cur->enabled = false;
                else if (strstr(line, "Scale:")) sscanf(strstr(line, "Scale:") + 6, "%lf", &cur->scale);
                else if (strstr(line, "(current")) {
                    int mw = 0, mh = 0; double mhz = 0;
                    if (sscanf(line, " %dx%d px, %lf Hz", &mw, &mh, &mhz) == 3) {
                        cur->w = mw; cur->h = mh; cur->hz = mhz;
                    }
                }
            }
        }
        pclose(fp);
    }

    /* Fallback if wlr-randr isn't installed yet: query MangoWM monitors */
    if (s->nouts == 0) {
        FILE *mp = popen("mmsg get all-monitors 2>/dev/null", "r");
        if (mp) {
            char buf[4096] = {0};
            size_t n = fread(buf, 1, sizeof(buf) - 1, mp);
            pclose(mp);
            const char *p = buf;
            while (n > 0 && s->nouts < 8 && (p = strstr(p, "\"name\":\"")) != NULL) {
                OutInfo *o = &s->outs[s->nouts++];
                memset(o, 0, sizeof(*o));
                o->enabled = true; o->scale = 1.0;
                wl_json_get_str(p, "name", o->name, sizeof(o->name));
                double dw = 0, dh = 0, sc = 1.0;
                wl_json_get_num(p, "width", &dw);
                wl_json_get_num(p, "height", &dh);
                wl_json_get_num(p, "scale", &sc);
                o->w = (int)dw; o->h = (int)dh; o->scale = sc;
                if (strncmp(o->name, "eDP", 3) != 0 && s->ext_idx < 0) s->ext_idx = s->nouts - 1;
                p += 8;
            }
        }
    }

    s->edp_scale = 1.25;
    for (int j = 0; j < s->nouts; j++) {
        if (strncmp(s->outs[j].name, "eDP", 3) == 0 && s->outs[j].scale > 0.1) {
            s->edp_scale = s->outs[j].scale;
            break;
        }
    }

    s->ndisp_actions = 0;
    if (s->ext_idx >= 0) {
        s->disp_icons[s->ndisp_actions] = "󰍺"; s->disp_labels[s->ndisp_actions] = "Extend";        s->disp_codes[s->ndisp_actions++] = 1;
        s->disp_icons[s->ndisp_actions] = "󰍹"; s->disp_labels[s->ndisp_actions] = "External Only"; s->disp_codes[s->ndisp_actions++] = 3;
        s->disp_icons[s->ndisp_actions] = "󰹑"; s->disp_labels[s->ndisp_actions] = "Mirror";        s->disp_codes[s->ndisp_actions++] = 2;
        s->disp_icons[s->ndisp_actions] = "󰌢"; s->disp_labels[s->ndisp_actions] = "Laptop Only";   s->disp_codes[s->ndisp_actions++] = 4;
    } else {
        s->disp_icons[s->ndisp_actions] = "󰌢"; s->disp_labels[s->ndisp_actions] = "Scale 1.0×";    s->disp_codes[s->ndisp_actions++] = 10;
        s->disp_icons[s->ndisp_actions] = "󰌢"; s->disp_labels[s->ndisp_actions] = "Scale 1.25×";   s->disp_codes[s->ndisp_actions++] = 11;
        s->disp_icons[s->ndisp_actions] = "󰌢"; s->disp_labels[s->ndisp_actions] = "Scale 1.5×";    s->disp_codes[s->ndisp_actions++] = 12;
    }
}

static void apply_display_code(SysState *s, int code) {
    const char *ext = (s->ext_idx >= 0) ? s->outs[s->ext_idx].name : "HDMI-A-1";
    if (code == 1) {
        char *av[] = { "wlr-randr", "--output", "eDP-1", "--on", "--preferred", "--pos", "0,0", "--scale", "1.25",
                       "--output", (char *)ext, "--on", "--preferred", "--pos", "1536,0", "--scale", "1", NULL };
        run_bg(av);
    } else if (code == 2) {
        char *av[] = { "wlr-randr", "--output", "eDP-1", "--on", "--preferred", "--pos", "0,0", "--scale", "1.25",
                       "--output", (char *)ext, "--on", "--preferred", "--pos", "0,0", "--scale", "1", NULL };
        run_bg(av);
    } else if (code == 3) {
        char *av[] = { "wlr-randr", "--output", (char *)ext, "--on", "--preferred", "--pos", "0,0", "--scale", "1",
                       "--output", "eDP-1", "--off", NULL };
        run_bg(av);
    } else if (code == 4) {
        char *av[] = { "wlr-randr", "--output", "eDP-1", "--on", "--preferred", "--pos", "0,0", "--scale", "1.25",
                       "--output", (char *)ext, "--off", NULL };
        run_bg(av);
    } else if (code == 10 || code == 11 || code == 12) {
        const char *sc = (code == 10) ? "1" : (code == 11 ? "1.25" : "1.5");
        char *av[] = { "wlr-randr", "--output", "eDP-1", "--scale", (char *)sc, NULL };
        run_bg(av);
    }
}

static void read_portal_stdin(SysState *s) {
    s->nportal = 0;
    s->portal_chosen = -1;
    char line[128];
    while (s->nportal < 8 && fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;
        snprintf(s->portal_items[s->nportal], 64, "%.63s", line);
        s->portal_sub[s->nportal][0] = '\0';
        s->nportal++;
    }
    /* Enrich with resolution from wlr-randr / mango */
    read_displays(s);
    for (int i = 0; i < s->nportal; i++) {
        for (int j = 0; j < s->nouts; j++) {
            if (strcmp(s->portal_items[i], s->outs[j].name) == 0 && s->outs[j].w > 0) {
                if (s->outs[j].hz > 1.0)
                    snprintf(s->portal_sub[i], 64, "%dx%d · %.0fHz", s->outs[j].w, s->outs[j].h, s->outs[j].hz);
                else
                    snprintf(s->portal_sub[i], 64, "%dx%d", s->outs[j].w, s->outs[j].h);
                break;
            }
        }
    }
}

static void read_osd_state(SysState *s) {
    if (strcmp(s->osd_kind, "bright") == 0) {
        s->osd_muted = false;
        read_brightness_state(s);
        s->osd_frac = s->bright;
        snprintf(s->osd_icon, sizeof(s->osd_icon), "%s", s->bright > 0.66 ? "󰃠" : (s->bright > 0.33 ? "󰃟" : "󰃞"));
        snprintf(s->osd_text, sizeof(s->osd_text), "%d%%", (int)llround(s->bright * 100.0));
    } else {
        bool is_mic = (strcmp(s->osd_kind, "mic") == 0);
        const char *cmd = is_mic
            ? "wpctl get-volume @DEFAULT_AUDIO_SOURCE@ 2>/dev/null"
            : "wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null";
        FILE *fp = popen(cmd, "r");
        double vol = s->osd_frac;
        bool mut = s->osd_muted;
        bool got_val = false;
        if (fp) {
            char line[128] = {0};
            for (int tries = 0; tries < 4; tries++) {
                clearerr(fp);
                if (fgets(line, sizeof(line), fp) != NULL) {
                    if (sscanf(line, "Volume: %lf", &vol) == 1) got_val = true;
                    mut = (strstr(line, "MUTED") != NULL);
                    break;
                }
                if (errno != EINTR) break;
            }
            pclose(fp);
        }
        if (!got_val && !s->osd_text[0]) vol = 0.5;
        s->osd_frac = vol > 1.0 ? 1.0 : (vol < 0.0 ? 0.0 : vol);
        s->osd_muted = mut;
        if (is_mic) {
            snprintf(s->osd_icon, sizeof(s->osd_icon), "%s", mut ? "󰍭" : "󰍬");
            snprintf(s->osd_text, sizeof(s->osd_text), "%s", mut ? "muted" : "mic on");
        } else {
            snprintf(s->osd_icon, sizeof(s->osd_icon), "%s", mut ? "󰖁" : (vol > 0.5 ? "󰕾" : (vol > 0.01 ? "󰖀" : "󰕿")));
            if (mut) snprintf(s->osd_text, sizeof(s->osd_text), "muted");
            else snprintf(s->osd_text, sizeof(s->osd_text), "%d%%", (int)llround(vol * 100.0));
        }
    }
}

static bool is_power_item_active(const SysState *s, int idx) {
    if (idx == 0) return false;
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
        if (strcmp(a, "lock") == 0)          { char *av[] = { "/home/gabs/.local/bin/lockwl", NULL }; launch_detached(av); }
        else if (strcmp(a, "suspend") == 0)  { char *av[] = { "systemctl", "suspend", NULL }; launch_detached(av); }
        else if (strcmp(a, "dnd") == 0) {
            char *av[] = { "sh", "-c", "makoctl mode -t do-not-disturb && pkill -x -RTMIN+9 waybar 2>/dev/null || true", NULL };
            run_bg(av);
            s->dnd_on = !s->dnd_on;
            wl_card_redraw(card);
            return;
        }
        else if (strcmp(a, "logout") == 0)   { char *av[] = { "pkill", "-x", "mango", NULL }; launch_detached(av); }
        else if (strcmp(a, "reboot") == 0)   { char *av[] = { "systemctl", "reboot", NULL }; launch_detached(av); }
        else if (strcmp(a, "shutdown") == 0) { char *av[] = { "systemctl", "poweroff", NULL }; launch_detached(av); }
        wl_card_quit(card);
    } else if (s->mode == MODE_POWER) {
        if (idx < 0 || idx >= NPWR_ITEMS) return;
        if (s->gamemode_locked) {
            char *av[] = { "notify-send", "-a", "Power", "-i", "battery", "-t", "1800", "Power", "Locked by GameMode", NULL };
            run_bg(av);
            wl_card_quit(card);
            return;
        }
        char *av[] = { "/usr/local/bin/power-epp-sync", (char *)PWR_ITEMS[idx].arg, NULL };
        run_bg(av);
        wl_card_quit(card);
    } else if (s->mode == MODE_DISPLAYS) {
        if (idx < 0 || idx >= s->ndisp_actions) return;
        apply_display_code(s, s->disp_codes[idx]);
        wl_card_quit(card);
    } else if (s->mode == MODE_PORTAL) {
        if (idx < 0 || idx >= s->nportal) return;
        s->portal_chosen = idx;
        wl_card_quit(card);
    }
}

static void sync_size(WlCard *card, SysState *s) {
    if (s->mode == MODE_OSD) {
        card->anchor = WL_ANCHOR_BOTTOM_CENTER;
        wl_card_set_size(card, 224.0, 40.0);
        return;
    }
    if (s->mode == MODE_ASKPASS) {
        card->anchor = WL_ANCHOR_CENTER;
        double h = PAD_TOP + HDR_H + 34.0 + 36.0 + (s->ask_retry ? 20.0 : 0.0) + PAD_BOT;
        wl_card_set_size(card, 400.0, h);
        return;
    }
    if (s->mode == MODE_PORTAL) {
        card->anchor = WL_ANCHOR_CENTER;
        int n = s->nportal > 0 ? s->nportal : 1;
        double h = PAD_TOP + HDR_H + 6.0 + n * (ROW_H + 2.0) + PAD_BOT;
        wl_card_set_size(card, 320.0, h);
        return;
    }
    card->anchor = s->center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    if (s->mode == MODE_SYSTEM) {
        double h = PAD_TOP + NSYS_ITEMS * (ROW_H + 2.0) + 12.0 + PAD_BOT;
        wl_card_set_size(card, 212.0, h);
    } else if (s->mode == MODE_POWER) {
        double h = PAD_TOP + HDR_H + 6.0 + NPWR_ITEMS * (ROW_H + 2.0) + PAD_BOT;
        wl_card_set_size(card, 260.0, h);
    } else if (s->mode == MODE_DISPLAYS) {
        int n = s->ndisp_actions > 0 ? s->ndisp_actions : 1;
        double h = PAD_TOP + HDR_H + 6.0 + n * (ROW_H + 2.0) + PAD_BOT;
        wl_card_set_size(card, 290.0, h);
    } else {
        /* Unified Display popover: header + slider + div + Keep Awake + Auto-dim + Auto-lock + div + Scale (+ external layouts if connected) */
        double h = PAD_TOP + HDR_H + 6.0 + 24.0
                 + 12.0 + (ROW_H + 2.0) * 3.0
                 + 12.0 + ROW_H + PAD_BOT;
        if (s->ext_idx >= 0) {
            h += 22.0 + s->ndisp_actions * (ROW_H + 2.0) + 6.0;
        }
        wl_card_set_size(card, 312.0, h);
    }
}

static volatile sig_atomic_t g_osd_poke = 0;

static void on_osd_usr1(int sig) {
    (void)sig;
    g_osd_poke = 1;
}

static bool try_poke_existing_osd(const char *kind) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) rt = "/tmp";
    char kpath[PATH_MAX], ktmp[PATH_MAX], ppath[PATH_MAX];
    snprintf(kpath, sizeof(kpath), "%s/wl-osd.kind", rt);
    snprintf(ktmp, sizeof(ktmp), "%s/wl-osd.kind.%ld", rt, (long)getpid());
    snprintf(ppath, sizeof(ppath), "%s/wl-osd.pid", rt);
    FILE *pf = fopen(ppath, "r");
    if (!pf) return false;
    long pid = 0;
    int got = fscanf(pf, "%ld", &pid);
    fclose(pf);
    if (got != 1 || pid <= 1 || (pid_t)pid == getpid()) return false;
    FILE *kf = fopen(ktmp, "w");
    if (kf) { fprintf(kf, "%s\n", kind); fclose(kf); rename(ktmp, kpath); }
    return (kill((pid_t)pid, SIGUSR1) == 0);
}

static void cb_before_loop(WlCard *card, void *ud) {
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_SYSTEM) s->dnd_on = read_mako_dnd();
    else if (s->mode == MODE_POWER) read_power_state(s);
    else if (s->mode == MODE_BRIGHTNESS) {
        read_brightness_state(s);
        s->keep_awake = !swayidle_running();
        read_swayidle_presets(s);
        read_displays(s);
        card->tick_ms = 50;
    }
    else if (s->mode == MODE_DISPLAYS) read_displays(s);
    else if (s->mode == MODE_PORTAL) read_portal_stdin(s);
    else if (s->mode == MODE_OSD) {
        read_osd_state(s);
        s->osd_deadline_ms = wl_now_ms() + 1100.0;
        card->tick_ms = 120;
    }
    sync_size(card, s);
}

static void cb_tick(WlCard *card, void *ud) {
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_OSD) {
        if (g_osd_poke) {
            g_osd_poke = 0;
            const char *rt = getenv("XDG_RUNTIME_DIR");
            char kpath[PATH_MAX], kbuf[32] = {0};
            snprintf(kpath, sizeof(kpath), "%s/wl-osd.kind", rt ? rt : "/tmp");
            if (read_line_file(kpath, kbuf, sizeof(kbuf)) && kbuf[0]) {
                snprintf(s->osd_kind, sizeof(s->osd_kind), "%.15s", kbuf);
            }
            read_osd_state(s);
            s->osd_deadline_ms = wl_now_ms() + 1100.0;
            wl_card_redraw(card);
            return;
        }
        if (wl_now_ms() >= s->osd_deadline_ms) wl_card_quit(card);
        return;
    }
    if (s->mode == MODE_BRIGHTNESS) {
        double now = wl_now_ms();
        if (s->bright_dirty && now - s->last_cmd_ms >= 45.0) {
            exec_brightness_now(s);
            return;
        }
        if (!s->dragging && now - s->last_user_bright_ms > 600.0 && now - s->last_sysfs_poll_ms >= 250.0) {
            s->last_sysfs_poll_ms = now;
            double prev = s->bright;
            read_brightness_state(s);
            if (fabs(s->bright - prev) > 0.005) wl_card_redraw(card);
        }
    }
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    SysState *s = (SysState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double y = PAD_TOP;

    if (s->mode == MODE_OSD) {
        double cy = card->card_h * 0.5;
        wl_draw_icon(card, cr, s->osd_icon, 22.0, cy, 14.0, false, s->osd_muted ? t->muted : t->fg_bright);
        double bx = 40.0, bw = card->card_w - 94.0;
        wl_rounded_rect(cr, bx, cy - 2.0, bw, 4.0, 2.0);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
        if (!s->osd_muted && s->osd_frac > 0.005) {
            wl_rounded_rect(cr, bx, cy - 2.0, bw * s->osd_frac, 4.0, 2.0);
            wl_set_color(cr, t->accent);
            cairo_fill(cr);
        }
        wl_draw_text(card, cr, s->osd_text, card->card_w - 14.0, cy, 11.5, !s->osd_muted,
                     s->osd_muted ? t->muted : t->fg_bright, WL_ALIGN_RIGHT);
        return;
    }

    if (s->mode == MODE_ASKPASS) {
        double hy = y + HDR_H * 0.5 - 1.0;
        wl_draw_icon(card, cr, "󰌾", x + 8.0, hy, 13.0, false, t->accent);
        wl_draw_text(card, cr, "Authentication", x + 22.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        wl_draw_text(card, cr, s->ask_user, x + w - 2.0, hy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
        y += HDR_H + 8.0;

        wl_draw_text_ellipsis(card, cr, s->ask_msg, x + 2.0, y + 7.0, w - 4.0, 11.5, false, t->fg);
        y += 24.0;

        wl_rounded_rect(cr, x + 0.5, y + 0.5, w - 1.0, 34.0, t->inner_radius);
        wl_set_color(cr, t->surface);
        cairo_fill_preserve(cr);
        wl_set_color(cr, s->ask_retry ? t->warn : t->accent);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        wl_draw_icon(card, cr, "❯", x + 14.0, y + 17.0, 12.0, true, t->accent);
        char shown[256];
        if (s->pass_len == 0) {
            shown[0] = '\0';
        } else if (s->ask_show) {
            snprintf(shown, sizeof(shown), "%s", s->pass_buf);
        } else {
            size_t nc = 0;
            for (size_t i = 0; i < s->pass_len; i++) if (((unsigned char)s->pass_buf[i] & 0xc0) != 0x80) nc++;
            if (nc > 40) nc = 40;
            size_t pos = 0;
            for (size_t i = 0; i < nc && pos + 3 < sizeof(shown); i++) { memcpy(shown + pos, "•", 3); pos += 3; }
            shown[pos] = '\0';
        }
        double max_tw = w - 64.0, adv = 0.0;
        if (s->pass_len > 0) {
            cairo_save(cr);
            cairo_rectangle(cr, x + 26.0, y + 2.0, max_tw, 30.0);
            cairo_clip(cr);
            adv = wl_draw_text(card, cr, shown, x + 26.0, y + 17.0, 12.0, false, t->fg_bright, WL_ALIGN_LEFT);
            cairo_restore(cr);
        } else {
            wl_draw_text(card, cr, "Password", x + 26.0, y + 17.0, 12.0, false, t->muted, WL_ALIGN_LEFT);
        }
        double caret_x = x + 26.0 + (adv > max_tw ? max_tw : adv) + 1.5;
        wl_set_color(cr, t->accent);
        cairo_rectangle(cr, floor(caret_x), floor(y + 10.0), 1.5, 14.0);
        cairo_fill(cr);

        s->eye_x = x + w - 28.0; s->eye_y = y + 5.0;
        wl_draw_icon_btn(card, cr, s->ask_show ? "󰈉" : "󰈈", s->eye_x, s->eye_y, BTN_SZ, 13.0, s->hov_eye, s->ask_show);
        if (s->ask_retry) {
            wl_draw_text(card, cr, "Incorrect password", x + 2.0, y + 48.0, 11.0, false, t->warn, WL_ALIGN_LEFT);
        }
        return;
    }

    if (s->mode == MODE_PORTAL) {
        double hy = y + HDR_H * 0.5 - 1.0;
        wl_draw_text(card, cr, "Share Screen", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        y += HDR_H + 6.0;
        if (s->nportal == 0) {
            wl_draw_text(card, cr, "No displays available", x + 8.0, y + ROW_H * 0.5, 12.0, false, t->muted, WL_ALIGN_LEFT);
            return;
        }
        for (int i = 0; i < s->nportal; i++) {
            s->row_y[i] = y;
            bool hot = (s->hov_idx == i || s->kb_idx == i);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;
            wl_draw_icon(card, cr, strncmp(s->portal_items[i], "eDP", 3) == 0 ? "󰌢" : "󰍹",
                         x + 15.0, cy, 13.0, false, hot ? t->fg_bright : t->muted);
            wl_draw_text_ellipsis(card, cr, s->portal_items[i], x + 32.0, cy, w - 130.0, 12.0, hot,
                                  hot ? t->fg_bright : t->fg);
            if (s->portal_sub[i][0]) {
                wl_draw_text(card, cr, s->portal_sub[i], x + w - 10.0, cy, 10.5, false, t->muted, WL_ALIGN_RIGHT);
            }
            y += ROW_H + 2.0;
        }
        return;
    }

    if (s->mode == MODE_SYSTEM) {
        for (int i = 0; i < NSYS_ITEMS; i++) {
            if (SYS_ITEMS[i].sep_before) {
                y += 4.0;
                wl_draw_divider(card, cr, x, y, w);
                y += 8.0;
            }
            s->row_y[i] = y;
            bool hot = (s->hov_idx == i || s->kb_idx == i);
            bool is_dnd = (strcmp(SYS_ITEMS[i].arg, "dnd") == 0);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;
            bool danger = (i >= 4);
            WlColor ic = (is_dnd && s->dnd_on) ? t->accent
                       : ((hot && danger) ? t->accent : (hot ? t->fg_bright : t->muted));
            wl_draw_icon(card, cr, SYS_ITEMS[i].icon, x + 16.0, cy, 13.0, false, ic);
            wl_draw_text(card, cr, SYS_ITEMS[i].label, x + 34.0, cy, 12.0, hot || (is_dnd && s->dnd_on),
                         (hot || (is_dnd && s->dnd_on)) ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
            if (is_dnd && s->dnd_on) {
                wl_draw_dot(cr, x + w - 12.0, cy, 3.0, t->accent);
            }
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
            WlColor ic = (active && i == 3) ? t->accent : ((active || hot) ? t->fg_bright : t->muted);
            wl_draw_icon(card, cr, PWR_ITEMS[i].icon, x + 16.0, cy, 13.5, false, ic);
            wl_draw_text(card, cr, PWR_ITEMS[i].label, x + 34.0, cy, 12.0, active,
                         (active || hot) ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
            if (active) wl_draw_dot(cr, x + w - 12.0, cy, 3.0, (i == 3) ? t->accent : t->fg_bright);
            y += ROW_H + 2.0;
        }
    } else if (s->mode == MODE_DISPLAYS) {
        double hy = y + HDR_H * 0.5 - 1.0;
        wl_draw_text(card, cr, "Displays", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        const char *sub = (s->ext_idx >= 0) ? s->outs[s->ext_idx].name : "eDP-1 only";
        wl_draw_text(card, cr, sub, x + w - 2.0, hy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
        y += HDR_H + 6.0;

        double cur_sc = 1.25;
        for (int j = 0; j < s->nouts; j++) {
            if (strncmp(s->outs[j].name, "eDP", 3) == 0 && s->outs[j].scale > 0.1) {
                cur_sc = s->outs[j].scale;
                break;
            }
        }
        for (int i = 0; i < s->ndisp_actions; i++) {
            s->row_y[i] = y;
            bool hot = (s->hov_idx == i || s->kb_idx == i);
            int code = s->disp_codes[i];
            bool active = (code == 10 && fabs(cur_sc - 1.0) < 0.05)
                       || (code == 11 && fabs(cur_sc - 1.25) < 0.05)
                       || (code == 12 && fabs(cur_sc - 1.5) < 0.05);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;
            wl_draw_icon(card, cr, s->disp_icons[i], x + 16.0, cy, 13.0, false, (active || hot) ? t->fg_bright : t->muted);
            wl_draw_text(card, cr, s->disp_labels[i], x + 34.0, cy, 12.0, active || hot,
                         (active || hot) ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
            if (active) wl_draw_dot(cr, x + w - 12.0, cy, 3.0, t->fg_bright);
            y += ROW_H + 2.0;
        }
    } else {
        static const char *DIM_LABELS[4]  = { "1m", "3m", "5m", "Off" };
        static const char *LOCK_LABELS[4] = { "2m", "5m", "10m", "Off" };
        static const char *SC_LABELS[3]   = { "1.0×", "1.25×", "1.5×" };
        static const double SC_VALS[3]    = { 1.0, 1.25, 1.5 };

        double hy = y + HDR_H * 0.5 - 1.0;
        wl_draw_text(card, cr, "Display", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->bright * 100.0));
        wl_draw_text(card, cr, pct, x + w - 2.0, hy, 12.0, true, t->fg, WL_ALIGN_RIGHT);
        y += HDR_H + 6.0;

        /* Brightness slider */
        const char *ic = s->bright > 0.66 ? "󰃠" : (s->bright > 0.33 ? "󰃟" : "󰃞");
        wl_draw_icon(card, cr, ic, x + 12.0, y + 12.0, 13.5, false, t->fg_bright);
        s->sl_x = x + 28.0; s->sl_y = y; s->sl_w = w - 28.0; s->sl_h = 24.0;
        wl_draw_slider(card, cr, s->sl_x, s->sl_y, s->sl_w, s->sl_h,
                       s->bright, false, s->hov_sl || s->dragging);
        y += 24.0;

        /* Divider */
        y += 6.0;
        wl_draw_divider(card, cr, x, y, w);
        y += 6.0;

        /* Row 1: Keep Awake toggle */
        s->awake_y = y;
        wl_draw_row_bg(card, cr, x, y, w, ROW_H, s->hov_awake);
        double acy = y + ROW_H * 0.5;
        wl_draw_icon(card, cr, "󰅶", x + 14.0, acy, 13.0, false,
                     (s->keep_awake || s->hov_awake) ? t->fg_bright : t->muted);
        wl_draw_text(card, cr, "Keep Awake", x + 32.0, acy, 12.0, s->keep_awake,
                     (s->keep_awake || s->hov_awake) ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
        s->sw_x = x + w - 28.0;
        s->sw_y = acy - 7.5;
        wl_draw_switch(card, cr, s->sw_x, s->sw_y, s->keep_awake, s->hov_awake);
        y += ROW_H + 2.0;

        /* Row 2: Auto-dim presets (1m / 3m / 5m / Off) */
        s->dim_y = y;
        double dcy = y + ROW_H * 0.5;
        wl_draw_icon(card, cr, "󰔛", x + 14.0, dcy, 13.0, false,
                     s->keep_awake ? t->muted : t->fg);
        wl_draw_text(card, cr, "Auto-dim", x + 32.0, dcy, 12.0, false,
                     s->keep_awake ? t->muted : t->fg, WL_ALIGN_LEFT);
        double pw = 34.0, ph = 22.0, pgap = 4.0;
        double px0 = x + w - (4.0 * pw + 3.0 * pgap);
        for (int i = 0; i < 4; i++) {
            double px = px0 + i * (pw + pgap);
            s->dim_px[i] = px; s->dim_pw[i] = pw;
            bool act = (s->dim_preset == i);
            bool hot = (s->hov_dim == i);
            if (act || hot) {
                wl_rounded_rect(cr, px, dcy - ph * 0.5, pw, ph, t->inner_radius);
                wl_set_color(cr, t->surface_hover);
                cairo_fill(cr);
            }
            WlColor tc = act ? (s->keep_awake ? t->fg : t->fg_bright)
                       : (hot ? t->fg_bright : t->muted);
            wl_draw_text(card, cr, DIM_LABELS[i], px + pw * 0.5, dcy, 10.5, act, tc, WL_ALIGN_CENTER);
        }
        y += ROW_H + 2.0;

        /* Row 3: Auto-lock presets (2m / 5m / 10m / Off) */
        s->lock_y = y;
        double lcy = y + ROW_H * 0.5;
        wl_draw_icon(card, cr, "󰌾", x + 14.0, lcy, 12.5, false,
                     s->keep_awake ? t->muted : t->fg);
        wl_draw_text(card, cr, "Auto-lock", x + 32.0, lcy, 12.0, false,
                     s->keep_awake ? t->muted : t->fg, WL_ALIGN_LEFT);
        for (int i = 0; i < 4; i++) {
            double px = px0 + i * (pw + pgap);
            s->lock_px[i] = px; s->lock_pw[i] = pw;
            bool act = (s->lock_preset == i);
            bool hot = (s->hov_lock == i);
            if (act || hot) {
                wl_rounded_rect(cr, px, lcy - ph * 0.5, pw, ph, t->inner_radius);
                wl_set_color(cr, t->surface_hover);
                cairo_fill(cr);
            }
            WlColor tc = act ? (s->keep_awake ? t->fg : t->fg_bright)
                       : (hot ? t->fg_bright : t->muted);
            wl_draw_text(card, cr, LOCK_LABELS[i], px + pw * 0.5, lcy, 10.5, act, tc, WL_ALIGN_CENTER);
        }
        y += ROW_H + 2.0;

        /* Divider */
        y += 6.0;
        wl_draw_divider(card, cr, x, y, w);
        y += 6.0;

        /* External display layouts (only when an external monitor is plugged in) */
        if (s->ext_idx >= 0) {
            wl_draw_text(card, cr, "Displays", x + 2.0, y + 8.0, 11.0, true, t->muted, WL_ALIGN_LEFT);
            wl_draw_text(card, cr, s->outs[s->ext_idx].name, x + w - 2.0, y + 8.0, 10.5, false, t->muted, WL_ALIGN_RIGHT);
            y += 22.0;
            for (int i = 0; i < s->ndisp_actions; i++) {
                s->row_y[i] = y;
                bool hot = (s->hov_ext == i);
                wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                double ecy = y + ROW_H * 0.5;
                wl_draw_icon(card, cr, s->disp_icons[i], x + 14.0, ecy, 13.0, false, hot ? t->fg_bright : t->muted);
                wl_draw_text(card, cr, s->disp_labels[i], x + 32.0, ecy, 12.0, hot,
                             hot ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
                y += ROW_H + 2.0;
            }
            y += 6.0;
        }

        /* Scale row (1.0x / 1.25x / 1.5x) */
        s->scale_y = y;
        double scy = y + ROW_H * 0.5;
        wl_draw_icon(card, cr, "󰍹", x + 14.0, scy, 13.0, false, t->fg);
        wl_draw_text(card, cr, "Scale", x + 32.0, scy, 12.0, false, t->fg, WL_ALIGN_LEFT);
        double sw = 44.0, sgap = 4.0;
        double sx0 = x + w - (3.0 * sw + 2.0 * sgap);
        for (int i = 0; i < 3; i++) {
            double sx = sx0 + i * (sw + sgap);
            s->scale_px[i] = sx; s->scale_pw[i] = sw;
            bool act = (fabs(s->edp_scale - SC_VALS[i]) < 0.05);
            bool hot = (s->hov_scale == i);
            if (act || hot) {
                wl_rounded_rect(cr, sx, scy - ph * 0.5, sw, ph, t->inner_radius);
                wl_set_color(cr, t->surface_hover);
                cairo_fill(cr);
            }
            wl_draw_text(card, cr, SC_LABELS[i], sx + sw * 0.5, scy, 10.5, act,
                         (act || hot) ? t->fg_bright : t->muted, WL_ALIGN_CENTER);
        }
    }
}

static int list_count(const SysState *s) {
    if (s->mode == MODE_SYSTEM) return NSYS_ITEMS;
    if (s->mode == MODE_POWER) return NPWR_ITEMS;
    if (s->mode == MODE_DISPLAYS) return s->ndisp_actions;
    if (s->mode == MODE_PORTAL) return s->nportal;
    return 0;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_OSD) return false;
    if (s->mode == MODE_ASKPASS) {
        bool oe = s->hov_eye;
        s->hov_eye = (cx >= s->eye_x && cx <= s->eye_x + BTN_SZ && cy >= s->eye_y && cy <= s->eye_y + BTN_SZ);
        if (oe != s->hov_eye) wl_card_redraw(card);
        return s->hov_eye;
    }
    if (s->mode == MODE_BRIGHTNESS) {
        if (s->dragging) {
            apply_brightness(s, wl_slider_frac_from_x(cx, s->sl_x, s->sl_w), false);
            wl_card_redraw(card);
            return true;
        }
        bool oh = s->hov_sl, oa = s->hov_awake;
        int od = s->hov_dim, ol = s->hov_lock, osc = s->hov_scale, oex = s->hov_ext;

        s->hov_sl = (cx >= s->sl_x - 4 && cx <= s->sl_x + s->sl_w + 4 &&
                     cy >= s->sl_y && cy <= s->sl_y + s->sl_h);
        s->hov_awake = (cx >= PAD_X && cx <= card->card_w - PAD_X &&
                        cy >= s->awake_y && cy <= s->awake_y + ROW_H);
        s->hov_dim = -1;
        if (cy >= s->dim_y && cy <= s->dim_y + ROW_H) {
            for (int i = 0; i < 4; i++) {
                if (cx >= s->dim_px[i] && cx <= s->dim_px[i] + s->dim_pw[i]) { s->hov_dim = i; break; }
            }
        }
        s->hov_lock = -1;
        if (cy >= s->lock_y && cy <= s->lock_y + ROW_H) {
            for (int i = 0; i < 4; i++) {
                if (cx >= s->lock_px[i] && cx <= s->lock_px[i] + s->lock_pw[i]) { s->hov_lock = i; break; }
            }
        }
        s->hov_scale = -1;
        if (cy >= s->scale_y && cy <= s->scale_y + ROW_H) {
            for (int i = 0; i < 3; i++) {
                if (cx >= s->scale_px[i] && cx <= s->scale_px[i] + s->scale_pw[i]) { s->hov_scale = i; break; }
            }
        }
        s->hov_ext = -1;
        if (s->ext_idx >= 0 && cx >= PAD_X && cx <= card->card_w - PAD_X) {
            for (int i = 0; i < s->ndisp_actions; i++) {
                if (cy >= s->row_y[i] && cy <= s->row_y[i] + ROW_H) { s->hov_ext = i; break; }
            }
        }

        if (oh != s->hov_sl || oa != s->hov_awake || od != s->hov_dim || ol != s->hov_lock || osc != s->hov_scale || oex != s->hov_ext) {
            wl_card_redraw(card);
        }
        return s->hov_sl || s->hov_awake || s->hov_dim >= 0 || s->hov_lock >= 0 || s->hov_scale >= 0 || s->hov_ext >= 0;
    }

    int n = list_count(s);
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

    if (s->mode == MODE_ASKPASS) {
        if (s->hov_eye) { s->ask_show = !s->ask_show; wl_card_redraw(card); }
        return;
    }
    if (s->mode == MODE_BRIGHTNESS) {
        if (s->hov_sl) {
            s->dragging = true;
            apply_brightness(s, wl_slider_frac_from_x(cx, s->sl_x, s->sl_w), true);
            wl_card_redraw(card);
        } else if (s->hov_awake) {
            toggle_keep_awake(s);
            wl_card_redraw(card);
        } else if (s->hov_dim >= 0) {
            s->dim_preset = s->hov_dim;
            write_swayidle_presets(s);
            wl_card_redraw(card);
        } else if (s->hov_lock >= 0) {
            s->lock_preset = s->hov_lock;
            write_swayidle_presets(s);
            wl_card_redraw(card);
        } else if (s->hov_scale >= 0) {
            static const double SC_VALS[3] = { 1.0, 1.25, 1.5 };
            s->edp_scale = SC_VALS[s->hov_scale];
            apply_display_code(s, 10 + s->hov_scale);
            wl_card_redraw(card);
        } else if (s->hov_ext >= 0 && s->hov_ext < s->ndisp_actions) {
            apply_display_code(s, s->disp_codes[s->hov_ext]);
            wl_card_quit(card);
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
        apply_brightness(s, s->bright + ((dy < 0) ? 0.05 : -0.05), true);
        wl_card_redraw(card);
    }
}

static void paste_clipboard(char *buf, size_t *len, size_t max_sz) {
    FILE *fp = popen("wl-paste -n 2>/dev/null", "r");
    if (!fp) return;
    char tmp[256];
    size_t n = fread(tmp, 1, sizeof(tmp) - 1, fp);
    pclose(fp);
    for (size_t i = 0; i < n && *len + 1 < max_sz; i++) {
        if (tmp[i] == '\r' || tmp[i] == '\n') break;
        buf[(*len)++] = tmp[i];
    }
    buf[*len] = '\0';
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)shift;
    SysState *s = (SysState *)ud;
    if (s->mode == MODE_ASKPASS) {
        if (sym == XKB_KEY_Escape) {
            wl_card_quit(card);
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            s->pass_accepted = true;
            wl_card_quit(card);
        } else if (ctrl && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
            paste_clipboard(s->pass_buf, &s->pass_len, sizeof(s->pass_buf));
            wl_card_redraw(card);
        } else if (sym == XKB_KEY_BackSpace) {
            if (s->pass_len > 0) {
                s->pass_len--;
                while (s->pass_len > 0 && (((unsigned char)s->pass_buf[s->pass_len] & 0xc0) == 0x80)) s->pass_len--;
                s->pass_buf[s->pass_len] = '\0';
                wl_card_redraw(card);
            }
        } else if (!ctrl && utf8[0] && (unsigned char)utf8[0] >= 0x20) {
            size_t ulen = strlen(utf8);
            if (s->pass_len + ulen < sizeof(s->pass_buf)) {
                memcpy(s->pass_buf + s->pass_len, utf8, ulen);
                s->pass_len += ulen;
                s->pass_buf[s->pass_len] = '\0';
                wl_card_redraw(card);
            }
        }
        return;
    }

    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) { wl_card_quit(card); return; }

    if (s->mode == MODE_BRIGHTNESS) {
        if (sym == XKB_KEY_Left || sym == XKB_KEY_Down || sym == XKB_KEY_minus) { apply_brightness(s, s->bright - 0.05, false); wl_card_redraw(card); }
        else if (sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_plus || sym == XKB_KEY_equal) { apply_brightness(s, s->bright + 0.05, false); wl_card_redraw(card); }
        return;
    }

    int n = list_count(s);
    if (n <= 0) return;
    if (sym == XKB_KEY_Down || sym == XKB_KEY_j) { s->kb_idx = (s->kb_idx + 1) % n; s->hov_idx = -1; wl_card_redraw(card); }
    else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) { s->kb_idx = (s->kb_idx <= 0) ? (n - 1) : (s->kb_idx - 1); s->hov_idx = -1; wl_card_redraw(card); }
    else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
        if (s->kb_idx >= 0) activate_item(card, s, s->kb_idx);
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    SysState s;
    memset(&s, 0, sizeof(s));
    s.mode = MODE_SYSTEM;
    s.hov_idx = -1;
    s.kb_idx = -1;
    s.hov_dim = -1;
    s.hov_lock = -1;
    s.hov_scale = -1;
    s.hov_ext = -1;
    s.portal_chosen = -1;
    snprintf(s.ask_msg, sizeof(s.ask_msg), "Authentication required");
    snprintf(s.ask_user, sizeof(s.ask_user), "%s", getenv("USER") ? getenv("USER") : "root");
    snprintf(s.osd_kind, sizeof(s.osd_kind), "vol");

    bool bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--toggle-awake") == 0) {
            s.keep_awake = !swayidle_running();
            toggle_keep_awake(&s);
            char *av[] = {
                "notify-send", "-a", "Display",
                "-i", "preferences-desktop-screensaver",
                "-t", "1800", "Display",
                s.keep_awake ? "Keep Awake on" : "Keep Awake off",
                NULL
            };
            launch_detached(av);
            return 0;
        }
        if (strcmp(argv[i], "--power") == 0) s.mode = MODE_POWER;
        else if (strcmp(argv[i], "--brightness") == 0) s.mode = MODE_BRIGHTNESS;
        else if (strcmp(argv[i], "--displays") == 0) s.mode = MODE_DISPLAYS;
        else if (strcmp(argv[i], "--portal-picker") == 0) { s.mode = MODE_PORTAL; s.center = true; }
        else if (strcmp(argv[i], "--askpass") == 0) {
            s.mode = MODE_ASKPASS; s.center = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') snprintf(s.ask_msg, sizeof(s.ask_msg), "%.255s", argv[++i]);
            if (i + 1 < argc && argv[i + 1][0] != '-') snprintf(s.ask_user, sizeof(s.ask_user), "%.63s", argv[++i]);
        } else if (strcmp(argv[i], "--retry") == 0) s.ask_retry = true;
        else if (strcmp(argv[i], "--osd") == 0) {
            s.mode = MODE_OSD;
            if (i + 1 < argc) snprintf(s.osd_kind, sizeof(s.osd_kind), "%.15s", argv[++i]);
        } else if (strcmp(argv[i], "--center") == 0) s.center = true;
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
    }
    if (s.center || s.mode == MODE_PORTAL) s.kb_idx = 0;

    if (s.mode == MODE_OSD) {
        if (try_poke_existing_osd(s.osd_kind)) return 0;
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_osd_usr1;
        sigaction(SIGUSR1, &sa, NULL);
    }

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name    = (s.mode == MODE_OSD) ? "syspick-osd" : "syspick";
    card.passive_osd = (s.mode == MODE_OSD);
    card.mode_tag    = (s.mode == MODE_POWER) ? "power"
                     : (s.mode == MODE_BRIGHTNESS) ? "brightness"
                     : (s.mode == MODE_DISPLAYS) ? "displays"
                     : (s.mode == MODE_ASKPASS) ? "askpass"
                     : (s.mode == MODE_PORTAL) ? "portal"
                     : (s.mode == MODE_OSD) ? "osd" : "system";
    card.anchor      = (s.mode == MODE_OSD) ? WL_ANCHOR_BOTTOM_CENTER
                     : (s.center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR);
    card.top_offset  = 32.0;
    card.bench_mode  = bench;
    card.t_start_ms  = t0;
    card.ud = &s;
    card.cb = (WlCardCallbacks){
        .on_before_loop = cb_before_loop,
        .on_draw        = cb_draw,
        .on_motion      = cb_motion,
        .on_click       = cb_click,
        .on_release     = cb_release,
        .on_scroll      = cb_scroll,
        .on_key         = cb_key,
        .on_tick        = cb_tick,
    };

    wl_card_run(&card);

    if (s.mode == MODE_ASKPASS) {
        if (s.pass_accepted) {
            printf("%s\n", s.pass_buf);
            fflush(stdout);
            explicit_bzero(s.pass_buf, sizeof(s.pass_buf));
            return 0;
        }
        explicit_bzero(s.pass_buf, sizeof(s.pass_buf));
        return 1;
    }
    if (s.mode == MODE_PORTAL) {
        if (s.portal_chosen >= 0 && s.portal_chosen < s.nportal) {
            printf("%s\n", s.portal_items[s.portal_chosen]);
            fflush(stdout);
            return 0;
        }
        return 1;
    }
    return 0;
}
