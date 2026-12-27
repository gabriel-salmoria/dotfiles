/*
 * wllinkpick — Pure-Wayland Phone Link popover built on wl_card.h
 *
 * Strictly obeys DESIGN.md:
 *   - 312px width, 14px PAD_X, 12px PAD_TOP/BOT, 24px header, 32px row cadence
 *   - Single opaque #09090b plane, full-bleed 1px #27272a hairlines, zero nested boxes
 *   - Rose #f472b6 accent ONLY on active live stream switches (Mic, Camera, Audio Relay)
 *   - Flat neutral #1c1c22 active preset pills (Back/Front, 720p/1080p, 30/60)
 *   - 2-step inline confirmation for destructive Forget / Unpair
 *   - Zero idle RAM when closed (spawns from wlbar click with WL_ANCHOR_X)
 */

#define _GNU_SOURCE
#include "wl_card.h"
#include "qr.h"
#include <sys/wait.h>

#define CARD_W  312.0
#define PAD_X   14.0
#define PAD_TOP 12.0
#define PAD_BOT 12.0
#define HDR_H   24.0
#define ROW_H   32.0

typedef struct {
    bool connected;
    char peer_name[64];
    char transport[16];
    int battery;
    bool charging;
    int rtt_ms;
    bool mic;
    bool relay;
    bool cam;
    int cam_dev;
    int cam_w;
    int cam_h;
    int cam_fps;
    int cam_lens;  /* 0=Back, 1=Front */
    int cam_torch; /* 0=Off, 1=On */

    bool pairing;
    int pair_ttl;
    char pair_pin[16];
    char pair_host[64];
    int pair_port;
    char pair_uri[256];
    int paired_count;
} LinkStatus;

typedef struct {
    LinkStatus st;
    QrCode qr;
    bool has_qr;
    char qr_cached_uri[256];

    bool force_pair_view;
    bool center;
    bool confirm_unpair;
    double last_poll_ms;

    /* Interactive geometry (connected view) */
    double sw_row_y[3]; /* 0=Mic, 1=Camera, 2=Audio Relay */
    double sw_x;
    double torch_x, torch_y;

    double lens_y, lens_px[2], lens_pw[2];
    double res_y, res_px[2], res_pw[2];
    double fps_y, fps_px[2], fps_pw[2];

    double send_y;
    double clip_y;
    double foot_y, pair_bx, pair_bw, disc_bx, disc_bw, unpair_bx, unpair_bw;

    /* Pairing view geometry */
    double back_x, back_y, back_w;

    /* Hover state */
    int hov_sw;    /* -1 or 0..2 */
    bool hov_torch;
    int hov_lens;  /* -1 or 0..1 */
    int hov_res;   /* -1 or 0..1 */
    int hov_fps;   /* -1 or 0..1 */
    bool hov_send;
    bool hov_clip;
    bool hov_pair;
    bool hov_disc;
    bool hov_unpair;
    bool hov_back;
} PickState;

/* ---------- Daemon IPC ---------- */

static void get_sock_path(char *out, size_t sz) {
    const char *env = getenv("WLLINK_SOCK");
    if (env && env[0]) { snprintf(out, sz, "%s", env); return; }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) snprintf(out, sz, "%s/wllink.sock", rt);
    else snprintf(out, sz, "/tmp/wllink-%u.sock", (unsigned)getuid());
}

