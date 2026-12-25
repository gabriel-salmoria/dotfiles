/*
 * audiopick — Pure-Wayland PipeWire audio popover & mixer built on wl_card.h
 *
 * Compact mode (left-click): pill-anchored popover — volume slider + output devices + header icons.
 * Full mode (--full / Tab):  centered modal — outputs, mic input, per-app streams (virtual pweq hidden).
 * Zero footers, quiet #1c1c22 hover/selection, full keyboard nav (Up/Down/Enter/Left/Right/m/e/Tab), 0 MB idle.
 */

#include "wl_card.h"
#include <sys/wait.h>

#define COMPACT_W 320.0
#define FULL_W    440.0
#define PAD_X     16.0
#define PAD_TOP   14.0
#define PAD_BOT   12.0
#define HDR_H     26.0
#define ROW_H     32.0
#define APP_H     34.0
#define BTN_SZ    24.0
#define MAX_CARD_H 580.0
#define MAX_NODES 16
#define MAX_APPS  16

typedef struct {
    int id;
    char name[96];
    double vol;
    bool muted;
    bool is_default;
} AudioNode;

typedef struct {
    int id;
    char name[96];
    double vol;
    bool muted;
    double sl_x, sl_y, sl_w, sl_h;
    double mu_x, mu_y, mu_w, mu_h;
} AppStream;

typedef struct {
    bool full;
    double sink_vol;
    bool sink_muted;
    double src_vol;
    bool src_muted;

    AudioNode sinks[MAX_NODES];
    int nsinks;
    AudioNode sources[MAX_NODES];
    int nsources;
    AppStream apps[MAX_APPS];
    int napps;

    /* Layout & scrolling */
    double content_h;
    double body_y;
    double body_h;
    double scroll_y;
    double max_scroll;

    /* Hit boxes (body-local Y, shifted by scroll_y when drawn) */
    double sink_sl_x, sink_sl_y, sink_sl_w, sink_sl_h;
    double sink_mu_x, sink_mu_y, sink_mu_w, sink_mu_h;
    double src_sl_x, src_sl_y, src_sl_w, src_sl_h;
    double src_mu_x, src_mu_y, src_mu_w, src_mu_h;
    double sink_row_y[MAX_NODES];
    double src_row_y[MAX_NODES];
    double eq_x, eq_y;
    double mode_x, mode_y;

    /* Interaction */
    int kb_idx;      /* unified keyboard selection across sinks (+ sources in full) */
    int hov_sink;
    int hov_src;
    int hov_app_sl;
    int hov_app_mu;
    bool hov_sink_sl;
    bool hov_sink_mu;
    bool hov_src_sl;
    bool hov_src_mu;
    bool hov_eq;
    bool hov_mode;

    int drag_target; /* 0=none, 1=sink, 2=src, 100+i=app i */
    double last_cmd_ms;
} AudioState;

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

static void clean_device_name(char *s) {
    char *p = s;
    while (*p == ' ') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    const char *trim[] = {
        " Analog Stereo", " Digital Stereo (HDMI)", " Digital Stereo",
        " Pro Audio", " Controller", " HD Audio Controller",
        " Family 17h/19h/1ah", " Family 17h/19h", " Renoir Radeon High Definition Audio",
        " ACP/ACP3X/ACP6x", NULL
    };
    for (int i = 0; trim[i]; i++) {
        char *hit = strstr(s, trim[i]);
        if (hit) memmove(hit, hit + strlen(trim[i]), strlen(hit + strlen(trim[i])) + 1);
    }
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
}

/* Single-popen PipeWire state read (parses default volumes directly from wpctl status) */
static void refresh_wpctl(AudioState *s) {
    s->nsinks = 0;
    s->nsources = 0;
    s->sink_vol = 0.5; s->sink_muted = false;
    s->src_vol = 1.0;  s->src_muted = false;

    FILE *fp = popen("wpctl status 2>/dev/null", "r");
    if (!fp) return;
    char line[512];
    int section = 0; /* 0=other, 1=audio, 2=sinks, 3=sources */
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "Audio", 5) == 0) { section = 1; continue; }
        if (strncmp(line, "Video", 5) == 0 || strncmp(line, "Settings", 8) == 0) { section = 0; continue; }
        if (section == 0) continue;

        if (strstr(line, "Sinks:"))   { section = 2; continue; }
        if (strstr(line, "Sources:")) { section = 3; continue; }
        if (strstr(line, "Filters:") || strstr(line, "Streams:") || strstr(line, "Devices:")) {
            section = 1;
            continue;
        }
        if (section != 2 && section != 3) continue;

        bool is_def = (strchr(line, '*') != NULL);
        char *p = line;
        while (*p && !isdigit((unsigned char)*p)) p++;
        if (!*p) continue;
        char *endp = NULL;
        int id = (int)strtol(p, &endp, 10);
        if (!endp || *endp != '.') continue;
        p = endp + 1;
        while (*p == ' ') p++;

        char *br = strstr(p, "[vol:");
        double vol = 1.0;
        bool mut = false;
        if (br) {
            sscanf(br, "[vol: %lf", &vol);
            mut = (strstr(br, "MUTED") != NULL);
            *br = '\0';
        }
        char name[96];
        snprintf(name, sizeof(name), "%s", p);
        clean_device_name(name);
        if (!name[0]) continue;

        if (section == 2 && s->nsinks < MAX_NODES) {
            AudioNode *n = &s->sinks[s->nsinks++];
            n->id = id; n->vol = vol; n->muted = mut; n->is_default = is_def;
            snprintf(n->name, sizeof(n->name), "%s", name);
            if (is_def) { s->sink_vol = vol; s->sink_muted = mut; }
        } else if (section == 3 && s->nsources < MAX_NODES) {
            AudioNode *n = &s->sources[s->nsources++];
            n->id = id; n->vol = vol; n->muted = mut; n->is_default = is_def;
            snprintf(n->name, sizeof(n->name), "%s", name);
            if (is_def) { s->src_vol = vol; s->src_muted = mut; }
        }
    }
    pclose(fp);
}

static void refresh_apps(AudioState *s) {
    s->napps = 0;
    if (!s->full) return;

    FILE *fp = popen("LC_ALL=C pactl list sink-inputs 2>/dev/null", "r");
    if (!fp) return;

    int cur_id = -1;
    double cur_vol = 1.0;
    bool cur_muted = false;
    bool is_virtual = false;
    char app_name[96] = {0};
    char media_name[96] = {0};

    char line[512];
    while (1) {
        bool eof = (fgets(line, sizeof(line), fp) == NULL);
        bool new_blk = (!eof && strncmp(line, "Sink Input #", 12) == 0);
        if ((eof || new_blk) && cur_id >= 0) {
            if (!is_virtual && s->napps < MAX_APPS) {
                AppStream *a = &s->apps[s->napps++];
                a->id = cur_id; a->vol = cur_vol; a->muted = cur_muted;
                const char *lbl = app_name[0] ? app_name : (media_name[0] ? media_name : "Stream");
                snprintf(a->name, sizeof(a->name), "%s", lbl);
            }
            cur_id = -1; cur_vol = 1.0; cur_muted = false; is_virtual = false;
            app_name[0] = '\0'; media_name[0] = '\0';
        }
        if (eof) break;

        if (new_blk) {
            cur_id = atoi(line + 12);
        } else if (cur_id >= 0) {
            if (strstr(line, "Mute: yes")) cur_muted = true;
            else if (strstr(line, "Volume:")) {
                char *pct = strchr(line, '%');
                if (pct) {
                    char *q = pct - 1;
                    while (q > line && isdigit((unsigned char)*q)) q--;
                    cur_vol = atoi(q + 1) / 100.0;
                }
            } else if (strstr(line, "node.virtual = \"true\"") ||
                       strstr(line, "effect_output.pweq")) {
                is_virtual = true;
            } else if (strstr(line, "application.name = \"")) {
                char *q = strchr(line, '"');
                if (q) {
                    q++;
                    char *e = strchr(q, '"');
                    if (e) *e = '\0';
                    snprintf(app_name, sizeof(app_name), "%s", q);
                }
            } else if (strstr(line, "media.name = \"")) {
                char *q = strchr(line, '"');
                if (q) {
                    q++;
                    char *e = strchr(q, '"');
                    if (e) *e = '\0';
                    snprintf(media_name, sizeof(media_name), "%s", q);
                }
            }
        }
    }
    pclose(fp);
}