static bool ipc_query(const char *cmd, char *resp, size_t resp_sz) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_un sun = {0};
    sun.sun_family = AF_UNIX;
    get_sock_path(sun.sun_path, sizeof(sun.sun_path));

    struct timeval tv = { .tv_sec = 0, .tv_usec = 300000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
        close(fd);
        return false;
    }
    size_t clen = strlen(cmd);
    if (send(fd, cmd, clen, MSG_NOSIGNAL) != (ssize_t)clen) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got + 1 < resp_sz) {
        ssize_t n = recv(fd, resp + got, resp_sz - 1 - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    resp[got] = '\0';
    close(fd);
    return got > 0;
}

static void parse_status(const char *txt, LinkStatus *st) {
    memset(st, 0, sizeof(*st));
    st->battery = -1;
    st->rtt_ms = -1;
    st->cam_dev = -1;
    st->cam_w = 1280;
    st->cam_h = 720;
    st->cam_fps = 30;
    snprintf(st->transport, sizeof(st->transport), "none");

    const char *p = txt;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[320];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            const char *k = line;
            const char *v = eq + 1;
            if (strcmp(k, "connected") == 0) st->connected = (atoi(v) != 0);
            else if (strcmp(k, "peer_name") == 0) snprintf(st->peer_name, sizeof(st->peer_name), "%s", v);
            else if (strcmp(k, "transport") == 0) snprintf(st->transport, sizeof(st->transport), "%s", v);
            else if (strcmp(k, "battery") == 0) st->battery = atoi(v);
            else if (strcmp(k, "charging") == 0) st->charging = (atoi(v) != 0);
            else if (strcmp(k, "rtt_ms") == 0) st->rtt_ms = atoi(v);
            else if (strcmp(k, "mic") == 0) st->mic = (atoi(v) != 0);
            else if (strcmp(k, "relay") == 0) st->relay = (atoi(v) != 0);
            else if (strcmp(k, "cam") == 0) st->cam = (atoi(v) != 0);
            else if (strcmp(k, "cam_dev") == 0) st->cam_dev = atoi(v);
            else if (strcmp(k, "cam_w") == 0) st->cam_w = atoi(v);
            else if (strcmp(k, "cam_h") == 0) st->cam_h = atoi(v);
            else if (strcmp(k, "cam_fps") == 0) st->cam_fps = atoi(v);
            else if (strcmp(k, "cam_lens") == 0) st->cam_lens = atoi(v);
            else if (strcmp(k, "cam_torch") == 0) st->cam_torch = atoi(v);
            else if (strcmp(k, "pairing") == 0) st->pairing = (atoi(v) != 0);
            else if (strcmp(k, "pair_ttl") == 0) st->pair_ttl = atoi(v);
            else if (strcmp(k, "pair_pin") == 0) snprintf(st->pair_pin, sizeof(st->pair_pin), "%s", v);
            else if (strcmp(k, "pair_host") == 0) snprintf(st->pair_host, sizeof(st->pair_host), "%s", v);
            else if (strcmp(k, "pair_port") == 0) st->pair_port = atoi(v);
            else if (strcmp(k, "pair_uri") == 0) snprintf(st->pair_uri, sizeof(st->pair_uri), "%s", v);
            else if (strcmp(k, "paired_count") == 0) st->paired_count = atoi(v);
        }
        p = nl ? nl + 1 : NULL;
    }
}

static void refresh_qr(PickState *s) {
    if (!s->st.pair_uri[0]) {
        s->has_qr = false;
        s->qr_cached_uri[0] = '\0';
        return;
    }
    if (strcmp(s->st.pair_uri, s->qr_cached_uri) == 0 && s->has_qr) return;
    s->has_qr = qr_encode_text(s->st.pair_uri, &s->qr);
    if (s->has_qr) snprintf(s->qr_cached_uri, sizeof(s->qr_cached_uri), "%s", s->st.pair_uri);
}

static void fetch_status(PickState *s, bool auto_pair_if_disconnected) {
    char resp[2048];
    if (!ipc_query("STATUS\n", resp, sizeof(resp))) return;
    bool was_conn = s->st.connected;
    parse_status(resp, &s->st);
    if (!was_conn && s->st.connected) {
        s->force_pair_view = false;
        s->confirm_unpair = false;
    }
    if (auto_pair_if_disconnected && (!s->st.connected || s->force_pair_view) && !s->st.pairing) {
        if (ipc_query("PAIR\n", resp, sizeof(resp))) parse_status(resp, &s->st);
    }
    refresh_qr(s);
}