static int total_kb_rows(const AudioState *s) {
    return s->nsinks + (s->full ? s->nsources : 0);
}

static void sync_size(WlCard *card, AudioState *s) {
    card->anchor = s->full ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    double w = s->full ? FULL_W : COMPACT_W;
    double bh = 30.0; /* output slider */
    int ns = s->nsinks > 0 ? s->nsinks : 1;
    bh += ns * (ROW_H + 2.0);

    if (s->full) {
        bh += 20.0 + 24.0 + 30.0; /* divider + Input header + mic slider */
        int nsrc = s->nsources > 0 ? s->nsources : 1;
        bh += nsrc * (ROW_H + 2.0);

        bh += 20.0 + 24.0; /* divider + Applications header */
        bh += (s->napps == 0) ? 28.0 : (s->napps * APP_H);
    }

    s->content_h = bh;
    s->body_y = PAD_TOP + HDR_H + 2.0;
    double ideal_h = s->body_y + bh + PAD_BOT;
    double card_h = ideal_h > MAX_CARD_H ? MAX_CARD_H : ideal_h;
    s->body_h = card_h - s->body_y - PAD_BOT;
    s->max_scroll = (s->content_h > s->body_h) ? (s->content_h - s->body_h) : 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;

    int tot = total_kb_rows(s);
    if (s->kb_idx >= tot) s->kb_idx = tot - 1;

    wl_card_set_size(card, w, card_h);
}

static void set_wpctl_vol(const char *target, double vol) {
    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%.2f", vol);
    char *argv[] = { "wpctl", "set-volume", "-l", "1.5", (char *)target, vbuf, NULL };
    run_bg(argv);
}

static void set_app_vol(int id, double vol) {
    char idb[16], vb[16];
    snprintf(idb, sizeof(idb), "%d", id);
    snprintf(vb, sizeof(vb), "%d%%", (int)llround(vol * 100.0));
    char *argv[] = { "pactl", "set-sink-input-volume", idb, vb, NULL };
    run_bg(argv);
}

static void cb_before_loop(WlCard *card, void *ud) {
    AudioState *s = (AudioState *)ud;
    refresh_wpctl(s);
    refresh_apps(s);
    sync_size(card, s);
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    AudioState *s = (AudioState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 2.0;

    /* ---- Header ---- */
    wl_draw_text(card, cr, s->full ? "Output" : "Audio", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    s->mode_x = x + w - BTN_SZ;
    s->eq_x   = s->mode_x - BTN_SZ - 2.0;
    s->mode_y = s->eq_y = hy - BTN_SZ * 0.5;
    wl_draw_icon_btn(card, cr, "󰺢", s->eq_x, s->eq_y, BTN_SZ, 13.0, s->hov_eq, false);
    wl_draw_icon_btn(card, cr, s->full ? "󰊔" : "󰊓", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hov_mode, false);

    char pct[16];
    if (s->sink_muted) snprintf(pct, sizeof(pct), "muted");
    else snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->sink_vol * 100.0));
    WlColor pcol = s->sink_muted ? t->muted : (s->sink_vol > 1.005 ? t->accent : t->fg);
    wl_draw_text(card, cr, pct, s->eq_x - 8.0, hy, 12.0, !s->sink_muted, pcol, WL_ALIGN_RIGHT);

    /* ---- Scrollable body ---- */
    cairo_save(cr);
    cairo_rectangle(cr, x - 2.0, s->body_y - 2.0, w + 4.0, s->body_h + 4.0);
    cairo_clip(cr);

    double y = s->body_y - s->scroll_y;

    /* Output slider */
    s->sink_mu_x = x; s->sink_mu_y = y; s->sink_mu_w = 24.0; s->sink_mu_h = 24.0;
    wl_draw_row_bg(card, cr, s->sink_mu_x, s->sink_mu_y, s->sink_mu_w, s->sink_mu_h, s->hov_sink_mu);
    const char *vi = s->sink_muted ? "󰖁" : (s->sink_vol > 0.5 ? "󰕾" : (s->sink_vol > 0.01 ? "󰖀" : "󰕿"));
    wl_draw_icon(card, cr, vi, s->sink_mu_x + 12.0, y + 12.0, 13.5, false, s->sink_muted ? t->muted : t->fg_bright);

    s->sink_sl_x = x + 30.0; s->sink_sl_y = y; s->sink_sl_w = w - 30.0; s->sink_sl_h = 24.0;
    wl_draw_slider(card, cr, s->sink_sl_x, s->sink_sl_y, s->sink_sl_w, s->sink_sl_h,
                   s->sink_vol > 1.0 ? 1.0 : s->sink_vol, s->sink_muted,
                   s->hov_sink_sl || s->drag_target == 1);
    y += 30.0;

    if (s->nsinks == 0) {
        wl_draw_text(card, cr, "No output devices", x + 10.0, y + ROW_H * 0.5, 12.0, false, t->muted, WL_ALIGN_LEFT);
        y += ROW_H + 2.0;
    } else {
        for (int i = 0; i < s->nsinks; i++) {
            s->sink_row_y[i] = y;
            AudioNode *n = &s->sinks[i];
            bool hot = (s->hov_sink == i || s->kb_idx == i);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;
            wl_draw_status_dot(card, cr, x + 12.0, cy, n->is_default);
            wl_draw_text_ellipsis(card, cr, n->name, x + 24.0, cy, w - 32.0, 12.0, n->is_default,
                                  (n->is_default || hot) ? t->fg_bright : t->fg);
            y += ROW_H + 2.0;
        }
    }

    if (s->full) {
        /* Input (Mic) */
        y += 8.0;
        wl_draw_divider(card, cr, x, y, w);
        y += 12.0;

        double mhy = y + 10.0;
        wl_draw_text(card, cr, "Input", x + 2.0, mhy, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
        if (s->src_muted) snprintf(pct, sizeof(pct), "muted");
        else snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->src_vol * 100.0));
        wl_draw_text(card, cr, pct, x + w - 2.0, mhy, 11.5, !s->src_muted,
                     s->src_muted ? t->muted : (s->src_vol > 1.005 ? t->accent : t->fg), WL_ALIGN_RIGHT);
        y += 24.0;

        s->src_mu_x = x; s->src_mu_y = y; s->src_mu_w = 24.0; s->src_mu_h = 24.0;
        wl_draw_row_bg(card, cr, s->src_mu_x, s->src_mu_y, s->src_mu_w, s->src_mu_h, s->hov_src_mu);
        wl_draw_icon(card, cr, s->src_muted ? "󰍭" : "󰍬", s->src_mu_x + 12.0, y + 12.0, 13.5, false,
                     s->src_muted ? t->muted : t->fg_bright);

        s->src_sl_x = x + 30.0; s->src_sl_y = y; s->src_sl_w = w - 30.0; s->src_sl_h = 24.0;
        wl_draw_slider(card, cr, s->src_sl_x, s->src_sl_y, s->src_sl_w, s->src_sl_h,
                       s->src_vol > 1.0 ? 1.0 : s->src_vol, s->src_muted,
                       s->hov_src_sl || s->drag_target == 2);
        y += 30.0;

        if (s->nsources == 0) {
            wl_draw_text(card, cr, "No input devices", x + 10.0, y + ROW_H * 0.5, 12.0, false, t->muted, WL_ALIGN_LEFT);
            y += ROW_H + 2.0;
        } else {
            for (int i = 0; i < s->nsources; i++) {
                s->src_row_y[i] = y;
                AudioNode *n = &s->sources[i];
                bool hot = (s->hov_src == i || s->kb_idx == s->nsinks + i);
                wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                double cy = y + ROW_H * 0.5;
                wl_draw_status_dot(card, cr, x + 12.0, cy, n->is_default);
                wl_draw_text_ellipsis(card, cr, n->name, x + 24.0, cy, w - 32.0, 12.0, n->is_default,
                                      (n->is_default || hot) ? t->fg_bright : t->fg);
                y += ROW_H + 2.0;
            }
        }

        /* Applications */
        y += 8.0;
        wl_draw_divider(card, cr, x, y, w);
        y += 12.0;

        wl_draw_text(card, cr, "Applications", x + 2.0, y + 10.0, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
        y += 24.0;

        if (s->napps == 0) {
            wl_draw_text(card, cr, "No active streams", x + 10.0, y + 14.0, 11.5, false, t->muted, WL_ALIGN_LEFT);
            y += 28.0;
        } else {
            for (int i = 0; i < s->napps; i++) {
                AppStream *a = &s->apps[i];
                double cy = y + APP_H * 0.5;
                a->mu_x = x; a->mu_y = y + 5.0; a->mu_w = 24.0; a->mu_h = 24.0;
                wl_draw_row_bg(card, cr, a->mu_x, a->mu_y, a->mu_w, a->mu_h, s->hov_app_mu == i);
                wl_draw_icon(card, cr, a->muted ? "󰖁" : "󰕾", a->mu_x + 12.0, cy, 12.5, false,
                             a->muted ? t->muted : t->fg);

                wl_draw_text_ellipsis(card, cr, a->name, x + 28.0, cy, 132.0, 12.0, false,
                                      a->muted ? t->muted : t->fg_bright);

                a->sl_x = x + 168.0; a->sl_y = y + 5.0; a->sl_w = w - 214.0; a->sl_h = 24.0;
                wl_draw_slider(card, cr, a->sl_x, a->sl_y, a->sl_w, a->sl_h,
                               a->vol > 1.0 ? 1.0 : a->vol, a->muted,
                               s->hov_app_sl == i || s->drag_target == 100 + i);

                char ap[12];
                if (a->muted) snprintf(ap, sizeof(ap), "mute");
                else snprintf(ap, sizeof(ap), "%d%%", (int)llround(a->vol * 100.0));
                wl_draw_text(card, cr, ap, x + w - 2.0, cy, 11.0, false,
                             a->muted ? t->muted : (a->vol > 1.005 ? t->accent : t->fg), WL_ALIGN_RIGHT);
                y += APP_H;
            }
        }
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->body_y, s->body_h, s->scroll_y, s->max_scroll);
}