static void send_files_chooser(void) {
    /* Detached helper: open wlfm --chooser multi with absolute ~/.local/bin paths (wlbar PATH omits ~/.local/bin) */
    pid_t p1 = fork();
    if (p1 == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            execlp("sh", "sh", "-c",
                   "files=\"$(\"$HOME/.local/bin/wlfm\" --chooser multi --title 'Send to Phone' --accept 'Send' 2>/dev/null)\"; "
                   "[ -n \"$files\" ] && printf '%s\\n' \"$files\" | while IFS= read -r f; do "
                   "[ -n \"$f\" ] && \"$HOME/.local/bin/wllink-ctl\" send \"$f\"; done",
                   (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p1 > 0) {
        waitpid(p1, NULL, WNOHANG);
    }
}

/* ---------- Layout ---------- */

static bool showing_pair_view(const PickState *s) {
    return (!s->st.connected || s->force_pair_view);
}

static double calc_card_height(const PickState *s) {
    if (showing_pair_view(s)) {
        /* Header + div + QR (188px) + gap + PIN row (24) + Address row (24) + optional forget row */
        double h = PAD_TOP + HDR_H + 10.0 + 188.0 + 12.0 + 24.0 + 22.0 + PAD_BOT;
        if (!s->st.connected && s->st.paired_count > 0) h += 12.0 + ROW_H;
        return h;
    }
    /* Connected view:
     * Header (24) + div (12) + 3 switches (3*34) + div (12) + 3 cam presets (3*34) + div (12) + Send File + Send Clip + bottom actions + pad */
    return PAD_TOP + HDR_H + 12.0
         + 3.0 * (ROW_H + 2.0)
         + 12.0 + 3.0 * (ROW_H + 2.0)
         + 12.0 + 2.0 * (ROW_H + 2.0) + 2.0 + 26.0 + PAD_BOT;
}

static void sync_size(WlCard *card, PickState *s) {
    card->anchor = s->center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    wl_card_set_size(card, CARD_W, calc_card_height(s));
}

/* ---------- Preset Row Helper (Matches popover_display.png 1:1) ---------- */

static void draw_preset_row(WlCard *card, cairo_t *cr, const char *label,
                            const char *const opts[], int nopts, int active_idx, int hov_idx,
                            double x, double w, double y, double out_px[], double out_pw[]) {
    const WlTheme *t = &card->theme;
    double cy = y + ROW_H * 0.5;
    wl_draw_text(card, cr, label, x, cy, 12.5, false, t->fg, WL_ALIGN_LEFT);

    /* Measure pills right-to-left for exact right-column alignment */
    double widths[4];
    double gap = 6.0;
    double total_w = 0.0;
    wl_select_font(card, cr, 11.5, true);
    for (int i = 0; i < nopts; i++) {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, opts[i], &ext);
        widths[i] = ceil(ext.x_advance) + 18.0;
        if (widths[i] < 42.0) widths[i] = 42.0;
        total_w += widths[i];
        if (i + 1 < nopts) total_w += gap;
    }

    double px = x + w - total_w;
    double ph = 24.0;
    double py = cy - ph * 0.5;
    for (int i = 0; i < nopts; i++) {
        bool act = (i == active_idx);
        bool hov = (i == hov_idx);
        out_px[i] = px;
        out_pw[i] = widths[i];
        if (act || hov) {
            wl_rounded_rect(cr, px, py, widths[i], ph, t->inner_radius);
            wl_set_color(cr, t->surface_hover);
            cairo_fill(cr);
        }
        WlColor col = act ? t->fg_bright : (hov ? t->fg : t->muted);
        wl_draw_text(card, cr, opts[i], px + widths[i] * 0.5, cy, 11.5, act, col, WL_ALIGN_CENTER);
        px += widths[i] + gap;
    }
}

/* ---------- Drawing ---------- */

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    PickState *s = (PickState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double y = PAD_TOP;

    if (showing_pair_view(s)) {
        double hy = y + HDR_H * 0.5;
        if (s->st.connected) {
            /* Back to connected controls */
            s->back_x = x - 4.0;
            s->back_y = y;
            s->back_w = 56.0;
            if (s->hov_back) {
                wl_rounded_rect(cr, s->back_x, y, s->back_w, HDR_H, t->inner_radius);
                wl_set_color(cr, t->surface_hover);
                cairo_fill(cr);
            }
            wl_draw_text(card, cr, "← Back", x + 2.0, hy, 12.0, false,
                         s->hov_back ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
        } else {
            wl_draw_text(card, cr, "Phone Link", x, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        }

        if (s->st.pairing && s->st.pair_ttl > 0) {
            char ttl[16];
            snprintf(ttl, sizeof(ttl), "%ds", s->st.pair_ttl);
            wl_draw_text(card, cr, ttl, x + w, hy, 11.5, false, t->muted, WL_ALIGN_RIGHT);
        }
        y += HDR_H + 5.0;
        wl_draw_divider(card, cr, 0, y, card->card_w);
        y += 11.0;

        /* Crisp QR box: integer module pixel size so every phone camera locks on instantly */
        double qr_box = 180.0;
        double qx = floor((card->card_w - qr_box) * 0.5);
        double qy = floor(y);
        wl_rounded_rect(cr, qx, qy, qr_box, qr_box, t->inner_radius);
        wl_set_color(cr, t->fg_bright);
        cairo_fill(cr);

        if (s->has_qr && s->qr.size > 0) {
            int n = s->qr.size;
            double inner = qr_box - 16.0; /* crisp quiet zone */
            double mod = floor(inner / (double)n);
            if (mod < 2.0) mod = inner / (double)n;
            double grid_w = mod * (double)n;
            double ox = floor(qx + (qr_box - grid_w) * 0.5);
            double oy = floor(qy + (qr_box - grid_w) * 0.5);
            wl_set_color(cr, t->bg);
            for (int r = 0; r < n; r++) {
                for (int c = 0; c < n; c++) {
                    if (qr_get(&s->qr, c, r)) {
                        cairo_rectangle(cr, ox + c * mod, oy + r * mod, mod, mod);
                    }
                }
            }
            cairo_fill(cr);
        } else {
            wl_draw_text(card, cr, "Daemon offline", card->card_w * 0.5, qy + qr_box * 0.5,
                         11.5, false, t->bg, WL_ALIGN_CENTER);
        }
        y += qr_box + 14.0;

        /* Formatted 6-digit PIN + LAN Address (clean left/right column alignment) */
        char pin_fmt[16] = "—";
        if (strlen(s->st.pair_pin) == 6) {
            snprintf(pin_fmt, sizeof(pin_fmt), "%.3s %.3s", s->st.pair_pin, s->st.pair_pin + 3);
        }
        wl_draw_text(card, cr, "PIN", x, y + 10.0, 11.5, false, t->muted, WL_ALIGN_LEFT);
        wl_draw_text(card, cr, pin_fmt, x + w, y + 10.0, 13.0, true, t->fg_bright, WL_ALIGN_RIGHT);
        y += 24.0;

        char addr[96];
        snprintf(addr, sizeof(addr), "%s:%d",
                 s->st.pair_host[0] ? s->st.pair_host : "127.0.0.1",
                 s->st.pair_port > 0 ? s->st.pair_port : 51820);
        wl_draw_text(card, cr, "Address", x, y + 10.0, 11.5, false, t->muted, WL_ALIGN_LEFT);
        wl_select_font(card, cr, 11.5, false);
        cairo_text_extents_t aext;
        cairo_text_extents(cr, addr, &aext);
        if (aext.x_advance <= w - 70.0) {
            wl_draw_text(card, cr, addr, x + w, y + 10.0, 11.5, false, t->fg, WL_ALIGN_RIGHT);
        } else {
            wl_draw_text_ellipsis(card, cr, addr, x + 70.0, y + 10.0, w - 70.0, 11.5, false, t->fg);
        }
        y += 22.0;

        if (!s->st.connected && s->st.paired_count > 0) {
            y += 6.0;
            wl_draw_divider(card, cr, 0, y, card->card_w);
            y += 6.0;
            s->foot_y = y;
            const char *lbl = s->confirm_unpair ? "Confirm forget?" : "Forget paired phone";
            s->unpair_bx = x - 4.0;
            s->unpair_bw = w + 8.0;
            if (s->hov_unpair || s->confirm_unpair) {
                wl_draw_row_bg(card, cr, s->unpair_bx, y, s->unpair_bw, ROW_H, true);
            }
            WlColor c = s->confirm_unpair ? t->warn : (s->hov_unpair ? t->fg_bright : t->muted);
            wl_draw_text(card, cr, lbl, card->card_w * 0.5, y + ROW_H * 0.5, 11.5,
                         s->confirm_unpair, c, WL_ALIGN_CENTER);
        }
        return;
    }

    /* ---------- Connected View ---------- */
    double hy = y + HDR_H * 0.5;
    char meta[48];
    const char *tr_lbl = (strcmp(s->st.transport, "usb") == 0) ? "USB" : "Wi-Fi";
    if (s->st.battery >= 0) {
        snprintf(meta, sizeof(meta), "%d%%%s · %s", s->st.battery, s->st.charging ? "+" : "", tr_lbl);
    } else {
        snprintf(meta, sizeof(meta), "%s", tr_lbl);
    }

    wl_select_font(card, cr, 11.5, false);
    cairo_text_extents_t mext;
    cairo_text_extents(cr, meta, &mext);
    double name_max_w = w - mext.x_advance - 12.0;
    const char *pname = s->st.peer_name[0] ? s->st.peer_name : "Android Phone";
    wl_draw_text_ellipsis(card, cr, pname, x, hy, name_max_w, 13.0, true, t->fg_bright);
    wl_draw_text(card, cr, meta, x + w, hy, 11.5, false, t->muted, WL_ALIGN_RIGHT);
    y += HDR_H + 6.0;

    wl_draw_divider(card, cr, 0, y, card->card_w);
    y += 6.0;

    /* 3 Stream Switches (exact same quiet rhythm as Keep Awake in popover_display.png) */
    static const char *SW_LABELS[3] = { "Phone Mic", "Phone Camera", "Audio Relay" };
    bool sw_vals[3] = { s->st.mic, s->st.cam, s->st.relay };
    s->sw_x = x + w - 28.0;

    for (int i = 0; i < 3; i++) {
        s->sw_row_y[i] = y;
        double cy = y + ROW_H * 0.5;
        WlColor lcol = sw_vals[i] ? t->fg_bright : (s->hov_sw == i ? t->fg_bright : t->fg);
        wl_draw_text(card, cr, SW_LABELS[i], x, cy, 12.5, false, lcol, WL_ALIGN_LEFT);

        /* Quiet inline Torch icon next to Phone Camera switch when camera is active on Back lens */
        if (i == 1 && s->st.cam && s->st.cam_lens == 0) {
            s->torch_x = s->sw_x - 30.0;
            s->torch_y = cy - 12.0;
            wl_draw_icon_btn(card, cr, "󰛨", s->torch_x, s->torch_y, 24.0, 13.0,
                             s->hov_torch, s->st.cam_torch != 0);
        } else if (i == 1) {
            s->torch_x = -100.0;
        }

        wl_draw_switch(card, cr, s->sw_x, cy - 7.5, sw_vals[i], s->hov_sw == i);
        y += ROW_H + 2.0;
    }

    y += 4.0;
    wl_draw_divider(card, cr, 0, y, card->card_w);
    y += 6.0;

    /* 3 Fixed Camera Preset Rows (flat neutral active fill, zero layout shift!) */
    static const char *LENS_OPTS[2] = { "Back", "Front" };
    static const char *RES_OPTS[2]  = { "720p", "1080p" };
    static const char *FPS_OPTS[2]  = { "30",   "60"    };

    s->lens_y = y;
    draw_preset_row(card, cr, "Lens", LENS_OPTS, 2, (s->st.cam_lens == 1) ? 1 : 0, s->hov_lens,
                    x, w, y, s->lens_px, s->lens_pw);
    y += ROW_H + 2.0;

    s->res_y = y;
    draw_preset_row(card, cr, "Resolution", RES_OPTS, 2, (s->st.cam_w >= 1920) ? 1 : 0, s->hov_res,
                    x, w, y, s->res_px, s->res_pw);
    y += ROW_H + 2.0;

    s->fps_y = y;
    draw_preset_row(card, cr, "Frame rate", FPS_OPTS, 2, (s->st.cam_fps >= 60) ? 1 : 0, s->hov_fps,
                    x, w, y, s->fps_px, s->fps_pw);
    y += ROW_H + 2.0;

    y += 4.0;
    wl_draw_divider(card, cr, 0, y, card->card_w);
    y += 6.0;

    /* Send File… action row */
    s->send_y = y;
    wl_draw_row_bg(card, cr, x - 6.0, y, w + 12.0, ROW_H, s->hov_send);
    wl_draw_text(card, cr, "Send File…", x, y + ROW_H * 0.5, 12.5, false,
                 s->hov_send ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
    wl_draw_icon(card, cr, "󰁝", x + w - 8.0, y + ROW_H * 0.5, 13.0, false,
                 s->hov_send ? t->fg_bright : t->muted);
    y += ROW_H + 2.0;

    /* Send Clipboard action row */
    s->clip_y = y;
    wl_draw_row_bg(card, cr, x - 6.0, y, w + 12.0, ROW_H, s->hov_clip);
    wl_draw_text(card, cr, "Send Clipboard", x, y + ROW_H * 0.5, 12.5, false,
                 s->hov_clip ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
    wl_draw_icon(card, cr, "󰅍", x + w - 8.0, y + ROW_H * 0.5, 13.0, false,
                 s->hov_clip ? t->fg_bright : t->muted);
    y += ROW_H + 4.0;

    /* Quiet utility row: Pair new (left) · Disconnect (center) · 2-step Unpair (right) */
    s->foot_y = y;
    s->pair_bx = x - 6.0;
    s->pair_bw = 68.0;
    if (s->hov_pair) {
        wl_rounded_rect(cr, s->pair_bx, y, s->pair_bw, 24.0, t->inner_radius);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    wl_draw_text(card, cr, "Pair new", x, y + 12.0, 11.0, false,
                 s->hov_pair ? t->fg_bright : t->muted, WL_ALIGN_LEFT);

    s->disc_bw = 82.0;
    s->disc_bx = floor(card->card_w * 0.5 - s->disc_bw * 0.5);
    if (s->hov_disc) {
        wl_rounded_rect(cr, s->disc_bx, y, s->disc_bw, 24.0, t->inner_radius);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    wl_draw_text(card, cr, "Disconnect", card->card_w * 0.5, y + 12.0, 11.0, false,
                 s->hov_disc ? t->fg_bright : t->muted, WL_ALIGN_CENTER);

    const char *ulbl = s->confirm_unpair ? "Unpair?" : "Unpair";
    s->unpair_bw = s->confirm_unpair ? 66.0 : 56.0;
    s->unpair_bx = x + w - s->unpair_bw + 6.0;
    if (s->hov_unpair || s->confirm_unpair) {
        wl_rounded_rect(cr, s->unpair_bx, y, s->unpair_bw, 24.0, t->inner_radius);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    WlColor ucol = s->confirm_unpair ? t->warn : (s->hov_unpair ? t->fg_bright : t->muted);
    wl_draw_text(card, cr, ulbl, x + w, y + 12.0, 11.0, s->confirm_unpair, ucol, WL_ALIGN_RIGHT);
}

/* ---------- Interaction ---------- */

static int hit_preset(double cx, double cy, double row_y, const double px[], const double pw[], int n) {
    if (cy < row_y || cy > row_y + ROW_H) return -1;
    for (int i = 0; i < n; i++) {
        if (cx >= px[i] && cx <= px[i] + pw[i]) return i;
    }
    return -1;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    PickState *s = (PickState *)ud;
    int p_sw = s->hov_sw, p_lens = s->hov_lens, p_res = s->hov_res, p_fps = s->hov_fps;
    bool p_torch = s->hov_torch, p_send = s->hov_send, p_clip = s->hov_clip, p_pair = s->hov_pair;
    bool p_disc = s->hov_disc, p_unpair = s->hov_unpair, p_back = s->hov_back;

    s->hov_sw = -1; s->hov_lens = -1; s->hov_res = -1; s->hov_fps = -1;
    s->hov_torch = false; s->hov_send = false; s->hov_clip = false; s->hov_pair = false;
    s->hov_disc = false; s->hov_unpair = false; s->hov_back = false;

    if (showing_pair_view(s)) {
        if (s->st.connected && cx >= s->back_x && cx <= s->back_x + s->back_w &&
            cy >= s->back_y && cy <= s->back_y + HDR_H) {
            s->hov_back = true;
        }
        if (!s->st.connected && s->st.paired_count > 0 &&
            cx >= s->unpair_bx && cx <= s->unpair_bx + s->unpair_bw &&
            cy >= s->foot_y && cy <= s->foot_y + ROW_H) {
            s->hov_unpair = true;
        }
    } else {
        if (s->torch_x > 0 && cx >= s->torch_x && cx <= s->torch_x + 24.0 &&
            cy >= s->torch_y && cy <= s->torch_y + 24.0) {
            s->hov_torch = true;
        } else {
            for (int i = 0; i < 3; i++) {
                if (cx >= PAD_X && cx <= card->card_w - PAD_X &&
                    cy >= s->sw_row_y[i] && cy <= s->sw_row_y[i] + ROW_H) {
                    s->hov_sw = i;
                    break;
                }
            }
        }
        s->hov_lens = hit_preset(cx, cy, s->lens_y, s->lens_px, s->lens_pw, 2);
        s->hov_res  = hit_preset(cx, cy, s->res_y,  s->res_px,  s->res_pw,  2);
        s->hov_fps  = hit_preset(cx, cy, s->fps_y,  s->fps_px,  s->fps_pw,  2);
        if (cx >= PAD_X - 6.0 && cx <= card->card_w - PAD_X + 6.0 &&
            cy >= s->send_y && cy <= s->send_y + ROW_H) {
            s->hov_send = true;
        }
        if (cx >= PAD_X - 6.0 && cx <= card->card_w - PAD_X + 6.0 &&
            cy >= s->clip_y && cy <= s->clip_y + ROW_H) {
            s->hov_clip = true;
        }
        if (cy >= s->foot_y && cy <= s->foot_y + 24.0) {
            if (cx >= s->pair_bx && cx <= s->pair_bx + s->pair_bw) s->hov_pair = true;
            else if (cx >= s->disc_bx && cx <= s->disc_bx + s->disc_bw) s->hov_disc = true;
            else if (cx >= s->unpair_bx && cx <= s->unpair_bx + s->unpair_bw) s->hov_unpair = true;
        }
    }

    if (p_sw != s->hov_sw || p_lens != s->hov_lens || p_res != s->hov_res || p_fps != s->hov_fps ||
        p_torch != s->hov_torch || p_send != s->hov_send || p_clip != s->hov_clip || p_pair != s->hov_pair ||
        p_disc != s->hov_disc || p_unpair != s->hov_unpair || p_back != s->hov_back) {
        wl_card_redraw(card);
    }

    return (s->hov_sw >= 0 || s->hov_torch || s->hov_lens >= 0 || s->hov_res >= 0 ||
            s->hov_fps >= 0 || s->hov_send || s->hov_clip || s->hov_pair || s->hov_disc || s->hov_unpair || s->hov_back);
}

static void send_cam_cfg(PickState *s) {
    char cmd[128], resp[128];
    snprintf(cmd, sizeof(cmd), "CAM_CFG %d %d %d %d %d\n",
             s->st.cam_w, s->st.cam_h, s->st.cam_fps, s->st.cam_lens, s->st.cam_torch);
    ipc_query(cmd, resp, sizeof(resp));
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t button, void *ud) {
    if (button != BTN_LEFT) return;
    PickState *s = (PickState *)ud;
    cb_motion(card, cx, cy, ud);
    char resp[2048];

    if (showing_pair_view(s)) {
        if (s->hov_back && s->st.connected) {
            s->force_pair_view = false;
            ipc_query("PAIR_STOP\n", resp, sizeof(resp));
            sync_size(card, s);
            return;
        }
        if (s->hov_unpair && !s->st.connected && s->st.paired_count > 0) {
            if (!s->confirm_unpair) {
                s->confirm_unpair = true;
                wl_card_redraw(card);
            } else {
                s->confirm_unpair = false;
                ipc_query("UNPAIR\n", resp, sizeof(resp));
                fetch_status(s, true);
                sync_size(card, s);
            }
            return;
        }
        s->confirm_unpair = false;
        wl_card_redraw(card);
        return;
    }

    if (!s->hov_unpair && s->confirm_unpair) {
        s->confirm_unpair = false;
    }

    if (s->hov_torch && s->st.cam && s->st.cam_lens == 0) {
        s->st.cam_torch = !s->st.cam_torch;
        send_cam_cfg(s);
        wl_card_redraw(card);
        return;
    }

    if (s->hov_sw == 0) {
        ipc_query(s->st.mic ? "MIC 0\n" : "MIC 1\n", resp, sizeof(resp));
        fetch_status(s, false);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_sw == 1) {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "CAM %d %d %d %d %d %d\n",
                 s->st.cam ? 0 : 1, s->st.cam_w, s->st.cam_h,
                 s->st.cam_fps, s->st.cam_lens, s->st.cam_torch);
        ipc_query(cmd, resp, sizeof(resp));
        fetch_status(s, false);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_sw == 2) {
        ipc_query(s->st.relay ? "RELAY 0\n" : "RELAY 1\n", resp, sizeof(resp));
        fetch_status(s, false);
        wl_card_redraw(card);
        return;
    }

    if (s->hov_lens >= 0) {
        s->st.cam_lens = s->hov_lens;
        if (s->st.cam_lens != 0) s->st.cam_torch = 0;
        send_cam_cfg(s);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_res >= 0) {
        s->st.cam_w = (s->hov_res == 1) ? 1920 : 1280;
        s->st.cam_h = (s->hov_res == 1) ? 1080 : 720;
        send_cam_cfg(s);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_fps >= 0) {
        s->st.cam_fps = (s->hov_fps == 1) ? 60 : 30;
        send_cam_cfg(s);
        wl_card_redraw(card);
        return;
    }
    if (s->hov_send) {
        send_files_chooser();
        wl_card_quit(card);
        return;
    }
    if (s->hov_clip) {
        ipc_query("CLIP\n", resp, sizeof(resp));
        wl_card_quit(card);
        return;
    }
    if (s->hov_pair) {
        s->force_pair_view = true;
        fetch_status(s, true);
        sync_size(card, s);
        return;
    }
    if (s->hov_disc) {
        ipc_query("DISCONNECT\n", resp, sizeof(resp));
        wl_card_quit(card);
        return;
    }
    if (s->hov_unpair) {
        if (!s->confirm_unpair) {
            s->confirm_unpair = true;
            wl_card_redraw(card);
        } else {
            s->confirm_unpair = false;
            ipc_query("UNPAIR\n", resp, sizeof(resp));
            fetch_status(s, true);
            sync_size(card, s);
        }
        return;
    }
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    PickState *s = (PickState *)ud;
    if (sym == XKB_KEY_Escape) {
        if (s->force_pair_view && s->st.connected) {
            char resp[64];
            s->force_pair_view = false;
            ipc_query("PAIR_STOP\n", resp, sizeof(resp));
            sync_size(card, s);
            return;
        }
        wl_card_quit(card);
    }
}

static void cb_before_loop(WlCard *card, void *ud) {
    PickState *s = (PickState *)ud;
    fetch_status(s, true);
    s->last_poll_ms = wl_now_ms();
    card->tick_ms = 500;
    sync_size(card, s);
}

static void cb_tick(WlCard *card, void *ud) {
    PickState *s = (PickState *)ud;
    double now = wl_now_ms();
    if (now - s->last_poll_ms < 500.0) return;
    s->last_poll_ms = now;
    bool prev_pair = showing_pair_view(s);
    fetch_status(s, false);
    if (prev_pair != showing_pair_view(s)) sync_size(card, s);
    else wl_card_redraw(card);
}

/* ---------- Offscreen PNG Renderer for Gate A / Gate B Visual Verification ---------- */

static int render_shot(const char *out_png, const char *mode) {
    WlCard card;
    memset(&card, 0, sizeof(card));
    wl_theme_load(&card.theme);
    card.scale_num = 240; /* crisp 2x HiDPI capture */
    card.anchor = WL_ANCHOR_TOP_CURSOR;

    FT_Init_FreeType(&card.ft_lib);
    if (FT_New_Face(card.ft_lib, card.theme.font_bold, 0, &card.ft_bold) == 0)
        card.font_bold = cairo_ft_font_face_create_for_ft_face(card.ft_bold, 0);
    if (FT_New_Face(card.ft_lib, card.theme.font_regular, 0, &card.ft_reg) == 0)
        card.font_reg = cairo_ft_font_face_create_for_ft_face(card.ft_reg, 0);

    PickState s;
    memset(&s, 0, sizeof(s));
    s.hov_sw = -1; s.hov_lens = -1; s.hov_res = -1; s.hov_fps = -1;

    if (mode && strcmp(mode, "pair") == 0) {
        s.st.connected = false;
        s.st.pairing = true;
        s.st.pair_ttl = 114;
        s.st.paired_count = 1;
        snprintf(s.st.pair_pin, sizeof(s.st.pair_pin), "482910");
        snprintf(s.st.pair_host, sizeof(s.st.pair_host), "192.168.1.42");
        s.st.pair_port = 51820;
        snprintf(s.st.pair_uri, sizeof(s.st.pair_uri),
                 "wllink://v1/192.168.1.42:51820/ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijk012345/482910");
        refresh_qr(&s);
    } else {
        s.st.connected = true;
        snprintf(s.st.peer_name, sizeof(s.st.peer_name), "Pixel 8");
        snprintf(s.st.transport, sizeof(s.st.transport), "usb");
        s.st.battery = 84;
        s.st.charging = true;
        s.st.mic = true;
        s.st.cam = true;
        s.st.relay = false;
        s.st.cam_w = 1920;
        s.st.cam_h = 1080;
        s.st.cam_fps = 60;
        s.st.cam_lens = 0;
        s.st.cam_torch = 0;
    }

    card.card_w = CARD_W;
    card.card_h = calc_card_height(&s);
    double pad = 12.0;
    double scale = 2.0;
    int pw = (int)((card.card_w + 2.0 * pad) * scale);
    int ph = (int)((card.card_h + 2.0 * pad) * scale);

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    /* Neutral dark desktop backdrop around card */
    cairo_set_source_rgb(cr, 0.02, 0.02, 0.03);
    cairo_paint(cr);

    cairo_translate(cr, pad, pad);
    double r = card.theme.popover_radius;
    wl_rounded_rect(cr, 0.5, 0.5, card.card_w - 1.0, card.card_h - 1.0, r);
    wl_set_color(cr, card.theme.bg);
    cairo_fill_preserve(cr);
    wl_set_color(cr, card.theme.border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cb_draw(&card, cr, &s);

    cairo_surface_write_to_png(surf, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    if (card.font_bold) cairo_font_face_destroy(card.font_bold);
    if (card.font_reg) cairo_font_face_destroy(card.font_reg);
    if (card.ft_bold) FT_Done_Face(card.ft_bold);
    if (card.ft_reg) FT_Done_Face(card.ft_reg);
    if (card.ft_lib) FT_Done_FreeType(card.ft_lib);
    return 0;
}

int main(int argc, char **argv) {
    PickState s;
    memset(&s, 0, sizeof(s));
    s.hov_sw = -1; s.hov_lens = -1; s.hov_res = -1; s.hov_fps = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--render-shot") == 0 && i + 1 < argc) {
            const char *out = argv[++i];
            const char *mode = (i + 1 < argc) ? argv[++i] : "connected";
            return render_shot(out, mode);
        } else if (strcmp(argv[i], "--pair") == 0) {
            s.force_pair_view = true;
        } else if (strcmp(argv[i], "--center") == 0) {
            s.center = true;
        }
    }

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "wllinkpick";
    card.mode_tag   = s.force_pair_view ? "pair" : "main";
    card.anchor     = s.center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    card.top_offset = 32.0;
    card.card_w     = CARD_W;
    card.card_h     = 240.0;
    card.ud         = &s;
    card.cb         = (WlCardCallbacks){
        .on_draw        = cb_draw,
        .on_click       = cb_click,
        .on_motion      = cb_motion,
        .on_key         = cb_key,
        .on_before_loop = cb_before_loop,
        .on_tick        = cb_tick,
    };
    return wl_card_run(&card);
}