static void apply_drag(AudioState *s, double cx, bool force) {
    double now = wl_now_ms();
    bool send = force || (now - s->last_cmd_ms >= 30.0);
    if (s->drag_target == 1) {
        double f = wl_slider_frac_from_x(cx, s->sink_sl_x, s->sink_sl_w);
        s->sink_vol = f; s->sink_muted = false;
        if (send) { set_wpctl_vol("@DEFAULT_AUDIO_SINK@", f); s->last_cmd_ms = now; }
    } else if (s->drag_target == 2) {
        double f = wl_slider_frac_from_x(cx, s->src_sl_x, s->src_sl_w);
        s->src_vol = f; s->src_muted = false;
        if (send) { set_wpctl_vol("@DEFAULT_AUDIO_SOURCE@", f); s->last_cmd_ms = now; }
    } else if (s->drag_target >= 100 && s->drag_target < 100 + s->napps) {
        AppStream *a = &s->apps[s->drag_target - 100];
        double f = wl_slider_frac_from_x(cx, a->sl_x, a->sl_w);
        a->vol = f; a->muted = false;
        if (send) { set_app_vol(a->id, f); s->last_cmd_ms = now; }
    }
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    AudioState *s = (AudioState *)ud;
    if (s->drag_target != 0) {
        apply_drag(s, cx, false);
        wl_card_redraw(card);
        return true;
    }

    int o_sk = s->hov_sink, o_sr = s->hov_src, o_asl = s->hov_app_sl, o_amu = s->hov_app_mu;
    bool o1 = s->hov_sink_sl, o2 = s->hov_sink_mu, o3 = s->hov_src_sl, o4 = s->hov_src_mu;
    bool o5 = s->hov_eq, o6 = s->hov_mode;

    s->hov_sink = -1; s->hov_src = -1; s->hov_app_sl = -1; s->hov_app_mu = -1;
    s->hov_sink_sl = s->hov_sink_mu = s->hov_src_sl = s->hov_src_mu = false;
    s->hov_eq   = hit(cx, cy, s->eq_x, s->eq_y, BTN_SZ, BTN_SZ);
    s->hov_mode = hit(cx, cy, s->mode_x, s->mode_y, BTN_SZ, BTN_SZ);

    if (cy >= s->body_y && cy <= s->body_y + s->body_h) {
        s->hov_sink_sl = hit(cx, cy, s->sink_sl_x - 4, s->sink_sl_y, s->sink_sl_w + 8, s->sink_sl_h);
        s->hov_sink_mu = hit(cx, cy, s->sink_mu_x, s->sink_mu_y, s->sink_mu_w, s->sink_mu_h);
        if (cx >= PAD_X && cx <= card->card_w - PAD_X) {
            for (int i = 0; i < s->nsinks; i++) {
                if (cy >= s->sink_row_y[i] && cy <= s->sink_row_y[i] + ROW_H) { s->hov_sink = i; break; }
            }
        }
        if (s->full) {
            s->hov_src_sl = hit(cx, cy, s->src_sl_x - 4, s->src_sl_y, s->src_sl_w + 8, s->src_sl_h);
            s->hov_src_mu = hit(cx, cy, s->src_mu_x, s->src_mu_y, s->src_mu_w, s->src_mu_h);
            if (cx >= PAD_X && cx <= card->card_w - PAD_X) {
                for (int i = 0; i < s->nsources; i++) {
                    if (cy >= s->src_row_y[i] && cy <= s->src_row_y[i] + ROW_H) { s->hov_src = i; break; }
                }
            }
            for (int i = 0; i < s->napps; i++) {
                AppStream *a = &s->apps[i];
                if (hit(cx, cy, a->sl_x - 4, a->sl_y, a->sl_w + 8, a->sl_h)) s->hov_app_sl = i;
                if (hit(cx, cy, a->mu_x, a->mu_y, a->mu_w, a->mu_h)) s->hov_app_mu = i;
            }
        }
    }

    if (s->hov_sink >= 0 || s->hov_src >= 0) s->kb_idx = -1;

    if (o_sk != s->hov_sink || o_sr != s->hov_src || o_asl != s->hov_app_sl || o_amu != s->hov_app_mu ||
        o1 != s->hov_sink_sl || o2 != s->hov_sink_mu || o3 != s->hov_src_sl || o4 != s->hov_src_mu ||
        o5 != s->hov_eq || o6 != s->hov_mode) {
        wl_card_redraw(card);
    }

    return s->hov_sink >= 0 || s->hov_src >= 0 || s->hov_app_sl >= 0 || s->hov_app_mu >= 0 ||
           s->hov_sink_sl || s->hov_sink_mu || s->hov_src_sl || s->hov_src_mu ||
           s->hov_eq || s->hov_mode;
}

static void open_pweq(WlCard *card) {
    const char *home = getenv("HOME");
    char bin[PATH_MAX];
    snprintf(bin, sizeof(bin), "%s/.local/bin/eqpick", home ? home : ".");
    char *argv[] = { bin, NULL };
    launch_detached(argv);
    wl_card_quit(card);
}

static void toggle_full(WlCard *card, AudioState *s) {
    s->full = !s->full;
    s->scroll_y = 0.0;
    s->kb_idx = -1;
    refresh_wpctl(s);
    refresh_apps(s);
    sync_size(card, s);
}

static void activate_sink(WlCard *card, AudioState *s, int idx) {
    if (idx < 0 || idx >= s->nsinks) return;
    char idb[16];
    snprintf(idb, sizeof(idb), "%d", s->sinks[idx].id);
    char *argv[] = { "wpctl", "set-default", idb, NULL };
    run_bg(argv);
    for (int i = 0; i < s->nsinks; i++) s->sinks[i].is_default = (i == idx);
    s->sink_vol = s->sinks[idx].vol;
    s->sink_muted = s->sinks[idx].muted;
    wl_card_redraw(card);
}

static void activate_source(WlCard *card, AudioState *s, int idx) {
    if (idx < 0 || idx >= s->nsources) return;
    char idb[16];
    snprintf(idb, sizeof(idb), "%d", s->sources[idx].id);
    char *argv[] = { "wpctl", "set-default", idb, NULL };
    run_bg(argv);
    for (int i = 0; i < s->nsources; i++) s->sources[i].is_default = (i == idx);
    s->src_vol = s->sources[idx].vol;
    s->src_muted = s->sources[idx].muted;
    wl_card_redraw(card);
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cy;
    AudioState *s = (AudioState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->hov_mode) { toggle_full(card, s); return; }
    if (s->hov_eq)   { open_pweq(card); return; }

    if (s->hov_sink_mu) {
        char *argv[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL };
        run_bg(argv);
        s->sink_muted = !s->sink_muted;
        wl_card_redraw(card);
        return;
    }
    if (s->hov_sink_sl) {
        s->drag_target = 1;
        apply_drag(s, cx, true);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_sink >= 0) { activate_sink(card, s, s->hov_sink); return; }

    if (s->full) {
        if (s->hov_src_mu) {
            char *argv[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle", NULL };
            run_bg(argv);
            s->src_muted = !s->src_muted;
            wl_card_redraw(card);
            return;
        }
        if (s->hov_src_sl) {
            s->drag_target = 2;
            apply_drag(s, cx, true);
            wl_card_redraw(card);
            return;
        }
        if (s->hov_src >= 0) { activate_source(card, s, s->hov_src); return; }
        if (s->hov_app_mu >= 0 && s->hov_app_mu < s->napps) {
            AppStream *a = &s->apps[s->hov_app_mu];
            char idb[16];
            snprintf(idb, sizeof(idb), "%d", a->id);
            char *argv[] = { "pactl", "set-sink-input-mute", idb, "toggle", NULL };
            run_bg(argv);
            a->muted = !a->muted;
            wl_card_redraw(card);
            return;
        }
        if (s->hov_app_sl >= 0 && s->hov_app_sl < s->napps) {
            s->drag_target = 100 + s->hov_app_sl;
            apply_drag(s, cx, true);
            wl_card_redraw(card);
            return;
        }
    }
}

static void cb_release(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cy; (void)btn;
    AudioState *s = (AudioState *)ud;
    if (s->drag_target != 0) {
        apply_drag(s, cx, true);
        s->drag_target = 0;
        wl_card_redraw(card);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    AudioState *s = (AudioState *)ud;
    double delta = (dy < 0) ? 0.05 : -0.05;
    if (s->hov_sink_sl) {
        s->sink_vol += delta;
        if (s->sink_vol < 0.0) s->sink_vol = 0.0;
        if (s->sink_vol > 1.5) s->sink_vol = 1.5;
        s->sink_muted = false;
        set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol);
    } else if (s->full && s->hov_src_sl) {
        s->src_vol += delta;
        if (s->src_vol < 0.0) s->src_vol = 0.0;
        if (s->src_vol > 1.5) s->src_vol = 1.5;
        s->src_muted = false;
        set_wpctl_vol("@DEFAULT_AUDIO_SOURCE@", s->src_vol);
    } else if (s->full && s->hov_app_sl >= 0 && s->hov_app_sl < s->napps) {
        AppStream *a = &s->apps[s->hov_app_sl];
        a->vol += delta;
        if (a->vol < 0.0) a->vol = 0.0;
        if (a->vol > 1.5) a->vol = 1.5;
        a->muted = false;
        set_app_vol(a->id, a->vol);
    } else if (s->max_scroll > 0.5) {
        s->scroll_y += dy * 2.5;
        if (s->scroll_y < 0.0) s->scroll_y = 0.0;
        if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    } else {
        s->sink_vol += delta;
        if (s->sink_vol < 0.0) s->sink_vol = 0.0;
        if (s->sink_vol > 1.5) s->sink_vol = 1.5;
        s->sink_muted = false;
        set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol);
    }
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    AudioState *s = (AudioState *)ud;
    int tot = total_kb_rows(s);
    switch (sym) {
        case XKB_KEY_Escape:
        case XKB_KEY_q:
            wl_card_quit(card);
            return;
        case XKB_KEY_Tab:
            toggle_full(card, s);
            return;
        case XKB_KEY_e:
            open_pweq(card);
            return;
        case XKB_KEY_m: {
            char *argv[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL };
            run_bg(argv);
            s->sink_muted = !s->sink_muted;
            wl_card_redraw(card);
            return;
        }
        case XKB_KEY_Down:
        case XKB_KEY_j:
            if (tot > 0) { s->kb_idx = (s->kb_idx + 1) % tot; s->hov_sink = -1; s->hov_src = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Up:
        case XKB_KEY_k:
            if (tot > 0) { s->kb_idx = (s->kb_idx <= 0) ? (tot - 1) : (s->kb_idx - 1); s->hov_sink = -1; s->hov_src = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
        case XKB_KEY_space:
            if (s->kb_idx >= 0 && s->kb_idx < s->nsinks) activate_sink(card, s, s->kb_idx);
            else if (s->full && s->kb_idx >= s->nsinks && s->kb_idx < tot) activate_source(card, s, s->kb_idx - s->nsinks);
            return;
        case XKB_KEY_Left:
        case XKB_KEY_minus:
            s->sink_vol -= 0.05;
            if (s->sink_vol < 0.0) s->sink_vol = 0.0;
            s->sink_muted = false;
            set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol);
            wl_card_redraw(card);
            return;
        case XKB_KEY_Right:
        case XKB_KEY_plus:
        case XKB_KEY_equal:
            s->sink_vol += 0.05;
            if (s->sink_vol > 1.5) s->sink_vol = 1.5;
            s->sink_muted = false;
            set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol);
            wl_card_redraw(card);
            return;
        default:
            break;
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool full = false, bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--full") == 0) full = true;
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
    }

    AudioState s;
    memset(&s, 0, sizeof(s));
    s.full = full;
    s.kb_idx = -1;
    s.hov_sink = -1; s.hov_src = -1; s.hov_app_sl = -1; s.hov_app_mu = -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "audiopick";
    card.mode_tag   = full ? "full" : "compact";
    card.anchor     = full ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    card.top_offset = 32.0;
    card.card_w     = full ? FULL_W : COMPACT_W;
    card.card_h     = 140.0;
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
